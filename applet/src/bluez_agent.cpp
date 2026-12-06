/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QString>
#include <QTimer>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  namespace {

    constexpr auto kBluezService = "org.bluez";
    constexpr auto kAgentManagerIface = "org.bluez.AgentManager1";
    constexpr auto kBluezRootPath = "/org/bluez";

    [[nodiscard]] QString formatPasskey(quint32 passkey) {
      return QString::fromUtf8("%1").arg(passkey, 6, 10, QLatin1Char('0'));
    }

  } // namespace

  BluezAgent::BluezAgent(QDBusConnection bus, QObject* parent)
      : QObject(parent), m_bus(std::move(bus)),
        m_watcher(
            std::make_unique<QDBusServiceWatcher>(
                QString::fromUtf8(kBluezService), m_bus, QDBusServiceWatcher::WatchForOwnerChange, this
            )
        ) {
    connect(m_watcher.get(), &QDBusServiceWatcher::serviceOwnerChanged, this, &BluezAgent::onBluezOwnerChanged);
  }

  BluezAgent::~BluezAgent() {
    for (const auto& watcher : m_pendingWatchers) {
      if (watcher != nullptr) {
        watcher->disconnect(this);
      }
    }
    m_pendingWatchers.clear();
    unregisterFromBluez();
  }

  void BluezAgent::launchCall(const QDBusPendingCall& call, std::function<void(QDBusPendingCallWatcher*)> onFinished) {
    auto watcher = std::make_unique<QDBusPendingCallWatcher>(call);
    auto* raw = watcher.get();
    connect(raw, &QDBusPendingCallWatcher::finished, this, [this, raw, cb = std::move(onFinished)] {
      cb(raw);
      QTimer::singleShot(0, this, [this, raw] {
        std::erase_if(m_pendingWatchers, [raw](const auto& ptr) { return ptr.get() == raw; });
      });
    });
    m_pendingWatchers.push_back(std::move(watcher));
  }

  void BluezAgent::onBluezOwnerChanged(
      const QString& /*serviceName*/, const QString& /*oldOwner*/, const QString& newOwner
  ) {
    ++m_regGeneration;
    m_registering = false;
    m_registered = false;
    if (newOwner.isEmpty()) {
      rejectPendingLocked();
      return;
    }
    registerWithBluez();
  }

  void BluezAgent::registerWithBluez() {
    if (!m_bus.isConnected() || m_registered || m_registering) {
      return;
    }
    if (!m_objectExported) {
      m_objectExported = m_bus.registerObject(
          QString::fromUtf8(kObjectPath), this,
          QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals
      );
    }
    if (!m_objectExported) {
      return;
    }
    m_registering = true;
    const std::uint64_t gen = m_regGeneration;

    QDBusMessage reg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), QString::fromUtf8(kBluezRootPath), QString::fromUtf8(kAgentManagerIface),
        QString::fromUtf8("RegisterAgent")
    );
    reg << QDBusObjectPath(QString::fromUtf8(kObjectPath)) << QString::fromUtf8("KeyboardDisplay");

    launchCall(m_bus.asyncCall(reg, 3000), [this, gen](QDBusPendingCallWatcher* w) {
      if (gen != m_regGeneration) {
        return;
      }
      const QDBusPendingReply<> regReply(*w);
      const bool regAlreadyExists =
          regReply.isError() && regReply.error().name() == QString::fromUtf8("org.bluez.Error.AlreadyExists");
      if (regReply.isError() && !regAlreadyExists) {
        m_registering = false;
        m_registered = false;
        return;
      }

      QDBusMessage reqDef = QDBusMessage::createMethodCall(
          QString::fromUtf8(kBluezService), QString::fromUtf8(kBluezRootPath), QString::fromUtf8(kAgentManagerIface),
          QString::fromUtf8("RequestDefaultAgent")
      );
      reqDef << QDBusObjectPath(QString::fromUtf8(kObjectPath));
      launchCall(m_bus.asyncCall(reqDef, 3000), [this, gen](QDBusPendingCallWatcher* dw) {
        if (gen != m_regGeneration) {
          return;
        }
        m_registering = false;
        const QDBusPendingReply<> defReply(*dw);
        const bool defAlreadyExists =
            defReply.isError() && defReply.error().name() == QString::fromUtf8("org.bluez.Error.AlreadyExists");
        m_registered = (!defReply.isError() || defAlreadyExists);
      });
    });
  }

  void BluezAgent::unregisterFromBluez() {
    rejectPendingLocked();
    ++m_regGeneration;
    m_registering = false;
    if (m_registered && m_bus.isConnected()) {
      QDBusMessage unreg = QDBusMessage::createMethodCall(
          QString::fromUtf8(kBluezService), QString::fromUtf8(kBluezRootPath), QString::fromUtf8(kAgentManagerIface),
          QString::fromUtf8("UnregisterAgent")
      );
      unreg << QDBusObjectPath(QString::fromUtf8(kObjectPath));
      m_bus.asyncCall(unreg, 1000);
    }
    m_registered = false;
    if (m_objectExported) {
      m_bus.unregisterObject(QString::fromUtf8(kObjectPath));
      m_objectExported = false;
    }
  }

  void BluezAgent::rejectPendingLocked() {
    if (!m_pendingMessage.has_value()) {
      return;
    }
    if (m_bus.isConnected()) {
      const auto errReply = m_pendingMessage->createErrorReply(
          QString::fromUtf8("org.bluez.Error.Rejected"), QString::fromUtf8("Pairing canceled by user or agent shutdown")
      );
      m_bus.send(errReply);
    }
    m_pendingMessage.reset();
  }

  void BluezAgent::respondToPendingPrompt(bool accepted, const QString& secret) {
    if (!m_pendingMessage.has_value()) {
      return;
    }
    const QDBusMessage req = std::move(*m_pendingMessage);
    m_pendingMessage.reset();

    if (!m_bus.isConnected()) {
      return;
    }
    if (!accepted) {
      m_bus.send(req.createErrorReply(
          QString::fromUtf8("org.bluez.Error.Rejected"), QString::fromUtf8("User rejected pairing")
      ));
      return;
    }

    if (m_pendingKind == PairingKind::PinCode) {
      const QString trimmed = secret.trimmed();
      if (trimmed.isEmpty() || trimmed.toUtf8().size() > 16) {
        m_bus.send(
            req.createErrorReply(QString::fromUtf8("org.bluez.Error.Rejected"), QString::fromUtf8("Invalid PIN length"))
        );
        return;
      }
      m_bus.send(req.createReply(trimmed));
      return;
    }
    if (m_pendingKind == PairingKind::Passkey) {
      bool ok = false;
      const quint32 pk = secret.trimmed().toUInt(&ok);
      if (!ok || pk > 999999U) {
        m_bus.send(
            req.createErrorReply(QString::fromUtf8("org.bluez.Error.Rejected"), QString::fromUtf8("Invalid passkey"))
        );
        return;
      }
      m_bus.send(req.createReply(pk));
      return;
    }
    m_bus.send(req.createReply());
  }

  void BluezAgent::Release() {
    rejectPendingLocked();
    ++m_regGeneration;
    m_registering = false;
    m_registered = false;
    Q_EMIT pairingPromptCanceled();
  }

  QString BluezAgent::RequestPinCode(const QDBusObjectPath& device) {
    rejectPendingLocked();
    if (calledFromDBus()) {
      setDelayedReply(true);
      m_pendingMessage = message();
      m_pendingKind = PairingKind::PinCode;
    }
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::PinCode,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
        }
    );
    return {};
  }

  void BluezAgent::DisplayPinCode(const QDBusObjectPath& device, const QString& pincode) {
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::DisplayPinCode,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
            .passkeyText = sanitizeDisplayText(pincode.toStdString(), 16U),
        }
    );
  }

  quint32 BluezAgent::RequestPasskey(const QDBusObjectPath& device) {
    rejectPendingLocked();
    if (calledFromDBus()) {
      setDelayedReply(true);
      m_pendingMessage = message();
      m_pendingKind = PairingKind::Passkey;
    }
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::Passkey,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
        }
    );
    return 0U;
  }

  void BluezAgent::DisplayPasskey(const QDBusObjectPath& device, quint32 passkey, quint16 entered) {
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::DisplayPasskey,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
            .passkeyText = formatPasskey(passkey).toStdString(),
            .entered = entered,
        }
    );
  }

  void BluezAgent::RequestConfirmation(const QDBusObjectPath& device, quint32 passkey) {
    rejectPendingLocked();
    if (calledFromDBus()) {
      setDelayedReply(true);
      m_pendingMessage = message();
      m_pendingKind = PairingKind::Confirmation;
    }
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::Confirmation,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
            .passkeyText = formatPasskey(passkey).toStdString(),
        }
    );
  }

  void BluezAgent::RequestAuthorization(const QDBusObjectPath& device) {
    rejectPendingLocked();
    if (calledFromDBus()) {
      setDelayedReply(true);
      m_pendingMessage = message();
      m_pendingKind = PairingKind::Authorization;
    }
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::Authorization,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
        }
    );
  }

  void BluezAgent::AuthorizeService(const QDBusObjectPath& device, const QString& uuid) {
    rejectPendingLocked();
    if (calledFromDBus()) {
      setDelayedReply(true);
      m_pendingMessage = message();
      m_pendingKind = PairingKind::AuthorizeService;
    }
    Q_EMIT pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::AuthorizeService,
            .devicePath = device.path().toStdString(),
            .deviceLabel = sanitizeDisplayText(device.path().toStdString()),
            .serviceUuid = sanitizeDisplayText(uuid.toStdString(), 64U),
        }
    );
  }

  void BluezAgent::Cancel() {
    rejectPendingLocked();
    Q_EMIT pairingPromptCanceled();
  }

} // namespace bsdbluez::applet

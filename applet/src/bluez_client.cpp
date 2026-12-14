/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusError>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  namespace {

    constexpr auto kBluezService = "org.bluez";
    constexpr auto kObjectManagerIface = "org.freedesktop.DBus.ObjectManager";
    constexpr auto kPropertiesIface = "org.freedesktop.DBus.Properties";
    constexpr auto kAdapterIface = "org.bluez.Adapter1";
    constexpr auto kDeviceIface = "org.bluez.Device1";
    constexpr auto kBatteryIface = "org.bluez.Battery1";
    constexpr auto kAudioIface = "org.vaultbsd.bsdbluezd.Audio1";

    [[nodiscard]] QString friendlyDbusError(const QDBusError& err, const QString& fallback) {
      if (!err.message().isEmpty()) {
        return err.message();
      }
      if (!err.name().isEmpty()) {
        return err.name();
      }
      return fallback;
    }

    [[nodiscard]] bool appletDebugEnabled() noexcept {
      const char* val = std::getenv("BSDBLUEZ_APPLET_DEBUG");
      return val != nullptr && val[0] != '\0' && val[0] != '0';
    }

    void logDbusDebug(const char* op, const QString& path, const QDBusError* err = nullptr) {
      if (!appletDebugEnabled()) {
        return;
      }
      const QByteArray pathUtf = path.toUtf8();
      if (err != nullptr && err->isValid()) {
        const QByteArray nameUtf = err->name().toUtf8();
        const QByteArray msgUtf = err->message().toUtf8();
        (void)std::fprintf(
            stderr, "bsdbluez-applet: %s(%s) error: %s (%s)\n", op, pathUtf.constData(), nameUtf.constData(),
            msgUtf.constData()
        );
      } else {
        (void)std::fprintf(stderr, "bsdbluez-applet: %s(%s) ok\n", op, pathUtf.constData());
      }
      (void)std::fflush(stderr);
    }

  } // namespace

  BluezDbusClient::BluezDbusClient(QDBusConnection bus, QObject* parent)
      : IBluetoothClient(parent), m_bus(std::move(bus)),
        m_watcher(
            std::make_unique<QDBusServiceWatcher>(
                QString::fromUtf8(kBluezService), m_bus,
                QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration, this
            )
        ) {
    registerAllDbusTypes();
    connect(m_watcher.get(), &QDBusServiceWatcher::serviceRegistered, this, &BluezDbusClient::onBluezRegistered);
    connect(m_watcher.get(), &QDBusServiceWatcher::serviceUnregistered, this, &BluezDbusClient::onBluezUnregistered);
    subscribeSignals();
  }

  BluezDbusClient::~BluezDbusClient() {
    for (const auto& watcher : m_pendingWatchers) {
      if (watcher != nullptr) {
        watcher->disconnect(this);
      }
    }
    m_pendingWatchers.clear();
  }

  void
  BluezDbusClient::launchCall(const QDBusPendingCall& call, std::function<void(QDBusPendingCallWatcher*)> onFinished) {
    auto watcher = std::make_unique<QDBusPendingCallWatcher>(call);
    auto* raw = watcher.get();
    connect(raw, &QDBusPendingCallWatcher::finished, this, [this, raw, cb = std::move(onFinished)] {
      const QPointer<BluezDbusClient> self(this);
      cb(raw);
      if (self.isNull()) {
        return;
      }
      QTimer::singleShot(0, this, [this, raw] {
        std::erase_if(m_pendingWatchers, [raw](const auto& ptr) { return ptr.get() == raw; });
      });
    });
    m_pendingWatchers.push_back(std::move(watcher));
  }

  void BluezDbusClient::launchVoidCall(
      const QDBusMessage& msg, int timeoutMs, const QString& errPrefix, const QString& okMsg, bool refreshOnError
  ) {
    launchCall(
        m_bus.asyncCall(msg, timeoutMs), [this, msg, errPrefix, okMsg, refreshOnError](QDBusPendingCallWatcher* w) {
          const QDBusPendingReply<> reply(*w);
          const QByteArray memUtf = msg.member().toUtf8();
          if (reply.isError()) {
            const QDBusError err = reply.error();
            logDbusDebug(memUtf.constData(), msg.path(), &err);
            Q_EMIT operationFailed(friendlyDbusError(err, errPrefix));
            if (refreshOnError) {
              refreshAll();
            }
            return;
          }
          logDbusDebug(memUtf.constData(), msg.path());
          if (!okMsg.isEmpty()) {
            Q_EMIT operationSucceeded(okMsg);
          }
        }
    );
  }

  bool BluezDbusClient::isDaemonOnline() const {
    if (!m_bus.isConnected() || m_bus.interface() == nullptr) {
      return false;
    }
    const auto reply = m_bus.interface()->isServiceRegistered(QString::fromUtf8(kBluezService));
    return reply.isValid() && reply.value();
  }

  AdapterSnapshot BluezDbusClient::parseAdapterProps(const QString& path, const QVariantMap& props) {
    AdapterSnapshot snap{};
    snap.path = path.toStdString();
    snap.address = sanitizeDisplayText(props.value(QString::fromUtf8("Address")).toString().toStdString(), 32U);
    snap.name = sanitizeDisplayText(props.value(QString::fromUtf8("Name")).toString().toStdString());
    snap.alias = sanitizeDisplayText(props.value(QString::fromUtf8("Alias")).toString().toStdString());
    snap.powered = props.value(QString::fromUtf8("Powered")).toBool();
    snap.discoverable = props.value(QString::fromUtf8("Discoverable")).toBool();
    snap.pairable = props.value(QString::fromUtf8("Pairable")).toBool();
    snap.discovering = props.value(QString::fromUtf8("Discovering")).toBool();
    return snap;
  }

  DeviceSnapshot BluezDbusClient::parseDeviceProps(
      const QString& path, const QVariantMap& devProps, const QVariantMap& batProps, const QVariantMap& audioProps
  ) {
    DeviceSnapshot snap{};
    snap.path = path.toStdString();
    const auto adapterVar = devProps.value(QString::fromUtf8("Adapter"));
    snap.adapterPath = dbusObjectPathString(adapterVar).toStdString();
    if (snap.adapterPath.empty()) {
      const qsizetype devIdx = path.lastIndexOf(QString::fromUtf8("/dev_"));
      if (devIdx > 0) {
        snap.adapterPath = path.left(devIdx).toStdString();
      }
    }
    snap.address = sanitizeDisplayText(devProps.value(QString::fromUtf8("Address")).toString().toStdString(), 32U);
    snap.addressType =
        sanitizeDisplayText(devProps.value(QString::fromUtf8("AddressType")).toString().toStdString(), 16U);
    snap.name = sanitizeDisplayText(devProps.value(QString::fromUtf8("Name")).toString().toStdString());
    snap.alias = sanitizeDisplayText(devProps.value(QString::fromUtf8("Alias")).toString().toStdString());
    snap.icon = sanitizeDisplayText(devProps.value(QString::fromUtf8("Icon")).toString().toStdString(), 64U);
    snap.deviceClass = devProps.value(QString::fromUtf8("Class")).toUInt();
    snap.appearance = static_cast<std::uint16_t>(devProps.value(QString::fromUtf8("Appearance")).toUInt() & 0xFFFFU);
    snap.paired = devProps.value(QString::fromUtf8("Paired")).toBool();
    snap.bonded = devProps.value(QString::fromUtf8("Bonded")).toBool();
    snap.trusted = devProps.value(QString::fromUtf8("Trusted")).toBool();
    snap.blocked = devProps.value(QString::fromUtf8("Blocked")).toBool();
    snap.connected = devProps.value(QString::fromUtf8("Connected")).toBool();
    snap.legacyPairing = devProps.value(QString::fromUtf8("LegacyPairing")).toBool();

    const QString rssiKey = QString::fromUtf8("RSSI");
    if (devProps.contains(rssiKey)) {
      bool ok = false;
      const int raw = devProps.value(rssiKey).toInt(&ok);
      if (ok && raw >= -128 && raw <= 127) {
        snap.rssi = static_cast<std::int16_t>(raw);
      }
    }
    const QString uuidsKey = QString::fromUtf8("UUIDs");
    if (devProps.contains(uuidsKey)) {
      const QStringList list = devProps.value(uuidsKey).toStringList();
      snap.uuids.reserve(static_cast<std::size_t>(list.size()));
      for (const QString& u : list) {
        snap.uuids.push_back(u.toStdString());
      }
    }
    const QString pctKey = QString::fromUtf8("Percentage");
    if (batProps.contains(pctKey)) {
      bool ok = false;
      const uint pct = batProps.value(pctKey).toUInt(&ok);
      if (ok) {
        snap.batteryPct = static_cast<std::uint8_t>(std::min<uint>(pct, 100U));
      }
    }
    if (!audioProps.isEmpty()) {
      const QStringList availProfs = audioProps.value(QString::fromUtf8("AvailableProfiles")).toStringList();
      snap.availableAudioProfiles.reserve(static_cast<std::size_t>(availProfs.size()));
      for (const QString& p : availProfs) {
        snap.availableAudioProfiles.push_back(p.toStdString());
      }
      snap.activeAudioProfile = audioProps.value(QString::fromUtf8("ActiveProfile")).toString().toStdString();
      const QStringList availCodecs = audioProps.value(QString::fromUtf8("AvailableCodecs")).toStringList();
      snap.availableAudioCodecs.reserve(static_cast<std::size_t>(availCodecs.size()));
      for (const QString& c : availCodecs) {
        snap.availableAudioCodecs.push_back(c.toStdString());
      }
      snap.activeAudioCodec = audioProps.value(QString::fromUtf8("ActiveCodec")).toString().toStdString();
      snap.audioQuality = audioProps.value(QString::fromUtf8("AudioQuality")).toString().toStdString();
      snap.audioDspDevice = audioProps.value(QString::fromUtf8("DspDevice")).toString().toStdString();
      bool rateOk = false;
      const uint rate = audioProps.value(QString::fromUtf8("SampleRate")).toUInt(&rateOk);
      if (rateOk) {
        snap.audioSampleRate = static_cast<std::uint32_t>(rate);
      }
      bool chOk = false;
      const uint ch = audioProps.value(QString::fromUtf8("Channels")).toUInt(&chOk);
      if (chOk) {
        snap.audioChannels = static_cast<std::uint8_t>(std::min<uint>(ch, 255U));
      }
    }
    return snap;
  }

  void BluezDbusClient::subscribeSignals() {
    if (m_signalsSubscribed || !m_bus.isConnected()) {
      return;
    }
    const QString svc = QString::fromUtf8(kBluezService);
    const QString omIface = QString::fromUtf8(kObjectManagerIface);
    const QString propsIface = QString::fromUtf8(kPropertiesIface);

    m_bus.connect(
        svc, QString::fromUtf8("/"), omIface, QString::fromUtf8("InterfacesAdded"), this,
        SLOT(onInterfacesAdded(QDBusObjectPath, bsdbluez::applet::BluezInterfaceMap))
    );
    m_bus.connect(
        svc, QString::fromUtf8("/"), omIface, QString::fromUtf8("InterfacesRemoved"), this,
        SLOT(onInterfacesRemoved(QDBusObjectPath, QStringList))
    );
    m_bus.connect(
        svc, QString(), propsIface, QString::fromUtf8("PropertiesChanged"), this,
        SLOT(onPropertiesChanged(QString, QVariantMap, QStringList, QDBusMessage))
    );
    m_signalsSubscribed = true;
  }

  void BluezDbusClient::refreshAll() {
    if (!isDaemonOnline()) {
      m_cachedObjects.clear();
      Q_EMIT daemonAvailabilityChanged(false);
      return;
    }
    subscribeSignals();

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), QString::fromUtf8("/"), QString::fromUtf8(kObjectManagerIface),
        QString::fromUtf8("GetManagedObjects")
    );
    launchCall(m_bus.asyncCall(msg, 4000), [this](QDBusPendingCallWatcher* w) {
      const QDBusPendingReply<BluezObjectMap> reply(*w);
      if (reply.isError()) {
        Q_EMIT operationFailed(
            friendlyDbusError(reply.error(), QString::fromUtf8("Failed to query BlueZ managed objects"))
        );
        return;
      }
      m_cachedObjects = reply.value();
      std::vector<AdapterSnapshot> adapters;
      std::vector<DeviceSnapshot> devices;
      const QString aIface = QString::fromUtf8(kAdapterIface);
      const QString dIface = QString::fromUtf8(kDeviceIface);
      const QString bIface = QString::fromUtf8(kBatteryIface);
      const QString auIface = QString::fromUtf8(kAudioIface);

      for (auto it = m_cachedObjects.cbegin(); it != m_cachedObjects.cend(); ++it) {
        const QString objPath = it.key().path();
        const BluezInterfaceMap& ifaces = it.value();
        if (ifaces.contains(aIface)) {
          adapters.push_back(parseAdapterProps(objPath, ifaces.value(aIface)));
        }
        if (ifaces.contains(dIface)) {
          devices.push_back(
              parseDeviceProps(objPath, ifaces.value(dIface), ifaces.value(bIface), ifaces.value(auIface))
          );
        }
      }
      Q_EMIT daemonAvailabilityChanged(true);
      Q_EMIT snapshotLoaded(std::move(adapters), std::move(devices));
    });
  }

  void BluezDbusClient::setAdapterBoolProperty(const QString& adapterPath, const QString& propName, bool value) {
    if (!isValidObjectPath(adapterPath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth adapter D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), adapterPath, QString::fromUtf8(kPropertiesIface), QString::fromUtf8("Set")
    );
    msg << QString::fromUtf8(kAdapterIface) << propName << QVariant::fromValue(QDBusVariant(value));
    launchVoidCall(msg, 5000, QString::fromUtf8("Adapter property change failed"), {}, true);
  }

  void BluezDbusClient::setPowered(const QString& adapterPath, bool powered) {
    setAdapterBoolProperty(adapterPath, QString::fromUtf8("Powered"), powered);
  }

  void BluezDbusClient::setDiscoverable(const QString& adapterPath, bool discoverable) {
    setAdapterBoolProperty(adapterPath, QString::fromUtf8("Discoverable"), discoverable);
  }

  void BluezDbusClient::startDiscovery(const QString& adapterPath) {
    if (!isValidObjectPath(adapterPath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth adapter D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), adapterPath, QString::fromUtf8(kAdapterIface),
        QString::fromUtf8("StartDiscovery")
    );
    launchVoidCall(
        msg, 5000, QString::fromUtf8("StartDiscovery failed"),
        QString::fromUtf8("Scanning for nearby Bluetooth devices...")
    );
  }

  void BluezDbusClient::stopDiscovery(const QString& adapterPath) {
    if (!isValidObjectPath(adapterPath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth adapter D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), adapterPath, QString::fromUtf8(kAdapterIface),
        QString::fromUtf8("StopDiscovery")
    );
    launchCall(m_bus.asyncCall(msg, 5000), [this, adapterPath](QDBusPendingCallWatcher* w) {
      const QDBusPendingReply<> reply(*w);
      if (reply.isError()) {
        const QDBusError err = reply.error();
        const QString errMsg = err.message();
        // Benign race if natural inquiry cycle already finished right before StopDiscovery was processed.
        if (errMsg.contains(QString::fromUtf8("No discovery started"), Qt::CaseInsensitive)
            || err.name() == QString::fromUtf8("org.bluez.Error.NotReady")) {
          logDbusDebug("StopDiscovery", adapterPath);
          return;
        }
        logDbusDebug("StopDiscovery", adapterPath, &err);
        Q_EMIT operationFailed(friendlyDbusError(err, QString::fromUtf8("StopDiscovery failed")));
        refreshAll();
        return;
      }
      logDbusDebug("StopDiscovery", adapterPath);
      Q_EMIT operationSucceeded(QString::fromUtf8("Bluetooth scan stopped."));
    });
  }

  void BluezDbusClient::connectDevice(const QString& devicePath) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    const QString dIface = QString::fromUtf8(kDeviceIface);
    if (!m_activeConnectPath.isEmpty() && m_activeConnectPath != devicePath) {
      QDBusMessage cancelMsg = QDBusMessage::createMethodCall(
          QString::fromUtf8(kBluezService), m_activeConnectPath, dIface, QString::fromUtf8("CancelPairing")
      );
      auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(cancelMsg, 3000), this);
      connect(watcher, &QDBusPendingCallWatcher::finished, watcher, &QObject::deleteLater);
    }
    const std::uint64_t gen = ++m_connectGeneration;
    m_activeConnectPath = devicePath;

    const QDBusObjectPath objPath(devicePath);
    const bool alreadyPaired = m_cachedObjects.value(objPath).value(dIface).value(QString::fromUtf8("Paired")).toBool();
    logDbusDebug(alreadyPaired ? "connectDevice.paired" : "connectDevice.pair", devicePath);
    if (alreadyPaired) {
      callDeviceConnect(devicePath, gen);
      return;
    }

    QDBusMessage pairMsg =
        QDBusMessage::createMethodCall(QString::fromUtf8(kBluezService), devicePath, dIface, QString::fromUtf8("Pair"));
    launchCall(m_bus.asyncCall(pairMsg, 60000), [this, devicePath, gen](QDBusPendingCallWatcher* w) {
      if (gen != m_connectGeneration) {
        return;
      }
      const QDBusPendingReply<> reply(*w);
      const QDBusError err = reply.error();
      const QString errName = err.name();
      logDbusDebug("Pair", devicePath, reply.isError() ? &err : nullptr);
      if (reply.isError()
          && errName != QString::fromUtf8("org.bluez.Error.AlreadyExists")
          && errName != QString::fromUtf8("org.bluez.Error.NotSupported")) {
        m_activeConnectPath.clear();
        Q_EMIT operationFailed(friendlyDbusError(err, QString::fromUtf8("Pairing failed")));
        refreshAll();
        return;
      }
      setDeviceTrustedAndConnect(devicePath, gen);
    });
  }

  void BluezDbusClient::setDeviceTrustedAndConnect(const QString& devicePath, std::uint64_t generation) {
    QDBusMessage trustMsg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kPropertiesIface), QString::fromUtf8("Set")
    );
    trustMsg
        << QString::fromUtf8(kDeviceIface)
        << QString::fromUtf8("Trusted")
        << QVariant::fromValue(QDBusVariant(true));
    launchCall(m_bus.asyncCall(trustMsg, 4000), [this, devicePath, generation](QDBusPendingCallWatcher* w) {
      if (generation != m_connectGeneration) {
        return;
      }
      const QDBusPendingReply<> reply(*w);
      const QDBusError err = reply.error();
      logDbusDebug("SetTrusted", devicePath, reply.isError() ? &err : nullptr);
      callDeviceConnect(devicePath, generation);
    });
  }

  void BluezDbusClient::callDeviceConnect(const QString& devicePath, std::uint64_t generation) {
    QDBusMessage connMsg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kDeviceIface), QString::fromUtf8("Connect")
    );
    launchCall(m_bus.asyncCall(connMsg, 25000), [this, devicePath, generation](QDBusPendingCallWatcher* w) {
      if (generation != m_connectGeneration) {
        return;
      }
      m_activeConnectPath.clear();
      const QDBusPendingReply<> reply(*w);
      if (reply.isError()) {
        const QDBusError err = reply.error();
        logDbusDebug("Connect", devicePath, &err);
        Q_EMIT operationFailed(friendlyDbusError(err, QString::fromUtf8("Device connection failed")));
        refreshAll();
        return;
      }
      logDbusDebug("Connect", devicePath);
      Q_EMIT operationSucceeded(QString::fromUtf8("Device connected."));
    });
  }

  void BluezDbusClient::disconnectDevice(const QString& devicePath) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    if (m_activeConnectPath == devicePath) {
      m_activeConnectPath.clear();
      ++m_connectGeneration;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kDeviceIface), QString::fromUtf8("Disconnect")
    );
    launchVoidCall(msg, 10000, QString::fromUtf8("Disconnect failed"), QString::fromUtf8("Device disconnected."), true);
  }

  void BluezDbusClient::removeDevice(const QString& adapterPath, const QString& devicePath) {
    if (!isValidObjectPath(adapterPath.toStdString()) || !isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid adapter or device D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), adapterPath, QString::fromUtf8(kAdapterIface),
        QString::fromUtf8("RemoveDevice")
    );
    msg << QDBusObjectPath(devicePath);
    launchVoidCall(msg, 10000, QString::fromUtf8("Forget device failed"), QString::fromUtf8("Device removed."), true);
  }

  void BluezDbusClient::cancelPairing(const QString& devicePath) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    if (m_activeConnectPath == devicePath) {
      m_activeConnectPath.clear();
      ++m_connectGeneration;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kDeviceIface),
        QString::fromUtf8("CancelPairing")
    );
    launchVoidCall(msg, 5000, QString::fromUtf8("CancelPairing failed"));
  }

  void BluezDbusClient::cancelConnect(const QString& devicePath) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    ++m_connectGeneration;
    if (m_activeConnectPath == devicePath) {
      m_activeConnectPath.clear();
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kDeviceIface),
        QString::fromUtf8("CancelPairing")
    );
    launchCall(m_bus.asyncCall(msg, 3000), [this, devicePath](QDBusPendingCallWatcher* w) {
      const QDBusPendingReply<> reply(*w);
      if (reply.isError()) {
        const QDBusError err = reply.error();
        logDbusDebug("cancelConnect", devicePath, &err);
      } else {
        logDbusDebug("cancelConnect", devicePath);
      }
      refreshAll();
    });
    Q_EMIT operationSucceeded(QString::fromUtf8("Connection canceled."));
  }

  void BluezDbusClient::setAudioProfile(const QString& devicePath, const QString& profile) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kAudioIface), QString::fromUtf8("SetProfile")
    );
    msg << profile;
    launchVoidCall(msg, 10000, QString::fromUtf8("Audio profile switch failed"), {}, true);
  }

  void BluezDbusClient::setAudioCodec(const QString& devicePath, const QString& codec, const QString& quality) {
    if (!isValidObjectPath(devicePath.toStdString())) {
      Q_EMIT operationFailed(QString::fromUtf8("Invalid Bluetooth device D-Bus object path"));
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kBluezService), devicePath, QString::fromUtf8(kAudioIface), QString::fromUtf8("SetCodec")
    );
    msg << codec << quality;
    launchVoidCall(msg, 10000, QString::fromUtf8("Audio codec switch failed"), {}, true);
  }

  void BluezDbusClient::onBluezRegistered() { refreshAll(); }

  void BluezDbusClient::onBluezUnregistered() {
    m_cachedObjects.clear();
    Q_EMIT daemonAvailabilityChanged(false);
  }

  void BluezDbusClient::onInterfacesAdded(const QDBusObjectPath& path, const BluezInterfaceMap& ifaces) {
    const QString objPath = path.path();
    auto& entry = m_cachedObjects[path];
    for (auto it = ifaces.cbegin(); it != ifaces.cend(); ++it) {
      entry[it.key()] = it.value();
    }
    const QString aIface = QString::fromUtf8(kAdapterIface);
    const QString dIface = QString::fromUtf8(kDeviceIface);
    const QString bIface = QString::fromUtf8(kBatteryIface);
    const QString auIface = QString::fromUtf8(kAudioIface);
    if (entry.contains(aIface)) {
      Q_EMIT adapterUpdated(parseAdapterProps(objPath, entry.value(aIface)));
    }
    if (entry.contains(dIface)) {
      Q_EMIT deviceUpdated(parseDeviceProps(objPath, entry.value(dIface), entry.value(bIface), entry.value(auIface)));
    }
  }

  void BluezDbusClient::onInterfacesRemoved(const QDBusObjectPath& path, const QStringList& ifaces) {
    auto objIt = m_cachedObjects.find(path);
    if (objIt == m_cachedObjects.end()) {
      return;
    }
    const QString aIface = QString::fromUtf8(kAdapterIface);
    const QString dIface = QString::fromUtf8(kDeviceIface);
    const QString bIface = QString::fromUtf8(kBatteryIface);
    const QString auIface = QString::fromUtf8(kAudioIface);
    bool emittedDeviceRemoval = false;

    for (const QString& iface : ifaces) {
      objIt.value().remove(iface);
      if (iface == aIface) {
        Q_EMIT adapterRemoved(path.path());
      } else if (iface == dIface) {
        Q_EMIT deviceRemoved(path.path());
        emittedDeviceRemoval = true;
      } else if ((iface == bIface || iface == auIface) && !emittedDeviceRemoval && objIt.value().contains(dIface)) {
        Q_EMIT deviceUpdated(parseDeviceProps(
            path.path(), objIt.value().value(dIface), objIt.value().value(bIface), objIt.value().value(auIface)
        ));
      }
    }
    if (objIt.value().isEmpty()) {
      m_cachedObjects.erase(objIt);
    }
  }

  void BluezDbusClient::onPropertiesChanged(
      const QString& interfaceName, const QVariantMap& changed, const QStringList& invalidated, const QDBusMessage& msg
  ) {
    const QString objPath = msg.path().isEmpty() ? message().path() : msg.path();
    if (!isValidObjectPath(objPath.toStdString())) {
      return;
    }
    const QDBusObjectPath key(objPath);
    auto objIt = m_cachedObjects.find(key);
    if (objIt == m_cachedObjects.end()) {
      refreshAll();
      return;
    }
    auto ifaceIt = objIt.value().find(interfaceName);
    if (ifaceIt == objIt.value().end()) {
      if (interfaceName != QString::fromUtf8(kAudioIface)) {
        return;
      }
      ifaceIt = objIt.value().insert(interfaceName, QVariantMap{});
    }
    auto& props = ifaceIt.value();
    for (auto it = changed.cbegin(); it != changed.cend(); ++it) {
      props[it.key()] = it.value();
    }
    for (const QString& inv : invalidated) {
      props.remove(inv);
    }
    applyPropertyPatch(objPath, interfaceName, changed);
  }

  void BluezDbusClient::applyPropertyPatch(
      const QString& path, const QString& iface, const QVariantMap& /*changed*/
  ) {
    const QDBusObjectPath key(path);
    const auto& ifaces = m_cachedObjects.value(key);
    const QString aIface = QString::fromUtf8(kAdapterIface);
    const QString dIface = QString::fromUtf8(kDeviceIface);
    const QString bIface = QString::fromUtf8(kBatteryIface);
    const QString auIface = QString::fromUtf8(kAudioIface);

    if (iface == aIface && ifaces.contains(aIface)) {
      Q_EMIT adapterUpdated(parseAdapterProps(path, ifaces.value(aIface)));
    } else if ((iface == dIface || iface == bIface || iface == auIface) && ifaces.contains(dIface)) {
      Q_EMIT deviceUpdated(parseDeviceProps(path, ifaces.value(dIface), ifaces.value(bIface), ifaces.value(auIface)));
    }
  }

} // namespace bsdbluez::applet

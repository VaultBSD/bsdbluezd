/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  AppletController::AppletController(
      AppletStateModel* model, IBluetoothClient* client, BluezAgent* agent, SniService* sni, DbusMenuService* menu,
      MainWindow* window, QDBusConnection sessionBus, QObject* parent
  )
      : QObject(parent), m_model(model), m_client(client), m_agent(agent), m_sni(sni), m_menu(menu), m_window(window),
        m_sessionBus(std::move(sessionBus)), m_periodicScanTimer(this) {
    m_periodicScanTimer.setInterval(m_periodicScanIntervalMs);
    m_periodicScanTimer.setSingleShot(false);
    connect(&m_periodicScanTimer, &QTimer::timeout, this, [this] { reconcileAutoScan(true); });

    if (m_client != nullptr) {
      connect(m_client, &IBluetoothClient::daemonAvailabilityChanged, this, [this](bool available) {
        m_model->setDaemonAvailable(available);
        if (m_agent != nullptr) {
          if (available) {
            m_agent->registerWithBluez();
          } else {
            m_agent->unregisterFromBluez();
          }
        }
        if (!available && !m_connectingDevicePath.isEmpty()) {
          m_connectingDevicePath.clear();
          if (m_window != nullptr) {
            m_window->setConnectingDevicePath({});
          }
        }
        if (!available) {
          m_periodicScanTimer.stop();
        }
        syncViews();
      });
      connect(
          m_client, &IBluetoothClient::snapshotLoaded, this,
          [this](std::vector<AdapterSnapshot> adapters, std::vector<DeviceSnapshot> devices) {
            m_model->setDaemonAvailable(true);
            m_model->setAdapters(std::move(adapters));
            m_model->setDevices(std::move(devices));
            if (!m_connectingDevicePath.isEmpty()) {
              const auto dev = m_model->findDevice(m_connectingDevicePath.toStdString());
              if (!dev.has_value() || dev->connected) {
                clearConnectingStateAndResumeScan();
              }
            }
            syncViews();
            reconcileAutoScan(true);
          }
      );
      connect(m_client, &IBluetoothClient::adapterUpdated, this, [this](AdapterSnapshot ad) {
        const auto prevAd = m_model->activeAdapter();
        const bool wasPowered = prevAd.has_value() && prevAd->powered;
        m_model->setDaemonAvailable(true);
        m_model->upsertAdapter(std::move(ad));
        syncViews();
        const auto curAd = m_model->activeAdapter();
        const bool isPowered = curAd.has_value() && curAd->powered;
        if (!wasPowered && isPowered) {
          reconcileAutoScan(true);
        }
      });
      connect(m_client, &IBluetoothClient::adapterRemoved, this, [this](const QString& path) {
        m_model->removeAdapter(path.toStdString());
        syncViews();
      });
      connect(m_client, &IBluetoothClient::deviceUpdated, this, [this](DeviceSnapshot dev) {
        if ((dev.paired || dev.bonded) && !m_displayPromptDevicePath.empty() && dev.path == m_displayPromptDevicePath) {
          m_displayPromptDevicePath.clear();
          if (m_window != nullptr) {
            m_window->dismissPairingPrompt();
          }
        }
        const bool finishedConnect =
            dev.connected && !m_connectingDevicePath.isEmpty() && dev.path == m_connectingDevicePath.toStdString();
        m_model->upsertDevice(std::move(dev));
        syncViews();
        if (finishedConnect) {
          clearConnectingStateAndResumeScan();
        }
      });
      connect(m_client, &IBluetoothClient::deviceRemoved, this, [this](const QString& path) {
        if (!m_displayPromptDevicePath.empty() && path.toStdString() == m_displayPromptDevicePath) {
          m_displayPromptDevicePath.clear();
          if (m_window != nullptr) {
            m_window->dismissPairingPrompt();
          }
        }
        const bool removedConnecting = !m_connectingDevicePath.isEmpty() && path == m_connectingDevicePath;
        m_model->removeDevice(path.toStdString());
        syncViews();
        if (removedConnecting) {
          clearConnectingStateAndResumeScan();
        }
      });
      connect(m_client, &IBluetoothClient::operationFailed, this, [this](const QString& msg) {
        if (!m_displayPromptDevicePath.empty()) {
          m_displayPromptDevicePath.clear();
          if (m_window != nullptr) {
            m_window->dismissPairingPrompt();
          }
        }
        const bool wasConnecting =
            !m_connectingDevicePath.isEmpty() || (m_window != nullptr && !m_window->connectingDevicePath().isEmpty());
        m_connectingDevicePath.clear();
        if (m_window != nullptr) {
          m_window->setConnectingDevicePath({});
        }
        m_model->setStatusBanner(msg.toStdString(), true);
        if (m_window != nullptr) {
          m_window->showBanner(msg, true);
        }
        if (wasConnecting) {
          reconcileAutoScan(true);
        }
      });
      connect(m_client, &IBluetoothClient::operationSucceeded, this, [this](const QString& msg) {
        const bool wasConnecting =
            !m_connectingDevicePath.isEmpty() || (m_window != nullptr && !m_window->connectingDevicePath().isEmpty());
        if (msg == QString::fromUtf8("Bluetooth scan stopped.") && wasConnecting) {
          return;
        }
        if (m_suppressAutoScanBanner
            && (msg == QString::fromUtf8("Scanning for nearby Bluetooth devices...")
                || msg == QString::fromUtf8("Bluetooth scan stopped."))) {
          return;
        }
        const bool isConnOutcome =
            (msg == QString::fromUtf8("Device connected.") || msg == QString::fromUtf8("Connection canceled."));
        if (wasConnecting && isConnOutcome) {
          clearConnectingStateAndResumeScan();
          m_model->setStatusBanner(msg.toStdString(), false);
          if (m_window != nullptr) {
            m_window->showBanner(msg, false);
          }
          return;
        }
        m_model->setStatusBanner(msg.toStdString(), false);
        if (m_window != nullptr) {
          m_window->showBanner(msg, false);
        }
      });
    }

    if (m_agent != nullptr && m_window != nullptr) {
      connect(m_agent, &BluezAgent::pairingPromptRequested, this, [this](PairingPrompt prompt) {
        if (prompt.kind == PairingKind::DisplayPasskey || prompt.kind == PairingKind::DisplayPinCode) {
          m_displayPromptDevicePath = prompt.devicePath;
        } else {
          m_displayPromptDevicePath.clear();
        }
        if (const auto dev = m_model->findDevice(prompt.devicePath)) {
          prompt.deviceLabel = displayNameForDevice(*dev);
        }
        m_window->presentPairingPrompt(prompt);
      });
      connect(m_agent, &BluezAgent::pairingPromptCanceled, this, [this] {
        m_displayPromptDevicePath.clear();
        m_window->dismissPairingPrompt();
      });
      connect(m_window, &MainWindow::pairingDecisionReady, this, [this](bool accepted, const QString& secret) {
        m_displayPromptDevicePath.clear();
        if (m_agent != nullptr) {
          m_agent->respondToPendingPrompt(accepted, secret);
        }
      });
    }

    if (m_menu != nullptr) {
      connect(m_menu, &DbusMenuService::actionTriggered, this, &AppletController::handleMenuAction);
      connect(m_menu, &DbusMenuService::aboutToOpenRootMenu, this, [this] {
        if (m_client != nullptr) {
          m_client->refreshAll();
        }
      });
    }

    if (m_sni != nullptr) {
      connect(m_sni, &SniService::activateRequested, this, &AppletController::toggleWindow);
      connect(m_sni, &SniService::secondaryActivateRequested, this, [this] {
        handleMenuAction(MenuActionKind::ToggleScan, {});
      });
      connect(m_sni, &SniService::contextMenuRequested, this, [this](qint32, qint32) { toggleWindow(); });
    }

    if (m_window != nullptr) {
      m_windowScanActive = m_window->isScanWindowActive();
      connect(m_window, &MainWindow::adapterSelected, this, [this](const QString& path) {
        m_model->selectAdapter(path.toStdString());
        syncViews();
      });
      connect(m_window, &MainWindow::powerToggled, this, [this](const QString& path, bool powered) {
        if (m_client != nullptr) {
          m_client->setPowered(path, powered);
        }
      });
      connect(m_window, &MainWindow::discoverableToggled, this, [this](const QString& path, bool discoverable) {
        if (m_client != nullptr) {
          m_client->setDiscoverable(path, discoverable);
        }
      });
      connect(m_window, &MainWindow::scanToggleRequested, this, [this](const QString& path, bool shouldScan) {
        if (m_client == nullptr) {
          return;
        }
        m_userPausedScan = !shouldScan;
        if (shouldScan) {
          m_client->startDiscovery(path);
          reconcileAutoScan(false);
        } else {
          m_periodicScanTimer.stop();
          m_client->stopDiscovery(path);
        }
      });
      connect(m_window, &MainWindow::connectDeviceRequested, this, [this](const QString& path) {
        beginConnectDevice(path);
      });
      connect(m_window, &MainWindow::cancelConnectDeviceRequested, this, [this](const QString& path) {
        cancelConnectDevice(path);
      });
      connect(m_window, &MainWindow::disconnectDeviceRequested, this, [this](const QString& path) {
        if (m_client != nullptr) {
          m_client->disconnectDevice(path);
        }
      });
      connect(m_window, &MainWindow::forgetDeviceRequested, this, [this](const QString& adPath, const QString& dPath) {
        if (m_client != nullptr && !dPath.isEmpty()) {
          const QString effAdapter = adPath.isEmpty() ? resolveAdapterPathForDevice(dPath) : adPath;
          if (!effAdapter.isEmpty()) {
            m_client->removeDevice(effAdapter, dPath);
          }
        }
      });
      connect(m_window, &MainWindow::audioProfileRequested, this, [this](const QString& dPath, const QString& profile) {
        if (m_client != nullptr && !dPath.isEmpty()) {
          m_client->setAudioProfile(dPath, profile);
        }
      });
      connect(
          m_window, &MainWindow::audioCodecRequested, this,
          [this](const QString& dPath, const QString& codec, const QString& quality) {
            if (m_client != nullptr && !dPath.isEmpty()) {
              m_client->setAudioCodec(dPath, codec, quality);
            }
          }
      );
      connect(m_window, &MainWindow::trayIconStyleChanged, this, [this](TrayIconStyle style) {
        applyTrayIconStyle(style, true);
      });
      connect(m_window, &MainWindow::quitRequested, this, [this] {
        m_windowScanActive = false;
        m_userPausedScan = false;
        m_periodicScanTimer.stop();
        stopDiscoveryForAllScanningAdapters();
        Q_EMIT quitRequested();
      });
      // Every hide/minimize transition funnels through windowScanActiveChanged(false) below;
      // stopDiscoveryForAllScanningAdapters() there ensures discovery never outlives the active window.
      connect(m_window, &MainWindow::windowScanActiveChanged, this, [this](bool active) {
        m_windowScanActive = active;
        m_userPausedScan = false;
        if (active) {
          reconcileAutoScan(true);
        } else {
          m_periodicScanTimer.stop();
          stopDiscoveryForAllScanningAdapters();
        }
      });
    }
  }

  AppletController::~AppletController() = default;

  void AppletController::setPeriodicScanIntervalMs(int intervalMs) {
    m_periodicScanIntervalMs = std::max(20, intervalMs);
    m_periodicScanTimer.setInterval(m_periodicScanIntervalMs);
  }

  void AppletController::setTrayIconStylePersister(std::function<void(TrayIconStyle)> persister) {
    m_iconStylePersister = std::move(persister);
  }

  void AppletController::applyTrayIconStyle(TrayIconStyle style, bool persist) {
    if (m_model != nullptr) {
      m_model->setTrayIconStyle(style);
    }
    if (m_sni != nullptr) {
      m_sni->setIconStyle(style);
    }
    if (m_menu != nullptr) {
      m_menu->notifyModelChanged();
    }
    if (m_window != nullptr) {
      m_window->setTrayIconStyle(style);
    }
    if (persist && m_iconStylePersister) {
      m_iconStylePersister(style);
    }
  }

  void AppletController::activateAudioRouterService() {
    if (!m_sessionBus.isConnected()) {
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8("org.freedesktop.DBus"), QString::fromUtf8("/org/freedesktop/DBus"),
        QString::fromUtf8("org.freedesktop.DBus"), QString::fromUtf8("StartServiceByName")
    );
    msg << QString::fromUtf8("org.vaultbsd.BsdBluez.AudioRouter") << static_cast<std::uint32_t>(0U);
    const QDBusPendingCall call = m_sessionBus.asyncCall(msg);
    auto* watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, watcher, &QObject::deleteLater);
  }

  void AppletController::start(bool openWindowImmediately) {
    activateAudioRouterService();
    if (m_menu != nullptr) {
      std::ignore = m_menu->registerOnBus();
    }
    if (m_sni != nullptr) {
      std::ignore = m_sni->start();
    }
    syncViews();
    if (m_client != nullptr) {
      m_client->refreshAll();
    }
    if (openWindowImmediately && m_window != nullptr) {
      m_window->show();
      m_window->raise();
    }
  }

  void AppletController::toggleWindow() {
    if (m_window == nullptr) {
      return;
    }
    if (m_window->isVisible() && !m_window->isMinimized()) {
      m_window->hide();
      return;
    }
    m_window->renderModel(*m_model);
    if (m_window->isMinimized()) {
      m_window->showNormal();
    } else {
      m_window->show();
    }
    m_window->raise();
    m_window->activateWindow();
  }

  QString AppletController::resolveAdapterPathForDevice(const QString& devicePath) const {
    if (const auto dev = m_model->findDevice(devicePath.toStdString()); dev.has_value() && !dev->adapterPath.empty()) {
      return QString::fromStdString(dev->adapterPath);
    }
    if (const auto ad = m_model->activeAdapter(); ad.has_value()) {
      return QString::fromStdString(ad->path);
    }
    return {};
  }

  void AppletController::handleMenuAction(MenuActionKind kind, const QString& targetPath, const QString& actionArg) {
    const auto activeAd = m_model->activeAdapter();
    QString adapterPath = targetPath;
    if (adapterPath.isEmpty() && activeAd.has_value()) {
      adapterPath = QString::fromStdString(activeAd->path);
    }

    switch (kind) {
    case MenuActionKind::None:
      break;
    case MenuActionKind::TogglePower:
      if (m_client != nullptr && activeAd.has_value()) {
        m_client->setPowered(adapterPath, !activeAd->powered);
      }
      break;
    case MenuActionKind::ToggleDiscoverable:
      if (m_client != nullptr && activeAd.has_value()) {
        m_client->setDiscoverable(adapterPath, !activeAd->discoverable);
      }
      break;
    case MenuActionKind::ToggleScan:
      if (m_client != nullptr && activeAd.has_value()) {
        if (activeAd->discovering) {
          m_userPausedScan = true;
          m_periodicScanTimer.stop();
          m_client->stopDiscovery(adapterPath);
        } else {
          m_userPausedScan = false;
          m_client->startDiscovery(adapterPath);
        }
      }
      break;
    case MenuActionKind::ConnectDevice:
      beginConnectDevice(targetPath);
      break;
    case MenuActionKind::DisconnectDevice:
      if (m_client != nullptr && !targetPath.isEmpty()) {
        m_client->disconnectDevice(targetPath);
      }
      break;
    case MenuActionKind::ForgetDevice:
      if (m_client != nullptr && !targetPath.isEmpty()) {
        const QString effAdapter = resolveAdapterPathForDevice(targetPath);
        if (!effAdapter.isEmpty()) {
          m_client->removeDevice(effAdapter, targetPath);
        }
      }
      break;
    case MenuActionKind::SetAudioProfile:
      if (m_client != nullptr && !targetPath.isEmpty() && !actionArg.isEmpty()) {
        m_client->setAudioProfile(targetPath, actionArg);
      }
      break;
    case MenuActionKind::SetAudioCodec:
      if (m_client != nullptr && !targetPath.isEmpty() && !actionArg.isEmpty()) {
        const qsizetype sep = actionArg.indexOf(QChar::fromLatin1(':'));
        const QString codec = (sep >= 0) ? actionArg.left(sep) : actionArg;
        const QString quality = (sep >= 0) ? actionArg.mid(sep + 1) : QString{};
        m_client->setAudioCodec(targetPath, codec, quality);
      }
      break;
    case MenuActionKind::SetTrayIconStyle:
      if (const auto parsed = parseTrayIconStyle(actionArg.toStdString()); parsed.has_value()) {
        applyTrayIconStyle(*parsed, true);
      }
      break;
    case MenuActionKind::OpenWindow:
      if (m_window != nullptr) {
        m_window->renderModel(*m_model);
        if (m_window->isMinimized()) {
          m_window->showNormal();
        } else {
          m_window->show();
        }
        m_window->raise();
        m_window->activateWindow();
      }
      break;
    case MenuActionKind::Quit:
      m_windowScanActive = false;
      m_userPausedScan = false;
      m_periodicScanTimer.stop();
      stopDiscoveryForAllScanningAdapters();
      Q_EMIT quitRequested();
      break;
    }
  }

  void AppletController::beginConnectDevice(const QString& devicePath) {
    if (m_client == nullptr || devicePath.isEmpty()) {
      return;
    }
    m_connectingDevicePath = devicePath;
    m_periodicScanTimer.stop();
    stopDiscoveryForAllScanningAdapters();
    if (m_window != nullptr) {
      m_window->setConnectingDevicePath(devicePath);
      QString label = devicePath;
      if (const auto dev = m_model->findDevice(devicePath.toStdString())) {
        label = QString::fromStdString(displayNameForDevice(*dev));
      }
      const QString msg = QString::fromUtf8("Connecting to ") + label + QString::fromUtf8("...");
      m_model->setStatusBanner(msg.toStdString(), false);
      m_window->showBanner(msg, false);
    }
    m_client->connectDevice(devicePath);
  }

  void AppletController::cancelConnectDevice(const QString& devicePath) {
    if (devicePath.isEmpty()) {
      return;
    }
    m_displayPromptDevicePath.clear();
    if (m_window != nullptr) {
      m_window->dismissPairingPrompt();
      m_window->setConnectingDevicePath({});
    }
    if (m_agent != nullptr && m_agent->hasPendingPrompt()) {
      m_agent->respondToPendingPrompt(false, {});
    }
    m_connectingDevicePath.clear();
    if (m_client != nullptr) {
      m_client->cancelConnect(devicePath);
    }
    reconcileAutoScan(true);
  }

  void AppletController::clearConnectingStateAndResumeScan() {
    m_connectingDevicePath.clear();
    if (m_window != nullptr) {
      m_window->setConnectingDevicePath({});
    }
    reconcileAutoScan(true);
  }

  void AppletController::reconcileAutoScan(bool startImmediately) {
    const bool canAutoScan = m_windowScanActive && !m_userPausedScan && m_connectingDevicePath.isEmpty();
    if (!canAutoScan) {
      m_periodicScanTimer.stop();
      return;
    }
    if (!m_periodicScanTimer.isActive()) {
      m_periodicScanTimer.start(m_periodicScanIntervalMs);
    }
    if (startImmediately && m_client != nullptr && m_model != nullptr && m_model->daemonAvailable()) {
      if (const auto ad = m_model->activeAdapter(); ad.has_value() && ad->powered && !ad->discovering) {
        m_suppressAutoScanBanner = true;
        m_client->startDiscovery(QString::fromStdString(ad->path));
        m_suppressAutoScanBanner = false;
      }
    }
  }

  void AppletController::stopDiscoveryForAllScanningAdapters() {
    if (m_client == nullptr) {
      return;
    }
    for (const auto& adapter : m_model->adapters()) {
      if (adapter.discovering) {
        m_client->stopDiscovery(QString::fromStdString(adapter.path));
      }
    }
  }

  void AppletController::syncViews() {
    if (m_sni != nullptr) {
      m_sni->syncFromModel();
    }
    if (m_menu != nullptr) {
      m_menu->notifyModelChanged();
    }
    if (m_window != nullptr) {
      m_window->renderModel(*m_model);
    }
  }

} // namespace bsdbluez::applet

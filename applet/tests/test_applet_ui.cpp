/* SPDX-License-Identifier: BSD-3-Clause */
#include <QApplication>
#include <QCheckBox> // Keep before <QColor>/<QPalette> for Clang 23 clangd module ODR checks.
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDBusConnection>
#include <QDBusVariant>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMetaObject>
#include <QPair>
#include <QPalette>
#include <QProcess>
#include <QPushButton>
#include <QString>
#include <QStyleHints>
#include <QWidget>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

import bsdbluez.applet.types;
import bsdbluez.applet.model;
import bsdbluez.applet.qt;

#define CHECK(expr)                                                                                                    \
  do {                                                                                                                 \
    if (!static_cast<bool>(expr)) {                                                                                    \
      (void)std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #expr);                            \
      std::abort();                                                                                                    \
    }                                                                                                                  \
  } while (false)

namespace {

  using namespace bsdbluez::applet;

  class FakeBluetoothClient final : public IBluetoothClient {
  public:
    explicit FakeBluetoothClient(QObject* parent = nullptr) : IBluetoothClient(parent) {}

    void refreshAll() override {
      ++m_refreshCount;
      Q_EMIT daemonAvailabilityChanged(m_online);
      if (m_online) {
        Q_EMIT snapshotLoaded(m_adapters, m_devices);
      }
    }

    void setPowered(const QString& adapterPath, bool powered) override {
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.powered = powered;
          if (!powered) {
            ad.discovering = false;
          }
          Q_EMIT adapterUpdated(ad);
        }
      }
    }

    void setDiscoverable(const QString& adapterPath, bool discoverable) override {
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.discoverable = discoverable;
          Q_EMIT adapterUpdated(ad);
        }
      }
    }

    void startDiscovery(const QString& adapterPath) override {
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.discovering = true;
          Q_EMIT adapterUpdated(ad);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Scanning for nearby Bluetooth devices..."));
    }

    void stopDiscovery(const QString& adapterPath) override {
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.discovering = false;
          Q_EMIT adapterUpdated(ad);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Bluetooth scan stopped."));
    }

    void connectDevice(const QString& devicePath) override {
      for (auto& dev : m_devices) {
        if (dev.path == devicePath.toStdString()) {
          dev.paired = true;
          dev.bonded = true;
          dev.trusted = true;
          dev.connected = true;
          Q_EMIT deviceUpdated(dev);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Device connected."));
    }

    void disconnectDevice(const QString& devicePath) override {
      for (auto& dev : m_devices) {
        if (dev.path == devicePath.toStdString()) {
          dev.connected = false;
          Q_EMIT deviceUpdated(dev);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Device disconnected."));
    }

    void removeDevice(const QString& /*adapterPath*/, const QString& devicePath) override {
      std::erase_if(m_devices, [&](const DeviceSnapshot& d) { return d.path == devicePath.toStdString(); });
      Q_EMIT deviceRemoved(devicePath);
      Q_EMIT operationSucceeded(QString::fromUtf8("Device removed."));
    }

    void cancelPairing(const QString& /*devicePath*/) override { ++m_cancelCount; }

    void setAudioProfile(const QString& devicePath, const QString& profile) override {
      m_audioProfileCalls.emplace_back(devicePath, profile);
      for (auto& dev : m_devices) {
        if (dev.path == devicePath.toStdString()) {
          dev.activeAudioProfile = profile.toStdString();
          if (dev.activeAudioProfile == "a2dp_sink") {
            dev.availableAudioCodecs = {"aac", "sbc"};
            dev.activeAudioCodec = "aac";
            dev.audioDspDevice = "/dev/dsp.bta2dp";
            dev.audioSampleRate = 48000U;
            dev.audioChannels = 2U;
          } else if (dev.activeAudioProfile == "hfp_hf") {
            dev.availableAudioCodecs = {"msbc", "cvsd"};
            dev.activeAudioCodec = "msbc";
            dev.audioDspDevice = "/dev/dsp.bthfp";
            dev.audioSampleRate = 16000U;
            dev.audioChannels = 1U;
          } else {
            dev.availableAudioCodecs.clear();
            dev.activeAudioCodec.clear();
            dev.audioDspDevice.clear();
            dev.audioSampleRate = 0U;
            dev.audioChannels = 0U;
          }
          Q_EMIT deviceUpdated(dev);
        }
      }
    }

    void setAudioCodec(const QString& devicePath, const QString& codec, const QString& quality) override {
      m_audioCodecCalls.push_back({devicePath, codec, quality});
      for (auto& dev : m_devices) {
        if (dev.path == devicePath.toStdString()) {
          dev.activeAudioCodec = codec.toStdString();
          if (!quality.isEmpty()) {
            dev.audioQuality = quality.toStdString();
          }
          if (dev.activeAudioProfile == "hfp_hf") {
            dev.audioSampleRate = (dev.activeAudioCodec == "cvsd") ? 8000U : 16000U;
          }
          Q_EMIT deviceUpdated(dev);
        }
      }
    }

    bool m_online = true;
    int m_refreshCount = 0;
    int m_cancelCount = 0;
    std::vector<AdapterSnapshot> m_adapters;
    std::vector<DeviceSnapshot> m_devices;
    std::vector<QPair<QString, QString>> m_audioProfileCalls;
    std::vector<std::array<QString, 3>> m_audioCodecCalls;
  };

  void testIconRenderer() {
    for (const TrayVisualState st : {
             TrayVisualState::Unavailable,
             TrayVisualState::Disabled,
             TrayVisualState::Ready,
             TrayVisualState::Discovering,
             TrayVisualState::Connected,
         }) {
      const QImage img = renderBluetoothImage(st, 22);
      CHECK(img.width() == 22 && img.height() == 22);
      const auto pixs = renderTraySniPixmaps(st);
      CHECK(pixs.size() == 2);
      CHECK(pixs[0].width == 22 && pixs[0].height == 22);
      CHECK(pixs[0].data.size() == qsizetype{22} * qsizetype{22} * 4);
      CHECK(pixs[1].width == 48 && pixs[1].height == 48);
      CHECK(pixs[1].data.size() == qsizetype{48} * qsizetype{48} * 4);
      const QIcon icon = buildWindowIcon(st);
      CHECK(!icon.isNull());
    }
    // Verify clamped minimum size & network byte order ARGB32 packing.
    QImage single(1, 1, QImage::Format_ARGB32);
    single.setPixelColor(0, 0, QColor(0x11, 0x22, 0x33, 0xAA));
    const SniPixmap sp = imageToSniPixmap(single);
    CHECK(static_cast<unsigned char>(sp.data[0]) == 0xAAU);
    CHECK(static_cast<unsigned char>(sp.data[1]) == 0x11U);
    CHECK(static_cast<unsigned char>(sp.data[2]) == 0x22U);
    CHECK(static_cast<unsigned char>(sp.data[3]) == 0x33U);
  }

  void testWidgetsAndDialogs() {
    DeviceSnapshot malicious{
        .path = "/org/bluez/hci0/dev_DE_AD_BE_EF_00_01",
        .adapterPath = "/org/bluez/hci0",
        .address = "DE:AD:BE:EF:00:01",
        .alias = "<b>Pwn</b><img src=x>",
        .paired = true,
        .connected = true,
        .rssi = static_cast<std::int16_t>(-41),
        .batteryPct = static_cast<std::uint8_t>(75),
    };
    DeviceRowWidget row(malicious);
    CHECK(row.primaryButtonText() == QString::fromUtf8("Disconnect"));
    CHECK(row.forgetEnabled());
    for (const auto* lbl : row.findChildren<QLabel*>()) {
      CHECK(lbl->textFormat() == Qt::PlainText);
    }

    int discSignals = 0;
    int forgetSignals = 0;
    QObject::connect(&row, &DeviceRowWidget::disconnectRequested, &row, [&](const QString&) { ++discSignals; });
    QObject::connect(&row, &DeviceRowWidget::forgetRequested, &row, [&](const QString&, const QString&) {
      ++forgetSignals;
    });
    row.clickPrimaryAction();
    row.clickForgetAction();
    CHECK(discSignals == 1);
    CHECK(forgetSignals == 1);

    for (const PairingKind kind : {
             PairingKind::Confirmation,
             PairingKind::PinCode,
             PairingKind::Passkey,
             PairingKind::DisplayPinCode,
             PairingKind::DisplayPasskey,
             PairingKind::Authorization,
             PairingKind::AuthorizeService,
         }) {
      PairingPrompt pr{
          .kind = kind,
          .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
          .deviceLabel = "<script>alert(1)</script>",
          .passkeyText = "123456",
          .serviceUuid = "0000110b-0000-1000-8000-00805f9b34fb",
          .entered = 2U,
      };
      PairingDialog dlg(pr);
      const bool expectDisplayOnly = (kind == PairingKind::DisplayPinCode || kind == PairingKind::DisplayPasskey);
      CHECK(dlg.isDisplayOnly() == expectDisplayOnly);
      for (const auto* lbl : dlg.findChildren<QLabel*>()) {
        CHECK(lbl->textFormat() == Qt::PlainText);
      }
      if (auto* le = dlg.findChild<QLineEdit*>()) {
        le->setText(QString::fromUtf8("  4242  "));
        CHECK(dlg.secretText() == QString::fromUtf8("4242"));
      } else {
        CHECK(dlg.secretText().isEmpty());
      }
    }

    // Exercise disconnected bus SniService / null-model SniService + null-model DbusMenuService
    const QDBusConnection invalidBus(QString::fromUtf8("ui-invalid-bus"));
    SniService badSni(nullptr, invalidBus);
    badSni.syncFromModel();
    CHECK(badSni.toolTip().title == QString::fromUtf8("Bluetooth"));
    CHECK(!badSni.start());
    badSni.registerWithWatcher();
  }

  void testControllerFourWorkflows() {
    registerAllDbusTypes();
    AppletStateModel model;
    FakeBluetoothClient client;
    client.m_adapters.push_back(
        AdapterSnapshot{
            .path = "/org/bluez/hci0",
            .address = "B0:60:88:AE:1B:C1",
            .name = "ubt0hci",
            .alias = "ubt0hci",
            .powered = true,
            .pairable = true,
        }
    );
    client.m_devices = {
        DeviceSnapshot{
            .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
            .adapterPath = "/org/bluez/hci0",
            .address = "6C:12:70:1E:F8:90",
            .name = "AirPods Pro 2",
            .alias = "AirPods Pro 2",
            .paired = true,
            .bonded = true,
            .trusted = true,
            .connected = true,
            .batteryPct = static_cast<std::uint8_t>(88),
        },
        DeviceSnapshot{
            .path = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .adapterPath = "/org/bluez/hci0",
            .address = "11:22:33:44:55:66",
            .name = "MX Keys",
            .alias = "MX Keys",
            .paired = false,
            .connected = false,
            .rssi = static_cast<std::int16_t>(-52),
        },
    };

    MainWindow window(false);
    // Construct SNI & DbusMenu with an invalid bus handle so UI tests need zero live session bus.
    const QDBusConnection noBus(QString::fromUtf8("test-ui-nobus"));
    SniService sni(&model, noBus);
    DbusMenuService menu(&model, noBus);
    BluezAgent agent(noBus);
    AppletController controller(&model, &client, &agent, &sni, &menu, &window);

    // Multi-adapter setup to exercise adapterSelected + combo + checkboxes
    client.m_adapters.push_back(
        AdapterSnapshot{
            .path = "/org/bluez/hci1",
            .address = "B0:60:88:AE:1B:C2",
            .name = "hci1",
            .alias = "hci1",
            .powered = true,
            .pairable = true,
        }
    );

    int quitCount = 0;
    QObject::connect(&controller, &AppletController::quitRequested, &controller, [&] { ++quitCount; });

    controller.start(true);
    CHECK(&controller.model() == &model);
    CHECK(window.isVisible());
    // 1. Connected devices section shows AirPods Pro 2; Available shows MX Keys.
    CHECK(window.connectedRowCount() == 1);
    CHECK(window.availableRowCount() == 1);
    CHECK(window.findDeviceRow(QString::fromUtf8("/org/bluez/missing")) == nullptr);

    // Adapter combo switch, discoverable checkbox, power checkbox
    if (auto* combo = window.findChild<QComboBox*>()) {
      CHECK(combo->count() == 2);
      combo->setCurrentIndex(1);
      CHECK(model.activeAdapter()->path == "/org/bluez/hci1");
      combo->setCurrentIndex(0);
      CHECK(model.activeAdapter()->path == "/org/bluez/hci0");
    }
    window.triggerPowerToggle();
    CHECK(!model.activeAdapter()->powered);
    window.triggerPowerToggle();
    CHECK(model.activeAdapter()->powered);
    for (auto* cb : window.findChildren<QCheckBox*>()) {
      if (cb->text() == QString::fromUtf8("Discoverable")) {
        cb->toggle();
        CHECK(model.activeAdapter()->discoverable);
        cb->toggle();
        CHECK(!model.activeAdapter()->discoverable);
      }
    }

    // Search filter narrows directly without clearing connected device counts in model.
    window.setSearchFilterText(QString::fromUtf8("MX Keys"));
    CHECK(window.connectedRowCount() == 0);
    CHECK(window.availableRowCount() == 1);
    window.setSearchFilterText(QString{});
    CHECK(window.connectedRowCount() == 1);
    CHECK(window.availableRowCount() == 1);

    // 2. Scan workflow via MainWindow Scan button + DBusMenu ToggleScan.
    window.triggerScanToggle();
    CHECK(model.activeAdapter()->discovering);
    controller.handleMenuAction(MenuActionKind::ToggleScan, {});
    CHECK(!model.activeAdapter()->discovering);

    // 3. Connect new device workflow via UI row button.
    DeviceRowWidget* mxRow = window.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    CHECK(mxRow != nullptr);
    mxRow->clickPrimaryAction();
    CHECK(window.connectedRowCount() == 2);
    CHECK(window.availableRowCount() == 0);

    // 4. Disconnect & Forget device workflow via UI row buttons.
    DeviceRowWidget* airpodsRow = window.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    CHECK(airpodsRow != nullptr);
    airpodsRow->clickPrimaryAction();
    CHECK(window.connectedRowCount() == 1);
    CHECK(window.availableRowCount() == 1);

    airpodsRow = window.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    CHECK(airpodsRow != nullptr);
    airpodsRow->clickForgetAction();
    CHECK(window.connectedRowCount() == 1);
    CHECK(window.availableRowCount() == 0);

    // Pairing dialog presentation + accept/decision forwarding + dismissal.
    Q_EMIT agent.pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::Confirmation,
            .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .deviceLabel = "Phone",
            .passkeyText = "654321",
        }
    );
    if (auto* dlg = window.findChild<PairingDialog*>()) {
      dlg->accept();
    }
    Q_EMIT agent.pairingPromptRequested(
        PairingPrompt{
            .kind = PairingKind::Confirmation,
            .devicePath = "/org/bluez/hci0/dev_11_22_33_44_55_66",
            .deviceLabel = "Phone",
            .passkeyText = "654321",
        }
    );
    Q_EMIT agent.pairingPromptCanceled();

    // SNI & DBusMenu controller wiring + adapter/operation callbacks
    Q_EMIT client.operationFailed(QString::fromUtf8("Simulated error"));
    CHECK(window.bannerText().contains("Simulated error"));
    Q_EMIT sni.secondaryActivateRequested();
    Q_EMIT sni.contextMenuRequested(10, 20);
    Q_EMIT menu.aboutToOpenRootMenu();
    controller.handleMenuAction(MenuActionKind::ToggleDiscoverable, {});
    controller.handleMenuAction(
        MenuActionKind::ConnectDevice, QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66")
    );
    controller.handleMenuAction(
        MenuActionKind::DisconnectDevice, QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66")
    );
    controller.handleMenuAction(
        MenuActionKind::ForgetDevice, QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66")
    );
    Q_EMIT client.adapterRemoved(QString::fromUtf8("/org/bluez/hci1"));

    // Window hide on closeEvent (quitOnClose == false) + SNI toggleWindow + Menu Open/Quit.
    QCloseEvent closeEv;
    QApplication::sendEvent(&window, &closeEv);
    CHECK(!window.isVisible());
    MainWindow quitWin(true);
    CHECK(!quitWin.appletMode());
    int winQuit = 0;
    QObject::connect(&quitWin, &MainWindow::quitRequested, &quitWin, [&] { ++winQuit; });
    quitWin.show();
    QApplication::sendEvent(&quitWin, &closeEv);
    CHECK(winQuit == 1);

    const auto findQuitButton = [](const MainWindow& w) -> QPushButton* {
      for (auto* btn : w.findChildren<QPushButton*>()) {
        if (btn != nullptr && btn->text() == QString::fromUtf8("Quit")) {
          return btn;
        }
      }
      return nullptr;
    };

    // MainWindow appletMode UI tests: Quit button & closeEvent hide to tray instead of emitting quitRequested.
    {
      MainWindow appletWin(false);
      int appletWinQuit = 0;
      QObject::connect(&appletWin, &MainWindow::quitRequested, &appletWin, [&] { ++appletWinQuit; });
      QPushButton* quitBtn = findQuitButton(appletWin);
      CHECK(quitBtn != nullptr);

      // Default appletMode == false: clicking Quit emits quitRequested once.
      appletWin.setAppletMode(false);
      CHECK(!appletWin.appletMode());
      appletWin.show();
      CHECK(appletWin.isVisible());
      quitBtn->click();
      CHECK(appletWinQuit == 1);

      // With appletMode == true: clicking Quit hides window and emits quitRequested 0 times.
      appletWin.setAppletMode(true);
      CHECK(appletWin.appletMode());
      appletWin.show();
      CHECK(appletWin.isVisible());
      quitBtn->click();
      CHECK(!appletWin.isVisible());
      CHECK(appletWinQuit == 1);

      // With appletMode == true and quitOnClose == true: closing window hides it and emits quitRequested 0 times.
      appletWin.setQuitOnClose(true);
      appletWin.show();
      CHECK(appletWin.isVisible());
      QCloseEvent appletCloseEv;
      QApplication::sendEvent(&appletWin, &appletCloseEv);
      CHECK(!appletWin.isVisible());
      CHECK(!appletCloseEv.isAccepted());
      CHECK(appletWinQuit == 1);
    }
    controller.toggleWindow();
    CHECK(window.isVisible());
    controller.toggleWindow();
    CHECK(!window.isVisible());
    controller.handleMenuAction(MenuActionKind::OpenWindow, {});
    CHECK(window.isVisible());
    controller.handleMenuAction(MenuActionKind::TogglePower, {});
    CHECK(!model.activeAdapter()->powered);
    controller.handleMenuAction(MenuActionKind::Quit, {});
    CHECK(quitCount == 1);

    // Daemon offline -> banner appears; back online with empty message -> banner clears cleanly.
    client.m_online = false;
    client.refreshAll();
    CHECK(window.bannerText().contains("offline"));
    client.m_online = true;
    model.setStatusBanner({}, false);
    client.refreshAll();
    CHECK(window.bannerText().isEmpty());

    // Live device transition false -> true while window is visible creates a non-hidden connected row.
    DeviceSnapshot liveDev{
        .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
        .adapterPath = "/org/bluez/hci0",
        .address = "6C:12:70:1E:F8:90",
        .name = "AirPods Pro 2",
        .alias = "AirPods Pro 2",
        .paired = true,
        .bonded = true,
        .connected = false,
    };
    window.show();
    Q_EMIT client.deviceUpdated(liveDev);
    CHECK(window.connectedRowCount() == 0);
    liveDev.connected = true;
    Q_EMIT client.deviceUpdated(liveDev);
    CHECK(window.connectedRowCount() == 1);
    const auto rows = window.findChildren<DeviceRowWidget*>();
    bool sawVisibleDisconnect = false;
    for (const auto* row : rows) {
      if (row != nullptr && row->primaryButtonText() == QString::fromUtf8("Disconnect") && !row->isHidden()) {
        sawVisibleDisconnect = true;
      }
    }
    CHECK(sawVisibleDisconnect);
  }

  void testCliBinaryHelpAndVersion() {
    QProcess p1;
    p1.start(QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--version")});
    CHECK(p1.waitForFinished(5000));
    CHECK(p1.exitCode() == 0);
    CHECK(p1.readAllStandardOutput().contains("bsdbluez-applet"));

    QProcess p2;
    p2.start(QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--help")});
    CHECK(p2.waitForFinished(5000));
    CHECK(p2.exitCode() == 0);
    const QByteArray helpOut = p2.readAllStandardOutput();
    CHECK(helpOut.contains("--tray-only"));
    CHECK(helpOut.contains("--applet"));

    QProcess p3;
    p3.start(QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--unknown-option")});
    CHECK(p3.waitForFinished(5000));
    CHECK(p3.exitCode() == 1);
  }

  void testPulseAudioRouter() {
    ::setenv("BSDBLUEZ_APPLET_DEBUG", "1", 1);

    // 0. Exercise default production constructor safely without mutating host routing.
    {
      PulseAudioRouter defRouter;
      defRouter.onConnectedAudioDevice(QString::fromUtf8("Probe"));
      defRouter.onAudioDeviceDisconnected();
      CHECK(!defRouter.isRouted());
    }

    // 1. Timeout after 20 polls when /dev/dsp.bthfp never becomes ready.
    {
      QList<QPair<QString, bool>> signalsSeen;
      PulseAudioRouter router([] { return false; }, [](const QStringList&, QString*, QString*) { return true; }, 1);
      QObject::connect(&router, &PulseAudioRouter::audioRouteChanged, &router, [&](const QString& msg, bool isErr) {
        signalsSeen.append({msg, isErr});
      });
      router.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(!router.isRouted());
      QElapsedTimer timer;
      timer.start();
      while (signalsSeen.isEmpty() && timer.elapsed() < 2000) {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
      }
      CHECK(signalsSeen.size() == 1);
      CHECK(signalsSeen.first().second);
      CHECK(signalsSeen.first().first.contains("not ready"));
      router.onAudioDeviceDisconnected();
    }

    // 2. Load-module failure emits error and remains unrouted.
    {
      QList<QPair<QString, bool>> signalsSeen;
      PulseAudioRouter router(
          [] { return true; },
          [](const QStringList& args, QString* stdOut, QString* stdErr) {
            if (args.contains(QString::fromUtf8("load-module"))) {
              if (stdErr != nullptr) {
                *stdErr = QString::fromUtf8("Failed to load module-oss");
              }
              return false;
            }
            if (args.contains(QString::fromUtf8("get-default-sink")) && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("oss_output.dsp3");
            }
            return true;
          },
          5
      );
      QObject::connect(&router, &PulseAudioRouter::audioRouteChanged, &router, [&](const QString& msg, bool isErr) {
        signalsSeen.append({msg, isErr});
      });
      router.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(!router.isRouted());
      CHECK(signalsSeen.size() == 1);
      CHECK(signalsSeen.first().second);
      CHECK(signalsSeen.first().first.contains("Failed to switch"));
    }

    // 3. Full attach, stale module cleanup, move streams, disconnect restore, and fallback node lookup.
    {
      QList<QStringList> calls;
      QList<QPair<QString, bool>> signalsSeen;
      bool returnEmptyDefault = false;
      PulseAudioRouter router(
          [] { return true; },
          [&](const QStringList& args, QString* stdOut, QString* stdErr) {
            (void)stdErr;
            calls.append(args);
            const QString joined = args.join(QChar::fromLatin1(' '));
            if (joined == QString::fromUtf8("get-default-sink")) {
              if (stdOut != nullptr) {
                *stdOut = returnEmptyDefault ? QString() : QString::fromUtf8("oss_output.dsp3");
              }
              return !returnEmptyDefault;
            }
            if (joined == QString::fromUtf8("get-default-source")) {
              if (stdOut != nullptr) {
                *stdOut = returnEmptyDefault ? QString() : QString::fromUtf8("oss_input.dsp3");
              }
              return !returnEmptyDefault;
            }
            if (joined == QString::fromUtf8("list short modules")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8(
                    "19\tmodule-oss\tdevice=/dev/dsp.bthfp sink_name=bsdbluez_headset\n"
                    "4\tmodule-oss\tdevice=/dev/dsp3\n"
                );
              }
              return true;
            }
            if (joined == QString::fromUtf8("list short sink-inputs")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("41\t3\t1\tprotocol-native.c\n");
              }
              return true;
            }
            if (joined == QString::fromUtf8("list short source-outputs")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("52\t2\t1\tprotocol-native.c\n");
              }
              return true;
            }
            if (joined == QString::fromUtf8("list short sinks")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8(
                    "0\tbsdbluez_headset\tmodule-oss.c\n"
                    "3\toss_output.dsp3\tmodule-oss.c\n"
                );
              }
              return true;
            }
            if (joined == QString::fromUtf8("list short sources")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8(
                    "0\tbsdbluez_headset.monitor\tmodule-oss.c\n"
                    "3\toss_input.dsp3\tmodule-oss.c\n"
                );
              }
              return true;
            }
            if (args.startsWith(QString::fromUtf8("load-module"))) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("28");
              }
              return true;
            }
            return true;
          },
          5
      );
      QObject::connect(&router, &PulseAudioRouter::audioRouteChanged, &router, [&](const QString& msg, bool isErr) {
        signalsSeen.append({msg, isErr});
      });
      router.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(router.isRouted());
      CHECK(signalsSeen.size() == 1 && !signalsSeen.first().second);
      // Duplicate connect while already routed is a no-op
      router.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(signalsSeen.size() == 1);

      bool sawUnloadStale = false;
      bool sawMoveInput = false;
      bool sawMoveOutput = false;
      for (const auto& c : calls) {
        if (c == QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("19")}) {
          sawUnloadStale = true;
        }
        if (c
            == QStringList{
                QString::fromUtf8("move-sink-input"), QString::fromUtf8("41"), QString::fromUtf8("bsdbluez_headset")
            }) {
          sawMoveInput = true;
        }
        if (c
            == QStringList{
                QString::fromUtf8("move-source-output"), QString::fromUtf8("52"),
                QString::fromUtf8("bsdbluez_headset_mic")
            }) {
          sawMoveOutput = true;
        }
      }
      CHECK(sawUnloadStale && sawMoveInput && sawMoveOutput);

      router.onAudioDeviceDisconnected();
      CHECK(!router.isRouted());
      CHECK(signalsSeen.size() == 2 && !signalsSeen.back().second);
      bool sawRestoreSink = false;
      bool sawUnloadLoaded = false;
      for (const auto& c : calls) {
        if (c == QStringList{QString::fromUtf8("set-default-sink"), QString::fromUtf8("oss_output.dsp3")}) {
          sawRestoreSink = true;
        }
        if (c == QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("28")}) {
          sawUnloadLoaded = true;
        }
      }
      CHECK(sawRestoreSink && sawUnloadLoaded);

      // Re-attach when previous default query fails so disconnect uses fallback node lookup.
      calls.clear();
      returnEmptyDefault = true;
      PulseAudioRouter fallbackRouter(
          [] { return true; },
          [&](const QStringList& args, QString* stdOut, QString* stdErr) {
            (void)stdErr;
            calls.append(args);
            const QString joined = args.join(QChar::fromLatin1(' '));
            if (joined == QString::fromUtf8("get-default-sink") || joined == QString::fromUtf8("get-default-source")) {
              return false;
            }
            if (joined == QString::fromUtf8("list short sinks")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("3\toss_output.dsp3\tmodule-oss.c\n");
              }
              return true;
            }
            if (joined == QString::fromUtf8("list short sources")) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("3\toss_input.dsp3\tmodule-oss.c\n");
              }
              return true;
            }
            if (args.startsWith(QString::fromUtf8("load-module"))) {
              if (stdOut != nullptr) {
                *stdOut = QString::fromUtf8("31");
              }
              return true;
            }
            return true;
          },
          5
      );
      fallbackRouter.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(fallbackRouter.isRouted());
      fallbackRouter.onAudioDeviceDisconnected();
      CHECK(!fallbackRouter.isRouted());
      bool sawFallbackSink = false;
      for (const auto& c : calls) {
        if (c == QStringList{QString::fromUtf8("set-default-sink"), QString::fromUtf8("oss_output.dsp3")}) {
          sawFallbackSink = true;
        }
      }
      CHECK(sawFallbackSink);

      // Failure responses for list short commands return cleanly without crashing.
      PulseAudioRouter errListRouter(
          [] { return true; },
          [](const QStringList& args, QString* stdOut, QString* stdErr) {
            (void)stdErr;
            if (args.contains(QString::fromUtf8("short"))) {
              return false;
            }
            if (args.startsWith(QString::fromUtf8("load-module")) && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("44");
            }
            return true;
          },
          5
      );
      errListRouter.onConnectedAudioDevice(QString::fromUtf8("AirPods Pro 2"));
      CHECK(errListRouter.isRouted());
      errListRouter.onAudioDeviceDisconnected();
      CHECK(!errListRouter.isRouted());
    }
    ::unsetenv("BSDBLUEZ_APPLET_DEBUG");
  }

  void testThemeSupport() {
    // 1. Platform theme fallback selection
    CHECK(selectDefaultPlatformTheme(true, true, true, true).isEmpty());
    CHECK(selectDefaultPlatformTheme(false, true, true, true) == QString::fromUtf8("kde"));
    CHECK(selectDefaultPlatformTheme(false, false, true, true) == QString::fromUtf8("xdgdesktopportal"));
    CHECK(selectDefaultPlatformTheme(false, true, false, true) == QString::fromUtf8("xdgdesktopportal"));
    CHECK(selectDefaultPlatformTheme(false, false, false, false).isEmpty());

    std::optional<QByteArray> prevPlatformTheme;
    if (qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")) {
      prevPlatformTheme = qgetenv("QT_QPA_PLATFORMTHEME");
    }
    std::optional<QByteArray> prevPluginPath;
    if (qEnvironmentVariableIsSet("QT_PLUGIN_PATH")) {
      prevPluginPath = qgetenv("QT_PLUGIN_PATH");
    }
    std::optional<QByteArray> prevXdgConfigHome;
    if (qEnvironmentVariableIsSet("XDG_CONFIG_HOME")) {
      prevXdgConfigHome = qgetenv("XDG_CONFIG_HOME");
    }
    qputenv("QT_QPA_PLATFORMTHEME", "custom_keep");
    configureDefaultPlatformTheme();
    CHECK(qgetenv("QT_QPA_PLATFORMTHEME") == QByteArray("custom_keep"));
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qputenv("QT_PLUGIN_PATH", "/tmp/bsdbluez_nonexistent_plugins");
    qputenv("XDG_CONFIG_HOME", "/tmp/bsdbluez_nonexistent_xdg");
    configureDefaultPlatformTheme();
    if (prevPluginPath.has_value()) {
      qputenv("QT_PLUGIN_PATH", *prevPluginPath);
    } else {
      qunsetenv("QT_PLUGIN_PATH");
    }
    if (prevXdgConfigHome.has_value()) {
      qputenv("XDG_CONFIG_HOME", *prevXdgConfigHome);
    } else {
      qunsetenv("XDG_CONFIG_HOME");
    }
    if (prevPlatformTheme.has_value()) {
      qputenv("QT_QPA_PLATFORMTHEME", *prevPlatformTheme);
    } else {
      qunsetenv("QT_QPA_PLATFORMTHEME");
    }

    // 2. Palette inspection & muted text contrast
    QPalette lightPal;
    lightPal.setColor(QPalette::Window, QColor(0xF5, 0xF5, 0xF5));
    lightPal.setColor(QPalette::WindowText, QColor(0x11, 0x11, 0x11));
    lightPal.setColor(QPalette::Highlight, QColor(0x25, 0x63, 0xEB));
    lightPal.setColor(QPalette::PlaceholderText, QColor(0xF5, 0xF5, 0xF5)); // Low contrast forces blend
    CHECK(!isDarkPalette(lightPal));
    const QColor blendedMuted = mutedTextColor(lightPal);
    CHECK(blendedMuted != lightPal.color(QPalette::Window));
    CHECK(blendedMuted != lightPal.color(QPalette::WindowText));

    const QPalette darkPal = buildDarkFallbackPalette();
    CHECK(isDarkPalette(darkPal));
    CHECK(mutedTextColor(darkPal) == darkPal.color(QPalette::PlaceholderText));

    // 3. Portal variant decoding and precedence resolution
    CHECK(parsePortalColorSchemeReply(QVariant(1U)) == SystemColorScheme::PreferDark);
    CHECK(parsePortalColorSchemeReply(QVariant(2U)) == SystemColorScheme::PreferLight);
    CHECK(parsePortalColorSchemeReply(QVariant(0U)) == SystemColorScheme::Unknown);
    CHECK(
        parsePortalColorSchemeReply(QVariant::fromValue(QDBusVariant(QVariant(1U)))) == SystemColorScheme::PreferDark
    );
    const QVariant nested = QVariant::fromValue(QDBusVariant(QVariant::fromValue(QDBusVariant(QVariant(2U)))));
    CHECK(parsePortalColorSchemeReply(nested) == SystemColorScheme::PreferLight);
    CHECK(parsePortalColorSchemeReply(QVariant(QString::fromUtf8("invalid"))) == SystemColorScheme::Unknown);
    CHECK(parsePortalColorSchemeReply(QVariant()) == SystemColorScheme::Unknown);

    CHECK(
        resolveEffectiveColorScheme(SystemColorScheme::PreferDark, SystemColorScheme::PreferLight)
        == SystemColorScheme::PreferDark
    );
    CHECK(
        resolveEffectiveColorScheme(SystemColorScheme::Unknown, SystemColorScheme::PreferDark)
        == SystemColorScheme::PreferDark
    );
    CHECK(
        resolveEffectiveColorScheme(SystemColorScheme::Unknown, SystemColorScheme::Unknown)
        == SystemColorScheme::Unknown
    );

    // 4. ThemeSync live palette transitions + MainWindow/DeviceRowWidget refresh
    const QPalette origAppPal = QApplication::palette();
    QApplication::setPalette(lightPal);
    ::setenv("BSDBLUEZ_APPLET_DEBUG", "1", 1);

    const QDBusConnection noBus(QString::fromUtf8("theme-test-nobus"));
    ThemeSync themeSync(noBus);
    int themeSignals = 0;
    bool lastSignalDark = false;
    QObject::connect(&themeSync, &ThemeSync::themeChanged, &themeSync, [&](bool isDark) {
      ++themeSignals;
      lastSignalDark = isDark;
    });
    themeSync.applyInitialTheme();
    CHECK(themeSync.lastPortalScheme() == SystemColorScheme::Unknown);
    CHECK(!themeSync.isUsingFallbackDarkPalette());

    AppletStateModel model;
    model.setDaemonAvailable(true);
    model.setAdapters(
        {AdapterSnapshot{.path = "/org/bluez/hci0", .address = "AA:BB:CC:DD:EE:FF", .alias = "hci0", .powered = true}}
    );
    model.setDevices({DeviceSnapshot{
        .path = "/org/bluez/hci0/dev_11_22_33_44_55_66",
        .adapterPath = "/org/bluez/hci0",
        .address = "11:22:33:44:55:66",
        .alias = "Headphones",
        .paired = true,
        .connected = true,
    }});

    MainWindow win(false);
    win.renderModel(model);
    win.showBanner(QString::fromUtf8("Error notice"), true);

    QLabel* bannerLbl = nullptr;
    for (auto* lbl : win.findChildren<QLabel*>()) {
      if (lbl->text() == QString::fromUtf8("Error notice")) {
        bannerLbl = lbl;
        break;
      }
    }
    CHECK(bannerLbl != nullptr);
    CHECK(bannerLbl->styleSheet().contains(QString::fromUtf8("#111111")));

    // Portal switches to dark via SettingChanged -> fallback dark palette applied, banner & DeviceRowWidget update
    // live.
    CHECK(
        QMetaObject::invokeMethod(
            &themeSync, "onPortalSettingChanged", Qt::DirectConnection,
            Q_ARG(QString, QString::fromUtf8("org.freedesktop.appearance")),
            Q_ARG(QString, QString::fromUtf8("color-scheme")), Q_ARG(QDBusVariant, QDBusVariant(QVariant(1U)))
        )
    );
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(themeSync.isUsingFallbackDarkPalette());
    CHECK(isDarkPalette(QApplication::palette()));
    CHECK(lastSignalDark);
    CHECK(bannerLbl->styleSheet().contains(QString::fromUtf8("#f1f5f9")));

    // Switch banner to info style while dark, then invoke portal SettingChanged to PreferLight.
    win.showBanner(QString::fromUtf8("Info notice"), false);
    CHECK(bannerLbl->styleSheet().contains(QString::fromUtf8("#f1f5f9")));

    // Unrelated portal key is ignored.
    CHECK(
        QMetaObject::invokeMethod(
            &themeSync, "onPortalSettingChanged", Qt::DirectConnection,
            Q_ARG(QString, QString::fromUtf8("org.freedesktop.appearance")),
            Q_ARG(QString, QString::fromUtf8("accent")), Q_ARG(QDBusVariant, QDBusVariant(QVariant(1U)))
        )
    );
    CHECK(themeSync.isUsingFallbackDarkPalette());

    // Portal SettingChanged back to PreferLight (2) restores light palette and refreshes UI.
    CHECK(
        QMetaObject::invokeMethod(
            &themeSync, "onPortalSettingChanged", Qt::DirectConnection,
            Q_ARG(QString, QString::fromUtf8("org.freedesktop.appearance")),
            Q_ARG(QString, QString::fromUtf8("color-scheme")), Q_ARG(QDBusVariant, QDBusVariant(QVariant(2U)))
        )
    );
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!themeSync.isUsingFallbackDarkPalette());
    CHECK(!isDarkPalette(QApplication::palette()));
    CHECK(!lastSignalDark);
    CHECK(bannerLbl->styleSheet().contains(QString::fromUtf8("#111111")));

    // QStyleHints::colorSchemeChanged signal path + session bus query path
    if (auto* hints = QGuiApplication::styleHints(); hints != nullptr) {
      Q_EMIT hints->colorSchemeChanged(Qt::ColorScheme::Dark);
      Q_EMIT hints->colorSchemeChanged(Qt::ColorScheme::Light);
    }
    if (const auto sessBus = QDBusConnection::sessionBus(); sessBus.isConnected()) {
      ThemeSync busSync(sessBus);
      busSync.applyInitialTheme();
    }
    CHECK(qobject_cast<ThemeSync*>(&themeSync) == &themeSync);

    // Explicit ThemeChange event also handled cleanly without crashing.
    QEvent themeEv(QEvent::ThemeChange);
    QApplication::sendEvent(&win, &themeEv);
    if (auto* row = win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"))) {
      QApplication::sendEvent(row, &themeEv);
    }

    ::unsetenv("BSDBLUEZ_APPLET_DEBUG");
    QApplication::setPalette(origAppPal);
  }

  void testAudioProfileSwitchingUiAndRouter() {
    // 1. PulseAudioRouter A2DP <-> HFP <-> Off routing, move-before-unload ordering, 350ms settle timer, & clean
    //    module unloading
    std::vector<QStringList> pactlCalls;
    QString probedPath;
    int nextModId = 100;
    PulseAudioRouter router(
        [&](const QString& dspPath) {
          probedPath = dspPath;
          return true;
        },
        [&](const QStringList& args, QString* stdOut, QString* /*stdErr*/) {
          pactlCalls.push_back(args);
          const QString joined = args.join(QChar::fromLatin1(' '));
          if (joined == QString::fromUtf8("get-default-sink") && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("oss_output.dsp0");
          } else if (joined == QString::fromUtf8("get-default-source") && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("oss_input.dsp1");
          } else if (joined == QString::fromUtf8("list short sink-inputs") && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("41\t0\t1\tprotocol-native.c\n");
          } else if (joined == QString::fromUtf8("list short source-outputs") && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("52\t0\t1\tprotocol-native.c\n");
          } else if (args.contains(QString::fromUtf8("load-module")) && stdOut != nullptr) {
            *stdOut = QString::number(nextModId++);
          }
          return true;
        },
        5
    );

    // A2DP Sink: polls /dev/dsp.bta2dp, rate=48000, channels=2, record=0, audio-headphones, no source_name
    router.syncAudioRoute(
        AudioRouteTarget{
            .deviceName = "AirPods Pro 2",
            .profile = "a2dp_sink",
            .dspDevice = "/dev/dsp.bta2dp",
            .sampleRate = 48000U,
            .channels = 2U,
        }
    );
    CHECK(router.isRouted());
    CHECK(probedPath == QString::fromUtf8("/dev/dsp.bta2dp"));
    bool sawA2dpLoad = false;
    for (const auto& call : pactlCalls) {
      if (call.contains(QString::fromUtf8("load-module"))) {
        sawA2dpLoad = true;
        CHECK(call.contains(QString::fromUtf8("device=/dev/dsp.bta2dp")));
        CHECK(call.contains(QString::fromUtf8("rate=48000")));
        CHECK(call.contains(QString::fromUtf8("channels=2")));
        CHECK(call.contains(QString::fromUtf8("record=0")));
        CHECK(call.join(' ').contains(QString::fromUtf8("audio-headphones")));
        CHECK(!call.join(' ').contains(QString::fromUtf8("source_name=")));
      }
      CHECK(!call.contains(QString::fromUtf8("set-default-source")));
    }
    CHECK(sawA2dpLoad);

    // Switch A2DP -> HFP: moves sink-inputs to fallback BEFORE unloading module 100, waits 350ms settle timer,
    // THEN loads /dev/dsp.bthfp with rate=16000 channels=1 audio-headset.
    pactlCalls.clear();
    router.syncAudioRoute(
        AudioRouteTarget{
            .deviceName = "AirPods Pro 2",
            .profile = "hfp_hf",
            .dspDevice = "/dev/dsp.bthfp",
            .sampleRate = 16000U,
            .channels = 1U,
        }
    );
    CHECK(!router.isRouted());
    std::optional<std::size_t> moveFallbackIdx;
    std::optional<std::size_t> unloadIdx;
    for (std::size_t i = 0U; i < pactlCalls.size(); ++i) {
      if (pactlCalls[i]
          == QStringList{
              QString::fromUtf8("move-sink-input"), QString::fromUtf8("41"), QString::fromUtf8("oss_output.dsp0")
          }) {
        moveFallbackIdx = i;
      }
      if (pactlCalls[i] == QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("100")}) {
        unloadIdx = i;
      }
      CHECK(!pactlCalls[i].contains(QString::fromUtf8("load-module")));
    }
    CHECK(moveFallbackIdx.has_value() && unloadIdx.has_value() && *moveFallbackIdx < *unloadIdx);

    QElapsedTimer switchWait;
    switchWait.start();
    while (!router.isRouted() && switchWait.elapsed() < 1500) {
      QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    CHECK(router.isRouted());
    CHECK(probedPath == QString::fromUtf8("/dev/dsp.bthfp"));
    std::optional<std::size_t> loadIdx;
    for (std::size_t i = 0U; i < pactlCalls.size(); ++i) {
      if (pactlCalls[i].contains(QString::fromUtf8("load-module"))) {
        loadIdx = i;
        CHECK(pactlCalls[i].contains(QString::fromUtf8("device=/dev/dsp.bthfp")));
        CHECK(pactlCalls[i].contains(QString::fromUtf8("rate=16000")));
        CHECK(pactlCalls[i].contains(QString::fromUtf8("channels=1")));
        CHECK(pactlCalls[i].contains(QString::fromUtf8("source_name=bsdbluez_headset_mic")));
        CHECK(pactlCalls[i].join(' ').contains(QString::fromUtf8("audio-headset")));
      }
    }
    CHECK(loadIdx.has_value() && *loadIdx > *unloadIdx);

    // Switch HFP -> off: moves streams to fallback BEFORE unloading module 101.
    pactlCalls.clear();
    router.syncAudioRoute(AudioRouteTarget{.deviceName = "AirPods Pro 2", .profile = "off"});
    CHECK(!router.isRouted());
    std::optional<std::size_t> offMoveSinkIdx;
    std::optional<std::size_t> offMoveSrcIdx;
    std::optional<std::size_t> offUnloadIdx;
    for (std::size_t i = 0U; i < pactlCalls.size(); ++i) {
      if (pactlCalls[i]
          == QStringList{
              QString::fromUtf8("move-sink-input"), QString::fromUtf8("41"), QString::fromUtf8("oss_output.dsp0")
          }) {
        offMoveSinkIdx = i;
      }
      if (pactlCalls[i]
          == QStringList{
              QString::fromUtf8("move-source-output"), QString::fromUtf8("52"), QString::fromUtf8("oss_input.dsp1")
          }) {
        offMoveSrcIdx = i;
      }
      if (pactlCalls[i] == QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("101")}) {
        offUnloadIdx = i;
      }
    }
    CHECK(offMoveSinkIdx.has_value() && offMoveSrcIdx.has_value() && offUnloadIdx.has_value());
    CHECK(*offMoveSinkIdx < *offUnloadIdx && *offMoveSrcIdx < *offUnloadIdx);

    // 2. DeviceRowWidget & MainWindow & AppletController audio profile/codec UI controls
    AppletStateModel model;
    FakeBluetoothClient client;
    client.m_adapters.push_back(
        AdapterSnapshot{
            .path = "/org/bluez/hci0",
            .address = "B0:60:88:AE:1B:C1",
            .name = "flowx13",
            .alias = "flowx13",
            .powered = true,
        }
    );
    client.m_devices.push_back(
        DeviceSnapshot{
            .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
            .adapterPath = "/org/bluez/hci0",
            .address = "6C:12:70:1E:F8:90",
            .name = "AirPods Pro 2",
            .alias = "AirPods Pro 2",
            .paired = true,
            .bonded = true,
            .connected = true,
            .uuids = {"0000110b-0000-1000-8000-00805f9b34fb", "0000111e-0000-1000-8000-00805f9b34fb"},
            .availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"},
            .activeAudioProfile = "a2dp_sink",
            .availableAudioCodecs = {"aac", "sbc"},
            .activeAudioCodec = "aac",
            .audioQuality = "high",
            .audioDspDevice = "/dev/dsp.bta2dp",
            .audioSampleRate = 48000U,
            .audioChannels = 2U,
        }
    );
    MainWindow win;
    AppletController ctrl(&model, &client, nullptr, nullptr, nullptr, &win, &router);
    ctrl.start(false);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(router.isRouted());

    auto* row = win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    CHECK(row != nullptr);
    CHECK(row->audioProfileCount() == 3);
    CHECK(row->audioCodecCount() == 6);
    CHECK(row->selectedAudioProfile() == QString::fromUtf8("a2dp_sink"));
    CHECK(row->selectedAudioCodec() == QString::fromUtf8("aac:high"));

    row->selectAudioCodec(QString::fromUtf8("sbc"), QString::fromUtf8("medium"));
    CHECK(!client.m_audioCodecCalls.empty());
    CHECK(client.m_audioCodecCalls.back()[1] == QString::fromUtf8("sbc"));
    CHECK(client.m_audioCodecCalls.back()[2] == QString::fromUtf8("medium"));

    row = win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    CHECK(row != nullptr);
    row->selectAudioProfile(QString::fromUtf8("hfp_hf"));
    CHECK(!client.m_audioProfileCalls.empty());
    CHECK(client.m_audioProfileCalls.back().second == QString::fromUtf8("hfp_hf"));

    row = win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    CHECK(row != nullptr);
    CHECK(row->audioCodecCount() == 2);
    CHECK(row->selectedAudioProfile() == QString::fromUtf8("hfp_hf"));
    row->selectAudioCodec(QString::fromUtf8("cvsd"), QString::fromUtf8("medium"));
    CHECK(client.m_audioCodecCalls.back()[1] == QString::fromUtf8("cvsd"));
  }

  void testMultiDeviceControllerAndRouterEdgeCases() {
    // 1. AppletController::syncViews prefers active Audio1 device over an earlier connected device with profile="off".
    std::vector<QStringList> pactlCalls;
    QString probedPath;
    int nextModId = 200;
    PulseAudioRouter router(
        [&](const QString& dspPath) {
          probedPath = dspPath;
          return true;
        },
        [&](const QStringList& args, QString* stdOut, QString* /*stdErr*/) {
          pactlCalls.push_back(args);
          if (args.contains(QString::fromUtf8("get-default-sink")) && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("oss_output.dsp0");
          } else if (args.contains(QString::fromUtf8("get-default-source")) && stdOut != nullptr) {
            *stdOut = QString::fromUtf8("oss_input.dsp1");
          } else if (args.contains(QString::fromUtf8("load-module")) && stdOut != nullptr) {
            *stdOut = QString::number(nextModId++);
          }
          return true;
        },
        5
    );

    AppletStateModel model;
    FakeBluetoothClient client;
    client.m_adapters.push_back(
        AdapterSnapshot{
            .path = "/org/bluez/hci0",
            .address = "B0:60:88:AE:1B:C1",
            .name = "flowx13",
            .alias = "flowx13",
            .powered = true,
        }
    );
    DeviceSnapshot offDev{
        .path = "/org/bluez/hci0/dev_11_22_33_44_55_66",
        .adapterPath = "/org/bluez/hci0",
        .address = "11:22:33:44:55:66",
        .name = "First Headset",
        .alias = "First Headset",
        .paired = true,
        .bonded = true,
        .connected = true,
        .uuids = {"0000110b-0000-1000-8000-00805f9b34fb"},
        .availableAudioProfiles = {"a2dp_sink", "off"},
        .activeAudioProfile = "off",
        .audioDspDevice = "",
    };
    DeviceSnapshot activeDev{
        .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
        .adapterPath = "/org/bluez/hci0",
        .address = "6C:12:70:1E:F8:90",
        .name = "Second Headset",
        .alias = "Second Headset",
        .paired = true,
        .bonded = true,
        .connected = true,
        .uuids = {"0000110b-0000-1000-8000-00805f9b34fb", "0000111e-0000-1000-8000-00805f9b34fb"},
        .availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"},
        .activeAudioProfile = "a2dp_sink",
        .availableAudioCodecs = {"aac", "sbc"},
        .activeAudioCodec = "aac",
        .audioQuality = "high",
        .audioDspDevice = "/dev/dsp.bta2dp",
        .audioSampleRate = 48000U,
        .audioChannels = 2U,
    };
    client.m_devices = {offDev, activeDev};

    MainWindow win;
    AppletController ctrl(&model, &client, nullptr, nullptr, nullptr, &win, &router);
    ctrl.start(false);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(router.isRouted());
    CHECK(probedPath == QString::fromUtf8("/dev/dsp.bta2dp"));

    // Turning off second device tears down routing cleanly.
    activeDev.activeAudioProfile = "off";
    activeDev.audioDspDevice.clear();
    activeDev.audioSampleRate = 0U;
    activeDev.audioChannels = 0U;
    Q_EMIT client.deviceUpdated(activeDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!router.isRouted());

    // Activating first device routes it cleanly.
    offDev.activeAudioProfile = "a2dp_sink";
    offDev.audioDspDevice = "/dev/dsp.bta2dp";
    offDev.audioSampleRate = 48000U;
    offDev.audioChannels = 2U;
    Q_EMIT client.deviceUpdated(offDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(router.isRouted());

    // Error banner from PulseAudioRouter or SetProfile must NOT be cleared by unrelated deviceUpdated (RSSI/Battery1).
    Q_EMIT router.audioRouteChanged(QString::fromUtf8("PulseAudio route failed"), true);
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("PulseAudio route failed"));
    offDev.rssi = static_cast<std::int16_t>(-49);
    offDev.batteryPct = static_cast<std::uint8_t>(82);
    Q_EMIT client.deviceUpdated(offDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("PulseAudio route failed"));

    Q_EMIT client.operationFailed(QString::fromUtf8("SetProfile failed"));
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("SetProfile failed"));
    activeDev.rssi = static_cast<std::int16_t>(-60);
    Q_EMIT client.deviceUpdated(activeDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("SetProfile failed"));

    // 2. PulseAudioRouter rejects non-integer/negative pactl load-module stdout and never unloads module 0.
    for (const QString& badOutput : {QString::fromUtf8(""), QString::fromUtf8("not-an-id"), QString::fromUtf8("-3")}) {
      std::vector<QStringList> badCalls;
      bool sawErr = false;
      {
        PulseAudioRouter badIdRouter(
            [](const QString&) { return true; },
            [&](const QStringList& args, QString* stdOut, QString* /*stdErr*/) {
              badCalls.push_back(args);
              if (args.contains(QString::fromUtf8("load-module")) && stdOut != nullptr) {
                *stdOut = badOutput;
              }
              return true;
            },
            5
        );
        QObject::connect(&badIdRouter, &PulseAudioRouter::audioRouteChanged, [&](const QString&, bool isError) {
          if (isError) {
            sawErr = true;
          }
        });
        badIdRouter.syncAudioRoute(
            AudioRouteTarget{
                .deviceName = "BadIdHeadset",
                .profile = "a2dp_sink",
                .dspDevice = "/dev/dsp.bta2dp",
                .sampleRate = 48000U,
                .channels = 2U,
            }
        );
        CHECK(sawErr);
        CHECK(!badIdRouter.isRouted());
        badIdRouter.onAudioDeviceDisconnected();
      }
      for (const auto& c : badCalls) {
        CHECK(c != (QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("0")}));
        CHECK(!c.contains(QString::fromUtf8("set-default-sink")));
      }
    }

    // 3. Repeated syncAudioRoute with same target while polling does NOT reset m_attempts.
    int probeCalls = 0;
    bool timedOutErr = false;
    QString timeoutMsg;
    PulseAudioRouter pollRouter(
        [&](const QString&) {
          ++probeCalls;
          return false;
        },
        [](const QStringList&, QString*, QString*) { return true; }, 5
    );
    QObject::connect(&pollRouter, &PulseAudioRouter::audioRouteChanged, [&](const QString& msg, bool isError) {
      if (isError) {
        timedOutErr = true;
        timeoutMsg = msg;
      }
    });
    const AudioRouteTarget pendingTarget{
        .deviceName = "SlowHeadset",
        .profile = "hfp_hf",
        .dspDevice = "/dev/dsp.bthfp",
        .sampleRate = 16000U,
        .channels = 1U,
    };
    pollRouter.syncAudioRoute(pendingTarget);
    // Repeatedly re-sync same target while timer is active; timeout must still trigger after 20 attempts.
    QElapsedTimer elapsed;
    elapsed.start();
    while (!timedOutErr && elapsed.elapsed() < 3000) {
      QApplication::processEvents(QEventLoop::AllEvents, 10);
      if (!timedOutErr) {
        pollRouter.syncAudioRoute(pendingTarget);
      }
    }
    CHECK(timedOutErr);
    CHECK(timeoutMsg.contains(QString::fromUtf8("was not ready in time")));
    CHECK(probeCalls == 20);

    // 4. Idempotent reuse of already-loaded A2DP and HFP module-oss (e.g. loaded by noctalia) without unload/reload,
    //    plus move-streams-before-unload when replacing a mismatched existing module.
    {
      std::vector<QStringList> idemCalls;
      QString mockModules = QString::fromUtf8(
          "42\tmodule-oss\tdevice=/dev/dsp.bta2dp sink_name=bsdbluez_headset "
          "sink_properties='device.description=\"AirPods Pro 2\" device.icon_name=audio-headphones' "
          "rate=48000 channels=2 record=0\n"
      );
      PulseAudioRouter idemRouter(
          [](const QString&) { return true; },
          [&](const QStringList& args, QString* stdOut, QString* /*stdErr*/) {
            idemCalls.push_back(args);
            const QString joined = args.join(QChar::fromLatin1(' '));
            if (joined == QString::fromUtf8("get-default-sink") && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("oss_output.dsp0");
            } else if (joined == QString::fromUtf8("get-default-source") && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("oss_input.dsp1");
            } else if (joined == QString::fromUtf8("list short modules") && stdOut != nullptr) {
              *stdOut = mockModules;
            } else if (joined == QString::fromUtf8("list short sink-inputs") && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("71\t0\t1\tprotocol-native.c\n");
            } else if (joined == QString::fromUtf8("list short source-outputs") && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("81\t0\t1\tprotocol-native.c\n");
            } else if (args.startsWith(QString::fromUtf8("load-module")) && stdOut != nullptr) {
              *stdOut = QString::fromUtf8("99");
            }
            return true;
          },
          5
      );
      idemRouter.syncAudioRoute(
          AudioRouteTarget{
              .deviceName = "AirPods Pro 2",
              .profile = "a2dp_sink",
              .dspDevice = "/dev/dsp.bta2dp",
              .sampleRate = 48000U,
              .channels = 2U,
          }
      );
      CHECK(idemRouter.isRouted());
      CHECK(std::ranges::none_of(idemCalls, [](const QStringList& c) {
        return c.contains(QString::fromUtf8("unload-module")) || c.contains(QString::fromUtf8("load-module"));
      }));
      CHECK(std::ranges::any_of(idemCalls, [](const QStringList& c) {
        return c == QStringList{QString::fromUtf8("set-default-sink"), QString::fromUtf8("bsdbluez_headset")};
      }));
      CHECK(std::ranges::any_of(idemCalls, [](const QStringList& c) {
        return c
            == QStringList{
                QString::fromUtf8("move-sink-input"), QString::fromUtf8("71"), QString::fromUtf8("bsdbluez_headset")
            };
      }));
      idemRouter.onAudioDeviceDisconnected();
      CHECK(!idemRouter.isRouted());
      CHECK(std::ranges::any_of(idemCalls, [](const QStringList& c) {
        return c == QStringList{QString::fromUtf8("unload-module"), QString::fromUtf8("42")};
      }));

      // Identical HFP module reuse
      idemCalls.clear();
      mockModules = QString::fromUtf8(
          "43\tmodule-oss\tdevice=/dev/dsp.bthfp sink_name=bsdbluez_headset source_name=bsdbluez_headset_mic "
          "rate=16000 channels=1\n"
      );
      idemRouter.syncAudioRoute(
          AudioRouteTarget{
              .deviceName = "AirPods Pro 2",
              .profile = "hfp_hf",
              .dspDevice = "/dev/dsp.bthfp",
              .sampleRate = 16000U,
              .channels = 1U,
          }
      );
      CHECK(idemRouter.isRouted());
      CHECK(std::ranges::none_of(idemCalls, [](const QStringList& c) {
        return c.contains(QString::fromUtf8("unload-module")) || c.contains(QString::fromUtf8("load-module"));
      }));
      CHECK(std::ranges::any_of(idemCalls, [](const QStringList& c) {
        return c
            == QStringList{
                QString::fromUtf8("move-source-output"), QString::fromUtf8("81"),
                QString::fromUtf8("bsdbluez_headset_mic")
            };
      }));

      // Cancel active profile switch during 350ms settle timer -> stays unrouted and never loads HFP.
      idemCalls.clear();
      idemRouter.syncAudioRoute(
          AudioRouteTarget{
              .deviceName = "AirPods Pro 2",
              .profile = "a2dp_sink",
              .dspDevice = "/dev/dsp.bta2dp",
              .sampleRate = 48000U,
              .channels = 2U,
          }
      );
      CHECK(!idemRouter.isRouted());
      idemRouter.syncAudioRoute(AudioRouteTarget{.deviceName = "AirPods Pro 2", .profile = "off"});
      QElapsedTimer cancelWait;
      cancelWait.start();
      while (cancelWait.elapsed() < 420) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
      }
      CHECK(!idemRouter.isRouted());
      CHECK(std::ranges::none_of(idemCalls, [](const QStringList& c) {
        return c.contains(QString::fromUtf8("load-module"));
      }));
    }
  }

} // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  testIconRenderer();
  testWidgetsAndDialogs();
  testControllerFourWorkflows();
  testCliBinaryHelpAndVersion();
  testPulseAudioRouter();
  testThemeSupport();
  testAudioProfileSwitchingUiAndRouter();
  testMultiDeviceControllerAndRouterEdgeCases();
  (void)std::printf("test_applet_ui: ALL PASSED\n");
  return 0;
}

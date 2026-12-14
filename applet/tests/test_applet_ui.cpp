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
#include <QMouseEvent>
#include <QPair>
#include <QPalette>
#include <QProcess>
#include <QPushButton>
#include <QString>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTimer>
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
      ++m_startDiscoveryCount;
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.discovering = true;
          Q_EMIT adapterUpdated(ad);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Scanning for nearby Bluetooth devices..."));
    }

    void stopDiscovery(const QString& adapterPath) override {
      ++m_stopDiscoveryCount;
      for (auto& ad : m_adapters) {
        if (ad.path == adapterPath.toStdString()) {
          ad.discovering = false;
          Q_EMIT adapterUpdated(ad);
        }
      }
      Q_EMIT operationSucceeded(QString::fromUtf8("Bluetooth scan stopped."));
    }

    void connectDevice(const QString& devicePath) override {
      m_connectCalls.push_back(devicePath);
      if (m_deferConnect) {
        return;
      }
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

    void cancelConnect(const QString& devicePath) override {
      ++m_cancelCount;
      m_cancelConnectCalls.push_back(devicePath);
      Q_EMIT operationSucceeded(QString::fromUtf8("Connection canceled."));
    }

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
    bool m_deferConnect = false;
    int m_refreshCount = 0;
    int m_cancelCount = 0;
    int m_startDiscoveryCount = 0;
    int m_stopDiscoveryCount = 0;
    std::vector<AdapterSnapshot> m_adapters;
    std::vector<DeviceSnapshot> m_devices;
    std::vector<QString> m_connectCalls;
    std::vector<QString> m_cancelConnectCalls;
    std::vector<QPair<QString, QString>> m_audioProfileCalls;
    std::vector<std::array<QString, 3>> m_audioCodecCalls;
  };

  void testIconRenderer() {
    const auto isAchromaticImage = [](const QImage& img, bool* sawOpaque = nullptr) {
      bool any = false;
      for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
          const QColor c = img.pixelColor(x, y);
          if (c.alpha() == 0) {
            continue;
          }
          any = true;
          if (c.red() != c.green() || c.green() != c.blue()) {
            return false;
          }
        }
      }
      if (sawOpaque != nullptr) {
        *sawOpaque = any;
      }
      return any;
    };

    for (const TrayVisualState st : {
             TrayVisualState::Unavailable,
             TrayVisualState::Disabled,
             TrayVisualState::Ready,
             TrayVisualState::Discovering,
             TrayVisualState::Connected,
         }) {
      for (const TrayIconStyle style : {
               TrayIconStyle::Auto,
               TrayIconStyle::Monochrome,
               TrayIconStyle::MonochromeLight,
               TrayIconStyle::MonochromeDark,
               TrayIconStyle::Color,
           }) {
        const QImage img = renderBluetoothImage(st, 22, style, true);
        CHECK(img.width() == 22 && img.height() == 22);
        const auto pixs = renderTraySniPixmaps(st, style, style != TrayIconStyle::MonochromeDark);
        CHECK(pixs.size() == 2);
        CHECK(pixs[0].width == 22 && pixs[0].height == 22);
        CHECK(pixs[0].data.size() == qsizetype{22} * qsizetype{22} * 4);
        CHECK(pixs[1].width == 48 && pixs[1].height == 48);
        CHECK(pixs[1].data.size() == qsizetype{48} * qsizetype{48} * 4);
        const QIcon icon = buildWindowIcon(st, style, true);
        CHECK(!icon.isNull());

        if (style != TrayIconStyle::Color) {
          CHECK(isAchromaticImage(img));
        }
      }
    }

    // Light vs Dark monochrome luminance difference and Color non-achromatic check.
    const QImage monoLight =
        renderBluetoothImage(TrayVisualState::Connected, 22, TrayIconStyle::MonochromeLight, false);
    const QImage monoDark = renderBluetoothImage(TrayVisualState::Connected, 22, TrayIconStyle::MonochromeDark, true);
    CHECK(isAchromaticImage(monoLight));
    CHECK(isAchromaticImage(monoDark));
    bool foundLightPx = false;
    bool foundDarkPx = false;
    for (int y = 0; y < 22; ++y) {
      for (int x = 0; x < 22; ++x) {
        if (monoLight.pixelColor(x, y).alpha() > 200 && monoLight.pixelColor(x, y).red() >= 0xD0) {
          foundLightPx = true;
        }
        if (monoDark.pixelColor(x, y).alpha() > 200 && monoDark.pixelColor(x, y).red() <= 0x40) {
          foundDarkPx = true;
        }
      }
    }
    CHECK(foundLightPx && foundDarkPx);
    CHECK(!isAchromaticImage(renderBluetoothImage(TrayVisualState::Connected, 22, TrayIconStyle::Color, true)));

    // Verify SniService style/theme changes emit NewIcon and Monochrome sets empty IconName.
    AppletStateModel sniModel;
    const QDBusConnection sniNoBus(QString::fromUtf8("test-sni-style-nobus"));
    SniService sni(&sniModel, sniNoBus);
    sni.setIconStyle(TrayIconStyle::Color);
    CHECK(sni.iconStyle() == TrayIconStyle::Color);
    CHECK(sni.iconName() == QString::fromUtf8("bluetooth-offline"));
    sni.setIconStyle(TrayIconStyle::Monochrome);
    CHECK(sni.iconName().isEmpty());
    sni.setDarkTheme(false);
    CHECK(!sni.isDarkTheme());
    sni.setIconStyle(TrayIconStyle::Auto);
    CHECK(sni.iconName().isEmpty() || sni.iconName().contains(QString::fromUtf8("symbolic")));

    // Verify QSettings persistence round-trip in isolated temporary INI file.
    QTemporaryDir iniDir;
    CHECK(iniDir.isValid());
    const QString iniPath = iniDir.filePath(QString::fromUtf8("settings.ini"));
    CHECK(loadTrayIconStyleSetting(iniPath) == TrayIconStyle::Auto);
    saveTrayIconStyleSetting(TrayIconStyle::MonochromeLight, iniPath);
    CHECK(loadTrayIconStyleSetting(iniPath) == TrayIconStyle::MonochromeLight);
    saveTrayIconStyleSetting(TrayIconStyle::Color, iniPath);
    CHECK(loadTrayIconStyleSetting(iniPath) == TrayIconStyle::Color);
    const QByteArray prevXdgConfig = qgetenv("XDG_CONFIG_HOME");
    const bool hadPrevXdg = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", iniDir.path().toUtf8());
    saveTrayIconStyleSetting(TrayIconStyle::Monochrome);
    CHECK(loadTrayIconStyleSetting() == TrayIconStyle::Monochrome);
    if (hadPrevXdg) {
      qputenv("XDG_CONFIG_HOME", prevXdgConfig);
    } else {
      qunsetenv("XDG_CONFIG_HOME");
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
    AppletController controller(&model, &client, &agent, &sni, &menu, &window, noBus);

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

    // 2. Scan workflow via MainWindow Scan button + DBusMenu ToggleScan (window open starts scanning).
    CHECK(model.activeAdapter()->discovering);
    window.triggerScanToggle();
    CHECK(!model.activeAdapter()->discovering);
    controller.handleMenuAction(MenuActionKind::ToggleScan, {});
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

  void testHideStopsScanning() {
    // Requirement 1: Opening/activating the window starts periodic scanning; minimizing,
    // hiding to tray, closing, or clicking Quit stops discovery immediately.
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

    MainWindow window(false);
    const QDBusConnection noBus(QString::fromUtf8("test-hide-nobus"));
    SniService sni(&model, noBus);
    DbusMenuService menu(&model, noBus);
    BluezAgent agent(noBus);
    AppletController controller(&model, &client, &agent, &sni, &menu, &window, noBus);
    controller.setPeriodicScanIntervalMs(25);
    int persistedCount = 0;
    TrayIconStyle lastPersisted = TrayIconStyle::Auto;
    controller.setTrayIconStylePersister([&](TrayIconStyle st) {
      ++persistedCount;
      lastPersisted = st;
    });
    controller.start(false);
    CHECK(!model.activeAdapter()->discovering);

    const auto findButton = [](MainWindow& w, const char* text) -> QPushButton* {
      for (auto* btn : w.findChildren<QPushButton*>()) {
        if (btn != nullptr && btn->text() == QString::fromUtf8(text)) {
          return btn;
        }
      }
      return nullptr;
    };
    const auto openExpectAutoScan = [&] {
      window.show();
      QApplication::processEvents(QEventLoop::AllEvents, 20);
      CHECK(window.isScanWindowActive());
      CHECK(model.activeAdapter()->discovering);
    };

    // 1. Opening window starts discovery automatically; Hide-to-Tray stops discovery.
    openExpectAutoScan();
    QPushButton* hideBtn = findButton(window, "Hide to Tray");
    CHECK(hideBtn != nullptr);
    hideBtn->click();
    CHECK(!window.isVisible());
    CHECK(!window.isScanWindowActive());
    CHECK(!model.activeAdapter()->discovering);

    // 2. Applet-mode Quit hides to tray and stops discovery without quitting.
    int quits = 0;
    QObject::connect(&controller, &AppletController::quitRequested, &controller, [&] { ++quits; });
    window.setAppletMode(true);
    openExpectAutoScan();
    QPushButton* quitBtn = findButton(window, "Quit");
    CHECK(quitBtn != nullptr);
    quitBtn->click();
    CHECK(!window.isVisible());
    CHECK(!model.activeAdapter()->discovering);
    CHECK(quits == 0);

    // 3. Minimizing window stops discovery; un-minimizing resumes discovery.
    openExpectAutoScan();
    window.setWindowState(Qt::WindowMinimized);
    QEvent minEv(QEvent::WindowStateChange);
    QApplication::sendEvent(&window, &minEv);
    CHECK(!window.isScanWindowActive());
    CHECK(!model.activeAdapter()->discovering);

    window.setWindowState(Qt::WindowNoState);
    QEvent restoreEv(QEvent::WindowStateChange);
    QApplication::sendEvent(&window, &restoreEv);
    CHECK(window.isScanWindowActive());
    CHECK(model.activeAdapter()->discovering);

    // 4. Periodic timer re-triggers scanning after an inquiry cycle completes while open.
    const int startsBeforePeriodic = client.m_startDiscoveryCount;
    client.m_adapters[0].discovering = false;
    Q_EMIT client.adapterUpdated(client.m_adapters[0]);
    CHECK(!model.activeAdapter()->discovering);
    QElapsedTimer waitTimer;
    waitTimer.start();
    while (!model.activeAdapter()->discovering && waitTimer.elapsed() < 400) {
      QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    CHECK(model.activeAdapter()->discovering);
    CHECK(client.m_startDiscoveryCount > startsBeforePeriodic);

    // 5. Window close hides to tray and stops discovery; no periodic restart while hidden.
    window.setAppletMode(false);
    QCloseEvent closeEv;
    QApplication::sendEvent(&window, &closeEv);
    CHECK(!window.isVisible());
    CHECK(!model.activeAdapter()->discovering);
    const int startsWhileHidden = client.m_startDiscoveryCount;
    QElapsedTimer quietTimer;
    quietTimer.start();
    while (quietTimer.elapsed() < 75) {
      QApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    CHECK(client.m_startDiscoveryCount == startsWhileHidden);

    // 6. Tray-icon toggle opens (starts scanning) and hides (stops discovery).
    controller.toggleWindow();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(window.isVisible());
    CHECK(model.activeAdapter()->discovering);
    controller.toggleWindow();
    CHECK(!window.isVisible());
    CHECK(!model.activeAdapter()->discovering);

    // 7. Manual Stop/Scan toggle, OpenWindow/toggleWindow from minimized state, MenuActionKind coverage, and Quit.
    openExpectAutoScan();
    window.triggerScanToggle();
    CHECK(!model.activeAdapter()->discovering);
    window.triggerScanToggle();
    CHECK(model.activeAdapter()->discovering);

    window.setWindowState(Qt::WindowMinimized);
    QEvent minEv2(QEvent::WindowStateChange);
    QApplication::sendEvent(&window, &minEv2);
    controller.toggleWindow();
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!window.isMinimized());

    window.setWindowState(Qt::WindowMinimized);
    QEvent minEv3(QEvent::WindowStateChange);
    QApplication::sendEvent(&window, &minEv3);
    controller.handleMenuAction(MenuActionKind::OpenWindow, {});
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!window.isMinimized());

    controller.handleMenuAction(MenuActionKind::None, {});
    controller.handleMenuAction(
        MenuActionKind::SetAudioCodec, QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"),
        QString::fromUtf8("aac:high")
    );

    auto* iconCombo = [&] -> QComboBox* {
      const auto combos = window.findChildren<QComboBox*>();
      return combos.size() >= 2 ? combos.at(1) : nullptr;
    }();
    CHECK(iconCombo != nullptr);
    iconCombo->setCurrentIndex(iconCombo->findData(static_cast<int>(TrayIconStyle::Monochrome)));
    CHECK(model.trayIconStyle() == TrayIconStyle::Monochrome);
    CHECK(sni.iconStyle() == TrayIconStyle::Monochrome);
    CHECK(persistedCount == 1);
    CHECK(lastPersisted == TrayIconStyle::Monochrome);

    controller.handleMenuAction(MenuActionKind::SetTrayIconStyle, {}, QString::fromUtf8("color"));
    CHECK(model.trayIconStyle() == TrayIconStyle::Color);
    CHECK(sni.iconStyle() == TrayIconStyle::Color);
    CHECK(window.trayIconStyle() == TrayIconStyle::Color);
    CHECK(persistedCount == 2);

    quitBtn->click();
    CHECK(!model.activeAdapter()->discovering);
    CHECK(quits == 1);
    controller.handleMenuAction(MenuActionKind::Quit, {});
    CHECK(quits == 2);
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

  void testAudioProfileSwitchingUi() {
    // DeviceRowWidget & MainWindow & AppletController audio profile/codec UI controls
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
    const QDBusConnection noBus(QString::fromUtf8("test-audio-ui-nobus"));
    AppletController ctrl(&model, &client, nullptr, nullptr, nullptr, &win, noBus);
    ctrl.start(false);
    QApplication::processEvents(QEventLoop::AllEvents, 10);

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

  void testControllerMultiDeviceAndBannerPersistence() {
    // Error banner from SetProfile must NOT be cleared by unrelated deviceUpdated (RSSI/Battery1),
    // and AppletController handles multi-device audio snapshot updates cleanly as a pure UI client.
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
    const QDBusConnection noBus(QString::fromUtf8("test-banner-nobus"));
    AppletController ctrl(&model, &client, nullptr, nullptr, nullptr, &win, noBus);
    ctrl.start(false);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(win.connectedRowCount() == 2);

    // Turning off second device updates UI cleanly without audio-router side effects.
    activeDev.activeAudioProfile = "off";
    activeDev.audioDspDevice.clear();
    activeDev.audioSampleRate = 0U;
    activeDev.audioChannels = 0U;
    Q_EMIT client.deviceUpdated(activeDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(
        win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"))->selectedAudioProfile()
        == QString::fromUtf8("off")
    );

    // Activating first device updates UI cleanly.
    offDev.activeAudioProfile = "a2dp_sink";
    offDev.audioDspDevice = "/dev/dsp.bta2dp";
    offDev.audioSampleRate = 48000U;
    offDev.audioChannels = 2U;
    Q_EMIT client.deviceUpdated(offDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(
        win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"))->selectedAudioProfile()
        == QString::fromUtf8("a2dp_sink")
    );

    // Error banner from SetProfile must NOT be cleared by unrelated deviceUpdated (RSSI/Battery1).
    Q_EMIT client.operationFailed(QString::fromUtf8("SetProfile failed"));
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("SetProfile failed"));
    activeDev.rssi = static_cast<std::int16_t>(-60);
    activeDev.batteryPct = static_cast<std::uint8_t>(82);
    Q_EMIT client.deviceUpdated(activeDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(model.statusIsError());
    CHECK(win.bannerText() == QString::fromUtf8("SetProfile failed"));

    // Display-only PairingDialog auto-dismisses when target becomes paired/removed.
    MainWindow winPair;
    winPair.show();
    const QDBusConnection pairBus(QString::fromUtf8("test-disp-pair-nobus"));
    BluezAgent agent(pairBus);
    AppletController pairCtrl(&model, &client, &agent, nullptr, nullptr, &winPair, pairBus);
    DeviceSnapshot keyDev{
        .path = "/org/bluez/hci0/dev_33_44_55_66_77_88",
        .adapterPath = "/org/bluez/hci0",
        .address = "33:44:55:66:77:88",
        .addressType = "random",
        .name = "Keychron K3",
        .alias = "Keychron K3",
        .appearance = 0x03C1U,
    };
    Q_EMIT client.deviceUpdated(keyDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    Q_EMIT agent.pairingPromptRequested(
        PairingPrompt{.kind = PairingKind::DisplayPasskey, .devicePath = keyDev.path, .passkeyText = "123456"}
    );
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(winPair.findChild<PairingDialog*>() != nullptr);
    keyDev.paired = true;
    keyDev.bonded = true;
    Q_EMIT client.deviceUpdated(keyDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(winPair.findChild<PairingDialog*>() == nullptr);

    // Repeat with deviceRemoved auto-dismiss
    Q_EMIT agent.pairingPromptRequested(
        PairingPrompt{.kind = PairingKind::DisplayPinCode, .devicePath = keyDev.path, .passkeyText = "654321"}
    );
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(winPair.findChild<PairingDialog*>() != nullptr);
    Q_EMIT client.deviceRemoved(QString::fromStdString(keyDev.path));
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(winPair.findChild<PairingDialog*>() == nullptr);
  }

  void testScanChurnPreservesClickAndStopsScan() {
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
            .discovering = true,
        }
    );
    DeviceSnapshot mouseDev{
        .path = "/org/bluez/hci0/dev_D4_36_14_C8_66_2B",
        .adapterPath = "/org/bluez/hci0",
        .address = "D4:36:14:C8:66:2B",
        .addressType = "random",
        .name = "Logi M650",
        .alias = "Logi M650",
        .appearance = 0x03C2U,
        .rssi = -58,
    };
    DeviceSnapshot otherDev{
        .path = "/org/bluez/hci0/dev_11_22_33_44_55_77",
        .adapterPath = "/org/bluez/hci0",
        .address = "11:22:33:44:55:77",
        .addressType = "random",
        .name = "Other BLE",
        .alias = "Other BLE",
        .rssi = -70,
    };
    client.m_devices = {mouseDev, otherDev};

    MainWindow win;
    const QDBusConnection noBus(QString::fromUtf8("test-scan-click-nobus"));
    BluezAgent agent(noBus);
    AppletController ctrl(&model, &client, &agent, nullptr, nullptr, &win, noBus);
    ctrl.start(true);
    QApplication::processEvents(QEventLoop::AllEvents, 20);

    const QString mousePath = QString::fromStdString(mouseDev.path);
    DeviceRowWidget* rowBefore = win.findDeviceRow(mousePath);
    CHECK(rowBefore != nullptr);
    QPushButton* connectBtn = nullptr;
    for (auto* btn : rowBefore->findChildren<QPushButton*>()) {
      if (btn != nullptr && btn->text() == QString::fromUtf8("Connect")) {
        connectBtn = btn;
        break;
      }
    }
    CHECK(connectBtn != nullptr);

    const QPoint centerPt = connectBtn->rect().center();
    const QPointF center(centerPt);
    const QPointF globalPos(connectBtn->mapToGlobal(centerPt));
    client.m_deferConnect = true;
    QMouseEvent pressEv(
        QEvent::MouseButtonPress, center, center, globalPos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier
    );
    QApplication::sendEvent(connectBtn, &pressEv);

    // Simulate live BLE RSSI PropertiesChanged churn while mouse button is held down.
    mouseDev.rssi = -55;
    Q_EMIT client.deviceUpdated(mouseDev);
    otherDev.rssi = -68;
    Q_EMIT client.deviceUpdated(otherDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Row and Connect button must survive RSSI churn in-place so release completes the click.
    CHECK(win.findDeviceRow(mousePath) == rowBefore);

    QMouseEvent releaseEv(
        QEvent::MouseButtonRelease, center, center, globalPos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier
    );
    QApplication::sendEvent(connectBtn, &releaseEv);
    QApplication::processEvents(QEventLoop::AllEvents, 20);

    CHECK(client.m_connectCalls.size() == 1U);
    CHECK(client.m_connectCalls[0] == mousePath);
    // Req 3 & 4: Connecting pauses discovery and turns Connect into an enabled Cancel button.
    CHECK(!model.activeAdapter()->discovering);
    CHECK(rowBefore->primaryButtonText() == QString::fromUtf8("Cancel"));
    CHECK(connectBtn->isEnabled());
    CHECK(win.bannerText().contains(QString::fromUtf8("Connecting to Logi M650")));

    // Unrelated "Bluetooth scan stopped." must not clear connecting state.
    Q_EMIT client.operationSucceeded(QString::fromUtf8("Bluetooth scan stopped."));
    CHECK(win.connectingDevicePath() == mousePath);
    CHECK(!model.activeAdapter()->discovering);

    // Req 4: Clicking Cancel interrupts ongoing connection, restores Connect, and resumes scanning!
    connectBtn->click();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(client.m_cancelConnectCalls.size() == 1U);
    CHECK(client.m_cancelConnectCalls[0] == mousePath);
    CHECK(win.connectingDevicePath().isEmpty());
    CHECK(rowBefore->primaryButtonText() == QString::fromUtf8("Connect"));
    CHECK(win.bannerText().contains(QString::fromUtf8("Connection canceled.")));
    CHECK(model.activeAdapter()->discovering);

    // Req 2 in UI: Newly discovered device during scan appends at the bottom of Available Devices,
    // leaving existing rows undisturbed at the top indices.
    DeviceSnapshot lateAlphaDev{
        .path = "/org/bluez/hci0/dev_00_11_22_33_44_55",
        .adapterPath = "/org/bluez/hci0",
        .address = "00:11:22:33:44:55",
        .addressType = "random",
        .name = "000 Late Discovered",
        .alias = "000 Late Discovered",
        .rssi = -50,
    };
    Q_EMIT client.deviceUpdated(lateAlphaDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(win.availableRowCount() == 3);
    CHECK(model.availableDevices().size() == 3U);
    CHECK(model.availableDevices()[0].path == mouseDev.path);
    CHECK(model.availableDevices()[1].path == otherDev.path);
    CHECK(model.availableDevices()[2].path == lateAlphaDev.path);
    CHECK(win.findDeviceRow(QString::fromStdString(lateAlphaDev.path)) != nullptr);

    // Start connect again -> pauses scan; completion (connected=true) resumes scanning while open.
    connectBtn->click();
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!model.activeAdapter()->discovering);
    mouseDev.connected = true;
    mouseDev.paired = true;
    Q_EMIT client.deviceUpdated(mouseDev);
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(win.connectingDevicePath().isEmpty());
    CHECK(win.connectedRowCount() == 1);
    CHECK(win.findDeviceRow(mousePath)->primaryButtonText() == QString::fromUtf8("Disconnect"));
    CHECK(model.activeAdapter()->discovering);

    // Verify failure clears connecting state, re-enables Connect, and resumes scanning while open.
    DeviceRowWidget* otherRow = win.findDeviceRow(QString::fromStdString(otherDev.path));
    CHECK(otherRow != nullptr);
    otherRow->clickPrimaryAction();
    QApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(!model.activeAdapter()->discovering);
    CHECK(otherRow->primaryButtonText() == QString::fromUtf8("Cancel"));
    Q_EMIT client.operationFailed(QString::fromUtf8("Timed out"));
    CHECK(win.connectingDevicePath().isEmpty());
    CHECK(otherRow->primaryButtonText() == QString::fromUtf8("Connect"));
    CHECK(model.activeAdapter()->discovering);

    // Verify operationSucceeded("Device connected."), deviceRemoved, snapshotLoaded, and offline clear connecting
    // state.
    otherRow->clickPrimaryAction();
    CHECK(win.connectingDevicePath() == QString::fromStdString(otherDev.path));
    Q_EMIT client.operationSucceeded(QString::fromUtf8("Device connected."));
    CHECK(win.connectingDevicePath().isEmpty());

    otherRow->clickPrimaryAction();
    CHECK(win.connectingDevicePath() == QString::fromStdString(otherDev.path));
    Q_EMIT client.deviceRemoved(QString::fromStdString(otherDev.path));
    CHECK(win.connectingDevicePath().isEmpty());

    DeviceRowWidget* lateRow = win.findDeviceRow(QString::fromStdString(lateAlphaDev.path));
    CHECK(lateRow != nullptr);
    lateRow->clickPrimaryAction();
    CHECK(win.connectingDevicePath() == QString::fromStdString(lateAlphaDev.path));
    Q_EMIT client.snapshotLoaded(client.m_adapters, {});
    CHECK(win.connectingDevicePath().isEmpty());

    win.hide();
  }

} // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  testIconRenderer();
  testWidgetsAndDialogs();
  testControllerFourWorkflows();
  testHideStopsScanning();
  testCliBinaryHelpAndVersion();
  testThemeSupport();
  testAudioProfileSwitchingUi();
  testControllerMultiDeviceAndBannerPersistence();
  testScanChurnPreservesClickAndStopsScan();
  (void)std::printf("test_applet_ui: ALL PASSED\n");
  return 0;
}

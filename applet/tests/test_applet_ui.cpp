/* SPDX-License-Identifier: BSD-3-Clause */
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDBusConnection>
#include <QDialog>
#include <QDialogButtonBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QString>
#include <QWidget>
#include <cstdio>
#include <cstdlib>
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

    bool m_online = true;
    int m_refreshCount = 0;
    int m_cancelCount = 0;
    std::vector<AdapterSnapshot> m_adapters;
    std::vector<DeviceSnapshot> m_devices;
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
    int winQuit = 0;
    QObject::connect(&quitWin, &MainWindow::quitRequested, &quitWin, [&] { ++winQuit; });
    quitWin.show();
    QApplication::sendEvent(&quitWin, &closeEv);
    CHECK(winQuit == 1);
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
    CHECK(p2.readAllStandardOutput().contains("--tray-only"));

    QProcess p3;
    p3.start(QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--unknown-option")});
    CHECK(p3.waitForFinished(5000));
    CHECK(p3.exitCode() == 1);
  }

} // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  testIconRenderer();
  testWidgetsAndDialogs();
  testControllerFourWorkflows();
  testCliBinaryHelpAndVersion();
  (void)std::printf("test_applet_ui: ALL PASSED\n");
  return 0;
}

/* SPDX-License-Identifier: BSD-3-Clause */
#include <CLI/CLI.hpp>
#include <QApplication>
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QImage>
#include <QString>
#include <QStringList>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#include <vector>

import bsdbluez.applet.types;
import bsdbluez.applet.model;
import bsdbluez.applet.qt;

namespace {

  using namespace bsdbluez::applet;

  template <typename T> void doNotOptimize(const T& val) { asm volatile("" : : "g"(&val) : "memory"); }

  template <typename Fn> void runBench(const char* name, int iters, const Fn& fn) {
    for (int i = 0; i < 3; ++i) {
      fn();
    }
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iters; ++i) {
      fn();
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count())
        / static_cast<double>(iters);
    const double ops = ns > 0.0 ? (1e9 / ns) : 0.0;
    (void)std::printf("%-42s %10.1f ns/iter  (%12.0f ops/s)\n", name, ns, ops);
  }

} // namespace

int main(int argc, char** argv) {
  try {
    QApplication app(argc, argv);
    registerAllDbusTypes();

    bool quick = false;
    CLI::App cli("bsdbluez-applet benchmark suite", "bench_applet");
    cli.allow_extras(true);
    cli.add_flag("--quick", quick, "Run reduced benchmark iterations");
    try {
      cli.parse(argc, argv);
    } catch (const CLI::ParseError& ex) {
      return cli.exit(ex);
    }
    const int fastIters = quick ? 200 : 20000;
    const int medIters = quick ? 50 : 2000;
    const int uiIters = quick ? 5 : 50;

    (void)std::printf("bsdbluez-applet benchmarks (%s mode):\n", quick ? "quick" : "full");

    const std::vector<const char*> sampleArgv{"bsdbluez-applet", "--bus=session", "--window"};
    const DeviceSnapshot sampleDev{
        .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
        .adapterPath = "/org/bluez/hci0",
        .address = "6C:12:70:1E:F8:90",
        .name = "AirPods Pro 2",
        .alias = "AirPods Pro 2",
        .icon = "",
        .deviceClass = 0x240404U,
        .paired = true,
        .bonded = true,
        .connected = true,
        .rssi = static_cast<std::int16_t>(-42),
        .batteryPct = static_cast<std::uint8_t>(85),
    };

    std::vector<DeviceSnapshot> pool;
    for (int i = 0; i < 20; ++i) {
      DeviceSnapshot d = sampleDev;
      d.path = "/org/bluez/hci0/dev_00_11_22_33_44_" + std::to_string(10 + i);
      d.address = "00:11:22:33:44:" + std::to_string(10 + i);
      d.alias = "Device " + std::to_string(i);
      d.connected = (i < 3);
      d.paired = (i < 10);
      pool.push_back(d);
    }

    runBench("types::appletUsageText", fastIters, [] { doNotOptimize(appletUsageText()); });
    runBench("types::parseAppletArgs", fastIters, [&] { doNotOptimize(parseAppletArgs(sampleArgv)); });
    runBench("types::isValidObjectPath", fastIters, [&] { doNotOptimize(isValidObjectPath(sampleDev.path)); });
    runBench("types::sanitizeDisplayText", fastIters, [] {
      doNotOptimize(sanitizeDisplayText("  AirPods\xE2\x80\xAE Pro 2 \n "));
    });
    runBench("types::displayNameForDevice", fastIters, [&] { doNotOptimize(displayNameForDevice(sampleDev)); });
    runBench("types::formatRssiLabel", fastIters, [&] { doNotOptimize(formatRssiLabel(sampleDev.rssi)); });
    runBench("types::formatBatteryLabel", fastIters, [&] { doNotOptimize(formatBatteryLabel(sampleDev.batteryPct)); });
    runBench("types::iconNameForDevice", fastIters, [&] {
      doNotOptimize(iconNameForDevice(sampleDev.icon, sampleDev.deviceClass));
    });
    runBench("types::trayIconName", fastIters, [] { doNotOptimize(trayIconName(TrayVisualState::Connected)); });
    runBench("types::trayStatusString", fastIters, [] { doNotOptimize(trayStatusString(TrayVisualState::Connected)); });
    runBench("types::deviceCategoryRank", fastIters, [&] { doNotOptimize(deviceCategoryRank(sampleDev)); });
    runBench("types::filterDevices(20)", medIters, [&] { doNotOptimize(filterDevices(pool, "Device 1", false)); });

    AppletStateModel model;
    model.setDaemonAvailable(true);
    model.setAdapters({AdapterSnapshot{.path = "/org/bluez/hci0", .address = "B0:60:88:AE:1B:C1", .powered = true}});
    model.setDevices(pool);

    runBench("model::upsertAdapter", medIters, [&] {
      AdapterSnapshot ad{
          .path = "/org/bluez/hci0", .address = "B0:60:88:AE:1B:C1", .powered = true, .discovering = true
      };
      model.upsertAdapter(ad);
      ad.discovering = false;
      model.upsertAdapter(std::move(ad));
    });
    runBench("model::upsertDevice", medIters, [&] {
      DeviceSnapshot d = sampleDev;
      d.rssi = static_cast<std::int16_t>(-43);
      model.upsertDevice(d);
      d.rssi = static_cast<std::int16_t>(-42);
      model.upsertDevice(std::move(d));
    });
    runBench("model::connectedDevices", fastIters, [&] { doNotOptimize(model.connectedDevices()); });
    runBench("model::availableDevices", fastIters, [&] { doNotOptimize(model.availableDevices()); });
    runBench("model::adapters", fastIters, [&] { doNotOptimize(model.adapters()); });
    runBench("model::activeAdapter", fastIters, [&] { doNotOptimize(model.activeAdapter()); });
    runBench("model::allDevices", fastIters, [&] { doNotOptimize(model.allDevices()); });
    runBench("model::findDevice", fastIters, [&] { doNotOptimize(model.findDevice(sampleDev.path)); });
    runBench("model::visualState", fastIters, [&] { doNotOptimize(model.visualState()); });
    runBench("model::tooltipTitle", fastIters, [&] { doNotOptimize(model.tooltipTitle()); });
    runBench("model::tooltipBody", fastIters, [&] { doNotOptimize(model.tooltipBody()); });
    runBench("model::statusMessage", fastIters, [&] { doNotOptimize(model.statusMessage()); });
    runBench("model::statusIsError", fastIters, [&] { doNotOptimize(model.statusIsError()); });
    runBench("model::menuRevision", fastIters, [&] { doNotOptimize(model.menuRevision()); });
    runBench("model::menuTree", fastIters, [&] { doNotOptimize(model.menuTree()); });
    runBench("model::resolveMenuAction", fastIters, [&] { doNotOptimize(model.resolveMenuAction(10)); });
    runBench("model::setStatusBanner", fastIters, [&] { model.setStatusBanner("Ready", false); });
    runBench("model::daemonAvailable_toggle", medIters, [&] {
      doNotOptimize(model.daemonAvailable());
      model.setDaemonAvailable(true);
    });
    runBench("model::setAdapters_Devices_Remove", medIters, [&] {
      AppletStateModel tmp;
      tmp.setDaemonAvailable(true);
      tmp.setAdapters({AdapterSnapshot{.path = "/org/bluez/hci0", .address = "B0:60:88:AE:1B:C1", .powered = true}});
      tmp.setDevices(pool);
      tmp.selectAdapter("/org/bluez/hci0");
      tmp.removeDevice(pool.front().path);
      tmp.removeAdapter("/org/bluez/hci0");
    });

    const QImage baseImg = renderBluetoothImage(TrayVisualState::Connected, 22);
    runBench("icon_renderer::imageToSniPixmap(22)", medIters, [&] { doNotOptimize(imageToSniPixmap(baseImg)); });
    runBench("icon_renderer::renderBluetoothImage(22)", medIters, [] {
      doNotOptimize(renderBluetoothImage(TrayVisualState::Connected, 22));
    });
    runBench("icon_renderer::renderTraySniPixmaps", medIters, [] {
      doNotOptimize(renderTraySniPixmaps(TrayVisualState::Connected));
    });
    runBench("icon_renderer::buildWindowIcon", medIters, [] {
      doNotOptimize(buildWindowIcon(TrayVisualState::Connected));
    });

    const QDBusConnection dummyBus(QString::fromUtf8("bench-nobus"));
    DbusMenuService menuSvc(&model, dummyBus);
    DbusMenuLayoutItem outLayout;
    const Int32List groupIds{0, 1, 2, 4, 9, 10};
    const QStringList emptyProps;
    const DbusMenuEventList benchEvs{DbusMenuEvent{.id = 10, .eventId = QString::fromUtf8("clicked")}};
    Int32List errIds;
    runBench("dbusmenu::encodeNodeProperties", medIters, [&] {
      doNotOptimize(DbusMenuService::encodeNodeProperties(model.menuTree().children.front(), emptyProps));
    });
    runBench("dbusmenu::encodeLayoutItem", medIters, [&] {
      doNotOptimize(DbusMenuService::encodeLayoutItem(model.menuTree(), -1, emptyProps));
    });
    runBench("dbusmenu::GetLayout(depth=-1)", medIters, [&] {
      doNotOptimize(menuSvc.GetLayout(0, -1, emptyProps, outLayout));
    });
    runBench("dbusmenu::GetGroupProperties", medIters, [&] {
      doNotOptimize(menuSvc.GetGroupProperties(groupIds, emptyProps));
    });
    runBench("dbusmenu::GetProperty", fastIters, [&] {
      doNotOptimize(menuSvc.GetProperty(10, QString::fromUtf8("label")));
    });
    runBench("dbusmenu::Event_EventGroup", fastIters, [&] {
      menuSvc.Event(10, QString::fromUtf8("clicked"), QDBusVariant(0), 0U);
      doNotOptimize(menuSvc.EventGroup(benchEvs));
    });
    runBench("dbusmenu::AboutToShow_Group", fastIters, [&] {
      doNotOptimize(menuSvc.AboutToShow(0));
      doNotOptimize(menuSvc.AboutToShowGroup(groupIds, errIds));
    });
    runBench("dbusmenu::metadata_and_notify", fastIters, [&] {
      doNotOptimize(menuSvc.registerOnBus());
      doNotOptimize(DbusMenuService::version());
      doNotOptimize(DbusMenuService::textDirection());
      doNotOptimize(DbusMenuService::status());
      doNotOptimize(DbusMenuService::iconThemePath());
      menuSvc.notifyModelChanged();
    });

    SniService sniSvc(&model, dummyBus);
    runBench("sni::syncFromModel", medIters, [&] { sniSvc.syncFromModel(); });
    runBench("sni::properties_all", medIters, [&] {
      doNotOptimize(sniSvc.serviceName());
      doNotOptimize(SniService::category());
      doNotOptimize(SniService::id());
      doNotOptimize(sniSvc.title());
      doNotOptimize(sniSvc.status());
      doNotOptimize(SniService::windowId());
      doNotOptimize(sniSvc.iconName());
      doNotOptimize(sniSvc.iconPixmap());
      doNotOptimize(SniService::overlayIconName());
      doNotOptimize(SniService::overlayIconPixmap());
      doNotOptimize(SniService::attentionIconName());
      doNotOptimize(SniService::attentionIconPixmap());
      doNotOptimize(SniService::attentionMovieName());
      doNotOptimize(sniSvc.toolTip());
      doNotOptimize(SniService::itemIsMenu());
      doNotOptimize(SniService::menu());
    });
    runBench("sni::start_and_slots", fastIters, [&] {
      doNotOptimize(sniSvc.start());
      sniSvc.registerWithWatcher();
      sniSvc.Activate(0, 0);
      sniSvc.SecondaryActivate(0, 0);
      sniSvc.ContextMenu(0, 0);
      sniSvc.Scroll(1, QString::fromUtf8("vertical"));
    });
    runBench("dbus_types::registerAllDbusTypes", fastIters, [] { registerAllDbusTypes(); });
    runBench("dbus_types::SniToolTipMarshal", medIters, [&] {
      {
        QDBusArgument arg;
        arg << sniSvc.toolTip();
        doNotOptimize(arg);
      }
      {
        QDBusArgument arg;
        arg << DbusMenuService::encodeLayoutItem(model.menuTree(), 1, emptyProps);
        doNotOptimize(arg);
      }
      {
        QDBusArgument arg;
        arg << DbusMenuPropItem{.id = 1};
        doNotOptimize(arg);
      }
      {
        QDBusArgument arg;
        arg << DbusMenuRemovedProp{.id = 1};
        doNotOptimize(arg);
      }
      {
        QDBusArgument arg;
        arg << DbusMenuEvent{.id = 1, .eventId = QString::fromUtf8("clicked")};
        doNotOptimize(arg);
      }
    });

    QVariantMap adProps;
    adProps.insert(QString::fromUtf8("Address"), QString::fromUtf8("B0:60:88:AE:1B:C1"));
    adProps.insert(QString::fromUtf8("Alias"), QString::fromUtf8("ubt0hci"));
    adProps.insert(QString::fromUtf8("Powered"), true);
    QVariantMap devProps;
    devProps.insert(QString::fromUtf8("Address"), QString::fromUtf8("6C:12:70:1E:F8:90"));
    devProps.insert(QString::fromUtf8("Alias"), QString::fromUtf8("AirPods Pro 2"));
    devProps.insert(QString::fromUtf8("Paired"), true);
    devProps.insert(QString::fromUtf8("Connected"), true);
    QVariantMap batProps;
    batProps.insert(QString::fromUtf8("Percentage"), 85U);
    runBench("bluez_client::parseAdapterProps", fastIters, [&] {
      doNotOptimize(BluezDbusClient::parseAdapterProps(QString::fromUtf8("/org/bluez/hci0"), adProps));
    });
    runBench("bluez_client::parseDeviceProps", fastIters, [&] {
      doNotOptimize(
          BluezDbusClient::parseDeviceProps(
              QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"), devProps, batProps
          )
      );
    });
    BluezDbusClient dummyClient(dummyBus);
    const QString badPath = QString::fromUtf8("invalid");
    runBench("bluez_client::control_ops", medIters, [&] {
      doNotOptimize(dummyClient.isDaemonOnline());
      dummyClient.refreshAll();
      dummyClient.setPowered(badPath, true);
      dummyClient.setDiscoverable(badPath, true);
      dummyClient.startDiscovery(badPath);
      dummyClient.stopDiscovery(badPath);
      dummyClient.connectDevice(badPath);
      dummyClient.disconnectDevice(badPath);
      dummyClient.removeDevice(badPath, badPath);
      dummyClient.cancelPairing(badPath);
    });

    BluezAgent agent(dummyBus);
    const QDBusObjectPath devObjPath(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    runBench("agent::hasPendingPrompt_and_slots", fastIters, [&] {
      doNotOptimize(agent.hasPendingPrompt());
      agent.registerWithBluez();
      agent.unregisterFromBluez();
      doNotOptimize(agent.RequestPinCode(devObjPath));
      agent.DisplayPinCode(devObjPath, QString::fromUtf8("1234"));
      doNotOptimize(agent.RequestPasskey(devObjPath));
      agent.DisplayPasskey(devObjPath, 123456U, 2U);
      agent.RequestConfirmation(devObjPath, 123456U);
      agent.RequestAuthorization(devObjPath);
      agent.AuthorizeService(devObjPath, QString::fromUtf8("0000110b"));
      agent.respondToPendingPrompt(false, {});
      agent.Cancel();
    });

    DeviceRowWidget rowWidget(sampleDev);
    PairingDialog pairDlg(
        PairingPrompt{.kind = PairingKind::Confirmation, .deviceLabel = "AirPods", .passkeyText = "123456"}
    );
    MainWindow win(false);
    AppletController ctrl(&model, nullptr, &agent, &sniSvc, &menuSvc, &win, dummyBus);
    ctrl.start(false);
    runBench("ui::DeviceRowWidget_accessors", fastIters, [&] {
      doNotOptimize(rowWidget.devicePath());
      doNotOptimize(rowWidget.primaryButtonText());
      doNotOptimize(rowWidget.forgetEnabled());
      rowWidget.clickPrimaryAction();
      rowWidget.clickForgetAction();
    });
    runBench("ui::PairingDialog::secretText", fastIters, [&] {
      doNotOptimize(pairDlg.isDisplayOnly());
      doNotOptimize(pairDlg.secretText());
    });
    runBench("ui::MainWindow::renderModel(20)", uiIters, [&] { win.renderModel(model); });
    runBench("ui::MainWindow::showBanner", medIters, [&] { win.showBanner(QString::fromUtf8("Ready"), false); });
    runBench("ui::MainWindow_controls", uiIters, [&] {
      win.setQuitOnClose(false);
      doNotOptimize(win.connectedRowCount());
      doNotOptimize(win.availableRowCount());
      doNotOptimize(win.bannerText());
      doNotOptimize(win.findDeviceRow(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90")));
      win.setSearchFilterText({});
      win.presentPairingPrompt(PairingPrompt{.kind = PairingKind::Confirmation, .deviceLabel = "AirPods"});
      win.dismissPairingPrompt();
      QCoreApplication::processEvents();
    });
    runBench("controller::actions_and_model", fastIters, [&] {
      doNotOptimize(&ctrl.model());
      ctrl.handleMenuAction(MenuActionKind::None, {});
    });
    runBench("controller::toggleWindow", uiIters, [&] {
      ctrl.toggleWindow();
      ctrl.toggleWindow();
    });

    return 0;
  } catch (const std::exception& ex) {
    (void)std::fprintf(stderr, "bench_applet: fatal error: %s\n", ex.what());
    return 1;
  } catch (...) {
    (void)std::fputs("bench_applet: unknown fatal error\n", stderr);
    return 1;
  }
}

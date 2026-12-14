/* SPDX-License-Identifier: BSD-3-Clause */
#include <QByteArray>
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusReply>
#include <QDBusVariant>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dbus/dbus.h>
#include <fcntl.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#ifdef BSDBLUEZD_HAVE_DAEMON_CORE
#include "bsdbluezd/ble_protocol.hpp"
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "dbus/dbus_agent_client.hpp"
#include "dbus/dbus_raii.hpp"
#include "dbus/dbus_service.hpp"
#include "tests/mock_backend.hpp"
#endif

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

  struct ScopedPrivateDbus {
    pid_t pid = -1;
    std::string address;

    ScopedPrivateDbus(pid_t p, std::string addr) noexcept : pid(p), address(std::move(addr)) {}
    ScopedPrivateDbus(const ScopedPrivateDbus&) = delete;
    ScopedPrivateDbus& operator=(const ScopedPrivateDbus&) = delete;
    ScopedPrivateDbus(ScopedPrivateDbus&&) = delete;
    ScopedPrivateDbus& operator=(ScopedPrivateDbus&&) = delete;

    ~ScopedPrivateDbus() {
      if (pid > 0) {
        ::kill(pid, SIGTERM);
        int st = 0;
        (void)::waitpid(pid, &st, 0);
      }
    }
  };

#ifdef BSDBLUEZD_HAVE_DAEMON_CORE
  ScopedPrivateDbus startPrivateDbus() {
    std::array<int, 2> pipeFds{-1, -1};
    CHECK(::pipe(pipeFds.data()) == 0);
    const pid_t pid = ::fork();
    CHECK(pid >= 0);
    if (pid == 0) {
      ::close(pipeFds[0]);
      const int devNull = ::open("/dev/null", O_RDWR);
      if (devNull >= 0) {
        ::dup2(devNull, STDIN_FILENO);
        ::dup2(devNull, STDOUT_FILENO);
        ::dup2(devNull, STDERR_FILENO);
        if (devNull > STDERR_FILENO) {
          ::close(devNull);
        }
      }
      std::string prog = "dbus-daemon";
      std::string nofork = "--nofork";
      std::string cfgArg = std::string("--config-file=") + BSDBLUEZD_TEST_DBUS_CONF;
      std::string printArg = "--print-address";
      std::string fdArg = std::to_string(pipeFds[1]);
      std::array<char*, 6> args{
          prog.data(), nofork.data(), cfgArg.data(), printArg.data(), fdArg.data(), nullptr,
      };
      ::execvp("dbus-daemon", args.data());
      ::_exit(127);
    }
    ::close(pipeFds[1]);
    std::array<char, 512> buf{};
    std::string addr;
    while (true) {
      const ssize_t n = ::read(pipeFds[0], buf.data(), buf.size());
      if (n <= 0) {
        break;
      }
      addr.append(buf.data(), static_cast<std::size_t>(n));
      if (addr.contains('\n')) {
        break;
      }
    }
    ::close(pipeFds[0]);
    while (!addr.empty() && (addr.back() == '\n' || addr.back() == '\r')) {
      addr.pop_back();
    }
    CHECK(!addr.empty());
    return {pid, std::move(addr)};
  }
#endif

  template <typename Pred> bool waitUntil(const Pred& pred, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
      if (timer.elapsed() >= timeoutMs) {
        return false;
      }
      QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
      ::usleep(5000);
    }
    return true;
  }

  QDBusMessage callAsync(const QDBusConnection& bus, const QDBusMessage& msg, int timeoutMs = 4000) {
    QDBusPendingCall pc = bus.asyncCall(msg, timeoutMs);
    CHECK(waitUntil([&] { return pc.isFinished(); }, timeoutMs));
    return pc.reply();
  }

  class MockStatusNotifierWatcher final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierWatcher")
  public:
    explicit MockStatusNotifierWatcher(QObject* parent = nullptr) : QObject(parent) {}

    QStringList m_registeredItems;
    int m_removedPropsCount = 0;

  public Q_SLOTS:
    Q_SCRIPTABLE void RegisterStatusNotifierItem(const QString& service) { m_registeredItems.append(service); }
    void onItemsPropertiesUpdated(
        const bsdbluez::applet::DbusMenuPropList& /*updated*/, const bsdbluez::applet::DbusMenuRemovedPropList& removed
    ) {
      m_removedPropsCount += static_cast<int>(removed.size());
    }
  };

  void testDbusTypesSerialization() {
    registerAllDbusTypes();

    const SniPixmap pix{.width = 2, .height = 2, .data = QByteArray(16, '\x7F')};
    QDBusArgument argPix;
    argPix << pix;
    CHECK(!pix.data.isEmpty());

    const SniToolTip tt{
        .iconName = QString::fromUtf8("bluetooth-active"),
        .iconData = {pix},
        .title = QString::fromUtf8("Bluetooth"),
        .description = QString::fromUtf8("Ready"),
    };
    QDBusArgument argTt;
    argTt << tt;

    DbusMenuLayoutItem child;
    child.id = 10;
    child.properties.insert(QString::fromUtf8("label"), QString::fromUtf8("Quit"));
    DbusMenuLayoutItem root;
    root.id = 0;
    root.properties.insert(QString::fromUtf8("children-display"), QString::fromUtf8("submenu"));
    root.children.append(QVariant::fromValue(child));
    QDBusArgument argLayout;
    argLayout << root;

    const DbusMenuPropItem pi{.id = 2, .properties = child.properties};
    QDBusArgument argPi;
    argPi << pi;

    const DbusMenuRemovedProp rp{.id = 3, .names = {QString::fromUtf8("label")}};
    QDBusArgument argRp;
    argRp << rp;

    const DbusMenuEvent ev{
        .id = 10,
        .eventId = QString::fromUtf8("clicked"),
        .data = QDBusVariant(0),
        .timestamp = 1234U,
    };
    QDBusArgument argEv;
    argEv << ev;
  }

  void testSniAndDbusMenuOverDbus(const QString& busAddr) {
    QDBusConnection srvBus = QDBusConnection::connectToBus(busAddr, QString::fromUtf8("applet-srv-bus"));
    QDBusConnection cliBus = QDBusConnection::connectToBus(busAddr, QString::fromUtf8("applet-cli-bus"));
    QDBusConnection watchBus = QDBusConnection::connectToBus(busAddr, QString::fromUtf8("applet-watch-bus"));
    CHECK(srvBus.isConnected());
    CHECK(cliBus.isConnected());
    CHECK(watchBus.isConnected());

    MockStatusNotifierWatcher watcher;
    CHECK(watchBus.registerService(QString::fromUtf8("org.kde.StatusNotifierWatcher")));
    CHECK(watchBus.registerObject(
        QString::fromUtf8("/StatusNotifierWatcher"), &watcher, QDBusConnection::ExportScriptableSlots
    ));

    AppletStateModel model;
    model.setDaemonAvailable(true);
    model.setAdapters({AdapterSnapshot{
        .path = "/org/bluez/hci0",
        .address = "AA:BB:CC:DD:EE:01",
        .name = "hci0",
        .alias = "hci0",
        .powered = true,
    }});
    model.setDevices({DeviceSnapshot{
        .path = "/org/bluez/hci0/dev_11_22_33_44_55_66",
        .adapterPath = "/org/bluez/hci0",
        .address = "11:22:33:44:55:66",
        .alias = "Headphones",
        .paired = true,
        .connected = true,
        .batteryPct = static_cast<std::uint8_t>(90),
    }});

    SniService sni(&model, srvBus);
    DbusMenuService menu(&model, srvBus);
    CHECK(menu.registerOnBus());
    CHECK(menu.registerOnBus());
    CHECK(sni.start());
    CHECK(sni.start());

    CHECK(waitUntil([&] { return !watcher.m_registeredItems.isEmpty(); }));
    CHECK(watcher.m_registeredItems.contains(sni.serviceName()));

    // Verify introspection does NOT leak internal signals.
    const QDBusMessage introSni = callAsync(
        cliBus,
        QDBusMessage::createMethodCall(
            sni.serviceName(), QString::fromUtf8("/StatusNotifierItem"),
            QString::fromUtf8("org.freedesktop.DBus.Introspectable"), QString::fromUtf8("Introspect")
        )
    );
    CHECK(introSni.type() == QDBusMessage::ReplyMessage);
    const QString sniXml = introSni.arguments().value(0).toString();
    CHECK(sniXml.contains(QString::fromUtf8("ItemIsMenu")));
    CHECK(!sniXml.contains(QString::fromUtf8("activateRequested")));

    const QDBusMessage introMenu = callAsync(
        cliBus,
        QDBusMessage::createMethodCall(
            sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("org.freedesktop.DBus.Introspectable"),
            QString::fromUtf8("Introspect")
        )
    );
    const QString menuXml = introMenu.arguments().value(0).toString();
    CHECK(menuXml.contains(QString::fromUtf8("GetLayout")));
    CHECK(!menuXml.contains(QString::fromUtf8("actionTriggered")));
    CHECK(!menuXml.contains(QString::fromUtf8("aboutToOpenRootMenu")));

    // Check SNI properties over real D-Bus.
    const QDBusMessage getAll = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/StatusNotifierItem"),
        QString::fromUtf8("org.freedesktop.DBus.Properties"), QString::fromUtf8("GetAll")
    );
    QDBusMessage getAllCall = getAll;
    getAllCall << QString::fromUtf8("org.kde.StatusNotifierItem");
    const QDBusMessage propReply = callAsync(cliBus, getAllCall);
    CHECK(propReply.type() == QDBusMessage::ReplyMessage);
    const auto map = qdbus_cast<QVariantMap>(propReply.arguments().value(0));
    CHECK(map.value(QString::fromUtf8("Category")).toString() == QString::fromUtf8("Hardware"));
    CHECK(map.value(QString::fromUtf8("Id")).toString() == QString::fromUtf8("bsdbluez-applet"));
    CHECK(!map.value(QString::fromUtf8("ItemIsMenu")).toBool());
    CHECK(
        bsdbluez::applet::dbusObjectPathString(map.value(QString::fromUtf8("Menu"))) == QString::fromUtf8("/MenuBar")
    );
    CHECK(!sni.iconPixmap().isEmpty());
    sni.setIconStyle(TrayIconStyle::Monochrome);
    sni.setDarkTheme(!sni.isDarkTheme());
    sni.setIconStyle(TrayIconStyle::Auto);
    QCoreApplication::processEvents();

    int actCount = 0;
    int secCount = 0;
    int ctxCount = 0;
    QObject::connect(&sni, &SniService::activateRequested, &sni, [&] { ++actCount; });
    QObject::connect(&sni, &SniService::secondaryActivateRequested, &sni, [&] { ++secCount; });
    QObject::connect(&sni, &SniService::contextMenuRequested, &sni, [&](qint32, qint32) { ++ctxCount; });

    auto callSniVoid = [&](const char* method, qint32 a, qint32 b) {
      QDBusMessage m = QDBusMessage::createMethodCall(
          sni.serviceName(), QString::fromUtf8("/StatusNotifierItem"), QString::fromUtf8("org.kde.StatusNotifierItem"),
          QString::fromUtf8(method)
      );
      m << a << b;
      CHECK(callAsync(cliBus, m).type() == QDBusMessage::ReplyMessage);
    };
    callSniVoid("Activate", 10, 20);
    callSniVoid("SecondaryActivate", 10, 20);
    callSniVoid("ContextMenu", 15, 25);
    QDBusMessage scrollMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/StatusNotifierItem"), QString::fromUtf8("org.kde.StatusNotifierItem"),
        QString::fromUtf8("Scroll")
    );
    scrollMsg << qint32{1} << QString::fromUtf8("vertical");
    CHECK(callAsync(cliBus, scrollMsg).type() == QDBusMessage::ReplyMessage);
    CHECK(actCount == 1 && secCount == 1 && ctxCount == 1);

    // Check DBusMenu RPCs over real D-Bus.
    QDBusMessage glMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("GetLayout")
    );
    glMsg << qint32{0} << qint32{-1} << QStringList{};
    const QDBusMessage glReply = callAsync(cliBus, glMsg);
    CHECK(glReply.type() == QDBusMessage::ReplyMessage);
    const quint32 rev = glReply.arguments().at(0).toUInt();
    CHECK(rev >= 1U);
    const auto layout = qdbus_cast<DbusMenuLayoutItem>(glReply.arguments().at(1));
    CHECK(layout.id == 0);
    CHECK(!layout.children.isEmpty());

    // AboutToShow(0) MUST return false!
    int rootOpened = 0;
    QObject::connect(&menu, &DbusMenuService::aboutToOpenRootMenu, &menu, [&] { ++rootOpened; });
    QDBusMessage atsMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("AboutToShow")
    );
    atsMsg << qint32{0};
    const QDBusMessage atsReply = callAsync(cliBus, atsMsg);
    CHECK(atsReply.type() == QDBusMessage::ReplyMessage);
    CHECK(!atsReply.arguments().at(0).toBool());
    CHECK(rootOpened == 1);

    // AboutToShowGroup with existing and invalid IDs
    QDBusMessage atsgMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("AboutToShowGroup")
    );
    atsgMsg << QVariant::fromValue(Int32List{0, 10, 99999});
    const QDBusMessage atsgReply = callAsync(cliBus, atsgMsg);
    CHECK(atsgReply.type() == QDBusMessage::ReplyMessage);
    CHECK(qdbus_cast<Int32List>(atsgReply.arguments().at(1)) == Int32List{99999});

    // GetProperty valid + GetProperty missing -> InvalidArgs error reply.
    QDBusMessage gpValid = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("GetProperty")
    );
    gpValid << qint32{10} << QString::fromUtf8("label");
    const QDBusMessage gpValidRep = callAsync(cliBus, gpValid);
    CHECK(gpValidRep.type() == QDBusMessage::ReplyMessage);

    QDBusMessage gpInvalid = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("GetProperty")
    );
    gpInvalid << qint32{99999} << QString::fromUtf8("label");
    CHECK(callAsync(cliBus, gpInvalid).type() == QDBusMessage::ErrorMessage);

    QDBusMessage gpMissingKey = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("GetProperty")
    );
    gpMissingKey << qint32{10} << QString::fromUtf8("toggle-type");
    CHECK(callAsync(cliBus, gpMissingKey).type() == QDBusMessage::ErrorMessage);

    // Check Get(ToolTip) & Get(IconPixmap) over real D-Bus to exercise SniToolTip/SniPixmap deserializers.
    auto callPropGet = [&](const char* propName) {
      QDBusMessage gm = QDBusMessage::createMethodCall(
          sni.serviceName(), QString::fromUtf8("/StatusNotifierItem"),
          QString::fromUtf8("org.freedesktop.DBus.Properties"), QString::fromUtf8("Get")
      );
      gm << QString::fromUtf8("org.kde.StatusNotifierItem") << QString::fromUtf8(propName);
      return callAsync(cliBus, gm);
    };
    const QDBusMessage ttRep = callPropGet("ToolTip");
    CHECK(ttRep.type() == QDBusMessage::ReplyMessage);
    const auto unpackedTt = qdbus_cast<SniToolTip>(ttRep.arguments().at(0).value<QDBusVariant>().variant());
    CHECK(!unpackedTt.title.isEmpty());
    const QDBusMessage ipRep = callPropGet("IconPixmap");
    CHECK(ipRep.type() == QDBusMessage::ReplyMessage);
    const auto unpackedPix = qdbus_cast<SniPixmapList>(ipRep.arguments().at(0).value<QDBusVariant>().variant());
    CHECK(unpackedPix.size() == 2);

    // Test depth=0 recursion truncation, unknown GetLayout parent, Event on None item, and null-model GetProperty over
    // D-Bus
    {
      DbusMenuLayoutItem zeroLayout;
      CHECK(menu.GetLayout(0, 0, {}, zeroLayout) > 0U);
      CHECK(zeroLayout.children.isEmpty());
      DbusMenuLayoutItem badParentLayout;
      CHECK(menu.GetLayout(99999, -1, {}, badParentLayout) > 0U);
      CHECK(badParentLayout.id == 99999);
    }
    menu.Event(1, QString::fromUtf8("clicked"), QDBusVariant(0), 0U);

    // GetGroupProperties over D-Bus
    QDBusMessage ggpMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("GetGroupProperties")
    );
    ggpMsg << QVariant::fromValue(Int32List{0, 1, 2, 5, 99999}) << QStringList{};
    const QDBusMessage ggpRep = callAsync(cliBus, ggpMsg);
    CHECK(ggpRep.type() == QDBusMessage::ReplyMessage);
    const auto props = qdbus_cast<DbusMenuPropList>(ggpRep.arguments().at(0));
    CHECK(props.size() == 4);

    // Event and EventGroup over D-Bus
    int quitActivated = 0;
    QObject::connect(&menu, &DbusMenuService::actionTriggered, &menu, [&](MenuActionKind k, const QString&) {
      if (k == MenuActionKind::Quit) {
        ++quitActivated;
      }
    });
    QDBusMessage egMsg = QDBusMessage::createMethodCall(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("EventGroup")
    );
    egMsg << QVariant::fromValue(
        DbusMenuEventList{
            DbusMenuEvent{.id = 10, .eventId = QString::fromUtf8("clicked"), .data = QDBusVariant(0)},
            DbusMenuEvent{.id = 10, .eventId = QString::fromUtf8("hovered"), .data = QDBusVariant(0)},
            DbusMenuEvent{.id = 99999, .eventId = QString::fromUtf8("clicked"), .data = QDBusVariant(0)},
        }
    );
    const QDBusMessage egRep = callAsync(cliBus, egMsg);
    CHECK(egRep.type() == QDBusMessage::ReplyMessage);
    CHECK(qdbus_cast<Int32List>(egRep.arguments().at(0)) == Int32List{99999});
    CHECK(quitActivated == 1);

    // Also test DbusMenuPropList & DbusMenuRemovedPropList demarshalling via D-Bus ItemsPropertiesUpdated signal.
    CHECK(cliBus.connect(
        sni.serviceName(), QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("ItemsPropertiesUpdated"), &watcher,
        SLOT(onItemsPropertiesUpdated(bsdbluez::applet::DbusMenuPropList, bsdbluez::applet::DbusMenuRemovedPropList))
    ));
    Q_EMIT menu.ItemsPropertiesUpdated(
        {DbusMenuPropItem{.id = 2, .properties = {{QString::fromUtf8("label"), QString::fromUtf8("Power On")}}}},
        {DbusMenuRemovedProp{.id = 42, .names = {QString::fromUtf8("label")}}}
    );
    CHECK(waitUntil([&] { return watcher.m_removedPropsCount > 0; }));

    // Trigger watcher owner change / restart re-registration
    watchBus.unregisterService(QString::fromUtf8("org.kde.StatusNotifierWatcher"));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(watchBus.registerService(QString::fromUtf8("org.kde.StatusNotifierWatcher")));
    CHECK(waitUntil([&] { return watcher.m_registeredItems.size() >= 2; }));

    // Trigger model updates -> SNI signals + DBusMenu LayoutUpdated
    model.setDevices({});
    sni.syncFromModel();
    menu.notifyModelChanged();
    menu.notifyModelChanged(); // duplicate revision no-op

    DbusMenuService nullMenu(nullptr, cliBus);
    DbusMenuLayoutItem nullLayout;
    CHECK(nullMenu.GetLayout(0, 0, {}, nullLayout) == 1U);
    CHECK(nullMenu.GetGroupProperties({0}, {}).isEmpty());
    CHECK(!nullMenu.GetProperty(0, QString::fromUtf8("label")).variant().isValid());
    Int32List nullErrIds;
    std::ignore = nullMenu.AboutToShowGroup({0}, nullErrIds);

    // Register nullMenu briefly over D-Bus to verify GetProperty Error reply when called from D-Bus without model.
    CHECK(srvBus.registerObject(QString::fromUtf8("/NullMenu"), &nullMenu, QDBusConnection::ExportScriptableContents));
    {
      QDBusMessage gpMsg = QDBusMessage::createMethodCall(
          sni.serviceName(), QString::fromUtf8("/NullMenu"), QString::fromUtf8("com.canonical.dbusmenu"),
          QString::fromUtf8("GetProperty")
      );
      gpMsg << qint32{0} << QString::fromUtf8("label");
      const QDBusMessage gpRep = callAsync(cliBus, gpMsg);
      CHECK(gpRep.type() == QDBusMessage::ErrorMessage);
    }
    srvBus.unregisterObject(QString::fromUtf8("/NullMenu"));

    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-srv-bus"));
    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-cli-bus"));
    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-watch-bus"));
  }

#ifdef BSDBLUEZD_HAVE_DAEMON_CORE
  struct ForwardingNotifier final : public bsdbluezd::IEventNotifier {
    bsdbluezd::IEventNotifier* target = nullptr;
    void notify(const bsdbluezd::ManagerEvent& event) override {
      if (target != nullptr) {
        target->notify(event);
      }
    }
  };

  void testLiveDaemonIntegrationAndAgent(const std::string& busAddr) {
    using namespace bsdbluezd;

    test::MockAdapterBackend backend;
    const auto devAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
            .name = "ubt0hci",
            .powered = true,
            .pairable = true,
            .activeConnections = {ActiveConnection{.address = devAddr, .handle = 0x0200U}},
        }
    );
    MemoryDeviceStore store;
    CHECK(store
              .saveDevice(
                  backend.m_adapters.front().address,
                  DeviceState{
                      .adapterPath = "/org/bluez/hci0",
                      .path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90",
                      .address = devAddr,
                      .name = "AirPods Pro 2",
                      .alias = "AirPods Pro 2",
                      .paired = true,
                      .bonded = true,
                      .trusted = true,
                      .connected = true,
                      .battery = BatteryState{.present = true, .percentage = static_cast<std::uint8_t>(84)},
                  }
              )
              .has_value());

    AgentRegistry agents;
    DbusAgentClient agentClient(nullptr);
    ForwardingNotifier forwarder;
    BluetoothManager mgr(backend, store, agents, agentClient, forwarder);
    CHECK(mgr.initialize(0U).has_value());
    CHECK(mgr.updateDeviceBattery("/org/bluez/hci0/dev_6C_12_70_1E_F8_90", static_cast<std::uint8_t>(84), "HFP")
              .has_value());

    test::MockAuthPolicy auth;
    dbus::DbusService daemonSvc(mgr, agents, auth);

    UniqueDbusError dbusErr;
    DBusConnection* rawSrv = ::dbus_connection_open_private(busAddr.c_str(), &dbusErr.err);
    CHECK(rawSrv != nullptr);
    CHECK(::dbus_bus_register(rawSrv, &dbusErr.err) != FALSE);
    agentClient.setConnection(rawSrv);
    forwarder.target = &daemonSvc;
    CHECK(daemonSvc.attach(rawSrv, "org.bluez").has_value());

    int handledStops = 0;
    std::size_t handledPairs = 0U;
    std::size_t handledConns = 0U;
    std::size_t handledDiscs = 0U;
    QTimer pumpTimer;
    QObject::connect(&pumpTimer, &QTimer::timeout, &pumpTimer, [&] {
      ::dbus_connection_read_write_dispatch(rawSrv, 0);
      while (::dbus_connection_get_dispatch_status(rawSrv) == DBUS_DISPATCH_DATA_REMAINS) {
        ::dbus_connection_dispatch(rawSrv);
      }
      ::dbus_connection_flush(rawSrv);
      while (handledStops < backend.m_stopDiscoveryCount) {
        ++handledStops;
        mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
      }
      while (handledPairs < backend.m_pairedAddrs.size()) {
        const BdAddr addr = backend.m_pairedAddrs[handledPairs++];
        mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = addr, .numericValue = 654321U});
      }
      while (handledConns < backend.m_connectedAddrs.size()) {
        const BdAddr addr = backend.m_connectedAddrs[handledConns++];
        mgr.handleHciEvent(
            "hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0042U, .address = addr, .linkType = 1U}
        );
      }
      while (handledDiscs < backend.m_disconnectedHandles.size()) {
        const std::uint16_t h = backend.m_disconnectedHandles[handledDiscs++];
        mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = h, .reason = 0x13U});
      }
    });
    pumpTimer.start(2);

    const QString qtAddr = QString::fromStdString(busAddr);
    QDBusConnection appBus = QDBusConnection::connectToBus(qtAddr, QString::fromUtf8("applet-e2e-bus"));
    CHECK(appBus.isConnected());

    AppletStateModel model;
    BluezDbusClient client(appBus);
    BluezAgent agent(appBus);
    SniService sni(&model, appBus);
    DbusMenuService menu(&model, appBus);
    AppletController controller(&model, &client, &agent, &sni, &menu, nullptr, appBus);

    QStringList errs;
    QObject::connect(&client, &IBluetoothClient::operationFailed, &client, [&](const QString& m) { errs.append(m); });

    controller.start(false);
    const bool synced = waitUntil([&] {
      return model.daemonAvailable() && !model.adapters().empty() && model.connectedDevices().size() == 1U;
    });
    if (!synced) {
      (void)std::fprintf(
          stderr, "Initial sync failed: daemon=%d adapters=%zu devs=%zu conns=%zu errs=%s\n",
          static_cast<int>(model.daemonAvailable()), model.adapters().size(), model.allDevices().size(),
          model.connectedDevices().size(), errs.join(QString::fromUtf8("; ")).toUtf8().constData()
      );
      CHECK(synced);
    }
    CHECK(model.connectedDevices().front().batteryPct == static_cast<std::uint8_t>(84));

    // Invalid paths rejected client-side cleanly without hitting D-Bus.
    client.setPowered(QString::fromUtf8("invalid-path"), true);
    client.startDiscovery(QString::fromUtf8("/"));
    client.stopDiscovery(QString::fromUtf8("/org//bluez"));
    client.connectDevice(QString::fromUtf8(""));
    client.disconnectDevice(QString::fromUtf8("bad"));
    client.removeDevice(QString{}, QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    client.cancelPairing(QString::fromUtf8("/trailing/"));
    CHECK(errs.size() == 7);

    // Live Battery1 PropertiesChanged and removal -> BluezDbusClient updates model batteryPct.
    CHECK(mgr.updateDeviceBattery("/org/bluez/hci0/dev_6C_12_70_1E_F8_90", static_cast<std::uint8_t>(77), "HFP")
              .has_value());
    CHECK(waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_6C_12_70_1E_F8_90");
      return d.has_value() && d->batteryPct == static_cast<std::uint8_t>(77);
    }));
    CHECK(mgr.updateDeviceBattery("/org/bluez/hci0/dev_6C_12_70_1E_F8_90", std::nullopt).has_value());
    CHECK(waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_6C_12_70_1E_F8_90");
      return d.has_value() && !d->batteryPct.has_value();
    }));

    // Discovery + InterfacesAdded + Battery1 + PropertiesChanged.
    controller.handleMenuAction(MenuActionKind::ToggleScan, QString::fromUtf8("/org/bluez/hci0"));
    CHECK(waitUntil([&] { return model.activeAdapter()->discovering; }));

    const std::vector<std::uint8_t> eirEvt = {
        0x04, 0x2F, 29,   0x01, 0x66, 0x55, 0x44, 0x33, 0x22,
        0x11, 0x01, 0x00, 0x14, 0x04, 0x24, 0x00, 0x00, static_cast<std::uint8_t>(-48),
        0x08, 0x09, 'F',  'o',  'o',  'D',  'e',  'v',  '1',
        0x03, 0x03, 0x1E, 0x11, 0x00,
    };
    const auto decoded = hci::decodeHciEvent(eirEvt);
    CHECK(decoded.has_value());
    mgr.handleHciEvent("hci0", *decoded);
    CHECK(waitUntil([&] { return model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66").has_value(); }));

    // Trigger Agent1 pairing confirmation & connect unpaired device via BluezDbusClient.
    QObject::connect(&agent, &BluezAgent::pairingPromptRequested, &agent, [&](const PairingPrompt& pr) {
      using PK = bsdbluez::applet::PairingKind;
      if (pr.kind == PK::PinCode) {
        agent.respondToPendingPrompt(true, QString::fromUtf8("1234"));
      } else if (pr.kind == PK::Passkey) {
        agent.respondToPendingPrompt(true, QString::fromUtf8("654321"));
      } else if (pr.kind == PK::Confirmation || pr.kind == PK::Authorization || pr.kind == PK::AuthorizeService) {
        agent.respondToPendingPrompt(true, {});
        if (pr.kind == PK::Confirmation && pr.devicePath == "/org/bluez/hci0/dev_11_22_33_44_55_66") {
          QTimer::singleShot(10, &agent, [&] {
            const BdAddr targetAddr = *BdAddr::parse("11:22:33:44:55:66");
            mgr.handleHciEvent("hci0", hci::EvtSimplePairingComplete{.status = 0U, .address = targetAddr});
            mgr.handleHciEvent(
                "hci0",
                hci::EvtLinkKeyNotification{
                    .address = targetAddr,
                    .linkKey = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16},
                    .keyType = 4U,
                }
            );
          });
        }
      }
    });

    CHECK(waitUntil([&] { return agents.selectAgent().has_value(); }));
    ::setenv("BSDBLUEZ_APPLET_DEBUG", "1", 1);
    client.connectDevice(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    const bool devConnected = waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66");
      return d.has_value() && d->connected;
    });
    if (!devConnected) {
      const auto d = model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66");
      (void)std::fprintf(
          stderr,
          "Connect failed: pairedAddrs=%zu connAddrs=%zu d_exists=%d paired=%d trusted=%d connected=%d errs=%s\n",
          backend.m_pairedAddrs.size(), backend.m_connectedAddrs.size(), d.has_value() ? 1 : 0,
          (d && d->paired) ? 1 : 0, (d && d->trusted) ? 1 : 0, (d && d->connected) ? 1 : 0,
          errs.join(QString::fromUtf8("; ")).toUtf8().constData()
      );
      CHECK(devConnected);
    }

    // Exercise all BluezAgent slots directly too (PinCode, Passkey, Display*, AuthorizeService, Cancel, Release).
    QDBusConnection testPeer = QDBusConnection::connectToBus(qtAddr, QString::fromUtf8("applet-agent-peer"));
    auto invokeAgent = [&](const char* method, const QVariantList& args) {
      QDBusMessage call = QDBusMessage::createMethodCall(
          appBus.baseService(), QString::fromUtf8(BluezAgent::kObjectPath), QString::fromUtf8("org.bluez.Agent1"),
          QString::fromUtf8(method)
      );
      call.setArguments(args);
      return callAsync(testPeer, call, 3000);
    };
    const QDBusObjectPath devObj(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    const auto pinRep = invokeAgent("RequestPinCode", {QVariant::fromValue(devObj)});
    CHECK(pinRep.type() == QDBusMessage::ReplyMessage);
    CHECK(pinRep.arguments().at(0).toString() == QString::fromUtf8("1234"));
    const auto pkRep = invokeAgent("RequestPasskey", {QVariant::fromValue(devObj)});
    CHECK(pkRep.type() == QDBusMessage::ReplyMessage);
    CHECK(pkRep.arguments().at(0).toUInt() == 654321U);
    CHECK(
        invokeAgent("DisplayPinCode", {QVariant::fromValue(devObj), QString::fromUtf8("0000")}).type()
        == QDBusMessage::ReplyMessage
    );
    CHECK(
        invokeAgent("DisplayPasskey", {QVariant::fromValue(devObj), quint32{12345}, QVariant::fromValue<quint16>(3)})
            .type()
        == QDBusMessage::ReplyMessage
    );
    CHECK(invokeAgent("RequestAuthorization", {QVariant::fromValue(devObj)}).type() == QDBusMessage::ReplyMessage);
    CHECK(
        invokeAgent("AuthorizeService", {QVariant::fromValue(devObj), QString::fromUtf8("0000110b")}).type()
        == QDBusMessage::ReplyMessage
    );
    CHECK(invokeAgent("Cancel", {}).type() == QDBusMessage::ReplyMessage);

    // Test invalid PIN/passkey rejection, cancel, and user rejection paths.
    bool rejectNext = false;
    bool acceptBadSecret = false;
    QObject::disconnect(&agent, &BluezAgent::pairingPromptRequested, nullptr, nullptr);
    QObject::connect(&agent, &BluezAgent::pairingPromptRequested, &agent, [&](const PairingPrompt& pr) {
      using PK = bsdbluez::applet::PairingKind;
      if (rejectNext) {
        agent.respondToPendingPrompt(false, {});
      } else if (acceptBadSecret && pr.kind == PK::PinCode) {
        agent.respondToPendingPrompt(true, QString{});
      } else if (acceptBadSecret && pr.kind == PK::Passkey) {
        agent.respondToPendingPrompt(true, QString::fromUtf8("not-digits"));
      }
    });
    rejectNext = true;
    CHECK(
        invokeAgent("RequestConfirmation", {QVariant::fromValue(devObj), quint32{111222}}).type()
        == QDBusMessage::ErrorMessage
    );
    rejectNext = false;
    acceptBadSecret = true;
    CHECK(invokeAgent("RequestPinCode", {QVariant::fromValue(devObj)}).type() == QDBusMessage::ErrorMessage);
    CHECK(invokeAgent("RequestPasskey", {QVariant::fromValue(devObj)}).type() == QDBusMessage::ErrorMessage);
    acceptBadSecret = false;

    agent.DisplayPinCode(devObj, QString::fromUtf8("9999"));
    agent.respondToPendingPrompt(true, {}); // no pending -> safe no-op
    (void)agent.RequestPinCode(devObj);     // direct non-DBus call
    agent.Release();
    // Re-register and test Cancel while prompt is pending
    agent.registerWithBluez();
    QObject::disconnect(&agent, &BluezAgent::pairingPromptRequested, nullptr, nullptr);
    QObject::connect(&agent, &BluezAgent::pairingPromptRequested, &agent, [&](const PairingPrompt&) {
      // leave pending until Cancel()
    });
    QDBusMessage reqAuthMsg = QDBusMessage::createMethodCall(
        appBus.baseService(), QString::fromUtf8(BluezAgent::kObjectPath), QString::fromUtf8("org.bluez.Agent1"),
        QString::fromUtf8("RequestAuthorization")
    );
    reqAuthMsg << QVariant::fromValue(devObj);
    QDBusPendingCall pendingReq = testPeer.asyncCall(reqAuthMsg);
    CHECK(waitUntil([&] { return agent.hasPendingPrompt(); }));
    CHECK(invokeAgent("Cancel", {}).type() == QDBusMessage::ReplyMessage);
    CHECK(waitUntil([&] { return pendingReq.isFinished(); }));

    // Test setDiscoverable, already-paired connectDevice, and cancelPairing over real D-Bus.
    client.setDiscoverable(QString::fromUtf8("/org/bluez/hci0"), true);
    CHECK(waitUntil([&] { return model.activeAdapter()->discoverable; }));
    client.setDiscoverable(QString::fromUtf8("/org/bluez/hci0"), false);
    CHECK(waitUntil([&] { return !model.activeAdapter()->discoverable; }));
    client.cancelPairing(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));

    // Disconnect & Forget via BluezDbusClient -> real bsdbluezd removes device + InterfacesRemoved fires.
    client.disconnectDevice(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    CHECK(waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66");
      return d.has_value() && !d->connected;
    }));
    // Re-connect already-paired device (exercises alreadyPaired == true fast path in BluezDbusClient).
    client.connectDevice(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    CHECK(waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66");
      return d.has_value() && d->connected;
    }));
    client.disconnectDevice(QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66"));
    CHECK(waitUntil([&] {
      const auto d = model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66");
      return d.has_value() && !d->connected;
    }));

    // Exercise D-Bus error reply paths (auth denied -> operationFailed + refreshAll).
    auth.setAllow(false);
    const auto prevErrs = errs.size();
    client.setPowered(QString::fromUtf8("/org/bluez/hci0"), false);
    client.startDiscovery(QString::fromUtf8("/org/bluez/hci0"));
    client.stopDiscovery(QString::fromUtf8("/org/bluez/hci0"));
    client.disconnectDevice(QString::fromUtf8("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    client.removeDevice(
        QString::fromUtf8("/org/bluez/hci0"), QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66")
    );
    CHECK(waitUntil([&] { return errs.size() >= prevErrs + 4; }));
    auth.setAllow(true);
    ::unsetenv("BSDBLUEZ_APPLET_DEBUG");

    client.removeDevice(
        QString::fromUtf8("/org/bluez/hci0"), QString::fromUtf8("/org/bluez/hci0/dev_11_22_33_44_55_66")
    );
    CHECK(waitUntil([&] { return !model.findDevice("/org/bluez/hci0/dev_11_22_33_44_55_66").has_value(); }));

    // Verify AddressType & Appearance parsing in BluezDbusClient::parseDeviceProps.
    QVariantMap bleMap;
    bleMap.insert(QString::fromUtf8("Address"), QString::fromUtf8("FB:5E:CD:64:80:5D"));
    bleMap.insert(QString::fromUtf8("AddressType"), QString::fromUtf8("random"));
    bleMap.insert(QString::fromUtf8("Appearance"), static_cast<uint>(0x03C2U));
    const auto bleSnap =
        BluezDbusClient::parseDeviceProps(QString::fromUtf8("/org/bluez/hci0/dev_FB_5E_CD_64_80_5D"), bleMap, {}, {});
    CHECK(bleSnap.addressType == "random" && bleSnap.appearance == 0x03C2U);

    // End-to-end Audio1 parsing + SetProfile / SetCodec + DBusMenu radio activation via BluezDbusClient.
    {
      const auto hpAddr = *bsdbluezd::BdAddr::parse("22:33:44:55:66:77");
      const std::string hpPath = "/org/bluez/hci0/dev_22_33_44_55_66_77";
      backend.m_sdpUuids = {
          "0000110b-0000-1000-8000-00805f9b34fb",
          "0000111e-0000-1000-8000-00805f9b34fb",
      };
      mgr.handleHciEvent(
          "hci0", bsdbluezd::hci::EvtInquiryResult{.entries = {bsdbluezd::hci::DiscoveryEntry{.address = hpAddr}}}
      );
      mgr.handleHciEvent(
          "hci0",
          bsdbluezd::hci::EvtConnectionComplete{
              .status = 0U,
              .handle = 0x0400U,
              .address = hpAddr,
              .linkType = bsdbluezd::hci::kLinkTypeAcl,
              .encryptionEnabled = 1U,
          }
      );
      CHECK(waitUntil([&] {
        const auto d = model.findDevice(hpPath);
        return d.has_value()
            && d->connected
            && d->activeAudioProfile == "a2dp_sink"
            && d->activeAudioCodec == "aac"
            && d->audioDspDevice == "/dev/dsp.bta2dp"
            && d->audioSampleRate == 48000U
            && d->audioChannels == 2U;
      }));

      // Trigger DBusMenu radio item for Handsfree (HFP)
      std::int32_t hfpMenuId = -1;
      for (const auto& ch : model.menuTree().children) {
        if (ch.targetPath == hpPath || !ch.children.empty()) {
          for (const auto& sub : ch.children) {
            if (sub.label == "Audio Profile") {
              for (const auto& item : sub.children) {
                if (item.actionArg == "hfp_hf") {
                  hfpMenuId = item.id;
                }
              }
            }
          }
        }
      }
      CHECK(hfpMenuId > 0);
      menu.Event(hfpMenuId, QString::fromUtf8("clicked"), QDBusVariant(0), 0);
      CHECK(waitUntil([&] {
        const auto d = model.findDevice(hpPath);
        return d.has_value()
            && d->activeAudioProfile == "hfp_hf"
            && d->activeAudioCodec == "msbc"
            && d->audioDspDevice == "/dev/dsp.bthfp"
            && d->audioSampleRate == 16000U
            && d->audioChannels == 1U;
      }));

      client.setAudioCodec(QString::fromStdString(hpPath), QString::fromUtf8("cvsd"), QString::fromUtf8("low"));
      CHECK(waitUntil([&] {
        const auto d = model.findDevice(hpPath);
        return d.has_value() && d->activeAudioCodec == "cvsd" && d->audioSampleRate == 8000U;
      }));

      mgr.handleHciEvent(
          "hci0", bsdbluezd::hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0400U, .reason = 0x16U}
      );
      client.removeDevice(QString::fromUtf8("/org/bluez/hci0"), QString::fromStdString(hpPath));
      CHECK(waitUntil([&] { return !model.findDevice(hpPath).has_value(); }));
      backend.m_sdpUuids.clear();
    }

    controller.handleMenuAction(MenuActionKind::ToggleScan, QString::fromUtf8("/org/bluez/hci0"));
    CHECK(waitUntil([&] { return !model.activeAdapter()->discovering; }));

    controller.handleMenuAction(MenuActionKind::TogglePower, QString::fromUtf8("/org/bluez/hci0"));
    CHECK(waitUntil([&] { return !model.activeAdapter()->powered; }));

    // Also launch the real bsdbluez-applet binary on the private bus (--bus=session --tray-only) and quit via DBusMenu!
    QProcess appletProc;
    QProcessEnvironment procEnv = QProcessEnvironment::systemEnvironment();
    procEnv.insert(QString::fromUtf8("QT_QPA_PLATFORM"), QString::fromUtf8("offscreen"));
    appletProc.setProcessEnvironment(procEnv);
    appletProc.start(
        QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--bus=session"), QString::fromUtf8("--tray-only")}
    );
    CHECK(appletProc.waitForStarted(3000));
    QString procSniSvc;
    CHECK(waitUntil([&] {
      const auto all = testPeer.interface()->registeredServiceNames().value();
      for (const QString& s : all) {
        if (s.startsWith(QString::fromUtf8("org.kde.StatusNotifierItem-")) && s != sni.serviceName()) {
          procSniSvc = s;
          return true;
        }
      }
      return false;
    }));
    QDBusMessage quitEv = QDBusMessage::createMethodCall(
        procSniSvc, QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("Event")
    );
    quitEv << qint32{10} << QString::fromUtf8("clicked") << QVariant::fromValue(QDBusVariant(0)) << quint32{0};
    const QDBusMessage quitRep = callAsync(testPeer, quitEv, 3000);
    if (quitRep.type() != QDBusMessage::ReplyMessage) {
      (void)std::fprintf(
          stderr, "quitEv err (%s): %s: %s\n", procSniSvc.toUtf8().constData(),
          quitRep.errorName().toUtf8().constData(), quitRep.errorMessage().toUtf8().constData()
      );
    }
    const bool exited = waitUntil([&] { return appletProc.state() == QProcess::NotRunning; });
    if (!exited) {
      (void)std::fprintf(stderr, "appletProc err: %s\n", appletProc.readAllStandardError().constData());
      appletProc.kill();
      appletProc.waitForFinished(1000);
    }
    CHECK(exited);

    // Also verify --applet mode starts cleanly on session bus and exits cleanly via DBusMenu Quit!
    QProcess appletModeProc;
    appletModeProc.setProcessEnvironment(procEnv);
    appletModeProc.start(
        QString::fromUtf8(BSDBLUEZD_APPLET_BIN), {QString::fromUtf8("--bus=session"), QString::fromUtf8("--applet")}
    );
    CHECK(appletModeProc.waitForStarted(3000));
    QString procAppletSniSvc;
    CHECK(waitUntil([&] {
      const auto all = testPeer.interface()->registeredServiceNames().value();
      for (const QString& s : all) {
        if (s.startsWith(QString::fromUtf8("org.kde.StatusNotifierItem-")) && s != sni.serviceName()) {
          procAppletSniSvc = s;
          return true;
        }
      }
      return false;
    }));
    QDBusMessage appletQuitEv = QDBusMessage::createMethodCall(
        procAppletSniSvc, QString::fromUtf8("/MenuBar"), QString::fromUtf8("com.canonical.dbusmenu"),
        QString::fromUtf8("Event")
    );
    appletQuitEv << qint32{10} << QString::fromUtf8("clicked") << QVariant::fromValue(QDBusVariant(0)) << quint32{0};
    const QDBusMessage appletQuitRep = callAsync(testPeer, appletQuitEv, 3000);
    CHECK(appletQuitRep.type() == QDBusMessage::ReplyMessage);
    const bool appletExited = waitUntil([&] { return appletModeProc.state() == QProcess::NotRunning; });
    if (!appletExited) {
      appletModeProc.kill();
      appletModeProc.waitForFinished(1000);
    }
    CHECK(appletExited);
    CHECK(appletModeProc.exitCode() == 0);

    // Test daemon vanishing cleanly triggers daemonAvailabilityChanged(false) -> unregisterFromBluez.
    pumpTimer.stop();
    daemonSvc.detach();
    ::dbus_connection_close(rawSrv);
    ::dbus_connection_unref(rawSrv);
    CHECK(waitUntil([&] { return !model.daemonAvailable(); }));
    client.refreshAll(); // offline refreshAll path

    // Test completely disconnected BluezDbusClient
    const QDBusConnection deadBus(QString::fromUtf8("dead-bluez-bus"));
    BluezDbusClient deadClient(deadBus);
    CHECK(!deadClient.isDaemonOnline());
    deadClient.refreshAll();
    BluezAgent deadAgent(deadBus);
    deadAgent.registerWithBluez();
    deadAgent.unregisterFromBluez();

    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-agent-peer"));
    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-e2e-bus"));
  }

  void testBluezAgentReregistrationOnOwnerChange(const std::string& busAddr) {
    using namespace bsdbluezd;

    const QString qtAddr = QString::fromStdString(busAddr);
    QDBusConnection agentBus = QDBusConnection::connectToBus(qtAddr, QString::fromUtf8("applet-rereg-bus"));
    CHECK(agentBus.isConnected());

    // 1. Registering while org.bluez is absent keeps isRegistered() == false.
    BluezAgent agent(agentBus);
    agent.registerWithBluez();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(waitUntil([&] {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      return !agent.isRegistered();
    }));

    // Helper to spin up a live DbusService claiming org.bluez on a fresh connection.
    struct MockDaemonInstance {
      MockDaemonInstance() = default;
      MockDaemonInstance(const MockDaemonInstance&) = delete;
      MockDaemonInstance& operator=(const MockDaemonInstance&) = delete;
      MockDaemonInstance(MockDaemonInstance&&) = delete;
      MockDaemonInstance& operator=(MockDaemonInstance&&) = delete;
      test::MockAdapterBackend backend;
      MemoryDeviceStore store;
      AgentRegistry agents;
      DbusAgentClient agentClient{nullptr};
      ForwardingNotifier forwarder;
      BluetoothManager mgr{backend, store, agents, agentClient, forwarder};
      test::MockAuthPolicy auth;
      dbus::DbusService svc{mgr, agents, auth};
      DBusConnection* raw = nullptr;
      QTimer pump;

      void start(const std::string& addr, bool allowAuth) {
        auth.setAllow(allowAuth);
        CHECK(mgr.initialize(0U).has_value());
        UniqueDbusError err;
        raw = ::dbus_connection_open_private(addr.c_str(), &err.err);
        CHECK(raw != nullptr);
        CHECK(::dbus_bus_register(raw, &err.err) != FALSE);
        agentClient.setConnection(raw);
        forwarder.target = &svc;
        CHECK(svc.attach(raw, "org.bluez").has_value());
        QObject::connect(&pump, &QTimer::timeout, &pump, [this] {
          ::dbus_connection_read_write_dispatch(raw, 0);
          while (::dbus_connection_get_dispatch_status(raw) == DBUS_DISPATCH_DATA_REMAINS) {
            ::dbus_connection_dispatch(raw);
          }
          ::dbus_connection_flush(raw);
        });
        pump.start(2);
      }

      void stop() {
        pump.stop();
        svc.detach();
        if (raw != nullptr) {
          ::dbus_connection_close(raw);
          ::dbus_connection_unref(raw);
          raw = nullptr;
        }
      }

      ~MockDaemonInstance() { stop(); }
    };

    // 2. When org.bluez appears with auth denied, RegisterAgent error keeps isRegistered() == false.
    {
      MockDaemonInstance dDenied;
      dDenied.start(busAddr, false);
      QElapsedTimer t;
      t.start();
      while (t.elapsed() < 150) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        ::usleep(5000);
      }
      CHECK(!agent.isRegistered());
      CHECK(!dDenied.agents.selectAgent().has_value());
      dDenied.stop();
      CHECK(waitUntil([&] {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return !agent.isRegistered();
      }));
    }

    // 3. Start daemon #1 (auth allowed): watcher detects org.bluez appearing and registers automatically.
    auto d1 = std::make_unique<MockDaemonInstance>();
    d1->start(busAddr, true);
    CHECK(waitUntil([&] { return d1->agents.selectAgent().has_value() && agent.isRegistered(); }));
    CHECK(d1->agents.selectAgent()->objectPath == BluezAgent::kObjectPath);

    // Triggering registerWithBluez() again when already registered is a no-op; calling after Release() handles
    // AlreadyExists if daemon still holds registration or re-registers cleanly.
    agent.registerWithBluez();
    CHECK(agent.isRegistered());

    // 4. Simulate org.bluez restart (daemon #1 stops, daemon #2 starts with fresh empty AgentRegistry).
    d1->stop();
    d1.reset();
    CHECK(waitUntil([&] { return !agent.isRegistered(); }));

    MockDaemonInstance d2;
    d2.start(busAddr, true);
    CHECK(waitUntil([&] { return d2.agents.selectAgent().has_value() && agent.isRegistered(); }));
    CHECK(d2.agents.selectAgent()->objectPath == BluezAgent::kObjectPath);

    // 5. Verify AlreadyExists reply on RegisterAgent still marks m_registered = true.
    agent.Release();
    CHECK(!agent.isRegistered());
    agent.registerWithBluez();
    CHECK(waitUntil([&] { return agent.isRegistered(); }));

    // 6. Verify RequestDefaultAgent error keeps m_registered = false.
    // (When daemon rejects agent calls, RequestDefaultAgent fails.)
    agent.Release();
    d2.auth.setAllow(false);
    agent.registerWithBluez();
    QElapsedTimer tErr;
    tErr.start();
    while (tErr.elapsed() < 150) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
      ::usleep(5000);
    }
    CHECK(!agent.isRegistered());

    // 7. Verify unregisterFromBluez() while registered, and in-flight cancellation/destruction paths.
    d2.auth.setAllow(true);
    agent.registerWithBluez();
    CHECK(waitUntil([&] { return agent.isRegistered(); }));
    agent.unregisterFromBluez();
    CHECK(!agent.isRegistered());

    // Duplicate BluezAgent on same QDBusConnection fails registerObject safely.
    agent.registerWithBluez();
    CHECK(waitUntil([&] { return agent.isRegistered(); }));
    {
      BluezAgent dupAgent(agentBus);
      dupAgent.registerWithBluez();
      CHECK(!dupAgent.isRegistered());
    }
    agent.unregisterFromBluez();

    // Cancel in-flight registration via unregisterFromBluez() and via ~BluezAgent().
    agent.registerWithBluez();
    agent.unregisterFromBluez();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    CHECK(!agent.isRegistered());
    {
      BluezAgent ephemeral(agentBus);
      ephemeral.registerWithBluez();
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    d2.stop();
    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-rereg-bus"));
  }

  void testSupersededConnectCancelsPrevious(const std::string& busAddr) {
    using namespace bsdbluezd;

    const QString qtAddr = QString::fromStdString(busAddr);
    QDBusConnection supBus = QDBusConnection::connectToBus(qtAddr, QString::fromUtf8("applet-sup-bus"));
    CHECK(supBus.isConnected());

    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    DbusAgentClient agentClient{nullptr};
    ForwardingNotifier forwarder;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    backend.m_adapters.push_back(
        AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = adapterAddr, .powered = true}
    );
    BluetoothManager mgr(backend, store, agents, agentClient, forwarder);
    test::MockAuthPolicy auth;
    auth.setAllow(true);
    dbus::DbusService svc(mgr, agents, auth);
    CHECK(mgr.initialize(1000U).has_value());

    UniqueDbusError err;
    DBusConnection* raw = ::dbus_connection_open_private(busAddr.c_str(), &err.err);
    CHECK(raw != nullptr);
    CHECK(::dbus_bus_register(raw, &err.err) != FALSE);
    agentClient.setConnection(raw);
    forwarder.target = &svc;
    CHECK(svc.attach(raw, "org.bluez").has_value());

    QTimer pump;
    QObject::connect(&pump, &QTimer::timeout, &pump, [&] {
      ::dbus_connection_read_write_dispatch(raw, 0);
      while (::dbus_connection_get_dispatch_status(raw) == DBUS_DISPATCH_DATA_REMAINS) {
        ::dbus_connection_dispatch(raw);
      }
      ::dbus_connection_flush(raw);
    });
    pump.start(2);

    const auto addrA = *BdAddr::parse("D4:36:14:C8:66:2B");
    const auto addrB = *BdAddr::parse("D4:36:14:C8:66:2C");
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = addrA,
                    .data = {2U, 0x01U, 0x06U},
                    .rssi = -60,
                },
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = addrB,
                    .data = {2U, 0x01U, 0x06U, 10U, 0x09U, 'L', 'o', 'g', 'i', ' ', 'M', '6', '5', '0'},
                    .rssi = -45,
                },
            },
        }
    );
    const QString pathA = QString::fromUtf8("/org/bluez/hci0/dev_D4_36_14_C8_66_2B");
    const QString pathB = QString::fromUtf8("/org/bluez/hci0/dev_D4_36_14_C8_66_2C");

    BluezDbusClient client(supBus);
    int failedCount = 0;
    int connectedCount = 0;
    bool gotSnapshot = false;
    QObject::connect(&client, &IBluetoothClient::operationFailed, &client, [&](const QString&) { ++failedCount; });
    QObject::connect(&client, &IBluetoothClient::operationSucceeded, &client, [&](const QString& msg) {
      if (msg == QString::fromUtf8("Device connected.")) {
        ++connectedCount;
      }
    });
    QObject::connect(
        &client, &IBluetoothClient::snapshotLoaded, &client,
        [&](const std::vector<AdapterSnapshot>&, const std::vector<DeviceSnapshot>& devices) {
          if (devices.size() == 2U) {
            gotSnapshot = true;
          }
        }
    );
    client.refreshAll();
    CHECK(waitUntil([&] { return gotSnapshot; }));

    // Start connecting A, then immediately supersede with B before A's ACL arrives.
    client.connectDevice(pathA);
    CHECK(waitUntil([&] { return backend.m_openedChannels.size() == 1U; }));
    client.connectDevice(pathB);
    CHECK(waitUntil([&] { return !backend.m_canceledConnects.empty(); }));
    CHECK(backend.m_canceledConnects[0] == addrA);

    // Controller acknowledges cancel of A; daemon automatically opens ATT channel for B.
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0x02U,
            .handle = 0U,
            .peerAddressType = AddressType::Random,
            .address = addrA,
        }
    );
    CHECK(waitUntil([&] { return backend.m_openedChannels.size() == 2U; }));
    CHECK(backend.m_openedChannels[1].remoteAddr == addrB);

    // Complete B ACL -> ATT -> SMP (JustWorks) -> GATT ready!
    const int attB = backend.m_openedChannels[1].fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0041U,
            .peerAddressType = AddressType::Random,
            .address = addrB,
        }
    );
    CHECK(backend.processWriteEvents(attB).has_value());
    CHECK(waitUntil([&] { return backend.m_openedChannels.size() == 3U; }));
    const int smpB = backend.m_openedChannels[2].fd;
    CHECK(backend.processWriteEvents(smpB).has_value());
    CHECK(!backend.m_outboundPackets[smpB].empty());
    const auto preq = backend.m_outboundPackets[smpB].back();
    CHECK(preq.size() == 7U);
    const std::array<std::uint8_t, 7> pres = {0x02U, 0x03U, 0x00U, 0x01U, 16U, 0x00U, 0x00U};
    backend.m_inboundPackets[smpB].emplace_back(pres.begin(), pres.end());
    CHECK(backend.processEvents(smpB).has_value());
    std::array<std::uint8_t, 16> zeroTk{};
    std::array<std::uint8_t, 16> nbBe{};
    nbBe.fill(0x11U);
    const auto cbBe = ble::smpC1(
        zeroTk, nbBe, std::span<const std::uint8_t, 7>(preq.data(), 7U), pres, 0x00U, adapterAddr, 0x01U, addrB
    );
    std::vector<std::uint8_t> cbPdu(17U);
    cbPdu[0] = 0x03U;
    std::ranges::reverse_copy(cbBe, cbPdu.begin() + 1);
    backend.m_inboundPackets[smpB].push_back(std::move(cbPdu));
    CHECK(backend.processEvents(smpB).has_value());
    std::vector<std::uint8_t> rbPdu(17U);
    rbPdu[0] = 0x04U;
    std::ranges::reverse_copy(nbBe, rbPdu.begin() + 1);
    backend.m_inboundPackets[smpB].push_back(std::move(rbPdu));
    CHECK(backend.processEvents(smpB).has_value());
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0041U, .enabled = 1U});

    backend.m_inboundPackets[attB].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[attB].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    CHECK(backend.processEvents(attB).has_value());

    CHECK(waitUntil([&] { return connectedCount == 1; }));
    CHECK(failedCount == 0);

    // Invalid path guard checks and active-connect cancel/disconnect branches.
    const int errBefore = failedCount;
    client.setPowered(QString(), true);
    client.setDiscoverable(QString(), true);
    client.startDiscovery(QString());
    client.stopDiscovery(QString());
    client.connectDevice(QString());
    client.disconnectDevice(QString());
    client.removeDevice(QString(), pathA);
    client.cancelPairing(QString());
    client.cancelConnect(QString());
    client.setAudioProfile(QString(), QString::fromUtf8("off"));
    CHECK(failedCount == errBefore + 10);

    const QString pathC = QString::fromUtf8("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF");
    client.connectDevice(pathC);
    client.cancelPairing(pathC);
    client.connectDevice(pathC);
    client.disconnectDevice(pathC);
    client.connectDevice(pathC);
    client.cancelConnect(pathC);
    QCoreApplication::processEvents();

    pump.stop();
    svc.detach();
    ::dbus_connection_close(raw);
    ::dbus_connection_unref(raw);
    QDBusConnection::disconnectFromBus(QString::fromUtf8("applet-sup-bus"));
  }
#endif

} // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  testDbusTypesSerialization();

#ifdef BSDBLUEZD_HAVE_DAEMON_CORE
  auto daemon = startPrivateDbus();
  CHECK(::setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address.c_str(), 1) == 0);
  testSniAndDbusMenuOverDbus(QString::fromStdString(daemon.address));
  testLiveDaemonIntegrationAndAgent(daemon.address);
  testBluezAgentReregistrationOnOwnerChange(daemon.address);
  testSupersededConnectCancelsPrevious(daemon.address);
#endif

  (void)std::printf("test_applet_dbus: ALL PASSED\n");
  return 0;
}

#include "moc_test_applet_dbus.inc"

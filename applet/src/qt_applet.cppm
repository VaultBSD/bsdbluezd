/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include "dbus_metatypes.hpp"

#include <QByteArray>
#include <QCheckBox> // Keep before <QColor>/<QPalette> for Clang 23 clangd module ODR checks.
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDialog>
#include <QEvent>
#include <QFrame>
#include <QHideEvent>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMainWindow>
#include <QMap>
#include <QObject>
#include <QPalette>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>
#include <QVariantMap>
#include <QWidget>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

export module bsdbluez.applet.qt;
import bsdbluez.applet.types;
import bsdbluez.applet.model;

namespace bsdbluez::applet {

  export using bsdbluez::applet::BluezInterfaceMap;
  export using bsdbluez::applet::BluezObjectMap;
  export using bsdbluez::applet::DbusMenuEvent;
  export using bsdbluez::applet::DbusMenuEventList;
  export using bsdbluez::applet::DbusMenuLayoutItem;
  export using bsdbluez::applet::DbusMenuPropItem;
  export using bsdbluez::applet::DbusMenuPropList;
  export using bsdbluez::applet::DbusMenuRemovedProp;
  export using bsdbluez::applet::DbusMenuRemovedPropList;
  export using bsdbluez::applet::Int32List;
  export using bsdbluez::applet::SniPixmap;
  export using bsdbluez::applet::SniPixmapList;
  export using bsdbluez::applet::SniToolTip;

  /// @brief Register all custom StatusNotifierItem, DBusMenu, and BlueZ metatypes with Qt6DBus.
  export void registerAllDbusTypes();

  /// @brief Extract a D-Bus object path string from a QVariant holding QDBusObjectPath or QString.
  /// @param variant Source QVariant from D-Bus properties.
  /// @return Object path string, or fallback string conversion.
  export [[nodiscard]] QString dbusObjectPathString(const QVariant& variant);

  /// @brief Convert a QImage (ARGB32 native) into StatusNotifierItem network-byte-order `(iiay)`.
  /// @param img Source image rendered in ARGB32 format.
  /// @return SniPixmap with big-endian ARGB pixel bytes.
  export [[nodiscard]] SniPixmap imageToSniPixmap(const QImage& img);

  /// @brief Render a crisp vector Bluetooth glyph at an arbitrary square pixel size.
  /// @param state Visual Bluetooth state controlling badge / disabled styling.
  /// @param size Square pixel dimension (e.g. 22, 48).
  /// @param style Tray icon color/monochrome rendering preference.
  /// @param darkTheme True when the active desktop panel/theme is dark (used to contrast monochrome glyphs).
  /// @return Transparent-background QImage in Format_ARGB32.
  export [[nodiscard]] QImage renderBluetoothImage(
      TrayVisualState state, int size, TrayIconStyle style = TrayIconStyle::Auto, bool darkTheme = true
  );

  /// @brief Render standard 22px and 48px StatusNotifierItem pixmaps for reliable Noctalia & KDE display.
  /// @param state Visual Bluetooth state.
  /// @param style Tray icon color/monochrome rendering preference.
  /// @param darkTheme True when the active desktop panel/theme is dark.
  /// @return SniPixmapList containing 22x22 and 48x48 network-byte-order pixmaps.
  export [[nodiscard]] SniPixmapList
  renderTraySniPixmaps(TrayVisualState state, TrayIconStyle style = TrayIconStyle::Auto, bool darkTheme = true);

  /// @brief Build a multi-resolution QIcon for window/titlebar decoration.
  /// @param state Visual Bluetooth state.
  /// @param style Tray icon color/monochrome rendering preference.
  /// @param darkTheme True when the active desktop panel/theme is dark.
  /// @return QIcon backed by theme fallback or generated pixmaps.
  export [[nodiscard]] QIcon
  buildWindowIcon(TrayVisualState state, TrayIconStyle style = TrayIconStyle::Color, bool darkTheme = true);

  /// @brief Load persisted tray icon style preference from QSettings (INI format).
  /// @param customIniPath Optional INI path override (for unit tests; empty uses standard XDG config location).
  /// @return Persisted TrayIconStyle, defaulting to TrayIconStyle::Auto when unset or invalid.
  export [[nodiscard]] TrayIconStyle loadTrayIconStyleSetting(const QString& customIniPath = {});

  /// @brief Persist tray icon style preference via QSettings (INI format).
  /// @param style Tray icon style preference to store.
  /// @param customIniPath Optional INI path override (for unit tests; empty uses standard XDG config location).
  export void saveTrayIconStyleSetting(TrayIconStyle style, const QString& customIniPath = {});

  /// @brief System color-scheme preference matching org.freedesktop.appearance color-scheme values.
  export enum class SystemColorScheme : std::uint8_t {
    /// @brief No explicit dark or light preference reported by the platform or portal.
    Unknown = 0U,
    /// @brief Platform or XDG portal requests a dark appearance.
    PreferDark = 1U,
    /// @brief Platform or XDG portal requests a light appearance.
    PreferLight = 2U,
  };

  /// @brief Return whether the given QPalette uses a dark window background.
  /// @param palette Palette to inspect.
  /// @return True when QPalette::Window lightness is below 0.5.
  export [[nodiscard]] bool isDarkPalette(const QPalette& palette);

  /// @brief Compute a readable muted secondary text color for the given QPalette.
  /// @param palette Active widget or application palette.
  /// @return Placeholder/muted foreground color guaranteed to contrast with QPalette::Window.
  export [[nodiscard]] QColor mutedTextColor(const QPalette& palette);

  /// @brief Build a complete dark QPalette suitable for Fusion when no platform theme plugin is loaded.
  /// @return Dark QPalette with Active, Inactive, Disabled, and bevel color roles populated.
  export [[nodiscard]] QPalette buildDarkFallbackPalette();

  /// @brief Parse an XDG Desktop Portal org.freedesktop.appearance.color-scheme reply variant.
  /// @param value Raw QVariant returned by org.freedesktop.portal.Settings.Read or SettingChanged.
  /// @return Decoded SystemColorScheme value (Unknown if unrecognized or invalid).
  export [[nodiscard]] SystemColorScheme parsePortalColorSchemeReply(const QVariant& value);

  /// @brief Resolve effective color-scheme preference from Qt style hints and XDG portal fallback.
  /// @param styleHintsScheme Preference reported by QStyleHints::colorScheme().
  /// @param portalScheme Preference reported by org.freedesktop.portal.Settings.
  /// @return Effective SystemColorScheme preferring styleHintsScheme when known, else portalScheme.
  export [[nodiscard]] SystemColorScheme
  resolveEffectiveColorScheme(SystemColorScheme styleHintsScheme, SystemColorScheme portalScheme);

  /// @brief Choose a fallback QT_QPA_PLATFORMTHEME plugin name when none is configured in the environment.
  /// @param hasEnvOverride True when QT_QPA_PLATFORMTHEME is already defined in the environment.
  /// @param kdeGlobalsExists True when a kdeglobals configuration file exists in XDG config.
  /// @param hasKdePlugin True when KDEPlasmaPlatformTheme6.so is present in Qt platformthemes plugins.
  /// @param hasPortalPlugin True when libqxdgdesktopportal.so is present in Qt platformthemes plugins.
  /// @return Platform theme name ("kde", "xdgdesktopportal"), or empty string if no override should be applied.
  export [[nodiscard]] QString
  selectDefaultPlatformTheme(bool hasEnvOverride, bool kdeGlobalsExists, bool hasKdePlugin, bool hasPortalPlugin);

  /// @brief Configure QT_QPA_PLATFORMTHEME before QApplication creation when unset and a platform plugin is available.
  export void configureDefaultPlatformTheme();

  /// @brief Synchronizes QApplication palette with system KDE/QStyleHints and XDG Desktop Portal color-scheme.
  export class ThemeSync final : public QObject {
    Q_OBJECT

  public:
    /// @brief Construct ThemeSync bound to the session D-Bus connection.
    /// @param sessionBus Session D-Bus connection used to query org.freedesktop.portal.Settings.
    /// @param parent Optional QObject parent.
    explicit ThemeSync(QDBusConnection sessionBus, QObject* parent = nullptr);

    /// @brief Destructor.
    ~ThemeSync() override;

    ThemeSync(const ThemeSync&) = delete;
    ThemeSync& operator=(const ThemeSync&) = delete;
    ThemeSync(ThemeSync&&) = delete;
    ThemeSync& operator=(ThemeSync&&) = delete;

    /// @brief Query initial system/portal color-scheme, apply fallback dark palette if needed, and watch live changes.
    void applyInitialTheme();

    /// @brief Reconcile QApplication palette against explicit style-hints and portal color-scheme preferences.
    /// @param styleHintsScheme Current preference from QStyleHints::colorScheme().
    /// @param portalScheme Current preference from org.freedesktop.portal.Settings.
    void syncWithSchemes(SystemColorScheme styleHintsScheme, SystemColorScheme portalScheme);

    /// @brief Return whether ThemeSync currently holds an injected fallback dark palette.
    /// @return True if ThemeSync applied buildDarkFallbackPalette() over a light default palette.
    [[nodiscard]] bool isUsingFallbackDarkPalette() const noexcept { return m_appliedFallbackDark; }

    /// @brief Return the last known color-scheme preference reported by XDG Desktop Portal.
    /// @return Most recent SystemColorScheme observed from portal Read or SettingChanged.
    [[nodiscard]] SystemColorScheme lastPortalScheme() const noexcept { return m_portalScheme; }

  Q_SIGNALS:
    /// @brief Emitted when effective dark/light theme state is evaluated or updated.
    /// @param isDark True when the active application palette is dark.
    void themeChanged(bool isDark);

  private Q_SLOTS:
    void onPortalSettingChanged(const QString& ns, const QString& key, const QDBusVariant& value);

  private:
    [[nodiscard]] SystemColorScheme queryPortalColorScheme() const;
    [[nodiscard]] static SystemColorScheme currentStyleHintsScheme();
    void logThemeState(SystemColorScheme styleHintsScheme, SystemColorScheme resolved) const;

    QDBusConnection m_bus;
    QPalette m_savedLightPalette;
    SystemColorScheme m_portalScheme = SystemColorScheme::Unknown;
    bool m_hasSavedLightPalette = false;
    bool m_appliedFallbackDark = false;
    bool m_subscribed = false;
  };

  /// @brief Abstract Qt QObject interface decoupling UI/Controller from live org.bluez D-Bus calls.
  export class IBluetoothClient : public QObject {
    Q_OBJECT

  public:
    /// @brief Construct an IBluetoothClient with optional QObject parent.
    explicit IBluetoothClient(QObject* parent = nullptr);

    /// @brief Virtual destructor.
    ~IBluetoothClient() override;

    IBluetoothClient(const IBluetoothClient&) = delete;
    IBluetoothClient& operator=(const IBluetoothClient&) = delete;
    IBluetoothClient(IBluetoothClient&&) = delete;
    IBluetoothClient& operator=(IBluetoothClient&&) = delete;

    /// @brief Fetch full ManagedObjects state asynchronously and subscribe to daemon signals.
    virtual void refreshAll() = 0;

    /// @brief Set org.bluez.Adapter1.Powered property asynchronously.
    /// @param adapterPath Target adapter D-Bus object path.
    /// @param powered Desired power state.
    virtual void setPowered(const QString& adapterPath, bool powered) = 0;

    /// @brief Set org.bluez.Adapter1.Discoverable property asynchronously.
    /// @param adapterPath Target adapter D-Bus object path.
    /// @param discoverable Desired discoverability state.
    virtual void setDiscoverable(const QString& adapterPath, bool discoverable) = 0;

    /// @brief Call org.bluez.Adapter1.StartDiscovery asynchronously.
    /// @param adapterPath Target adapter D-Bus object path.
    virtual void startDiscovery(const QString& adapterPath) = 0;

    /// @brief Call org.bluez.Adapter1.StopDiscovery asynchronously.
    /// @param adapterPath Target adapter D-Bus object path.
    virtual void stopDiscovery(const QString& adapterPath) = 0;

    /// @brief Connect to a device (auto-pairing and trusting first if currently unpaired).
    /// @param devicePath Target device D-Bus object path.
    virtual void connectDevice(const QString& devicePath) = 0;

    /// @brief Disconnect an active device connection.
    /// @param devicePath Target device D-Bus object path.
    virtual void disconnectDevice(const QString& devicePath) = 0;

    /// @brief Remove/forget a device via org.bluez.Adapter1.RemoveDevice.
    /// @param adapterPath Owning adapter D-Bus object path.
    /// @param devicePath Device D-Bus object path to remove.
    virtual void removeDevice(const QString& adapterPath, const QString& devicePath) = 0;

    /// @brief Cancel an active pairing flow on the specified device.
    /// @param devicePath Target device D-Bus object path.
    virtual void cancelPairing(const QString& devicePath) = 0;

    /// @brief Cancel an in-flight pairing or connection attempt for the specified device.
    /// @param devicePath Target device D-Bus object path.
    virtual void cancelConnect(const QString& devicePath) = 0;

    /// @brief Call org.vaultbsd.bsdbluezd.Audio1.SetProfile asynchronously.
    /// @param devicePath Target device D-Bus object path.
    /// @param profile Desired profile ("a2dp_sink", "hfp_hf", or "off").
    virtual void setAudioProfile(const QString& devicePath, const QString& profile) = 0;

    /// @brief Call org.vaultbsd.bsdbluezd.Audio1.SetCodec asynchronously.
    /// @param devicePath Target device D-Bus object path.
    /// @param codec Desired codec ("aac", "sbc", "msbc", or "cvsd").
    /// @param quality Desired quality preset ("high", "medium", or "low").
    virtual void setAudioCodec(const QString& devicePath, const QString& codec, const QString& quality) = 0;

  Q_SIGNALS:
    /// @brief Emitted when org.bluez appears or vanishes on D-Bus.
    void daemonAvailabilityChanged(bool available);

    /// @brief Emitted when a full ManagedObjects snapshot finishes loading.
    void snapshotLoaded(
        std::vector<bsdbluez::applet::AdapterSnapshot> adapters, std::vector<bsdbluez::applet::DeviceSnapshot> devices
    );

    /// @brief Emitted when an adapter is added or modified.
    void adapterUpdated(bsdbluez::applet::AdapterSnapshot adapter);

    /// @brief Emitted when an adapter is removed.
    void adapterRemoved(QString adapterPath);

    /// @brief Emitted when a device is added or modified.
    void deviceUpdated(bsdbluez::applet::DeviceSnapshot device);

    /// @brief Emitted when a device is removed.
    void deviceRemoved(QString devicePath);

    /// @brief Emitted when an asynchronous operation completes with an error message.
    void operationFailed(QString message);

    /// @brief Emitted when an asynchronous operation produces a status message.
    void operationSucceeded(QString message);
  };

  /// @brief Live Qt6DBus client communicating with org.bluez (bsdbluezd or BlueZ).
  export class BluezDbusClient final : public IBluetoothClient, protected QDBusContext {
    Q_OBJECT

  public:
    /// @brief Construct a client bound to a specific QDBusConnection (system or session).
    /// @param bus D-Bus connection to query org.bluez on.
    /// @param parent Optional QObject parent.
    explicit BluezDbusClient(QDBusConnection bus, QObject* parent = nullptr);

    /// @brief Destructor canceling in-flight D-Bus watchers cleanly.
    ~BluezDbusClient() override;

    BluezDbusClient(const BluezDbusClient&) = delete;
    BluezDbusClient& operator=(const BluezDbusClient&) = delete;
    BluezDbusClient(BluezDbusClient&&) = delete;
    BluezDbusClient& operator=(BluezDbusClient&&) = delete;

    /// @brief Check whether org.bluez currently has an active bus owner.
    [[nodiscard]] bool isDaemonOnline() const;

    /// @copydoc IBluetoothClient::refreshAll
    void refreshAll() override;

    /// @copydoc IBluetoothClient::setPowered
    void setPowered(const QString& adapterPath, bool powered) override;

    /// @copydoc IBluetoothClient::setDiscoverable
    void setDiscoverable(const QString& adapterPath, bool discoverable) override;

    /// @copydoc IBluetoothClient::startDiscovery
    void startDiscovery(const QString& adapterPath) override;

    /// @copydoc IBluetoothClient::stopDiscovery
    void stopDiscovery(const QString& adapterPath) override;

    /// @copydoc IBluetoothClient::connectDevice
    void connectDevice(const QString& devicePath) override;

    /// @copydoc IBluetoothClient::disconnectDevice
    void disconnectDevice(const QString& devicePath) override;

    /// @copydoc IBluetoothClient::removeDevice
    void removeDevice(const QString& adapterPath, const QString& devicePath) override;

    /// @copydoc IBluetoothClient::cancelPairing
    void cancelPairing(const QString& devicePath) override;

    /// @copydoc IBluetoothClient::cancelConnect
    void cancelConnect(const QString& devicePath) override;

    /// @copydoc IBluetoothClient::setAudioProfile
    void setAudioProfile(const QString& devicePath, const QString& profile) override;

    /// @copydoc IBluetoothClient::setAudioCodec
    void setAudioCodec(const QString& devicePath, const QString& codec, const QString& quality) override;

    /// @brief Parse an org.bluez.Adapter1 property map into AdapterSnapshot.
    /// @param path Object path of the adapter.
    /// @param props Interface property dictionary.
    /// @return Populated AdapterSnapshot.
    [[nodiscard]] static AdapterSnapshot parseAdapterProps(const QString& path, const QVariantMap& props);

    /// @brief Parse an org.bluez.Device1 (+ optional Battery1 and Audio1) property map into DeviceSnapshot.
    /// @param path Object path of the device.
    /// @param devProps Device1 property dictionary.
    /// @param batProps Optional Battery1 property dictionary.
    /// @param audioProps Optional org.vaultbsd.bsdbluezd.Audio1 property dictionary.
    /// @return Populated DeviceSnapshot.
    [[nodiscard]] static DeviceSnapshot parseDeviceProps(
        const QString& path, const QVariantMap& devProps, const QVariantMap& batProps,
        const QVariantMap& audioProps = {}
    );

  private Q_SLOTS:
    void onBluezRegistered();
    void onBluezUnregistered();
    void onInterfacesAdded(const QDBusObjectPath& path, const bsdbluez::applet::BluezInterfaceMap& ifaces);
    void onInterfacesRemoved(const QDBusObjectPath& path, const QStringList& ifaces);
    void onPropertiesChanged(
        const QString& interfaceName, const QVariantMap& changed, const QStringList& invalidated,
        const QDBusMessage& msg
    );

  private:
    void subscribeSignals();
    void applyPropertyPatch(const QString& path, const QString& iface, const QVariantMap& changed);
    void setAdapterBoolProperty(const QString& adapterPath, const QString& propName, bool value);
    void callDeviceConnect(const QString& devicePath, std::uint64_t generation);
    void setDeviceTrustedAndConnect(const QString& devicePath, std::uint64_t generation);
    void launchCall(const QDBusPendingCall& call, std::function<void(QDBusPendingCallWatcher*)> onFinished);
    void launchVoidCall(
        const QDBusMessage& msg, int timeoutMs, const QString& errPrefix, const QString& okMsg = {},
        bool refreshOnError = false
    );

    QDBusConnection m_bus;
    std::unique_ptr<QDBusServiceWatcher> m_watcher;
    std::vector<std::unique_ptr<QDBusPendingCallWatcher>> m_pendingWatchers;
    BluezObjectMap m_cachedObjects;
    QString m_activeConnectPath;
    std::uint64_t m_connectGeneration = 0;
    bool m_signalsSubscribed = false;
  };

  /// @brief D-Bus org.bluez.Agent1 implementation handling interactive pairing prompts asynchronously.
  export class BluezAgent final : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.bluez.Agent1")

  public:
    /// @brief Fixed object path exported on D-Bus for org.bluez.Agent1.
    static constexpr auto kObjectPath = "/org/vaultbsd/bsdbluez/agent";

    /// @brief Construct agent exporting org.bluez.Agent1 on the given bus.
    /// @param bus System or session bus matching org.bluez.
    /// @param parent Optional QObject parent.
    explicit BluezAgent(QDBusConnection bus, QObject* parent = nullptr);

    /// @brief Unregister from AgentManager1 and D-Bus on destruction.
    ~BluezAgent() override;

    BluezAgent(const BluezAgent&) = delete;
    BluezAgent& operator=(const BluezAgent&) = delete;
    BluezAgent(BluezAgent&&) = delete;
    BluezAgent& operator=(BluezAgent&&) = delete;

    /// @brief Export /org/vaultbsd/bsdbluez/agent and register with org.bluez.AgentManager1.
    void registerWithBluez();

    /// @brief Unregister from org.bluez.AgentManager1 if previously registered.
    void unregisterFromBluez();

    /// @brief Supply the user's decision for the currently pending delayed Agent1 call.
    /// @param accepted True to accept/authorize, false to reject.
    /// @param secret Optional PIN string or numeric passkey entered by user.
    void respondToPendingPrompt(bool accepted, const QString& secret = {});

    /// @brief Query whether an interactive Agent1 call is awaiting user input.
    [[nodiscard]] bool hasPendingPrompt() const noexcept { return m_pendingMessage.has_value(); }

    /// @brief Query whether the agent is currently registered with org.bluez.AgentManager1.
    [[nodiscard]] bool isRegistered() const noexcept { return m_registered; }

  public Q_SLOTS:
    /// @brief BlueZ Agent1.Release().
    Q_SCRIPTABLE void Release();

    /// @brief BlueZ Agent1.RequestPinCode(o device) -> s.
    Q_SCRIPTABLE QString RequestPinCode(const QDBusObjectPath& device);

    /// @brief BlueZ Agent1.DisplayPinCode(o device, s pincode).
    Q_SCRIPTABLE void DisplayPinCode(const QDBusObjectPath& device, const QString& pincode);

    /// @brief BlueZ Agent1.RequestPasskey(o device) -> u.
    Q_SCRIPTABLE quint32 RequestPasskey(const QDBusObjectPath& device);

    /// @brief BlueZ Agent1.DisplayPasskey(o device, u passkey, q entered).
    Q_SCRIPTABLE void DisplayPasskey(const QDBusObjectPath& device, quint32 passkey, quint16 entered);

    /// @brief BlueZ Agent1.RequestConfirmation(o device, u passkey).
    Q_SCRIPTABLE void RequestConfirmation(const QDBusObjectPath& device, quint32 passkey);

    /// @brief BlueZ Agent1.RequestAuthorization(o device).
    Q_SCRIPTABLE void RequestAuthorization(const QDBusObjectPath& device);

    /// @brief BlueZ Agent1.AuthorizeService(o device, s uuid).
    Q_SCRIPTABLE void AuthorizeService(const QDBusObjectPath& device, const QString& uuid);

    /// @brief BlueZ Agent1.Cancel().
    Q_SCRIPTABLE void Cancel();

  Q_SIGNALS:
    /// @brief Emitted when UI should present a pairing/authorization dialog.
    void pairingPromptRequested(bsdbluez::applet::PairingPrompt prompt);

    /// @brief Emitted when an active pairing/authorization flow is canceled or dismissed.
    void pairingPromptCanceled();

  private Q_SLOTS:
    void onBluezOwnerChanged(const QString& serviceName, const QString& oldOwner, const QString& newOwner);

  private:
    void launchCall(const QDBusPendingCall& call, std::function<void(QDBusPendingCallWatcher*)> onFinished);
    void rejectPendingLocked();

    QDBusConnection m_bus;
    std::unique_ptr<QDBusServiceWatcher> m_watcher;
    std::vector<std::unique_ptr<QDBusPendingCallWatcher>> m_pendingWatchers;
    bool m_objectExported = false;
    bool m_registered = false;
    bool m_registering = false;
    std::uint64_t m_regGeneration = 0U;
    std::optional<QDBusMessage> m_pendingMessage;
    PairingKind m_pendingKind = PairingKind::Confirmation;
  };

  /// @brief D-Bus com.canonical.dbusmenu server exported at /MenuBar for Noctalia and KDE Plasma trays.
  export class DbusMenuService final : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.canonical.dbusmenu")
    /// @brief DBusMenu protocol version property.
  Q_SCRIPTABLE Q_PROPERTY(quint32 Version READ version CONSTANT)
      /// @brief Layout reading direction property.
      Q_SCRIPTABLE Q_PROPERTY(QString TextDirection READ textDirection CONSTANT)
      /// @brief Menu operational status property.
      Q_SCRIPTABLE Q_PROPERTY(QString Status READ status CONSTANT)
      /// @brief Extra icon theme search paths property.
      Q_SCRIPTABLE Q_PROPERTY(QStringList IconThemePath READ iconThemePath CONSTANT)

          public :
      /// @brief D-Bus object path exported for StatusNotifierItem::Menu.
      static constexpr auto kObjectPath = "/MenuBar";

    /// @brief Construct DBusMenu server backed by an AppletStateModel.
    /// @param model Non-owning pointer to shared AppletStateModel (must outlive service).
    /// @param bus Session D-Bus connection where StatusNotifierItem lives.
    /// @param parent Optional QObject parent.
    explicit DbusMenuService(const AppletStateModel* model, QDBusConnection bus, QObject* parent = nullptr);

    /// @brief Unregister /MenuBar on destruction.
    ~DbusMenuService() override;

    DbusMenuService(const DbusMenuService&) = delete;
    DbusMenuService& operator=(const DbusMenuService&) = delete;
    DbusMenuService(DbusMenuService&&) = delete;
    DbusMenuService& operator=(DbusMenuService&&) = delete;

    /// @brief Register /MenuBar on the session bus.
    /// @return True if registration succeeded (or already registered).
    [[nodiscard]] bool registerOnBus();

    /// @brief Emit LayoutUpdated signal after AppletStateModel changes.
    void notifyModelChanged();

    /// @brief Build property map for a pure MenuNode filtered by requested names.
    [[nodiscard]] static QVariantMap encodeNodeProperties(const MenuNode& node, const QStringList& propertyNames);

    /// @brief Build a recursive DbusMenuLayoutItem from a MenuNode tree.
    [[nodiscard]] static DbusMenuLayoutItem
    encodeLayoutItem(const MenuNode& node, qint32 recursionDepth, const QStringList& propertyNames);

    /// @brief com.canonical.dbusmenu Version property (always 3).
    [[nodiscard]] static quint32 version() noexcept { return 3U; }

    /// @brief com.canonical.dbusmenu TextDirection property ("ltr").
    [[nodiscard]] static QString textDirection() { return QString::fromUtf8("ltr"); }

    /// @brief com.canonical.dbusmenu Status property ("normal").
    [[nodiscard]] static QString status() { return QString::fromUtf8("normal"); }

    /// @brief com.canonical.dbusmenu IconThemePath property (uses standard freedesktop icons).
    [[nodiscard]] static QStringList iconThemePath() { return {}; }

  public Q_SLOTS:
    /// @brief com.canonical.dbusmenu.GetLayout(i, i, as) -> (u, (ia{sv}av)).
    Q_SCRIPTABLE quint32 GetLayout(
        qint32 parentId, qint32 recursionDepth, const QStringList& propertyNames,
        bsdbluez::applet::DbusMenuLayoutItem& layout
    ) const;

    /// @brief com.canonical.dbusmenu.GetGroupProperties(ai, as) -> a(ia{sv}).
    [[nodiscard]] Q_SCRIPTABLE bsdbluez::applet::DbusMenuPropList
    GetGroupProperties(const bsdbluez::applet::Int32List& ids, const QStringList& propertyNames) const;

    /// @brief com.canonical.dbusmenu.GetProperty(i, s) -> v.
    [[nodiscard]] Q_SCRIPTABLE QDBusVariant GetProperty(qint32 id, const QString& name) const;

    /// @brief com.canonical.dbusmenu.Event(i, s, v, u).
    Q_SCRIPTABLE void Event(qint32 id, const QString& eventId, const QDBusVariant& data, quint32 timestamp);

    /// @brief com.canonical.dbusmenu.EventGroup(a(isvu)) -> ai.
    Q_SCRIPTABLE bsdbluez::applet::Int32List EventGroup(const bsdbluez::applet::DbusMenuEventList& events);

    /// @brief com.canonical.dbusmenu.AboutToShow(i) -> b.
    Q_SCRIPTABLE bool AboutToShow(qint32 id);

    /// @brief com.canonical.dbusmenu.AboutToShowGroup(ai) -> (ai, ai).
    Q_SCRIPTABLE bsdbluez::applet::Int32List
    AboutToShowGroup(const bsdbluez::applet::Int32List& ids, bsdbluez::applet::Int32List& idErrors);

  Q_SIGNALS:
    /// @brief Emitted when properties on individual menu items change.
    Q_SCRIPTABLE void ItemsPropertiesUpdated(
        const bsdbluez::applet::DbusMenuPropList& updatedProps,
        const bsdbluez::applet::DbusMenuRemovedPropList& removedProps
    );

    /// @brief Emitted when the menu layout structure changed for the given parent.
    Q_SCRIPTABLE void LayoutUpdated(quint32 revision, qint32 parent);

    /// @brief Emitted locally (not exported on D-Bus) when a menu item click activates an action.
    void actionTriggered(bsdbluez::applet::MenuActionKind kind, QString targetPath, QString actionArg);

    /// @brief Emitted locally (not exported on D-Bus) when AboutToShow is called for root (id == 0).
    void aboutToOpenRootMenu();

  private:
    [[nodiscard]] const MenuNode* findNodeById(const MenuNode& root, qint32 id) const noexcept;

    const AppletStateModel* m_model = nullptr;
    QDBusConnection m_bus;
    bool m_registered = false;
    std::uint32_t m_lastNotifiedRevision = 0U;
  };

  /// @brief D-Bus org.kde.StatusNotifierItem server for VaultBSD/noctalia and KDE Plasma trays.
  export class SniService final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierItem")
    /// @brief SNI Category property ("Hardware").
  Q_SCRIPTABLE Q_PROPERTY(QString Category READ category CONSTANT)
      /// @brief SNI Id property ("bsdbluez-applet").
      Q_SCRIPTABLE Q_PROPERTY(QString Id READ id CONSTANT)
      /// @brief SNI Title property.
      Q_SCRIPTABLE Q_PROPERTY(QString Title READ title NOTIFY NewTitle)
      /// @brief SNI Status property.
      Q_SCRIPTABLE Q_PROPERTY(QString Status READ status NOTIFY NewStatus)
      /// @brief SNI WindowId property.
      Q_SCRIPTABLE Q_PROPERTY(quint32 WindowId READ windowId CONSTANT)
      /// @brief SNI IconName property.
      Q_SCRIPTABLE Q_PROPERTY(QString IconName READ iconName NOTIFY NewIcon)
      /// @brief SNI IconPixmap property.
      Q_SCRIPTABLE Q_PROPERTY(bsdbluez::applet::SniPixmapList IconPixmap READ iconPixmap NOTIFY NewIcon)
      /// @brief SNI OverlayIconName property.
      Q_SCRIPTABLE Q_PROPERTY(QString OverlayIconName READ overlayIconName NOTIFY NewOverlayIcon)
      /// @brief SNI OverlayIconPixmap property.
      Q_SCRIPTABLE Q_PROPERTY(
          bsdbluez::applet::SniPixmapList OverlayIconPixmap READ overlayIconPixmap NOTIFY NewOverlayIcon
      )
      /// @brief SNI AttentionIconName property.
      Q_SCRIPTABLE Q_PROPERTY(QString AttentionIconName READ attentionIconName NOTIFY NewAttentionIcon)
      /// @brief SNI AttentionIconPixmap property.
      Q_SCRIPTABLE Q_PROPERTY(
          bsdbluez::applet::SniPixmapList AttentionIconPixmap READ attentionIconPixmap NOTIFY NewAttentionIcon
      )
      /// @brief SNI AttentionMovieName property.
      Q_SCRIPTABLE Q_PROPERTY(QString AttentionMovieName READ attentionMovieName CONSTANT)
      /// @brief SNI ToolTip property Tuple.
      Q_SCRIPTABLE Q_PROPERTY(bsdbluez::applet::SniToolTip ToolTip READ toolTip NOTIFY NewToolTip)
      /// @brief SNI ItemIsMenu flag (false).
      Q_SCRIPTABLE Q_PROPERTY(bool ItemIsMenu READ itemIsMenu CONSTANT)
      /// @brief SNI DBusMenu object path (/MenuBar).
      Q_SCRIPTABLE Q_PROPERTY(QDBusObjectPath Menu READ menu CONSTANT)

          public :
      /// @brief Standard StatusNotifierItem object path.
      static constexpr auto kObjectPath = "/StatusNotifierItem";

    /// @brief Construct SNI service backed by an AppletStateModel.
    /// @param model Non-owning pointer to shared AppletStateModel.
    /// @param sessionBus Session D-Bus connection where StatusNotifierWatcher lives.
    /// @param parent Optional QObject parent.
    explicit SniService(const AppletStateModel* model, QDBusConnection sessionBus, QObject* parent = nullptr);

    /// @brief Unregister D-Bus object and owned SNI service name on destruction.
    ~SniService() override;

    SniService(const SniService&) = delete;
    SniService& operator=(const SniService&) = delete;
    SniService(SniService&&) = delete;
    SniService& operator=(SniService&&) = delete;

    /// @brief Own `org.kde.StatusNotifierItem-<pid>-<n>`, export object, and register with StatusNotifierWatcher.
    /// @return True if object and service name registered cleanly.
    [[nodiscard]] bool start();

    /// @brief Refresh cached icon/tooltip/status and emit SNI property change signals.
    void syncFromModel();

    /// @brief Update tray icon rendering style (auto desktop symbolic vs forced monochrome/color).
    /// @param style Desired tray icon style.
    void setIconStyle(TrayIconStyle style);

    /// @brief Return currently configured tray icon style.
    [[nodiscard]] TrayIconStyle iconStyle() const noexcept { return m_iconStyle; }

    /// @brief Update whether desktop environment uses dark panel/theme colors for monochrome contrast.
    /// @param darkTheme True for light monochrome glyph on dark panels; false for dark glyph on light panels.
    void setDarkTheme(bool darkTheme);

    /// @brief Return whether SniService renders monochrome pixmaps for a dark theme.
    [[nodiscard]] bool isDarkTheme() const noexcept { return m_darkTheme; }

    /// @brief Register current service name with org.kde.StatusNotifierWatcher if online.
    void registerWithWatcher();

    /// @brief Return unique StatusNotifierItem bus name owned by this process.
    [[nodiscard]] const QString& serviceName() const noexcept { return m_serviceName; }

    /// @brief SNI Category ("Hardware").
    [[nodiscard]] static QString category() { return QString::fromUtf8("Hardware"); }

    /// @brief SNI Id ("bsdbluez-applet").
    [[nodiscard]] static QString id() { return QString::fromUtf8("bsdbluez-applet"); }

    /// @brief SNI Title summarizing current Bluetooth state.
    [[nodiscard]] QString title() const;

    /// @brief SNI Status ("Passive" or "Active").
    [[nodiscard]] QString status() const;

    /// @brief Associated X11/Wayland window ID (0 for tray-managed popups).
    [[nodiscard]] static quint32 windowId() noexcept { return 0U; }

    /// @brief Freedesktop IconName matching current state.
    [[nodiscard]] QString iconName() const;

    /// @brief Rendered ARGB32 IconPixmap list matching current state.
    [[nodiscard]] SniPixmapList iconPixmap() const;

    /// @brief Overlay icon name (unused, empty string).
    [[nodiscard]] static QString overlayIconName() { return {}; }

    /// @brief Overlay pixmap list (empty).
    [[nodiscard]] static SniPixmapList overlayIconPixmap() { return {}; }

    /// @brief Attention icon name (empty unless NeedsAttention).
    [[nodiscard]] static QString attentionIconName() { return {}; }

    /// @brief Attention pixmap list (empty).
    [[nodiscard]] static SniPixmapList attentionIconPixmap() { return {}; }

    /// @brief Attention animation name (empty).
    [[nodiscard]] static QString attentionMovieName() { return {}; }

    /// @brief SNI ToolTip tuple summarizing adapter and connected devices.
    [[nodiscard]] SniToolTip toolTip() const;

    /// @brief False so left-click triggers Activate (opens manager window) and right-click opens DBusMenu.
    [[nodiscard]] static bool itemIsMenu() noexcept { return false; }

    /// @brief Object path to com.canonical.dbusmenu (/MenuBar).
    [[nodiscard]] static QDBusObjectPath menu();

  public Q_SLOTS:
    /// @brief StatusNotifierItem.Activate(i x, i y).
    Q_SCRIPTABLE void Activate(qint32 x, qint32 y);

    /// @brief StatusNotifierItem.SecondaryActivate(i x, i y).
    Q_SCRIPTABLE void SecondaryActivate(qint32 x, qint32 y);

    /// @brief StatusNotifierItem.ContextMenu(i x, i y).
    Q_SCRIPTABLE void ContextMenu(qint32 x, qint32 y);

    /// @brief StatusNotifierItem.Scroll(i delta, s orientation).
    Q_SCRIPTABLE void Scroll(qint32 delta, const QString& orientation);

  Q_SIGNALS:
    /// @brief Emitted when Title changes.
    Q_SCRIPTABLE void NewTitle();

    /// @brief Emitted when IconName or IconPixmap changes.
    Q_SCRIPTABLE void NewIcon();

    /// @brief Emitted when AttentionIcon changes.
    Q_SCRIPTABLE void NewAttentionIcon();

    /// @brief Emitted when OverlayIcon changes.
    Q_SCRIPTABLE void NewOverlayIcon();

    /// @brief Emitted when ToolTip changes.
    Q_SCRIPTABLE void NewToolTip();

    /// @brief Emitted when Status changes.
    Q_SCRIPTABLE void NewStatus(const QString& status);

    /// @brief Emitted locally on Activate (left-click) to toggle the Bluetooth Manager window.
    void activateRequested();

    /// @brief Emitted locally on SecondaryActivate (middle-click) to toggle scan or power.
    void secondaryActivateRequested();

    /// @brief Emitted locally on ContextMenu when the tray host has no native DBusMenu handler.
    void contextMenuRequested(qint32 x, qint32 y);

  private Q_SLOTS:
    void onWatcherRegistered();
    void onWatcherOwnerChanged(const QString& service, const QString& oldOwner, const QString& newOwner);

  private:
    const AppletStateModel* m_model = nullptr;
    QDBusConnection m_bus;
    QString m_serviceName;
    std::unique_ptr<QDBusServiceWatcher> m_watcher;
    bool m_started = false;
    TrayIconStyle m_iconStyle = TrayIconStyle::Auto;
    bool m_darkTheme = true;
    TrayVisualState m_lastState = TrayVisualState::Unavailable;
    QString m_lastTitle;
    QString m_lastTooltipDesc;
    SniPixmapList m_cachedPixmaps;
  };

  /// @brief Interactive Qt6 widget row representing a single Bluetooth device and its action buttons.
  export class DeviceRowWidget final : public QFrame {
    Q_OBJECT

  public:
    /// @brief Construct a DeviceRowWidget for a specific DeviceSnapshot.
    /// @param device Initial snapshot of the Bluetooth device.
    /// @param parent Optional parent widget.
    explicit DeviceRowWidget(const DeviceSnapshot& device, QWidget* parent = nullptr);

    /// @brief Update displayed labels, icon, action buttons, and audio controls in-place.
    /// @param device Updated snapshot for this device.
    /// @param connecting True while a pair/connect workflow is in progress for this device.
    void updateDevice(const DeviceSnapshot& device, bool connecting = false);

    /// @brief Return object path associated with this row.
    [[nodiscard]] const QString& devicePath() const noexcept { return m_devicePath; }

    /// @brief Return primary action button label ("Connect" or "Disconnect").
    [[nodiscard]] QString primaryButtonText() const;

    /// @brief Return whether the secondary "Forget" button is enabled.
    [[nodiscard]] bool forgetEnabled() const;

    /// @brief Trigger primary button click programmatically (Connect or Disconnect).
    void clickPrimaryAction();

    /// @brief Trigger Forget button click programmatically.
    void clickForgetAction();

    /// @brief Programmatically select an audio profile in the row combo box (if present).
    void selectAudioProfile(const QString& profile);

    /// @brief Programmatically select an audio codec+quality in the row combo box (if present).
    void selectAudioCodec(const QString& codec, const QString& quality);

    /// @brief Return currently selected audio profile userData, or empty when absent.
    [[nodiscard]] QString selectedAudioProfile() const;

    /// @brief Return currently selected audio codec+quality userData (`codec:quality`), or empty when absent.
    [[nodiscard]] QString selectedAudioCodec() const;

    /// @brief Return number of profile choices in the row combo box (0 when hidden/not audio).
    [[nodiscard]] int audioProfileCount() const;

    /// @brief Return number of codec choices in the row combo box (0 when hidden/not active).
    [[nodiscard]] int audioCodecCount() const;

    /// @brief Refresh secondary label palette and device icon from the active widget palette.
    void refreshTheme();

  Q_SIGNALS:
    /// @brief Emitted when Connect is clicked on a disconnected/new device.
    void connectRequested(const QString& devicePath);

    /// @brief Emitted when Cancel is clicked while a device connection attempt is in progress.
    void cancelConnectRequested(const QString& devicePath);

    /// @brief Emitted when Disconnect is clicked on a connected device.
    void disconnectRequested(const QString& devicePath);

    /// @brief Emitted when Forget is clicked to remove/unpair the device.
    void forgetRequested(const QString& adapterPath, const QString& devicePath);

    /// @brief Emitted when user selects a different audio profile in the device row.
    void audioProfileRequested(const QString& devicePath, const QString& profile);

    /// @brief Emitted when user selects a different audio codec/quality in the device row.
    void audioCodecRequested(const QString& devicePath, const QString& codec, const QString& quality);

  protected:
    /// @brief Re-apply muted text palette and icon tinting on palette/theme changes.
    /// @param event Incoming Qt change event.
    void changeEvent(QEvent* event) override;

  private:
    QString m_adapterPath;
    QString m_devicePath;
    QString m_iconThemeName;
    QString m_audioSignature;
    bool m_connected = false;
    bool m_connecting = false;
    bool m_updatingAudioControls = false;
    QLabel* m_iconLabel = nullptr;
    QLabel* m_titleLabel = nullptr;
    QLabel* m_metaLabel = nullptr;
    QVBoxLayout* m_textCol = nullptr;
    QWidget* m_audioContainer = nullptr;
    QComboBox* m_profileCombo = nullptr;
    QComboBox* m_codecCombo = nullptr;
    QPushButton* m_primaryBtn = nullptr;
    QPushButton* m_forgetBtn = nullptr;

    void rebuildAudioControls(const DeviceSnapshot& device);
  };

  /// @brief Modal/non-blocking Qt6 dialog presenting Agent1 pairing confirmation or PIN/passkey input.
  export class PairingDialog final : public QDialog {
    Q_OBJECT

  public:
    /// @brief Construct PairingDialog for the given PairingPrompt.
    /// @param prompt Pairing details from org.bluez.Agent1.
    /// @param parent Optional parent widget.
    explicit PairingDialog(const PairingPrompt& prompt, QWidget* parent = nullptr);

    /// @brief Return whether this prompt displays only an informational code (no reply expected).
    [[nodiscard]] bool isDisplayOnly() const noexcept { return m_displayOnly; }

    /// @brief Return user-entered secret text (PIN or 6-digit passkey), or empty when none.
    [[nodiscard]] QString secretText() const;

  private:
    bool m_displayOnly = false;
    QLineEdit* m_secretInput = nullptr;
  };

  /// @brief Main Qt6 Widgets Bluetooth Manager window compatible with KDE Plasma and Noctalia themes.
  export class MainWindow final : public QMainWindow {
    Q_OBJECT

  public:
    /// @brief Construct the Bluetooth Manager main window.
    /// @param quitOnClose If true, closing window quits app instead of hiding to tray.
    /// @param parent Optional QWidget parent.
    explicit MainWindow(bool quitOnClose = false, QWidget* parent = nullptr);

    /// @brief Destructor closing any unparented active pairing prompt cleanly.
    ~MainWindow() override;

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;
    MainWindow(MainWindow&&) = delete;
    MainWindow& operator=(MainWindow&&) = delete;

    /// @brief Synchronize all widgets, device sections, and adapter toggles from AppletStateModel.
    /// @param model Shared Bluetooth state model.
    void renderModel(const AppletStateModel& model);

    /// @brief Show or update an inline status/error banner at the top of the window.
    /// @param message Text to display (empty hides banner).
    /// @param isError True to highlight in warning/error palette colors.
    void showBanner(const QString& message, bool isError);

    /// @brief Mark a device object path as currently connecting (or empty to clear) and update its row.
    /// @param devicePath Device D-Bus path currently initiating Pair/Connect, or empty string.
    void setConnectingDevicePath(const QString& devicePath);

    /// @brief Return the device path currently marked as connecting, or empty string.
    [[nodiscard]] QString connectingDevicePath() const { return m_connectingDevicePath; }

    /// @brief Present or update a pairing prompt dialog for org.bluez.Agent1.
    /// @param prompt Prompt parameters.
    void presentPairingPrompt(const PairingPrompt& prompt);

    /// @brief Close any open pairing prompt dialog (e.g. on Agent1.Cancel).
    void dismissPairingPrompt();

    /// @brief Configure whether window close hides to tray (false) or quits (true).
    void setQuitOnClose(bool quitOnClose) noexcept { m_quitOnClose = quitOnClose; }

    /// @brief Configure persistent tray applet mode (Quit button and window close hide to tray instead of exiting).
    void setAppletMode(bool appletMode) noexcept { m_appletMode = appletMode; }

    /// @brief Return whether persistent tray applet mode is enabled.
    [[nodiscard]] bool appletMode() const noexcept { return m_appletMode; }

    /// @brief Number of device rows currently shown in the Connected Devices section.
    [[nodiscard]] int connectedRowCount() const;

    /// @brief Number of device rows currently shown in the Available/New Devices section.
    [[nodiscard]] int availableRowCount() const;

    /// @brief Return current banner label text.
    [[nodiscard]] QString bannerText() const;

    /// @brief Access a device row widget by D-Bus path (returns nullptr if filtered/absent).
    [[nodiscard]] DeviceRowWidget* findDeviceRow(const QString& devicePath) const;

    /// @brief Set the search filter text programmatically.
    void setSearchFilterText(const QString& text);

    /// @brief Trigger Power checkbox toggle programmatically.
    void triggerPowerToggle();

    /// @brief Trigger Scan / Stop Scan button click programmatically.
    void triggerScanToggle();

    /// @brief Select and display the tray icon rendering style in the settings combo box.
    /// @param style Tray icon style preference to display.
    void setTrayIconStyle(TrayIconStyle style);

    /// @brief Return the tray icon rendering style currently selected in the window.
    [[nodiscard]] TrayIconStyle trayIconStyle() const;

    /// @brief Return whether the manager window is open and un-minimized so periodic scanning should run.
    [[nodiscard]] bool isScanWindowActive() const noexcept;

  Q_SIGNALS:
    /// @brief Emitted when user selects a different adapter.
    void adapterSelected(const QString& adapterPath);

    /// @brief Emitted when user toggles adapter Powered state.
    void powerToggled(const QString& adapterPath, bool powered);

    /// @brief Emitted when user toggles adapter Discoverable state.
    void discoverableToggled(const QString& adapterPath, bool discoverable);

    /// @brief Emitted when user clicks Scan / Stop Scanning.
    void scanToggleRequested(const QString& adapterPath, bool shouldScan);

    /// @brief Emitted when user clicks Connect on a device row.
    void connectDeviceRequested(const QString& devicePath);

    /// @brief Emitted when user clicks Cancel on a connecting device row.
    void cancelConnectDeviceRequested(const QString& devicePath);

    /// @brief Emitted when user clicks Disconnect on a connected device row.
    void disconnectDeviceRequested(const QString& devicePath);

    /// @brief Emitted when user clicks Forget on a device row.
    void forgetDeviceRequested(const QString& adapterPath, const QString& devicePath);

    /// @brief Emitted when user selects an audio profile on a connected device row.
    void audioProfileRequested(const QString& devicePath, const QString& profile);

    /// @brief Emitted when user selects an audio codec/quality on a connected device row.
    void audioCodecRequested(const QString& devicePath, const QString& codec, const QString& quality);

    /// @brief Emitted when user changes the tray icon rendering style preference.
    void trayIconStyleChanged(bsdbluez::applet::TrayIconStyle style);

    /// @brief Emitted when user accepts or rejects an interactive PairingDialog.
    void pairingDecisionReady(bool accepted, const QString& secret);

    /// @brief Emitted when user clicks Quit in the footer.
    void quitRequested();

    /// @brief Emitted whenever the window is hidden (Hide to Tray button, Quit in applet mode,
    /// window close, or tray toggle) so callers can stop ongoing discovery.
    void windowHidden();

    /// @brief Emitted whenever the window enters or leaves active open state (shown vs minimized/hidden/quit).
    void windowScanActiveChanged(bool active);

  protected:
    /// @brief Update active-window scan state when the window becomes visible.
    /// @param event Incoming Qt show event.
    void showEvent(QShowEvent* event) override;

    /// @brief Hide to tray instead of terminating unless quit-on-close is set.
    void closeEvent(QCloseEvent* event) override;

    /// @brief Announce every hide transition so active scanning can be cancelled.
    /// @param event Incoming Qt hide event.
    void hideEvent(QHideEvent* event) override;

    /// @brief Refresh banner/row styling on theme changes and update scan state on minimize/restore.
    /// @param event Incoming Qt change event.
    void changeEvent(QEvent* event) override;

  private:
    void rebuildDeviceLists(bool hasActiveAdapter, const std::string& activeAdapterPath);
    void reconcileSectionLayout(QVBoxLayout* layout, const std::vector<DeviceSnapshot>& items, bool isConnectedSection);
    void refreshBannerStyle();
    void refreshThemeStyles();
    void updateWindowScanActiveState();

    bool m_quitOnClose = false;
    bool m_appletMode = false;
    bool m_updatingControls = false;
    bool m_isDiscovering = false;
    bool m_bannerIsError = false;
    bool m_scanWindowActive = false;
    QString m_activeAdapterPath;
    QString m_connectingDevicePath;

    QComboBox* m_adapterCombo = nullptr;
    QComboBox* m_iconStyleCombo = nullptr;
    QCheckBox* m_powerCheck = nullptr;
    QCheckBox* m_discoverableCheck = nullptr;
    QPushButton* m_scanButton = nullptr;
    QProgressBar* m_scanProgress = nullptr;
    QLineEdit* m_searchInput = nullptr;
    QLabel* m_bannerLabel = nullptr;
    QWidget* m_scrollBody = nullptr;

    QLabel* m_connectedEmptyLabel = nullptr;
    QVBoxLayout* m_connectedLayout = nullptr;
    QLabel* m_availableEmptyLabel = nullptr;
    QVBoxLayout* m_availableLayout = nullptr;

    QPointer<PairingDialog> m_activePairingDialog;
    std::vector<DeviceSnapshot> m_lastDevices;
    bool m_hasActiveAdapter = false;
    bool m_adapterPowered = false;
  };

  /// @brief Top-level application coordinator wiring IBluetoothClient, AppletStateModel, SNI, DBusMenu, Agent, and
  /// MainWindow.
  export class AppletController final : public QObject {
    Q_OBJECT

  public:
    /// @brief Wire all applet components cleanly via dependency injection.
    /// @param model Shared Bluetooth state model (non-owning, must outlive controller, sni, and menu).
    /// @param client Bluetooth D-Bus (or mock) client (non-owning, must outlive controller).
    /// @param agent BlueZ Agent1 handler (nullable for pure UI tests).
    /// @param sni StatusNotifierItem D-Bus service (nullable).
    /// @param menu com.canonical.dbusmenu service (nullable).
    /// @param window MainWindow instance (nullable).
    /// @param sessionBus Session D-Bus connection used for best-effort activation of bsdbluez-audiod.
    /// @param parent Optional QObject parent.
    AppletController(
        AppletStateModel* model, IBluetoothClient* client, BluezAgent* agent, SniService* sni, DbusMenuService* menu,
        MainWindow* window, QDBusConnection sessionBus = QDBusConnection::sessionBus(), QObject* parent = nullptr
    );

    /// @brief Destructor.
    ~AppletController() override;

    AppletController(const AppletController&) = delete;
    AppletController& operator=(const AppletController&) = delete;
    AppletController(AppletController&&) = delete;
    AppletController& operator=(AppletController&&) = delete;

    /// @brief Initialize services, register SNI + DBusMenu + Agent, activate audio router, and perform initial sync.
    /// @param openWindowImmediately True to show MainWindow at startup.
    void start(bool openWindowImmediately);

    /// @brief Toggle visibility of the Bluetooth Manager window (left-click SNI action).
    void toggleWindow();

    /// @brief Execute a menu action dispatched from DBusMenu Event/EventGroup.
    /// @param kind Resolved MenuActionKind.
    /// @param targetPath Target adapter or device path.
    /// @param actionArg Optional action argument (e.g. audio profile or codec:quality).
    void handleMenuAction(MenuActionKind kind, const QString& targetPath, const QString& actionArg = {});

    /// @brief Read-only access to the underlying state model.
    [[nodiscard]] const AppletStateModel& model() const noexcept { return *m_model; }

    /// @brief Configure the periodic discovery interval while the manager window stays open.
    /// @param intervalMs Interval in milliseconds (clamped to >= 20 ms).
    void setPeriodicScanIntervalMs(int intervalMs);

    /// @brief Install optional persistence callback invoked when the user changes tray icon style.
    /// @param persister Callback accepting the newly selected TrayIconStyle.
    void setTrayIconStylePersister(std::function<void(TrayIconStyle)> persister);

    /// @brief Apply a tray icon style to model, SNI, menu, and window, optionally persisting it.
    /// @param style Tray icon style preference to apply.
    /// @param persist True to invoke the registered persistence callback.
    void applyTrayIconStyle(TrayIconStyle style, bool persist = true);

  Q_SIGNALS:
    /// @brief Emitted when user activates Quit from menu or footer.
    void quitRequested();

  private:
    void activateAudioRouterService();
    void syncViews();
    void beginConnectDevice(const QString& devicePath);
    void cancelConnectDevice(const QString& devicePath);
    void clearConnectingStateAndResumeScan();
    void reconcileAutoScan(bool startImmediately);
    void stopDiscoveryForAllScanningAdapters();
    [[nodiscard]] QString resolveAdapterPathForDevice(const QString& devicePath) const;

    AppletStateModel* m_model = nullptr;
    IBluetoothClient* m_client = nullptr;
    BluezAgent* m_agent = nullptr;
    SniService* m_sni = nullptr;
    DbusMenuService* m_menu = nullptr;
    MainWindow* m_window = nullptr;
    QDBusConnection m_sessionBus;
    QTimer m_periodicScanTimer;
    int m_periodicScanIntervalMs = 5000;
    bool m_windowScanActive = false;
    bool m_userPausedScan = false;
    bool m_suppressAutoScanBanner = false;
    QString m_connectingDevicePath;
    std::string m_displayPromptDevicePath;
    std::function<void(TrayIconStyle)> m_iconStylePersister;
  };

} // namespace bsdbluez::applet

export {
  /// @brief Serialize SniPixmap into D-Bus `(iiay)`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::SniPixmap& p);

  /// @brief Deserialize SniPixmap from D-Bus `(iiay)`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::SniPixmap& p);

  /// @brief Serialize SniToolTip into D-Bus `(sa(iiay)ss)`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::SniToolTip& t);

  /// @brief Deserialize SniToolTip from D-Bus `(sa(iiay)ss)`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::SniToolTip& t);

  /// @brief Serialize DbusMenuLayoutItem into D-Bus `(ia{sv}av)`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuLayoutItem& item);

  /// @brief Deserialize DbusMenuLayoutItem from D-Bus `(ia{sv}av)`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuLayoutItem& item);

  /// @brief Serialize DbusMenuPropItem into D-Bus `(ia{sv})`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuPropItem& item);

  /// @brief Deserialize DbusMenuPropItem from D-Bus `(ia{sv})`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuPropItem& item);

  /// @brief Serialize DbusMenuRemovedProp into D-Bus `(ias)`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuRemovedProp& item);

  /// @brief Deserialize DbusMenuRemovedProp from D-Bus `(ias)`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuRemovedProp& item);

  /// @brief Serialize DbusMenuEvent into D-Bus `(isvu)`.
  QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuEvent& ev);

  /// @brief Deserialize DbusMenuEvent from D-Bus `(isvu)`.
  const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuEvent& ev);
}

namespace bsdbluez::applet {

  QString dbusObjectPathString(const QVariant& variant) {
    if (variant.canConvert<QDBusObjectPath>()) {
      return variant.value<QDBusObjectPath>().path();
    }
    return variant.toString();
  }

  void registerAllDbusTypes() {
    qDBusRegisterMetaType<SniPixmap>();
    qDBusRegisterMetaType<SniPixmapList>();
    qDBusRegisterMetaType<SniToolTip>();
    qDBusRegisterMetaType<DbusMenuLayoutItem>();
    qDBusRegisterMetaType<DbusMenuPropItem>();
    qDBusRegisterMetaType<DbusMenuPropList>();
    qDBusRegisterMetaType<DbusMenuRemovedProp>();
    qDBusRegisterMetaType<DbusMenuRemovedPropList>();
    qDBusRegisterMetaType<DbusMenuEvent>();
    qDBusRegisterMetaType<DbusMenuEventList>();
    qDBusRegisterMetaType<BluezInterfaceMap>();
    qDBusRegisterMetaType<BluezObjectMap>();
    qRegisterMetaType<bsdbluez::applet::Int32List>("bsdbluez::applet::Int32List");
    qDBusRegisterMetaType<Int32List>();
  }

} // namespace bsdbluez::applet

#ifndef Q_MOC_RUN
#include "moc_qt_applet.inc"
#endif

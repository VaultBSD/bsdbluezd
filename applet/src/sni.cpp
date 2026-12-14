/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCheckBox> // Keep before <QGuiApplication>/<QPalette> for Clang 23 clangd module ODR checks.
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusServiceWatcher>
#include <QGuiApplication>
#include <QIcon>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <atomic>
#include <memory>
#include <utility>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  namespace {

    constexpr auto kWatcherService = "org.kde.StatusNotifierWatcher";
    constexpr auto kWatcherPath = "/StatusNotifierWatcher";
    constexpr auto kWatcherIface = "org.kde.StatusNotifierWatcher";
    constexpr auto kSettingsOrg = "VaultBSD";
    constexpr auto kSettingsApp = "bsdbluez-applet";
    constexpr auto kSettingsIconStyleKey = "ui/trayIconStyle";

    std::atomic<unsigned int> g_sniInstanceSeq{1U}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

  } // namespace

  TrayIconStyle loadTrayIconStyleSetting(const QString& customIniPath) {
    QSettings settings = customIniPath.isEmpty() ? QSettings(
                                                       QSettings::IniFormat, QSettings::UserScope,
                                                       QString::fromUtf8(kSettingsOrg), QString::fromUtf8(kSettingsApp)
                                                   )
                                                 : QSettings(customIniPath, QSettings::IniFormat);
    const QString raw = settings.value(QString::fromUtf8(kSettingsIconStyleKey)).toString().trimmed();
    if (raw.isEmpty()) {
      return TrayIconStyle::Auto;
    }
    return parseTrayIconStyle(raw.toStdString()).value_or(TrayIconStyle::Auto);
  }

  void saveTrayIconStyleSetting(TrayIconStyle style, const QString& customIniPath) {
    QSettings settings = customIniPath.isEmpty() ? QSettings(
                                                       QSettings::IniFormat, QSettings::UserScope,
                                                       QString::fromUtf8(kSettingsOrg), QString::fromUtf8(kSettingsApp)
                                                   )
                                                 : QSettings(customIniPath, QSettings::IniFormat);
    const std::string_view id = trayIconStyleId(style);
    settings.setValue(
        QString::fromUtf8(kSettingsIconStyleKey), QString::fromUtf8(id.data(), static_cast<qsizetype>(id.size()))
    );
    settings.sync();
  }

  SniService::SniService(const AppletStateModel* model, QDBusConnection sessionBus, QObject* parent)
      : QObject(parent), m_model(model), m_bus(std::move(sessionBus)),
        m_watcher(
            std::make_unique<QDBusServiceWatcher>(
                QString::fromUtf8(kWatcherService), m_bus,
                QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForOwnerChange, this
            )
        ) {
    registerAllDbusTypes();
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr) {
      m_darkTheme = isDarkPalette(QGuiApplication::palette());
    }
    const unsigned int seq = g_sniInstanceSeq.fetch_add(1U, std::memory_order_relaxed);
    m_serviceName =
        QString::fromUtf8("org.kde.StatusNotifierItem-%1-%2").arg(QCoreApplication::applicationPid()).arg(seq);
    m_cachedPixmaps = renderTraySniPixmaps(TrayVisualState::Unavailable, m_iconStyle, m_darkTheme);
    connect(m_watcher.get(), &QDBusServiceWatcher::serviceRegistered, this, &SniService::onWatcherRegistered);
    connect(m_watcher.get(), &QDBusServiceWatcher::serviceOwnerChanged, this, &SniService::onWatcherOwnerChanged);
  }

  SniService::~SniService() {
    if (m_started && m_bus.isConnected()) {
      m_bus.unregisterObject(QString::fromUtf8(kObjectPath));
      if (!m_serviceName.isEmpty()) {
        m_bus.unregisterService(m_serviceName);
      }
      m_started = false;
    }
  }

  bool SniService::start() {
    if (m_started) {
      return true;
    }
    if (!m_bus.isConnected()) {
      return false;
    }
    if (!m_bus.registerService(m_serviceName)) {
      return false;
    }
    if (!m_bus.registerObject(
            QString::fromUtf8(kObjectPath), this,
            QDBusConnection::ExportScriptableSlots
                | QDBusConnection::ExportScriptableProperties
                | QDBusConnection::ExportScriptableSignals
        )) {
      m_bus.unregisterService(m_serviceName);
      return false;
    }
    m_started = true;
    syncFromModel();
    registerWithWatcher();
    return true;
  }

  void SniService::registerWithWatcher() {
    if (!m_started || !m_bus.isConnected()) {
      return;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8(kWatcherService), QString::fromUtf8(kWatcherPath), QString::fromUtf8(kWatcherIface),
        QString::fromUtf8("RegisterStatusNotifierItem")
    );
    msg << m_serviceName;
    m_bus.asyncCall(msg, 2000);
  }

  void SniService::onWatcherRegistered() { registerWithWatcher(); }

  void
  SniService::onWatcherOwnerChanged(const QString& /*service*/, const QString& /*oldOwner*/, const QString& newOwner) {
    if (!newOwner.isEmpty()) {
      registerWithWatcher();
    }
  }

  void SniService::setIconStyle(TrayIconStyle style) {
    if (m_iconStyle == style) {
      return;
    }
    m_iconStyle = style;
    m_cachedPixmaps = renderTraySniPixmaps(m_lastState, m_iconStyle, m_darkTheme);
    if (m_started) {
      Q_EMIT NewIcon();
      Q_EMIT NewToolTip();
    }
  }

  void SniService::setDarkTheme(bool darkTheme) {
    if (m_darkTheme == darkTheme) {
      return;
    }
    m_darkTheme = darkTheme;
    m_cachedPixmaps = renderTraySniPixmaps(m_lastState, m_iconStyle, m_darkTheme);
    if (m_started) {
      Q_EMIT NewIcon();
      Q_EMIT NewToolTip();
    }
  }

  void SniService::syncFromModel() {
    if (m_model == nullptr) {
      return;
    }
    const TrayVisualState curState = m_model->visualState();
    const QString curTitle = QString::fromStdString(m_model->tooltipTitle());
    const QString curDesc = QString::fromStdString(m_model->tooltipBody());
    const bool stateChanged = (curState != m_lastState);
    const bool titleChanged = stateChanged || (curTitle != m_lastTitle);
    const bool tooltipChanged = titleChanged || (curDesc != m_lastTooltipDesc);

    m_lastState = curState;
    m_lastTitle = curTitle;
    m_lastTooltipDesc = curDesc;
    if (stateChanged || m_cachedPixmaps.isEmpty()) {
      m_cachedPixmaps = renderTraySniPixmaps(curState, m_iconStyle, m_darkTheme);
    }

    if (!m_started) {
      return;
    }
    if (stateChanged) {
      Q_EMIT NewIcon();
      Q_EMIT NewStatus(status());
    }
    if (titleChanged) {
      Q_EMIT NewTitle();
    }
    if (tooltipChanged) {
      Q_EMIT NewToolTip();
    }
  }

  QString SniService::title() const {
    return m_model != nullptr ? QString::fromStdString(m_model->tooltipTitle()) : QString::fromUtf8("Bluetooth");
  }

  QString SniService::status() const {
    const TrayVisualState st = m_model != nullptr ? m_model->visualState() : TrayVisualState::Unavailable;
    const auto sv = trayStatusString(st);
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
  }

  QString SniService::iconName() const {
    const TrayVisualState st = m_model != nullptr ? m_model->visualState() : TrayVisualState::Unavailable;
    if (m_iconStyle == TrayIconStyle::Monochrome
        || m_iconStyle == TrayIconStyle::MonochromeLight
        || m_iconStyle == TrayIconStyle::MonochromeDark) {
      // Returning empty IconName instructs KDE Plasma & Noctalia SNI hosts to render our monochrome IconPixmap.
      return {};
    }
    if (m_iconStyle == TrayIconStyle::Auto) {
      const bool hasGui = (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr);
      for (const std::string_view cand : traySymbolicIconCandidates(st)) {
        const QString qCand = QString::fromUtf8(cand.data(), static_cast<qsizetype>(cand.size()));
        if (hasGui && QIcon::hasThemeIcon(qCand)) {
          return qCand;
        }
      }
      // Fall back to empty IconName so hosts use our palette-matched monochrome IconPixmap instead of color fallback.
      return {};
    }
    const auto sv = trayIconName(st);
    return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
  }

  SniPixmapList SniService::iconPixmap() const { return m_cachedPixmaps; }

  SniToolTip SniService::toolTip() const {
    if (m_model == nullptr) {
      return SniToolTip{
          .iconName = QString::fromUtf8("bluetooth"),
          .iconData = {},
          .title = QString::fromUtf8("Bluetooth"),
          .description = {},
      };
    }
    return SniToolTip{
        .iconName = iconName(),
        .iconData = {},
        .title = QString::fromStdString(m_model->tooltipTitle()),
        .description = QString::fromStdString(m_model->tooltipBody()),
    };
  }

  QDBusObjectPath SniService::menu() { return QDBusObjectPath(QString::fromUtf8("/MenuBar")); }

  void SniService::Activate(qint32 /*x*/, qint32 /*y*/) { Q_EMIT activateRequested(); }

  void SniService::SecondaryActivate(qint32 /*x*/, qint32 /*y*/) { Q_EMIT secondaryActivateRequested(); }

  void SniService::ContextMenu(qint32 x, qint32 y) { Q_EMIT contextMenuRequested(x, y); }

  void SniService::Scroll(qint32 /*delta*/, const QString& /*orientation*/) {}

} // namespace bsdbluez::applet

/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QApplication>
#include <QCheckBox> // Keep before <QColor>/<QPalette> for Clang 23 clangd module ODR checks.
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QIcon>
#include <QLabel>
#include <QLayoutItem>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QMainWindow>
#include <QPalette>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QString>
#include <QStyle>
#include <QStyleHints>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  namespace {

    [[nodiscard]] const char* schemeName(SystemColorScheme scheme) noexcept {
      switch (scheme) {
      case SystemColorScheme::PreferDark:
        return "PreferDark";
      case SystemColorScheme::PreferLight:
        return "PreferLight";
      case SystemColorScheme::Unknown:
        return "Unknown";
      }
      return "Unknown";
    }

    [[nodiscard]] SystemColorScheme mapQtColorScheme(Qt::ColorScheme scheme) noexcept {
      switch (scheme) {
      case Qt::ColorScheme::Dark:
        return SystemColorScheme::PreferDark;
      case Qt::ColorScheme::Light:
        return SystemColorScheme::PreferLight;
      case Qt::ColorScheme::Unknown:
        return SystemColorScheme::Unknown;
      }
      return SystemColorScheme::Unknown;
    }

  } // namespace

  bool isDarkPalette(const QPalette& palette) { return palette.color(QPalette::Window).lightnessF() < 0.5F; }

  QColor mutedTextColor(const QPalette& palette) {
    const QColor window = palette.color(QPalette::Window);
    const QColor fg = palette.color(QPalette::WindowText);
    const QColor placeholder = palette.color(QPalette::PlaceholderText);
    if (placeholder.isValid()
        && placeholder.alpha() > 0
        && std::abs(placeholder.lightnessF() - window.lightnessF()) >= 0.18F) {
      return placeholder;
    }
    return QColor::fromRgbF(
        (fg.redF() * 0.65F) + (window.redF() * 0.35F), (fg.greenF() * 0.65F) + (window.greenF() * 0.35F),
        (fg.blueF() * 0.65F) + (window.blueF() * 0.35F), 1.0F
    );
  }

  QPalette buildDarkFallbackPalette() {
    QPalette pal;
    const QColor window(0x1E, 0x22, 0x29);
    const QColor base(0x14, 0x17, 0x1D);
    const QColor altBase(0x25, 0x2A, 0x33);
    const QColor button(0x26, 0x2B, 0x34);
    const QColor text(0xF1, 0xF5, 0xF9);
    const QColor muted(0x94, 0xA3, 0xB8);
    const QColor disabledText(0x64, 0x74, 0x8B);
    const QColor accent(0x3D, 0xAE, 0xE9);

    pal.setColor(QPalette::Window, window);
    pal.setColor(QPalette::WindowText, text);
    pal.setColor(QPalette::Base, base);
    pal.setColor(QPalette::AlternateBase, altBase);
    pal.setColor(QPalette::ToolTipBase, altBase);
    pal.setColor(QPalette::ToolTipText, text);
    pal.setColor(QPalette::Text, text);
    pal.setColor(QPalette::Button, button);
    pal.setColor(QPalette::ButtonText, text);
    pal.setColor(QPalette::BrightText, Qt::white);
    pal.setColor(QPalette::Link, accent);
    pal.setColor(QPalette::Highlight, accent);
    pal.setColor(QPalette::HighlightedText, base);
    pal.setColor(QPalette::PlaceholderText, muted);

    pal.setColor(QPalette::Light, QColor(0x3A, 0x41, 0x4D));
    pal.setColor(QPalette::Midlight, QColor(0x2F, 0x35, 0x40));
    pal.setColor(QPalette::Mid, QColor(0x18, 0x1C, 0x22));
    pal.setColor(QPalette::Dark, QColor(0x10, 0x13, 0x18));
    pal.setColor(QPalette::Shadow, QColor(0x09, 0x0B, 0x0E));

    pal.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    pal.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    pal.setColor(QPalette::Disabled, QPalette::Highlight, QColor(0x33, 0x3B, 0x48));
    pal.setColor(QPalette::Disabled, QPalette::HighlightedText, disabledText);
    return pal;
  }

  SystemColorScheme parsePortalColorSchemeReply(const QVariant& value) {
    QVariant cur = value;
    for (int depth = 0; depth < 4 && cur.isValid(); ++depth) {
      if (cur.userType() == qMetaTypeId<QDBusVariant>()) {
        const QVariant inner = cur.value<QDBusVariant>().variant();
        if (!inner.isValid() || inner == cur) {
          break;
        }
        cur = inner;
        continue;
      }
      break;
    }
    bool ok = false;
    const quint32 code = cur.toUInt(&ok);
    if (!ok) {
      return SystemColorScheme::Unknown;
    }
    if (code == 1U) {
      return SystemColorScheme::PreferDark;
    }
    if (code == 2U) {
      return SystemColorScheme::PreferLight;
    }
    return SystemColorScheme::Unknown;
  }

  SystemColorScheme resolveEffectiveColorScheme(SystemColorScheme styleHintsScheme, SystemColorScheme portalScheme) {
    if (styleHintsScheme != SystemColorScheme::Unknown) {
      return styleHintsScheme;
    }
    return portalScheme;
  }

  QString
  selectDefaultPlatformTheme(bool hasEnvOverride, bool kdeGlobalsExists, bool hasKdePlugin, bool hasPortalPlugin) {
    if (hasEnvOverride) {
      return {};
    }
    if (kdeGlobalsExists && hasKdePlugin) {
      return QString::fromUtf8("kde");
    }
    if (hasPortalPlugin) {
      return QString::fromUtf8("xdgdesktopportal");
    }
    return {};
  }

  void configureDefaultPlatformTheme() {
    if (qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")) {
      return;
    }

    QString configDir = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configDir.isEmpty()) {
      const QString homeDir = qEnvironmentVariable("HOME");
      if (!homeDir.isEmpty()) {
        configDir = homeDir + QString::fromUtf8("/.config");
      }
    }
    const bool kdeGlobalsExists =
        !configDir.isEmpty() && QFileInfo::exists(configDir + QString::fromUtf8("/kdeglobals"));

    QStringList pluginRoots;
    const QString libPlugins = QLibraryInfo::path(QLibraryInfo::PluginsPath);
    if (!libPlugins.isEmpty()) {
      pluginRoots.append(libPlugins);
    }
    const QString envPlugins = qEnvironmentVariable("QT_PLUGIN_PATH");
    if (!envPlugins.isEmpty()) {
      for (const QString& root : envPlugins.split(QChar::fromLatin1(':'), Qt::SkipEmptyParts)) {
        pluginRoots.append(root);
      }
    }

    bool hasKdePlugin = false;
    bool hasPortalPlugin = false;
    for (const QString& root : pluginRoots) {
      const QString themeDir = root + QString::fromUtf8("/platformthemes");
      if (QFileInfo::exists(themeDir + QString::fromUtf8("/KDEPlasmaPlatformTheme6.so"))) {
        hasKdePlugin = true;
      }
      if (QFileInfo::exists(themeDir + QString::fromUtf8("/libqxdgdesktopportal.so"))) {
        hasPortalPlugin = true;
      }
    }

    const QString chosen = selectDefaultPlatformTheme(false, kdeGlobalsExists, hasKdePlugin, hasPortalPlugin);
    if (!chosen.isEmpty()) {
      qputenv("QT_QPA_PLATFORMTHEME", chosen.toUtf8());
    }
  }

  ThemeSync::ThemeSync(QDBusConnection sessionBus, QObject* parent) : QObject(parent), m_bus(std::move(sessionBus)) {}

  ThemeSync::~ThemeSync() = default;

  void ThemeSync::applyInitialTheme() {
    m_portalScheme = queryPortalColorScheme();

    if (!m_subscribed) {
      m_subscribed = true;
      if (auto* hints = QGuiApplication::styleHints(); hints != nullptr) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) {
          const SystemColorScheme hintsScheme = currentStyleHintsScheme();
          syncWithSchemes(hintsScheme, m_portalScheme);
          logThemeState(hintsScheme, resolveEffectiveColorScheme(hintsScheme, m_portalScheme));
        });
      }
      if (m_bus.isConnected()) {
        m_bus.connect(
            QString::fromUtf8("org.freedesktop.portal.Desktop"), QString::fromUtf8("/org/freedesktop/portal/desktop"),
            QString::fromUtf8("org.freedesktop.portal.Settings"), QString::fromUtf8("SettingChanged"), this,
            SLOT(onPortalSettingChanged(QString, QString, QDBusVariant))
        );
      }
    }

    const SystemColorScheme hintsScheme = currentStyleHintsScheme();
    syncWithSchemes(hintsScheme, m_portalScheme);
    logThemeState(hintsScheme, resolveEffectiveColorScheme(hintsScheme, m_portalScheme));
  }

  void ThemeSync::syncWithSchemes(SystemColorScheme styleHintsScheme, SystemColorScheme portalScheme) {
    m_portalScheme = portalScheme;
    const SystemColorScheme resolved = resolveEffectiveColorScheme(styleHintsScheme, portalScheme);
    const QPalette currentPal = QApplication::palette();
    const bool currentlyDark = isDarkPalette(currentPal);

    if (resolved == SystemColorScheme::PreferDark && !currentlyDark) {
      if (!m_hasSavedLightPalette) {
        m_savedLightPalette = currentPal;
        m_hasSavedLightPalette = true;
      }
      m_appliedFallbackDark = true;
      QApplication::setPalette(buildDarkFallbackPalette());
    } else if (resolved != SystemColorScheme::PreferDark && m_appliedFallbackDark) {
      m_appliedFallbackDark = false;
      if (m_hasSavedLightPalette) {
        QApplication::setPalette(m_savedLightPalette);
      }
    }
    Q_EMIT themeChanged(isDarkPalette(QApplication::palette()));
  }

  void ThemeSync::onPortalSettingChanged(const QString& ns, const QString& key, const QDBusVariant& value) {
    if (ns != QString::fromUtf8("org.freedesktop.appearance") || key != QString::fromUtf8("color-scheme")) {
      return;
    }
    const SystemColorScheme nextPortal = parsePortalColorSchemeReply(value.variant());
    const SystemColorScheme hintsScheme = currentStyleHintsScheme();
    syncWithSchemes(hintsScheme, nextPortal);
    logThemeState(hintsScheme, resolveEffectiveColorScheme(hintsScheme, nextPortal));
  }

  SystemColorScheme ThemeSync::queryPortalColorScheme() const {
    if (!m_bus.isConnected()) {
      return SystemColorScheme::Unknown;
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromUtf8("org.freedesktop.portal.Desktop"), QString::fromUtf8("/org/freedesktop/portal/desktop"),
        QString::fromUtf8("org.freedesktop.portal.Settings"), QString::fromUtf8("Read")
    );
    msg << QString::fromUtf8("org.freedesktop.appearance") << QString::fromUtf8("color-scheme");
    const QDBusMessage reply = m_bus.call(msg, QDBus::Block, 250);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
      return SystemColorScheme::Unknown;
    }
    return parsePortalColorSchemeReply(reply.arguments().first());
  }

  SystemColorScheme ThemeSync::currentStyleHintsScheme() {
    const auto* hints = QGuiApplication::styleHints();
    return hints != nullptr ? mapQtColorScheme(hints->colorScheme()) : SystemColorScheme::Unknown;
  }

  void ThemeSync::logThemeState(SystemColorScheme styleHintsScheme, SystemColorScheme resolved) const {
    if (std::getenv("BSDBLUEZ_APPLET_DEBUG") == nullptr) {
      return;
    }
    const QPalette pal = QApplication::palette();
    const QString platformName = QGuiApplication::platformName();
    const QString platformTheme = qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")
        ? qEnvironmentVariable("QT_QPA_PLATFORMTHEME")
        : QString::fromUtf8("<unset>");
    const QString styleName =
        QApplication::style() != nullptr ? QApplication::style()->objectName() : QString::fromUtf8("<none>");
    (void)std::fprintf(
        stderr,
        "bsdbluez-applet: theme platform=%s platformTheme=%s style=%s styleHints=%s portal=%s resolved=%s "
        "isDark=%d window=%s windowText=%s fallbackApplied=%d\n",
        platformName.toUtf8().constData(), platformTheme.toUtf8().constData(), styleName.toUtf8().constData(),
        schemeName(styleHintsScheme), schemeName(m_portalScheme), schemeName(resolved), isDarkPalette(pal) ? 1 : 0,
        pal.color(QPalette::Window).name().toUtf8().constData(),
        pal.color(QPalette::WindowText).name().toUtf8().constData(), m_appliedFallbackDark ? 1 : 0
    );
    (void)std::fflush(stderr);
  }

  namespace {

    [[nodiscard]] QString buildDeviceMetaText(const DeviceSnapshot& device) {
      QStringList metaParts;
      if (!device.address.empty()) {
        metaParts.append(QString::fromStdString(sanitizeDisplayText(device.address, 32U)));
      }
      if (device.connected) {
        metaParts.append(QString::fromUtf8("Connected"));
      } else if (device.paired || device.bonded) {
        metaParts.append(QString::fromUtf8("Paired"));
      } else {
        metaParts.append(QString::fromUtf8("New"));
      }
      if (const auto bat = formatBatteryLabel(device.batteryPct); !bat.empty()) {
        metaParts.append(QString::fromUtf8("Battery: ") + QString::fromStdString(bat));
      }
      if (const auto rssi = formatRssiLabel(device.rssi); !rssi.empty()) {
        metaParts.append(QString::fromStdString(rssi));
      }
      return metaParts.join(QString::fromUtf8("  ·  "));
    }

    [[nodiscard]] QString computeAudioSignature(const DeviceSnapshot& device) {
      if (!device.connected || device.availableAudioProfiles.empty()) {
        return {};
      }
      QString sig = QString::fromStdString(device.activeAudioProfile)
          + QChar::fromLatin1('|')
          + QString::fromStdString(device.activeAudioCodec)
          + QChar::fromLatin1('|')
          + QString::fromStdString(device.audioQuality)
          + QChar::fromLatin1('|');
      for (const auto& p : device.availableAudioProfiles) {
        sig += QString::fromStdString(p) + QChar::fromLatin1(',');
      }
      sig += QChar::fromLatin1('|');
      for (const auto& c : device.availableAudioCodecs) {
        sig += QString::fromStdString(c) + QChar::fromLatin1(',');
      }
      return sig;
    }

  } // namespace

  DeviceRowWidget::DeviceRowWidget(const DeviceSnapshot& device, QWidget* parent)
      : QFrame(parent), m_adapterPath(QString::fromStdString(device.adapterPath)),
        m_devicePath(QString::fromStdString(device.path)),
        m_iconThemeName(
            QString::fromStdString(iconNameForDevice(device.icon, device.deviceClass, device.appearance, device.uuids))
        ),
        m_connected(device.connected), m_iconLabel(new QLabel(this)), m_titleLabel(new QLabel(this)),
        m_metaLabel(new QLabel(this)), m_textCol(new QVBoxLayout()), m_primaryBtn(new QPushButton(this)) {
    setFrameShape(QFrame::StyledPanel);
    setObjectName(QString::fromUtf8("DeviceRowWidget"));

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(10, 8, 10, 8);
    row->setSpacing(10);

    m_iconLabel->setTextFormat(Qt::PlainText);
    m_iconLabel->setFixedSize(28, 28);
    row->addWidget(m_iconLabel);

    m_textCol->setContentsMargins(0, 0, 0, 0);
    m_textCol->setSpacing(2);

    m_titleLabel->setTextFormat(Qt::PlainText);
    QFont titleFont = m_titleLabel->font();
    titleFont.setBold(true);
    m_titleLabel->setFont(titleFont);
    m_textCol->addWidget(m_titleLabel);

    m_metaLabel->setTextFormat(Qt::PlainText);
    m_textCol->addWidget(m_metaLabel);

    row->addLayout(m_textCol, 1);

    connect(m_primaryBtn, &QPushButton::clicked, this, [this] {
      const QString devPath = m_devicePath;
      if (m_connecting) {
        Q_EMIT cancelConnectRequested(devPath);
      } else if (m_connected) {
        Q_EMIT disconnectRequested(devPath);
      } else {
        Q_EMIT connectRequested(devPath);
      }
    });
    row->addWidget(m_primaryBtn);

    m_forgetBtn = new QPushButton(QString::fromUtf8("Forget"), this);
    m_forgetBtn->setToolTip(QString::fromUtf8("Remove device and stored pairing keys"));
    connect(m_forgetBtn, &QPushButton::clicked, this, [this] {
      const QString adPath = m_adapterPath;
      const QString devPath = m_devicePath;
      Q_EMIT forgetRequested(adPath, devPath);
    });
    row->addWidget(m_forgetBtn);

    updateDevice(device, false);
  }

  void DeviceRowWidget::rebuildAudioControls(const DeviceSnapshot& device) {
    const QString sig = computeAudioSignature(device);
    if (sig == m_audioSignature) {
      return;
    }
    m_audioSignature = sig;
    m_profileCombo = nullptr;
    m_codecCombo = nullptr;
    if (m_audioContainer != nullptr) {
      m_textCol->removeWidget(m_audioContainer);
      m_audioContainer->hide();
      m_audioContainer->deleteLater();
      m_audioContainer = nullptr;
    }
    if (sig.isEmpty()) {
      return;
    }

    m_updatingAudioControls = true;
    m_audioContainer = new QWidget(this);
    auto* audioRow = new QHBoxLayout(m_audioContainer);
    audioRow->setContentsMargins(0, 4, 0, 0);
    audioRow->setSpacing(6);

    m_profileCombo = new QComboBox(m_audioContainer);
    m_profileCombo->setToolTip(QString::fromUtf8("Bluetooth audio profile"));
    for (const auto& prof : device.availableAudioProfiles) {
      m_profileCombo->addItem(QString::fromStdString(audioProfileLabel(prof)), QString::fromStdString(prof));
    }
    if (!device.activeAudioProfile.empty()) {
      const int idx = m_profileCombo->findData(QString::fromStdString(device.activeAudioProfile));
      if (idx >= 0) {
        m_profileCombo->setCurrentIndex(idx);
      }
    }
    connect(m_profileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (m_updatingAudioControls || m_profileCombo == nullptr || idx < 0) {
        return;
      }
      const QString prof = m_profileCombo->itemData(idx).toString();
      if (!prof.isEmpty()) {
        Q_EMIT audioProfileRequested(m_devicePath, prof);
      }
    });
    audioRow->addWidget(m_profileCombo);

    m_codecCombo = new QComboBox(m_audioContainer);
    m_codecCombo->setToolTip(QString::fromUtf8("Bluetooth audio codec and quality"));
    const std::string curQuality = device.audioQuality.empty() ? std::string("high") : device.audioQuality;
    if (device.activeAudioProfile == "a2dp_sink") {
      for (const auto& codec : device.availableAudioCodecs) {
        for (const std::string_view qual : {"high", "medium", "low"}) {
          std::string data = codec;
          data.push_back(':');
          data.append(qual);
          m_codecCombo->addItem(QString::fromStdString(audioCodecLabel(codec, qual)), QString::fromStdString(data));
        }
      }
      if (!device.activeAudioCodec.empty()) {
        std::string sel = device.activeAudioCodec;
        sel.push_back(':');
        sel.append(curQuality);
        const int idx = m_codecCombo->findData(QString::fromStdString(sel));
        if (idx >= 0) {
          m_codecCombo->setCurrentIndex(idx);
        }
      }
    } else if (device.activeAudioProfile == "hfp_hf") {
      for (const auto& codec : device.availableAudioCodecs) {
        std::string data = codec;
        data.push_back(':');
        data.append(curQuality);
        m_codecCombo->addItem(QString::fromStdString(audioCodecLabel(codec)), QString::fromStdString(data));
      }
      if (!device.activeAudioCodec.empty()) {
        std::string sel = device.activeAudioCodec;
        sel.push_back(':');
        sel.append(curQuality);
        const int idx = m_codecCombo->findData(QString::fromStdString(sel));
        if (idx >= 0) {
          m_codecCombo->setCurrentIndex(idx);
        }
      }
    }
    if (device.activeAudioProfile == "off" || m_codecCombo->count() == 0) {
      m_codecCombo->setEnabled(false);
      m_codecCombo->setVisible(false);
    }
    connect(m_codecCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (m_updatingAudioControls || m_codecCombo == nullptr || idx < 0) {
        return;
      }
      const QString data = m_codecCombo->itemData(idx).toString();
      const qsizetype sep = data.indexOf(QChar::fromLatin1(':'));
      const QString codec = (sep >= 0) ? data.left(sep) : data;
      const QString quality = (sep >= 0) ? data.mid(sep + 1) : QString{};
      if (!codec.isEmpty()) {
        Q_EMIT audioCodecRequested(m_devicePath, codec, quality);
      }
    });
    audioRow->addWidget(m_codecCombo);
    audioRow->addStretch(1);
    m_textCol->addWidget(m_audioContainer);
    m_audioContainer->show();
    m_updatingAudioControls = false;
  }

  void DeviceRowWidget::updateDevice(const DeviceSnapshot& device, bool connecting) {
    m_adapterPath = QString::fromStdString(device.adapterPath);
    const QString nextIconTheme =
        QString::fromStdString(iconNameForDevice(device.icon, device.deviceClass, device.appearance, device.uuids));
    const bool iconChanged = (nextIconTheme != m_iconThemeName) || (m_connected != device.connected);
    m_iconThemeName = nextIconTheme;
    m_connected = device.connected;
    m_connecting = connecting && !device.connected;

    const QString titleText = QString::fromStdString(displayNameForDevice(device));
    if (m_titleLabel != nullptr && m_titleLabel->text() != titleText) {
      m_titleLabel->setText(titleText);
    }
    const QString metaText = buildDeviceMetaText(device);
    if (m_metaLabel != nullptr && m_metaLabel->text() != metaText) {
      m_metaLabel->setText(metaText);
    }

    rebuildAudioControls(device);

    if (m_primaryBtn != nullptr) {
      QString btnText = m_connected ? QString::fromUtf8("Disconnect") : QString::fromUtf8("Connect");
      QString btnTip = m_connected ? QString::fromUtf8("Disconnect this Bluetooth device")
                                   : QString::fromUtf8("Connect (and pair if needed) to this device");
      if (m_connecting) {
        btnText = QString::fromUtf8("Cancel");
        btnTip = QString::fromUtf8("Cancel ongoing connection attempt");
      }
      if (m_primaryBtn->text() != btnText) {
        m_primaryBtn->setText(btnText);
      }
      m_primaryBtn->setToolTip(btnTip);
      m_primaryBtn->setEnabled(true);
    }
    if (iconChanged || (m_iconLabel != nullptr && m_iconLabel->pixmap().isNull())) {
      refreshTheme();
    }
  }

  void DeviceRowWidget::refreshTheme() {
    const QPalette basePal = palette();
    if (m_metaLabel != nullptr) {
      QPalette metaPal = basePal;
      metaPal.setColor(QPalette::WindowText, mutedTextColor(basePal));
      m_metaLabel->setPalette(metaPal);
    }
    if (m_iconLabel != nullptr) {
      QIcon icon = QIcon::fromTheme(m_iconThemeName);
      if (icon.isNull()) {
        icon = buildWindowIcon(m_connected ? TrayVisualState::Connected : TrayVisualState::Ready);
      }
      m_iconLabel->setPixmap(icon.pixmap(24, 24));
    }
  }

  void DeviceRowWidget::changeEvent(QEvent* event) {
    QFrame::changeEvent(event);
    if (event != nullptr) {
      const auto t = event->type();
      if (t == QEvent::PaletteChange || t == QEvent::ApplicationPaletteChange || t == QEvent::ThemeChange) {
        refreshTheme();
      }
    }
  }

  QString DeviceRowWidget::primaryButtonText() const {
    return m_primaryBtn != nullptr ? m_primaryBtn->text() : QString();
  }

  bool DeviceRowWidget::forgetEnabled() const { return m_forgetBtn != nullptr && m_forgetBtn->isEnabled(); }

  void DeviceRowWidget::clickPrimaryAction() {
    if (m_primaryBtn != nullptr) {
      m_primaryBtn->click();
    }
  }

  void DeviceRowWidget::clickForgetAction() {
    if (m_forgetBtn != nullptr) {
      m_forgetBtn->click();
    }
  }

  void DeviceRowWidget::selectAudioProfile(const QString& profile) {
    if (m_profileCombo == nullptr) {
      return;
    }
    const int idx = m_profileCombo->findData(profile);
    if (idx >= 0) {
      m_profileCombo->setCurrentIndex(idx);
    }
  }

  void DeviceRowWidget::selectAudioCodec(const QString& codec, const QString& quality) {
    if (m_codecCombo == nullptr) {
      return;
    }
    const QString effQual = quality.isEmpty() ? QString::fromUtf8("high") : quality;
    int idx = m_codecCombo->findData(codec + QChar::fromLatin1(':') + effQual);
    if (idx < 0) {
      for (int i = 0; i < m_codecCombo->count(); ++i) {
        if (m_codecCombo->itemData(i).toString().startsWith(codec + QChar::fromLatin1(':'))) {
          idx = i;
          break;
        }
      }
    }
    if (idx >= 0) {
      m_codecCombo->setCurrentIndex(idx);
    }
  }

  QString DeviceRowWidget::selectedAudioProfile() const {
    return m_profileCombo != nullptr ? m_profileCombo->currentData().toString() : QString{};
  }

  QString DeviceRowWidget::selectedAudioCodec() const {
    return m_codecCombo != nullptr ? m_codecCombo->currentData().toString() : QString{};
  }

  int DeviceRowWidget::audioProfileCount() const { return m_profileCombo != nullptr ? m_profileCombo->count() : 0; }

  int DeviceRowWidget::audioCodecCount() const { return m_codecCombo != nullptr ? m_codecCombo->count() : 0; }

  PairingDialog::PairingDialog(const PairingPrompt& prompt, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QString::fromUtf8("Bluetooth Pairing Request"));
    setModal(false);
    setMinimumWidth(360);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);

    const QString safeLabel = QString::fromStdString(sanitizeDisplayText(prompt.deviceLabel));
    const QString safePasskey = QString::fromStdString(sanitizeDisplayText(prompt.passkeyText, 32U));
    const QString safeUuid = QString::fromStdString(sanitizeDisplayText(prompt.serviceUuid, 64U));

    QString headline;
    switch (prompt.kind) {
    case PairingKind::Confirmation:
      headline = QString::fromUtf8("Confirm passkey for %1:\n\n%2").arg(safeLabel, safePasskey);
      break;
    case PairingKind::PinCode:
      headline = QString::fromUtf8("Enter PIN code for %1:").arg(safeLabel);
      break;
    case PairingKind::Passkey:
      headline = QString::fromUtf8("Enter 6-digit passkey for %1:").arg(safeLabel);
      break;
    case PairingKind::DisplayPinCode:
      m_displayOnly = true;
      headline = QString::fromUtf8("Enter this PIN code on %1:\n\n%2").arg(safeLabel, safePasskey);
      break;
    case PairingKind::DisplayPasskey:
      m_displayOnly = true;
      headline = QString::fromUtf8("Enter this passkey on %1:\n\n%2 (%3 entered)")
                     .arg(safeLabel, safePasskey)
                     .arg(prompt.entered);
      break;
    case PairingKind::Authorization:
      headline = QString::fromUtf8("Allow incoming pairing request from %1?").arg(safeLabel);
      break;
    case PairingKind::AuthorizeService:
      headline = QString::fromUtf8("Allow %1 to access service %2?").arg(safeLabel, safeUuid);
      break;
    }

    auto* msgLabel = new QLabel(headline, this);
    msgLabel->setTextFormat(Qt::PlainText);
    msgLabel->setWordWrap(true);
    layout->addWidget(msgLabel);

    if (prompt.kind == PairingKind::PinCode || prompt.kind == PairingKind::Passkey) {
      m_secretInput = new QLineEdit(this);
      m_secretInput->setPlaceholderText(
          prompt.kind == PairingKind::PinCode ? QString::fromUtf8("0000") : QString::fromUtf8("000000")
      );
      m_secretInput->setMaxLength(16);
      layout->addWidget(m_secretInput);
    }

    const auto stdButtons = m_displayOnly ? QDialogButtonBox::Close : (QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* buttons = new QDialogButtonBox(stdButtons, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
  }

  QString PairingDialog::secretText() const {
    return m_secretInput != nullptr ? m_secretInput->text().trimmed() : QString{};
  }

  MainWindow::MainWindow(bool quitOnClose, QWidget* parent)
      : QMainWindow(parent), m_quitOnClose(quitOnClose), m_connectedLayout(new QVBoxLayout()),
        m_availableLayout(new QVBoxLayout()) {
    setWindowTitle(QString::fromUtf8("Bluetooth Manager"));
    setWindowIcon(buildWindowIcon(TrayVisualState::Ready));
    resize(560, 620);

    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(10);

    // Top bar: Adapter selection + Power + Discoverable + Scan button
    auto* topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    m_adapterCombo = new QComboBox(central);
    m_adapterCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(m_adapterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (m_updatingControls || idx < 0) {
        return;
      }
      Q_EMIT adapterSelected(m_adapterCombo->itemData(idx).toString());
    });
    topBar->addWidget(m_adapterCombo, 1);

    m_powerCheck = new QCheckBox(QString::fromUtf8("Power"), central);
    connect(m_powerCheck, &QCheckBox::toggled, this, [this](bool checked) {
      if (!m_updatingControls && !m_activeAdapterPath.isEmpty()) {
        Q_EMIT powerToggled(m_activeAdapterPath, checked);
      }
    });
    topBar->addWidget(m_powerCheck);

    m_discoverableCheck = new QCheckBox(QString::fromUtf8("Discoverable"), central);
    connect(m_discoverableCheck, &QCheckBox::toggled, this, [this](bool checked) {
      if (!m_updatingControls && !m_activeAdapterPath.isEmpty()) {
        Q_EMIT discoverableToggled(m_activeAdapterPath, checked);
      }
    });
    topBar->addWidget(m_discoverableCheck);

    m_scanButton = new QPushButton(QString::fromUtf8("Scan"), central);
    connect(m_scanButton, &QPushButton::clicked, this, [this] {
      if (!m_activeAdapterPath.isEmpty()) {
        Q_EMIT scanToggleRequested(m_activeAdapterPath, !m_isDiscovering);
      }
    });
    topBar->addWidget(m_scanButton);
    root->addLayout(topBar);

    m_scanProgress = new QProgressBar(central);
    m_scanProgress->setRange(0, 0);
    m_scanProgress->setMaximumHeight(6);
    m_scanProgress->setTextVisible(false);
    m_scanProgress->setVisible(false);
    root->addWidget(m_scanProgress);

    m_bannerLabel = new QLabel(central);
    m_bannerLabel->setTextFormat(Qt::PlainText);
    m_bannerLabel->setWordWrap(true);
    m_bannerLabel->setMargin(6);
    m_bannerLabel->setVisible(false);
    root->addWidget(m_bannerLabel);

    m_searchInput = new QLineEdit(central);
    m_searchInput->setPlaceholderText(QString::fromUtf8("Filter devices by name or address..."));
    m_searchInput->setClearButtonEnabled(true);
    connect(m_searchInput, &QLineEdit::textChanged, this, [this](const QString&) {
      // Rebuild visible device lists directly from m_lastDevices without mutating adapter controls.
      rebuildDeviceLists(m_hasActiveAdapter, m_activeAdapterPath.toStdString());
    });
    root->addWidget(m_searchInput);

    auto* scroll = new QScrollArea(central);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setBackgroundRole(QPalette::Window);
    scroll->viewport()->setBackgroundRole(QPalette::Window);

    m_scrollBody = new QWidget(scroll);
    m_scrollBody->setBackgroundRole(QPalette::Window);
    auto* sectionsLayout = new QVBoxLayout(m_scrollBody);
    sectionsLayout->setContentsMargins(0, 4, 0, 4);
    sectionsLayout->setSpacing(10);

    auto* connHeader = new QLabel(QString::fromUtf8("Connected Devices"), m_scrollBody);
    connHeader->setTextFormat(Qt::PlainText);
    QFont secFont = connHeader->font();
    secFont.setBold(true);
    connHeader->setFont(secFont);
    sectionsLayout->addWidget(connHeader);

    m_connectedEmptyLabel = new QLabel(QString::fromUtf8("No devices connected."), m_scrollBody);
    m_connectedEmptyLabel->setTextFormat(Qt::PlainText);
    sectionsLayout->addWidget(m_connectedEmptyLabel);

    m_connectedLayout->setSpacing(6);
    sectionsLayout->addLayout(m_connectedLayout);

    auto* availHeader = new QLabel(QString::fromUtf8("Paired & Nearby Devices"), m_scrollBody);
    availHeader->setTextFormat(Qt::PlainText);
    availHeader->setFont(secFont);
    sectionsLayout->addWidget(availHeader);

    m_availableEmptyLabel =
        new QLabel(QString::fromUtf8("No nearby devices found. Click Scan to discover devices."), m_scrollBody);
    m_availableEmptyLabel->setTextFormat(Qt::PlainText);
    sectionsLayout->addWidget(m_availableEmptyLabel);

    m_availableLayout->setSpacing(6);
    sectionsLayout->addLayout(m_availableLayout);

    sectionsLayout->addStretch(1);
    scroll->setWidget(m_scrollBody);
    root->addWidget(scroll, 1);

    auto* footer = new QHBoxLayout();
    auto* iconStyleLabel = new QLabel(QString::fromUtf8("Tray Icon:"), central);
    iconStyleLabel->setTextFormat(Qt::PlainText);
    footer->addWidget(iconStyleLabel);

    m_iconStyleCombo = new QComboBox(central);
    m_iconStyleCombo->setToolTip(QString::fromUtf8("Choose system tray icon rendering style"));
    for (const TrayIconStyle st : {
             TrayIconStyle::Auto,
             TrayIconStyle::Monochrome,
             TrayIconStyle::MonochromeLight,
             TrayIconStyle::MonochromeDark,
             TrayIconStyle::Color,
         }) {
      const std::string_view label = trayIconStyleLabel(st);
      m_iconStyleCombo->addItem(
          QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())), static_cast<int>(st)
      );
    }
    connect(m_iconStyleCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (m_updatingControls || m_iconStyleCombo == nullptr || idx < 0) {
        return;
      }
      const auto style = static_cast<TrayIconStyle>(m_iconStyleCombo->itemData(idx).toInt());
      Q_EMIT trayIconStyleChanged(style);
    });
    footer->addWidget(m_iconStyleCombo);

    footer->addStretch(1);
    auto* hideBtn = new QPushButton(QString::fromUtf8("Hide to Tray"), central);
    connect(hideBtn, &QPushButton::clicked, this, &QWidget::hide);
    footer->addWidget(hideBtn);

    auto* quitBtn = new QPushButton(QString::fromUtf8("Quit"), central);
    connect(quitBtn, &QPushButton::clicked, this, [this] {
      if (m_appletMode) {
        hide();
      } else {
        m_scanWindowActive = false;
        Q_EMIT quitRequested();
      }
    });
    footer->addWidget(quitBtn);
    root->addLayout(footer);

    setCentralWidget(central);
    if (auto* hints = QGuiApplication::styleHints(); hints != nullptr) {
      connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) { refreshThemeStyles(); });
    }
  }

  MainWindow::~MainWindow() { dismissPairingPrompt(); }

  void MainWindow::renderModel(const AppletStateModel& model) {
    m_updatingControls = true;

    const auto ad = model.activeAdapter();
    m_hasActiveAdapter = model.daemonAvailable() && ad.has_value();
    m_activeAdapterPath = ad.has_value() ? QString::fromStdString(ad->path) : QString{};
    m_adapterPowered = m_hasActiveAdapter && ad->powered;
    m_isDiscovering = m_adapterPowered && ad->discovering;

    setWindowIcon(buildWindowIcon(model.visualState()));

    m_adapterCombo->clear();
    for (const auto& item : model.adapters()) {
      const QString label =
          QString::fromStdString((item.alias.empty() ? item.address : item.alias) + " (" + item.address + ")");
      m_adapterCombo->addItem(label, QString::fromStdString(item.path));
    }
    if (!m_activeAdapterPath.isEmpty()) {
      const int idx = m_adapterCombo->findData(m_activeAdapterPath);
      if (idx >= 0) {
        m_adapterCombo->setCurrentIndex(idx);
      }
    }

    m_adapterCombo->setEnabled(model.daemonAvailable() && !model.adapters().empty());
    m_powerCheck->setEnabled(m_hasActiveAdapter);
    m_powerCheck->setChecked(m_adapterPowered);
    m_discoverableCheck->setEnabled(m_adapterPowered);
    m_discoverableCheck->setChecked(m_adapterPowered && ad->discoverable);
    m_scanButton->setEnabled(m_adapterPowered);
    m_scanButton->setText(m_isDiscovering ? QString::fromUtf8("Stop Scan") : QString::fromUtf8("Scan"));
    m_scanProgress->setVisible(m_isDiscovering);
    if (m_iconStyleCombo != nullptr) {
      const int styleIdx = m_iconStyleCombo->findData(static_cast<int>(model.trayIconStyle()));
      if (styleIdx >= 0 && m_iconStyleCombo->currentIndex() != styleIdx) {
        m_iconStyleCombo->setCurrentIndex(styleIdx);
      }
    }

    m_updatingControls = false;

    m_lastDevices = model.allDevices();
    rebuildDeviceLists(m_hasActiveAdapter, m_activeAdapterPath.toStdString());

    if (std::getenv("BSDBLUEZ_APPLET_DEBUG") != nullptr) {
      (void)std::fprintf(
          stderr, "bsdbluez-applet: renderModel daemon=%d active=%d connectedRows=%d availableRows=%d devices=%zu\n",
          model.daemonAvailable() ? 1 : 0, m_hasActiveAdapter ? 1 : 0, m_connectedLayout->count(),
          m_availableLayout->count(), m_lastDevices.size()
      );
      for (const auto& d : m_lastDevices) {
        (void)std::fprintf(
            stderr, "  dev %s (%s) connected=%d paired=%d\n", d.alias.c_str(), d.address.c_str(), d.connected ? 1 : 0,
            d.paired ? 1 : 0
        );
      }
      (void)std::fflush(stderr);
    }

    if (!model.daemonAvailable()) {
      showBanner(QString::fromUtf8("org.bluez daemon is offline. Start bsdbluezd to manage Bluetooth."), true);
    } else if (!model.statusMessage().empty()) {
      showBanner(QString::fromStdString(model.statusMessage()), model.statusIsError());
    } else {
      showBanner({}, false);
    }
  }

  void MainWindow::setConnectingDevicePath(const QString& devicePath) {
    if (m_connectingDevicePath == devicePath) {
      return;
    }
    m_connectingDevicePath = devicePath;
    rebuildDeviceLists(m_hasActiveAdapter, m_activeAdapterPath.toStdString());
  }

  void MainWindow::reconcileSectionLayout(
      QVBoxLayout* layout, const std::vector<DeviceSnapshot>& items, bool isConnectedSection
  ) {
    if (layout == nullptr) {
      return;
    }

    std::unordered_set<std::string> desiredPaths;
    desiredPaths.reserve(items.size());
    for (const auto& d : items) {
      desiredPaths.insert(d.path);
    }

    std::unordered_map<std::string, DeviceRowWidget*> existingByPath;
    for (int i = layout->count() - 1; i >= 0; --i) {
      auto* row = qobject_cast<DeviceRowWidget*>(layout->itemAt(i)->widget());
      if (row == nullptr) {
        continue;
      }
      const std::string rowPath = row->devicePath().toStdString();
      if (!desiredPaths.contains(rowPath) || existingByPath.contains(rowPath)) {
        QLayoutItem* removed = layout->takeAt(i);
        delete removed;
        row->hide();
        row->deleteLater();
      } else {
        existingByPath.emplace(rowPath, row);
      }
    }

    QWidget* rowParent = m_scrollBody != nullptr ? m_scrollBody : this;
    int idx = 0;
    for (const auto& d : items) {
      const bool isConnecting = !isConnectedSection && (QString::fromStdString(d.path) == m_connectingDevicePath);
      const auto it = existingByPath.find(d.path);
      if (it != existingByPath.end()) {
        DeviceRowWidget* row = it->second;
        row->updateDevice(d, isConnecting);
        if (layout->indexOf(row) != idx) {
          layout->removeWidget(row);
          layout->insertWidget(idx, row);
        }
      } else {
        auto* row = new DeviceRowWidget(d, rowParent);
        connect(row, &DeviceRowWidget::connectRequested, this, &MainWindow::connectDeviceRequested);
        connect(row, &DeviceRowWidget::cancelConnectRequested, this, &MainWindow::cancelConnectDeviceRequested);
        connect(row, &DeviceRowWidget::disconnectRequested, this, &MainWindow::disconnectDeviceRequested);
        connect(row, &DeviceRowWidget::forgetRequested, this, &MainWindow::forgetDeviceRequested);
        connect(row, &DeviceRowWidget::audioProfileRequested, this, &MainWindow::audioProfileRequested);
        connect(row, &DeviceRowWidget::audioCodecRequested, this, &MainWindow::audioCodecRequested);
        if (isConnecting) {
          row->updateDevice(d, true);
        }
        layout->insertWidget(idx, row);
        row->show();
      }
      ++idx;
    }
  }

  void MainWindow::rebuildDeviceLists(bool hasActiveAdapter, const std::string& activeAdapterPath) {
    std::vector<DeviceSnapshot> activeConns;
    std::vector<DeviceSnapshot> activeAvail;
    if (hasActiveAdapter) {
      const std::string prefix = activeAdapterPath + '/';
      for (const auto& d : m_lastDevices) {
        const bool belongs = activeAdapterPath.empty()
            || (!d.adapterPath.empty() ? d.adapterPath == activeAdapterPath : d.path.starts_with(prefix));
        if (!belongs) {
          continue;
        }
        if (d.connected) {
          activeConns.push_back(d);
        } else {
          activeAvail.push_back(d);
        }
      }
    }

    const std::string query = m_searchInput != nullptr ? m_searchInput->text().trimmed().toStdString() : std::string{};
    const auto conns = filterDevices(activeConns, query, false);
    const auto avail = filterDevices(activeAvail, query, false);

    m_connectedEmptyLabel->setVisible(conns.empty());
    m_availableEmptyLabel->setVisible(avail.empty());

    reconcileSectionLayout(m_connectedLayout, conns, true);
    reconcileSectionLayout(m_availableLayout, avail, false);

    if (m_scrollBody != nullptr) {
      m_scrollBody->adjustSize();
      m_scrollBody->update();
    }
  }

  void MainWindow::showBanner(const QString& message, bool isError) {
    m_bannerIsError = isError;
    if (message.isEmpty()) {
      m_bannerLabel->clear();
      m_bannerLabel->setVisible(false);
      return;
    }
    m_bannerLabel->setText(message);
    refreshBannerStyle();
    m_bannerLabel->setVisible(true);
  }

  void MainWindow::refreshBannerStyle() {
    if (m_bannerLabel == nullptr) {
      return;
    }
    const QPalette pal = palette();
    const bool dark = isDarkPalette(pal);
    const QColor fg = pal.color(QPalette::WindowText);
    const QColor errAccent = dark ? QColor(239, 68, 68) : QColor(185, 28, 28);
    const QColor accent = m_bannerIsError ? errAccent : pal.color(QPalette::Highlight);
    const QColor bg(accent.red(), accent.green(), accent.blue(), dark ? 48 : 32);
    const QColor border(accent.red(), accent.green(), accent.blue(), dark ? 150 : 120);
    m_bannerLabel->setStyleSheet(
        QString::fromUtf8(
            "QLabel { color: %1; background-color: rgba(%2, %3, %4, %5); "
            "border: 1px solid rgba(%6, %7, %8, %9); border-radius: 4px; }"
        )
            .arg(fg.name(QColor::HexRgb))
            .arg(bg.red())
            .arg(bg.green())
            .arg(bg.blue())
            .arg(bg.alpha())
            .arg(border.red())
            .arg(border.green())
            .arg(border.blue())
            .arg(border.alpha())
    );
  }

  void MainWindow::refreshThemeStyles() {
    if (m_bannerLabel != nullptr && !m_bannerLabel->text().isEmpty()) {
      refreshBannerStyle();
    }
    for (auto* row : findChildren<DeviceRowWidget*>()) {
      if (row != nullptr) {
        row->refreshTheme();
      }
    }
  }

  void MainWindow::presentPairingPrompt(const PairingPrompt& prompt) {
    dismissPairingPrompt();
    auto* dlg = new PairingDialog(prompt, isVisible() ? this : nullptr);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    m_activePairingDialog = dlg;
    connect(dlg, &QDialog::finished, this, [this, dlg](int result) {
      const bool displayOnly = dlg->isDisplayOnly();
      const QString secret = dlg->secretText();
      if (m_activePairingDialog == dlg) {
        m_activePairingDialog.clear();
      }
      dlg->deleteLater();
      if (!displayOnly) {
        Q_EMIT pairingDecisionReady(result == QDialog::Accepted, secret);
      }
    });
    dlg->show();
    dlg->raise();
  }

  void MainWindow::dismissPairingPrompt() {
    if (m_activePairingDialog != nullptr) {
      PairingDialog* dlg = m_activePairingDialog.data();
      m_activePairingDialog.clear();
      dlg->disconnect(this);
      dlg->close();
      dlg->deleteLater();
    }
  }

  int MainWindow::connectedRowCount() const { return m_connectedLayout != nullptr ? m_connectedLayout->count() : 0; }

  int MainWindow::availableRowCount() const { return m_availableLayout != nullptr ? m_availableLayout->count() : 0; }

  QString MainWindow::bannerText() const { return m_bannerLabel != nullptr ? m_bannerLabel->text() : QString{}; }

  DeviceRowWidget* MainWindow::findDeviceRow(const QString& devicePath) const {
    for (const auto* layout : {m_connectedLayout, m_availableLayout}) {
      if (layout == nullptr) {
        continue;
      }
      for (int i = 0; i < layout->count(); ++i) {
        if (auto* row = qobject_cast<DeviceRowWidget*>(layout->itemAt(i)->widget());
            row != nullptr && row->devicePath() == devicePath) {
          return row;
        }
      }
    }
    return nullptr;
  }

  void MainWindow::setSearchFilterText(const QString& text) {
    if (m_searchInput != nullptr) {
      m_searchInput->setText(text);
    }
  }

  void MainWindow::triggerPowerToggle() {
    if (m_powerCheck != nullptr && m_powerCheck->isEnabled()) {
      m_powerCheck->toggle();
    }
  }

  void MainWindow::triggerScanToggle() {
    if (m_scanButton != nullptr && m_scanButton->isEnabled()) {
      m_scanButton->click();
    }
  }

  void MainWindow::setTrayIconStyle(TrayIconStyle style) {
    if (m_iconStyleCombo == nullptr) {
      return;
    }
    const int idx = m_iconStyleCombo->findData(static_cast<int>(style));
    if (idx < 0 || m_iconStyleCombo->currentIndex() == idx) {
      return;
    }
    const bool prevUpdating = m_updatingControls;
    m_updatingControls = true;
    m_iconStyleCombo->setCurrentIndex(idx);
    m_updatingControls = prevUpdating;
  }

  TrayIconStyle MainWindow::trayIconStyle() const {
    if (m_iconStyleCombo == nullptr || m_iconStyleCombo->currentIndex() < 0) {
      return TrayIconStyle::Auto;
    }
    return static_cast<TrayIconStyle>(m_iconStyleCombo->currentData().toInt());
  }

  bool MainWindow::isScanWindowActive() const noexcept { return isVisible() && !isMinimized(); }

  void MainWindow::updateWindowScanActiveState() {
    const bool nextActive = isScanWindowActive();
    if (nextActive == m_scanWindowActive) {
      return;
    }
    m_scanWindowActive = nextActive;
    Q_EMIT windowScanActiveChanged(nextActive);
  }

  void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    updateWindowScanActiveState();
  }

  void MainWindow::closeEvent(QCloseEvent* event) {
    if (!m_appletMode && m_quitOnClose) {
      m_scanWindowActive = false;
      Q_EMIT quitRequested();
      event->accept();
      return;
    }
    hide();
    event->ignore();
  }

  void MainWindow::hideEvent(QHideEvent* event) {
    QMainWindow::hideEvent(event);
    updateWindowScanActiveState();
    // Inquiry must not outlive the visible window: every hide path (Hide to Tray, applet-mode Quit,
    // close, tray toggle) funnels through here so the controller can stop active discovery.
    Q_EMIT windowHidden();
  }

  void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event != nullptr) {
      const auto t = event->type();
      if (t == QEvent::ApplicationPaletteChange
          || t == QEvent::PaletteChange
          || t == QEvent::ThemeChange
          || t == QEvent::StyleChange) {
        refreshThemeStyles();
      } else if (t == QEvent::WindowStateChange || t == QEvent::ActivationChange) {
        updateWindowScanActiveState();
      }
    }
  }

} // namespace bsdbluez::applet

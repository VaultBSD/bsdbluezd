/* SPDX-License-Identifier: BSD-3-Clause */
/// @file
/// @brief Entry point for the bsdbluez-applet Qt6 tray & manager executable.
#include <QApplication>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QGuiApplication>
#include <QObject>
#include <QString>
#include <QStyleHints>
#include <cstdio>
#include <exception>
#include <span>
#include <string_view>

import bsdbluez.applet.types;
import bsdbluez.applet.model;
import bsdbluez.applet.qt;

/// @brief Launch bsdbluez-applet event loop and tray/window services.
/// @param argc Argument count.
/// @param argv Argument vector.
/// @return Exit status code (0 on clean shutdown).
int main(int argc, char** argv) noexcept {
  try {
    using namespace bsdbluez::applet;
    const auto cfg = parseAppletArgs(std::span<const char* const>(argv, static_cast<std::size_t>(argc)));
    if (!cfg.has_value()) {
      (void)std::fprintf(stderr, "bsdbluez-applet: %s\n", cfg.error().message.c_str());
      return 1;
    }
    if (cfg->showHelp) {
      const std::string_view usage = appletUsageText();
      (void)std::fwrite(usage.data(), 1U, usage.size(), stdout);
      return 0;
    }
    if (cfg->showVersion) {
      std::printf("bsdbluez-applet %s\n", BSDBLUEZD_VERSION);
      return 0;
    }

    configureDefaultPlatformTheme();

    QApplication app(argc, argv);
    QApplication::setApplicationName(QString::fromUtf8("bsdbluez-applet"));
    QApplication::setApplicationVersion(QString::fromUtf8(BSDBLUEZD_VERSION));
    QApplication::setDesktopFileName(QString::fromUtf8("bsdbluez-applet"));
    QApplication::setQuitOnLastWindowClosed(false);

    registerAllDbusTypes();

    const QDBusConnection bluezBus =
        cfg->bluezBus == BusMode::Session ? QDBusConnection::sessionBus() : QDBusConnection::systemBus();
    const QDBusConnection sessionBus = QDBusConnection::sessionBus();

    ThemeSync themeSync(sessionBus);
    themeSync.applyInitialTheme();

    const TrayIconStyle initialIconStyle = cfg->iconStyleOverride.value_or(loadTrayIconStyleSetting());

    AppletStateModel model;
    model.setTrayIconStyle(initialIconStyle);
    BluezDbusClient client(bluezBus);
    BluezAgent agent(bluezBus);
    SniService sni(&model, sessionBus);
    sni.setDarkTheme(isDarkPalette(QApplication::palette()));
    sni.setIconStyle(initialIconStyle);
    DbusMenuService menu(&model, sessionBus);
    MainWindow window(false);
    window.setAppletMode(cfg->appletMode);
    window.setTrayIconStyle(initialIconStyle);
    AppletController controller(&model, &client, &agent, &sni, &menu, &window, sessionBus);
    controller.setTrayIconStylePersister([](TrayIconStyle st) { saveTrayIconStyleSetting(st); });

    QObject::connect(&themeSync, &ThemeSync::themeChanged, &sni, &SniService::setDarkTheme);
    if (auto* hints = QGuiApplication::styleHints(); hints != nullptr) {
      QObject::connect(hints, &QStyleHints::colorSchemeChanged, &sni, [&sni](Qt::ColorScheme) {
        sni.setDarkTheme(isDarkPalette(QApplication::palette()));
      });
    }

    QObject::connect(&controller, &AppletController::quitRequested, &app, &QCoreApplication::quit);
    controller.start(cfg->startWindow);
    return QApplication::exec();
  } catch (const std::exception& ex) {
    (void)std::fprintf(stderr, "bsdbluez-applet: fatal error: %s\n", ex.what());
    return 1;
  } catch (...) {
    (void)std::fprintf(stderr, "bsdbluez-applet: unknown fatal error\n");
    return 1;
  }
}

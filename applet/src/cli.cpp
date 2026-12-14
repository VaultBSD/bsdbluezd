/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <CLI/CLI.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

module bsdbluez.applet.types;

namespace bsdbluez::applet {

  namespace {

    void configureAppletCli(
        CLI::App& app, AppletConfig& cfg, std::optional<std::string>& busOpt, std::optional<std::string>& iconStyleOpt,
        bool& monochromeIcon
    ) {
      app.set_help_flag();
      app.add_option("--bus", busOpt, "D-Bus bus hosting org.bluez: system|session (default: system)");
      app.add_option(
          "--icon-style", iconStyleOpt, "Tray icon style: auto|monochrome|monochrome-light|monochrome-dark|color"
      );
      app.add_flag("--monochrome-icon", monochromeIcon, "Force monochrome system tray icon");
      app.add_flag_function(
             "--window",
             [&](std::int64_t count) {
               cfg.startWindow = (count > 0);
               cfg.trayOnly = !cfg.startWindow;
             },
             "Open Bluetooth Manager window at startup"
      )
          ->trigger_on_parse();
      app.add_flag_function(
             "--tray-only",
             [&](std::int64_t count) {
               cfg.trayOnly = (count > 0);
               cfg.startWindow = !cfg.trayOnly;
             },
             "Start hidden in system tray (default)"
      )
          ->trigger_on_parse();
      app.add_flag(
          "--applet", cfg.appletMode,
          "Run in persistent tray applet mode (start hidden in tray; Quit button hides to tray instead of exiting)"
      );
      app.add_flag("-V,--version", cfg.showVersion, "Show version and exit");
      app.add_flag("-h,--help", cfg.showHelp, "Show this help text and exit");
    }

  } // namespace

  std::string_view appletUsageText() noexcept {
    static const std::string kUsage = [] {
      try {
        AppletConfig unusedCfg{};
        std::optional<std::string> unusedBus;
        std::optional<std::string> unusedIconStyle;
        bool unusedMono = false;
        CLI::App app("Qt6 Bluetooth GUI and StatusNotifierItem tray applet", "bsdbluez-applet");
        configureAppletCli(app, unusedCfg, unusedBus, unusedIconStyle, unusedMono);
        return app.help();
      } catch (...) {
        return std::string{};
      }
    }();
    return kUsage;
  }

  std::expected<AppletConfig, AppletError> parseAppletArgs(std::span<const char* const> args) {
    std::vector<const char*> cleanArgv;
    if (!args.empty()) {
      cleanArgv.reserve(args.size());
      cleanArgv.push_back(args[0] != nullptr ? args[0] : "bsdbluez-applet");
      for (std::size_t i = 1U; i < args.size(); ++i) {
        if (args[i] != nullptr) {
          cleanArgv.push_back(args[i]);
        }
      }
    } else {
      cleanArgv.push_back("bsdbluez-applet");
    }

    AppletConfig cfg{};
    std::optional<std::string> busOpt;
    std::optional<std::string> iconStyleOpt;
    bool monochromeIcon = false;
    CLI::App app("Qt6 Bluetooth GUI and StatusNotifierItem tray applet", "bsdbluez-applet");
    configureAppletCli(app, cfg, busOpt, iconStyleOpt, monochromeIcon);
    try {
      app.parse(static_cast<int>(cleanArgv.size()), cleanArgv.data());
    } catch (const CLI::ParseError& ex) {
      return std::unexpected(AppletError{ex.what()});
    }

    if (cfg.appletMode && !cfg.startWindow && !cfg.trayOnly) {
      cfg.trayOnly = true;
    }

    if (busOpt.has_value()) {
      if (*busOpt == "system") {
        cfg.bluezBus = BusMode::System;
      } else if (*busOpt == "session") {
        cfg.bluezBus = BusMode::Session;
      } else {
        return std::unexpected(AppletError{"invalid --bus value: " + *busOpt});
      }
    }
    if (iconStyleOpt.has_value()) {
      const auto parsedStyle = parseTrayIconStyle(*iconStyleOpt);
      if (!parsedStyle.has_value()) {
        return std::unexpected(AppletError{"invalid --icon-style value: " + *iconStyleOpt});
      }
      cfg.iconStyleOverride = parsedStyle;
    } else if (monochromeIcon) {
      cfg.iconStyleOverride = TrayIconStyle::Monochrome;
    }
    return cfg;
  }

} // namespace bsdbluez::applet

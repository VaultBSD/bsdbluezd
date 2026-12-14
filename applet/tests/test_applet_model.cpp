/* SPDX-License-Identifier: BSD-3-Clause */
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

import bsdbluez.applet.types;
import bsdbluez.applet.model;

#define CHECK(expr)                                                                                                    \
  do {                                                                                                                 \
    if (!static_cast<bool>(expr)) {                                                                                    \
      (void)std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #expr);                            \
      std::abort();                                                                                                    \
    }                                                                                                                  \
  } while (false)

namespace {

  using namespace bsdbluez::applet;

  void testCliParsing() {
    CHECK(appletUsageText().contains("bsdbluez-applet"));
    CHECK(appletUsageText().contains("--applet"));

    {
      const std::array<const char*, 1> args{"bsdbluez-applet"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->bluezBus == BusMode::System);
      CHECK(!cfg->startWindow);
      CHECK(!cfg->trayOnly);
      CHECK(!cfg->appletMode);
      CHECK(!cfg->showHelp);
      CHECK(!cfg->showVersion);
    }
    {
      const std::array<const char*, 4> args{"bsdbluez-applet", nullptr, "--bus", "session"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->bluezBus == BusMode::Session);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--bus=system", "--window"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->bluezBus == BusMode::System);
      CHECK(cfg->startWindow);
      CHECK(!cfg->trayOnly);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--bus=session", "--tray-only"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->bluezBus == BusMode::Session);
      CHECK(cfg->trayOnly);
      CHECK(!cfg->startWindow);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "-h", "-V"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->showHelp);
      CHECK(cfg->showVersion);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--help", "--version"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->showHelp);
      CHECK(cfg->showVersion);
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--bus"};
      const auto cfg = parseAppletArgs(args);
      CHECK(!cfg.has_value());
      CHECK(!cfg.error().message.empty());
      CHECK(cfg.error().message.contains("--bus"));
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--window", "--tray-only"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->trayOnly);
      CHECK(!cfg->startWindow);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--tray-only", "--window"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->startWindow);
      CHECK(!cfg->trayOnly);
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--window=false"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(!cfg->startWindow);
      CHECK(cfg->trayOnly);
    }
    {
      const auto cfg = parseAppletArgs(std::span<const char* const>{});
      CHECK(cfg.has_value());
      CHECK(cfg->bluezBus == BusMode::System);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--bus", "invalid"};
      const auto cfg = parseAppletArgs(args);
      CHECK(!cfg.has_value());
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--bus=bogus"};
      const auto cfg = parseAppletArgs(args);
      CHECK(!cfg.has_value());
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--applet"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->appletMode);
      CHECK(cfg->trayOnly);
      CHECK(!cfg->startWindow);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--applet", "--window"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->appletMode);
      CHECK(cfg->startWindow);
      CHECK(!cfg->trayOnly);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--window", "--applet"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->appletMode);
      CHECK(cfg->startWindow);
      CHECK(!cfg->trayOnly);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--applet", "--tray-only"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->appletMode);
      CHECK(cfg->trayOnly);
      CHECK(!cfg->startWindow);
      CHECK(!cfg->iconStyleOverride.has_value());
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--monochrome-icon"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->iconStyleOverride == TrayIconStyle::Monochrome);
    }
    {
      const std::array<const char*, 3> args{"bsdbluez-applet", "--icon-style", "monochrome-light"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->iconStyleOverride == TrayIconStyle::MonochromeLight);
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--icon-style=color"};
      const auto cfg = parseAppletArgs(args);
      CHECK(cfg.has_value());
      CHECK(cfg->iconStyleOverride == TrayIconStyle::Color);
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--icon-style=invalid"};
      const auto cfg = parseAppletArgs(args);
      CHECK(!cfg.has_value());
      CHECK(cfg.error().message.contains("invalid --icon-style"));
    }
    {
      const std::array<const char*, 2> args{"bsdbluez-applet", "--unknown-flag"};
      const auto cfg = parseAppletArgs(args);
      CHECK(!cfg.has_value());
    }
  }

  void testValidationAndFormatting() {
    CHECK(isValidObjectPath("/org/bluez/hci0"));
    CHECK(isValidObjectPath("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"));
    CHECK(!isValidObjectPath(""));
    CHECK(!isValidObjectPath("/"));
    CHECK(!isValidObjectPath("/org/bluez/"));
    CHECK(!isValidObjectPath("org/bluez/hci0"));
    CHECK(!isValidObjectPath("/org//bluez"));
    CHECK(!isValidObjectPath("/org/bluez/hci-0"));
    CHECK(!isValidObjectPath(std::string(260U, 'a').insert(0, "/")));

    CHECK(sanitizeDisplayText("  AirPods\n\t\x7F Pro  ") == "AirPods Pro");
    CHECK(sanitizeDisplayText("Bad\xE2\x80\xAE\xE2\x80\x8E\xE2\x81\xA6Name") == "BadName");
    // Stray UTF-8 continuation bytes, overlong UTF-8, surrogate UTF-8, C1 controls, and mid-string truncation.
    CHECK(
        sanitizeDisplayText(
            "A\x80\xBF\xC0\xAF\xED\xA0\x80\xF5\x80\x80\x80\xC2\x80\xC2\x9F"
            "B"
        )
        == "AB"
    );
    CHECK(sanitizeDisplayText("ok\xC3z") == "okz");
    const std::string utf8Multi = "Cafe\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xA7";
    CHECK(sanitizeDisplayText(utf8Multi, 5U) == "Cafe");
    CHECK(sanitizeDisplayText(utf8Multi, 7U) == "Cafe\xC3\xA9");
    CHECK(sanitizeDisplayText(utf8Multi, 10U) == "Cafe\xC3\xA9\xE2\x82\xAC");
    CHECK(sanitizeDisplayText(utf8Multi, 12U) == "Cafe\xC3\xA9\xE2\x82\xAC");

    DeviceSnapshot d{};
    CHECK(displayNameForDevice(d) == "Unknown Device");
    d.address = "AA:BB:CC:DD:EE:FF";
    CHECK(displayNameForDevice(d) == "AA:BB:CC:DD:EE:FF");
    d.name = "Raw\nName";
    CHECK(displayNameForDevice(d) == "RawName");
    d.alias = "  Nice Alias  ";
    CHECK(displayNameForDevice(d) == "Nice Alias");

    CHECK(formatRssiLabel(std::nullopt).empty());
    CHECK(formatRssiLabel(static_cast<std::int16_t>(-45)) == "-45 dBm");
    CHECK(formatBatteryLabel(std::nullopt).empty());
    CHECK(formatBatteryLabel(static_cast<std::uint8_t>(85)) == "85%");
    CHECK(formatBatteryLabel(static_cast<std::uint8_t>(150)) == "100%");

    CHECK(iconNameForDevice("custom-icon", 0U) == "custom-icon");
    CHECK(iconNameForDevice("", 0x01U << 8U) == "computer");
    CHECK(iconNameForDevice("", 0x02U << 8U) == "phone");
    CHECK(iconNameForDevice("", (0x04U << 8U) | (0x05U << 2U)) == "audio-speakers");
    CHECK(iconNameForDevice("", (0x04U << 8U) | (0x04U << 2U)) == "audio-headphones");
    CHECK(iconNameForDevice("", (0x05U << 8U) | (0x10U << 2U)) == "input-keyboard");
    CHECK(iconNameForDevice("", (0x05U << 8U) | (0x20U << 2U)) == "input-mouse");
    CHECK(iconNameForDevice("", (0x05U << 8U) | (0x01U << 2U)) == "input-gaming");
    CHECK(iconNameForDevice("", 0x1FU << 8U) == "bluetooth");
    CHECK(iconNameForDevice("", 0U, 0x03C1U) == "input-keyboard");
    CHECK(iconNameForDevice("", 0U, 0x03C2U) == "input-mouse");
    CHECK(iconNameForDevice("", 0U, 0x03C4U) == "input-gaming");
    CHECK(iconNameForDevice("", 0U, 0x03C9U) == "input-tablet");
    CHECK(iconNameForDevice("", 0U, 0x03C0U) == "input-keyboard");
    CHECK(iconNameForDevice("", 0U, 0x0040U) == "phone");
    CHECK(iconNameForDevice("", 0U, 0x0080U) == "computer");
    CHECK(iconNameForDevice("", 0U, 0x0841U) == "audio-headphones");
    CHECK(iconNameForDevice("", 0U, static_cast<std::uint16_t>(0x25U << 6U)) == "audio-headphones");
    CHECK(iconNameForDevice("", 0U, 0U, {"00001812-0000-1000-8000-00805f9b34fb"}) == "input-keyboard");
    CHECK(iconNameForDevice("", 0U, 0U, {"0000110b-0000-1000-8000-00805f9b34fb"}) == "audio-headphones");

    CHECK(audioProfileLabel("a2dp_sink") == "Headphones (A2DP)");
    CHECK(audioProfileLabel("hfp_hf") == "Handsfree (HFP)");
    CHECK(audioProfileLabel("off") == "Off");
    CHECK(audioProfileLabel("custom") == "custom");

    CHECK(audioCodecLabel("aac", "high") == "AAC (High)");
    CHECK(audioCodecLabel("aac", "medium") == "AAC (Medium)");
    CHECK(audioCodecLabel("aac", "low") == "AAC (Low)");
    CHECK(audioCodecLabel("sbc", "high") == "SBC (High)");
    CHECK(audioCodecLabel("sbc", "medium") == "SBC (Medium)");
    CHECK(audioCodecLabel("sbc", "low") == "SBC (Low)");
    CHECK(audioCodecLabel("msbc") == "mSBC (16 kHz)");
    CHECK(audioCodecLabel("cvsd") == "CVSD (8 kHz)");
    CHECK(audioCodecLabel("opus") == "opus");

    DeviceSnapshot audioCapDev;
    CHECK(!isAudioCapableDevice(audioCapDev));
    audioCapDev.uuids = {"0000110e-0000-1000-8000-00805f9b34fb"};
    CHECK(isAudioCapableDevice(audioCapDev));
    audioCapDev.uuids = {"0000110d-0000-1000-8000-00805f9b34fb"};
    CHECK(isAudioCapableDevice(audioCapDev));
    audioCapDev.uuids = {"00001108-0000-1000-8000-00805f9b34fb"};
    CHECK(isAudioCapableDevice(audioCapDev));
    audioCapDev.uuids.clear();
    audioCapDev.availableAudioProfiles = {"a2dp_sink"};
    CHECK(isAudioCapableDevice(audioCapDev));

    CHECK(trayIconName(TrayVisualState::Unavailable) == "bluetooth-offline");
    CHECK(trayIconName(TrayVisualState::Disabled) == "bluetooth-disabled");
    CHECK(trayIconName(TrayVisualState::Ready) == "bluetooth-active");
    CHECK(trayIconName(TrayVisualState::Discovering) == "bluetooth-active");
    CHECK(trayIconName(TrayVisualState::Connected) == "bluetooth-active");

    CHECK(parseTrayIconStyle("auto") == TrayIconStyle::Auto);
    CHECK(parseTrayIconStyle("MONO") == TrayIconStyle::Monochrome);
    CHECK(parseTrayIconStyle("monochrome-light") == TrayIconStyle::MonochromeLight);
    CHECK(parseTrayIconStyle("DARK") == TrayIconStyle::MonochromeDark);
    CHECK(parseTrayIconStyle("Color") == TrayIconStyle::Color);
    CHECK(!parseTrayIconStyle("bogus").has_value());

    CHECK(trayIconStyleId(TrayIconStyle::Auto) == "auto");
    CHECK(trayIconStyleId(TrayIconStyle::Monochrome) == "monochrome");
    CHECK(trayIconStyleId(TrayIconStyle::MonochromeLight) == "monochrome-light");
    CHECK(trayIconStyleId(TrayIconStyle::MonochromeDark) == "monochrome-dark");
    CHECK(trayIconStyleId(TrayIconStyle::Color) == "color");
    CHECK(trayIconStyleId(static_cast<TrayIconStyle>(99)) == "auto");

    CHECK(trayIconStyleLabel(TrayIconStyle::Auto) == "Auto (Desktop)");
    CHECK(trayIconStyleLabel(TrayIconStyle::Monochrome) == "Monochrome (Auto)");
    CHECK(trayIconStyleLabel(TrayIconStyle::MonochromeLight) == "Monochrome (Light)");
    CHECK(trayIconStyleLabel(TrayIconStyle::MonochromeDark) == "Monochrome (Dark)");
    CHECK(trayIconStyleLabel(TrayIconStyle::Color) == "Color");
    CHECK(trayIconStyleLabel(static_cast<TrayIconStyle>(99)) == "Auto (Desktop)");

    for (const TrayVisualState st : {
             TrayVisualState::Unavailable,
             TrayVisualState::Disabled,
             TrayVisualState::Ready,
             TrayVisualState::Discovering,
             TrayVisualState::Connected,
             static_cast<TrayVisualState>(99),
         }) {
      const auto cands = traySymbolicIconCandidates(st);
      CHECK(!cands.empty());
      for (const auto cand : cands) {
        CHECK(cand.contains("symbolic"));
      }
    }

    CHECK(trayStatusString(TrayVisualState::Unavailable) == "Passive");
    CHECK(trayStatusString(TrayVisualState::Disabled) == "Passive");
    CHECK(trayStatusString(TrayVisualState::Ready) == "Active");
    CHECK(trayStatusString(TrayVisualState::Discovering) == "Active");
    CHECK(trayStatusString(TrayVisualState::Connected) == "Active");
  }

  void testStateModelAndStableMenu() {
    AppletStateModel model;
    CHECK(!model.daemonAvailable());
    CHECK(model.visualState() == TrayVisualState::Unavailable);
    CHECK(model.tooltipTitle() == "Bluetooth Unavailable");
    CHECK(model.tooltipBody().contains("offline"));
    CHECK(!model.activeAdapter().has_value());

    model.setDaemonAvailable(true);
    CHECK(model.daemonAvailable());
    CHECK(model.visualState() == TrayVisualState::Unavailable);
    CHECK(model.tooltipBody() == "No Bluetooth adapter detected");

    // Repeated call with same availability must be no-op.
    const auto revBefore = model.menuRevision();
    model.setDaemonAvailable(true);
    CHECK(model.menuRevision() == revBefore);

    AdapterSnapshot hci1{
        .path = "/org/bluez/hci1",
        .address = "11:22:33:44:55:66",
        .alias = "hci1",
        .powered = false,
    };
    AdapterSnapshot hci10{
        .path = "/org/bluez/hci10",
        .address = "AA:BB:CC:DD:EE:00",
        .alias = "hci10",
        .powered = true,
    };
    model.setAdapters({hci10, hci1});
    // Set identical adapters -> no-op
    const auto revAdapters = model.menuRevision();
    model.setAdapters({hci1, hci10});
    CHECK(model.menuRevision() == revAdapters);
    CHECK(model.adapters().size() == 2U);
    CHECK(model.activeAdapter()->path == "/org/bluez/hci1");
    CHECK(model.visualState() == TrayVisualState::Disabled);
    CHECK(model.tooltipTitle() == "Bluetooth Off");
    CHECK(model.tooltipBody().contains("powered off"));

    DeviceSnapshot devHci10{
        .path = "/org/bluez/hci10/dev_6C_12_70_1E_F8_90",
        .adapterPath = "",
        .address = "6C:12:70:1E:F8:90",
        .alias = "AirPods Pro 2",
        .paired = true,
        .connected = true,
        .batteryPct = static_cast<std::uint8_t>(92),
    };
    DeviceSnapshot devHci1{
        .path = "/org/bluez/hci1/dev_00_11_22_33_44_55",
        .adapterPath = "/org/bluez/hci1",
        .address = "00:11:22:33:44:55",
        .name = "Keychron",
        .paired = true,
        .connected = false,
    };
    model.setDevices({devHci10, devHci1});
    model.setDevices({devHci10, devHci1}); // idempotent no-op
    model.selectAdapter("/org/bluez/hci10");
    CHECK(model.activeAdapter()->path == "/org/bluez/hci10");
    model.selectAdapter("/org/bluez/hci10"); // idempotent no-op
    // Exercise equality & rank comparisons with unnamed device and >12 available devices
    DeviceSnapshot unnamed{};
    unnamed.path = "/org/bluez/hci1/dev_ZZ";
    CHECK(deviceCategoryRank(unnamed) == 3);
    CHECK(deviceCategoryRank(devHci10) == 0);
    CHECK(unnamed == unnamed);
    CHECK(hci1 == hci1);

    // Prefix bug regression: removing hci1 MUST NOT remove hci10's device!
    model.removeAdapter("/org/bluez/hci1");
    model.removeAdapter("/org/bluez/hci1"); // missing -> no-op
    CHECK(model.adapters().size() == 1U);
    CHECK(model.allDevices().size() == 1U);
    CHECK(model.allDevices().front().path == devHci10.path);
    CHECK(model.activeAdapter()->path == "/org/bluez/hci10");
    CHECK(model.visualState() == TrayVisualState::Connected);
    CHECK(model.tooltipTitle() == "Bluetooth Connected (1)");
    CHECK(model.tooltipBody().contains("AirPods Pro 2 (92%)"));

    // Test upsertAdapter adding a new adapter & updating an existing one cleanly
    AdapterSnapshot hci2{.path = "/org/bluez/hci2", .address = "BB:CC:DD:EE:FF:00", .powered = true};
    model.upsertAdapter(hci2);
    model.upsertAdapter(hci2); // idempotent no-op
    CHECK(model.adapters().size() == 2U);
    model.removeAdapter("/org/bluez/hci2");

    // Record stable menu IDs for AirPods actions before adding more devices.
    std::int32_t airpodsDiscId = -1;
    std::int32_t airpodsForgetId = -1;
    for (const auto& child : model.menuTree().children) {
      if (child.label.contains("AirPods")) {
        for (const auto& sub : child.children) {
          if (sub.actionKind == MenuActionKind::DisconnectDevice) {
            airpodsDiscId = sub.id;
          } else if (sub.actionKind == MenuActionKind::ForgetDevice) {
            airpodsForgetId = sub.id;
          }
        }
      }
    }
    CHECK(airpodsDiscId >= 100);
    CHECK(airpodsForgetId >= 100);

    // Upsert new available & paired devices and verify stable IDs do not shift.
    DeviceSnapshot newDev{
        .path = "/org/bluez/hci10/dev_22_33_44_55_66_77",
        .adapterPath = "/org/bluez/hci10",
        .address = "22:33:44:55:66:77",
        .alias = "Alpha Headset",
        .paired = true,
        .connected = false,
    };
    DeviceSnapshot scanDev{
        .path = "/org/bluez/hci10/dev_33_44_55_66_77_88",
        .adapterPath = "/org/bluez/hci10",
        .address = "33:44:55:66:77:88",
        .name = "Nearby Speaker",
        .paired = false,
        .connected = false,
        .rssi = static_cast<std::int16_t>(-60),
    };
    model.upsertDevice(newDev);
    model.upsertDevice(scanDev);
    CHECK(model.findDevice(scanDev.path).has_value());
    CHECK(!model.findDevice("/org/bluez/missing").has_value());

    const auto actDisc = model.resolveMenuAction(airpodsDiscId);
    const auto actForget = model.resolveMenuAction(airpodsForgetId);
    CHECK(actDisc.has_value());
    CHECK(actDisc->kind == MenuActionKind::DisconnectDevice);
    CHECK(actDisc->targetPath == devHci10.path);
    CHECK(actForget.has_value());
    CHECK(actForget->kind == MenuActionKind::ForgetDevice);
    CHECK(actForget->targetPath == devHci10.path);
    CHECK(!model.resolveMenuAction(-99).has_value());

    // RSSI-only update changes device, triggers filter test, and keeps stable IDs.
    scanDev.rssi = static_cast<std::int16_t>(-58);
    model.upsertDevice(scanDev);
    const auto filtered = filterDevices(model.allDevices(), "alpha", true);
    CHECK(filtered.size() == 1U);
    CHECK(filtered.front().path == newDev.path);
    CHECK(filterDevices(model.allDevices(), "77:88", false).size() == 1U);

    // Disconnect AirPods & enable Discovery -> Ready -> Discovering transitions.
    devHci10.connected = false;
    model.upsertDevice(devHci10);
    CHECK(model.visualState() == TrayVisualState::Ready);
    CHECK(model.tooltipTitle() == "Bluetooth On");
    CHECK(model.tooltipBody() == "No connected devices");

    hci10.discovering = true;
    model.upsertAdapter(hci10);
    CHECK(model.visualState() == TrayVisualState::Discovering);
    CHECK(model.tooltipTitle() == "Bluetooth Scanning...");
    CHECK(model.tooltipBody().contains("Scanning"));

    // Power off adapter -> paired device menu row stays enabled so Forget Device works while off.
    hci10.powered = false;
    hci10.discovering = false;
    model.upsertAdapter(hci10);
    bool foundPairedSubmenu = false;
    for (const auto& child : model.menuTree().children) {
      if (child.label.contains("AirPods Pro 2 [Paired]")) {
        foundPairedSubmenu = true;
        CHECK(child.enabled);
        CHECK(child.children.size() == 2U);
        CHECK(!child.children[0].enabled); // Connect disabled when powered off
        CHECK(child.children[1].enabled);  // Forget enabled even when powered off
      }
    }
    CHECK(foundPairedSubmenu);

    // Powered-off adapter with empty alias (and sanitized control-only alias) falls back to address.
    AdapterSnapshot offEmptyAlias{
        .path = "/org/bluez/hci3",
        .address = "CC:DD:EE:FF:00:11",
        .alias = "",
        .powered = false,
    };
    model.upsertAdapter(offEmptyAlias);
    model.selectAdapter("/org/bluez/hci3");
    CHECK(model.tooltipBody() == "CC:DD:EE:FF:00:11 is powered off");
    CHECK(model.menuTree().children[0].label == "Adapter: CC:DD:EE:FF:00:11");
    offEmptyAlias.alias = "  \nMy\tAdapter  ";
    model.upsertAdapter(offEmptyAlias);
    CHECK(model.tooltipBody() == "MyAdapter is powered off");
    CHECK(model.menuTree().children[0].label == "Adapter: MyAdapter");
    model.removeAdapter("/org/bluez/hci3");
    model.selectAdapter("/org/bluez/hci10");

    model.selectAdapter("/org/bluez/missing");
    model.removeDevice("/org/bluez/missing");
    model.removeDevice(scanDev.path);
    model.setStatusBanner("Banner ok", false);
    CHECK(model.statusMessage() == "Banner ok");
    CHECK(!model.statusIsError());
    model.setStatusBanner("Banner ok", false);
    model.setStatusBanner("Error notice", true);
    CHECK(model.statusIsError());

    model.setDaemonAvailable(false);
    CHECK(!model.daemonAvailable());
    CHECK(model.allDevices().empty());

    // Audio Profile & Audio Codec radio submenus in menuTree()
    model.setDaemonAvailable(true);
    model.upsertAdapter(
        AdapterSnapshot{
            .path = "/org/bluez/hci0",
            .address = "B0:60:88:AE:1B:C1",
            .name = "flowx13",
            .alias = "flowx13",
            .powered = true,
        }
    );
    DeviceSnapshot audioDev{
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
    };
    model.upsertDevice(audioDev);

    const MenuNode* devRow = nullptr;
    for (const auto& ch : model.menuTree().children) {
      if (ch.label == "AirPods Pro 2") {
        devRow = &ch;
        break;
      }
    }
    CHECK(devRow != nullptr);
    CHECK(devRow->children.size() == 5U);
    const MenuNode& profMenu = devRow->children[0];
    const MenuNode& codecMenu = devRow->children[1];
    CHECK(profMenu.label == "Audio Profile");
    CHECK(profMenu.children.size() == 3U);
    CHECK(profMenu.children[0].label == "Headphones (A2DP)");
    CHECK(profMenu.children[0].toggleType == "radio");
    CHECK(profMenu.children[0].toggleState == 1);
    CHECK(profMenu.children[1].label == "Handsfree (HFP)");
    CHECK(profMenu.children[1].toggleState == 0);
    CHECK(profMenu.children[2].label == "Off");
    CHECK(codecMenu.label == "Audio Codec");
    CHECK(codecMenu.enabled);
    CHECK(codecMenu.children.size() == 6U);
    CHECK(codecMenu.children[0].label == "AAC (High)");
    CHECK(codecMenu.children[0].toggleType == "radio");
    CHECK(codecMenu.children[0].toggleState == 1);

    const auto actProf = model.resolveMenuAction(profMenu.children[1].id);
    CHECK(actProf.has_value());
    CHECK(actProf->kind == MenuActionKind::SetAudioProfile);
    CHECK(actProf->targetPath == audioDev.path);
    CHECK(actProf->actionArg == "hfp_hf");

    const auto actCodec = model.resolveMenuAction(codecMenu.children[3].id);
    CHECK(actCodec.has_value());
    CHECK(actCodec->kind == MenuActionKind::SetAudioCodec);
    CHECK(actCodec->actionArg == "sbc:high");

    // Switch to off -> Audio Codec submenu disabled
    audioDev.activeAudioProfile = "off";
    audioDev.availableAudioCodecs.clear();
    audioDev.activeAudioCodec.clear();
    audioDev.audioDspDevice.clear();
    audioDev.audioSampleRate = 0U;
    audioDev.audioChannels = 0U;
    model.upsertDevice(audioDev);
    const MenuNode* devRowOff = nullptr;
    for (const auto& ch : model.menuTree().children) {
      if (ch.label == "AirPods Pro 2") {
        devRowOff = &ch;
        break;
      }
    }
    CHECK(devRowOff != nullptr);
    CHECK(devRowOff->children[0].children[2].toggleState == 1);
    CHECK(!devRowOff->children[1].enabled);

    // Named generic devices sort ahead of unnamed raw-MAC BLE advertisements in availableDevices.
    AppletStateModel sortModel;
    sortModel.setAdapters({hci10});
    DeviceSnapshot rawMacDev{
        .path = "/org/bluez/hci10/dev_40_28_45_AD_69_1B",
        .adapterPath = "/org/bluez/hci10",
        .address = "40:28:45:AD:69:1B",
        .name = "40:28:45:AD:69:1B",
        .alias = "40:28:45:AD:69:1B",
    };
    DeviceSnapshot rawMacLowerDev{
        .path = "/org/bluez/hci10/dev_AA_BB_CC_DD_EE_01",
        .adapterPath = "/org/bluez/hci10",
        .address = "AA:BB:CC:DD:EE:01",
        .name = "aa:bb:cc:dd:ee:01",
        .alias = "aa:bb:cc:dd:ee:01",
    };
    DeviceSnapshot namedDev{
        .path = "/org/bluez/hci10/dev_D4_36_14_C8_66_2C",
        .adapterPath = "/org/bluez/hci10",
        .address = "D4:36:14:C8:66:2C",
        .name = "Logi M650",
        .alias = "Logi M650",
    };
    DeviceSnapshot pairedRawDev{
        .path = "/org/bluez/hci10/dev_11_22_33_44_55_99",
        .adapterPath = "/org/bluez/hci10",
        .address = "11:22:33:44:55:99",
        .name = "11:22:33:44:55:99",
        .alias = "11:22:33:44:55:99",
        .paired = true,
    };
    CHECK(deviceCategoryRank(pairedRawDev) == 1);
    CHECK(deviceCategoryRank(namedDev) == 2);
    CHECK(deviceCategoryRank(rawMacDev) == 3);
    CHECK(deviceCategoryRank(rawMacLowerDev) == 3);
    sortModel.setDevices({rawMacDev, rawMacLowerDev, namedDev, pairedRawDev});
    const auto availSorted = sortModel.availableDevices();
    CHECK(availSorted.size() == 4U);
    CHECK(availSorted[0].path == pairedRawDev.path);
    CHECK(availSorted[1].path == namedDev.path);
    CHECK(availSorted[2].path == rawMacDev.path);
    CHECK(availSorted[3].path == rawMacLowerDev.path);
  }

  void testAppendOrderAndTrayStyleMenu() {
    AdapterSnapshot hci10{
        .path = "/org/bluez/hci10",
        .address = "AA:BB:CC:DD:EE:00",
        .alias = "hci10",
        .powered = true,
    };
    AppletStateModel sortModel;
    sortModel.setDaemonAvailable(true);
    sortModel.setAdapters({hci10});
    DeviceSnapshot rawMacDev{
        .path = "/org/bluez/hci10/dev_40_28_45_AD_69_1B",
        .adapterPath = "/org/bluez/hci10",
        .address = "40:28:45:AD:69:1B",
        .name = "40:28:45:AD:69:1B",
        .alias = "40:28:45:AD:69:1B",
    };
    DeviceSnapshot rawMacLowerDev{
        .path = "/org/bluez/hci10/dev_AA_BB_CC_DD_EE_01",
        .adapterPath = "/org/bluez/hci10",
        .address = "AA:BB:CC:DD:EE:01",
        .name = "aa:bb:cc:dd:ee:01",
        .alias = "aa:bb:cc:dd:ee:01",
    };
    DeviceSnapshot namedDev{
        .path = "/org/bluez/hci10/dev_D4_36_14_C8_66_2C",
        .adapterPath = "/org/bluez/hci10",
        .address = "D4:36:14:C8:66:2C",
        .name = "Logi M650",
        .alias = "Logi M650",
    };
    DeviceSnapshot pairedRawDev{
        .path = "/org/bluez/hci10/dev_11_22_33_44_55_99",
        .adapterPath = "/org/bluez/hci10",
        .address = "11:22:33:44:55:99",
        .name = "11:22:33:44:55:99",
        .alias = "11:22:33:44:55:99",
        .paired = true,
    };
    sortModel.setDevices({rawMacDev, rawMacLowerDev, namedDev, pairedRawDev});

    // Requirement 2: newly discovered devices via upsertDevice or refreshAll setDevices
    // must always append to the bottom without reordering existing items.
    DeviceSnapshot lateAlphaNamed{
        .path = "/org/bluez/hci10/dev_00_11_22_33_44_00",
        .adapterPath = "/org/bluez/hci10",
        .address = "00:11:22:33:44:00",
        .name = "AAA First Alphabetically",
        .alias = "AAA First Alphabetically",
    };
    sortModel.upsertDevice(lateAlphaNamed);
    // Updating existing device properties in place must also keep order fixed.
    rawMacDev.name = "000 Renamed Mid-Scan";
    rawMacDev.alias = "000 Renamed Mid-Scan";
    sortModel.upsertDevice(rawMacDev);

    const auto afterUpserts = sortModel.availableDevices();
    CHECK(afterUpserts.size() == 5U);
    CHECK(afterUpserts[0].path == pairedRawDev.path);
    CHECK(afterUpserts[1].path == namedDev.path);
    CHECK(afterUpserts[2].path == rawMacDev.path);
    CHECK(afterUpserts[3].path == rawMacLowerDev.path);
    CHECK(afterUpserts[4].path == lateAlphaNamed.path);

    // Subsequent full snapshot refreshAll appends unseen devices at the bottom without re-sorting existing rows.
    DeviceSnapshot secondLateDev{
        .path = "/org/bluez/hci10/dev_00_11_22_33_44_01",
        .adapterPath = "/org/bluez/hci10",
        .address = "00:11:22:33:44:01",
        .name = "BBB Second Late",
        .alias = "BBB Second Late",
    };
    sortModel.setDevices({secondLateDev, lateAlphaNamed, rawMacLowerDev, namedDev, pairedRawDev, rawMacDev});
    const auto afterRefresh = sortModel.availableDevices();
    CHECK(afterRefresh.size() == 6U);
    CHECK(afterRefresh[0].path == pairedRawDev.path);
    CHECK(afterRefresh[1].path == namedDev.path);
    CHECK(afterRefresh[2].path == rawMacDev.path);
    CHECK(afterRefresh[3].path == rawMacLowerDev.path);
    CHECK(afterRefresh[4].path == lateAlphaNamed.path);
    CHECK(afterRefresh[5].path == secondLateDev.path);

    // Tray icon style radio menu submenu & resolveMenuAction.
    sortModel.setTrayIconStyle(TrayIconStyle::MonochromeLight);
    CHECK(sortModel.trayIconStyle() == TrayIconStyle::MonochromeLight);
    const MenuNode* styleMenu = nullptr;
    for (const auto& ch : sortModel.menuTree().children) {
      if (ch.label == "Tray Icon Style") {
        styleMenu = &ch;
        break;
      }
    }
    CHECK(styleMenu != nullptr);
    CHECK(styleMenu->children.size() == 5U);
    CHECK(styleMenu->children[2].toggleType == "radio");
    CHECK(styleMenu->children[2].toggleState == 1);
    const auto resolvedStyleAct = sortModel.resolveMenuAction(styleMenu->children[1].id);
    CHECK(resolvedStyleAct.has_value());
    CHECK(resolvedStyleAct->kind == MenuActionKind::SetTrayIconStyle);
    CHECK(resolvedStyleAct->actionArg == "monochrome");
  }

} // namespace

int main() {
  testCliParsing();
  testValidationAndFormatting();
  testStateModelAndStableMenu();
  testAppendOrderAndTrayStyleMenu();
  (void)std::printf("test_applet_model: ALL PASSED\n");
  return 0;
}

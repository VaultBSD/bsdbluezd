/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

export module bsdbluez.applet.types;

namespace bsdbluez::applet {

  /// @brief High-level Bluetooth visual state reflected in tray icon and tooltips.
  export enum class TrayVisualState : std::uint8_t {
    Unavailable = 0, ///< org.bluez daemon is offline or has no adapters.
    Disabled,        ///< Active adapter exists but Powered == false.
    Ready,           ///< Adapter is powered on with no active connections.
    Discovering,     ///< Adapter is actively scanning for nearby devices.
    Connected,       ///< One or more Bluetooth devices are currently connected.
  };

  /// @brief System tray icon rendering style preference.
  export enum class TrayIconStyle : std::uint8_t {
    Auto = 0,        ///< Follow desktop environment symbolic tray icons with theme-aware monochrome fallback.
    Monochrome,      ///< Force built-in monochrome tray icon contrasted automatically for dark/light desktop theme.
    MonochromeLight, ///< Force light monochrome tray icon (suited for dark panels).
    MonochromeDark,  ///< Force dark monochrome tray icon (suited for light panels).
    Color,           ///< Classic colored Bluetooth tray icon with colored status indicator.
  };

  /// @brief Outbound BlueZ org.bluez.Agent1 pairing interaction variant.
  export enum class PairingKind : std::uint8_t {
    PinCode = 0,      ///< Legacy PIN entry requested by user.
    Passkey,          ///< Numeric 6-digit passkey entry requested by user.
    DisplayPinCode,   ///< Display-only PIN dialog while pairing.
    DisplayPasskey,   ///< Display-only 6-digit SSP passkey with entered count.
    Confirmation,     ///< Confirm SSP 6-digit numeric comparison.
    Authorization,    ///< Authorize incoming pairing request.
    AuthorizeService, ///< Authorize specific Bluetooth service UUID.
  };

  /// @brief Logical action triggered by a com.canonical.dbusmenu item activation.
  export enum class MenuActionKind : std::uint8_t {
    None = 0,           ///< Non-interactive header or separator item.
    TogglePower,        ///< Power on or off the active Bluetooth adapter.
    ToggleDiscoverable, ///< Toggle adapter discoverability.
    ToggleScan,         ///< Start or stop Bluetooth device discovery.
    ConnectDevice,      ///< Connect (or pair + connect) the targeted device path.
    DisconnectDevice,   ///< Disconnect the targeted connected device path.
    ForgetDevice,       ///< Remove/unpair the targeted device from the adapter.
    SetAudioProfile,    ///< Switch active Bluetooth audio profile (a2dp_sink, hfp_hf, off).
    SetAudioCodec,      ///< Switch active Bluetooth audio codec and quality.
    SetTrayIconStyle,   ///< Switch system tray icon rendering style preference.
    OpenWindow,         ///< Show and raise the Bluetooth Manager window.
    Quit,               ///< Gracefully exit the tray applet process.
  };

  /// @brief D-Bus bus connection mode for talking to org.bluez.
  export enum class BusMode : std::uint8_t {
    System = 0, ///< Connect to the standard system bus (default for bsdbluezd/BlueZ).
    Session,    ///< Connect to the session bus (testing & private bus mode).
  };

  /// @brief Snapshot of an org.bluez.Adapter1 object's observable properties.
  export struct AdapterSnapshot {
    std::string path;          ///< D-Bus object path (e.g. "/org/bluez/hci0").
    std::string address;       ///< BD_ADDR string ("AA:BB:CC:DD:EE:FF").
    std::string name;          ///< Host controller name.
    std::string alias;         ///< User-visible adapter alias.
    bool powered = false;      ///< Whether controller power is enabled.
    bool discoverable = false; ///< Whether inquiry scan is enabled.
    bool pairable = false;     ///< Whether pairing is accepted.
    bool discovering = false;  ///< Whether active inquiry discovery is running.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const AdapterSnapshot&) const = default;
  };

  /// @brief Snapshot of an org.bluez.Device1 (+ optional Battery1) object.
  export struct DeviceSnapshot {
    std::string path;                                ///< D-Bus object path ("/org/bluez/hci0/dev_...").
    std::string adapterPath;                         ///< Owning adapter D-Bus path.
    std::string address;                             ///< Remote Bluetooth address.
    std::string addressType;                         ///< Remote Bluetooth address type ("public" or "random").
    std::string name;                                ///< Advertised remote name.
    std::string alias;                               ///< Display alias falling back to name/address.
    std::string icon;                                ///< Freedesktop/BlueZ icon name hint.
    std::uint32_t deviceClass = 0U;                  ///< 24-bit Class of Device bitfield.
    std::uint16_t appearance = 0U;                   ///< 16-bit GAP Appearance value.
    bool paired = false;                             ///< Link key / LTK bonded with adapter.
    bool bonded = false;                             ///< Persistent bond flag.
    bool trusted = false;                            ///< Auto-connect / incoming connection trust.
    bool blocked = false;                            ///< Blocked status.
    bool connected = false;                          ///< Active ACL/profile connection status.
    bool legacyPairing = false;                      ///< Legacy PIN pairing flag.
    std::optional<std::int16_t> rssi;                ///< Last observed RSSI in dBm.
    std::optional<std::uint8_t> batteryPct;          ///< Battery1 Percentage (0..100).
    std::vector<std::string> uuids;                  ///< Advertised/resolved service UUIDs.
    std::vector<std::string> availableAudioProfiles; ///< Available org.vaultbsd.bsdbluezd.Audio1 profiles.
    std::string activeAudioProfile;                  ///< Active profile ("a2dp_sink", "hfp_hf", "off", or "").
    std::vector<std::string> availableAudioCodecs;   ///< Available codecs for active profile.
    std::string activeAudioCodec;                    ///< Active codec ("aac", "sbc", "msbc", "cvsd", or "").
    std::string audioQuality;                        ///< Quality preset ("high", "medium", "low", or "").
    std::string audioDspDevice;         ///< Active DSP device ("/dev/dsp.bta2dp", "/dev/dsp.bthfp", or "").
    std::uint32_t audioSampleRate = 0U; ///< Active sample rate in Hz.
    std::uint8_t audioChannels = 0U;    ///< Active channel count (2, 1, or 0).

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const DeviceSnapshot&) const = default;
  };

  /// @brief Pending Agent1 confirmation or secret entry prompt.
  export struct PairingPrompt {
    PairingKind kind = PairingKind::Confirmation; ///< Requested interaction kind.
    std::string devicePath;                       ///< Target device D-Bus path.
    std::string deviceLabel;                      ///< Human-readable device label.
    std::string passkeyText;                      ///< Pre-formatted PIN or 6-digit passkey.
    std::string serviceUuid;                      ///< UUID string for AuthorizeService.
    std::uint16_t entered = 0U;                   ///< Entered keypresses for DisplayPasskey.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const PairingPrompt&) const = default;
  };

  /// @brief Pure-data representation of one node in a com.canonical.dbusmenu tree.
  export struct MenuNode {
    std::int32_t id = 0;                              ///< Unique positive ID (0 = root).
    std::string label;                                ///< Localized/plain menu text.
    std::string iconName;                             ///< Optional freedesktop icon name.
    std::string type = "standard";                    ///< "standard" or "separator".
    bool enabled = true;                              ///< Whether entry accepts activation.
    bool visible = true;                              ///< Visibility hint.
    std::string toggleType;                           ///< "", "checkmark", or "radio".
    std::int32_t toggleState = -1;                    ///< -1 unset, 0 off, 1 on.
    std::string childrenDisplay;                      ///< "submenu" when children exist.
    MenuActionKind actionKind = MenuActionKind::None; ///< Associated action on click.
    std::string targetPath;                           ///< Target adapter or device path.
    std::string actionArg;                            ///< Optional action argument (e.g. profile or codec:quality).
    std::vector<MenuNode> children;                   ///< Ordered child items.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const MenuNode&) const = default;
  };

  /// @brief Parsed CLI configuration for the tray applet.
  export struct AppletConfig {
    BusMode bluezBus = BusMode::System;             ///< Bus where org.bluez lives.
    bool startWindow = false;                       ///< Open manager window immediately on launch.
    bool trayOnly = false;                          ///< Start minimized to tray without initial window.
    bool appletMode = false;                        ///< Run in persistent tray applet mode (Quit button hides to tray).
    bool showHelp = false;                          ///< Print help text and exit cleanly.
    bool showVersion = false;                       ///< Print version string and exit cleanly.
    std::optional<TrayIconStyle> iconStyleOverride; ///< Optional CLI override for tray icon style.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const AppletConfig&) const = default;
  };

  /// @brief Structured error for synchronous argument validation or UI reporting.
  export struct AppletError {
    std::string message; ///< Human-readable explanation.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const AppletError&) const = default;
  };

  /// @brief Return CLI usage help text generated by CLI11.
  /// @return Null-terminated static usage overview string.
  export [[nodiscard]] std::string_view appletUsageText() noexcept;

  /// @brief Parse CLI arguments with CLI11 into an AppletConfig value or validation error.
  /// @param args Span of argument C strings (argv[0..argc-1]).
  /// @return Parsed AppletConfig on success, or AppletError on invalid flags.
  export [[nodiscard]] std::expected<AppletConfig, AppletError> parseAppletArgs(std::span<const char* const> args);

  /// @brief Validate that a string is a syntactically well-formed non-root D-Bus object path.
  /// @param path Candidate D-Bus object path.
  /// @return True if path is non-empty, <= 256 bytes, starts with '/', has valid segments, and no trailing '/'.
  export [[nodiscard]] bool isValidObjectPath(std::string_view path) noexcept {
    if (path.empty() || path.size() > 256U || path.front() != '/') {
      return false;
    }
    if (path.size() == 1U) {
      return false;
    }
    if (path.back() == '/') {
      return false;
    }
    bool prevSlash = false;
    for (const char ch : path) {
      if (ch == '/') {
        if (prevSlash) {
          return false;
        }
        prevSlash = true;
        continue;
      }
      prevSlash = false;
      const bool valid = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
      if (!valid) {
        return false;
      }
    }
    return true;
  }

  /// @brief Sanitize untrusted Bluetooth names/aliases by stripping control/bidi chars and bounding UTF-8 length.
  /// @param input Untrusted remote string.
  /// @param maxBytes Maximum UTF-8 byte length after sanitization.
  /// @return Clean single-line UTF-8 display string.
  export [[nodiscard]] std::string sanitizeDisplayText(std::string_view input, std::size_t maxBytes = 128U) {
    std::string out;
    out.reserve(std::min(input.size(), maxBytes));
    std::size_t i = 0U;
    while (i < input.size() && out.size() < maxBytes) {
      const auto b0 = static_cast<unsigned char>(input[i]);
      if (b0 < 0x80U) {
        if (b0 < 0x20U || b0 == 0x7FU) {
          ++i;
          continue;
        }
        out.push_back(static_cast<char>(b0));
        ++i;
        continue;
      }

      std::size_t seqLen = 0U;
      std::uint32_t cp = 0U;
      std::uint32_t minCp = 0U;
      if (b0 >= 0xC2U && b0 <= 0xDFU) {
        seqLen = 2U;
        cp = static_cast<std::uint32_t>(b0 & 0x1FU);
        minCp = 0x80U;
      } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
        seqLen = 3U;
        cp = static_cast<std::uint32_t>(b0 & 0x0FU);
        minCp = 0x800U;
      } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
        seqLen = 4U;
        cp = static_cast<std::uint32_t>(b0 & 0x07U);
        minCp = 0x10000U;
      } else {
        // Reject stray UTF-8 continuation bytes, overlong C0/C1 leads, and F5..FF leads.
        ++i;
        continue;
      }

      if (i + seqLen > input.size()) {
        ++i;
        continue;
      }

      bool valid = true;
      for (std::size_t k = 1U; k < seqLen; ++k) {
        const auto bk = static_cast<unsigned char>(input[i + k]);
        if ((bk & 0xC0U) != 0x80U) {
          valid = false;
          break;
        }
        cp = (cp << 6U) | static_cast<std::uint32_t>(bk & 0x3FU);
      }
      if (!valid || cp < minCp || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
        ++i;
        continue;
      }

      // Strip C1 controls (U+0080..U+009F) and directional formatting overrides/isolates.
      const bool isC1Control = (cp >= 0x0080U && cp <= 0x009FU);
      const bool isBidiFormat = (cp == 0x061CU)
          || (cp == 0x200EU)
          || (cp == 0x200FU)
          || (cp >= 0x202AU && cp <= 0x202EU)
          || (cp >= 0x2066U && cp <= 0x2069U);
      if (isC1Control || isBidiFormat) {
        i += seqLen;
        continue;
      }

      if (out.size() + seqLen > maxBytes) {
        break;
      }
      out.append(input.substr(i, seqLen));
      i += seqLen;
    }
    while (!out.empty() && out.front() == ' ') {
      out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
      out.pop_back();
    }
    return out;
  }

  /// @brief Compute best sanitized user-visible label for a device snapshot.
  /// @param dev Target Bluetooth device snapshot.
  /// @return Sanitized alias, falling back to advertised name, MAC address, or "Unknown Device".
  export [[nodiscard]] std::string displayNameForDevice(const DeviceSnapshot& dev) {
    if (auto clean = sanitizeDisplayText(dev.alias); !clean.empty()) {
      return clean;
    }
    if (auto clean = sanitizeDisplayText(dev.name); !clean.empty()) {
      return clean;
    }
    if (auto clean = sanitizeDisplayText(dev.address); !clean.empty()) {
      return clean;
    }
    return "Unknown Device";
  }

  /// @brief Return human-readable label for a `org.vaultbsd.bsdbluezd.Audio1` profile name.
  export [[nodiscard]] std::string audioProfileLabel(std::string_view profile) {
    if (profile == "a2dp_sink") {
      return "Headphones (A2DP)";
    }
    if (profile == "hfp_hf") {
      return "Handsfree (HFP)";
    }
    if (profile == "off") {
      return "Off";
    }
    return std::string(profile);
  }

  /// @brief Return human-readable label for an audio codec and optional quality preset.
  export [[nodiscard]] std::string audioCodecLabel(std::string_view codec, std::string_view quality = {}) {
    if (codec == "aac") {
      if (quality == "medium") {
        return "AAC (Medium)";
      }
      if (quality == "low") {
        return "AAC (Low)";
      }
      return "AAC (High)";
    }
    if (codec == "sbc") {
      if (quality == "medium") {
        return "SBC (Medium)";
      }
      if (quality == "low") {
        return "SBC (Low)";
      }
      return "SBC (High)";
    }
    if (codec == "msbc") {
      return "mSBC (16 kHz)";
    }
    if (codec == "cvsd") {
      return "CVSD (8 kHz)";
    }
    return std::string(codec);
  }

  /// @brief Return whether a device supports Bluetooth audio profiles via Audio1 or service UUIDs.
  export [[nodiscard]] bool isAudioCapableDevice(const DeviceSnapshot& dev) noexcept {
    if (!dev.availableAudioProfiles.empty()) {
      return true;
    }
    return std::ranges::any_of(dev.uuids, [](const std::string& u) {
      return u.starts_with("0000111e-")
          || u.starts_with("00001108-")
          || u.starts_with("0000110b-")
          || u.starts_with("0000110d-")
          || u.starts_with("0000110e-");
    });
  }

  /// @brief Format an optional RSSI reading cleanly for UI badges.
  /// @param rssi Optional RSSI value in dBm.
  /// @return Formatted string like "-58 dBm" or empty string when absent.
  export [[nodiscard]] std::string formatRssiLabel(std::optional<std::int16_t> rssi) {
    if (!rssi.has_value()) {
      return {};
    }
    return std::to_string(*rssi) + " dBm";
  }

  /// @brief Format an optional Battery1 percentage cleanly for UI badges.
  /// @param batteryPct Optional percentage (0..100).
  /// @return Clamped formatted string like "85%" or empty string when absent.
  export [[nodiscard]] std::string formatBatteryLabel(std::optional<std::uint8_t> batteryPct) {
    if (!batteryPct.has_value()) {
      return {};
    }
    const std::uint8_t clamped = std::min<std::uint8_t>(*batteryPct, 100U);
    return std::to_string(clamped) + "%";
  }

  /// @brief Map a device snapshot's icon hint or Class of Device to a standard freedesktop icon name.
  /// @param bluezIcon BlueZ Icon property string (may be empty).
  /// @brief Resolve freedesktop icon theme name for a Device1 snapshot.
  /// @param bluezIcon BlueZ Icon property string.
  /// @param deviceClass 24-bit Class of Device bitfield.
  /// @param appearance 16-bit GAP Appearance value.
  /// @param uuids Advertised or resolved service UUIDs.
  /// @return Non-empty freedesktop icon name string.
  export [[nodiscard]] std::string iconNameForDevice(
      std::string_view bluezIcon, std::uint32_t deviceClass, std::uint16_t appearance = 0U,
      const std::vector<std::string>& uuids = {}
  ) {
    if (!bluezIcon.empty()) {
      return std::string(bluezIcon);
    }
    if (appearance != 0U) {
      const auto category = static_cast<std::uint16_t>(appearance >> 6U);
      if (category == 0x0FU) {
        switch (appearance) {
        case 0x03C1U:
          return "input-keyboard";
        case 0x03C2U:
          return "input-mouse";
        case 0x03C3U:
        case 0x03C4U:
          return "input-gaming";
        case 0x03C5U:
        case 0x03C6U:
        case 0x03C7U:
        case 0x03C8U:
        case 0x03C9U:
          return "input-tablet";
        default:
          return "input-keyboard";
        }
      }
      if (category == 0x01U) {
        return "phone";
      }
      if (category == 0x02U) {
        return "computer";
      }
      if (category == 0x21U || category == 0x25U) {
        return "audio-headphones";
      }
    }
    const std::uint32_t major = (deviceClass >> 8U) & 0x1FU;
    const std::uint32_t minor = (deviceClass >> 2U) & 0x3FU;
    switch (major) {
    case 0x01U:
      return "computer";
    case 0x02U:
      return "phone";
    case 0x04U:
      return (minor == 0x05U || minor == 0x08U) ? "audio-speakers" : "audio-headphones";
    case 0x05U:
      if ((minor & 0x10U) != 0U) {
        return "input-keyboard";
      }
      if ((minor & 0x20U) != 0U) {
        return "input-mouse";
      }
      return "input-gaming";
    default:
      for (const auto& u : uuids) {
        if (u.starts_with("00001812-") || u.starts_with("00001124-")) {
          return "input-keyboard";
        }
        if (u.starts_with("0000110b-") || u.starts_with("0000111e-")) {
          return "audio-headphones";
        }
      }
      return "bluetooth";
    }
  }

  /// @brief Parse a tray icon style string ("auto", "monochrome", "monochrome-light", "monochrome-dark", "color").
  /// @param text Input style identifier (case-insensitive).
  /// @return Matching TrayIconStyle on success, or std::nullopt when unrecognized.
  export [[nodiscard]] constexpr std::optional<TrayIconStyle> parseTrayIconStyle(std::string_view text) noexcept {
    constexpr auto eqIgnoreCase = [](std::string_view a, std::string_view b) noexcept {
      if (a.size() != b.size()) {
        return false;
      }
      for (std::size_t i = 0U; i < a.size(); ++i) {
        const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + ('a' - 'A')) : a[i];
        if (ca != b[i]) {
          return false;
        }
      }
      return true;
    };
    if (eqIgnoreCase(text, "auto")) {
      return TrayIconStyle::Auto;
    }
    if (eqIgnoreCase(text, "monochrome") || eqIgnoreCase(text, "mono")) {
      return TrayIconStyle::Monochrome;
    }
    if (eqIgnoreCase(text, "monochrome-light") || eqIgnoreCase(text, "light")) {
      return TrayIconStyle::MonochromeLight;
    }
    if (eqIgnoreCase(text, "monochrome-dark") || eqIgnoreCase(text, "dark")) {
      return TrayIconStyle::MonochromeDark;
    }
    if (eqIgnoreCase(text, "color")) {
      return TrayIconStyle::Color;
    }
    return std::nullopt;
  }

  /// @brief Return canonical serialized identifier for a TrayIconStyle value.
  /// @param style Tray icon style enum value.
  /// @return Canonical lowercase identifier ("auto", "monochrome", "monochrome-light", "monochrome-dark", or "color").
  export [[nodiscard]] constexpr std::string_view trayIconStyleId(TrayIconStyle style) noexcept {
    switch (style) {
    case TrayIconStyle::Auto:
      return "auto";
    case TrayIconStyle::Monochrome:
      return "monochrome";
    case TrayIconStyle::MonochromeLight:
      return "monochrome-light";
    case TrayIconStyle::MonochromeDark:
      return "monochrome-dark";
    case TrayIconStyle::Color:
      return "color";
    }
    return "auto";
  }

  /// @brief Return human-readable UI label for a TrayIconStyle option.
  /// @param style Tray icon style enum value.
  /// @return Concise label suitable for combo boxes and tray menus.
  export [[nodiscard]] constexpr std::string_view trayIconStyleLabel(TrayIconStyle style) noexcept {
    switch (style) {
    case TrayIconStyle::Auto:
      return "Auto (Desktop)";
    case TrayIconStyle::Monochrome:
      return "Monochrome (Auto)";
    case TrayIconStyle::MonochromeLight:
      return "Monochrome (Light)";
    case TrayIconStyle::MonochromeDark:
      return "Monochrome (Dark)";
    case TrayIconStyle::Color:
      return "Color";
    }
    return "Auto (Desktop)";
  }

  /// @brief Ordered monochrome/symbolic freedesktop icon theme candidates matching KDE Breeze and Adwaita/Papirus.
  /// @param state Current applet visual state.
  /// @return Span of symbolic icon theme names in priority order.
  export [[nodiscard]] constexpr std::span<const std::string_view>
  traySymbolicIconCandidates(TrayVisualState state) noexcept {
    static constexpr std::array<std::string_view, 5> kConnected = {
        "network-bluetooth-activated-symbolic",
        "bluetooth-active-symbolic",
        "preferences-system-bluetooth-activated-symbolic",
        "network-bluetooth-symbolic",
        "bluetooth-symbolic",
    };
    static constexpr std::array<std::string_view, 6> kDiscovering = {
        "bluetooth-acquiring-symbolic", "network-bluetooth-activated-symbolic",
        "bluetooth-active-symbolic",    "preferences-system-bluetooth-activated-symbolic",
        "network-bluetooth-symbolic",   "bluetooth-symbolic",
    };
    static constexpr std::array<std::string_view, 4> kReady = {
        "network-bluetooth-symbolic",
        "bluetooth-active-symbolic",
        "preferences-system-bluetooth-symbolic",
        "bluetooth-symbolic",
    };
    static constexpr std::array<std::string_view, 4> kDisabled = {
        "network-bluetooth-inactive-symbolic",
        "bluetooth-disabled-symbolic",
        "preferences-system-bluetooth-inactive-symbolic",
        "bluetooth-hardware-disabled-symbolic",
    };
    static constexpr std::array<std::string_view, 5> kUnavailable = {
        "network-bluetooth-inactive-symbolic",
        "bluetooth-hardware-disabled-symbolic",
        "bluetooth-disconnected-symbolic",
        "bluetooth-disabled-symbolic",
        "preferences-system-bluetooth-inactive-symbolic",
    };
    switch (state) {
    case TrayVisualState::Connected:
      return kConnected;
    case TrayVisualState::Discovering:
      return kDiscovering;
    case TrayVisualState::Ready:
      return kReady;
    case TrayVisualState::Disabled:
      return kDisabled;
    case TrayVisualState::Unavailable:
      return kUnavailable;
    }
    return kReady;
  }

  /// @brief Map TrayVisualState to the StatusNotifierItem IconName.
  /// @param state Current applet visual state.
  /// @return Freedesktop standard icon name.
  export [[nodiscard]] constexpr std::string_view trayIconName(TrayVisualState state) noexcept {
    switch (state) {
    case TrayVisualState::Connected:
    case TrayVisualState::Discovering:
    case TrayVisualState::Ready:
      return "bluetooth-active";
    case TrayVisualState::Disabled:
      return "bluetooth-disabled";
    case TrayVisualState::Unavailable:
      return "bluetooth-offline";
    }
    return "bluetooth";
  }

  /// @brief Map TrayVisualState to StatusNotifierItem Status property ("Passive", "Active", "NeedsAttention").
  /// @param state Current applet visual state.
  /// @return SNI Status string expected by Noctalia and KDE Plasma.
  export [[nodiscard]] constexpr std::string_view trayStatusString(TrayVisualState state) noexcept {
    switch (state) {
    case TrayVisualState::Connected:
    case TrayVisualState::Discovering:
    case TrayVisualState::Ready:
      return "Active";
    case TrayVisualState::Disabled:
    case TrayVisualState::Unavailable:
      return "Passive";
    }
    return "Passive";
  }

  /// @brief Assign sort priority rank so connected & paired devices appear first.
  /// @param dev Target device snapshot.
  /// @return Lower number means higher display priority.
  export [[nodiscard]] int deviceCategoryRank(const DeviceSnapshot& dev) noexcept {
    if (dev.connected) {
      return 0;
    }
    if (dev.paired || dev.bonded) {
      return 1;
    }
    const std::string& label = !dev.alias.empty() ? dev.alias : dev.name;
    const bool hasReadableName = !label.empty() && !std::ranges::equal(label, dev.address, [](char a, char b) {
      return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    if (hasReadableName) {
      return 2;
    }
    return 3;
  }

  /// @brief Case-insensitive substring filter over device snapshots.
  /// @param devices Input device slice.
  /// @param query Search query (matched against alias, name, and address).
  /// @param knownOnly If true, keep only connected or paired/bonded devices.
  /// @return Filtered copy preserving input order.
  export [[nodiscard]] std::vector<DeviceSnapshot>
  filterDevices(std::span<const DeviceSnapshot> devices, std::string_view query, bool knownOnly) {
    std::string needle;
    needle.reserve(query.size());
    for (const char rawCh : query) {
      needle.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(rawCh))));
    }
    const auto matches = [&](std::string_view hay) {
      if (needle.empty()) {
        return true;
      }
      if (hay.size() < needle.size()) {
        return false;
      }
      for (std::size_t pos = 0U; pos + needle.size() <= hay.size(); ++pos) {
        bool ok = true;
        for (std::size_t k = 0U; k < needle.size(); ++k) {
          if (std::tolower(static_cast<unsigned char>(hay[pos + k])) != static_cast<unsigned char>(needle[k])) {
            ok = false;
            break;
          }
        }
        if (ok) {
          return true;
        }
      }
      return false;
    };

    std::vector<DeviceSnapshot> out;
    out.reserve(devices.size());
    for (const auto& d : devices) {
      if (knownOnly && !d.connected && !d.paired && !d.bonded) {
        continue;
      }
      if (!needle.empty() && !matches(d.alias) && !matches(d.name) && !matches(d.address)) {
        continue;
      }
      out.push_back(d);
    }
    return out;
  }

} // namespace bsdbluez::applet

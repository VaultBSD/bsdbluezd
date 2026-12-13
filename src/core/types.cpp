/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd {

  namespace {

    constexpr std::string_view kBluetoothBaseUuidSuffix = "-0000-1000-8000-00805f9b34fb";

    [[nodiscard]] std::optional<std::uint8_t> hexNibble(char ch) noexcept {
      if (ch >= '0' && ch <= '9') {
        return static_cast<std::uint8_t>(ch - '0');
      }
      if (ch >= 'a' && ch <= 'f') {
        return static_cast<std::uint8_t>(10 + (ch - 'a'));
      }
      if (ch >= 'A' && ch <= 'F') {
        return static_cast<std::uint8_t>(10 + (ch - 'A'));
      }
      return std::nullopt;
    }

    [[nodiscard]] char upperHex(std::uint8_t nibble) noexcept {
      static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
      return kHex[nibble & 0x0FU];
    }

    [[nodiscard]] std::string lowercaseCopy(std::string_view sv) {
      std::string out;
      out.reserve(sv.size());
      for (const char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
      }
      return out;
    }

    [[nodiscard]] bool isHexString(std::string_view sv) noexcept {
      return std::ranges::all_of(sv, [](char ch) noexcept { return hexNibble(ch).has_value(); });
    }

  } // namespace

  std::unexpected<Error> makeError(BluezError code, std::string_view message, int errnum) {
    return std::unexpected(Error{.code = code, .errnum = errnum, .message = std::string(message)});
  }

  const char* bluezErrorName(BluezError code) noexcept {
    switch (code) {
    case BluezError::Failed:
      return "org.bluez.Error.Failed";
    case BluezError::InProgress:
      return "org.bluez.Error.InProgress";
    case BluezError::InvalidArguments:
      return "org.bluez.Error.InvalidArguments";
    case BluezError::NotReady:
      return "org.bluez.Error.NotReady";
    case BluezError::NotAvailable:
      return "org.bluez.Error.NotAvailable";
    case BluezError::NotConnected:
      return "org.bluez.Error.NotConnected";
    case BluezError::NotSupported:
      return "org.bluez.Error.NotSupported";
    case BluezError::AlreadyExists:
      return "org.bluez.Error.AlreadyExists";
    case BluezError::AlreadyConnected:
      return "org.bluez.Error.AlreadyConnected";
    case BluezError::DoesNotExist:
      return "org.bluez.Error.DoesNotExist";
    case BluezError::AuthenticationCanceled:
      return "org.bluez.Error.AuthenticationCanceled";
    case BluezError::AuthenticationFailed:
      return "org.bluez.Error.AuthenticationFailed";
    case BluezError::AuthenticationRejected:
      return "org.bluez.Error.AuthenticationRejected";
    case BluezError::AuthenticationTimeout:
      return "org.bluez.Error.AuthenticationTimeout";
    case BluezError::ConnectionAttemptFailed:
      return "org.bluez.Error.ConnectionAttemptFailed";
    case BluezError::NotAuthorized:
      return "org.bluez.Error.NotAuthorized";
    }
    return "org.bluez.Error.Failed";
  }

  const char* authModeToString(AuthMode mode) noexcept {
    switch (mode) {
    case AuthMode::Polkit:
      return "polkit";
    case AuthMode::Wheel:
      return "wheel";
    case AuthMode::Root:
      return "root";
    case AuthMode::None:
      return "none";
    }
    return "polkit";
  }

  std::optional<AuthMode> parseAuthMode(std::string_view text) noexcept {
    if (text == "polkit") {
      return AuthMode::Polkit;
    }
    if (text == "wheel") {
      return AuthMode::Wheel;
    }
    if (text == "root") {
      return AuthMode::Root;
    }
    if (text == "none") {
      return AuthMode::None;
    }
    return std::nullopt;
  }

  const char* powerStateToString(PowerState state) noexcept {
    switch (state) {
    case PowerState::Off:
      return "off";
    case PowerState::On:
      return "on";
    case PowerState::OffBlocked:
      return "off-blocked";
    case PowerState::OnEnabling:
      return "on-enabling";
    case PowerState::OffDisabling:
      return "off-disabling";
    }
    return "off";
  }

  std::optional<AgentCapability> parseAgentCapability(std::string_view cap) noexcept {
    if (cap.empty() || cap == "DisplayYesNo") {
      return cap.empty() ? AgentCapability::Default : AgentCapability::DisplayYesNo;
    }
    if (cap == "DisplayOnly") {
      return AgentCapability::DisplayOnly;
    }
    if (cap == "KeyboardOnly") {
      return AgentCapability::KeyboardOnly;
    }
    if (cap == "NoInputNoOutput") {
      return AgentCapability::NoInputNoOutput;
    }
    if (cap == "KeyboardDisplay") {
      return AgentCapability::KeyboardDisplay;
    }
    return std::nullopt;
  }

  const char* addressTypeToString(AddressType type) noexcept {
    switch (type) {
    case AddressType::Public:
      return "public";
    case AddressType::Random:
      return "random";
    }
    return "public";
  }

  const char* deviceTransportToString(DeviceTransport transport) noexcept {
    switch (transport) {
    case DeviceTransport::Auto:
      return "auto";
    case DeviceTransport::BrEdr:
      return "bredr";
    case DeviceTransport::Le:
      return "le";
    case DeviceTransport::Dual:
      return "dual";
    }
    return "auto";
  }

  std::optional<DeviceTransport> parseDeviceTransport(std::string_view text) noexcept {
    if (text == "auto") {
      return DeviceTransport::Auto;
    }
    if (text == "bredr") {
      return DeviceTransport::BrEdr;
    }
    if (text == "le") {
      return DeviceTransport::Le;
    }
    if (text == "dual") {
      return DeviceTransport::Dual;
    }
    return std::nullopt;
  }

  const char* audioProfileToString(AudioProfile profile) noexcept {
    switch (profile) {
    case AudioProfile::Off:
      return "off";
    case AudioProfile::A2dpSink:
      return "a2dp_sink";
    case AudioProfile::HfpHf:
      return "hfp_hf";
    }
    return "off";
  }

  std::optional<AudioProfile> parseAudioProfile(std::string_view text) noexcept {
    if (text == "off") {
      return AudioProfile::Off;
    }
    if (text == "a2dp_sink") {
      return AudioProfile::A2dpSink;
    }
    if (text == "hfp_hf") {
      return AudioProfile::HfpHf;
    }
    return std::nullopt;
  }

  const char* audioCodecToString(AudioCodec codec) noexcept {
    switch (codec) {
    case AudioCodec::None:
      return "";
    case AudioCodec::Aac:
      return "aac";
    case AudioCodec::Sbc:
      return "sbc";
    case AudioCodec::Msbc:
      return "msbc";
    case AudioCodec::Cvsd:
      return "cvsd";
    }
    return "";
  }

  std::optional<AudioCodec> parseAudioCodec(std::string_view text) noexcept {
    if (text == "aac") {
      return AudioCodec::Aac;
    }
    if (text == "sbc") {
      return AudioCodec::Sbc;
    }
    if (text == "msbc") {
      return AudioCodec::Msbc;
    }
    if (text == "cvsd") {
      return AudioCodec::Cvsd;
    }
    return std::nullopt;
  }

  const char* audioQualityToString(AudioQuality quality) noexcept {
    switch (quality) {
    case AudioQuality::High:
      return "high";
    case AudioQuality::Medium:
      return "medium";
    case AudioQuality::Low:
      return "low";
    }
    return "high";
  }

  std::optional<AudioQuality> parseAudioQuality(std::string_view text) noexcept {
    if (text == "high") {
      return AudioQuality::High;
    }
    if (text == "medium") {
      return AudioQuality::Medium;
    }
    if (text == "low") {
      return AudioQuality::Low;
    }
    return std::nullopt;
  }

  bool isA2dpAudioUuid(std::string_view uuid) noexcept {
    return uuid.starts_with("0000110b-") || uuid.starts_with("0000110d-");
  }

  bool isHfpAudioUuid(std::string_view uuid) noexcept {
    return uuid.starts_with("0000111e-") || uuid.starts_with("00001108-");
  }

  std::vector<std::string> AudioState::availableCodecs() const {
    switch (activeProfile) {
    case AudioProfile::A2dpSink:
      return {"aac", "sbc"};
    case AudioProfile::HfpHf:
      return {"msbc", "cvsd"};
    case AudioProfile::Off:
      return {};
    }
    return {};
  }

  AudioCodec AudioState::activeCodec() const noexcept {
    switch (activeProfile) {
    case AudioProfile::A2dpSink:
      return preferredA2dpCodec;
    case AudioProfile::HfpHf:
      return preferredHfpCodec;
    case AudioProfile::Off:
      return AudioCodec::None;
    }
    return AudioCodec::None;
  }

  bool BdAddr::isZero() const noexcept {
    return std::ranges::all_of(bytes, [](std::uint8_t b) noexcept { return b == 0U; });
  }

  std::string BdAddr::toString() const {
    std::string out;
    out.reserve(17U);
    for (std::size_t i = 0U; i < bytes.size(); ++i) {
      if (i > 0U) {
        out.push_back(':');
      }
      out.push_back(upperHex(static_cast<std::uint8_t>(bytes[i] >> 4U)));
      out.push_back(upperHex(bytes[i]));
    }
    return out;
  }

  std::string BdAddr::toPathComponent() const {
    std::string out = "dev_";
    out.reserve(21U);
    for (std::size_t i = 0U; i < bytes.size(); ++i) {
      if (i > 0U) {
        out.push_back('_');
      }
      out.push_back(upperHex(static_cast<std::uint8_t>(bytes[i] >> 4U)));
      out.push_back(upperHex(bytes[i]));
    }
    return out;
  }

  std::array<std::uint8_t, 6> BdAddr::toLittleEndian() const noexcept {
    return {bytes[5], bytes[4], bytes[3], bytes[2], bytes[1], bytes[0]};
  }

  std::optional<BdAddr> BdAddr::parse(std::string_view text) noexcept {
    if (text.size() != 17U) {
      return std::nullopt;
    }
    const char sep = text[2];
    if (sep != ':' && sep != '-') {
      return std::nullopt;
    }
    BdAddr addr{};
    for (std::size_t i = 0U; i < 6U; ++i) {
      const std::size_t pos = i * 3U;
      if (i > 0U && text[pos - 1U] != sep) {
        return std::nullopt;
      }
      const auto hi = hexNibble(text[pos]);
      const auto lo = hexNibble(text[pos + 1U]);
      if (!hi.has_value() || !lo.has_value()) {
        return std::nullopt;
      }
      addr.bytes[i] = static_cast<std::uint8_t>((static_cast<unsigned>(*hi) << 4U) | static_cast<unsigned>(*lo));
    }
    return addr;
  }

  BdAddr BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6> le) noexcept {
    return BdAddr{.bytes = {le[5], le[4], le[3], le[2], le[1], le[0]}};
  }

  bool isValidUtf8Text(std::string_view text, std::size_t maxLen) noexcept {
    if (text.size() > maxLen) {
      return false;
    }
    std::size_t i = 0U;
    while (i < text.size()) {
      const auto c = static_cast<std::uint8_t>(text[i]);
      if (c < 0x20U || c == 0x7FU) {
        return false;
      }
      if (c <= 0x7FU) {
        ++i;
        continue;
      }
      std::size_t seqLen = 0U;
      std::uint32_t cp = 0U;
      if ((c & 0xE0U) == 0xC0U) {
        seqLen = 2U;
        cp = c & 0x1FU;
        if (cp < 0x02U) {
          return false;
        }
      } else if ((c & 0xF0U) == 0xE0U) {
        seqLen = 3U;
        cp = c & 0x0FU;
      } else if ((c & 0xF8U) == 0xF0U) {
        seqLen = 4U;
        cp = c & 0x07U;
      } else {
        return false;
      }
      if (i + seqLen > text.size()) {
        return false;
      }
      for (std::size_t j = 1U; j < seqLen; ++j) {
        const auto cont = static_cast<std::uint8_t>(text[i + j]);
        if ((cont & 0xC0U) != 0x80U) {
          return false;
        }
        cp = (cp << 6U) | (cont & 0x3FU);
      }
      if ((seqLen == 3U && cp < 0x0800U)
          || (seqLen == 4U && (cp < 0x10000U || cp > 0x10FFFFU))
          || (cp >= 0xD800U && cp <= 0xDFFFU)) {
        return false;
      }
      i += seqLen;
    }
    return true;
  }

  bool isValidObjectPath(std::string_view path) noexcept {
    if (path.empty() || path.front() != '/' || path.size() > 256U) {
      return false;
    }
    if (path == "/") {
      return true;
    }
    if (path.back() == '/') {
      return false;
    }
    std::size_t pos = 1U;
    while (pos < path.size()) {
      const std::size_t next = path.find('/', pos);
      const std::string_view elem = (next == std::string_view::npos) ? path.substr(pos) : path.substr(pos, next - pos);
      if (elem.empty()) {
        return false;
      }
      for (const char ch : elem) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) {
          return false;
        }
      }
      if (next == std::string_view::npos) {
        break;
      }
      pos = next + 1U;
    }
    return true;
  }

  std::optional<std::string> normalizeUuid(std::string_view raw) {
    if (raw.size() == 4U && isHexString(raw)) {
      return "0000" + lowercaseCopy(raw) + std::string(kBluetoothBaseUuidSuffix);
    }
    if (raw.size() == 8U && isHexString(raw)) {
      return lowercaseCopy(raw) + std::string(kBluetoothBaseUuidSuffix);
    }
    if (raw.size() == 36U && raw[8] == '-' && raw[13] == '-' && raw[18] == '-' && raw[23] == '-') {
      const std::array<std::string_view, 5> parts = {
          raw.substr(0, 8), raw.substr(9, 4), raw.substr(14, 4), raw.substr(19, 4), raw.substr(24, 12),
      };
      if (std::ranges::all_of(parts, isHexString)) {
        return lowercaseCopy(raw);
      }
    }
    return std::nullopt;
  }

  std::string adapterObjectPath(std::uint32_t index) { return "/org/bluez/hci" + std::to_string(index); }

  std::string deviceObjectPath(std::string_view adapterPath, const BdAddr& addr) {
    return std::string(adapterPath) + "/" + addr.toPathComponent();
  }

  PropertyValue PropertyValue::fromBool(bool v) { return PropertyValue{.kind = PropertyValueKind::Bool, .boolVal = v}; }

  PropertyValue PropertyValue::fromUint8(std::uint8_t v) {
    return PropertyValue{.kind = PropertyValueKind::Uint8, .u8Val = v};
  }

  PropertyValue PropertyValue::fromInt16(std::int16_t v) {
    return PropertyValue{.kind = PropertyValueKind::Int16, .i16Val = v};
  }

  PropertyValue PropertyValue::fromUint16(std::uint16_t v) {
    return PropertyValue{.kind = PropertyValueKind::Uint16, .u16Val = v};
  }

  PropertyValue PropertyValue::fromUint32(std::uint32_t v) {
    return PropertyValue{.kind = PropertyValueKind::Uint32, .u32Val = v};
  }

  PropertyValue PropertyValue::fromString(std::string v) {
    PropertyValue out{};
    out.kind = PropertyValueKind::String;
    out.strVal = std::move(v);
    return out;
  }

  PropertyValue PropertyValue::fromObjectPath(std::string v) {
    PropertyValue out{};
    out.kind = PropertyValueKind::ObjectPath;
    out.strVal = std::move(v);
    return out;
  }

  PropertyValue PropertyValue::fromStringArray(std::vector<std::string> v) {
    PropertyValue out{};
    out.kind = PropertyValueKind::StringArray;
    out.strArrayVal = std::move(v);
    return out;
  }

} // namespace bsdbluezd

/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  enum class BluezError : std::uint8_t {
    Failed = 0,
    InProgress,
    InvalidArguments,
    NotReady,
    NotAvailable,
    NotConnected,
    NotSupported,
    AlreadyExists,
    AlreadyConnected,
    DoesNotExist,
    AuthenticationCanceled,
    AuthenticationFailed,
    AuthenticationRejected,
    AuthenticationTimeout,
    ConnectionAttemptFailed,
    NotAuthorized,
  };

  struct Error {
    BluezError code = BluezError::Failed;
    int errnum = 0;
    std::string message;
  };

  template <typename T> using Result = std::expected<T, Error>;

  [[nodiscard]] std::unexpected<Error> makeError(BluezError code, std::string_view message, int errnum = 0);
  [[nodiscard]] const char* bluezErrorName(BluezError code) noexcept;

  enum class AuthMode : std::uint8_t {
    Polkit = 0,
    Wheel,
    Root,
    None,
  };

  enum class BusKind : std::uint8_t {
    System = 0,
    Session,
  };

  enum class PowerState : std::uint8_t {
    Off = 0,
    On,
    OffBlocked,
    OnEnabling,
    OffDisabling,
  };

  enum class AgentCapability : std::uint8_t {
    Default = 0,
    DisplayOnly,
    DisplayYesNo,
    KeyboardOnly,
    NoInputNoOutput,
    KeyboardDisplay,
  };

  enum class AddressType : std::uint8_t {
    Public = 0,
    Random,
  };

  enum class DeviceTransport : std::uint8_t {
    Auto = 0,
    BrEdr,
    Le,
    Dual,
  };

  enum class AudioProfile : std::uint8_t {
    Off = 0,
    A2dpSink,
    HfpHf,
  };

  enum class AudioCodec : std::uint8_t {
    None = 0,
    Aac,
    Sbc,
    Msbc,
    Cvsd,
  };

  enum class AudioQuality : std::uint8_t {
    High = 0,
    Medium,
    Low,
  };

  [[nodiscard]] const char* authModeToString(AuthMode mode) noexcept;
  [[nodiscard]] std::optional<AuthMode> parseAuthMode(std::string_view text) noexcept;
  [[nodiscard]] const char* powerStateToString(PowerState state) noexcept;
  [[nodiscard]] std::optional<AgentCapability> parseAgentCapability(std::string_view cap) noexcept;
  [[nodiscard]] const char* addressTypeToString(AddressType type) noexcept;
  [[nodiscard]] const char* deviceTransportToString(DeviceTransport transport) noexcept;
  [[nodiscard]] std::optional<DeviceTransport> parseDeviceTransport(std::string_view text) noexcept;
  [[nodiscard]] const char* audioProfileToString(AudioProfile profile) noexcept;
  [[nodiscard]] std::optional<AudioProfile> parseAudioProfile(std::string_view text) noexcept;
  [[nodiscard]] const char* audioCodecToString(AudioCodec codec) noexcept;
  [[nodiscard]] std::optional<AudioCodec> parseAudioCodec(std::string_view text) noexcept;
  [[nodiscard]] const char* audioQualityToString(AudioQuality quality) noexcept;
  [[nodiscard]] std::optional<AudioQuality> parseAudioQuality(std::string_view text) noexcept;
  [[nodiscard]] bool isA2dpAudioUuid(std::string_view uuid) noexcept;
  [[nodiscard]] bool isHfpAudioUuid(std::string_view uuid) noexcept;

  struct BdAddr {
    // Canonical byte order in wire/human representation: bytes[0] is MSB (OUI[0]), bytes[5] is LSB.
    std::array<std::uint8_t, 6> bytes{};

    bool operator==(const BdAddr&) const noexcept = default;
    auto operator<=>(const BdAddr&) const noexcept = default;

    [[nodiscard]] bool isZero() const noexcept;
    [[nodiscard]] std::string toString() const;
    [[nodiscard]] std::string toPathComponent() const;
    [[nodiscard]] std::array<std::uint8_t, 6> toLittleEndian() const noexcept;

    [[nodiscard]] static std::optional<BdAddr> parse(std::string_view text) noexcept;
    [[nodiscard]] static BdAddr fromLittleEndian(std::span<const std::uint8_t, 6> le) noexcept;
  };

  [[nodiscard]] bool isValidUtf8Text(std::string_view text, std::size_t maxLen) noexcept;
  [[nodiscard]] bool isValidObjectPath(std::string_view path) noexcept;
  [[nodiscard]] std::optional<std::string> normalizeUuid(std::string_view raw);
  [[nodiscard]] std::string adapterObjectPath(std::uint32_t index);
  [[nodiscard]] std::string deviceObjectPath(std::string_view adapterPath, const BdAddr& addr);

  struct AdapterState {
    std::string id;   // e.g. "hci0"
    std::string path; // e.g. "/org/bluez/hci0"
    std::string netgraphNode;
    BdAddr address{};
    AddressType addressType = AddressType::Public;
    std::string name;
    std::string alias;
    std::uint32_t deviceClass = 0x00010C;
    bool powered = false;
    PowerState powerState = PowerState::Off;
    bool discoverable = false;
    std::uint32_t discoverableTimeout = 180;
    bool pairable = true;
    std::uint32_t pairableTimeout = 0;
    bool discovering = false;
    std::vector<std::string> uuids;
    std::string modalias = "usb:v1D6Bp0246d0548";
    std::vector<std::string> roles = {"central", "peripheral"};
    std::uint64_t discoverableDeadlineMs = 0;
    std::uint64_t pairableDeadlineMs = 0;

    bool operator==(const AdapterState&) const = default;
  };

  struct BatteryState {
    bool present = false;
    std::uint8_t percentage = 0;
    std::string source = "HFP";

    bool operator==(const BatteryState&) const = default;
  };

  struct AudioState {
    std::vector<std::string> availableProfiles;
    AudioProfile activeProfile = AudioProfile::Off;
    bool hasProfileOverride = false;
    AudioCodec preferredA2dpCodec = AudioCodec::Aac;
    AudioCodec preferredHfpCodec = AudioCodec::Msbc;
    AudioQuality quality = AudioQuality::High;
    std::string dspDevice;
    std::uint32_t sampleRate = 0;
    std::uint8_t channels = 0;

    [[nodiscard]] bool present() const noexcept { return !availableProfiles.empty(); }
    [[nodiscard]] std::vector<std::string> availableCodecs() const;
    [[nodiscard]] AudioCodec activeCodec() const noexcept;

    bool operator==(const AudioState&) const = default;
  };

  struct DeviceState {
    std::string adapterPath;
    std::string path;
    BdAddr address{};
    AddressType addressType = AddressType::Public;
    std::string name;
    std::string alias;
    std::string icon;
    std::uint32_t deviceClass = 0;
    std::uint16_t appearance = 0;
    bool paired = false;
    bool bonded = false;
    bool trusted = false;
    bool blocked = false;
    bool connected = false;
    bool legacyPairing = false;
    bool servicesResolved = false;
    bool wakeAllowed = true;
    std::optional<std::int16_t> rssi;
    std::optional<std::int16_t> txPower;
    std::vector<std::string> uuids;
    std::string modalias;
    BatteryState battery;
    AudioState audio;
    std::uint16_t aclHandle = 0;
    std::array<std::uint8_t, 16> linkKey{};
    bool hasLinkKey = false;
    std::uint8_t linkKeyType = 0;
    std::uint8_t ioCapability = 0;
    DeviceTransport transport = DeviceTransport::Auto;
    bool hasLtk = false;
    std::array<std::uint8_t, 16> ltk{};
    std::uint16_t ltkEdiv = 0;
    std::uint64_t ltkRand = 0;
    bool ltkAuthenticated = false;
    std::uint8_t ltkKeySize = 16;
    bool hasIrk = false;
    std::array<std::uint8_t, 16> irk{};
    std::uint16_t vendorIdSource = 0;
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    std::uint16_t productVersion = 0;
    std::uint16_t hidControlPsm = 0x0011U;
    std::uint16_t hidInterruptPsm = 0x0013U;
    bool hidBootDevice = false;
    std::vector<std::uint8_t> hidReportMap;

    bool operator==(const DeviceState&) const = default;
  };

  struct DiscoveryFilter {
    std::vector<std::string> uuids;
    std::optional<std::int16_t> rssi;
    std::optional<std::uint16_t> pathloss;
    std::string transport = "auto";
    bool duplicateData = false;
    bool discoverable = false;
    std::string pattern;

    bool operator==(const DiscoveryFilter&) const = default;
  };

  enum class PairingKind : std::uint8_t {
    PinCode = 0,
    DisplayPinCode,
    Passkey,
    DisplayPasskey,
    Confirmation,
    Authorization,
    AuthorizeService,
  };

  struct PairingRequest {
    PairingKind kind = PairingKind::Confirmation;
    std::string devicePath;
    std::string pinCode;
    std::string serviceUuid;
    std::uint32_t passkey = 0;
    std::uint16_t entered = 0;
  };

  struct PairingReply {
    bool accepted = false;
    BluezError rejectError = BluezError::AuthenticationRejected;
    std::string pinCode;
    std::uint32_t passkey = 0;
  };

  struct AgentRegistration {
    std::string ownerBusName;
    std::string objectPath;
    AgentCapability capability = AgentCapability::DisplayYesNo;
    bool isDefault = false;
  };

  struct ProfileRegistration {
    std::string ownerBusName;
    std::string objectPath;
    std::string uuid;
    std::string name;
    std::string service;
    std::string role;
    std::uint16_t channel = 0;
    std::uint16_t psm = 0;
    bool requireAuthentication = false;
    bool requireAuthorization = false;
    bool autoConnect = false;
  };

  enum class PropertyValueKind : std::uint8_t {
    Bool = 0,
    Uint8,
    Int16,
    Uint16,
    Uint32,
    String,
    ObjectPath,
    StringArray,
  };

  struct PropertyValue {
    PropertyValueKind kind = PropertyValueKind::Bool;
    bool boolVal = false;
    std::uint8_t u8Val = 0;
    std::int16_t i16Val = 0;
    std::uint16_t u16Val = 0;
    std::uint32_t u32Val = 0;
    std::string strVal;
    std::vector<std::string> strArrayVal;

    [[nodiscard]] static PropertyValue fromBool(bool v);
    [[nodiscard]] static PropertyValue fromUint8(std::uint8_t v);
    [[nodiscard]] static PropertyValue fromInt16(std::int16_t v);
    [[nodiscard]] static PropertyValue fromUint16(std::uint16_t v);
    [[nodiscard]] static PropertyValue fromUint32(std::uint32_t v);
    [[nodiscard]] static PropertyValue fromString(std::string v);
    [[nodiscard]] static PropertyValue fromObjectPath(std::string v);
    [[nodiscard]] static PropertyValue fromStringArray(std::vector<std::string> v);
  };

  enum class ManagerEventKind : std::uint8_t {
    AdapterAdded = 0,
    AdapterRemoved,
    AdapterPropertiesChanged,
    DeviceAdded,
    DeviceRemoved,
    DevicePropertiesChanged,
    BatteryAdded,
    BatteryRemoved,
    BatteryPropertiesChanged,
    AudioAdded,
    AudioRemoved,
    AudioPropertiesChanged,
  };

  struct ManagerEvent {
    ManagerEventKind kind = ManagerEventKind::AdapterPropertiesChanged;
    std::string objectPath;
    std::vector<std::string> changedProperties;
    std::optional<AdapterState> adapter;
    std::optional<DeviceState> device;
  };

} // namespace bsdbluezd

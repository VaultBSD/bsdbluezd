/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace bsdbluezd::hci {

  inline constexpr std::uint8_t kHciPacketCommand = 0x01;
  inline constexpr std::uint8_t kHciPacketEvent = 0x04;

  // HCI OCF/OGF opcodes (Bluetooth Core Spec Vol 4, Part E)
  inline constexpr std::uint16_t kOpInquiry = 0x0401;
  inline constexpr std::uint16_t kOpInquiryCancel = 0x0402;
  inline constexpr std::uint16_t kOpCreateConnection = 0x0405;
  inline constexpr std::uint16_t kOpDisconnect = 0x0406;
  inline constexpr std::uint16_t kOpCreateConnectionCancel = 0x0408;
  inline constexpr std::uint16_t kOpLinkKeyRequestReply = 0x040B;
  inline constexpr std::uint16_t kOpLinkKeyRequestNegReply = 0x040C;
  inline constexpr std::uint16_t kOpPinCodeRequestReply = 0x040D;
  inline constexpr std::uint16_t kOpPinCodeRequestNegReply = 0x040E;
  inline constexpr std::uint16_t kOpAuthenticationRequested = 0x0411;
  inline constexpr std::uint16_t kOpSetConnectionEncryption = 0x0413;
  inline constexpr std::uint16_t kOpRemoteNameRequest = 0x0419;
  inline constexpr std::uint16_t kOpIoCapabilityRequestReply = 0x042B;
  inline constexpr std::uint16_t kOpUserConfirmationReply = 0x042C;
  inline constexpr std::uint16_t kOpUserConfirmationNegReply = 0x042D;
  inline constexpr std::uint16_t kOpUserPasskeyReply = 0x042E;
  inline constexpr std::uint16_t kOpUserPasskeyNegReply = 0x042F;
  inline constexpr std::uint16_t kOpSetEventMask = 0x0C01;
  inline constexpr std::uint16_t kOpWriteLocalName = 0x0C13;
  inline constexpr std::uint16_t kOpReadLocalName = 0x0C14;
  inline constexpr std::uint16_t kOpWritePageTimeout = 0x0C18;
  inline constexpr std::uint16_t kOpReadScanEnable = 0x0C19;
  inline constexpr std::uint16_t kOpWriteScanEnable = 0x0C1A;
  inline constexpr std::uint16_t kOpReadClassOfDevice = 0x0C23;
  inline constexpr std::uint16_t kOpWriteClassOfDevice = 0x0C24;
  inline constexpr std::uint16_t kOpWriteInquiryMode = 0x0C45;
  inline constexpr std::uint16_t kOpReadSimplePairingMode = 0x0C55;
  inline constexpr std::uint16_t kOpWriteSimplePairingMode = 0x0C56;
  inline constexpr std::uint16_t kOpWriteLeHostSupport = 0x0C6D;
  inline constexpr std::uint16_t kOpReadLeHostSupport = 0x0C6C;
  inline constexpr std::uint16_t kOpReadSecureConnectionsHostSupport = 0x0C79;
  inline constexpr std::uint16_t kOpWriteSecureConnectionsHostSupport = 0x0C7A;
  inline constexpr std::uint16_t kOpReadBdAddr = 0x1009;
  inline constexpr std::uint16_t kOpReadRssi = 0x1405;
  inline constexpr std::uint16_t kOpLeSetEventMask = 0x2001;
  inline constexpr std::uint16_t kOpLeSetScanParameters = 0x200B;
  inline constexpr std::uint16_t kOpLeSetScanEnable = 0x200C;
  inline constexpr std::uint16_t kOpLeCreateConnection = 0x200D;
  inline constexpr std::uint16_t kOpLeCreateConnectionCancel = 0x200E;
  inline constexpr std::uint16_t kOpLeEnableEncryption = 0x2019;
  inline constexpr std::uint16_t kOpLeLongTermKeyRequestReply = 0x201A;
  inline constexpr std::uint16_t kOpLeLongTermKeyRequestNegReply = 0x201B;

  // HCI Event Codes
  inline constexpr std::uint8_t kEvtInquiryComplete = 0x01;
  inline constexpr std::uint8_t kEvtInquiryResult = 0x02;
  inline constexpr std::uint8_t kEvtConnectionComplete = 0x03;
  inline constexpr std::uint8_t kEvtDisconnectionComplete = 0x05;
  inline constexpr std::uint8_t kEvtAuthenticationComplete = 0x06;
  inline constexpr std::uint8_t kEvtRemoteNameRequestComplete = 0x07;
  inline constexpr std::uint8_t kEvtEncryptionChange = 0x08;
  inline constexpr std::uint8_t kEvtCommandComplete = 0x0E;
  inline constexpr std::uint8_t kEvtCommandStatus = 0x0F;
  inline constexpr std::uint8_t kEvtPinCodeRequest = 0x16;
  inline constexpr std::uint8_t kEvtLinkKeyRequest = 0x17;
  inline constexpr std::uint8_t kEvtLinkKeyNotification = 0x18;
  inline constexpr std::uint8_t kEvtInquiryResultWithRssi = 0x22;
  inline constexpr std::uint8_t kEvtExtendedInquiryResult = 0x2F;
  inline constexpr std::uint8_t kEvtIoCapabilityRequest = 0x31;
  inline constexpr std::uint8_t kEvtIoCapabilityResponse = 0x32;
  inline constexpr std::uint8_t kEvtUserConfirmationRequest = 0x33;
  inline constexpr std::uint8_t kEvtUserPasskeyRequest = 0x34;
  inline constexpr std::uint8_t kEvtSimplePairingComplete = 0x36;
  inline constexpr std::uint8_t kEvtUserPasskeyNotification = 0x3B;
  inline constexpr std::uint8_t kEvtLeMeta = 0x3E;

  inline constexpr std::uint8_t kLeSubEvtConnectionComplete = 0x01;
  inline constexpr std::uint8_t kLeSubEvtAdvertisingReport = 0x02;
  inline constexpr std::uint8_t kLeSubEvtConnectionUpdateComplete = 0x03;
  inline constexpr std::uint8_t kLeSubEvtReadRemoteFeaturesComplete = 0x04;
  inline constexpr std::uint8_t kLeSubEvtLongTermKeyRequest = 0x05;
  inline constexpr std::uint8_t kLeSubEvtEnhancedConnectionComplete = 0x0A;
  inline constexpr std::uint8_t kLeSubEvtExtendedAdvertisingReport = 0x0D;

  /// Default LE event mask covering only subevents 0x01..0x05 so FreeBSD ng_hci_evnt receives legacy/basic events.
  inline constexpr std::uint64_t kDefaultLeEventMask = 0x000000000000001FULL;

  /// @brief HCI link_type for synchronous SCO audio links.
  inline constexpr std::uint8_t kLinkTypeSco = 0x00;
  /// @brief HCI link_type for ACL data connections.
  inline constexpr std::uint8_t kLinkTypeAcl = 0x01;
  /// @brief HCI link_type for synchronous eSCO audio links.
  inline constexpr std::uint8_t kLinkTypeEsco = 0x02;

  struct EirData {
    std::string localName;
    std::vector<std::string> serviceUuids;
    std::optional<std::int8_t> txPower;
    std::optional<std::uint16_t> appearance;
    std::optional<std::uint8_t> flags;
    std::optional<std::uint16_t> manufacturerId;
    std::vector<std::uint8_t> manufacturerData;
  };

  struct EvtInquiryComplete {
    std::uint8_t status = 0;
  };

  struct DiscoveryEntry {
    BdAddr address{};
    std::uint8_t pageScanRepMode = 0;
    std::uint32_t deviceClass = 0;
    std::uint16_t clockOffset = 0;
    std::optional<std::int8_t> rssi;
    EirData eir;
  };

  struct EvtInquiryResult {
    std::vector<DiscoveryEntry> entries;
  };

  struct EvtRemoteNameComplete {
    std::uint8_t status = 0;
    BdAddr address{};
    std::string name;
  };

  struct EvtConnectionComplete {
    std::uint8_t status = 0;
    std::uint16_t handle = 0;
    BdAddr address{};
    std::uint8_t linkType = kLinkTypeAcl;
    std::uint8_t encryptionEnabled = 0;
  };

  struct EvtDisconnectionComplete {
    std::uint8_t status = 0;
    std::uint16_t handle = 0;
    std::uint8_t reason = 0;
  };

  struct EvtAuthenticationComplete {
    std::uint8_t status = 0;
    std::uint16_t handle = 0;
  };

  struct EvtEncryptionChange {
    std::uint8_t status = 0;
    std::uint16_t handle = 0;
    std::uint8_t enabled = 0;
  };

  struct EvtCommandComplete {
    std::uint8_t numCmdPackets = 0;
    std::uint16_t opcode = 0;
    std::uint8_t status = 0;
    std::vector<std::uint8_t> returnParams;
  };

  struct EvtCommandStatus {
    std::uint8_t status = 0;
    std::uint8_t numCmdPackets = 0;
    std::uint16_t opcode = 0;
  };

  struct EvtPinCodeRequest {
    BdAddr address{};
  };

  struct EvtLinkKeyRequest {
    BdAddr address{};
  };

  struct EvtLinkKeyNotification {
    BdAddr address{};
    std::array<std::uint8_t, 16> linkKey{};
    std::uint8_t keyType = 0;
  };

  struct EvtIoCapabilityRequest {
    BdAddr address{};
  };

  struct EvtIoCapabilityResponse {
    BdAddr address{};
    std::uint8_t ioCapability = 0;
    std::uint8_t oobPresent = 0;
    std::uint8_t authRequirements = 0;
  };

  struct EvtUserConfirmationRequest {
    BdAddr address{};
    std::uint32_t numericValue = 0;
  };

  struct EvtUserPasskeyRequest {
    BdAddr address{};
  };

  struct EvtUserPasskeyNotification {
    BdAddr address{};
    std::uint32_t passkey = 0;
  };

  struct EvtSimplePairingComplete {
    std::uint8_t status = 0;
    BdAddr address{};
  };

  struct EvtLeConnectionComplete {
    std::uint8_t status = 0;
    std::uint16_t handle = 0;
    std::uint8_t role = 0;
    AddressType peerAddressType = AddressType::Public;
    BdAddr address{};
    std::uint16_t interval = 0;
    std::uint16_t latency = 0;
    std::uint16_t supervisionTimeout = 0;
  };

  struct LeAdvertisingReportItem {
    std::uint8_t eventType = 0;
    AddressType addressType = AddressType::Public;
    BdAddr address{};
    std::vector<std::uint8_t> data;
    std::optional<std::int8_t> rssi;
  };

  struct EvtLeAdvertisingReport {
    std::vector<LeAdvertisingReportItem> reports;
  };

  struct EvtLeLongTermKeyRequest {
    std::uint16_t handle = 0;
    std::uint64_t randomNumber = 0;
    std::uint16_t encryptedDiversifier = 0;
  };

  using DecodedHciEvent = std::variant<
      EvtInquiryComplete, EvtInquiryResult, EvtRemoteNameComplete, EvtConnectionComplete, EvtDisconnectionComplete,
      EvtAuthenticationComplete, EvtEncryptionChange, EvtCommandComplete, EvtCommandStatus, EvtPinCodeRequest,
      EvtLinkKeyRequest, EvtLinkKeyNotification, EvtIoCapabilityRequest, EvtIoCapabilityResponse,
      EvtUserConfirmationRequest, EvtUserPasskeyRequest, EvtUserPasskeyNotification, EvtSimplePairingComplete,
      EvtLeConnectionComplete, EvtLeAdvertisingReport, EvtLeLongTermKeyRequest>;

  // Command builders (packet type 0x01 + opcode + length + params)
  [[nodiscard]] std::vector<std::uint8_t> buildInquiryCmd(std::uint8_t length128s, std::uint8_t numResponses);
  [[nodiscard]] std::vector<std::uint8_t> buildSimpleCmd(std::uint16_t opcode);
  [[nodiscard]] std::vector<std::uint8_t> buildWriteScanEnableCmd(std::uint8_t scanEnable);
  [[nodiscard]] std::vector<std::uint8_t> buildWritePageTimeoutCmd(std::uint16_t slots);
  [[nodiscard]] std::vector<std::uint8_t> buildWriteLocalNameCmd(std::string_view name);
  [[nodiscard]] std::vector<std::uint8_t> buildWriteUint8Cmd(std::uint16_t opcode, std::uint8_t value);
  [[nodiscard]] std::vector<std::uint8_t> buildWriteClassOfDeviceCmd(std::uint32_t cod);
  [[nodiscard]] std::vector<std::uint8_t> buildRemoteNameRequestCmd(const BdAddr& addr, std::uint8_t psRepMode);
  [[nodiscard]] std::vector<std::uint8_t> buildCreateConnectionCmd(const BdAddr& addr, std::uint8_t psRepMode);
  [[nodiscard]] std::vector<std::uint8_t> buildDisconnectCmd(std::uint16_t handle, std::uint8_t reason = 0x13);
  [[nodiscard]] std::vector<std::uint8_t> buildAuthenticationRequestedCmd(std::uint16_t handle);
  [[nodiscard]] std::vector<std::uint8_t> buildSetConnectionEncryptionCmd(std::uint16_t handle, bool enable);
  [[nodiscard]] std::vector<std::uint8_t> buildReadRssiCmd(std::uint16_t handle);
  [[nodiscard]] std::vector<std::uint8_t> buildIoCapReplyCmd(const BdAddr& addr, std::uint8_t ioCap, std::uint8_t auth);
  [[nodiscard]] std::vector<std::uint8_t> buildBdAddrOnlyCmd(std::uint16_t opcode, const BdAddr& addr);
  [[nodiscard]] std::vector<std::uint8_t> buildUserPasskeyReplyCmd(const BdAddr& addr, std::uint32_t passkey);
  [[nodiscard]] std::vector<std::uint8_t> buildPinCodeReplyCmd(const BdAddr& addr, std::string_view pin);
  [[nodiscard]] std::vector<std::uint8_t>
  buildLinkKeyReplyCmd(const BdAddr& addr, std::span<const std::uint8_t, 16> key);

  // Pure BLE command builders
  [[nodiscard]] std::vector<std::uint8_t> buildWriteLeHostSupportCmd(bool leSupported, bool simultaneous = false);
  [[nodiscard]] std::vector<std::uint8_t> buildLeSetEventMaskCmd(std::uint64_t mask = kDefaultLeEventMask);
  [[nodiscard]] std::vector<std::uint8_t> buildLeSetScanParametersCmd(
      bool active = true, std::uint16_t interval = 0x0060, std::uint16_t window = 0x0030,
      std::uint8_t ownAddrType = 0x00, std::uint8_t filterPolicy = 0x00
  );
  [[nodiscard]] std::vector<std::uint8_t> buildLeSetScanEnableCmd(bool enable, bool filterDuplicates = false);
  [[nodiscard]] std::vector<std::uint8_t> buildLeEnableEncryptionCmd(
      std::uint16_t handle, std::uint64_t randomNumber, std::uint16_t ediv, const std::array<std::uint8_t, 16>& ltk
  );
  [[nodiscard]] std::vector<std::uint8_t>
  buildLeLtkReplyCmd(std::uint16_t handle, const std::array<std::uint8_t, 16>& ltk);
  [[nodiscard]] std::vector<std::uint8_t> buildLeLtkNegReplyCmd(std::uint16_t handle);

  // Pure decoders
  [[nodiscard]] EirData parseEirData(std::span<const std::uint8_t> raw);
  [[nodiscard]] std::optional<DecodedHciEvent> decodeHciEvent(std::span<const std::uint8_t> packet);
  [[nodiscard]] std::string_view iconForClassOfDevice(std::uint32_t cod) noexcept;
  [[nodiscard]] std::string_view iconForAppearance(std::uint16_t appearance) noexcept;
  [[nodiscard]] std::string_view inferDeviceIcon(
      std::uint32_t cod, std::uint16_t appearance, std::span<const std::string> uuids, std::string_view name
  ) noexcept;
  [[nodiscard]] std::uint8_t capabilityToIoCap(AgentCapability cap) noexcept;
  [[nodiscard]] std::uint8_t capabilityToSmpIoCap(AgentCapability cap) noexcept;
  [[nodiscard]] BluezError mapHciStatusToBluezError(std::uint8_t hciStatus) noexcept;

} // namespace bsdbluezd::hci

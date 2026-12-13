/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bsdbluezd::hid {

  inline constexpr std::uint16_t kEvSyn = 0x0000U;
  inline constexpr std::uint16_t kEvKey = 0x0001U;
  inline constexpr std::uint16_t kEvRel = 0x0002U;
  inline constexpr std::uint16_t kSynReport = 0x0000U;

  inline constexpr std::uint16_t kRelX = 0x0000U;
  inline constexpr std::uint16_t kRelY = 0x0001U;
  inline constexpr std::uint16_t kRelZ = 0x0002U;
  inline constexpr std::uint16_t kRelHWheel = 0x0006U;
  inline constexpr std::uint16_t kRelWheel = 0x0008U;

  inline constexpr std::uint16_t kBtnLeft = 0x0110U;
  inline constexpr std::uint16_t kBtnRight = 0x0111U;
  inline constexpr std::uint16_t kBtnMiddle = 0x0112U;
  inline constexpr std::uint16_t kBtnSide = 0x0113U;
  inline constexpr std::uint16_t kBtnExtra = 0x0114U;
  inline constexpr std::uint16_t kBtnForward = 0x0115U;
  inline constexpr std::uint16_t kBtnBack = 0x0116U;
  inline constexpr std::uint16_t kBtnTask = 0x0117U;

  inline constexpr std::uint16_t kUsagePageGenericDesktop = 0x0001U;
  inline constexpr std::uint16_t kUsagePageKeyboard = 0x0007U;
  inline constexpr std::uint16_t kUsagePageLed = 0x0008U;
  inline constexpr std::uint16_t kUsagePageButton = 0x0009U;
  inline constexpr std::uint16_t kUsagePageConsumer = 0x000CU;

  struct EvdevEvent {
    std::uint16_t type = 0;
    std::uint16_t code = 0;
    std::int32_t value = 0;

    bool operator==(const EvdevEvent&) const = default;
  };

  struct HidField {
    std::uint32_t bitOffset = 0;
    std::uint32_t reportSize = 0;
    std::uint32_t reportCount = 0;
    std::int32_t logicalMin = 0;
    std::int32_t logicalMax = 0;
    std::uint16_t usagePage = 0;
    std::vector<std::uint16_t> usages;
    bool isRelative = false;
    bool isVariable = false;
    bool isConstant = false;
  };

  struct HidInputReportLayout {
    std::uint8_t reportId = 0;
    std::uint32_t totalBits = 0;
    std::vector<HidField> fields;
  };

  struct HidDeviceCapabilities {
    bool hasPointer = false;
    bool hasKeyboard = false;
    bool hasConsumer = false;
    std::vector<std::uint16_t> keyCodes;
    std::vector<std::uint16_t> relCodes;
  };

  struct HidReportMap {
    bool usesReportIds = false;
    std::vector<HidInputReportLayout> inputReports;
    HidDeviceCapabilities capabilities;

    [[nodiscard]] std::optional<HidInputReportLayout> findInputReport(std::uint8_t reportId) const;
  };

  [[nodiscard]] HidReportMap parseHidReportDescriptor(std::span<const std::uint8_t> raw);
  [[nodiscard]] HidReportMap createBootMouseReportMap();
  [[nodiscard]] HidReportMap createBootKeyboardReportMap();
  [[nodiscard]] std::optional<std::uint16_t>
  mapHidUsageToEvdevCode(std::uint16_t usagePage, std::uint16_t usage, std::uint16_t* outType = nullptr) noexcept;

  class HidReportSession {
  public:
    explicit HidReportSession(HidReportMap map);

    [[nodiscard]] const HidReportMap& map() const noexcept { return m_map; }
    [[nodiscard]] std::vector<EvdevEvent>
    decodeInputReport(std::span<const std::uint8_t> report, bool hasReportIdPrefix);
    [[nodiscard]] std::vector<EvdevEvent> releaseAllPressedKeys();

  private:
    HidReportMap m_map;
    std::unordered_map<std::uint8_t, std::vector<std::uint16_t>> m_arrayKeysByReport;
    std::unordered_map<std::uint32_t, std::int32_t> m_prevVarKeyValues;
  };

  struct SdpHidInfo {
    std::uint16_t controlPsm = 0x0011U;
    std::uint16_t interruptPsm = 0x0013U;
    std::vector<std::uint8_t> reportDescriptor;
    bool bootDevice = false;
    bool reconnectInitiate = true;
    bool normallyConnectable = false;
    std::uint16_t vendorIdSource = 0;
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    std::uint16_t productVersion = 0;
    bool hasHidRecord = false;
    bool hasPnpRecord = false;
  };

  struct SdpAttributeReply {
    bool complete = false;
    std::vector<std::uint8_t> attributeListsPayload;
    std::vector<std::uint8_t> continuationState;
  };

  [[nodiscard]] std::vector<std::uint8_t> buildSdpServiceSearchAttrRequest(
      std::uint16_t transactionId, std::uint16_t serviceUuid16, std::span<const std::uint8_t> continuationState = {},
      std::uint16_t maxAttrByteCount = 0x0400U
  );

  [[nodiscard]] std::optional<SdpAttributeReply>
  parseSdpServiceSearchAttrResponse(std::span<const std::uint8_t> pdu, std::uint16_t expectedTid);

  void parseSdpHidAttributeList(std::span<const std::uint8_t> attrListsSeq, SdpHidInfo& out);

} // namespace bsdbluezd::hid

/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  /// @brief Bluetooth SDP PDU identifiers (Core Spec Vol 3, Part B, Section 4.2).
  enum class SdpPduId : std::uint8_t {
    ErrorResponse = 0x01U,
    ServiceSearchRequest = 0x02U,
    ServiceSearchResponse = 0x03U,
    ServiceAttributeRequest = 0x04U,
    ServiceAttributeResponse = 0x05U,
    ServiceSearchAttributeRequest = 0x06U,
    ServiceSearchAttributeResponse = 0x07U,
  };

  /// @brief Bluetooth SDP error codes returned in SDP_ErrorResponse (Section 4.4.1).
  enum class SdpErrorCode : std::uint16_t {
    InvalidVersion = 0x0001U,
    InvalidRecordHandle = 0x0002U,
    InvalidRequestSyntax = 0x0003U,
    InvalidPduSize = 0x0004U,
    InvalidContinuationState = 0x0005U,
    InsufficientResources = 0x0006U,
  };

  /// @brief Single SDP attribute (ID + pre-encoded SDP Data Element bytes).
  struct SdpAttribute {
    std::uint16_t id = 0U;
    std::vector<std::uint8_t> encodedValue;
  };

  /// @brief Registered local SDP service record.
  struct SdpServiceRecord {
    std::uint32_t handle = 0U;
    std::vector<SdpAttribute> attributes;
    std::vector<std::array<std::uint8_t, 16>> uuids;
  };

  /// @brief Pure, unit-testable Bluetooth SDP PDU server engine.
  class SdpServer {
  public:
    /// @brief Construct server populated with the default FreeBSD local audio/PnP service records.
    explicit SdpServer(std::uint16_t maxSearchResponseBytes = 640U);

    /// @brief Construct an empty SDP server with no pre-registered records.
    [[nodiscard]] static SdpServer createEmpty(std::uint16_t maxSearchResponseBytes = 640U);

    /// @brief Process one incoming SDP request PDU and return the encoded response PDU.
    [[nodiscard]] std::vector<std::uint8_t> handlePdu(std::span<const std::uint8_t> request) const;

    /// @brief Register or replace a service record (by handle) and index its UUIDs.
    void addRecord(SdpServiceRecord record);

    /// @brief Remove all registered service records.
    void clearRecords() noexcept;

    /// @brief Configure maximum payload bytes for ServiceSearchResponse handle chunking.
    void setMaxSearchResponseBytes(std::uint16_t maxBytes) noexcept { m_maxSearchResponseBytes = maxBytes; }

    /// @brief Return all currently registered service records.
    [[nodiscard]] const std::vector<SdpServiceRecord>& records() const noexcept { return m_records; }

    /// @brief SDP Data Element encoding helpers (big-endian per Core Spec Vol 3, Part B, Section 3).
    [[nodiscard]] static std::vector<std::uint8_t> encodeUint8(std::uint8_t value);
    [[nodiscard]] static std::vector<std::uint8_t> encodeUint16(std::uint16_t value);
    [[nodiscard]] static std::vector<std::uint8_t> encodeUint32(std::uint32_t value);
    [[nodiscard]] static std::vector<std::uint8_t> encodeBool(bool value);
    [[nodiscard]] static std::vector<std::uint8_t> encodeUuid16(std::uint16_t uuid16);
    [[nodiscard]] static std::vector<std::uint8_t> encodeUuid32(std::uint32_t uuid32);
    [[nodiscard]] static std::vector<std::uint8_t> encodeUuid128(std::span<const std::uint8_t, 16> uuid128);
    [[nodiscard]] static std::vector<std::uint8_t> encodeText(std::string_view text);
    [[nodiscard]] static std::vector<std::uint8_t> encodeDes(std::span<const std::vector<std::uint8_t>> elements);
    [[nodiscard]] static std::vector<std::uint8_t> encodeDes(std::initializer_list<std::vector<std::uint8_t>> elements);
    [[nodiscard]] static std::vector<std::uint8_t> encodeDesRaw(std::span<const std::uint8_t> body);

  private:
    struct EmptyTag {};
    explicit SdpServer(EmptyTag /*unused*/, std::uint16_t maxSearchResponseBytes) noexcept
        : m_maxSearchResponseBytes(maxSearchResponseBytes) {}

    [[nodiscard]] std::vector<std::uint8_t>
    handleServiceSearch(std::uint16_t tid, std::span<const std::uint8_t> params) const;
    [[nodiscard]] std::vector<std::uint8_t>
    handleServiceAttribute(std::uint16_t tid, std::span<const std::uint8_t> params) const;
    [[nodiscard]] std::vector<std::uint8_t>
    handleServiceSearchAttribute(std::uint16_t tid, std::span<const std::uint8_t> params) const;

    void registerDefaultRecords();

    std::uint16_t m_maxSearchResponseBytes = 640U;
    std::vector<SdpServiceRecord> m_records;
  };

} // namespace bsdbluezd

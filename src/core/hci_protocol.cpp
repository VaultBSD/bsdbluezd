/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"

#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd::hci {

  namespace {

    constexpr std::uint32_t kGiAcLap = 0x9E8B33U;

    [[nodiscard]] std::uint16_t readU16Le(std::span<const std::uint8_t> data, std::size_t off) noexcept {
      return static_cast<std::uint16_t>(
          static_cast<unsigned>(data[off]) | (static_cast<unsigned>(data[off + 1U]) << 8U)
      );
    }

    [[nodiscard]] std::uint32_t readU24Le(std::span<const std::uint8_t> data, std::size_t off) noexcept {
      return static_cast<std::uint32_t>(data[off])
          | (static_cast<std::uint32_t>(data[off + 1U]) << 8U)
          | (static_cast<std::uint32_t>(data[off + 2U]) << 16U);
    }

    [[nodiscard]] std::uint32_t readU32Le(std::span<const std::uint8_t> data, std::size_t off) noexcept {
      return static_cast<std::uint32_t>(data[off])
          | (static_cast<std::uint32_t>(data[off + 1U]) << 8U)
          | (static_cast<std::uint32_t>(data[off + 2U]) << 16U)
          | (static_cast<std::uint32_t>(data[off + 3U]) << 24U);
    }

    [[nodiscard]] std::uint64_t readU64Le(std::span<const std::uint8_t> data, std::size_t off) noexcept {
      return static_cast<std::uint64_t>(readU32Le(data, off))
          | (static_cast<std::uint64_t>(readU32Le(data, off + 4U)) << 32U);
    }

    void appendU16Le(std::vector<std::uint8_t>& out, std::uint16_t val) {
      out.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(val) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(val) >> 8U) & 0xFFU));
    }

    void appendU32Le(std::vector<std::uint8_t>& out, std::uint32_t val) {
      out.push_back(static_cast<std::uint8_t>(val & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((val >> 8U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((val >> 16U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((val >> 24U) & 0xFFU));
    }

    void appendU64Le(std::vector<std::uint8_t>& out, std::uint64_t val) {
      appendU32Le(out, static_cast<std::uint32_t>(val & 0xFFFFFFFFULL));
      appendU32Le(out, static_cast<std::uint32_t>((val >> 32U) & 0xFFFFFFFFULL));
    }

    [[nodiscard]] std::vector<std::uint8_t> makeCmdHeader(std::uint16_t opcode, std::uint8_t plen) {
      std::vector<std::uint8_t> cmd;
      cmd.reserve(4U + static_cast<std::size_t>(plen));
      cmd.push_back(kHciPacketCommand);
      appendU16Le(cmd, opcode);
      cmd.push_back(plen);
      return cmd;
    }

    [[nodiscard]] std::string formatHexBytes(std::span<const std::uint8_t> bytes) {
      static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
      std::string out;
      out.reserve(bytes.size() * 2U);
      for (const std::uint8_t b : bytes) {
        out.push_back(kHex[(static_cast<unsigned>(b) >> 4U) & 0x0FU]);
        out.push_back(kHex[static_cast<unsigned>(b) & 0x0FU]);
      }
      return out;
    }

    void appendUniqueUuid(std::vector<std::string>& uuids, const std::optional<std::string>& maybeUuid) {
      if (!maybeUuid.has_value()) {
        return;
      }
      if (std::ranges::find(uuids, *maybeUuid) == uuids.end()) {
        uuids.push_back(*maybeUuid);
      }
    }

    void appendUuid16(std::vector<std::string>& uuids, std::uint16_t u16) {
      const std::array<std::uint8_t, 2> be = {
          static_cast<std::uint8_t>(static_cast<unsigned>(u16) >> 8U),
          static_cast<std::uint8_t>(static_cast<unsigned>(u16) & 0xFFU),
      };
      appendUniqueUuid(uuids, normalizeUuid(formatHexBytes(be)));
    }

    [[nodiscard]] AddressType mapLeAddressType(std::uint8_t peerAddrType) noexcept {
      return (peerAddrType == 0x01U || peerAddrType == 0x03U) ? AddressType::Random : AddressType::Public;
    }

    [[nodiscard]] bool containsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept {
      if (needle.empty() || haystack.size() < needle.size()) {
        return false;
      }
      const auto it = std::ranges::search(haystack, needle, [](char a, char b) noexcept {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
      });
      return !it.empty();
    }

    [[nodiscard]] std::string formatUuid128FromLe(std::span<const std::uint8_t, 16> le) {
      // Bluetooth EIR transmits 128-bit UUIDs in reverse (little-endian) byte order.
      std::array<std::uint8_t, 16> be{};
      for (std::size_t i = 0U; i < 16U; ++i) {
        be[i] = le[15U - i];
      }
      const std::string hex = formatHexBytes(be);
      return hex.substr(0, 8)
          + "-"
          + hex.substr(8, 4)
          + "-"
          + hex.substr(12, 4)
          + "-"
          + hex.substr(16, 4)
          + "-"
          + hex.substr(20, 12);
    }

    [[nodiscard]] BdAddr readBdAddrLe(std::span<const std::uint8_t> data, std::size_t off) noexcept {
      const std::array<std::uint8_t, 6> le = {
          data[off], data[off + 1U], data[off + 2U], data[off + 3U], data[off + 4U], data[off + 5U],
      };
      return BdAddr::fromLittleEndian(le);
    }

    [[nodiscard]] std::string extractCStringSanitized(std::span<const std::uint8_t> raw) {
      std::size_t len = 0U;
      while (len < raw.size() && raw[len] != 0U) {
        ++len;
      }
      std::string s(reinterpret_cast<const char*>(raw.data()), len);
      if (isValidUtf8Text(s, len)) {
        return s;
      }
      // Replace non-printable / invalid sequences safely so D-Bus never receives invalid UTF-8.
      std::string safe;
      safe.reserve(len);
      for (const std::uint8_t b : raw.first(len)) {
        if (b >= 0x20U && b < 0x7FU) {
          safe.push_back(static_cast<char>(b));
        } else {
          safe.push_back('?');
        }
      }
      return safe;
    }

  } // namespace

  std::vector<std::uint8_t> buildInquiryCmd(std::uint8_t length128s, std::uint8_t numResponses) {
    auto cmd = makeCmdHeader(kOpInquiry, 5U);
    cmd.push_back(static_cast<std::uint8_t>(kGiAcLap & 0xFFU));
    cmd.push_back(static_cast<std::uint8_t>((kGiAcLap >> 8U) & 0xFFU));
    cmd.push_back(static_cast<std::uint8_t>((kGiAcLap >> 16U) & 0xFFU));
    cmd.push_back(std::clamp<std::uint8_t>(length128s, 1U, 48U));
    cmd.push_back(numResponses);
    return cmd;
  }

  std::vector<std::uint8_t> buildSimpleCmd(std::uint16_t opcode) { return makeCmdHeader(opcode, 0U); }

  std::vector<std::uint8_t> buildWriteScanEnableCmd(std::uint8_t scanEnable) {
    return buildWriteUint8Cmd(kOpWriteScanEnable, scanEnable);
  }

  std::vector<std::uint8_t> buildWritePageTimeoutCmd(std::uint16_t slots) {
    auto cmd = makeCmdHeader(kOpWritePageTimeout, 2U);
    appendU16Le(cmd, slots);
    return cmd;
  }

  std::vector<std::uint8_t> buildWriteLocalNameCmd(std::string_view name) {
    auto cmd = makeCmdHeader(kOpWriteLocalName, 248U);
    const std::size_t copyLen = std::min<std::size_t>(name.size(), 247U);
    for (std::size_t i = 0U; i < copyLen; ++i) {
      cmd.push_back(static_cast<std::uint8_t>(name[i]));
    }
    cmd.resize(4U + 248U, 0U);
    return cmd;
  }

  std::vector<std::uint8_t> buildWriteUint8Cmd(std::uint16_t opcode, std::uint8_t value) {
    auto cmd = makeCmdHeader(opcode, 1U);
    cmd.push_back(value);
    return cmd;
  }

  std::vector<std::uint8_t> buildWriteClassOfDeviceCmd(std::uint32_t cod) {
    auto cmd = makeCmdHeader(kOpWriteClassOfDevice, 3U);
    cmd.push_back(static_cast<std::uint8_t>(cod & 0xFFU));
    cmd.push_back(static_cast<std::uint8_t>((cod >> 8U) & 0xFFU));
    cmd.push_back(static_cast<std::uint8_t>((cod >> 16U) & 0xFFU));
    return cmd;
  }

  std::vector<std::uint8_t> buildRemoteNameRequestCmd(const BdAddr& addr, std::uint8_t psRepMode) {
    auto cmd = makeCmdHeader(kOpRemoteNameRequest, 10U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    cmd.push_back(psRepMode);
    cmd.push_back(0x00U); // reserved
    appendU16Le(cmd, 0x0000U);
    return cmd;
  }

  std::vector<std::uint8_t> buildCreateConnectionCmd(const BdAddr& addr, std::uint8_t psRepMode) {
    auto cmd = makeCmdHeader(kOpCreateConnection, 13U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    appendU16Le(cmd, 0xCC18U); // DM1/DH1/DM3/DH3/DM5/DH5
    cmd.push_back(psRepMode);
    cmd.push_back(0x00U); // reserved
    appendU16Le(cmd, 0x0000U);
    cmd.push_back(0x01U); // allow role switch
    return cmd;
  }

  std::vector<std::uint8_t> buildDisconnectCmd(std::uint16_t handle, std::uint8_t reason) {
    auto cmd = makeCmdHeader(kOpDisconnect, 3U);
    appendU16Le(cmd, handle);
    cmd.push_back(reason);
    return cmd;
  }

  std::vector<std::uint8_t> buildAuthenticationRequestedCmd(std::uint16_t handle) {
    auto cmd = makeCmdHeader(kOpAuthenticationRequested, 2U);
    appendU16Le(cmd, handle);
    return cmd;
  }

  std::vector<std::uint8_t> buildSetConnectionEncryptionCmd(std::uint16_t handle, bool enable) {
    auto cmd = makeCmdHeader(kOpSetConnectionEncryption, 3U);
    appendU16Le(cmd, handle);
    cmd.push_back(enable ? 0x01U : 0x00U);
    return cmd;
  }

  std::vector<std::uint8_t> buildReadRssiCmd(std::uint16_t handle) {
    auto cmd = makeCmdHeader(kOpReadRssi, 2U);
    appendU16Le(cmd, handle);
    return cmd;
  }

  std::vector<std::uint8_t> buildIoCapReplyCmd(const BdAddr& addr, std::uint8_t ioCap, std::uint8_t auth) {
    auto cmd = makeCmdHeader(kOpIoCapabilityRequestReply, 9U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    cmd.push_back(ioCap);
    cmd.push_back(0x00U); // OOB not present
    cmd.push_back(auth);
    return cmd;
  }

  std::vector<std::uint8_t> buildBdAddrOnlyCmd(std::uint16_t opcode, const BdAddr& addr) {
    auto cmd = makeCmdHeader(opcode, 6U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    return cmd;
  }

  std::vector<std::uint8_t> buildUserPasskeyReplyCmd(const BdAddr& addr, std::uint32_t passkey) {
    auto cmd = makeCmdHeader(kOpUserPasskeyReply, 10U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    appendU32Le(cmd, passkey);
    return cmd;
  }

  std::vector<std::uint8_t> buildPinCodeReplyCmd(const BdAddr& addr, std::string_view pin) {
    auto cmd = makeCmdHeader(kOpPinCodeRequestReply, 23U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    const std::uint8_t pinLen = static_cast<std::uint8_t>(std::min<std::size_t>(pin.size(), 16U));
    cmd.push_back(pinLen);
    for (std::size_t i = 0U; i < pinLen; ++i) {
      cmd.push_back(static_cast<std::uint8_t>(pin[i]));
    }
    cmd.resize(4U + 23U, 0U);
    return cmd;
  }

  std::vector<std::uint8_t> buildLinkKeyReplyCmd(const BdAddr& addr, std::span<const std::uint8_t, 16> key) {
    auto cmd = makeCmdHeader(kOpLinkKeyRequestReply, 22U);
    const auto le = addr.toLittleEndian();
    cmd.insert(cmd.end(), le.begin(), le.end());
    cmd.insert(cmd.end(), key.begin(), key.end());
    return cmd;
  }

  std::vector<std::uint8_t> buildWriteLeHostSupportCmd(bool leSupported, bool simultaneous) {
    auto cmd = makeCmdHeader(kOpWriteLeHostSupport, 2U);
    cmd.push_back(leSupported ? 0x01U : 0x00U);
    cmd.push_back((leSupported && simultaneous) ? 0x01U : 0x00U);
    return cmd;
  }

  std::vector<std::uint8_t> buildLeSetEventMaskCmd(std::uint64_t mask) {
    auto cmd = makeCmdHeader(kOpLeSetEventMask, 8U);
    appendU64Le(cmd, mask);
    return cmd;
  }

  std::vector<std::uint8_t> buildLeSetScanParametersCmd(
      bool active, std::uint16_t interval, std::uint16_t window, std::uint8_t ownAddrType, std::uint8_t filterPolicy
  ) {
    auto cmd = makeCmdHeader(kOpLeSetScanParameters, 7U);
    cmd.push_back(active ? 0x01U : 0x00U);
    appendU16Le(cmd, interval);
    appendU16Le(cmd, window);
    cmd.push_back(ownAddrType);
    cmd.push_back(filterPolicy);
    return cmd;
  }

  std::vector<std::uint8_t> buildLeSetScanEnableCmd(bool enable, bool filterDuplicates) {
    auto cmd = makeCmdHeader(kOpLeSetScanEnable, 2U);
    cmd.push_back(enable ? 0x01U : 0x00U);
    cmd.push_back(filterDuplicates ? 0x01U : 0x00U);
    return cmd;
  }

  std::vector<std::uint8_t> buildLeEnableEncryptionCmd(
      std::uint16_t handle, std::uint64_t randomNumber, std::uint16_t ediv, const std::array<std::uint8_t, 16>& ltk
  ) {
    auto cmd = makeCmdHeader(kOpLeEnableEncryption, 28U);
    appendU16Le(cmd, static_cast<std::uint16_t>(handle & 0x0FFFU));
    appendU64Le(cmd, randomNumber);
    appendU16Le(cmd, ediv);
    cmd.insert(cmd.end(), ltk.begin(), ltk.end());
    return cmd;
  }

  std::vector<std::uint8_t> buildLeLtkReplyCmd(std::uint16_t handle, const std::array<std::uint8_t, 16>& ltk) {
    auto cmd = makeCmdHeader(kOpLeLongTermKeyRequestReply, 18U);
    appendU16Le(cmd, static_cast<std::uint16_t>(handle & 0x0FFFU));
    cmd.insert(cmd.end(), ltk.begin(), ltk.end());
    return cmd;
  }

  std::vector<std::uint8_t> buildLeLtkNegReplyCmd(std::uint16_t handle) {
    auto cmd = makeCmdHeader(kOpLeLongTermKeyRequestNegReply, 2U);
    appendU16Le(cmd, static_cast<std::uint16_t>(handle & 0x0FFFU));
    return cmd;
  }

  EirData parseEirData(std::span<const std::uint8_t> raw) {
    EirData out{};
    std::size_t pos = 0U;
    std::string shortenedName;
    while (pos < raw.size()) {
      const std::uint8_t len = raw[pos];
      if (len == 0U) {
        break;
      }
      if (pos + 1U + static_cast<std::size_t>(len) > raw.size()) {
        break;
      }
      const std::uint8_t adType = raw[pos + 1U];
      const std::span<const std::uint8_t> payload = raw.subspan(pos + 2U, static_cast<std::size_t>(len) - 1U);

      switch (adType) {
      case 0x02U: // Incomplete list of 16-bit UUIDs
      case 0x03U: // Complete list of 16-bit UUIDs
        for (std::size_t i = 0U; i + 2U <= payload.size(); i += 2U) {
          appendUuid16(out.serviceUuids, readU16Le(payload, i));
        }
        break;
      case 0x01U: // Flags
        if (!payload.empty()) {
          out.flags = payload[0];
        }
        break;
      case 0x04U: // Incomplete list of 32-bit UUIDs
      case 0x05U: // Complete list of 32-bit UUIDs
        for (std::size_t i = 0U; i + 4U <= payload.size(); i += 4U) {
          const std::uint32_t u32 = readU32Le(payload, i);
          const std::array<std::uint8_t, 4> be = {
              static_cast<std::uint8_t>((u32 >> 24U) & 0xFFU),
              static_cast<std::uint8_t>((u32 >> 16U) & 0xFFU),
              static_cast<std::uint8_t>((u32 >> 8U) & 0xFFU),
              static_cast<std::uint8_t>(u32 & 0xFFU),
          };
          appendUniqueUuid(out.serviceUuids, normalizeUuid(formatHexBytes(be)));
        }
        break;
      case 0x06U: // Incomplete list of 128-bit UUIDs
      case 0x07U: // Complete list of 128-bit UUIDs
        for (std::size_t i = 0U; i + 16U <= payload.size(); i += 16U) {
          std::array<std::uint8_t, 16> le{};
          std::copy_n(payload.data() + i, 16U, le.begin());
          appendUniqueUuid(out.serviceUuids, normalizeUuid(formatUuid128FromLe(le)));
        }
        break;
      case 0x08U: // Shortened local name
        if (shortenedName.empty()) {
          shortenedName = extractCStringSanitized(payload);
        }
        break;
      case 0x09U: // Complete local name
        out.localName = extractCStringSanitized(payload);
        break;
      case 0x0AU: // TX Power Level
        if (!payload.empty()) {
          out.txPower = static_cast<std::int8_t>(payload[0]);
        }
        break;
      case 0x16U: // Service Data - 16-bit UUID
        if (payload.size() >= 2U) {
          appendUuid16(out.serviceUuids, readU16Le(payload, 0U));
        }
        break;
      case 0x19U: // Appearance
        if (payload.size() >= 2U) {
          out.appearance = readU16Le(payload, 0U);
        }
        break;
      case 0xFFU: // Manufacturer Specific Data
        if (payload.size() >= 2U) {
          out.manufacturerId = readU16Le(payload, 0U);
          out.manufacturerData.assign(payload.begin() + 2, payload.end());
        }
        break;
      default:
        break;
      }

      pos += 1U + static_cast<std::size_t>(len);
    }

    if (out.localName.empty() && !shortenedName.empty()) {
      out.localName = std::move(shortenedName);
    }
    return out;
  }

  std::optional<DecodedHciEvent> decodeHciEvent(std::span<const std::uint8_t> packet) {
    if (packet.empty()) {
      return std::nullopt;
    }
    const std::size_t offset = (packet[0] == kHciPacketEvent) ? 1U : 0U;
    if (packet.size() < offset + 2U) {
      return std::nullopt;
    }
    const std::uint8_t code = packet[offset];
    const std::size_t plen = packet[offset + 1U];
    if (packet.size() < offset + 2U + plen) {
      return std::nullopt;
    }
    const std::span<const std::uint8_t> p = packet.subspan(offset + 2U, plen);

    switch (code) {
    case kEvtInquiryComplete:
      if (p.empty()) {
        return std::nullopt;
      }
      return EvtInquiryComplete{.status = p[0]};

    case kEvtInquiryResult: {
      if (p.empty()) {
        return std::nullopt;
      }
      const std::size_t count = p[0];
      if (p.size() < 1U + (count * 14U)) {
        return std::nullopt;
      }
      EvtInquiryResult ev{};
      ev.entries.reserve(count);
      for (std::size_t i = 0U; i < count; ++i) {
        const std::size_t base = 1U + (i * 14U);
        DiscoveryEntry e{};
        e.address = readBdAddrLe(p, base);
        e.pageScanRepMode = p[base + 6U];
        e.deviceClass = readU24Le(p, base + 9U);
        e.clockOffset = readU16Le(p, base + 12U);
        ev.entries.push_back(std::move(e));
      }
      return ev;
    }

    case kEvtInquiryResultWithRssi: {
      if (p.empty()) {
        return std::nullopt;
      }
      const std::size_t count = p[0];
      if (p.size() < 1U + (count * 14U)) {
        return std::nullopt;
      }
      EvtInquiryResult ev{};
      ev.entries.reserve(count);
      for (std::size_t i = 0U; i < count; ++i) {
        const std::size_t base = 1U + (i * 14U);
        DiscoveryEntry e{};
        e.address = readBdAddrLe(p, base);
        e.pageScanRepMode = p[base + 6U];
        e.deviceClass = readU24Le(p, base + 8U);
        e.clockOffset = readU16Le(p, base + 11U);
        e.rssi = static_cast<std::int8_t>(p[base + 13U]);
        ev.entries.push_back(std::move(e));
      }
      return ev;
    }

    case kEvtExtendedInquiryResult: {
      if (p.size() < 15U || p[0] != 1U) {
        return std::nullopt;
      }
      EvtInquiryResult ev{};
      DiscoveryEntry e{};
      e.address = readBdAddrLe(p, 1U);
      e.pageScanRepMode = p[7U];
      e.deviceClass = readU24Le(p, 9U);
      e.clockOffset = readU16Le(p, 12U);
      e.rssi = static_cast<std::int8_t>(p[14U]);
      e.eir = parseEirData(p.subspan(15U));
      ev.entries.push_back(std::move(e));
      return ev;
    }

    case kEvtConnectionComplete:
      if (p.size() < 11U) {
        return std::nullopt;
      }
      return EvtConnectionComplete{
          .status = p[0],
          .handle = static_cast<std::uint16_t>(readU16Le(p, 1U) & 0x0FFFU),
          .address = readBdAddrLe(p, 3U),
          .linkType = p[9],
          .encryptionEnabled = p[10],
      };

    case kEvtDisconnectionComplete:
      if (p.size() < 4U) {
        return std::nullopt;
      }
      return EvtDisconnectionComplete{
          .status = p[0],
          .handle = static_cast<std::uint16_t>(readU16Le(p, 1U) & 0x0FFFU),
          .reason = p[3],
      };

    case kEvtAuthenticationComplete:
      if (p.size() < 3U) {
        return std::nullopt;
      }
      return EvtAuthenticationComplete{
          .status = p[0],
          .handle = static_cast<std::uint16_t>(readU16Le(p, 1U) & 0x0FFFU),
      };

    case kEvtRemoteNameRequestComplete:
      if (p.size() < 7U) {
        return std::nullopt;
      }
      return EvtRemoteNameComplete{
          .status = p[0],
          .address = readBdAddrLe(p, 1U),
          .name = extractCStringSanitized(p.subspan(7U)),
      };

    case kEvtEncryptionChange:
      if (p.size() < 4U) {
        return std::nullopt;
      }
      return EvtEncryptionChange{
          .status = p[0],
          .handle = static_cast<std::uint16_t>(readU16Le(p, 1U) & 0x0FFFU),
          .enabled = p[3],
      };

    case kEvtCommandComplete: {
      if (p.size() < 3U) {
        return std::nullopt;
      }
      EvtCommandComplete ev{};
      ev.numCmdPackets = p[0];
      ev.opcode = readU16Le(p, 1U);
      ev.status = p.size() >= 4U ? p[3] : 0U;
      if (p.size() > 3U) {
        ev.returnParams.assign(p.begin() + 3, p.end());
      }
      return ev;
    }

    case kEvtCommandStatus:
      if (p.size() < 4U) {
        return std::nullopt;
      }
      return EvtCommandStatus{
          .status = p[0],
          .numCmdPackets = p[1],
          .opcode = readU16Le(p, 2U),
      };

    case kEvtPinCodeRequest:
      if (p.size() < 6U) {
        return std::nullopt;
      }
      return EvtPinCodeRequest{.address = readBdAddrLe(p, 0U)};

    case kEvtLinkKeyRequest:
      if (p.size() < 6U) {
        return std::nullopt;
      }
      return EvtLinkKeyRequest{.address = readBdAddrLe(p, 0U)};

    case kEvtLinkKeyNotification: {
      if (p.size() < 23U) {
        return std::nullopt;
      }
      EvtLinkKeyNotification ev{};
      ev.address = readBdAddrLe(p, 0U);
      std::copy_n(p.data() + 6U, 16U, ev.linkKey.begin());
      ev.keyType = p[22U];
      return ev;
    }

    case kEvtIoCapabilityRequest:
      if (p.size() < 6U) {
        return std::nullopt;
      }
      return EvtIoCapabilityRequest{.address = readBdAddrLe(p, 0U)};

    case kEvtIoCapabilityResponse:
      if (p.size() < 9U) {
        return std::nullopt;
      }
      return EvtIoCapabilityResponse{
          .address = readBdAddrLe(p, 0U),
          .ioCapability = p[6],
          .oobPresent = p[7],
          .authRequirements = p[8],
      };

    case kEvtUserConfirmationRequest:
      if (p.size() < 10U) {
        return std::nullopt;
      }
      return EvtUserConfirmationRequest{
          .address = readBdAddrLe(p, 0U),
          .numericValue = readU32Le(p, 6U),
      };

    case kEvtUserPasskeyRequest:
      if (p.size() < 6U) {
        return std::nullopt;
      }
      return EvtUserPasskeyRequest{.address = readBdAddrLe(p, 0U)};

    case kEvtSimplePairingComplete:
      if (p.size() < 7U) {
        return std::nullopt;
      }
      return EvtSimplePairingComplete{
          .status = p[0],
          .address = readBdAddrLe(p, 1U),
      };

    case kEvtUserPasskeyNotification:
      if (p.size() < 10U) {
        return std::nullopt;
      }
      return EvtUserPasskeyNotification{
          .address = readBdAddrLe(p, 0U),
          .passkey = readU32Le(p, 6U),
      };

    case kEvtLeMeta: {
      if (p.empty()) {
        return std::nullopt;
      }
      const std::uint8_t sub = p[0];
      const auto body = p.subspan(1U);
      switch (sub) {
      case kLeSubEvtConnectionComplete:
        if (body.size() < 18U) {
          return std::nullopt;
        }
        return EvtLeConnectionComplete{
            .status = body[0],
            .handle = static_cast<std::uint16_t>(readU16Le(body, 1U) & 0x0FFFU),
            .role = body[3],
            .peerAddressType = mapLeAddressType(body[4]),
            .address = readBdAddrLe(body, 5U),
            .interval = readU16Le(body, 11U),
            .latency = readU16Le(body, 13U),
            .supervisionTimeout = readU16Le(body, 15U),
        };
      case kLeSubEvtEnhancedConnectionComplete:
        if (body.size() < 30U) {
          return std::nullopt;
        }
        return EvtLeConnectionComplete{
            .status = body[0],
            .handle = static_cast<std::uint16_t>(readU16Le(body, 1U) & 0x0FFFU),
            .role = body[3],
            .peerAddressType = mapLeAddressType(body[4]),
            .address = readBdAddrLe(body, 5U),
            .interval = readU16Le(body, 23U),
            .latency = readU16Le(body, 25U),
            .supervisionTimeout = readU16Le(body, 27U),
        };
      case kLeSubEvtAdvertisingReport: {
        if (body.empty()) {
          return std::nullopt;
        }
        const std::size_t count = body[0];
        std::size_t off = 1U;
        EvtLeAdvertisingReport out;
        out.reports.reserve(count);
        for (std::size_t i = 0U; i < count; ++i) {
          if (off + 9U > body.size()) {
            return std::nullopt;
          }
          const std::uint8_t dataLen = body[off + 8U];
          if (off + 9U + dataLen + 1U > body.size()) {
            return std::nullopt;
          }
          LeAdvertisingReportItem item;
          item.eventType = body[off];
          item.addressType = mapLeAddressType(body[off + 1U]);
          item.address = readBdAddrLe(body, off + 2U);
          item.data.assign(
              body.begin() + static_cast<std::ptrdiff_t>(off + 9U),
              body.begin() + static_cast<std::ptrdiff_t>(off + 9U + dataLen)
          );
          const auto rawRssi = static_cast<std::int8_t>(body[off + 9U + dataLen]);
          if (rawRssi != 127) {
            item.rssi = rawRssi;
          }
          out.reports.push_back(std::move(item));
          off += 9U + static_cast<std::size_t>(dataLen) + 1U;
        }
        return out;
      }
      case kLeSubEvtExtendedAdvertisingReport: {
        if (body.empty()) {
          return std::nullopt;
        }
        const std::size_t count = body[0];
        std::size_t off = 1U;
        EvtLeAdvertisingReport out;
        out.reports.reserve(count);
        for (std::size_t i = 0U; i < count; ++i) {
          if (off + 24U > body.size()) {
            return std::nullopt;
          }
          const std::uint16_t extEvt = readU16Le(body, off);
          const std::uint8_t dataLen = body[off + 23U];
          if (off + 24U + dataLen > body.size()) {
            return std::nullopt;
          }
          std::uint8_t legacyType = 0x03U;
          if ((extEvt & 0x08U) != 0U) {
            legacyType = 0x04U;
          } else if ((extEvt & 0x04U) != 0U) {
            legacyType = 0x01U;
          } else if ((extEvt & 0x01U) != 0U) {
            legacyType = 0x00U;
          } else if ((extEvt & 0x02U) != 0U) {
            legacyType = 0x02U;
          }
          LeAdvertisingReportItem item;
          item.eventType = legacyType;
          item.addressType = mapLeAddressType(body[off + 2U]);
          item.address = readBdAddrLe(body, off + 3U);
          const auto rawRssi = static_cast<std::int8_t>(body[off + 13U]);
          if (rawRssi != 127) {
            item.rssi = rawRssi;
          }
          item.data.assign(
              body.begin() + static_cast<std::ptrdiff_t>(off + 24U),
              body.begin() + static_cast<std::ptrdiff_t>(off + 24U + dataLen)
          );
          out.reports.push_back(std::move(item));
          off += 24U + static_cast<std::size_t>(dataLen);
        }
        return out;
      }
      case kLeSubEvtLongTermKeyRequest:
        if (body.size() < 12U) {
          return std::nullopt;
        }
        return EvtLeLongTermKeyRequest{
            .handle = static_cast<std::uint16_t>(readU16Le(body, 0U) & 0x0FFFU),
            .randomNumber = readU64Le(body, 2U),
            .encryptedDiversifier = readU16Le(body, 10U),
        };
      default:
        return std::nullopt;
      }
    }

    default:
      return std::nullopt;
    }
  }

  std::string_view iconForClassOfDevice(std::uint32_t cod) noexcept {
    const std::uint32_t major = (cod >> 8U) & 0x1FU;
    const std::uint32_t minor = (cod >> 2U) & 0x3FU;
    switch (major) {
    case 0x01U:
      return "computer";
    case 0x02U:
      return "phone";
    case 0x04U:
      switch (minor) {
      case 0x01U:
      case 0x02U:
        return "audio-headset";
      case 0x06U:
        return "audio-headphones";
      case 0x05U:
      case 0x07U:
        return "audio-card";
      case 0x0AU:
      case 0x0BU:
        return "video-display";
      default:
        return "audio-headphones";
      }
    case 0x05U:
      if ((minor & 0x30U) == 0x20U) {
        return "input-mouse";
      }
      if ((minor & 0x30U) == 0x10U) {
        return "input-keyboard";
      }
      if ((minor & 0x0FU) == 0x01U || (minor & 0x0FU) == 0x02U) {
        return "input-gaming";
      }
      return {};
    case 0x08U:
      return "input-gaming";
    default:
      return {};
    }
  }

  std::string_view iconForAppearance(std::uint16_t appearance) noexcept {
    if (appearance == 0U) {
      return "";
    }
    const auto category = static_cast<std::uint16_t>(appearance >> 6U);
    if (category == 0x0FU) { // HID (0x03C0..0x03FF)
      switch (appearance) {
      case 0x03C1U: // Keyboard
        return "input-keyboard";
      case 0x03C2U: // Mouse
        return "input-mouse";
      case 0x03C3U: // Joystick
      case 0x03C4U: // Gamepad
        return "input-gaming";
      case 0x03C5U: // Digitizer Tablet
      case 0x03C6U: // Card Reader
      case 0x03C7U: // Digital Pen
      case 0x03C8U: // Barcode Scanner
      case 0x03C9U: // Touchpad
        return "input-tablet";
      default:
        return "input-keyboard";
      }
    }
    switch (category) {
    case 0x01U:
      return "phone";
    case 0x02U:
      return "computer";
    case 0x04U: // Display
    case 0x0EU: // Media Player
      return "video-display";
    case 0x10U: // Gaming
      return "input-gaming";
    case 0x21U: // Audio Sink
    case 0x25U: // Headset / Wearable Audio
      return "audio-headset";
    default:
      return "";
    }
  }

  std::string_view inferDeviceIcon(
      std::uint32_t cod, std::uint16_t appearance, std::span<const std::string> uuids, std::string_view name
  ) noexcept {
    if (const auto appIcon = iconForAppearance(appearance); !appIcon.empty()) {
      return appIcon;
    }
    if (const auto codIcon = iconForClassOfDevice(cod); !codIcon.empty()) {
      return codIcon;
    }
    bool hasHid = false;
    bool hasAudio = false;
    for (const auto& u : uuids) {
      if (u.starts_with("00001812-") || u.starts_with("00001124-")) {
        hasHid = true;
      } else if (u.starts_with("0000110b-") || u.starts_with("0000110e-") || u.starts_with("0000111e-")) {
        hasAudio = true;
      }
    }
    if (hasHid) {
      if (containsAsciiCaseInsensitive(name, "mouse")
          || containsAsciiCaseInsensitive(name, "trackpad")
          || containsAsciiCaseInsensitive(name, "trackball")) {
        return "input-mouse";
      }
      if (containsAsciiCaseInsensitive(name, "gamepad")
          || containsAsciiCaseInsensitive(name, "controller")
          || containsAsciiCaseInsensitive(name, "joystick")) {
        return "input-gaming";
      }
      return "input-keyboard";
    }
    if (hasAudio) {
      return "audio-headset";
    }
    return "";
  }

  std::uint8_t capabilityToIoCap(AgentCapability cap) noexcept {
    switch (cap) {
    case AgentCapability::DisplayOnly:
      return 0x00U;
    case AgentCapability::Default:
    case AgentCapability::DisplayYesNo:
    case AgentCapability::KeyboardDisplay:
      // BR/EDR HCI_IO_Capability_Request_Reply only permits 0x00..0x03 (0x04 is LE SMP only).
      return 0x01U;
    case AgentCapability::KeyboardOnly:
      return 0x02U;
    case AgentCapability::NoInputNoOutput:
      return 0x03U;
    }
    return 0x01U;
  }

  std::uint8_t capabilityToSmpIoCap(AgentCapability cap) noexcept {
    switch (cap) {
    case AgentCapability::DisplayOnly:
      return 0x00U;
    case AgentCapability::DisplayYesNo:
      return 0x01U;
    case AgentCapability::KeyboardOnly:
      return 0x02U;
    case AgentCapability::NoInputNoOutput:
      return 0x03U;
    case AgentCapability::Default:
    case AgentCapability::KeyboardDisplay:
      return 0x04U;
    }
    return 0x04U;
  }

  BluezError mapHciStatusToBluezError(std::uint8_t hciStatus) noexcept {
    switch (hciStatus) {
    case 0x04U: // Page Timeout
    case 0x08U: // Connection Timeout
    case 0x10U: // Connection Accept Timeout Exceeded
      return BluezError::ConnectionAttemptFailed;
    case 0x05U: // Authentication Failure
    case 0x06U: // PIN or Key Missing
    case 0x18U: // Pairing Not Allowed
      return BluezError::AuthenticationFailed;
    case 0x0BU: // Connection Already Exists
      return BluezError::AlreadyConnected;
    case 0x0CU: // Command Disallowed
      return BluezError::NotReady;
    case 0x13U: // Remote User Terminated
    case 0x16U: // Connection Terminated By Local Host
      return BluezError::NotConnected;
    case 0x22U: // LMP Response Timeout
      return BluezError::AuthenticationTimeout;
    default:
      return BluezError::Failed;
    }
  }

} // namespace bsdbluezd::hci

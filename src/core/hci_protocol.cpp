/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"

#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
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
          const std::uint16_t u16 = readU16Le(payload, i);
          const std::array<std::uint8_t, 2> be = {
              static_cast<std::uint8_t>(u16 >> 8U),
              static_cast<std::uint8_t>(u16 & 0xFFU),
          };
          appendUniqueUuid(out.serviceUuids, normalizeUuid(formatHexBytes(be)));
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
      case 0x19U: // Appearance
        if (payload.size() >= 2U) {
          out.appearance = readU16Le(payload, 0U);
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

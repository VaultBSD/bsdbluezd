/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hid_report.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bsdbluezd::hid {

  namespace {

    // USB HID Usage Page 0x07 (Keyboard/Keypad) 0x00..0xE7 -> evdev KEY_* table.
    constexpr std::array<std::uint16_t, 256> kHidKeyboardToEvdev = [] {
      std::array<std::uint16_t, 256> tbl{};
      // Letters a..z (0x04..0x1D)
      tbl[0x04] = 30; // A
      tbl[0x05] = 48; // B
      tbl[0x06] = 46; // C
      tbl[0x07] = 32; // D
      tbl[0x08] = 18; // E
      tbl[0x09] = 33; // F
      tbl[0x0A] = 34; // G
      tbl[0x0B] = 35; // H
      tbl[0x0C] = 23; // I
      tbl[0x0D] = 36; // J
      tbl[0x0E] = 37; // K
      tbl[0x0F] = 38; // L
      tbl[0x10] = 50; // M
      tbl[0x11] = 49; // N
      tbl[0x12] = 24; // O
      tbl[0x13] = 25; // P
      tbl[0x14] = 16; // Q
      tbl[0x15] = 19; // R
      tbl[0x16] = 31; // S
      tbl[0x17] = 20; // T
      tbl[0x18] = 22; // U
      tbl[0x19] = 47; // V
      tbl[0x1A] = 17; // W
      tbl[0x1B] = 45; // X
      tbl[0x1C] = 21; // Y
      tbl[0x1D] = 44; // Z
      // Numbers 1..0 (0x1E..0x27)
      tbl[0x1E] = 2;
      tbl[0x1F] = 3;
      tbl[0x20] = 4;
      tbl[0x21] = 5;
      tbl[0x22] = 6;
      tbl[0x23] = 7;
      tbl[0x24] = 8;
      tbl[0x25] = 9;
      tbl[0x26] = 10;
      tbl[0x27] = 11;
      // Control & editing keys
      tbl[0x28] = 28; // Enter
      tbl[0x29] = 1;  // Esc
      tbl[0x2A] = 14; // Backspace
      tbl[0x2B] = 15; // Tab
      tbl[0x2C] = 57; // Space
      tbl[0x2D] = 12; // Minus
      tbl[0x2E] = 13; // Equal
      tbl[0x2F] = 26; // LeftBrace
      tbl[0x30] = 27; // RightBrace
      tbl[0x31] = 43; // Backslash
      tbl[0x32] = 43; // Non-US Hash
      tbl[0x33] = 39; // Semicolon
      tbl[0x34] = 40; // Apostrophe
      tbl[0x35] = 41; // Grave
      tbl[0x36] = 51; // Comma
      tbl[0x37] = 52; // Dot
      tbl[0x38] = 53; // Slash
      tbl[0x39] = 58; // CapsLock
      // F1..F12 (0x3A..0x45)
      tbl[0x3A] = 59;
      tbl[0x3B] = 60;
      tbl[0x3C] = 61;
      tbl[0x3D] = 62;
      tbl[0x3E] = 63;
      tbl[0x3F] = 64;
      tbl[0x40] = 65;
      tbl[0x41] = 66;
      tbl[0x42] = 67;
      tbl[0x43] = 68;
      tbl[0x44] = 87;
      tbl[0x45] = 88;
      // Navigation & lock keys (0x46..0x52)
      tbl[0x46] = 99;  // SysRq / PrintScreen
      tbl[0x47] = 70;  // ScrollLock
      tbl[0x48] = 119; // Pause
      tbl[0x49] = 110; // Insert
      tbl[0x4A] = 102; // Home
      tbl[0x4B] = 104; // PageUp
      tbl[0x4C] = 111; // Delete
      tbl[0x4D] = 107; // End
      tbl[0x4E] = 109; // PageDown
      tbl[0x4F] = 106; // Right
      tbl[0x50] = 105; // Left
      tbl[0x51] = 108; // Down
      tbl[0x52] = 103; // Up
      // Keypad (0x53..0x63)
      tbl[0x53] = 69;  // NumLock
      tbl[0x54] = 98;  // KPSlash
      tbl[0x55] = 55;  // KPAsterisk
      tbl[0x56] = 74;  // KPMinus
      tbl[0x57] = 78;  // KPPlus
      tbl[0x58] = 96;  // KPEnter
      tbl[0x59] = 79;  // KP1
      tbl[0x5A] = 80;  // KP2
      tbl[0x5B] = 81;  // KP3
      tbl[0x5C] = 75;  // KP4
      tbl[0x5D] = 76;  // KP5
      tbl[0x5E] = 77;  // KP6
      tbl[0x5F] = 71;  // KP7
      tbl[0x60] = 72;  // KP8
      tbl[0x61] = 73;  // KP9
      tbl[0x62] = 82;  // KP0
      tbl[0x63] = 83;  // KPDot
      tbl[0x64] = 86;  // 102nd
      tbl[0x65] = 127; // Compose / Menu
      tbl[0x66] = 116; // Power
      tbl[0x67] = 117; // KPEqual
      // F13..F24 (0x68..0x73)
      tbl[0x68] = 183;
      tbl[0x69] = 184;
      tbl[0x6A] = 185;
      tbl[0x6B] = 186;
      tbl[0x6C] = 187;
      tbl[0x6D] = 188;
      tbl[0x6E] = 189;
      tbl[0x6F] = 190;
      tbl[0x70] = 191;
      tbl[0x71] = 192;
      tbl[0x72] = 193;
      tbl[0x73] = 194;
      // Modifiers (0xE0..0xE7)
      tbl[0xE0] = 29;  // LeftCtrl
      tbl[0xE1] = 42;  // LeftShift
      tbl[0xE2] = 56;  // LeftAlt
      tbl[0xE3] = 125; // LeftMeta
      tbl[0xE4] = 97;  // RightCtrl
      tbl[0xE5] = 54;  // RightShift
      tbl[0xE6] = 100; // RightAlt
      tbl[0xE7] = 126; // RightMeta
      return tbl;
    }();

    [[nodiscard]] std::uint32_t readUnsignedData(std::span<const std::uint8_t> data) noexcept {
      std::uint32_t v = 0U;
      for (std::size_t i = 0U; i < data.size() && i < 4U; ++i) {
        v |= static_cast<std::uint32_t>(data[i]) << (i * 8U);
      }
      return v;
    }

    [[nodiscard]] std::int32_t readSignedData(std::span<const std::uint8_t> data) noexcept {
      if (data.empty()) {
        return 0;
      }
      const std::uint32_t raw = readUnsignedData(data);
      const std::size_t bits = std::min<std::size_t>(data.size(), 4U) * 8U;
      if (bits < 32U && ((raw >> (bits - 1U)) & 1U) != 0U) {
        const std::uint32_t mask = (~0U) << bits;
        return static_cast<std::int32_t>(raw | mask);
      }
      return static_cast<std::int32_t>(raw);
    }

    [[nodiscard]] std::uint32_t
    extractBitsUnsigned(std::span<const std::uint8_t> buf, std::uint32_t bitOffset, std::uint32_t bitCount) noexcept {
      if (bitCount == 0U || bitCount > 32U) {
        return 0U;
      }
      std::uint32_t out = 0U;
      for (std::uint32_t i = 0U; i < bitCount; ++i) {
        const std::uint32_t pos = bitOffset + i;
        const auto byteIdx = static_cast<std::size_t>(pos / 8U);
        if (byteIdx >= buf.size()) {
          break;
        }
        const std::uint32_t bitIdx = pos % 8U;
        if (((static_cast<unsigned>(buf[byteIdx]) >> bitIdx) & 1U) != 0U) {
          out |= (1U << i);
        }
      }
      return out;
    }

    [[nodiscard]] std::int32_t signExtendField(std::uint32_t raw, std::uint32_t bitCount) noexcept {
      if (bitCount == 0U || bitCount >= 32U) {
        return static_cast<std::int32_t>(raw);
      }
      if (((raw >> (bitCount - 1U)) & 1U) != 0U) {
        return static_cast<std::int32_t>(raw | ((~0U) << bitCount));
      }
      return static_cast<std::int32_t>(raw);
    }

    void pushUniqueCode(std::vector<std::uint16_t>& vec, std::uint16_t code) {
      if (std::ranges::find(vec, code) == vec.end()) {
        vec.push_back(code);
      }
    }

    void recordCapabilitiesFromField(const HidField& field, HidDeviceCapabilities& caps) {
      if (field.isConstant) {
        return;
      }
      if (field.usagePage == kUsagePageButton) {
        caps.hasPointer = true;
        for (const std::uint16_t u : field.usages) {
          if (const auto code = mapHidUsageToEvdevCode(field.usagePage, u); code.has_value()) {
            pushUniqueCode(caps.keyCodes, *code);
          }
        }
        if (field.usages.empty()) {
          for (std::uint32_t i = 0U; i < field.reportCount && i < 8U; ++i) {
            pushUniqueCode(caps.keyCodes, static_cast<std::uint16_t>(kBtnLeft + i));
          }
        }
        return;
      }
      if (field.usagePage == kUsagePageGenericDesktop) {
        for (const std::uint16_t u : field.usages) {
          std::uint16_t evType = 0;
          if (const auto code = mapHidUsageToEvdevCode(field.usagePage, u, &evType); code.has_value()) {
            if (evType == kEvRel) {
              caps.hasPointer = true;
              pushUniqueCode(caps.relCodes, *code);
            } else if (evType == kEvKey) {
              caps.hasKeyboard = true;
              pushUniqueCode(caps.keyCodes, *code);
            }
          }
        }
        return;
      }
      if (field.usagePage == kUsagePageKeyboard) {
        caps.hasKeyboard = true;
        const std::uint16_t startU = field.usages.empty()
            ? static_cast<std::uint16_t>(std::max<std::int32_t>(0, field.logicalMin))
            : field.usages.front();
        const std::uint16_t endU = !field.usages.empty()
            ? field.usages.back()
            : static_cast<std::uint16_t>(std::min<std::int32_t>(231, field.logicalMax));
        if (endU >= startU && static_cast<std::uint32_t>(endU - startU) <= 255U) {
          for (std::uint32_t u = startU; u <= endU; ++u) {
            if (const auto code = mapHidUsageToEvdevCode(kUsagePageKeyboard, static_cast<std::uint16_t>(u));
                code.has_value()) {
              pushUniqueCode(caps.keyCodes, *code);
            }
          }
        }
        for (const std::uint16_t u : field.usages) {
          if (const auto code = mapHidUsageToEvdevCode(kUsagePageKeyboard, u); code.has_value()) {
            pushUniqueCode(caps.keyCodes, *code);
          }
        }
        return;
      }
      if (field.usagePage == kUsagePageConsumer) {
        caps.hasConsumer = true;
        caps.hasKeyboard = true;
        for (const std::uint16_t u : field.usages) {
          std::uint16_t evType = 0;
          if (const auto code = mapHidUsageToEvdevCode(kUsagePageConsumer, u, &evType); code.has_value()) {
            if (evType == kEvRel) {
              caps.hasPointer = true;
              pushUniqueCode(caps.relCodes, *code);
            } else {
              pushUniqueCode(caps.keyCodes, *code);
            }
          }
        }
      }
    }

    struct SdpDeElement {
      std::uint8_t type = 0; // top 5 bits >> 3
      std::span<const std::uint8_t> payload;
      std::size_t nextOffset = 0;
    };

    [[nodiscard]] std::optional<SdpDeElement> readSdpDe(std::span<const std::uint8_t> buf, std::size_t off) noexcept {
      if (off >= buf.size()) {
        return std::nullopt;
      }
      const std::uint8_t hdr = buf[off];
      const auto type = static_cast<std::uint8_t>((static_cast<unsigned>(hdr) >> 3U) & 0x1FU);
      const auto sizeIdx = static_cast<std::uint8_t>(hdr & 0x07U);
      std::size_t pos = off + 1U;
      std::size_t len = 0U;

      if (type == 0U) {
        return SdpDeElement{.type = 0U, .payload = {}, .nextOffset = pos};
      }
      switch (sizeIdx) {
      case 0U:
        len = 1U;
        break;
      case 1U:
        len = 2U;
        break;
      case 2U:
        len = 4U;
        break;
      case 3U:
        len = 8U;
        break;
      case 4U:
        len = 16U;
        break;
      case 5U:
        if (pos + 1U > buf.size()) {
          return std::nullopt;
        }
        len = buf[pos];
        pos += 1U;
        break;
      case 6U:
        if (pos + 2U > buf.size()) {
          return std::nullopt;
        }
        len = (static_cast<std::size_t>(buf[pos]) << 8U) | static_cast<std::size_t>(buf[pos + 1U]);
        pos += 2U;
        break;
      case 7U:
        if (pos + 4U > buf.size()) {
          return std::nullopt;
        }
        len = (static_cast<std::size_t>(buf[pos]) << 24U)
            | (static_cast<std::size_t>(buf[pos + 1U]) << 16U)
            | (static_cast<std::size_t>(buf[pos + 2U]) << 8U)
            | static_cast<std::size_t>(buf[pos + 3U]);
        pos += 4U;
        break;
      default:
        return std::nullopt;
      }

      if (pos + len > buf.size()) {
        return std::nullopt;
      }
      return SdpDeElement{
          .type = type,
          .payload = buf.subspan(pos, len),
          .nextOffset = pos + len,
      };
    }

    [[nodiscard]] std::optional<std::uint32_t> readSdpUint(const SdpDeElement& el) noexcept {
      if (el.type != 1U || el.payload.empty() || el.payload.size() > 4U) {
        return std::nullopt;
      }
      std::uint32_t v = 0U;
      for (const std::uint8_t b : el.payload) {
        v = (v << 8U) | b;
      }
      return v;
    }

    [[nodiscard]] std::optional<std::uint16_t>
    extractL2capPsmFromProtocolList(std::span<const std::uint8_t> seqPayload) noexcept {
      std::size_t off = 0U;
      while (off < seqPayload.size()) {
        const auto proto = readSdpDe(seqPayload, off);
        if (!proto.has_value()) {
          break;
        }
        off = proto->nextOffset;
        if (proto->type != 6U) { // DE Sequence
          continue;
        }
        const auto uuidEl = readSdpDe(proto->payload, 0U);
        if (!uuidEl.has_value() || uuidEl->type != 3U) { // UUID
          continue;
        }
        std::uint16_t uuid16 = 0U;
        if (uuidEl->payload.size() == 2U) {
          uuid16 = static_cast<std::uint16_t>((static_cast<unsigned>(uuidEl->payload[0]) << 8U) | uuidEl->payload[1]);
        } else if (uuidEl->payload.size() == 4U) {
          uuid16 = static_cast<std::uint16_t>((static_cast<unsigned>(uuidEl->payload[2]) << 8U) | uuidEl->payload[3]);
        }
        if (uuid16 == 0x0100U && uuidEl->nextOffset < proto->payload.size()) {
          if (const auto psmEl = readSdpDe(proto->payload, uuidEl->nextOffset); psmEl.has_value()) {
            if (const auto psmVal = readSdpUint(*psmEl); psmVal.has_value()) {
              return static_cast<std::uint16_t>(*psmVal);
            }
          }
        }
      }
      return std::nullopt;
    }

    void parseSingleServiceAttributeList(std::span<const std::uint8_t> attrSeqPayload, SdpHidInfo& out) {
      std::optional<std::uint16_t> controlPsm;
      std::optional<std::uint16_t> interruptPsm;
      std::vector<std::uint8_t> reportDesc;
      std::optional<bool> bootDev;
      std::optional<bool> reconnInit;
      std::optional<bool> normConn;
      std::optional<std::uint16_t> vidSource;
      std::optional<std::uint16_t> vid;
      std::optional<std::uint16_t> pid;
      std::optional<std::uint16_t> ver;
      bool isHid = false;
      bool isPnp = false;

      std::size_t off = 0U;
      while (off < attrSeqPayload.size()) {
        const auto attrIdEl = readSdpDe(attrSeqPayload, off);
        if (!attrIdEl.has_value()) {
          break;
        }
        off = attrIdEl->nextOffset;
        const auto valEl = readSdpDe(attrSeqPayload, off);
        if (!valEl.has_value()) {
          break;
        }
        off = valEl->nextOffset;

        const auto attrIdOpt = readSdpUint(*attrIdEl);
        if (!attrIdOpt.has_value()) {
          continue;
        }
        const auto attrId = static_cast<std::uint16_t>(*attrIdOpt);
        switch (attrId) {
        case 0x0001U: { // ServiceClassIDList
          if (valEl->type == 6U) {
            std::size_t soff = 0U;
            while (soff < valEl->payload.size()) {
              const auto uEl = readSdpDe(valEl->payload, soff);
              if (!uEl.has_value()) {
                break;
              }
              soff = uEl->nextOffset;
              if (uEl->type == 3U && uEl->payload.size() >= 2U) {
                const std::uint16_t u16 = (uEl->payload.size() == 2U)
                    ? static_cast<std::uint16_t>((static_cast<unsigned>(uEl->payload[0]) << 8U) | uEl->payload[1])
                    : static_cast<std::uint16_t>((static_cast<unsigned>(uEl->payload[2]) << 8U) | uEl->payload[3]);
                if (u16 == 0x1124U) {
                  isHid = true;
                } else if (u16 == 0x1200U) {
                  isPnp = true;
                }
              }
            }
          }
          break;
        }
        case 0x0004U: // ProtocolDescriptorList
          if (valEl->type == 6U) {
            controlPsm = extractL2capPsmFromProtocolList(valEl->payload);
          }
          break;
        case 0x000DU: { // AdditionalProtocolDescriptorLists
          if (valEl->type == 6U) {
            if (const auto inner = readSdpDe(valEl->payload, 0U); inner.has_value() && inner->type == 6U) {
              interruptPsm = extractL2capPsmFromProtocolList(inner->payload);
            }
          }
          break;
        }
        case 0x0201U: // PnP VendorID (only when not HIDParserVersion which shares 0x0201!)
        case 0x0202U:
        case 0x0203U:
        case 0x0204U: {
          if (const auto u = readSdpUint(*valEl); u.has_value()) {
            if (attrId == 0x0201U) {
              vid = static_cast<std::uint16_t>(*u);
            } else if (attrId == 0x0202U) {
              pid = static_cast<std::uint16_t>(*u);
            } else if (attrId == 0x0203U) {
              ver = static_cast<std::uint16_t>(*u);
            } else if (attrId == 0x0204U && valEl->type == 1U) {
              // Note: in 0x1124 HID, 0x0204 is HIDVirtualCable (bool); in 0x1200 PnP, it's PrimaryRecord (bool);
              // VendorIDSource in PnP is 0x0205! Check both carefully below.
            }
          }
          break;
        }
        case 0x0205U:
          if (valEl->type == 5U && !valEl->payload.empty()) {
            reconnInit = (valEl->payload[0] != 0U);
          } else if (valEl->type == 1U) {
            if (const auto u = readSdpUint(*valEl); u.has_value()) {
              vidSource = static_cast<std::uint16_t>(*u);
            }
          }
          break;
        case 0x0206U: { // HIDDescriptorList
          isHid = true;
          if (valEl->type == 6U) {
            std::size_t doff = 0U;
            while (doff < valEl->payload.size()) {
              const auto itemSeq = readSdpDe(valEl->payload, doff);
              if (!itemSeq.has_value()) {
                break;
              }
              doff = itemSeq->nextOffset;
              if (itemSeq->type != 6U) {
                continue;
              }
              const auto kindEl = readSdpDe(itemSeq->payload, 0U);
              if (!kindEl.has_value()) {
                continue;
              }
              const auto dataEl = readSdpDe(itemSeq->payload, kindEl->nextOffset);
              if (!dataEl.has_value()) {
                continue;
              }
              const auto kind = readSdpUint(*kindEl);
              if (kind.has_value() && *kind == 0x22U && !dataEl->payload.empty()) {
                reportDesc.assign(dataEl->payload.begin(), dataEl->payload.end());
                break;
              }
            }
          }
          break;
        }
        case 0x020DU:
          if (valEl->type == 5U && !valEl->payload.empty()) {
            normConn = (valEl->payload[0] != 0U);
          }
          break;
        case 0x020EU:
          if (valEl->type == 5U && !valEl->payload.empty()) {
            bootDev = (valEl->payload[0] != 0U);
          }
          break;
        default:
          break;
        }
      }

      if (isHid || !reportDesc.empty()) {
        out.hasHidRecord = true;
        if (controlPsm.has_value() && *controlPsm != 0U) {
          out.controlPsm = *controlPsm;
        }
        if (interruptPsm.has_value() && *interruptPsm != 0U) {
          out.interruptPsm = *interruptPsm;
        }
        if (!reportDesc.empty()) {
          out.reportDescriptor = std::move(reportDesc);
        }
        if (bootDev.has_value()) {
          out.bootDevice = *bootDev;
        }
        if (reconnInit.has_value()) {
          out.reconnectInitiate = *reconnInit;
        }
        if (normConn.has_value()) {
          out.normallyConnectable = *normConn;
        }
      }
      if (isPnp || (vidSource.has_value() && vid.has_value())) {
        out.hasPnpRecord = true;
        if (vidSource.has_value()) {
          out.vendorIdSource = *vidSource;
        }
        if (vid.has_value()) {
          out.vendorId = *vid;
        }
        if (pid.has_value()) {
          out.productId = *pid;
        }
        if (ver.has_value()) {
          out.productVersion = *ver;
        }
      }
    }

  } // namespace

  std::optional<HidInputReportLayout> HidReportMap::findInputReport(std::uint8_t reportId) const {
    for (const auto& rep : inputReports) {
      if (rep.reportId == reportId) {
        return rep;
      }
    }
    return std::nullopt;
  }

  std::optional<std::uint16_t>
  mapHidUsageToEvdevCode(std::uint16_t usagePage, std::uint16_t usage, std::uint16_t* outType) noexcept {
    auto setType = [outType](std::uint16_t t) noexcept {
      if (outType != nullptr) {
        *outType = t;
      }
    };
    switch (usagePage) {
    case kUsagePageGenericDesktop:
      switch (usage) {
      case 0x30U:
        setType(kEvRel);
        return kRelX;
      case 0x31U:
        setType(kEvRel);
        return kRelY;
      case 0x32U:
        setType(kEvRel);
        return kRelZ;
      case 0x38U:
        setType(kEvRel);
        return kRelWheel;
      case 0x81U:
        setType(kEvKey);
        return 116U; // KEY_POWER
      case 0x82U:
        setType(kEvKey);
        return 142U; // KEY_SLEEP
      case 0x83U:
        setType(kEvKey);
        return 143U; // KEY_WAKEUP
      default:
        return std::nullopt;
      }
    case kUsagePageButton:
      if (usage >= 1U && usage <= 8U) {
        setType(kEvKey);
        return static_cast<std::uint16_t>(kBtnLeft + (usage - 1U));
      }
      return std::nullopt;
    case kUsagePageKeyboard:
      if (usage < kHidKeyboardToEvdev.size() && kHidKeyboardToEvdev[usage] != 0U) {
        setType(kEvKey);
        return kHidKeyboardToEvdev[usage];
      }
      return std::nullopt;
    case kUsagePageConsumer:
      switch (usage) {
      case 0x006FU:
        setType(kEvKey);
        return 225U; // KEY_BRIGHTNESSUP
      case 0x0070U:
        setType(kEvKey);
        return 224U; // KEY_BRIGHTNESSDOWN
      case 0x00B5U:
        setType(kEvKey);
        return 163U; // KEY_NEXTSONG
      case 0x00B6U:
        setType(kEvKey);
        return 165U; // KEY_PREVIOUSSONG
      case 0x00B7U:
        setType(kEvKey);
        return 166U; // KEY_STOPCD
      case 0x00CDU:
        setType(kEvKey);
        return 164U; // KEY_PLAYPAUSE
      case 0x00E2U:
        setType(kEvKey);
        return 113U; // KEY_MUTE
      case 0x00E9U:
        setType(kEvKey);
        return 115U; // KEY_VOLUMEUP
      case 0x00EAU:
        setType(kEvKey);
        return 114U; // KEY_VOLUMEDOWN
      case 0x0183U:
        setType(kEvKey);
        return 226U; // KEY_MEDIA
      case 0x018AU:
        setType(kEvKey);
        return 155U; // KEY_MAIL
      case 0x0192U:
        setType(kEvKey);
        return 140U; // KEY_CALC
      case 0x0221U:
        setType(kEvKey);
        return 217U; // KEY_SEARCH
      case 0x0223U:
        setType(kEvKey);
        return 172U; // KEY_HOMEPAGE
      case 0x0224U:
        setType(kEvKey);
        return 158U; // KEY_BACK
      case 0x0225U:
        setType(kEvKey);
        return 159U; // KEY_FORWARD
      case 0x0226U:
        setType(kEvKey);
        return 128U; // KEY_STOP
      case 0x0227U:
        setType(kEvKey);
        return 173U; // KEY_REFRESH
      case 0x0238U:
        setType(kEvRel);
        return kRelHWheel; // AC Pan -> horizontal wheel
      default:
        return std::nullopt;
      }
    default:
      return std::nullopt;
    }
  }

  HidReportMap parseHidReportDescriptor(std::span<const std::uint8_t> raw) {
    struct GlobalState {
      std::uint16_t usagePage = 0;
      std::int32_t logicalMin = 0;
      std::int32_t logicalMax = 0;
      std::uint32_t reportSize = 0;
      std::uint32_t reportCount = 0;
      std::uint8_t reportId = 0;
    };

    GlobalState global{};
    std::vector<GlobalState> globalStack;
    std::vector<std::uint16_t> localUsages;
    std::optional<std::uint16_t> usageMin;
    std::optional<std::uint16_t> usageMax;

    HidReportMap map;
    std::vector<HidInputReportLayout> layouts;

    auto findOrAddLayout = [&](std::uint8_t rid) -> HidInputReportLayout& {
      for (auto& l : layouts) {
        if (l.reportId == rid) {
          return l;
        }
      }
      layouts.push_back(HidInputReportLayout{.reportId = rid});
      return layouts.back();
    };

    std::size_t pos = 0U;
    while (pos < raw.size()) {
      const std::uint8_t prefix = raw[pos++];
      if (prefix == 0xFEU) { // Long item
        if (pos + 2U > raw.size()) {
          break;
        }
        const std::size_t dataSize = raw[pos];
        pos += 2U; // skip bDataSize and bLongItemTag
        pos = std::min(raw.size(), pos + dataSize);
        continue;
      }

      const auto sizeCode = static_cast<std::uint8_t>(prefix & 0x03U);
      const std::size_t dataLen = (sizeCode == 3U) ? 4U : static_cast<std::size_t>(sizeCode);
      if (pos + dataLen > raw.size()) {
        break;
      }
      const auto data = raw.subspan(pos, dataLen);
      pos += dataLen;

      const auto type = static_cast<std::uint8_t>((static_cast<unsigned>(prefix) >> 2U) & 0x03U);
      const auto tag = static_cast<std::uint8_t>((static_cast<unsigned>(prefix) >> 4U) & 0x0FU);

      if (type == 0U) {     // Main
        if (tag == 0x08U) { // Input
          const std::uint32_t flags = readUnsignedData(data);
          std::vector<std::uint16_t> expandedUsages = localUsages;
          if (usageMin.has_value() && usageMax.has_value() && *usageMax >= *usageMin) {
            const std::uint32_t spanCount = static_cast<std::uint32_t>(*usageMax - *usageMin) + 1U;
            if (spanCount <= 512U) {
              expandedUsages.clear();
              for (std::uint32_t u = *usageMin; u <= *usageMax; ++u) {
                expandedUsages.push_back(static_cast<std::uint16_t>(u));
              }
            }
          }
          HidField f;
          f.reportSize = global.reportSize;
          f.reportCount = global.reportCount;
          f.logicalMin = global.logicalMin;
          f.logicalMax = global.logicalMax;
          f.usagePage = global.usagePage;
          f.usages = std::move(expandedUsages);
          f.isConstant = ((flags & 0x01U) != 0U);
          f.isVariable = ((flags & 0x02U) != 0U);
          f.isRelative = ((flags & 0x04U) != 0U);

          HidInputReportLayout& layout = findOrAddLayout(global.reportId);
          f.bitOffset = layout.totalBits;
          const std::uint32_t bits = f.reportSize * f.reportCount;
          layout.totalBits += bits;
          recordCapabilitiesFromField(f, map.capabilities);
          layout.fields.push_back(std::move(f));
        }
        // Any Main item clears the Local state table.
        localUsages.clear();
        usageMin.reset();
        usageMax.reset();
      } else if (type == 1U) { // Global
        switch (tag) {
        case 0x00U:
          global.usagePage = static_cast<std::uint16_t>(readUnsignedData(data));
          break;
        case 0x01U:
          global.logicalMin = readSignedData(data);
          break;
        case 0x02U:
          global.logicalMax = readSignedData(data);
          break;
        case 0x07U:
          global.reportSize = readUnsignedData(data);
          break;
        case 0x08U:
          global.reportId = static_cast<std::uint8_t>(readUnsignedData(data) & 0xFFU);
          if (global.reportId != 0U) {
            map.usesReportIds = true;
          }
          break;
        case 0x09U:
          global.reportCount = readUnsignedData(data);
          break;
        case 0x0AU:
          if (globalStack.size() < 16U) {
            globalStack.push_back(global);
          }
          break;
        case 0x0BU:
          if (!globalStack.empty()) {
            global = globalStack.back();
            globalStack.pop_back();
          }
          break;
        default:
          break;
        }
      } else if (type == 2U) { // Local
        switch (tag) {
        case 0x00U:
          localUsages.push_back(static_cast<std::uint16_t>(readUnsignedData(data) & 0xFFFFU));
          break;
        case 0x01U:
          usageMin = static_cast<std::uint16_t>(readUnsignedData(data) & 0xFFFFU);
          break;
        case 0x02U:
          usageMax = static_cast<std::uint16_t>(readUnsignedData(data) & 0xFFFFU);
          break;
        default:
          break;
        }
      }
    }

    map.inputReports = std::move(layouts);
    return map;
  }

  HidReportMap createBootMouseReportMap() {
    static constexpr std::array<std::uint8_t, 52> kBootMouseDesc = {
        0x05, 0x01, // Usage Page (Generic Desktop)
        0x09, 0x02, // Usage (Mouse)
        0xA1, 0x01, // Collection (Application)
        0x09, 0x01, //   Usage (Pointer)
        0xA1, 0x00, //   Collection (Physical)
        0x05, 0x09, //     Usage Page (Button)
        0x19, 0x01, //     Usage Minimum (1)
        0x29, 0x03, //     Usage Maximum (3)
        0x15, 0x00, //     Logical Minimum (0)
        0x25, 0x01, //     Logical Maximum (1)
        0x95, 0x03, //     Report Count (3)
        0x75, 0x01, //     Report Size (1)
        0x81, 0x02, //     Input (Data,Var,Abs)
        0x95, 0x01, //     Report Count (1)
        0x75, 0x05, //     Report Size (5)
        0x81, 0x03, //     Input (Const,Var,Abs)
        0x05, 0x01, //     Usage Page (Generic Desktop)
        0x09, 0x30, //     Usage (X)
        0x09, 0x31, //     Usage (Y)
        0x09, 0x38, //     Usage (Wheel)
        0x15, 0x81, //     Logical Minimum (-127)
        0x25, 0x7F, //     Logical Maximum (127)
        0x75, 0x08, //     Report Size (8)
        0x95, 0x03, //     Report Count (3)
        0x81, 0x06, //     Input (Data,Var,Rel)
        0xC0,       //   End Collection
        0xC0,       // End Collection
    };
    return parseHidReportDescriptor(kBootMouseDesc);
  }

  HidReportMap createBootKeyboardReportMap() {
    static constexpr std::array<std::uint8_t, 45> kBootKbdDesc = {
        0x05, 0x01, // Usage Page (Generic Desktop)
        0x09, 0x06, // Usage (Keyboard)
        0xA1, 0x01, // Collection (Application)
        0x05, 0x07, //   Usage Page (Keyboard/Keypad)
        0x19, 0xE0, //   Usage Minimum (224)
        0x29, 0xE7, //   Usage Maximum (231)
        0x15, 0x00, //   Logical Minimum (0)
        0x25, 0x01, //   Logical Maximum (1)
        0x75, 0x01, //   Report Size (1)
        0x95, 0x08, //   Report Count (8)
        0x81, 0x02, //   Input (Data,Var,Abs)
        0x95, 0x01, //   Report Count (1)
        0x75, 0x08, //   Report Size (8)
        0x81, 0x01, //   Input (Const,Array,Abs)
        0x95, 0x06, //   Report Count (6)
        0x75, 0x08, //   Report Size (8)
        0x15, 0x00, //   Logical Minimum (0)
        0x25, 0x65, //   Logical Maximum (101)
        0x05, 0x07, //   Usage Page (Keyboard/Keypad)
        0x19, 0x00, //   Usage Minimum (0)
        0x29, 0x65, //   Usage Maximum (101)
        0x81, 0x00, //   Input (Data,Array,Abs)
        0xC0,       // End Collection
    };
    return parseHidReportDescriptor(kBootKbdDesc);
  }

  HidReportSession::HidReportSession(HidReportMap map) : m_map(std::move(map)) {}

  std::vector<EvdevEvent>
  HidReportSession::decodeInputReport(std::span<const std::uint8_t> report, bool hasReportIdPrefix) {
    if (report.empty()) {
      return {};
    }

    std::uint8_t reportId = 0U;
    std::span<const std::uint8_t> payload = report;
    if (m_map.usesReportIds || hasReportIdPrefix) {
      if (const auto exact = m_map.findInputReport(report[0]); exact.has_value()) {
        reportId = report[0];
        payload = report.subspan(1U);
      } else if (m_map.usesReportIds) {
        return {};
      }
    }

    auto layoutOpt = m_map.findInputReport(reportId);
    if (!layoutOpt.has_value() && m_map.inputReports.size() == 1U && m_map.inputReports[0].reportId == 0U) {
      layoutOpt = m_map.inputReports[0];
    }
    if (!layoutOpt.has_value()) {
      return {};
    }

    std::vector<EvdevEvent> out;
    std::vector<std::uint16_t> nextArrayKeys;
    bool hasArrayKeyField = false;
    bool arrayRollOver = false;

    for (const auto& field : layoutOpt->fields) {
      if (field.isConstant || field.reportSize == 0U || field.reportCount == 0U) {
        continue;
      }
      const bool signedField = field.logicalMin < 0;

      if (field.isVariable) {
        for (std::uint32_t idx = 0U; idx < field.reportCount; ++idx) {
          const std::uint32_t raw =
              extractBitsUnsigned(payload, field.bitOffset + (idx * field.reportSize), field.reportSize);
          const std::int32_t val =
              signedField ? signExtendField(raw, field.reportSize) : static_cast<std::int32_t>(raw);
          if (field.usages.empty()) {
            continue;
          }
          const std::uint16_t usage = (idx < field.usages.size()) ? field.usages[idx] : field.usages.back();
          std::uint16_t evType = 0;
          const auto evCode = mapHidUsageToEvdevCode(field.usagePage, usage, &evType);
          if (!evCode.has_value()) {
            continue;
          }
          if (evType == kEvRel) {
            if (field.isRelative && val != 0) {
              out.push_back(EvdevEvent{.type = kEvRel, .code = *evCode, .value = val});
            }
          } else if (evType == kEvKey) {
            const std::int32_t pressed = (val != 0) ? 1 : 0;
            const std::uint32_t stateKey = (static_cast<std::uint32_t>(reportId) << 16U) | *evCode;
            const auto prevIt = m_prevVarKeyValues.find(stateKey);
            const std::int32_t prevVal = (prevIt != m_prevVarKeyValues.end()) ? prevIt->second : 0;
            if (pressed != prevVal) {
              m_prevVarKeyValues[stateKey] = pressed;
              out.push_back(EvdevEvent{.type = kEvKey, .code = *evCode, .value = pressed});
            }
          }
        }
      } else {
        // Array field (typically Keyboard page 0x07 or Consumer page 0x0C selector).
        hasArrayKeyField = true;
        for (std::uint32_t idx = 0U; idx < field.reportCount; ++idx) {
          const std::uint32_t raw =
              extractBitsUnsigned(payload, field.bitOffset + (idx * field.reportSize), field.reportSize);
          if (raw == 0U) {
            continue;
          }
          if (field.usagePage == kUsagePageKeyboard && (raw == 0x01U || raw == 0x02U || raw == 0x03U)) {
            arrayRollOver = true;
            continue;
          }
          auto mappedUsage = static_cast<std::uint16_t>(raw & 0xFFFFU);
          if (!field.usages.empty() && field.usagePage != kUsagePageKeyboard && field.logicalMin >= 0) {
            const std::int64_t usageIdx = static_cast<std::int64_t>(raw) - static_cast<std::int64_t>(field.logicalMin);
            if (usageIdx >= 0 && static_cast<std::size_t>(usageIdx) < field.usages.size()) {
              mappedUsage = field.usages[static_cast<std::size_t>(usageIdx)];
            }
          }
          std::uint16_t evType = 0;
          if (const auto evCode = mapHidUsageToEvdevCode(field.usagePage, mappedUsage, &evType);
              evCode.has_value() && evType == kEvKey) {
            pushUniqueCode(nextArrayKeys, *evCode);
          }
        }
      }
    }

    if (hasArrayKeyField && !arrayRollOver) {
      auto& prevArray = m_arrayKeysByReport[reportId];
      for (const std::uint16_t oldKey : prevArray) {
        if (std::ranges::find(nextArrayKeys, oldKey) == nextArrayKeys.end()) {
          out.push_back(EvdevEvent{.type = kEvKey, .code = oldKey, .value = 0});
        }
      }
      for (const std::uint16_t newKey : nextArrayKeys) {
        if (std::ranges::find(prevArray, newKey) == prevArray.end()) {
          out.push_back(EvdevEvent{.type = kEvKey, .code = newKey, .value = 1});
        }
      }
      prevArray = std::move(nextArrayKeys);
    }

    if (!out.empty()) {
      out.push_back(EvdevEvent{.type = kEvSyn, .code = kSynReport, .value = 0});
    }
    return out;
  }

  std::vector<EvdevEvent> HidReportSession::releaseAllPressedKeys() {
    std::vector<EvdevEvent> out;
    for (auto& [stateKey, val] : m_prevVarKeyValues) {
      if (val != 0) {
        val = 0;
        out.push_back(EvdevEvent{.type = kEvKey, .code = static_cast<std::uint16_t>(stateKey & 0xFFFFU), .value = 0});
      }
    }
    for (auto& [rid, keys] : m_arrayKeysByReport) {
      (void)rid;
      for (const std::uint16_t key : keys) {
        out.push_back(EvdevEvent{.type = kEvKey, .code = key, .value = 0});
      }
      keys.clear();
    }
    if (!out.empty()) {
      out.push_back(EvdevEvent{.type = kEvSyn, .code = kSynReport, .value = 0});
    }
    return out;
  }

  std::vector<std::uint8_t> buildSdpServiceSearchAttrRequest(
      std::uint16_t transactionId, std::uint16_t serviceUuid16, std::span<const std::uint8_t> continuationState,
      std::uint16_t maxAttrByteCount
  ) {
    // Parameter payload:
    // ServiceSearchPattern: DE Seq(1) -> UUID16 (0x19, hi, lo) => 5 bytes
    // MaximumAttributeByteCount: uint16 BE => 2 bytes
    // AttributeIDList: DE Seq(1) -> uint32 range 0x0000FFFF (0x0A, 00,00,FF,FF) => 7 bytes
    // ContinuationState: 1 byte len + continuation bytes (max 16)
    const std::size_t cLen = std::min<std::size_t>(continuationState.size(), 16U);
    const auto paramLen = static_cast<std::uint16_t>(5U + 2U + 7U + 1U + cLen);

    std::vector<std::uint8_t> pdu;
    pdu.reserve(5U + paramLen);
    pdu.push_back(0x06U); // SDP_ServiceSearchAttributeRequest
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(transactionId) >> 8U));
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(transactionId) & 0xFFU));
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(paramLen) >> 8U));
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(paramLen) & 0xFFU));

    // ServiceSearchPattern: DE Sequence len=3, UUID16
    pdu.push_back(0x35U);
    pdu.push_back(0x03U);
    pdu.push_back(0x19U);
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(serviceUuid16) >> 8U));
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(serviceUuid16) & 0xFFU));

    // MaxAttrByteCount
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(maxAttrByteCount) >> 8U));
    pdu.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(maxAttrByteCount) & 0xFFU));

    // AttributeIDList: DE Sequence len=5, uint32(0x0000FFFF)
    pdu.push_back(0x35U);
    pdu.push_back(0x05U);
    pdu.push_back(0x0AU);
    pdu.push_back(0x00U);
    pdu.push_back(0x00U);
    pdu.push_back(0xFFU);
    pdu.push_back(0xFFU);

    pdu.push_back(static_cast<std::uint8_t>(cLen));
    pdu.insert(pdu.end(), continuationState.begin(), continuationState.begin() + static_cast<std::ptrdiff_t>(cLen));
    return pdu;
  }

  std::optional<SdpAttributeReply>
  parseSdpServiceSearchAttrResponse(std::span<const std::uint8_t> pdu, std::uint16_t expectedTid) {
    if (pdu.size() < 8U || pdu[0] != 0x07U) { // SDP_ServiceSearchAttributeResponse
      return std::nullopt;
    }
    const auto tid = static_cast<std::uint16_t>((static_cast<unsigned>(pdu[1]) << 8U) | pdu[2]);
    if (tid != expectedTid) {
      return std::nullopt;
    }
    const auto paramLen = static_cast<std::uint16_t>((static_cast<unsigned>(pdu[3]) << 8U) | pdu[4]);
    if (5U + static_cast<std::size_t>(paramLen) > pdu.size() || paramLen < 3U) {
      return std::nullopt;
    }
    const auto params = pdu.subspan(5U, paramLen);
    const auto attrByteCount = static_cast<std::uint16_t>((static_cast<unsigned>(params[0]) << 8U) | params[1]);
    if (2U + static_cast<std::size_t>(attrByteCount) + 1U > params.size()) {
      return std::nullopt;
    }
    const std::uint8_t contLen = params[2U + attrByteCount];
    if (contLen > 16U || 2U + static_cast<std::size_t>(attrByteCount) + 1U + contLen > params.size()) {
      return std::nullopt;
    }
    SdpAttributeReply reply;
    reply.complete = (contLen == 0U);
    reply.attributeListsPayload.assign(
        params.begin() + 2, params.begin() + 2 + static_cast<std::ptrdiff_t>(attrByteCount)
    );
    if (contLen > 0U) {
      reply.continuationState.assign(
          params.begin() + 3 + static_cast<std::ptrdiff_t>(attrByteCount),
          params.begin() + 3 + static_cast<std::ptrdiff_t>(attrByteCount + contLen)
      );
    }
    return reply;
  }

  void parseSdpHidAttributeList(std::span<const std::uint8_t> attrListsSeq, SdpHidInfo& out) {
    const auto outer = readSdpDe(attrListsSeq, 0U);
    if (!outer.has_value() || outer->type != 6U) {
      return;
    }
    std::size_t off = 0U;
    while (off < outer->payload.size()) {
      const auto rec = readSdpDe(outer->payload, off);
      if (!rec.has_value()) {
        break;
      }
      off = rec->nextOffset;
      if (rec->type == 6U) {
        parseSingleServiceAttributeList(rec->payload, out);
      }
    }
  }

} // namespace bsdbluezd::hid

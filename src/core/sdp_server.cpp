/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/sdp_server.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd {

  namespace {

    constexpr std::size_t kSdpHeaderBytes = 5U;
    constexpr std::size_t kMaxSearchPatternUuids = 12U;
    constexpr std::size_t kMaxContinuationBytes = 16U;
    constexpr std::size_t kContinuationTokenBytes = 8U;
    constexpr int kMaxElementDepth = 8;

    constexpr std::array<std::uint8_t, 16> kBluetoothBaseUuid = {
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x80U, 0x00U, 0x00U, 0x80U, 0x5FU, 0x9BU, 0x34U, 0xFBU,
    };

    using Uuid128 = std::array<std::uint8_t, 16>;

    [[nodiscard]] std::uint16_t readBe16(const std::uint8_t* p) noexcept {
      return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8U) | static_cast<unsigned>(p[1]));
    }

    [[nodiscard]] std::uint32_t readBe32(const std::uint8_t* p) noexcept {
      return (static_cast<std::uint32_t>(p[0]) << 24U)
          | (static_cast<std::uint32_t>(p[1]) << 16U)
          | (static_cast<std::uint32_t>(p[2]) << 8U)
          | static_cast<std::uint32_t>(p[3]);
    }

    void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t v) {
      out.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(v) >> 8U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(v) & 0xFFU));
    }

    void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
      out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
      out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    }

    [[nodiscard]] Uuid128 uuid16To128(std::uint16_t u16) noexcept {
      Uuid128 out = kBluetoothBaseUuid;
      out[2] = static_cast<std::uint8_t>((static_cast<unsigned>(u16) >> 8U) & 0xFFU);
      out[3] = static_cast<std::uint8_t>(static_cast<unsigned>(u16) & 0xFFU);
      return out;
    }

    [[nodiscard]] Uuid128 uuid32To128(std::uint32_t u32) noexcept {
      Uuid128 out = kBluetoothBaseUuid;
      out[0] = static_cast<std::uint8_t>((u32 >> 24U) & 0xFFU);
      out[1] = static_cast<std::uint8_t>((u32 >> 16U) & 0xFFU);
      out[2] = static_cast<std::uint8_t>((u32 >> 8U) & 0xFFU);
      out[3] = static_cast<std::uint8_t>(u32 & 0xFFU);
      return out;
    }

    [[nodiscard]] std::uint32_t fnv1a32(std::span<const std::uint8_t> data, std::uint32_t seed = 2166136261U) noexcept {
      std::uint32_t h = seed;
      for (const std::uint8_t b : data) {
        h ^= b;
        h *= 16777619U;
      }
      return h;
    }

    [[nodiscard]] std::vector<std::uint8_t>
    buildPdu(SdpPduId pduId, std::uint16_t tid, std::span<const std::uint8_t> params) {
      std::vector<std::uint8_t> out;
      out.reserve(kSdpHeaderBytes + params.size());
      out.push_back(static_cast<std::uint8_t>(pduId));
      appendBe16(out, tid);
      appendBe16(out, static_cast<std::uint16_t>(params.size()));
      out.insert(out.end(), params.begin(), params.end());
      return out;
    }

    [[nodiscard]] std::vector<std::uint8_t> buildErrorResponse(std::uint16_t tid, SdpErrorCode code) {
      std::array<std::uint8_t, 2> params{
          static_cast<std::uint8_t>((static_cast<unsigned>(code) >> 8U) & 0xFFU),
          static_cast<std::uint8_t>(static_cast<unsigned>(code) & 0xFFU),
      };
      return buildPdu(SdpPduId::ErrorResponse, tid, params);
    }

    struct DataElement {
      std::uint8_t type = 0U;
      std::uint8_t sizeDesc = 0U;
      std::size_t totalBytes = 0U;
      std::span<const std::uint8_t> payload;
    };

    [[nodiscard]] std::optional<DataElement> parseDataElement(std::span<const std::uint8_t> input) noexcept {
      if (input.empty()) {
        return std::nullopt;
      }
      const std::uint8_t hdr = input[0];
      const auto type = static_cast<std::uint8_t>((static_cast<unsigned>(hdr) >> 3U) & 0x1FU);
      const auto sizeDesc = static_cast<std::uint8_t>(static_cast<unsigned>(hdr) & 0x07U);

      if (type == 0U) {
        if (sizeDesc != 0U) {
          return std::nullopt;
        }
        return DataElement{.type = type, .sizeDesc = sizeDesc, .totalBytes = 1U, .payload = {}};
      }

      std::size_t hdrBytes = 1U;
      std::size_t payloadBytes = 0U;
      switch (sizeDesc) {
      case 0U:
        payloadBytes = 1U;
        break;
      case 1U:
        payloadBytes = 2U;
        break;
      case 2U:
        payloadBytes = 4U;
        break;
      case 3U:
        payloadBytes = 8U;
        break;
      case 4U:
        payloadBytes = 16U;
        break;
      case 5U:
        if (input.size() < 2U) {
          return std::nullopt;
        }
        hdrBytes = 2U;
        payloadBytes = input[1];
        break;
      case 6U:
        if (input.size() < 3U) {
          return std::nullopt;
        }
        hdrBytes = 3U;
        payloadBytes = readBe16(input.data() + 1U);
        break;
      case 7U:
        if (input.size() < 5U) {
          return std::nullopt;
        }
        hdrBytes = 5U;
        payloadBytes = readBe32(input.data() + 1U);
        break;
      default:
        return std::nullopt;
      }

      if (payloadBytes > input.size() - hdrBytes) {
        return std::nullopt;
      }
      return DataElement{
          .type = type,
          .sizeDesc = sizeDesc,
          .totalBytes = hdrBytes + payloadBytes,
          .payload = input.subspan(hdrBytes, payloadBytes),
      };
    }

    [[nodiscard]] std::optional<Uuid128> decodeUuidElement(const DataElement& el) noexcept {
      if (el.type != 3U) {
        return std::nullopt;
      }
      if (el.payload.size() == 2U) {
        return uuid16To128(readBe16(el.payload.data()));
      }
      if (el.payload.size() == 4U) {
        return uuid32To128(readBe32(el.payload.data()));
      }
      if (el.payload.size() == 16U) {
        Uuid128 out{};
        std::memcpy(out.data(), el.payload.data(), out.size());
        return out;
      }
      return std::nullopt;
    }

    void collectElementUuids(std::span<const std::uint8_t> raw, std::vector<Uuid128>& out, int depth) {
      if (raw.empty() || depth > kMaxElementDepth) {
        return;
      }
      const auto el = parseDataElement(raw);
      if (!el.has_value()) {
        return;
      }
      if (const auto u = decodeUuidElement(*el); u.has_value()) {
        if (std::ranges::find(out, *u) == out.end()) {
          out.push_back(*u);
        }
        return;
      }
      if (el->type == 6U || el->type == 7U) {
        std::size_t off = 0U;
        while (off < el->payload.size()) {
          const auto sub = parseDataElement(el->payload.subspan(off));
          if (!sub.has_value() || sub->totalBytes == 0U) {
            break;
          }
          collectElementUuids(el->payload.subspan(off, sub->totalBytes), out, depth + 1);
          off += sub->totalBytes;
        }
      }
    }

    struct ParsedSearchPattern {
      std::vector<Uuid128> uuids;
      std::size_t consumedBytes = 0U;
    };

    [[nodiscard]] std::optional<ParsedSearchPattern> parseServiceSearchPattern(std::span<const std::uint8_t> input) {
      const auto seq = parseDataElement(input);
      if (!seq.has_value() || seq->type != 6U) {
        return std::nullopt;
      }
      ParsedSearchPattern out{};
      out.consumedBytes = seq->totalBytes;
      std::size_t off = 0U;
      while (off < seq->payload.size()) {
        const auto item = parseDataElement(seq->payload.subspan(off));
        if (!item.has_value() || item->totalBytes == 0U) {
          return std::nullopt;
        }
        const auto u = decodeUuidElement(*item);
        if (!u.has_value()) {
          return std::nullopt;
        }
        out.uuids.push_back(*u);
        if (out.uuids.size() > kMaxSearchPatternUuids) {
          return std::nullopt;
        }
        off += item->totalBytes;
      }
      if (out.uuids.empty()) {
        return std::nullopt;
      }
      return out;
    }

    struct AttrRange {
      std::uint16_t start = 0U;
      std::uint16_t end = 0U;
    };

    struct ParsedAttrIdList {
      std::vector<AttrRange> ranges;
      std::size_t consumedBytes = 0U;
    };

    [[nodiscard]] std::optional<ParsedAttrIdList> parseAttributeIdList(std::span<const std::uint8_t> input) {
      const auto seq = parseDataElement(input);
      if (!seq.has_value() || seq->type != 6U) {
        return std::nullopt;
      }
      ParsedAttrIdList out{};
      out.consumedBytes = seq->totalBytes;
      std::size_t off = 0U;
      while (off < seq->payload.size()) {
        const auto item = parseDataElement(seq->payload.subspan(off));
        if (!item.has_value() || item->totalBytes == 0U || item->type != 1U) {
          return std::nullopt;
        }
        if (item->payload.size() == 2U) {
          const std::uint16_t id = readBe16(item->payload.data());
          out.ranges.push_back(AttrRange{.start = id, .end = id});
        } else if (item->payload.size() == 4U) {
          const std::uint32_t rawRange = readBe32(item->payload.data());
          const auto lo = static_cast<std::uint16_t>((rawRange >> 16U) & 0xFFFFU);
          const auto hi = static_cast<std::uint16_t>(rawRange & 0xFFFFU);
          if (lo > hi) {
            return std::nullopt;
          }
          out.ranges.push_back(AttrRange{.start = lo, .end = hi});
        } else {
          return std::nullopt;
        }
        off += item->totalBytes;
      }
      if (out.ranges.empty()) {
        return std::nullopt;
      }
      return out;
    }

    [[nodiscard]] bool matchesSearchPattern(const SdpServiceRecord& rec, const std::vector<Uuid128>& pattern) noexcept {
      return std::ranges::all_of(pattern, [&](const Uuid128& target) {
        return std::ranges::find(rec.uuids, target) != rec.uuids.end();
      });
    }

    [[nodiscard]] bool matchesAttrRanges(std::uint16_t attrId, const std::vector<AttrRange>& ranges) noexcept {
      return std::ranges::any_of(ranges, [attrId](const AttrRange& r) { return attrId >= r.start && attrId <= r.end; });
    }

    [[nodiscard]] std::vector<std::uint8_t>
    encodeRecordAttributes(const SdpServiceRecord& rec, const std::vector<AttrRange>& ranges) {
      std::vector<std::uint8_t> body;
      for (const auto& attr : rec.attributes) {
        if (!matchesAttrRanges(attr.id, ranges)) {
          continue;
        }
        const auto idBytes = SdpServer::encodeUint16(attr.id);
        body.insert(body.end(), idBytes.begin(), idBytes.end());
        body.insert(body.end(), attr.encodedValue.begin(), attr.encodedValue.end());
      }
      return SdpServer::encodeDesRaw(body);
    }

    struct ContinuationParseResult {
      bool validSyntax = false;
      bool validLength = false;
      std::span<const std::uint8_t> bytes;
    };

    [[nodiscard]] ContinuationParseResult parseContinuationState(std::span<const std::uint8_t> tail) noexcept {
      if (tail.empty()) {
        return ContinuationParseResult{.validSyntax = false, .validLength = false, .bytes = {}};
      }
      const std::size_t len = tail[0];
      if (len > kMaxContinuationBytes) {
        return ContinuationParseResult{.validSyntax = true, .validLength = false, .bytes = {}};
      }
      if (tail.size() != 1U + len) {
        return ContinuationParseResult{.validSyntax = false, .validLength = false, .bytes = {}};
      }
      return ContinuationParseResult{.validSyntax = true, .validLength = true, .bytes = tail.subspan(1U, len)};
    }

    [[nodiscard]] std::uint32_t computeRequestFingerprint(
        SdpPduId pduId, std::span<const std::uint8_t> queryBytes, std::size_t totalSize
    ) noexcept {
      std::uint32_t h = 2166136261U;
      const auto pid = static_cast<std::uint8_t>(pduId);
      h = fnv1a32(std::span<const std::uint8_t>(&pid, 1U), h);
      h = fnv1a32(queryBytes, h);
      const std::array<std::uint8_t, 4> szBytes{
          static_cast<std::uint8_t>((totalSize >> 24U) & 0xFFU),
          static_cast<std::uint8_t>((totalSize >> 16U) & 0xFFU),
          static_cast<std::uint8_t>((totalSize >> 8U) & 0xFFU),
          static_cast<std::uint8_t>(totalSize & 0xFFU),
      };
      return fnv1a32(szBytes, h);
    }

    void appendContinuationToken(
        std::vector<std::uint8_t>& out, std::optional<std::pair<std::uint32_t, std::uint32_t>> token
    ) {
      if (!token.has_value()) {
        out.push_back(0x00U);
        return;
      }
      out.push_back(static_cast<std::uint8_t>(kContinuationTokenBytes));
      appendBe32(out, token->first);
      appendBe32(out, token->second);
    }

    [[nodiscard]] std::vector<std::uint8_t> buildAttrChunkResponse(
        SdpPduId respId, std::uint16_t tid, std::span<const std::uint8_t> fullList, std::uint16_t maxAttrBytes,
        std::span<const std::uint8_t> contBytes, std::uint32_t fingerprint
    ) {
      std::size_t offset = 0U;
      if (!contBytes.empty()) {
        if (contBytes.size() != kContinuationTokenBytes) {
          return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
        }
        const std::uint32_t reqOffset = readBe32(contBytes.data());
        const std::uint32_t reqHash = readBe32(contBytes.data() + 4U);
        if (reqHash != fingerprint || reqOffset == 0U || reqOffset >= fullList.size()) {
          return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
        }
        offset = reqOffset;
      }

      const std::size_t remaining = fullList.size() - offset;
      const std::size_t chunkLen = std::min<std::size_t>(maxAttrBytes, remaining);
      const std::size_t nextOffset = offset + chunkLen;

      std::vector<std::uint8_t> params;
      params.reserve(2U + chunkLen + 1U + kContinuationTokenBytes);
      appendBe16(params, static_cast<std::uint16_t>(chunkLen));
      params.insert(
          params.end(), fullList.begin() + static_cast<std::ptrdiff_t>(offset),
          fullList.begin() + static_cast<std::ptrdiff_t>(nextOffset)
      );
      if (nextOffset < fullList.size()) {
        appendContinuationToken(params, std::pair{static_cast<std::uint32_t>(nextOffset), fingerprint});
      } else {
        appendContinuationToken(params, std::nullopt);
      }
      return buildPdu(respId, tid, params);
    }

    [[nodiscard]] std::vector<std::uint8_t> buildDesFromParts(std::initializer_list<std::vector<std::uint8_t>> parts) {
      std::vector<std::uint8_t> body;
      for (const auto& p : parts) {
        body.insert(body.end(), p.begin(), p.end());
      }
      return SdpServer::encodeDesRaw(body);
    }

  } // namespace

  SdpServer::SdpServer(std::uint16_t maxSearchResponseBytes) : m_maxSearchResponseBytes(maxSearchResponseBytes) {
    registerDefaultRecords();
  }

  SdpServer SdpServer::createEmpty(std::uint16_t maxSearchResponseBytes) {
    return SdpServer(EmptyTag{}, maxSearchResponseBytes);
  }

  void SdpServer::clearRecords() noexcept { m_records.clear(); }

  void SdpServer::addRecord(SdpServiceRecord record) {
    const std::uint32_t handle = record.handle;
    bool hasHandleAttr = false;
    for (auto& attr : record.attributes) {
      if (attr.id == 0x0000U) {
        attr.encodedValue = encodeUint32(handle);
        hasHandleAttr = true;
      }
    }
    if (!hasHandleAttr) {
      record.attributes.push_back(SdpAttribute{.id = 0x0000U, .encodedValue = encodeUint32(handle)});
    }
    std::ranges::sort(record.attributes, [](const SdpAttribute& a, const SdpAttribute& b) { return a.id < b.id; });

    record.uuids.clear();
    for (const auto& attr : record.attributes) {
      collectElementUuids(attr.encodedValue, record.uuids, 0);
    }

    const auto existing =
        std::ranges::find_if(m_records, [handle](const SdpServiceRecord& r) { return r.handle == handle; });
    if (existing != m_records.end()) {
      *existing = std::move(record);
    } else {
      m_records.push_back(std::move(record));
    }
  }

  std::vector<std::uint8_t> SdpServer::encodeUint8(std::uint8_t value) { return {0x08U, value}; }

  std::vector<std::uint8_t> SdpServer::encodeUint16(std::uint16_t value) {
    return {
        0x09U,
        static_cast<std::uint8_t>((static_cast<unsigned>(value) >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(static_cast<unsigned>(value) & 0xFFU),
    };
  }

  std::vector<std::uint8_t> SdpServer::encodeUint32(std::uint32_t value) {
    return {
        0x0AU,
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(value & 0xFFU),
    };
  }

  std::vector<std::uint8_t> SdpServer::encodeBool(bool value) {
    return {0x28U, static_cast<std::uint8_t>(value ? 0x01U : 0x00U)};
  }

  std::vector<std::uint8_t> SdpServer::encodeUuid16(std::uint16_t uuid16) {
    return {
        0x19U,
        static_cast<std::uint8_t>((static_cast<unsigned>(uuid16) >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(static_cast<unsigned>(uuid16) & 0xFFU),
    };
  }

  std::vector<std::uint8_t> SdpServer::encodeUuid32(std::uint32_t uuid32) {
    return {
        0x1AU,
        static_cast<std::uint8_t>((uuid32 >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((uuid32 >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((uuid32 >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(uuid32 & 0xFFU),
    };
  }

  std::vector<std::uint8_t> SdpServer::encodeUuid128(std::span<const std::uint8_t, 16> uuid128) {
    std::vector<std::uint8_t> out;
    out.reserve(17U);
    out.push_back(0x1CU);
    out.insert(out.end(), uuid128.begin(), uuid128.end());
    return out;
  }

  std::vector<std::uint8_t> SdpServer::encodeText(std::string_view text) {
    const std::size_t len = std::min<std::size_t>(text.size(), 0xFFFFU);
    std::vector<std::uint8_t> out;
    if (len <= 0xFFU) {
      out.reserve(2U + len);
      out.push_back(0x25U);
      out.push_back(static_cast<std::uint8_t>(len));
    } else {
      out.reserve(3U + len);
      out.push_back(0x26U);
      appendBe16(out, static_cast<std::uint16_t>(len));
    }
    for (std::size_t i = 0U; i < len; ++i) {
      out.push_back(static_cast<std::uint8_t>(text[i]));
    }
    return out;
  }

  std::vector<std::uint8_t> SdpServer::encodeDes(std::span<const std::vector<std::uint8_t>> elements) {
    std::vector<std::uint8_t> body;
    for (const auto& el : elements) {
      body.insert(body.end(), el.begin(), el.end());
    }
    return encodeDesRaw(body);
  }

  std::vector<std::uint8_t> SdpServer::encodeDes(std::initializer_list<std::vector<std::uint8_t>> elements) {
    return encodeDes(std::span<const std::vector<std::uint8_t>>(elements.begin(), elements.size()));
  }

  std::vector<std::uint8_t> SdpServer::encodeDesRaw(std::span<const std::uint8_t> body) {
    std::vector<std::uint8_t> out;
    if (body.size() <= 0xFFU) {
      out.reserve(2U + body.size());
      out.push_back(0x35U);
      out.push_back(static_cast<std::uint8_t>(body.size()));
    } else {
      out.reserve(3U + body.size());
      out.push_back(0x36U);
      appendBe16(out, static_cast<std::uint16_t>(body.size()));
    }
    out.insert(out.end(), body.begin(), body.end());
    return out;
  }

  void SdpServer::registerDefaultRecords() {
    const auto publicBrowse = buildDesFromParts({encodeUuid16(0x1002U)});
    const auto langBase = buildDesFromParts({encodeUint16(0x656EU), encodeUint16(0x006AU), encodeUint16(0x0100U)});

    // 0x00010000: A2DP Audio Source (0x110A)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010000U,
            .attributes = {
                SdpAttribute{.id = 0x0001U, .encodedValue = buildDesFromParts({encodeUuid16(0x110AU)})},
                SdpAttribute{
                    .id = 0x0004U,
                    .encodedValue = buildDesFromParts({
                        buildDesFromParts({encodeUuid16(0x0100U), encodeUint16(0x0019U)}),
                        buildDesFromParts({encodeUuid16(0x0019U), encodeUint16(0x0103U)}),
                    }),
                },
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0006U, .encodedValue = langBase},
                SdpAttribute{
                    .id = 0x0009U,
                    .encodedValue =
                        buildDesFromParts({buildDesFromParts({encodeUuid16(0x110DU), encodeUint16(0x0103U)})}),
                },
                SdpAttribute{.id = 0x0100U, .encodedValue = encodeText("Audio Source")},
                SdpAttribute{.id = 0x0311U, .encodedValue = encodeUint16(0x0001U)},
            },
        }
    );

    // 0x00010001: Handsfree Audio Gateway (0x111F + 0x1203 GenericAudio)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010001U,
            .attributes = {
                SdpAttribute{
                    .id = 0x0001U,
                    .encodedValue = buildDesFromParts({encodeUuid16(0x111FU), encodeUuid16(0x1203U)}),
                },
                SdpAttribute{
                    .id = 0x0004U,
                    .encodedValue = buildDesFromParts({
                        buildDesFromParts({encodeUuid16(0x0100U)}),
                        buildDesFromParts({encodeUuid16(0x0003U), encodeUint8(0x01U)}),
                    }),
                },
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0006U, .encodedValue = langBase},
                SdpAttribute{
                    .id = 0x0009U,
                    .encodedValue =
                        buildDesFromParts({buildDesFromParts({encodeUuid16(0x111EU), encodeUint16(0x0107U)})}),
                },
                SdpAttribute{.id = 0x0100U, .encodedValue = encodeText("Handsfree Audio Gateway")},
                SdpAttribute{.id = 0x0301U, .encodedValue = encodeUint8(0x01U)},
                SdpAttribute{.id = 0x0311U, .encodedValue = encodeUint16(0x003FU)},
            },
        }
    );

    // 0x00010002: Headset Audio Gateway (0x1112 + 0x1203 GenericAudio)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010002U,
            .attributes = {
                SdpAttribute{
                    .id = 0x0001U,
                    .encodedValue = buildDesFromParts({encodeUuid16(0x1112U), encodeUuid16(0x1203U)}),
                },
                SdpAttribute{
                    .id = 0x0004U,
                    .encodedValue = buildDesFromParts({
                        buildDesFromParts({encodeUuid16(0x0100U)}),
                        buildDesFromParts({encodeUuid16(0x0003U), encodeUint8(0x02U)}),
                    }),
                },
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0006U, .encodedValue = langBase},
                SdpAttribute{
                    .id = 0x0009U,
                    .encodedValue =
                        buildDesFromParts({buildDesFromParts({encodeUuid16(0x1108U), encodeUint16(0x0102U)})}),
                },
                SdpAttribute{.id = 0x0100U, .encodedValue = encodeText("Headset Audio Gateway")},
            },
        }
    );

    // 0x00010003: PnP Information (0x1200)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010003U,
            .attributes = {
                SdpAttribute{.id = 0x0001U, .encodedValue = buildDesFromParts({encodeUuid16(0x1200U)})},
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0200U, .encodedValue = encodeUint16(0x0103U)},
                SdpAttribute{.id = 0x0201U, .encodedValue = encodeUint16(0x1D6BU)},
                SdpAttribute{.id = 0x0202U, .encodedValue = encodeUint16(0x0246U)},
                SdpAttribute{.id = 0x0203U, .encodedValue = encodeUint16(0x0100U)},
                SdpAttribute{.id = 0x0204U, .encodedValue = encodeBool(true)},
                SdpAttribute{.id = 0x0205U, .encodedValue = encodeUint16(0x0002U)},
            },
        }
    );

    const auto avrcpProto = buildDesFromParts({
        buildDesFromParts({encodeUuid16(0x0100U), encodeUint16(0x0017U)}),
        buildDesFromParts({encodeUuid16(0x0017U), encodeUint16(0x0104U)}),
    });
    const auto avrcpProfile = buildDesFromParts({buildDesFromParts({encodeUuid16(0x110EU), encodeUint16(0x0105U)})});

    // 0x00010004: A/V Remote Control Target (0x110C)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010004U,
            .attributes = {
                SdpAttribute{.id = 0x0001U, .encodedValue = buildDesFromParts({encodeUuid16(0x110CU)})},
                SdpAttribute{.id = 0x0004U, .encodedValue = avrcpProto},
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0006U, .encodedValue = langBase},
                SdpAttribute{.id = 0x0009U, .encodedValue = avrcpProfile},
                SdpAttribute{.id = 0x0100U, .encodedValue = encodeText("A/V Remote Control Target")},
                SdpAttribute{.id = 0x0311U, .encodedValue = encodeUint16(0x0001U)},
            },
        }
    );

    // 0x00010005: A/V Remote Control Controller (0x110E + 0x110F)
    addRecord(
        SdpServiceRecord{
            .handle = 0x00010005U,
            .attributes = {
                SdpAttribute{
                    .id = 0x0001U,
                    .encodedValue = buildDesFromParts({encodeUuid16(0x110EU), encodeUuid16(0x110FU)}),
                },
                SdpAttribute{.id = 0x0004U, .encodedValue = avrcpProto},
                SdpAttribute{.id = 0x0005U, .encodedValue = publicBrowse},
                SdpAttribute{.id = 0x0006U, .encodedValue = langBase},
                SdpAttribute{.id = 0x0009U, .encodedValue = avrcpProfile},
                SdpAttribute{.id = 0x0100U, .encodedValue = encodeText("A/V Remote Control")},
                SdpAttribute{.id = 0x0311U, .encodedValue = encodeUint16(0x0002U)},
            },
        }
    );
  }

  std::vector<std::uint8_t> SdpServer::handlePdu(std::span<const std::uint8_t> request) const {
    if (request.size() < kSdpHeaderBytes) {
      const std::uint16_t tid = (request.size() >= 3U) ? readBe16(request.data() + 1U) : 0U;
      return buildErrorResponse(tid, SdpErrorCode::InvalidPduSize);
    }

    const std::uint8_t rawPduId = request[0];
    const std::uint16_t tid = readBe16(request.data() + 1U);
    const std::uint16_t paramLen = readBe16(request.data() + 3U);
    if (kSdpHeaderBytes + static_cast<std::size_t>(paramLen) != request.size()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidPduSize);
    }

    const auto params = request.subspan(kSdpHeaderBytes, paramLen);
    switch (static_cast<SdpPduId>(rawPduId)) {
    case SdpPduId::ServiceSearchRequest:
      return handleServiceSearch(tid, params);
    case SdpPduId::ServiceAttributeRequest:
      return handleServiceAttribute(tid, params);
    case SdpPduId::ServiceSearchAttributeRequest:
      return handleServiceSearchAttribute(tid, params);
    default:
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
  }

  std::vector<std::uint8_t>
  SdpServer::handleServiceSearch(std::uint16_t tid, std::span<const std::uint8_t> params) const {
    const auto pattern = parseServiceSearchPattern(params);
    if (!pattern.has_value()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::size_t afterPat = pattern->consumedBytes;
    if (params.size() < afterPat + 3U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::uint16_t maxRecords = readBe16(params.data() + afterPat);
    if (maxRecords == 0U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const auto cont = parseContinuationState(params.subspan(afterPat + 2U));
    if (!cont.validSyntax) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    if (!cont.validLength) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
    }

    std::vector<std::uint32_t> handles;
    for (const auto& rec : m_records) {
      if (matchesSearchPattern(rec, pattern->uuids)) {
        handles.push_back(rec.handle);
        if (handles.size() >= maxRecords) {
          break;
        }
      }
    }

    const std::size_t totalCount = handles.size();
    const std::size_t maxPerPdu =
        (m_maxSearchResponseBytes > 13U) ? std::max<std::size_t>(1U, (m_maxSearchResponseBytes - 13U) / 4U) : 1U;
    const std::uint32_t fingerprint =
        computeRequestFingerprint(SdpPduId::ServiceSearchRequest, params.subspan(0U, afterPat + 2U), totalCount);

    std::size_t offset = 0U;
    if (!cont.bytes.empty()) {
      if (cont.bytes.size() != kContinuationTokenBytes) {
        return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
      }
      const std::uint32_t reqOffset = readBe32(cont.bytes.data());
      const std::uint32_t reqHash = readBe32(cont.bytes.data() + 4U);
      if (reqHash != fingerprint || reqOffset == 0U || reqOffset >= totalCount) {
        return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
      }
      offset = reqOffset;
    }

    const std::size_t currentCount = std::min(maxPerPdu, totalCount - offset);
    const std::size_t nextOffset = offset + currentCount;

    std::vector<std::uint8_t> outParams;
    outParams.reserve(4U + (currentCount * 4U) + 1U + kContinuationTokenBytes);
    appendBe16(outParams, static_cast<std::uint16_t>(totalCount));
    appendBe16(outParams, static_cast<std::uint16_t>(currentCount));
    for (std::size_t i = offset; i < nextOffset; ++i) {
      appendBe32(outParams, handles[i]);
    }
    if (nextOffset < totalCount) {
      appendContinuationToken(outParams, std::pair{static_cast<std::uint32_t>(nextOffset), fingerprint});
    } else {
      appendContinuationToken(outParams, std::nullopt);
    }
    return buildPdu(SdpPduId::ServiceSearchResponse, tid, outParams);
  }

  std::vector<std::uint8_t>
  SdpServer::handleServiceAttribute(std::uint16_t tid, std::span<const std::uint8_t> params) const {
    if (params.size() < 7U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::uint32_t handle = readBe32(params.data());
    const std::uint16_t maxAttrBytes = readBe16(params.data() + 4U);
    if (maxAttrBytes < 7U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const auto attrIds = parseAttributeIdList(params.subspan(6U));
    if (!attrIds.has_value()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::size_t afterIds = 6U + attrIds->consumedBytes;
    const auto cont = parseContinuationState(params.subspan(afterIds));
    if (!cont.validSyntax) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    if (!cont.validLength) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
    }

    const auto recIt =
        std::ranges::find_if(m_records, [handle](const SdpServiceRecord& r) { return r.handle == handle; });
    if (recIt == m_records.end()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRecordHandle);
    }

    const std::vector<std::uint8_t> fullAttrList = encodeRecordAttributes(*recIt, attrIds->ranges);
    const std::uint32_t fingerprint =
        computeRequestFingerprint(SdpPduId::ServiceAttributeRequest, params.subspan(0U, afterIds), fullAttrList.size());
    return buildAttrChunkResponse(
        SdpPduId::ServiceAttributeResponse, tid, fullAttrList, maxAttrBytes, cont.bytes, fingerprint
    );
  }

  std::vector<std::uint8_t>
  SdpServer::handleServiceSearchAttribute(std::uint16_t tid, std::span<const std::uint8_t> params) const {
    const auto pattern = parseServiceSearchPattern(params);
    if (!pattern.has_value()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::size_t afterPat = pattern->consumedBytes;
    if (params.size() < afterPat + 3U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::uint16_t maxAttrBytes = readBe16(params.data() + afterPat);
    if (maxAttrBytes < 7U) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const auto attrIds = parseAttributeIdList(params.subspan(afterPat + 2U));
    if (!attrIds.has_value()) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    const std::size_t afterIds = afterPat + 2U + attrIds->consumedBytes;
    const auto cont = parseContinuationState(params.subspan(afterIds));
    if (!cont.validSyntax) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidRequestSyntax);
    }
    if (!cont.validLength) {
      return buildErrorResponse(tid, SdpErrorCode::InvalidContinuationState);
    }

    std::vector<std::uint8_t> body;
    for (const auto& rec : m_records) {
      if (!matchesSearchPattern(rec, pattern->uuids)) {
        continue;
      }
      const auto recBytes = encodeRecordAttributes(rec, attrIds->ranges);
      body.insert(body.end(), recBytes.begin(), recBytes.end());
    }
    const std::vector<std::uint8_t> fullAttrLists = encodeDesRaw(body);
    const std::uint32_t fingerprint = computeRequestFingerprint(
        SdpPduId::ServiceSearchAttributeRequest, params.subspan(0U, afterIds), fullAttrLists.size()
    );
    return buildAttrChunkResponse(
        SdpPduId::ServiceSearchAttributeResponse, tid, fullAttrLists, maxAttrBytes, cont.bytes, fingerprint
    );
  }

} // namespace bsdbluezd

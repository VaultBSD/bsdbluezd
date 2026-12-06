/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/sdp_server.hpp"
#include "tests/test_check.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace {

  using namespace bsdbluezd;

  [[nodiscard]] std::uint16_t readBe16(std::span<const std::uint8_t> s, std::size_t off) noexcept {
    return static_cast<std::uint16_t>((static_cast<unsigned>(s[off]) << 8U) | static_cast<unsigned>(s[off + 1U]));
  }

  [[nodiscard]] std::uint32_t readBe32(std::span<const std::uint8_t> s, std::size_t off) noexcept {
    return (static_cast<std::uint32_t>(s[off]) << 24U)
        | (static_cast<std::uint32_t>(s[off + 1U]) << 16U)
        | (static_cast<std::uint32_t>(s[off + 2U]) << 8U)
        | static_cast<std::uint32_t>(s[off + 3U]);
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

  [[nodiscard]] std::vector<std::uint8_t>
  makeRequestPdu(SdpPduId pduId, std::uint16_t tid, std::span<const std::uint8_t> params) {
    std::vector<std::uint8_t> pdu;
    pdu.push_back(static_cast<std::uint8_t>(pduId));
    appendBe16(pdu, tid);
    appendBe16(pdu, static_cast<std::uint16_t>(params.size()));
    pdu.insert(pdu.end(), params.begin(), params.end());
    return pdu;
  }

  [[nodiscard]] std::vector<std::uint8_t>
  makeRequestPdu(SdpPduId pduId, std::uint16_t tid, std::initializer_list<std::uint8_t> params) {
    return makeRequestPdu(pduId, tid, std::span<const std::uint8_t>(params.begin(), params.size()));
  }

  [[nodiscard]] std::vector<std::uint8_t> makeServiceSearchParams(
      std::span<const std::vector<std::uint8_t>> patternUuids, std::uint16_t maxRecords,
      std::span<const std::uint8_t> contState
  ) {
    std::vector<std::uint8_t> params = SdpServer::encodeDes(patternUuids);
    appendBe16(params, maxRecords);
    params.push_back(static_cast<std::uint8_t>(contState.size()));
    params.insert(params.end(), contState.begin(), contState.end());
    return params;
  }

  [[nodiscard]] std::vector<std::uint8_t> makeServiceAttrParams(
      std::uint32_t handle, std::uint16_t maxAttrBytes, std::span<const std::vector<std::uint8_t>> attrIds,
      std::span<const std::uint8_t> contState
  ) {
    std::vector<std::uint8_t> params;
    appendBe32(params, handle);
    appendBe16(params, maxAttrBytes);
    const auto ids = SdpServer::encodeDes(attrIds);
    params.insert(params.end(), ids.begin(), ids.end());
    params.push_back(static_cast<std::uint8_t>(contState.size()));
    params.insert(params.end(), contState.begin(), contState.end());
    return params;
  }

  [[nodiscard]] std::vector<std::uint8_t> makeServiceSearchAttrParams(
      std::span<const std::vector<std::uint8_t>> patternUuids, std::uint16_t maxAttrBytes,
      std::span<const std::vector<std::uint8_t>> attrIds, std::span<const std::uint8_t> contState
  ) {
    std::vector<std::uint8_t> params = SdpServer::encodeDes(patternUuids);
    appendBe16(params, maxAttrBytes);
    const auto ids = SdpServer::encodeDes(attrIds);
    params.insert(params.end(), ids.begin(), ids.end());
    params.push_back(static_cast<std::uint8_t>(contState.size()));
    params.insert(params.end(), contState.begin(), contState.end());
    return params;
  }

  [[nodiscard]] bool containsSubseq(std::span<const std::uint8_t> haystack, std::span<const std::uint8_t> needle) {
    if (needle.empty() || haystack.size() < needle.size()) {
      return false;
    }
    for (std::size_t i = 0U; i + needle.size() <= haystack.size(); ++i) {
      bool match = true;
      for (std::size_t j = 0U; j < needle.size(); ++j) {
        if (haystack[i + j] != needle[j]) {
          match = false;
          break;
        }
      }
      if (match) {
        return true;
      }
    }
    return false;
  }

  void testDefaultRecordsAndSearch() {
    SdpServer srv;
    TEST_CHECK(srv.records().size() == 6U);

    // 1. Search for Handsfree Audio Gateway (0x111F) via UUID16, UUID32, and UUID128.
    const std::array<std::uint8_t, 16> hfpAgUuid128 = {
        0x00U, 0x00U, 0x11U, 0x1FU, 0x00U, 0x00U, 0x10U, 0x00U, 0x80U, 0x00U, 0x00U, 0x80U, 0x5FU, 0x9BU, 0x34U, 0xFBU,
    };
    for (const auto& uuidEl : {
             SdpServer::encodeUuid16(0x111FU),
             SdpServer::encodeUuid32(0x0000111FU),
             SdpServer::encodeUuid128(hfpAgUuid128),
         }) {
      const std::array<std::vector<std::uint8_t>, 1> pat = {uuidEl};
      const auto req = makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0101U, makeServiceSearchParams(pat, 10U, {}));
      const auto resp = srv.handlePdu(req);
      TEST_CHECK(resp.size() == 5U + 4U + 4U + 1U);
      TEST_CHECK(resp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
      TEST_CHECK(readBe16(resp, 1U) == 0x0101U);
      TEST_CHECK(readBe16(resp, 3U) == 9U);
      TEST_CHECK(readBe16(resp, 5U) == 1U); // TotalServiceRecordCount
      TEST_CHECK(readBe16(resp, 7U) == 1U); // CurrentServiceRecordCount
      TEST_CHECK(readBe32(resp, 9U) == 0x00010001U);
      TEST_CHECK(resp[13] == 0x00U); // ContinuationState = 0
    }

    // 2. Search for PublicBrowseRoot (0x1002) matches all 6 default records; maxRecords=2 caps at 2.
    {
      const std::array<std::vector<std::uint8_t>, 1> pat = {SdpServer::encodeUuid16(0x1002U)};
      const auto reqAll =
          makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0102U, makeServiceSearchParams(pat, 10U, {}));
      const auto respAll = srv.handlePdu(reqAll);
      TEST_CHECK(respAll[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
      TEST_CHECK(readBe16(respAll, 5U) == 6U);
      TEST_CHECK(readBe16(respAll, 7U) == 6U);
      TEST_CHECK(readBe32(respAll, 9U) == 0x00010000U);
      TEST_CHECK(readBe32(respAll, 13U) == 0x00010001U);
      TEST_CHECK(readBe32(respAll, 17U) == 0x00010002U);
      TEST_CHECK(readBe32(respAll, 21U) == 0x00010003U);
      TEST_CHECK(readBe32(respAll, 25U) == 0x00010004U);
      TEST_CHECK(readBe32(respAll, 29U) == 0x00010005U);

      const auto reqCap = makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0103U, makeServiceSearchParams(pat, 2U, {}));
      const auto respCap = srv.handlePdu(reqCap);
      TEST_CHECK(readBe16(respCap, 5U) == 2U);
      TEST_CHECK(readBe16(respCap, 7U) == 2U);
      TEST_CHECK(respCap.back() == 0x00U);
    }

    // 3. Multi-UUID search pattern: {0x111F, 0x1203} matches 0x00010001; {0x111F, 0x110A} matches 0.
    {
      const std::array<std::vector<std::uint8_t>, 2> matchPat = {
          SdpServer::encodeUuid16(0x111FU), SdpServer::encodeUuid16(0x1203U)
      };
      const auto resp = srv.handlePdu(
          makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0104U, makeServiceSearchParams(matchPat, 10U, {}))
      );
      TEST_CHECK(readBe16(resp, 5U) == 1U);
      TEST_CHECK(readBe32(resp, 9U) == 0x00010001U);

      const std::array<std::vector<std::uint8_t>, 2> noMatchPat = {
          SdpServer::encodeUuid16(0x111FU), SdpServer::encodeUuid16(0x110AU)
      };
      const auto respNone = srv.handlePdu(
          makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0105U, makeServiceSearchParams(noMatchPat, 10U, {}))
      );
      TEST_CHECK(readBe16(respNone, 5U) == 0U);
      TEST_CHECK(readBe16(respNone, 7U) == 0U);
      TEST_CHECK(respNone[9] == 0x00U);
    }

    // 4. ServiceSearchResponse continuation chunking when maxSearchResponseBytes allows 2 handles per PDU.
    srv.setMaxSearchResponseBytes(21U); // (21 - 13) / 4 = 2 handles per chunk
    const std::array<std::vector<std::uint8_t>, 1> pat = {SdpServer::encodeUuid16(0x1002U)};
    const auto chunk1 =
        srv.handlePdu(makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0106U, makeServiceSearchParams(pat, 10U, {})));
    TEST_CHECK(chunk1[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(chunk1, 5U) == 6U);
    TEST_CHECK(readBe16(chunk1, 7U) == 2U);
    TEST_CHECK(readBe32(chunk1, 9U) == 0x00010000U);
    TEST_CHECK(readBe32(chunk1, 13U) == 0x00010001U);
    const std::uint8_t contLen = chunk1[17];
    TEST_CHECK(contLen == 8U);
    const std::span<const std::uint8_t> contSpan(chunk1.data() + 18U, contLen);

    const auto chunk2 = srv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0107U, makeServiceSearchParams(pat, 10U, contSpan))
    );
    TEST_CHECK(chunk2[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(chunk2, 5U) == 6U);
    TEST_CHECK(readBe16(chunk2, 7U) == 2U);
    TEST_CHECK(readBe32(chunk2, 9U) == 0x00010002U);
    TEST_CHECK(readBe32(chunk2, 13U) == 0x00010003U);
    const std::uint8_t contLen2 = chunk2[17];
    TEST_CHECK(contLen2 == 8U);
    const std::span<const std::uint8_t> contSpan2(chunk2.data() + 18U, contLen2);

    const auto chunk3 = srv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0108U, makeServiceSearchParams(pat, 10U, contSpan2))
    );
    TEST_CHECK(chunk3[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(chunk3, 5U) == 6U);
    TEST_CHECK(readBe16(chunk3, 7U) == 2U);
    TEST_CHECK(readBe32(chunk3, 9U) == 0x00010004U);
    TEST_CHECK(readBe32(chunk3, 13U) == 0x00010005U);
    TEST_CHECK(chunk3[17] == 0x00U);
  }

  void testServiceAttributeAndContinuation() {
    SdpServer srv;

    // 1. Full attribute list for Handsfree Audio Gateway (0x00010001).
    const std::array<std::vector<std::uint8_t>, 1> allRange = {SdpServer::encodeUint32(0x0000FFFFU)};
    const auto req = makeRequestPdu(
        SdpPduId::ServiceAttributeRequest, 0x0201U, makeServiceAttrParams(0x00010001U, 0xFFFFU, allRange, {})
    );
    const auto resp = srv.handlePdu(req);
    TEST_CHECK(resp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceAttributeResponse));
    TEST_CHECK(readBe16(resp, 1U) == 0x0201U);
    const std::uint16_t attrByteCount = readBe16(resp, 5U);
    TEST_CHECK(resp.size() == 7U + attrByteCount + 1U);
    TEST_CHECK(resp.back() == 0x00U);
    const std::span<const std::uint8_t> fullAttrBytes(resp.data() + 7U, attrByteCount);

    // Check expected attribute fragments: RFCOMM ch 1, Profile 0x111E v0x0107, Network 0x01, Features 0x003F.
    const std::vector<std::uint8_t> rfcommProto = SdpServer::encodeDes({
        SdpServer::encodeUuid16(0x0003U),
        SdpServer::encodeUint8(0x01U),
    });
    const std::vector<std::uint8_t> hfpProfile = SdpServer::encodeDes({
        SdpServer::encodeUuid16(0x111EU),
        SdpServer::encodeUint16(0x0107U),
    });
    TEST_CHECK(containsSubseq(fullAttrBytes, rfcommProto));
    TEST_CHECK(containsSubseq(fullAttrBytes, hfpProfile));
    const std::array<std::uint8_t, 5> netAttr = {0x09U, 0x03U, 0x01U, 0x08U, 0x01U};
    const std::array<std::uint8_t, 6> featAttr = {0x09U, 0x03U, 0x11U, 0x09U, 0x00U, 0x3FU};
    TEST_CHECK(containsSubseq(fullAttrBytes, netAttr));
    TEST_CHECK(containsSubseq(fullAttrBytes, featAttr));

    // 2. Chunked ServiceAttributeRequest with maxAttrBytes = 11 must reassemble identically.
    std::vector<std::uint8_t> reassembled;
    std::vector<std::uint8_t> cont;
    unsigned rounds = 0U;
    while (true) {
      ++rounds;
      TEST_CHECK(rounds <= 32U);
      const auto cReq = makeRequestPdu(
          SdpPduId::ServiceAttributeRequest, static_cast<std::uint16_t>(0x0210U + rounds),
          makeServiceAttrParams(0x00010001U, 11U, allRange, cont)
      );
      const auto cResp = srv.handlePdu(cReq);
      TEST_CHECK(cResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceAttributeResponse));
      const std::uint16_t chunkLen = readBe16(cResp, 5U);
      TEST_CHECK(chunkLen > 0U && chunkLen <= 11U);
      reassembled.insert(
          reassembled.end(), cResp.begin() + 7, cResp.begin() + 7 + static_cast<std::ptrdiff_t>(chunkLen)
      );
      const std::uint8_t cLen = cResp[7U + chunkLen];
      if (cLen == 0U) {
        break;
      }
      cont.assign(cResp.begin() + 8 + static_cast<std::ptrdiff_t>(chunkLen), cResp.end());
    }
    TEST_CHECK(rounds > 2U);
    TEST_CHECK(reassembled == std::vector<std::uint8_t>(fullAttrBytes.begin(), fullAttrBytes.end()));

    // 3. PnP record (0x00010003) single uint16 attribute IDs: 0x0201 (0x1D6B), 0x0202 (0x0246), 0x0204 (true).
    const std::array<std::vector<std::uint8_t>, 3> pnpIds = {
        SdpServer::encodeUint16(0x0201U),
        SdpServer::encodeUint16(0x0202U),
        SdpServer::encodeUint16(0x0204U),
    };
    const auto pnpResp = srv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceAttributeRequest, 0x0250U, makeServiceAttrParams(0x00010003U, 512U, pnpIds, {}))
    );
    TEST_CHECK(pnpResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceAttributeResponse));
    const std::span<const std::uint8_t> pnpSpan(pnpResp.data() + 7U, readBe16(pnpResp, 5U));
    const std::array<std::uint8_t, 6> vendorBytes = {0x09U, 0x02U, 0x01U, 0x09U, 0x1DU, 0x6BU};
    const std::array<std::uint8_t, 6> prodBytes = {0x09U, 0x02U, 0x02U, 0x09U, 0x02U, 0x46U};
    const std::array<std::uint8_t, 5> primaryBytes = {0x09U, 0x02U, 0x04U, 0x28U, 0x01U};
    TEST_CHECK(containsSubseq(pnpSpan, vendorBytes));
    TEST_CHECK(containsSubseq(pnpSpan, prodBytes));
    TEST_CHECK(containsSubseq(pnpSpan, primaryBytes));

    // 4. Verify A2DP (0x00010000) and Headset AG (0x00010002) records.
    const auto a2dpResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceAttributeRequest, 0x0251U, makeServiceAttrParams(0x00010000U, 512U, allRange, {})
    ));
    const std::span<const std::uint8_t> a2dpSpan(a2dpResp.data() + 7U, readBe16(a2dpResp, 5U));
    const auto a2dpProfile = SdpServer::encodeDes({SdpServer::encodeUuid16(0x110DU), SdpServer::encodeUint16(0x0103U)});
    TEST_CHECK(containsSubseq(a2dpSpan, a2dpProfile));

    const auto hspResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceAttributeRequest, 0x0252U, makeServiceAttrParams(0x00010002U, 512U, allRange, {})
    ));
    const std::span<const std::uint8_t> hspSpan(hspResp.data() + 7U, readBe16(hspResp, 5U));
    const auto hspRfcomm = SdpServer::encodeDes({SdpServer::encodeUuid16(0x0003U), SdpServer::encodeUint8(0x02U)});
    TEST_CHECK(containsSubseq(hspSpan, hspRfcomm));

    // 5. Invalid record handle -> InvalidRecordHandle (0x0002).
    const auto badHandleResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceAttributeRequest, 0x0253U, makeServiceAttrParams(0xDEADBEEFU, 512U, allRange, {})
    ));
    TEST_CHECK(badHandleResp[0] == static_cast<std::uint8_t>(SdpPduId::ErrorResponse));
    TEST_CHECK(readBe16(badHandleResp, 5U) == static_cast<std::uint16_t>(SdpErrorCode::InvalidRecordHandle));
  }

  void testBluezServiceSearchAttributeQueryAndChunking() {
    SdpServer srv;

    // Exact wire PDU BlueZ 5.88 sends to query Handsfree Audio Gateway (0x111F):
    // PDU=0x06, TID=0x0001, ParamLen=15, DES{UUID16(0x111F)}, MaxAttr=0xFFFF, DES{UINT32(0x0000FFFF)}, Cont=0x00
    const std::array<std::uint8_t, 20> bluezQuery = {
        0x06U, 0x00U, 0x01U, 0x00U, 0x0FU, 0x35U, 0x03U, 0x19U, 0x11U, 0x1FU,
        0xFFU, 0xFFU, 0x35U, 0x05U, 0x0AU, 0x00U, 0x00U, 0xFFU, 0xFFU, 0x00U,
    };
    const auto resp = srv.handlePdu(bluezQuery);
    TEST_CHECK(resp.size() > 8U);
    TEST_CHECK(resp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
    TEST_CHECK(readBe16(resp, 1U) == 0x0001U);
    const std::uint16_t listBytes = readBe16(resp, 5U);
    TEST_CHECK(resp.size() == 7U + listBytes + 1U);
    TEST_CHECK(resp.back() == 0x00U);
    // Outer DES contains inner DES for record 0x00010001.
    TEST_CHECK(resp[7] == 0x35U || resp[7] == 0x36U);
    const std::span<const std::uint8_t> attrListsSpan(resp.data() + 7U, listBytes);
    const std::array<std::uint8_t, 7> handlePair = {0x09U, 0x00U, 0x00U, 0x0AU, 0x00U, 0x01U, 0x00U};
    TEST_CHECK(containsSubseq(attrListsSpan, handlePair));

    // Non-matching UUID -> empty DES (35 00).
    const std::array<std::vector<std::uint8_t>, 1> missPat = {SdpServer::encodeUuid16(0x9999U)};
    const std::array<std::vector<std::uint8_t>, 1> allRange = {SdpServer::encodeUint32(0x0000FFFFU)};
    const auto missResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceSearchAttributeRequest, 0x0301U, makeServiceSearchAttrParams(missPat, 256U, allRange, {})
    ));
    TEST_CHECK(missResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
    TEST_CHECK(readBe16(missResp, 5U) == 2U);
    TEST_CHECK(missResp[7] == 0x35U && missResp[8] == 0x00U && missResp[9] == 0x00U);

    // Chunked ServiceSearchAttribute reassembly.
    const std::array<std::vector<std::uint8_t>, 1> hfpPat = {SdpServer::encodeUuid16(0x111FU)};
    std::vector<std::uint8_t> reassembled;
    std::vector<std::uint8_t> cont;
    unsigned chunks = 0U;
    while (true) {
      ++chunks;
      TEST_CHECK(chunks <= 32U);
      const auto cReq = makeRequestPdu(
          SdpPduId::ServiceSearchAttributeRequest, static_cast<std::uint16_t>(0x0310U + chunks),
          makeServiceSearchAttrParams(hfpPat, 15U, allRange, cont)
      );
      const auto cResp = srv.handlePdu(cReq);
      TEST_CHECK(cResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
      const std::uint16_t len = readBe16(cResp, 5U);
      TEST_CHECK(len > 0U && len <= 15U);
      reassembled.insert(reassembled.end(), cResp.begin() + 7, cResp.begin() + 7 + static_cast<std::ptrdiff_t>(len));
      if (cResp[7U + len] == 0x00U) {
        break;
      }
      cont.assign(cResp.begin() + 8 + static_cast<std::ptrdiff_t>(len), cResp.end());
    }
    TEST_CHECK(chunks > 2U);
    TEST_CHECK(reassembled == std::vector<std::uint8_t>(attrListsSpan.begin(), attrListsSpan.end()));

    // Changing search pattern while passing a previous continuation state -> InvalidContinuationState (0x0005).
    const auto firstChunk = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceSearchAttributeRequest, 0x0390U, makeServiceSearchAttrParams(hfpPat, 15U, allRange, {})
    ));
    const std::uint16_t fcLen = readBe16(firstChunk, 5U);
    const std::span<const std::uint8_t> fcCont(firstChunk.data() + 8U + fcLen, firstChunk[7U + fcLen]);
    const std::array<std::vector<std::uint8_t>, 1> a2dpPat = {SdpServer::encodeUuid16(0x110AU)};
    const auto mismatched = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceSearchAttributeRequest, 0x0391U, makeServiceSearchAttrParams(a2dpPat, 15U, allRange, fcCont)
    ));
    TEST_CHECK(mismatched[0] == static_cast<std::uint8_t>(SdpPduId::ErrorResponse));
    TEST_CHECK(readBe16(mismatched, 5U) == static_cast<std::uint16_t>(SdpErrorCode::InvalidContinuationState));
  }

  void testErrorsAndCustomRecords() {
    SdpServer srv;

    auto expectError = [&](std::span<const std::uint8_t> req, SdpErrorCode expected) {
      const auto resp = srv.handlePdu(req);
      TEST_CHECK(resp.size() == 7U);
      TEST_CHECK(resp[0] == static_cast<std::uint8_t>(SdpPduId::ErrorResponse));
      TEST_CHECK(readBe16(resp, 5U) == static_cast<std::uint16_t>(expected));
    };

    // Truncated header & mismatched parameter length -> InvalidPduSize (0x0004).
    const std::array<std::uint8_t, 2> tiny = {0x02U, 0x00U};
    expectError(tiny, SdpErrorCode::InvalidPduSize);
    const std::array<std::uint8_t, 4> hdrShort = {0x02U, 0x12U, 0x34U, 0x00U};
    expectError(hdrShort, SdpErrorCode::InvalidPduSize);
    const std::array<std::uint8_t, 6> badParamLen = {0x02U, 0x12U, 0x34U, 0x00U, 0x05U, 0x00U};
    expectError(badParamLen, SdpErrorCode::InvalidPduSize);

    // Unknown PDU ID -> InvalidRequestSyntax (0x0003).
    expectError(makeRequestPdu(static_cast<SdpPduId>(0x99U), 0x0001U, {}), SdpErrorCode::InvalidRequestSyntax);

    // Invalid ServiceSearchRequest variants.
    const std::vector<std::uint8_t> emptyPat = {0x35U, 0x00U, 0x00U, 0x05U, 0x00U};
    expectError(makeRequestPdu(SdpPduId::ServiceSearchRequest, 1U, emptyPat), SdpErrorCode::InvalidRequestSyntax);

    const std::array<std::vector<std::uint8_t>, 1> validPat = {SdpServer::encodeUuid16(0x111FU)};
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 2U, makeServiceSearchParams(validPat, 0U, {})),
        SdpErrorCode::InvalidRequestSyntax
    );

    const std::array<std::uint8_t, 17> tooLongCont{};
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 3U, makeServiceSearchParams(validPat, 5U, tooLongCont)),
        SdpErrorCode::InvalidContinuationState
    );

    const std::array<std::uint8_t, 8> badCont = {0x00U, 0x00U, 0x00U, 0x01U, 0xAAU, 0xBBU, 0xCCU, 0xDDU};
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 4U, makeServiceSearchParams(validPat, 5U, badCont)),
        SdpErrorCode::InvalidContinuationState
    );

    // >12 UUIDs in search pattern -> InvalidRequestSyntax.
    std::vector<std::vector<std::uint8_t>> thirteenUuids(13U, SdpServer::encodeUuid16(0x1002U));
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 5U, makeServiceSearchParams(thirteenUuids, 5U, {})),
        SdpErrorCode::InvalidRequestSyntax
    );

    // Invalid ServiceAttributeRequest variants (maxAttrBytes < 7, reversed range, empty attr list, bogus cont).
    const std::array<std::vector<std::uint8_t>, 1> allRange = {SdpServer::encodeUint32(0x0000FFFFU)};
    expectError(
        makeRequestPdu(SdpPduId::ServiceAttributeRequest, 6U, makeServiceAttrParams(0x00010001U, 6U, allRange, {})),
        SdpErrorCode::InvalidRequestSyntax
    );
    const std::array<std::vector<std::uint8_t>, 1> reversedRange = {SdpServer::encodeUint32(0x00100001U)};
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 7U, makeServiceAttrParams(0x00010001U, 64U, reversedRange, {})
        ),
        SdpErrorCode::InvalidRequestSyntax
    );
    const std::array<std::vector<std::uint8_t>, 1> wrongTypeId = {SdpServer::encodeUint8(0x01U)};
    expectError(
        makeRequestPdu(SdpPduId::ServiceAttributeRequest, 8U, makeServiceAttrParams(0x00010001U, 64U, wrongTypeId, {})),
        SdpErrorCode::InvalidRequestSyntax
    );
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 9U, makeServiceAttrParams(0x00010001U, 64U, allRange, badCont)
        ),
        SdpErrorCode::InvalidContinuationState
    );

    // Invalid ServiceSearchAttributeRequest variants.
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceSearchAttributeRequest, 10U, makeServiceSearchAttrParams(validPat, 6U, allRange, {})
        ),
        SdpErrorCode::InvalidRequestSyntax
    );
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceSearchAttributeRequest, 11U,
            makeServiceSearchAttrParams(validPat, 64U, allRange, tooLongCont)
        ),
        SdpErrorCode::InvalidContinuationState
    );

    // Test createEmpty, long text (>255 bytes -> DES16 / TEXT16), replace record by handle, clearRecords.
    auto emptySrv = SdpServer::createEmpty();
    TEST_CHECK(emptySrv.records().empty());
    const std::string longName(300U, 'A');
    emptySrv.addRecord(
        SdpServiceRecord{
            .handle = 0x00020000U,
            .attributes = {
                SdpAttribute{.id = 0x0000U, .encodedValue = SdpServer::encodeUint32(0U)},
                SdpAttribute{.id = 0x0001U, .encodedValue = SdpServer::encodeDes({SdpServer::encodeUuid16(0x110AU)})},
                SdpAttribute{.id = 0x0100U, .encodedValue = SdpServer::encodeText(longName)},
            },
        }
    );
    TEST_CHECK(emptySrv.records().size() == 1U);
    // Replace same handle with bool=false attribute.
    emptySrv.addRecord(
        SdpServiceRecord{
            .handle = 0x00020000U,
            .attributes = {
                SdpAttribute{.id = 0x0001U, .encodedValue = SdpServer::encodeDes({SdpServer::encodeUuid16(0x111FU)})},
                SdpAttribute{.id = 0x0204U, .encodedValue = SdpServer::encodeBool(false)},
            },
        }
    );
    TEST_CHECK(emptySrv.records().size() == 1U);
    // Custom record with Nil, Uint64, Des32, nested DEA, >255 byte DES/Text.
    emptySrv.addRecord(
        SdpServiceRecord{
            .handle = 0x00020001U,
            .attributes = {
                SdpAttribute{.id = 0x0001U, .encodedValue = {0x3FU, 0x00U, 0x00U, 0x00U, 0x03U, 0x19U, 0x11U, 0x0AU}},
                SdpAttribute{.id = 0x0002U, .encodedValue = {0x00U}},
                SdpAttribute{.id = 0x0003U, .encodedValue = {0x0BU, 0, 0, 0, 0, 0, 0, 0, 1}},
                SdpAttribute{.id = 0x0004U, .encodedValue = {0x35U, 0x01U, 0x00U}}, // truncated nested element
            },
        }
    );
    const std::array<std::vector<std::uint8_t>, 1> customPat = {SdpServer::encodeUuid16(0x110AU)};
    const auto customResp = emptySrv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 12U, makeServiceSearchParams(customPat, 5U, {}))
    );
    TEST_CHECK(customResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(customResp, 5U) == 1U);

    // Additional malformed element / syntax / continuation edge cases for complete parser coverage.
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 13U, {0x19U, 0x11U, 0x1FU}), SdpErrorCode::InvalidRequestSyntax
    ); // non-DES pattern
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 14U, {0x35U, 0x02U, 0x19U, 0x11U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // truncated UUID inside DES
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 15U, {0x35U, 0x02U, 0x08U, 0x01U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // non-UUID element in pattern
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 16U, {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // missing maxRecords / cont
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 17U, {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U, 0x05U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // missing continuation byte
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 18U, {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U, 0x05U, 0x01U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // truncated continuation payload
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 19U, {0x36U, 0x00U}), SdpErrorCode::InvalidRequestSyntax
    ); // truncated DES16 header
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 20U, {0x37U, 0x00U}), SdpErrorCode::InvalidRequestSyntax
    ); // truncated DES32 header
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 21U, {0x35U, 0x10U, 0x19U}), SdpErrorCode::InvalidRequestSyntax
    ); // DES payload overruns buffer
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 22U, {0x01U}), SdpErrorCode::InvalidRequestSyntax
    ); // invalid Nil with sizeDesc != 0
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 23U, {0x35U, 0x02U, 0x18U, 0x01U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // invalid 1-byte UUID
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceSearchRequest, 24U,
            makeServiceSearchParams(validPat, 5U, std::array<std::uint8_t, 1>{0x01U})
        ),
        SdpErrorCode::InvalidContinuationState
    ); // wrong-length continuation (1 byte != 8)
    expectError(
        makeRequestPdu(SdpPduId::ServiceAttributeRequest, 25U, {0x00U, 0x01U}), SdpErrorCode::InvalidRequestSyntax
    ); // truncated ServiceAttribute (<7 bytes)
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 26U, {0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x40U, 0x35U, 0x00U, 0x00U}
        ),
        SdpErrorCode::InvalidRequestSyntax
    ); // empty AttributeIDList
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 27U,
            {0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x40U, 0x09U, 0x00U, 0x01U, 0x00U}
        ),
        SdpErrorCode::InvalidRequestSyntax
    ); // non-DES AttributeIDList
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 28U, makeServiceAttrParams(0x00010001U, 64U, allRange, tooLongCont)
        ),
        SdpErrorCode::InvalidContinuationState
    );
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 29U,
            {0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x40U, 0x35U, 0x05U, 0x0AU, 0x00U, 0x00U, 0xFFU, 0xFFU}
        ),
        SdpErrorCode::InvalidRequestSyntax
    ); // missing continuation byte
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceAttributeRequest, 30U,
            makeServiceAttrParams(0x00010001U, 64U, allRange, std::array<std::uint8_t, 1>{0x01U})
        ),
        SdpErrorCode::InvalidContinuationState
    ); // cont len != 8
    expectError(
        makeRequestPdu(SdpPduId::ServiceSearchAttributeRequest, 31U, {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U}),
        SdpErrorCode::InvalidRequestSyntax
    ); // truncated after pattern
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceSearchAttributeRequest, 32U,
            {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U, 0x40U, 0x35U, 0x00U, 0x00U}
        ),
        SdpErrorCode::InvalidRequestSyntax
    ); // empty attr id list
    expectError(
        makeRequestPdu(
            SdpPduId::ServiceSearchAttributeRequest, 33U,
            {0x35U, 0x03U, 0x19U, 0x11U, 0x1FU, 0x00U, 0x40U, 0x35U, 0x05U, 0x0AU, 0x00U, 0x00U, 0xFFU, 0xFFU}
        ),
        SdpErrorCode::InvalidRequestSyntax
    ); // missing cont byte

    emptySrv.clearRecords();
    TEST_CHECK(emptySrv.records().empty());
  }

  void testAvrcpTargetAndControllerRecords() {
    SdpServer srv;

    const std::vector<std::uint8_t> l2capAvctp = SdpServer::encodeDes({
        SdpServer::encodeUuid16(0x0100U),
        SdpServer::encodeUint16(0x0017U),
    });
    const std::vector<std::uint8_t> avctpVer = SdpServer::encodeDes({
        SdpServer::encodeUuid16(0x0017U),
        SdpServer::encodeUint16(0x0104U),
    });
    const std::vector<std::uint8_t> avrcpProfile = SdpServer::encodeDes({
        SdpServer::encodeUuid16(0x110EU),
        SdpServer::encodeUint16(0x0105U),
    });
    const std::array<std::uint8_t, 6> featuresTarget = {0x09U, 0x03U, 0x11U, 0x09U, 0x00U, 0x01U};
    const std::array<std::uint8_t, 6> featuresController = {0x09U, 0x03U, 0x11U, 0x09U, 0x00U, 0x02U};
    const std::array<std::vector<std::uint8_t>, 1> allRange = {SdpServer::encodeUint32(0x0000FFFFU)};

    // 1. Exact wire PDU AirPods Pro 2 sent to query AVRCP Target (0x110C):
    //    ServiceSearchRequest with pattern DES{ UUID16(0x110C) } = 35 03 19 11 0c
    const std::array<std::uint8_t, 13> airpodsSearch0x110c = {
        0x02U, 0x00U, 0x01U, 0x00U, 0x08U, 0x35U, 0x03U, 0x19U, 0x11U, 0x0CU, 0x00U, 0x0AU, 0x00U,
    };
    const auto search110cResp = srv.handlePdu(airpodsSearch0x110c);
    TEST_CHECK(search110cResp.size() == 14U);
    TEST_CHECK(search110cResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(search110cResp, 5U) == 1U);
    TEST_CHECK(readBe16(search110cResp, 7U) == 1U);
    TEST_CHECK(readBe32(search110cResp, 9U) == 0x00010004U);
    TEST_CHECK(search110cResp[13] == 0x00U);

    // 2. Exact wire ServiceSearchAttributeRequest with pattern 35 03 19 11 0c -> record 0x00010004 attributes.
    const std::array<std::uint8_t, 20> airpodsSearchAttr0x110c = {
        0x06U, 0x00U, 0x02U, 0x00U, 0x0FU, 0x35U, 0x03U, 0x19U, 0x11U, 0x0CU,
        0xFFU, 0xFFU, 0x35U, 0x05U, 0x0AU, 0x00U, 0x00U, 0xFFU, 0xFFU, 0x00U,
    };
    const auto attr110cResp = srv.handlePdu(airpodsSearchAttr0x110c);
    TEST_CHECK(attr110cResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
    TEST_CHECK(readBe16(attr110cResp, 1U) == 0x0002U);
    const std::uint16_t attr110cBytes = readBe16(attr110cResp, 5U);
    TEST_CHECK(attr110cResp.size() == 7U + attr110cBytes + 1U);
    TEST_CHECK(attr110cResp.back() == 0x00U);
    const std::span<const std::uint8_t> attr110cSpan(attr110cResp.data() + 7U, attr110cBytes);
    const std::array<std::uint8_t, 8> targetHandleAttr = {0x09U, 0x00U, 0x00U, 0x0AU, 0x00U, 0x01U, 0x00U, 0x04U};
    TEST_CHECK(containsSubseq(attr110cSpan, targetHandleAttr));
    TEST_CHECK(containsSubseq(attr110cSpan, SdpServer::encodeUuid16(0x110CU)));
    TEST_CHECK(containsSubseq(attr110cSpan, l2capAvctp));
    TEST_CHECK(containsSubseq(attr110cSpan, avctpVer));
    TEST_CHECK(containsSubseq(attr110cSpan, avrcpProfile));
    TEST_CHECK(containsSubseq(attr110cSpan, SdpServer::encodeText("A/V Remote Control Target")));
    TEST_CHECK(containsSubseq(attr110cSpan, featuresTarget));
    TEST_CHECK(!containsSubseq(attr110cSpan, featuresController));

    // 3. Query 0x110E via ServiceSearchRequest -> matches both 0x00010004 (profile 0x110E) and 0x00010005.
    const std::array<std::vector<std::uint8_t>, 1> pat110e = {SdpServer::encodeUuid16(0x110EU)};
    const auto search110eResp = srv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0401U, makeServiceSearchParams(pat110e, 10U, {}))
    );
    TEST_CHECK(search110eResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(search110eResp, 5U) == 2U);
    TEST_CHECK(readBe16(search110eResp, 7U) == 2U);
    TEST_CHECK(readBe32(search110eResp, 9U) == 0x00010004U);
    TEST_CHECK(readBe32(search110eResp, 13U) == 0x00010005U);
    TEST_CHECK(search110eResp[17] == 0x00U);

    // 4. Query 0x110E via ServiceSearchAttributeRequest -> returns both records with expected attributes.
    const auto attr110eResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceSearchAttributeRequest, 0x0402U, makeServiceSearchAttrParams(pat110e, 0xFFFFU, allRange, {})
    ));
    TEST_CHECK(attr110eResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
    const std::span<const std::uint8_t> attr110eSpan(attr110eResp.data() + 7U, readBe16(attr110eResp, 5U));
    TEST_CHECK(containsSubseq(attr110eSpan, SdpServer::encodeText("A/V Remote Control Target")));
    TEST_CHECK(containsSubseq(attr110eSpan, SdpServer::encodeText("A/V Remote Control")));
    TEST_CHECK(containsSubseq(attr110eSpan, featuresTarget));
    TEST_CHECK(containsSubseq(attr110eSpan, featuresController));

    // 5. Query 0x110F via ServiceSearchRequest and ServiceSearchAttributeRequest -> matches 0x00010005 only.
    const std::array<std::vector<std::uint8_t>, 1> pat110f = {SdpServer::encodeUuid16(0x110FU)};
    const auto search110fResp = srv.handlePdu(
        makeRequestPdu(SdpPduId::ServiceSearchRequest, 0x0403U, makeServiceSearchParams(pat110f, 10U, {}))
    );
    TEST_CHECK(search110fResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchResponse));
    TEST_CHECK(readBe16(search110fResp, 5U) == 1U);
    TEST_CHECK(readBe16(search110fResp, 7U) == 1U);
    TEST_CHECK(readBe32(search110fResp, 9U) == 0x00010005U);
    TEST_CHECK(search110fResp[13] == 0x00U);

    const auto attr110fResp = srv.handlePdu(makeRequestPdu(
        SdpPduId::ServiceSearchAttributeRequest, 0x0404U, makeServiceSearchAttrParams(pat110f, 0xFFFFU, allRange, {})
    ));
    TEST_CHECK(attr110fResp[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
    const std::span<const std::uint8_t> attr110fSpan(attr110fResp.data() + 7U, readBe16(attr110fResp, 5U));
    const std::array<std::uint8_t, 8> ctrlHandleAttr = {0x09U, 0x00U, 0x00U, 0x0AU, 0x00U, 0x01U, 0x00U, 0x05U};
    TEST_CHECK(containsSubseq(attr110fSpan, ctrlHandleAttr));
    TEST_CHECK(containsSubseq(attr110fSpan, SdpServer::encodeUuid16(0x110EU)));
    TEST_CHECK(containsSubseq(attr110fSpan, SdpServer::encodeUuid16(0x110FU)));
    TEST_CHECK(containsSubseq(attr110fSpan, l2capAvctp));
    TEST_CHECK(containsSubseq(attr110fSpan, avctpVer));
    TEST_CHECK(containsSubseq(attr110fSpan, avrcpProfile));
    TEST_CHECK(containsSubseq(attr110fSpan, SdpServer::encodeText("A/V Remote Control")));
    TEST_CHECK(containsSubseq(attr110fSpan, featuresController));
    TEST_CHECK(!containsSubseq(attr110fSpan, featuresTarget));
  }

} // namespace

int main() {
  testDefaultRecordsAndSearch();
  testServiceAttributeAndContinuation();
  testBluezServiceSearchAttributeQueryAndChunking();
  testErrorsAndCustomRecords();
  testAvrcpTargetAndControllerRecords();
  return 0;
}

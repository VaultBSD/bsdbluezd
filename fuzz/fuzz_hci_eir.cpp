/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/ble_protocol.hpp"
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hid_report.hpp"
#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  std::ignore = bsdbluezd::hci::parseEirData(bytes);
  std::ignore = bsdbluezd::hci::decodeHciEvent(bytes);

  const auto map = bsdbluezd::hid::parseHidReportDescriptor(bytes);
  bsdbluezd::hid::HidReportSession hidSess(map);
  std::ignore = hidSess.decodeInputReport(bytes, true);
  std::ignore = hidSess.decodeInputReport(bytes, false);
  std::ignore = hidSess.releaseAllPressedKeys();

  std::ignore = bsdbluezd::hid::parseSdpServiceSearchAttrResponse(bytes, 1U);
  bsdbluezd::hid::SdpHidInfo sdpInfo;
  bsdbluezd::hid::parseSdpHidAttributeList(bytes, sdpInfo);

  bsdbluezd::ble::SmpConfig cfg{};
  const std::size_t nCopy = std::min(size, cfg.entropy.size());
  std::copy_n(bytes.begin(), nCopy, cfg.entropy.begin());
  bsdbluezd::ble::SmpInitiatorSession smp(cfg);
  smp.startPairing();
  smp.onPdu(bytes);
  std::ignore = smp.takeActions();

  bsdbluezd::ble::GattHogpClient gatt;
  gatt.start();
  gatt.onPdu(bytes);
  std::ignore = gatt.takeActions();

  if (size <= 128U) {
    const std::string_view sv(reinterpret_cast<const char*>(data), size);
    std::ignore = bsdbluezd::BdAddr::parse(sv);
    std::ignore = bsdbluezd::normalizeUuid(sv);
    std::ignore = bsdbluezd::isValidUtf8Text(sv, 64U);
  }
  return 0;
}

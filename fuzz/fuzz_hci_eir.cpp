/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> bytes(data, size);
  std::ignore = bsdbluezd::hci::parseEirData(bytes);
  std::ignore = bsdbluezd::hci::decodeHciEvent(bytes);
  if (size <= 128U) {
    const std::string_view sv(reinterpret_cast<const char*>(data), size);
    std::ignore = bsdbluezd::BdAddr::parse(sv);
    std::ignore = bsdbluezd::normalizeUuid(sv);
    std::ignore = bsdbluezd::isValidUtf8Text(sv, 64U);
  }
  return 0;
}

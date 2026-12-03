/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hcsecd_keys.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view sv(reinterpret_cast<const char*>(data), size);
  const auto entries1 = bsdbluezd::parseHcsecdKeysText(sv);
  const auto entries2 = bsdbluezd::parseHcsecdConfigText(sv);
  for (const auto& entry : entries1) {
    std::ignore = bsdbluezd::formatHcsecdKeysEntry(entry);
  }
  for (const auto& entry : entries2) {
    std::ignore = bsdbluezd::formatHcsecdKeysEntry(entry);
  }
  return 0;
}

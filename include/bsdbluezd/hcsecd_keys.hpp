/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  struct HcsecdKeyEntry {
    BdAddr address{};
    std::string name;
    bool hasKey = false;
    std::array<std::uint8_t, 16> key{};
    bool hasPin = false;
    std::string pin;

    bool operator==(const HcsecdKeyEntry&) const = default;
  };

  [[nodiscard]] std::vector<HcsecdKeyEntry> parseHcsecdKeysText(std::string_view content);
  [[nodiscard]] std::vector<HcsecdKeyEntry> parseHcsecdConfigText(std::string_view content);
  [[nodiscard]] std::string formatHcsecdKeysEntry(const HcsecdKeyEntry& entry);

} // namespace bsdbluezd

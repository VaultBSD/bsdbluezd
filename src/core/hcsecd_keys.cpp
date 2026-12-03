/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hcsecd_keys.hpp"

#include "bsdbluezd/types.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd {

  namespace {

    [[nodiscard]] std::string_view trimSv(std::string_view sv) noexcept {
      while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1U);
      }
      while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1U);
      }
      return sv;
    }

    [[nodiscard]] std::optional<std::uint8_t> hexNibble(char ch) noexcept {
      if (ch >= '0' && ch <= '9') {
        return static_cast<std::uint8_t>(ch - '0');
      }
      if (ch >= 'a' && ch <= 'f') {
        return static_cast<std::uint8_t>(10 + (ch - 'a'));
      }
      if (ch >= 'A' && ch <= 'F') {
        return static_cast<std::uint8_t>(10 + (ch - 'A'));
      }
      return std::nullopt;
    }

    [[nodiscard]] bool parseHex16(std::string_view hex, std::array<std::uint8_t, 16>& out) noexcept {
      if (hex.starts_with("0x") || hex.starts_with("0X")) {
        hex.remove_prefix(2U);
      }
      if (hex.size() != 32U) {
        return false;
      }
      for (std::size_t i = 0U; i < 16U; ++i) {
        const auto hi = hexNibble(hex[i * 2U]);
        const auto lo = hexNibble(hex[(i * 2U) + 1U]);
        if (!hi.has_value() || !lo.has_value()) {
          return false;
        }
        out[i] = static_cast<std::uint8_t>((static_cast<unsigned>(*hi) << 4U) | static_cast<unsigned>(*lo));
      }
      return true;
    }

    [[nodiscard]] std::string stripQuotes(std::string_view sv) {
      sv = trimSv(sv);
      if (sv.size() >= 2U && sv.front() == '"' && sv.back() == '"') {
        sv = sv.substr(1U, sv.size() - 2U);
      }
      return std::string(sv);
    }

  } // namespace

  std::vector<HcsecdKeyEntry> parseHcsecdKeysText(std::string_view content) {
    // FreeBSD hcsecd(8) dumps /var/db/hcsecd.keys in the format:
    //   bdaddr xx:xx:xx:xx:xx:xx <32-hex-chars>
    // or `<addr> <32-hex-chars>`. Lines starting with '#' are comments.
    std::vector<HcsecdKeyEntry> entries;
    std::size_t pos = 0U;
    while (pos < content.size()) {
      const std::size_t nl = content.find('\n', pos);
      std::string_view line = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
      pos = (nl == std::string_view::npos) ? content.size() : nl + 1U;

      const std::size_t hashPos = line.find('#');
      if (hashPos != std::string_view::npos) {
        line = line.substr(0U, hashPos);
      }
      line = trimSv(line);
      if (line.empty()) {
        continue;
      }

      std::vector<std::string_view> tokens;
      std::size_t tpos = 0U;
      while (tpos < line.size()) {
        while (tpos < line.size() && std::isspace(static_cast<unsigned char>(line[tpos])) != 0) {
          ++tpos;
        }
        const std::size_t start = tpos;
        while (tpos < line.size() && std::isspace(static_cast<unsigned char>(line[tpos])) == 0) {
          ++tpos;
        }
        if (tpos > start) {
          tokens.push_back(line.substr(start, tpos - start));
        }
      }

      std::optional<BdAddr> addr;
      std::array<std::uint8_t, 16> key{};
      bool hasKey = false;
      if (tokens.size() >= 3U && tokens[0] == "bdaddr") {
        addr = BdAddr::parse(tokens[1]);
        const std::size_t keyIdx = (tokens[2] == "key" && tokens.size() >= 4U) ? 3U : 2U;
        hasKey = parseHex16(tokens[keyIdx], key);
      } else if (tokens.size() >= 2U) {
        addr = BdAddr::parse(tokens[0]);
        hasKey = parseHex16(tokens[1], key);
      }
      if (addr.has_value() && hasKey) {
        entries.push_back(HcsecdKeyEntry{.address = *addr, .hasKey = true, .key = key});
      }
    }
    return entries;
  }

  std::vector<HcsecdKeyEntry> parseHcsecdConfigText(std::string_view content) {
    // Minimal parser for /etc/bluetooth/hcsecd.conf device { ... } stanzas.
    std::vector<HcsecdKeyEntry> entries;
    std::optional<HcsecdKeyEntry> current;

    std::size_t pos = 0U;
    while (pos < content.size()) {
      const std::size_t nl = content.find('\n', pos);
      std::string_view line = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
      pos = (nl == std::string_view::npos) ? content.size() : nl + 1U;

      const std::size_t hashPos = line.find('#');
      if (hashPos != std::string_view::npos) {
        line = line.substr(0U, hashPos);
      }
      line = trimSv(line);
      if (line.empty()) {
        continue;
      }

      if (line.starts_with("device") && line.contains('{')) {
        current = HcsecdKeyEntry{};
        continue;
      }
      if (!current.has_value()) {
        continue;
      }
      if (line.contains('}')) {
        if (!current->address.isZero()) {
          entries.push_back(std::move(*current));
        }
        current.reset();
        continue;
      }
      const std::size_t semi = line.find(';');
      if (semi != std::string_view::npos) {
        line = trimSv(line.substr(0U, semi));
      }
      const std::size_t ws = line.find_first_of(" \t");
      if (ws == std::string_view::npos) {
        continue;
      }
      const std::string_view key = line.substr(0U, ws);
      const std::string_view val = trimSv(line.substr(ws + 1U));
      if (key == "bdaddr") {
        if (const auto parsed = BdAddr::parse(val)) {
          current->address = *parsed;
        }
      } else if (key == "name") {
        current->name = stripQuotes(val);
      } else if (key == "key") {
        if (val != "nokey") {
          current->hasKey = parseHex16(val, current->key);
        }
      } else if (key == "pin" && val != "nopin") {
        current->pin = stripQuotes(val);
        current->hasPin = !current->pin.empty();
      }
    }
    return entries;
  }

  std::string formatHcsecdKeysEntry(const HcsecdKeyEntry& entry) {
    static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                  '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    std::string out = "bdaddr " + entry.address.toString() + " ";
    if (entry.hasKey) {
      out.reserve(out.size() + 33U);
      for (const std::uint8_t b : entry.key) {
        out.push_back(kHex[(static_cast<unsigned>(b) >> 4U) & 0x0FU]);
        out.push_back(kHex[static_cast<unsigned>(b) & 0x0FU]);
      }
    }
    out.push_back('\n');
    return out;
  }

} // namespace bsdbluezd

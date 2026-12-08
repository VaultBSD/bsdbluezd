/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace bsdbluez::audiod {

  struct RouteState {
    std::string preferredSink;
    std::string preferredSource;
    bool btRouted = false;
    bool userOverrodeBt = false;

    bool operator==(const RouteState&) const = default;
  };

  /// @brief Resolve the default persisted route state file path:
  ///        `$XDG_STATE_HOME/bsdbluez/audio-route.json` or `$HOME/.local/state/bsdbluez/audio-route.json`.
  [[nodiscard]] std::filesystem::path resolveDefaultRouteStatePath();

  /// @brief Serialize a RouteState into compact JSON.
  [[nodiscard]] std::string serializeRouteStateJson(const RouteState& state);

  /// @brief Parse a RouteState from JSON text. Returns default-initialized state on parse failure.
  [[nodiscard]] RouteState parseRouteStateJson(std::string_view jsonText);

  /// @brief Load persisted RouteState from disk. Returns default state if missing or unreadable.
  [[nodiscard]] RouteState loadRouteState(const std::filesystem::path& path);

  /// @brief Atomically persist RouteState to disk (`.tmp` write + rename).
  [[nodiscard]] bool saveRouteStateAtomic(const std::filesystem::path& path, const RouteState& state);

} // namespace bsdbluez::audiod

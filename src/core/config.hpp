/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bsdbluezd {

  struct DaemonConfig {
    std::string configPath;
    bool hasExplicitConfig = false;
    std::string stateDir = BSDBLUEZD_DEFAULT_STATE_DIR;
    std::string hcsecdKeysPath = "/var/db/hcsecd.keys";
    std::string hcsecdConfPath = "/etc/bluetooth/hcsecd.conf";
    std::string adapterPrefix = "ubt";
    BusKind bus = BusKind::System;
    AuthMode authMode = AuthMode::Polkit;
    std::uint32_t pollIntervalMs = 2000;
    std::uint32_t discoverableTimeout = 180;
    std::uint32_t pairableTimeout = 0;
    bool devdEnabled = true;
    std::string devdSocketPath = "/var/run/devd.seqpacket.pipe";
    bool sandboxEnabled = true;
    bool foreground = false;
    bool verbose = false;
    bool showHelp = false;
    bool showVersion = false;
  };

  [[nodiscard]] Result<void> applyIniContent(std::string_view content, DaemonConfig& cfg);
  [[nodiscard]] Result<DaemonConfig>
  loadConfig(int argc, const char* const* argv, std::optional<std::string_view> defaultConfigOverride = std::nullopt);
  [[nodiscard]] std::string_view usageText() noexcept;

} // namespace bsdbluezd

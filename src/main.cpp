/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"
#include "core/config.hpp"
#include "platform/daemon.hpp"

#include <cstdio>

int main(int argc, char** argv) noexcept {
  try {
    auto cfg = bsdbluezd::loadConfig(argc, argv);
    if (!cfg.has_value()) {
      std::fprintf(stderr, "bsdbluezd: %s\n", cfg.error().message.c_str());
      return 1;
    }
    if (cfg->showHelp) {
      const auto usage = bsdbluezd::usageText();
      std::fwrite(usage.data(), 1U, usage.size(), stdout);
      return 0;
    }
    if (cfg->showVersion) {
      std::printf("bsdbluezd %s\n", BSDBLUEZD_VERSION);
      return 0;
    }

    bsdbluezd::Daemon daemon(*cfg);
    return daemon.run();
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "bsdbluezd: fatal error: %s\n", ex.what());
    return 1;
  } catch (...) {
    std::fputs("bsdbluezd: unknown fatal error\n", stderr);
    return 1;
  }
}

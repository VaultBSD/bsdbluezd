/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"
#include "core/config.hpp"

#include <atomic>

namespace bsdbluezd {

  class Daemon {
  public:
    explicit Daemon(DaemonConfig config) noexcept;
    [[nodiscard]] int run();
    void requestStop() noexcept;

  private:
    DaemonConfig m_config;
    std::atomic<bool> m_stopRequested{false};
  };

} // namespace bsdbluezd

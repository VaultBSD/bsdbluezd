/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"

#include <vector>

namespace bsdbluezd {

  [[nodiscard]] bool inCapabilityMode() noexcept;

  class Sandbox final : public ISandbox {
  public:
    explicit Sandbox(bool enabled = true) noexcept : m_enabled(enabled) {}
    ~Sandbox() override;

    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;
    Sandbox(Sandbox&&) = delete;
    Sandbox& operator=(Sandbox&&) = delete;

    void setProtectedFds(int stateDirFd, int devdFd, std::vector<int> hciFds, int dbusFd = -1, int helperFd = -1);

    [[nodiscard]] Result<void> prepare(AuthMode authMode) override;
    [[nodiscard]] Result<bool> enter() override;
    void reset() noexcept;

    [[nodiscard]] bool active() const noexcept override { return m_entered; }
    [[nodiscard]] void* capPwd() const noexcept;
    [[nodiscard]] void* capGrp() const noexcept;

  private:
    bool m_enabled = true;
    bool m_needPwdGrp = false;
    bool m_entered = false;
    int m_stateDirFd = -1;
    int m_devdFd = -1;
    int m_dbusFd = -1;
    int m_helperFd = -1;
    std::vector<int> m_hciFds;
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    void* m_capCasper = nullptr;
    void* m_capPwd = nullptr;
    void* m_capGrp = nullptr;
#endif
  };

} // namespace bsdbluezd

/* SPDX-License-Identifier: BSD-3-Clause */
#include "platform/sandbox.hpp"

#include "bsdbluezd/types.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <expected>
#include <string>
#include <vector>

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
#include <libcasper.h>
#include <sys/capsicum.h>
#include <sys/types.h>
// FreeBSD <casper/*.h> headers require <libcasper.h> and POSIX types first.
#include <casper/cap_grp.h>
#include <casper/cap_pwd.h>
#elifdef __FreeBSD__
#include <sys/capsicum.h>
#endif

namespace bsdbluezd {

  bool inCapabilityMode() noexcept {
#ifdef __FreeBSD__
    unsigned int mode = 0U;
    return ::cap_getmode(&mode) == 0 && mode != 0U;
#else
    return false;
#endif
  }

  Sandbox::~Sandbox() { reset(); }

  void Sandbox::setProtectedFds(int stateDirFd, int devdFd, std::vector<int> hciFds, int dbusFd, int helperFd) {
    m_stateDirFd = stateDirFd;
    m_devdFd = devdFd;
    m_hciFds = std::move(hciFds);
    m_dbusFd = dbusFd;
    m_helperFd = helperFd;
  }

  Result<void> Sandbox::prepare(AuthMode authMode) {
    reset();
    m_needPwdGrp = (authMode == AuthMode::Wheel);
    if (!m_enabled) {
      return {};
    }

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    if (m_needPwdGrp) {
      m_capCasper = ::cap_init();
      if (m_capCasper == nullptr) {
        const int err = errno != 0 ? errno : EIO;
        return makeError(BluezError::Failed, "cap_init failed: " + std::string(std::strerror(err)), err);
      }
      m_capPwd = ::cap_service_open(static_cast<cap_channel_t*>(m_capCasper), "system.pwd");
      m_capGrp = ::cap_service_open(static_cast<cap_channel_t*>(m_capCasper), "system.grp");
      if (m_capPwd == nullptr || m_capGrp == nullptr) {
        const int err = errno != 0 ? errno : EIO;
        reset();
        return makeError(BluezError::Failed, "cap_service_open(system.pwd/grp) failed", err);
      }
      static constexpr std::array<const char*, 1> kPwdCmds = {"getpwuid_r"};
      static constexpr std::array<const char*, 1> kGrpCmds = {"getgrnam_r"};
      static constexpr std::array<const char*, 3> kGroups = {"wheel", "operator", "sudo"};
      if (::cap_pwd_limit_cmds(static_cast<cap_channel_t*>(m_capPwd), kPwdCmds.data(), kPwdCmds.size()) != 0
          || ::cap_grp_limit_cmds(static_cast<cap_channel_t*>(m_capGrp), kGrpCmds.data(), kGrpCmds.size()) != 0
          || ::cap_grp_limit_groups(static_cast<cap_channel_t*>(m_capGrp), kGroups.data(), kGroups.size(), nullptr, 0U)
              != 0) {
        const int err = errno != 0 ? errno : EPERM;
        reset();
        return makeError(BluezError::Failed, "cap_pwd/grp limit failed", err);
      }
    }
#endif
    return {};
  }

  Result<bool> Sandbox::enter() {
    if (!m_enabled) {
      return false;
    }
#ifdef __FreeBSD__
    if (m_stateDirFd >= 0) {
      cap_rights_t dirRights{};
      cap_rights_init(
          &dirRights, CAP_LOOKUP, CAP_READ, CAP_WRITE, CAP_CREATE, CAP_FTRUNCATE, CAP_SEEK, CAP_UNLINKAT,
          CAP_RENAMEAT_SOURCE, CAP_RENAMEAT_TARGET, CAP_MKDIRAT, CAP_FSTAT, CAP_FCHMOD, CAP_FCHMODAT, CAP_EVENT,
          CAP_FCNTL
      );
      if (::cap_rights_limit(m_stateDirFd, &dirRights) != 0) {
        const int err = errno != 0 ? errno : EPERM;
        return makeError(BluezError::Failed, "cap_rights_limit(stateDirFd) failed", err);
      }
    }
    if (m_devdFd >= 0) {
      cap_rights_t devdRights{};
      cap_rights_init(&devdRights, CAP_READ, CAP_EVENT, CAP_FCNTL);
      if (::cap_rights_limit(m_devdFd, &devdRights) != 0) {
        const int err = errno != 0 ? errno : EPERM;
        return makeError(BluezError::Failed, "cap_rights_limit(devdFd) failed", err);
      }
    }
    if (m_dbusFd >= 0) {
      cap_rights_t busRights{};
      cap_rights_init(&busRights, CAP_READ, CAP_WRITE, CAP_EVENT, CAP_FCNTL);
      if (::cap_rights_limit(m_dbusFd, &busRights) != 0) {
        const int err = errno != 0 ? errno : EPERM;
        return makeError(BluezError::Failed, "cap_rights_limit(dbusFd) failed", err);
      }
    }
    if (m_helperFd >= 0) {
      cap_rights_t helperRights{};
      cap_rights_init(&helperRights, CAP_READ, CAP_WRITE, CAP_EVENT, CAP_FCNTL);
      if (::cap_rights_limit(m_helperFd, &helperRights) != 0) {
        const int err = errno != 0 ? errno : EPERM;
        return makeError(BluezError::Failed, "cap_rights_limit(helperFd) failed", err);
      }
    }
    for (const int hfd : m_hciFds) {
      if (hfd >= 0) {
        cap_rights_t hciRights{};
        cap_rights_init(
            &hciRights, CAP_READ, CAP_WRITE, CAP_EVENT, CAP_FCNTL, CAP_IOCTL, CAP_GETSOCKOPT, CAP_SETSOCKOPT,
            CAP_ACCEPT, CAP_GETPEERNAME
        );
        if (::cap_rights_limit(hfd, &hciRights) != 0) {
          const int err = errno != 0 ? errno : EPERM;
          return makeError(BluezError::Failed, "cap_rights_limit(hciFd) failed", err);
        }
      }
    }

    if (::cap_enter() != 0) {
      const int err = errno != 0 ? errno : EPERM;
      return makeError(BluezError::Failed, "cap_enter failed: " + std::string(std::strerror(err)), err);
    }
    m_entered = true;
    return true;
#else
    m_entered = false;
    return false;
#endif
  }

  void Sandbox::reset() noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    if (m_capGrp != nullptr) {
      ::cap_close(static_cast<cap_channel_t*>(m_capGrp));
      m_capGrp = nullptr;
    }
    if (m_capPwd != nullptr) {
      ::cap_close(static_cast<cap_channel_t*>(m_capPwd));
      m_capPwd = nullptr;
    }
    if (m_capCasper != nullptr) {
      ::cap_close(static_cast<cap_channel_t*>(m_capCasper));
      m_capCasper = nullptr;
    }
#endif
    m_entered = false;
  }

  void* Sandbox::capPwd() const noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    return m_capPwd;
#else
    (void)m_enabled;
    return nullptr;
#endif
  }

  void* Sandbox::capGrp() const noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    return m_capGrp;
#else
    (void)m_enabled;
    return nullptr;
#endif
  }

} // namespace bsdbluezd

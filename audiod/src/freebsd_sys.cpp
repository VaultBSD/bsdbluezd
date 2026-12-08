/* SPDX-License-Identifier: BSD-3-Clause */
#include "freebsd_sys.hpp"

#include <pulse/timeval.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

#if defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#if defined(BSDBLUEZD_HAVE_FREEBSD_MIXER)
#include <mixer.h>
#endif
#endif

namespace bsdbluez::audiod {

  namespace {

#if defined(__FreeBSD__)
    constexpr const char* kDevdSeqpacketPath = "/var/run/devd.seqpacket.pipe";
#endif
    constexpr pa_usec_t kDeviceWaitTimeoutUsec = 5000ULL * 1000ULL;

  } // namespace

  bool defaultCheckDeviceAccessible(const std::string& path) noexcept {
    return !path.empty() && ::access(path.c_str(), R_OK | W_OK) == 0;
  }

  std::optional<int> freebsdGetDefaultSoundUnit() noexcept {
#if defined(__FreeBSD__)
    int unit = -1;
    std::size_t len = sizeof(unit);
    if (::sysctlbyname("hw.snd.default_unit", &unit, &len, nullptr, 0) == 0 && len == sizeof(unit) && unit >= 0) {
      return unit;
    }
#endif
    return std::nullopt;
  }

  bool freebsdSetDefaultSoundUnit(int unit) noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_MIXER)
    if (unit < 0) {
      return false;
    }
    std::array<char, 64> pathBuf{};
    std::string devPath;
    if (::mixer_get_path(pathBuf.data(), pathBuf.size(), unit) == 0 && pathBuf[0] != '\0') {
      devPath = pathBuf.data();
    } else {
      devPath = "/dev/mixer" + std::to_string(unit);
    }
    struct mixer* mix = ::mixer_open(devPath.c_str());
    if (mix == nullptr) {
      return false;
    }
    const bool ok = (::mixer_set_dunit(mix, unit) == 0);
    (void)::mixer_close(mix);
    return ok;
#else
    (void)unit;
    return false;
#endif
  }

  DeviceReadinessWatcher::DeviceReadinessWatcher(pa_mainloop_api* api) noexcept : m_api(api) {}

  DeviceReadinessWatcher::~DeviceReadinessWatcher() { stop(); }

  void DeviceReadinessWatcher::start(
      const std::string& dspPath, std::function<void()> onReady, std::function<void()> onTimeout
  ) {
    stop();
    if (m_api == nullptr) {
      return;
    }
    m_dspPath = dspPath;
    m_dspBasename = std::filesystem::path(dspPath).filename().string();
    m_onReady = std::move(onReady);
    m_onTimeout = std::move(onTimeout);

#if defined(__FreeBSD__)
    const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", kDevdSeqpacketPath);
      if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
        m_devdFd = fd;
        m_ioEvent = m_api->io_new(m_api, m_devdFd, PA_IO_EVENT_INPUT, onDevdIo, this);
      } else {
        (void)::close(fd);
      }
    }
#endif

    struct timeval tv{};
    (void)::pa_gettimeofday(&tv);
    (void)::pa_timeval_add(&tv, kDeviceWaitTimeoutUsec);
    m_timerEvent = m_api->time_new(m_api, &tv, onTimer, this);

    // Close the race window if /dev/dsp.* became accessible between checkDeviceAccessible() and connect(devd).
    if (defaultCheckDeviceAccessible(m_dspPath)) {
      m_readyDefer = m_api->defer_new(m_api, onReadyDefer, this);
    }
  }

  void DeviceReadinessWatcher::stop() noexcept {
    if (m_api != nullptr) {
      if (m_readyDefer != nullptr) {
        m_api->defer_free(m_readyDefer);
        m_readyDefer = nullptr;
      }
      if (m_timerEvent != nullptr) {
        m_api->time_free(m_timerEvent);
        m_timerEvent = nullptr;
      }
      if (m_ioEvent != nullptr) {
        m_api->io_free(m_ioEvent);
        m_ioEvent = nullptr;
      }
    }
    if (m_devdFd >= 0) {
      (void)::close(m_devdFd);
      m_devdFd = -1;
    }
    m_dspPath.clear();
    m_dspBasename.clear();
    m_onReady = nullptr;
    m_onTimeout = nullptr;
  }

  void DeviceReadinessWatcher::onDevdIo(
      pa_mainloop_api* /*api*/, pa_io_event* /*ev*/, int /*fd*/, pa_io_event_flags_t /*events*/, void* userdata
  ) {
    auto* self = static_cast<DeviceReadinessWatcher*>(userdata);
    if (self != nullptr) {
      self->handleDevdReadable();
    }
  }

  void DeviceReadinessWatcher::onTimer(
      pa_mainloop_api* /*api*/, pa_time_event* /*ev*/, const struct timeval* /*tv*/, void* userdata
  ) {
    auto* self = static_cast<DeviceReadinessWatcher*>(userdata);
    if (self != nullptr) {
      self->handleTimeout();
    }
  }

  void DeviceReadinessWatcher::onReadyDefer(pa_mainloop_api* /*api*/, pa_defer_event* /*ev*/, void* userdata) {
    auto* self = static_cast<DeviceReadinessWatcher*>(userdata);
    if (self != nullptr) {
      self->fireReady();
    }
  }

  void DeviceReadinessWatcher::fireReady() {
    auto cb = std::move(m_onReady);
    stop();
    if (cb) {
      cb();
    }
  }

  void DeviceReadinessWatcher::handleDevdReadable() {
    if (m_devdFd < 0) {
      return;
    }
    char buf[1024];
    for (;;) {
      const ssize_t n = ::recv(m_devdFd, buf, sizeof(buf) - 1U, 0);
      if (n <= 0) {
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
          if (m_api != nullptr && m_ioEvent != nullptr) {
            m_api->io_free(m_ioEvent);
            m_ioEvent = nullptr;
          }
          (void)::close(m_devdFd);
          m_devdFd = -1;
        }
        break;
      }
      buf[n] = '\0';
    }
    if (defaultCheckDeviceAccessible(m_dspPath)) {
      fireReady();
    }
  }

  void DeviceReadinessWatcher::handleTimeout() {
    auto cb = std::move(m_onTimeout);
    stop();
    if (cb) {
      cb();
    }
  }

} // namespace bsdbluez::audiod

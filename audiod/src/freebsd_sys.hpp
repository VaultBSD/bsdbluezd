/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <pulse/mainloop-api.h>

#include <functional>
#include <optional>
#include <string>

namespace bsdbluez::audiod {

  [[nodiscard]] bool defaultCheckDeviceAccessible(const std::string& path) noexcept;
  [[nodiscard]] std::optional<int> freebsdGetDefaultSoundUnit() noexcept;
  [[nodiscard]] bool freebsdSetDefaultSoundUnit(int unit) noexcept;

  class DeviceReadinessWatcher {
  public:
    explicit DeviceReadinessWatcher(pa_mainloop_api* api) noexcept;
    ~DeviceReadinessWatcher();

    DeviceReadinessWatcher(const DeviceReadinessWatcher&) = delete;
    DeviceReadinessWatcher& operator=(const DeviceReadinessWatcher&) = delete;

    void start(const std::string& dspPath, std::function<void()> onReady, std::function<void()> onTimeout);
    void stop() noexcept;

  private:
    static void onDevdIo(
        pa_mainloop_api* api, pa_io_event* ev, int fd, pa_io_event_flags_t events, void* userdata
    );
    static void onTimer(pa_mainloop_api* api, pa_time_event* ev, const struct timeval* tv, void* userdata);
    static void onReadyDefer(pa_mainloop_api* api, pa_defer_event* ev, void* userdata);

    void handleDevdReadable();
    void handleTimeout();
    void fireReady();

    pa_mainloop_api* m_api = nullptr;
    int m_devdFd = -1;
    pa_io_event* m_ioEvent = nullptr;
    pa_time_event* m_timerEvent = nullptr;
    pa_defer_event* m_readyDefer = nullptr;
    std::string m_dspPath;
    std::string m_dspBasename;
    std::function<void()> m_onReady;
    std::function<void()> m_onTimeout;
  };

} // namespace bsdbluez::audiod

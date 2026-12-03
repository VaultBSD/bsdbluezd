/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bsdbluezd {

  enum class DevdEventKind : std::uint8_t {
    Attach = 0,
    Detach,
  };

  struct DevdBtEvent {
    DevdEventKind kind = DevdEventKind::Attach;
    std::string deviceName;
  };

  [[nodiscard]] std::optional<DevdBtEvent> parseDevdLine(std::string_view line);

  class DevdMonitor {
  public:
    DevdMonitor() noexcept = default;
    ~DevdMonitor();

    DevdMonitor(const DevdMonitor&) = delete;
    DevdMonitor& operator=(const DevdMonitor&) = delete;
    DevdMonitor(DevdMonitor&&) = delete;
    DevdMonitor& operator=(DevdMonitor&&) = delete;

    [[nodiscard]] bool openSocket(const std::string& path);
    void closeSocket() noexcept;
    [[nodiscard]] int fd() const noexcept { return m_fd; }
    [[nodiscard]] std::optional<DevdBtEvent> readEvent();

  private:
    int m_fd = -1;
  };

} // namespace bsdbluezd

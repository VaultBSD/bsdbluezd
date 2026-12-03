/* SPDX-License-Identifier: BSD-3-Clause */
#include "platform/devd_monitor.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace bsdbluezd {

  namespace {

    [[nodiscard]] bool isUbtDeviceName(std::string_view name) noexcept {
      if (!name.starts_with("ubt") || name.size() < 4U) {
        return false;
      }
      for (std::size_t i = 3U; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') {
          return false;
        }
      }
      return true;
    }

  } // namespace

  std::optional<DevdBtEvent> parseDevdLine(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
      line.remove_suffix(1U);
    }
    if (line.empty()) {
      return std::nullopt;
    }

    // devd DEVICE attach/detach format: "+ubt0 at ... on uhub..." / "-ubt0 at ..."
    if (line.front() == '+' || line.front() == '-') {
      const DevdEventKind kind = (line.front() == '+') ? DevdEventKind::Attach : DevdEventKind::Detach;
      line.remove_prefix(1U);
      const std::size_t sp = line.find_first_of(" \t");
      const std::string_view dev = (sp == std::string_view::npos) ? line : line.substr(0U, sp);
      if (isUbtDeviceName(dev)) {
        return DevdBtEvent{.kind = kind, .deviceName = std::string(dev)};
      }
    }

    // devd NOTIFY format: "!system=USB subsystem=DEVICE type=ATTACH ugen=..." or "!system=DEVFS ... cdev=ubt0"
    if (line.starts_with('!')) {
      const bool hasBtSystem = (line.contains("system=DEVFS") || line.contains("system=USB"));
      if (hasBtSystem) {
        const std::size_t ubtPos = line.find("ubt");
        if (ubtPos != std::string_view::npos) {
          std::size_t endPos = ubtPos + 3U;
          while (endPos < line.size() && line[endPos] >= '0' && line[endPos] <= '9') {
            ++endPos;
          }
          const std::string_view dev = line.substr(ubtPos, endPos - ubtPos);
          if (isUbtDeviceName(dev)) {
            const bool isDetach = (line.contains("DETACH") || line.contains("DESTROY"));
            return DevdBtEvent{
                .kind = isDetach ? DevdEventKind::Detach : DevdEventKind::Attach,
                .deviceName = std::string(dev),
            };
          }
        }
      }
    }

    return std::nullopt;
  }

  DevdMonitor::~DevdMonitor() { closeSocket(); }

  bool DevdMonitor::openSocket(const std::string& path) {
    closeSocket();
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) {
      return false;
    }
    const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
      return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.data(), path.size());
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
      ::close(fd);
      return false;
    }
    m_fd = fd;
    return true;
  }

  void DevdMonitor::closeSocket() noexcept {
    if (m_fd >= 0) {
      ::close(m_fd);
      m_fd = -1;
    }
  }

  std::optional<DevdBtEvent> DevdMonitor::readEvent() {
    if (m_fd < 0) {
      return std::nullopt;
    }
    std::array<char, 2048> buf{};
    const ssize_t n = ::recv(m_fd, buf.data(), buf.size(), 0);
    if (n <= 0) {
      if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        closeSocket();
      }
      return std::nullopt;
    }
    return parseDevdLine(std::string_view(buf.data(), static_cast<std::size_t>(n)));
  }

} // namespace bsdbluezd

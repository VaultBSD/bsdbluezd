/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/config.hpp"

#include "bsdbluezd/types.hpp"

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <expected>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace bsdbluezd {

  namespace {

    constexpr std::size_t kMaxConfigBytes = std::size_t{64} * 1024U;
    constexpr std::size_t kMaxConfigLines = 1024U;
    constexpr std::uint32_t kMinPollMs = 100U;
    constexpr std::uint32_t kMaxPollMs = 60000U;

    [[nodiscard]] std::string_view trimSv(std::string_view sv) noexcept {
      while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1U);
      }
      while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1U);
      }
      return sv;
    }

    [[nodiscard]] std::optional<bool> parseBool(std::string_view text) noexcept {
      if (text == "true" || text == "1" || text == "yes" || text == "on") {
        return true;
      }
      if (text == "false" || text == "0" || text == "no" || text == "off") {
        return false;
      }
      return std::nullopt;
    }

    [[nodiscard]] std::optional<std::uint32_t>
    parseUint32(std::string_view text, std::uint32_t minV, std::uint32_t maxV) noexcept {
      if (text.empty()) {
        return std::nullopt;
      }
      std::uint32_t val = 0U;
      const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), val, 10);
      if (ec != std::errc{} || ptr != text.data() + text.size() || val < minV || val > maxV) {
        return std::nullopt;
      }
      return val;
    }

    [[nodiscard]] Result<std::string> readSecureConfigFile(const std::string& path) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
      if (fd < 0) {
        const int err = errno;
        return makeError(BluezError::Failed, "cannot open config '" + path + "': " + std::strerror(err), err);
      }
      struct FdGuard {
        int m_fd = -1;
        explicit FdGuard(int f) noexcept : m_fd(f) {}
        FdGuard(const FdGuard&) = delete;
        FdGuard& operator=(const FdGuard&) = delete;
        FdGuard(FdGuard&&) = delete;
        FdGuard& operator=(FdGuard&&) = delete;
        ~FdGuard() {
          if (m_fd >= 0) {
            ::close(m_fd);
          }
        }
      } const guard{fd};

      struct stat st{};
      if (::fstat(fd, &st) != 0) {
        const int err = errno;
        return makeError(BluezError::Failed, "cannot stat config '" + path + "': " + std::strerror(err), err);
      }
      if (!S_ISREG(st.st_mode)) {
        return makeError(BluezError::InvalidArguments, "config '" + path + "' is not a regular file", EINVAL);
      }
      const uid_t euid = ::geteuid();
      if (st.st_uid != 0U && st.st_uid != euid) {
        return makeError(BluezError::NotAuthorized, "config '" + path + "' has untrusted owner", EACCES);
      }
      if ((st.st_mode & 0022U) != 0U) {
        return makeError(BluezError::NotAuthorized, "config '" + path + "' must not be group/world writable", EPERM);
      }
      if (st.st_size < 0 || std::cmp_greater(st.st_size, kMaxConfigBytes)) {
        return makeError(BluezError::InvalidArguments, "config '" + path + "' exceeds 64 KiB cap", EFBIG);
      }

      std::string content;
      content.resize(static_cast<std::size_t>(st.st_size));
      std::size_t totalRead = 0U;
      while (totalRead < content.size()) {
        const ssize_t n = ::read(fd, content.data() + totalRead, content.size() - totalRead);
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          const int err = errno;
          return makeError(BluezError::Failed, "failed reading config '" + path + "': " + std::strerror(err), err);
        }
        if (n == 0) {
          break;
        }
        totalRead += static_cast<std::size_t>(n);
      }
      content.resize(totalRead);
      return content;
    }

    [[nodiscard]] Result<void> applyKv(std::string_view key, std::string_view val, DaemonConfig& cfg) {
      if (key == "bus") {
        if (val == "system") {
          cfg.bus = BusKind::System;
          return {};
        }
        if (val == "session") {
          cfg.bus = BusKind::Session;
          return {};
        }
        return makeError(BluezError::InvalidArguments, "invalid bus value: " + std::string(val), EINVAL);
      }
      if (key == "auth_mode") {
        const auto m = parseAuthMode(val);
        if (!m.has_value()) {
          return makeError(BluezError::InvalidArguments, "invalid auth_mode value: " + std::string(val), EINVAL);
        }
        cfg.authMode = *m;
        return {};
      }
      if (key == "state_dir") {
        if (val.empty() || !isValidUtf8Text(val, 256U)) {
          return makeError(BluezError::InvalidArguments, "invalid state_dir", EINVAL);
        }
        cfg.stateDir = std::string(val);
        return {};
      }
      if (key == "hcsecd_keys_path") {
        if (val.empty() || !isValidUtf8Text(val, 256U)) {
          return makeError(BluezError::InvalidArguments, "invalid hcsecd_keys_path", EINVAL);
        }
        cfg.hcsecdKeysPath = std::string(val);
        return {};
      }
      if (key == "hcsecd_conf_path") {
        if (val.empty() || !isValidUtf8Text(val, 256U)) {
          return makeError(BluezError::InvalidArguments, "invalid hcsecd_conf_path", EINVAL);
        }
        cfg.hcsecdConfPath = std::string(val);
        return {};
      }
      if (key == "adapter_prefix") {
        if (val.empty() || !isValidUtf8Text(val, 32U)) {
          return makeError(BluezError::InvalidArguments, "invalid adapter_prefix", EINVAL);
        }
        cfg.adapterPrefix = std::string(val);
        return {};
      }
      if (key == "poll_interval_ms") {
        const auto ms = parseUint32(val, kMinPollMs, kMaxPollMs);
        if (!ms.has_value()) {
          return makeError(BluezError::InvalidArguments, "poll_interval_ms must be 100..60000", EINVAL);
        }
        cfg.pollIntervalMs = *ms;
        return {};
      }
      if (key == "discoverable_timeout") {
        const auto t = parseUint32(val, 0U, 86400U);
        if (!t.has_value()) {
          return makeError(BluezError::InvalidArguments, "invalid discoverable_timeout", EINVAL);
        }
        cfg.discoverableTimeout = *t;
        return {};
      }
      if (key == "pairable_timeout") {
        const auto t = parseUint32(val, 0U, 86400U);
        if (!t.has_value()) {
          return makeError(BluezError::InvalidArguments, "invalid pairable_timeout", EINVAL);
        }
        cfg.pairableTimeout = *t;
        return {};
      }
      if (key == "devd") {
        const auto b = parseBool(val);
        if (!b.has_value()) {
          return makeError(BluezError::InvalidArguments, "invalid boolean for devd", EINVAL);
        }
        cfg.devdEnabled = *b;
        return {};
      }
      if (key == "devd_socket") {
        if (val.empty() || !isValidUtf8Text(val, 256U)) {
          return makeError(BluezError::InvalidArguments, "invalid devd_socket", EINVAL);
        }
        cfg.devdSocketPath = std::string(val);
        return {};
      }
      if (key == "sandbox") {
        const auto b = parseBool(val);
        if (!b.has_value()) {
          return makeError(BluezError::InvalidArguments, "invalid boolean for sandbox", EINVAL);
        }
        cfg.sandboxEnabled = *b;
        return {};
      }
      return makeError(BluezError::InvalidArguments, "unknown config key: " + std::string(key), EINVAL);
    }

  } // namespace

  Result<void> applyIniContent(std::string_view content, DaemonConfig& cfg) {
    if (content.size() > kMaxConfigBytes) {
      return makeError(BluezError::InvalidArguments, "config exceeds 64 KiB cap", EFBIG);
    }
    std::string section;
    std::size_t lineNum = 0U;
    std::size_t pos = 0U;
    while (pos < content.size()) {
      ++lineNum;
      if (lineNum > kMaxConfigLines) {
        return makeError(BluezError::InvalidArguments, "config exceeds 1024 lines", EINVAL);
      }
      const std::size_t nl = content.find('\n', pos);
      std::string_view line = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
      pos = (nl == std::string_view::npos) ? content.size() : nl + 1U;

      const std::size_t comment = line.find_first_of("#;");
      if (comment != std::string_view::npos) {
        line = line.substr(0U, comment);
      }
      line = trimSv(line);
      if (line.empty()) {
        continue;
      }
      if (line.front() == '[' && line.back() == ']') {
        section = std::string(trimSv(line.substr(1U, line.size() - 2U)));
        if (section != "daemon") {
          return makeError(BluezError::InvalidArguments, "unknown config section [" + section + "]", EINVAL);
        }
        continue;
      }
      if (!section.empty() && section != "daemon") {
        return makeError(BluezError::InvalidArguments, "invalid section", EINVAL);
      }
      const std::size_t eq = line.find('=');
      if (eq == std::string_view::npos) {
        return makeError(BluezError::InvalidArguments, "malformed line " + std::to_string(lineNum), EINVAL);
      }
      const std::string_view k = trimSv(line.substr(0U, eq));
      const std::string_view v = trimSv(line.substr(eq + 1U));
      if (k.empty()) {
        return makeError(BluezError::InvalidArguments, "empty key on line " + std::to_string(lineNum), EINVAL);
      }
      if (auto r = applyKv(k, v, cfg); !r.has_value()) {
        return r;
      }
    }
    return {};
  }

  Result<DaemonConfig>
  loadConfig(int argc, const char* const* argv, std::optional<std::string_view> defaultConfigOverride) {
    DaemonConfig cfg{};
    cfg.configPath = defaultConfigOverride.has_value() ? std::string(*defaultConfigOverride)
                                                       : std::string(BSDBLUEZD_DEFAULT_CONFIG_FILE);

    // Pre-scan for -c/--config so CLI overrides apply cleanly after loading INI.
    std::vector<std::string_view> args;
    if (argc > 0 && argv != nullptr) {
      args.reserve(static_cast<std::size_t>(argc));
      for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr) {
          args.emplace_back(argv[i]);
        }
      }
    }

    for (std::size_t i = 0U; i < args.size(); ++i) {
      const std::string_view a = args[i];
      if ((a == "-c" || a == "--config") && i + 1U < args.size()) {
        cfg.configPath = std::string(args[i + 1U]);
        cfg.hasExplicitConfig = true;
        ++i;
      } else if (a.starts_with("--config=")) {
        cfg.configPath = std::string(a.substr(9U));
        cfg.hasExplicitConfig = true;
      }
    }

    if (cfg.hasExplicitConfig || (!cfg.configPath.empty() && ::access(cfg.configPath.c_str(), F_OK) == 0)) {
      auto fileContent = readSecureConfigFile(cfg.configPath);
      if (!fileContent.has_value()) {
        return std::unexpected(fileContent.error());
      }
      if (auto r = applyIniContent(*fileContent, cfg); !r.has_value()) {
        return std::unexpected(r.error());
      }
    }

    auto needValue = [&](std::size_t& idx, std::string_view opt,
                         std::string_view inlineVal) -> Result<std::string_view> {
      if (!inlineVal.empty()) {
        return inlineVal;
      }
      if (idx + 1U >= args.size()) {
        return makeError(BluezError::InvalidArguments, "missing argument for " + std::string(opt), EINVAL);
      }
      ++idx;
      return args[idx];
    };

    for (std::size_t i = 0U; i < args.size(); ++i) {
      const std::string_view a = args[i];
      if (a == "-h" || a == "--help") {
        cfg.showHelp = true;
      } else if (a == "-V" || a == "--version") {
        cfg.showVersion = true;
      } else if (a == "-f" || a == "--foreground") {
        cfg.foreground = true;
      } else if (a == "-v" || a == "--verbose") {
        cfg.verbose = true;
      } else if (a == "--no-devd") {
        cfg.devdEnabled = false;
      } else if (a == "--no-sandbox") {
        cfg.sandboxEnabled = false;
      } else if (a == "-c" || a == "--config" || a.starts_with("--config=")) {
        if ((a == "-c" || a == "--config") && i + 1U < args.size()) {
          ++i;
        } else if (a == "-c" || a == "--config") {
          return makeError(BluezError::InvalidArguments, "missing argument for " + std::string(a), EINVAL);
        }
      } else if (a == "-s" || a == "--state-dir" || a.starts_with("--state-dir=")) {
        auto v = needValue(i, a, a.starts_with("--state-dir=") ? a.substr(12U) : std::string_view{});
        if (!v.has_value()) {
          return std::unexpected(v.error());
        }
        if (auto r = applyKv("state_dir", *v, cfg); !r.has_value()) {
          return std::unexpected(r.error());
        }
      } else if (a == "--bus" || a.starts_with("--bus=")) {
        auto v = needValue(i, a, a.starts_with("--bus=") ? a.substr(6U) : std::string_view{});
        if (!v.has_value()) {
          return std::unexpected(v.error());
        }
        if (auto r = applyKv("bus", *v, cfg); !r.has_value()) {
          return std::unexpected(r.error());
        }
      } else if (a == "--auth" || a.starts_with("--auth=")) {
        auto v = needValue(i, a, a.starts_with("--auth=") ? a.substr(7U) : std::string_view{});
        if (!v.has_value()) {
          return std::unexpected(v.error());
        }
        if (auto r = applyKv("auth_mode", *v, cfg); !r.has_value()) {
          return std::unexpected(r.error());
        }
      } else if (a == "--poll-interval" || a.starts_with("--poll-interval=")) {
        auto v = needValue(i, a, a.starts_with("--poll-interval=") ? a.substr(16U) : std::string_view{});
        if (!v.has_value()) {
          return std::unexpected(v.error());
        }
        if (auto r = applyKv("poll_interval_ms", *v, cfg); !r.has_value()) {
          return std::unexpected(r.error());
        }
      } else if (a == "--devd-socket" || a.starts_with("--devd-socket=")) {
        auto v = needValue(i, a, a.starts_with("--devd-socket=") ? a.substr(14U) : std::string_view{});
        if (!v.has_value()) {
          return std::unexpected(v.error());
        }
        if (auto r = applyKv("devd_socket", *v, cfg); !r.has_value()) {
          return std::unexpected(r.error());
        }
      } else {
        return makeError(BluezError::InvalidArguments, "unknown option: " + std::string(a), EINVAL);
      }
    }

    if (cfg.bus == BusKind::System && cfg.authMode == AuthMode::None) {
      return makeError(BluezError::NotAuthorized, "--auth=none is forbidden when attached to --bus=system", EACCES);
    }

    return cfg;
  }

  std::string_view usageText() noexcept {
    return "Usage: bsdbluezd [OPTIONS]\n"
           "  -c, --config <path>          Path to INI config file\n"
           "  -s, --state-dir <path>       Persistent state directory\n"
           "      --bus <system|session>   D-Bus bus to attach to (default: system)\n"
           "      --auth <polkit|wheel|root|none> Caller auth mode (default: polkit)\n"
           "      --poll-interval <ms>     Poll/sweep interval 100..60000 ms\n"
           "      --devd-socket <path>     Override devd SEQPACKET socket path\n"
           "      --no-devd                Disable devd(8) hotplug listener\n"
           "      --no-sandbox             Disable Capsicum/libcasper sandbox\n"
           "  -f, --foreground             Stay in foreground\n"
           "  -v, --verbose                Enable diagnostic logging\n"
           "  -V, --version                Show version\n"
           "  -h, --help                   Show help\n";
  }

} // namespace bsdbluezd

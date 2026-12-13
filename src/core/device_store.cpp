/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/device_store.hpp"

#include "bsdbluezd/hcsecd_keys.hpp"
#include "bsdbluezd/types.hpp"

#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <dirent.h>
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

    constexpr std::size_t kMaxStateFileBytes = std::size_t{64} * 1024U;

    struct FdCloseGuard {
      int m_fd = -1;
      explicit FdCloseGuard(int f) noexcept : m_fd(f) {}
      FdCloseGuard(const FdCloseGuard&) = delete;
      FdCloseGuard& operator=(const FdCloseGuard&) = delete;
      FdCloseGuard(FdCloseGuard&&) = delete;
      FdCloseGuard& operator=(FdCloseGuard&&) = delete;
      ~FdCloseGuard() {
        if (m_fd >= 0) {
          ::close(m_fd);
        }
      }
    };

    [[nodiscard]] std::string formatBytesHex(std::span<const std::uint8_t> bytes) {
      static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
      std::string out;
      out.reserve(bytes.size() * 2U);
      for (const std::uint8_t b : bytes) {
        out.push_back(kHex[(static_cast<unsigned>(b) >> 4U) & 0x0FU]);
        out.push_back(kHex[static_cast<unsigned>(b) & 0x0FU]);
      }
      return out;
    }

    [[nodiscard]] bool parseVarBytesHex(std::string_view hex, std::vector<std::uint8_t>& out, std::size_t maxBytes) {
      if (hex.empty() || (hex.size() % 2U) != 0U || (hex.size() / 2U) > maxBytes) {
        return false;
      }
      auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') {
          return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
          return 10 + (c - 'a');
        }
        if (c >= 'A' && c <= 'F') {
          return 10 + (c - 'A');
        }
        return -1;
      };
      std::vector<std::uint8_t> parsed;
      parsed.reserve(hex.size() / 2U);
      for (std::size_t i = 0U; i < hex.size(); i += 2U) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1U]);
        if (hi < 0 || lo < 0) {
          return false;
        }
        parsed.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo)));
      }
      out = std::move(parsed);
      return true;
    }

    [[nodiscard]] std::string formatKeyHex(std::span<const std::uint8_t, 16> key) { return formatBytesHex(key); }

    [[nodiscard]] bool parseKeyHex(std::string_view hex, std::array<std::uint8_t, 16>& out) noexcept {
      if (hex.size() != 32U) {
        return false;
      }
      auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') {
          return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
          return 10 + (c - 'a');
        }
        if (c >= 'A' && c <= 'F') {
          return 10 + (c - 'A');
        }
        return -1;
      };
      for (std::size_t i = 0U; i < 16U; ++i) {
        const int hi = nib(hex[i * 2U]);
        const int lo = nib(hex[(i * 2U) + 1U]);
        if (hi < 0 || lo < 0) {
          return false;
        }
        out[i] = static_cast<std::uint8_t>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo));
      }
      return true;
    }

    [[nodiscard]] std::string adapterKeyDir(const BdAddr& addr) { return addr.toString(); }

    [[nodiscard]] std::string sanitizeSingleLine(std::string_view s) {
      std::string out;
      out.reserve(s.size());
      for (const char ch : s) {
        if (ch != '\n' && ch != '\r') {
          out.push_back(ch);
        }
      }
      return out;
    }

    [[nodiscard]] std::string serializeDevice(const DeviceState& d) {
      std::string out;
      out += "address=" + d.address.toString() + "\n";
      out += "address_type=" + std::string(addressTypeToString(d.addressType)) + "\n";
      out += "name=" + sanitizeSingleLine(d.name) + "\n";
      out += "alias=" + sanitizeSingleLine(d.alias) + "\n";
      out += "icon=" + sanitizeSingleLine(d.icon) + "\n";
      out += "class=" + std::to_string(d.deviceClass) + "\n";
      out += "appearance=" + std::to_string(d.appearance) + "\n";
      out += "paired=" + std::string(d.paired ? "1" : "0") + "\n";
      out += "bonded=" + std::string(d.bonded ? "1" : "0") + "\n";
      out += "trusted=" + std::string(d.trusted ? "1" : "0") + "\n";
      out += "blocked=" + std::string(d.blocked ? "1" : "0") + "\n";
      out += "wake_allowed=" + std::string(d.wakeAllowed ? "1" : "0") + "\n";
      out += "legacy_pairing=" + std::string(d.legacyPairing ? "1" : "0") + "\n";
      out += "transport=" + std::string(deviceTransportToString(d.transport)) + "\n";
      if (d.vendorId != 0U) {
        out += "vendor_id_source=" + std::to_string(d.vendorIdSource) + "\n";
        out += "vendor_id=" + std::to_string(d.vendorId) + "\n";
        out += "product_id=" + std::to_string(d.productId) + "\n";
        out += "product_version=" + std::to_string(d.productVersion) + "\n";
      }
      if (d.hidControlPsm != 0x0011U) {
        out += "hid_control_psm=" + std::to_string(d.hidControlPsm) + "\n";
      }
      if (d.hidInterruptPsm != 0x0013U) {
        out += "hid_interrupt_psm=" + std::to_string(d.hidInterruptPsm) + "\n";
      }
      if (d.hidBootDevice) {
        out += "hid_boot_device=1\n";
      }
      if (!d.hidReportMap.empty()) {
        out += "hid_report_map=" + formatBytesHex(d.hidReportMap) + "\n";
      }
      for (const auto& u : d.uuids) {
        out += "uuid=" + u + "\n";
      }
      if (d.hasLinkKey) {
        out += "link_key=" + formatKeyHex(d.linkKey) + "\n";
        out += "link_key_type=" + std::to_string(d.linkKeyType) + "\n";
      }
      if (d.hasLtk) {
        out += "ltk=" + formatKeyHex(d.ltk) + "\n";
        out += "ltk_ediv=" + std::to_string(d.ltkEdiv) + "\n";
        out += "ltk_rand=" + std::to_string(d.ltkRand) + "\n";
        out += "ltk_authenticated=" + std::string(d.ltkAuthenticated ? "1" : "0") + "\n";
        out += "ltk_key_size=" + std::to_string(d.ltkKeySize) + "\n";
      }
      if (d.hasIrk) {
        out += "irk=" + formatKeyHex(d.irk) + "\n";
      }
      if (d.audio.hasProfileOverride || d.audio.activeProfile != AudioProfile::Off) {
        out += "audio_profile=" + std::string(audioProfileToString(d.audio.activeProfile)) + "\n";
      }
      if (d.audio.present()
          || d.audio.hasProfileOverride
          || d.audio.preferredA2dpCodec != AudioCodec::Aac
          || d.audio.preferredHfpCodec != AudioCodec::Msbc
          || d.audio.quality != AudioQuality::High) {
        out += "a2dp_codec=" + std::string(audioCodecToString(d.audio.preferredA2dpCodec)) + "\n";
        out += "hfp_codec=" + std::string(audioCodecToString(d.audio.preferredHfpCodec)) + "\n";
        out += "audio_quality=" + std::string(audioQualityToString(d.audio.quality)) + "\n";
      }
      return out;
    }

    [[nodiscard]] std::optional<DeviceState> deserializeDevice(std::string_view adapterPath, std::string_view text) {
      DeviceState d{};
      d.adapterPath = std::string(adapterPath);
      std::size_t pos = 0U;
      while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1U;
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
          continue;
        }
        const std::string_view k = line.substr(0U, eq);
        const std::string_view v = line.substr(eq + 1U);
        if (k == "address") {
          if (const auto addr = BdAddr::parse(v)) {
            d.address = *addr;
          }
        } else if (k == "address_type") {
          d.addressType = (v == "random") ? AddressType::Random : AddressType::Public;
        } else if (k == "name") {
          if (isValidUtf8Text(v, 248U)) {
            d.name = std::string(v);
          }
        } else if (k == "alias") {
          if (isValidUtf8Text(v, 248U)) {
            d.alias = std::string(v);
          }
        } else if (k == "icon") {
          d.icon = std::string(v);
        } else if (k == "class") {
          std::uint32_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.deviceClass = tmp;
          }
        } else if (k == "appearance") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.appearance = tmp;
          }
        } else if (k == "paired") {
          d.paired = (v == "1");
        } else if (k == "bonded") {
          d.bonded = (v == "1");
        } else if (k == "trusted") {
          d.trusted = (v == "1");
        } else if (k == "blocked") {
          d.blocked = (v == "1");
        } else if (k == "wake_allowed") {
          d.wakeAllowed = (v == "1");
        } else if (k == "legacy_pairing") {
          d.legacyPairing = (v == "1");
        } else if (k == "uuid") {
          if (const auto nu = normalizeUuid(v)) {
            d.uuids.push_back(*nu);
          }
        } else if (k == "link_key") {
          d.hasLinkKey = parseKeyHex(v, d.linkKey);
        } else if (k == "link_key_type") {
          std::uint8_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.linkKeyType = tmp;
          }
        } else if (k == "audio_profile") {
          if (const auto p = parseAudioProfile(v)) {
            d.audio.activeProfile = *p;
            d.audio.hasProfileOverride = true;
          }
        } else if (k == "a2dp_codec") {
          if (const auto c = parseAudioCodec(v); c == AudioCodec::Aac || c == AudioCodec::Sbc) {
            d.audio.preferredA2dpCodec = *c;
          }
        } else if (k == "hfp_codec") {
          if (const auto c = parseAudioCodec(v); c == AudioCodec::Msbc || c == AudioCodec::Cvsd) {
            d.audio.preferredHfpCodec = *c;
          }
        } else if (k == "audio_quality") {
          if (const auto q = parseAudioQuality(v)) {
            d.audio.quality = *q;
          }
        } else if (k == "transport") {
          if (const auto tr = parseDeviceTransport(v)) {
            d.transport = *tr;
          }
        } else if (k == "vendor_id_source") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.vendorIdSource = tmp;
          }
        } else if (k == "vendor_id") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.vendorId = tmp;
          }
        } else if (k == "product_id") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.productId = tmp;
          }
        } else if (k == "product_version") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.productVersion = tmp;
          }
        } else if (k == "hid_control_psm") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{} && tmp != 0U) {
            d.hidControlPsm = tmp;
          }
        } else if (k == "hid_interrupt_psm") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{} && tmp != 0U) {
            d.hidInterruptPsm = tmp;
          }
        } else if (k == "hid_boot_device") {
          d.hidBootDevice = (v == "1");
        } else if (k == "hid_report_map") {
          (void)parseVarBytesHex(v, d.hidReportMap, 4096U);
        } else if (k == "ltk") {
          d.hasLtk = parseKeyHex(v, d.ltk);
        } else if (k == "ltk_ediv") {
          std::uint16_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.ltkEdiv = tmp;
          }
        } else if (k == "ltk_rand") {
          std::uint64_t tmp = 0U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{}) {
            d.ltkRand = tmp;
          }
        } else if (k == "ltk_authenticated") {
          d.ltkAuthenticated = (v == "1");
        } else if (k == "ltk_key_size") {
          std::uint8_t tmp = 16U;
          if (std::from_chars(v.data(), v.data() + v.size(), tmp).ec == std::errc{} && tmp >= 7U && tmp <= 16U) {
            d.ltkKeySize = tmp;
          }
        } else if (k == "irk") {
          d.hasIrk = parseKeyHex(v, d.irk);
        }
      }
      if (d.address.isZero()) {
        return std::nullopt;
      }
      d.path = deviceObjectPath(adapterPath, d.address);
      if (d.alias.empty()) {
        d.alias = d.name.empty() ? d.address.toString() : d.name;
      }
      bool hasA2dp = false;
      bool hasHfp = false;
      for (const auto& u : d.uuids) {
        hasA2dp = hasA2dp || isA2dpAudioUuid(u);
        hasHfp = hasHfp || isHfpAudioUuid(u);
      }
      if (hasA2dp) {
        d.audio.availableProfiles.emplace_back("a2dp_sink");
      }
      if (hasHfp) {
        d.audio.availableProfiles.emplace_back("hfp_hf");
      }
      if (hasA2dp || hasHfp) {
        d.audio.availableProfiles.emplace_back("off");
        if (!d.audio.hasProfileOverride) {
          d.audio.activeProfile = hasA2dp ? AudioProfile::A2dpSink : AudioProfile::HfpHf;
        }
      }
      return d;
    }

    [[nodiscard]] std::string readPlainFileIfPresent(const std::string& path) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
      if (fd < 0) {
        return {};
      }
      FdCloseGuard const guard{fd};
      struct stat st{};
      if (::fstat(fd, &st) != 0
          || !S_ISREG(st.st_mode)
          || st.st_size < 0
          || std::cmp_greater(st.st_size, kMaxStateFileBytes)) {
        return {};
      }
      std::string out(static_cast<std::size_t>(st.st_size), '\0');
      std::size_t done = 0U;
      while (done < out.size()) {
        const ssize_t n = ::read(fd, out.data() + done, out.size() - done);
        if (n <= 0) {
          break;
        }
        done += static_cast<std::size_t>(n);
      }
      out.resize(done);
      return out;
    }

  } // namespace

  Result<void> MemoryDeviceStore::saveAdapter(const AdapterState& adapter) {
    m_adapterAliases[adapterKeyDir(adapter.address)] = adapter.alias;
    return {};
  }

  Result<std::optional<std::string>> MemoryDeviceStore::loadAdapterAlias(const BdAddr& adapterAddr) {
    const auto it = m_adapterAliases.find(adapterKeyDir(adapterAddr));
    if (it == m_adapterAliases.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  Result<void> MemoryDeviceStore::saveDevice(const BdAddr& adapterAddr, const DeviceState& device) {
    m_devicesByAdapter[adapterKeyDir(adapterAddr)][device.address.toString()] = device;
    return {};
  }

  Result<void> MemoryDeviceStore::removeDevice(const BdAddr& adapterAddr, const BdAddr& deviceAddr) {
    if (const auto it = m_devicesByAdapter.find(adapterKeyDir(adapterAddr)); it != m_devicesByAdapter.end()) {
      it->second.erase(deviceAddr.toString());
    }
    return {};
  }

  Result<std::vector<DeviceState>>
  MemoryDeviceStore::loadDevices(std::string_view adapterPath, const BdAddr& adapterAddr) {
    std::vector<DeviceState> out;
    const auto it = m_devicesByAdapter.find(adapterKeyDir(adapterAddr));
    if (it == m_devicesByAdapter.end()) {
      return out;
    }
    for (const auto& [addr, dev] : it->second) {
      DeviceState copy = dev;
      copy.adapterPath = std::string(adapterPath);
      copy.path = deviceObjectPath(adapterPath, copy.address);
      copy.connected = false;
      copy.aclHandle = 0;
      copy.battery = BatteryState{};
      copy.audio.dspDevice.clear();
      copy.audio.sampleRate = 0U;
      copy.audio.channels = 0U;
      out.push_back(std::move(copy));
    }
    return out;
  }

  std::vector<HcsecdKeyEntry> MemoryDeviceStore::loadLegacyKeys() { return m_legacyKeys; }

  void MemoryDeviceStore::setLegacyKeys(std::vector<HcsecdKeyEntry> entries) { m_legacyKeys = std::move(entries); }

  FileDeviceStore::FileDeviceStore(std::string stateDir, std::string hcsecdKeysPath, std::string hcsecdConfPath)
      : m_stateDir(std::move(stateDir)), m_hcsecdKeysPath(std::move(hcsecdKeysPath)),
        m_hcsecdConfPath(std::move(hcsecdConfPath)) {}

  FileDeviceStore::~FileDeviceStore() {
    if (m_rootFd >= 0) {
      ::close(m_rootFd);
      m_rootFd = -1;
    }
  }

  Result<void> FileDeviceStore::openStateRoot() {
    if (m_rootFd >= 0) {
      return {};
    }
    if (::mkdir(m_stateDir.c_str(), 0700) != 0 && errno != EEXIST) {
      const int err = errno;
      return makeError(BluezError::Failed, "mkdir('" + m_stateDir + "') failed: " + std::strerror(err), err);
    }
    const int fd = ::open(m_stateDir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      const int err = errno;
      return makeError(BluezError::Failed, std::string("open state root failed: ") + std::strerror(err), err);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
      ::close(fd);
      return makeError(BluezError::Failed, "state root is not a directory", ENOTDIR);
    }
    const uid_t euid = ::geteuid();
    if (st.st_uid != 0U && st.st_uid != euid) {
      ::close(fd);
      return makeError(BluezError::NotAuthorized, "state root has untrusted owner", EACCES);
    }
    if ((st.st_mode & 0022U) != 0U) {
      (void)::fchmod(fd, 0700);
    }
    m_rootFd = fd;
    return {};
  }

  Result<int> FileDeviceStore::ensureSubdir(const std::string& name) {
    if (auto r = openStateRoot(); !r.has_value()) {
      return std::unexpected(r.error());
    }
    if (::mkdirat(m_rootFd, name.c_str(), 0700) != 0 && errno != EEXIST) {
      const int err = errno;
      return makeError(BluezError::Failed, "mkdirat('" + name + "') failed: " + std::strerror(err), err);
    }
    const int fd = ::openat(m_rootFd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      const int err = errno;
      return makeError(BluezError::Failed, "openat dir('" + name + "') failed: " + std::strerror(err), err);
    }
    return fd;
  }

  Result<void> FileDeviceStore::writeAtomicFile(int dirFd, const std::string& name, std::string_view content) {
    const std::string tmpName = "." + name + ".tmp";
    const int fd = ::openat(dirFd, tmpName.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
      const int err = errno;
      return makeError(BluezError::Failed, "openat write('" + name + "') failed: " + std::strerror(err), err);
    }
    FdCloseGuard guard{fd};
    (void)::fchmod(fd, 0600);
    std::size_t off = 0U;
    while (off < content.size()) {
      const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        const int err = errno;
        (void)::unlinkat(dirFd, tmpName.c_str(), 0);
        return makeError(BluezError::Failed, "write('" + name + "') failed: " + std::strerror(err), err);
      }
      off += static_cast<std::size_t>(n);
    }
    if (::renameat(dirFd, tmpName.c_str(), dirFd, name.c_str()) != 0) {
      const int err = errno;
      (void)::unlinkat(dirFd, tmpName.c_str(), 0);
      return makeError(BluezError::Failed, std::string("renameat('") + name + "') failed: " + std::strerror(err), err);
    }
    return {};
  }

  Result<std::string> FileDeviceStore::readRegularFileAt(int dirFd, const std::string& name) {
    const int fd = ::openat(dirFd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      const int err = errno;
      return makeError(BluezError::DoesNotExist, "cannot open '" + name + "'", err);
    }
    FdCloseGuard guard{fd};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
      return makeError(BluezError::InvalidArguments, "'" + name + "' is not a regular file", EINVAL);
    }
    if (st.st_size < 0 || std::cmp_greater(st.st_size, kMaxStateFileBytes)) {
      return makeError(BluezError::InvalidArguments, "'" + name + "' exceeds max size", EFBIG);
    }
    std::string out(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t done = 0U;
    while (done < out.size()) {
      const ssize_t n = ::read(fd, out.data() + done, out.size() - done);
      if (n <= 0) {
        break;
      }
      done += static_cast<std::size_t>(n);
    }
    out.resize(done);
    return out;
  }

  Result<void> FileDeviceStore::saveAdapter(const AdapterState& adapter) {
    auto adir = ensureSubdir(adapterKeyDir(adapter.address));
    if (!adir.has_value()) {
      return std::unexpected(adir.error());
    }
    FdCloseGuard guard{*adir};
    const std::string body = "alias=" + sanitizeSingleLine(adapter.alias) + "\n";
    return writeAtomicFile(*adir, "adapter.conf", body);
  }

  Result<std::optional<std::string>> FileDeviceStore::loadAdapterAlias(const BdAddr& adapterAddr) {
    if (auto r = openStateRoot(); !r.has_value()) {
      return std::unexpected(r.error());
    }
    const int adir =
        ::openat(m_rootFd, adapterKeyDir(adapterAddr).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (adir < 0) {
      return std::nullopt;
    }
    FdCloseGuard guard{adir};
    auto content = readRegularFileAt(adir, "adapter.conf");
    if (!content.has_value()) {
      return std::nullopt;
    }
    constexpr std::string_view prefix = "alias=";
    if (const std::size_t p = content->find(prefix); p != std::string::npos) {
      std::string_view rest = std::string_view(*content).substr(p + prefix.size());
      if (const std::size_t nl = rest.find('\n'); nl != std::string_view::npos) {
        rest = rest.substr(0U, nl);
      }
      if (!rest.empty() && isValidUtf8Text(rest, 248U)) {
        return std::string(rest);
      }
    }
    return std::nullopt;
  }

  Result<void> FileDeviceStore::saveDevice(const BdAddr& adapterAddr, const DeviceState& device) {
    auto adir = ensureSubdir(adapterKeyDir(adapterAddr));
    if (!adir.has_value()) {
      return std::unexpected(adir.error());
    }
    FdCloseGuard guard{*adir};
    return writeAtomicFile(*adir, device.address.toString() + ".dev", serializeDevice(device));
  }

  Result<void> FileDeviceStore::removeDevice(const BdAddr& adapterAddr, const BdAddr& deviceAddr) {
    if (auto r = openStateRoot(); !r.has_value()) {
      return r;
    }
    const int adir =
        ::openat(m_rootFd, adapterKeyDir(adapterAddr).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (adir < 0) {
      return {};
    }
    FdCloseGuard guard{adir};
    const std::string fname = deviceAddr.toString() + ".dev";
    (void)::unlinkat(adir, fname.c_str(), 0);
    return {};
  }

  Result<std::vector<DeviceState>>
  FileDeviceStore::loadDevices(std::string_view adapterPath, const BdAddr& adapterAddr) {
    std::vector<DeviceState> out;
    if (auto r = openStateRoot(); !r.has_value()) {
      return std::unexpected(r.error());
    }
    const int adir =
        ::openat(m_rootFd, adapterKeyDir(adapterAddr).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (adir < 0) {
      return out;
    }
    DIR* dp = ::fdopendir(adir);
    if (dp == nullptr) {
      ::close(adir);
      return out;
    }
    struct DirCloseGuard {
      DIR* m_dir = nullptr;
      explicit DirCloseGuard(DIR* d) noexcept : m_dir(d) {}
      DirCloseGuard(const DirCloseGuard&) = delete;
      DirCloseGuard& operator=(const DirCloseGuard&) = delete;
      DirCloseGuard(DirCloseGuard&&) = delete;
      DirCloseGuard& operator=(DirCloseGuard&&) = delete;
      ~DirCloseGuard() {
        if (m_dir != nullptr) {
          ::closedir(m_dir);
        }
      }
    } const dguard{dp};

    while (const struct dirent* ent = ::readdir(dp)) {
      const std::string_view fname(ent->d_name);
      if (!fname.ends_with(".dev") || fname.starts_with('.')) {
        continue;
      }
      auto content = readRegularFileAt(adir, std::string(fname));
      if (!content.has_value()) {
        continue;
      }
      if (auto dev = deserializeDevice(adapterPath, *content)) {
        out.push_back(std::move(*dev));
      }
    }
    return out;
  }

  std::vector<HcsecdKeyEntry> FileDeviceStore::loadLegacyKeys() {
    auto keys = parseHcsecdKeysText(readPlainFileIfPresent(m_hcsecdKeysPath));
    auto conf = parseHcsecdConfigText(readPlainFileIfPresent(m_hcsecdConfPath));
    static constexpr std::array<std::uint8_t, 16> kStockSampleKey{
        0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU,
    };
    auto isStockSampleDummy = [](const HcsecdKeyEntry& entry) {
      const std::string addrStr = entry.address.toString();
      if (addrStr == "00:01:02:03:04:05") {
        return !entry.hasKey && entry.name == "Dummy";
      }
      if (addrStr == "00:11:22:33:44:55") {
        const bool isSampleName = entry.name.empty() || entry.name == "Dummy";
        const bool isSampleKey = !entry.hasKey || (entry.key == kStockSampleKey);
        return isSampleName && isSampleKey;
      }
      return false;
    };
    for (const auto& c : conf) {
      if (isStockSampleDummy(c)) {
        continue;
      }
      bool merged = false;
      for (auto& k : keys) {
        if (k.address == c.address) {
          if (k.name.empty()) {
            k.name = c.name;
          }
          if (!k.hasPin && c.hasPin) {
            k.hasPin = true;
            k.pin = c.pin;
          }
          merged = true;
          break;
        }
      }
      if (!merged) {
        keys.push_back(c);
      }
    }
    std::erase_if(keys, isStockSampleDummy);
    return keys;
  }

} // namespace bsdbluezd

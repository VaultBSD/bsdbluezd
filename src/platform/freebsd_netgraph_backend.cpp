/* SPDX-License-Identifier: BSD-3-Clause */
#include "platform/freebsd_netgraph_backend.hpp"

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <expected>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
#define L2CAP_SOCKET_CHECKED
#include <bluetooth.h>
#include <sdp.h>
#endif

namespace bsdbluezd {

  namespace {

    [[nodiscard]] std::string netgraphToHciId(std::string_view ngName, std::string_view prefix) {
      // Map e.g. "ubt0hci" -> "hci0"
      if (ngName.starts_with(prefix) && ngName.ends_with("hci")) {
        const std::size_t idxStart = prefix.size();
        const std::size_t idxLen = ngName.size() - idxStart - 3U;
        if (idxLen > 0U) {
          return "hci" + std::string(ngName.substr(idxStart, idxLen));
        }
      }
      if (ngName.starts_with("hci")) {
        return std::string(ngName);
      }
      return "hci0";
    }

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    struct EnumCtx {
      std::string_view prefix;
      std::vector<AdapterInfo>* out = nullptr;
    };

    int onEnumDev(int /*unused*/, struct bt_devinfo const* di, void* arg) {
      auto* ctx = static_cast<EnumCtx*>(arg);
      if (ctx == nullptr || ctx->out == nullptr || di == nullptr) {
        return 0;
      }
      const std::string_view ngName(di->devname);
      if (!ngName.starts_with(ctx->prefix)) {
        return 0;
      }

      AdapterInfo info{};
      info.id = netgraphToHciId(ngName, ctx->prefix);
      info.netgraphNode = std::string(ngName);
      const std::array<std::uint8_t, 6> le = {di->bdaddr.b[0], di->bdaddr.b[1], di->bdaddr.b[2],
                                              di->bdaddr.b[3], di->bdaddr.b[4], di->bdaddr.b[5]};
      info.address = BdAddr::fromLittleEndian(le);
      info.name = std::string(ngName);
      info.powered = true;
      info.discoverable = false;
      info.pairable = true;

      const int s = ::bt_devopen(di->devname);
      if (s >= 0) {
        std::array<std::uint8_t, 260> nameRp{};
        struct bt_devreq req{};
        req.opcode = hci::kOpReadLocalName;
        req.rparam = nameRp.data();
        req.rlen = nameRp.size();
        if (::bt_devreq(s, &req, 2) == 0 && nameRp[0] == 0U) {
          const char* rawName = reinterpret_cast<const char*>(nameRp.data() + 1);
          const std::size_t nlen = ::strnlen(rawName, 248U);
          if (isValidUtf8Text(std::string_view(rawName, nlen), 248U) && nlen > 0U) {
            info.name = std::string(rawName, nlen);
          }
        }

        std::array<std::uint8_t, 8> codRp{};
        req = {};
        req.opcode = hci::kOpReadClassOfDevice;
        req.rparam = codRp.data();
        req.rlen = codRp.size();
        if (::bt_devreq(s, &req, 2) == 0 && codRp[0] == 0U) {
          info.deviceClass = static_cast<std::uint32_t>(codRp[1])
              | (static_cast<std::uint32_t>(codRp[2]) << 8U)
              | (static_cast<std::uint32_t>(codRp[3]) << 16U);
        }

        std::array<std::uint8_t, 4> scanRp{};
        req = {};
        req.opcode = hci::kOpReadScanEnable;
        req.rparam = scanRp.data();
        req.rlen = scanRp.size();
        if (::bt_devreq(s, &req, 2) == 0 && scanRp[0] == 0U) {
          const std::uint8_t se = scanRp[1];
          info.discoverable = (se & 0x01U) != 0U;
          info.pairable = (se & 0x02U) != 0U;
        }
        ::bt_devclose(s);
      }

      ctx->out->push_back(std::move(info));
      return 0;
    }

    class RealFreeBsdBtSyscalls final : public IFreeBsdBtSyscalls {
    public:
      Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view prefix) override {
        std::vector<AdapterInfo> out;
        EnumCtx ctx{.prefix = prefix, .out = &out};
        if (::bt_devenum(onEnumDev, &ctx) < 0) {
          const int err = errno;
          return makeError(BluezError::Failed, "bt_devenum failed: " + std::string(std::strerror(err)), err);
        }
        return out;
      }

      Result<int> openHciSocket(std::string_view netgraphNode) override {
        const std::string node(netgraphNode);
        const int fd = ::bt_devopen(node.c_str());
        if (fd < 0) {
          const int err = errno;
          return makeError(
              BluezError::Failed, "bt_devopen(" + node + ") failed: " + std::string(std::strerror(err)), err
          );
        }

        struct bt_devfilter filter{};
        ::bt_devfilter_pkt_set(&filter, NG_HCI_EVENT_PKT);
        static constexpr std::array<std::uint8_t, 18> kEvents = {
            hci::kEvtInquiryComplete,       hci::kEvtInquiryResult,           hci::kEvtConnectionComplete,
            hci::kEvtDisconnectionComplete, hci::kEvtAuthenticationComplete,  hci::kEvtRemoteNameRequestComplete,
            hci::kEvtEncryptionChange,      hci::kEvtCommandComplete,         hci::kEvtCommandStatus,
            hci::kEvtPinCodeRequest,        hci::kEvtLinkKeyRequest,          hci::kEvtLinkKeyNotification,
            hci::kEvtInquiryResultWithRssi, hci::kEvtExtendedInquiryResult,   hci::kEvtIoCapabilityRequest,
            hci::kEvtIoCapabilityResponse,  hci::kEvtUserConfirmationRequest, hci::kEvtUserPasskeyRequest,
        };
        for (const std::uint8_t ev : kEvents) {
          ::bt_devfilter_evt_set(&filter, ev);
        }
        ::bt_devfilter_evt_set(&filter, hci::kEvtSimplePairingComplete);
        ::bt_devfilter_evt_set(&filter, hci::kEvtUserPasskeyNotification);
        (void)::bt_devfilter(fd, &filter, nullptr);

        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
          (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        return fd;
      }

      void closeHciSocket(int fd) noexcept override {
        if (fd >= 0) {
          ::bt_devclose(fd);
        }
      }

      Result<void> writeHciPacket(int fd, std::span<const std::uint8_t> pkt) override {
        if (fd < 0 || pkt.empty()) {
          return makeError(BluezError::InvalidArguments, "invalid HCI packet write");
        }
        const ssize_t n = ::write(fd, pkt.data(), pkt.size());
        if (n < 0 || static_cast<std::size_t>(n) != pkt.size()) {
          const int err = errno;
          return makeError(BluezError::Failed, "HCI write failed: " + std::string(std::strerror(err)), err);
        }
        return {};
      }

      Result<std::vector<std::uint8_t>> readHciPacket(int fd) override {
        std::array<std::uint8_t, 512> buf{};
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
          const int err = errno;
          if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return std::vector<std::uint8_t>{};
          }
          return makeError(BluezError::Failed, "HCI read failed: " + std::string(std::strerror(err)), err);
        }
        return std::vector<std::uint8_t>(buf.begin(), buf.begin() + n);
      }

      std::vector<std::string> querySdpUuids(const BdAddr& localAddr, const BdAddr& remoteAddr) override {
        const auto localLe = localAddr.toLittleEndian();
        const auto remoteLe = remoteAddr.toLittleEndian();
        bdaddr_t lba{};
        bdaddr_t rba{};
        std::memcpy(lba.b, localLe.data(), 6U);
        std::memcpy(rba.b, remoteLe.data(), 6U);
        void* xs = ::sdp_open(&lba, &rba);
        if (xs == nullptr) {
          return {};
        }
        std::uint16_t serv = SDP_SERVICE_CLASS_PUBLIC_BROWSE_GROUP;
        std::uint32_t attrs[1] = {SDP_ATTR_RANGE(SDP_ATTR_SERVICE_CLASS_ID_LIST, SDP_ATTR_SERVICE_CLASS_ID_LIST)};
        sdp_attr_t values[8]{};
        for (auto& v : values) {
          v.flags = SDP_ATTR_INVALID;
        }
        std::vector<std::string> uuids;
        if (::sdp_search(xs, 1, &serv, 1, attrs, 8, values) == 0) {
          for (const auto& v : values) {
            if (v.flags == SDP_ATTR_OK && v.vlen >= 3U && v.value != nullptr && (v.value[0] == 0x19U)) {
              const std::uint16_t u16 =
                  static_cast<std::uint16_t>((static_cast<std::uint16_t>(v.value[1]) << 8U) | v.value[2]);
              static constexpr char kHex[] = "0123456789abcdef";
              std::array<char, 4> buf{
                  kHex[(u16 >> 12U) & 0xFU],
                  kHex[(u16 >> 8U) & 0xFU],
                  kHex[(u16 >> 4U) & 0xFU],
                  kHex[u16 & 0xFU],
              };
              if (const auto nu = normalizeUuid(std::string_view(buf.data(), buf.size()))) {
                if (std::ranges::find(uuids, *nu) == uuids.end()) {
                  uuids.push_back(*nu);
                }
              }
            }
          }
        }
        ::sdp_close(xs);
        return uuids;
      }
    };
#else
    class StubFreeBsdBtSyscalls final : public IFreeBsdBtSyscalls {
    public:
      Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view /*prefix*/) override {
        return std::vector<AdapterInfo>{};
      }
      Result<int> openHciSocket(std::string_view /*netgraphNode*/) override {
        return makeError(BluezError::NotSupported, "Netgraph Bluetooth sockets require FreeBSD");
      }
      void closeHciSocket(int /*fd*/) noexcept override {}
      Result<void> writeHciPacket(int /*fd*/, std::span<const std::uint8_t> /*pkt*/) override {
        return makeError(BluezError::NotSupported, "Netgraph Bluetooth sockets require FreeBSD");
      }
      Result<std::vector<std::uint8_t>> readHciPacket(int /*fd*/) override {
        return makeError(BluezError::NotSupported, "Netgraph Bluetooth sockets require FreeBSD");
      }
      std::vector<std::string> querySdpUuids(const BdAddr& /*localAddr*/, const BdAddr& /*remoteAddr*/) override {
        return {};
      }
    };
#endif

  } // namespace

  std::unique_ptr<IFreeBsdBtSyscalls> createPlatformBtSyscalls() {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    return std::make_unique<RealFreeBsdBtSyscalls>();
#else
    return std::make_unique<StubFreeBsdBtSyscalls>();
#endif
  }

  FreeBsdNetgraphBackend::FreeBsdNetgraphBackend(
      IFreeBsdBtSyscalls& syscalls, std::string adapterPrefix, bool disableHotplugAfterSandbox
  )
      : m_sys(syscalls), m_adapterPrefix(std::move(adapterPrefix)), m_disableHotplug(disableHotplugAfterSandbox) {}

  FreeBsdNetgraphBackend::~FreeBsdNetgraphBackend() {
    for (const auto& [id, ad] : m_openAdapters) {
      if (ad.fd >= 0) {
        m_sys.closeHciSocket(ad.fd);
      }
    }
    m_openAdapters.clear();
  }

  Result<std::vector<AdapterInfo>> FreeBsdNetgraphBackend::enumerateAdapters() {
    (void)m_disableHotplug;
    auto list = m_sys.enumerateHciNodes(m_adapterPrefix);
    if (!list.has_value()) {
      return std::unexpected(list.error());
    }
    m_knownAdapters.clear();
    for (auto& info : *list) {
      if (info.id.empty()) {
        info.id = netgraphToHciId(info.netgraphNode, m_adapterPrefix);
      }
      m_knownAdapters[info.id] = info;
    }
    return *list;
  }

  Result<void> FreeBsdNetgraphBackend::openAdapter(std::string_view adapterId) {
    if (m_openAdapters.contains(std::string(adapterId))) {
      return {};
    }
    const auto kit = m_knownAdapters.find(std::string(adapterId));
    if (kit == m_knownAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "unknown adapter: " + std::string(adapterId));
    }
    auto fdRes = m_sys.openHciSocket(kit->second.netgraphNode);
    if (!fdRes.has_value()) {
      return std::unexpected(fdRes.error());
    }
    OpenAdapter ad{};
    ad.adapterId = kit->second.id;
    ad.netgraphNode = kit->second.netgraphNode;
    ad.localAddr = kit->second.address;
    ad.fd = *fdRes;
    ad.powered = kit->second.powered;
    ad.discoverable = kit->second.discoverable;
    ad.pairable = kit->second.pairable;
    m_openAdapters.emplace(ad.adapterId, ad);

    // Enable RSSI + EIR inquiry results (mode 0x02) and SSP (0x01) best-effort.
    std::ignore = m_sys.writeHciPacket(ad.fd, hci::buildWriteUint8Cmd(hci::kOpWriteInquiryMode, 0x02U));
    std::ignore = m_sys.writeHciPacket(ad.fd, hci::buildWriteUint8Cmd(hci::kOpWriteSimplePairingMode, 0x01U));
    return {};
  }

  void FreeBsdNetgraphBackend::closeAdapter(std::string_view adapterId) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it != m_openAdapters.end()) {
      if (it->second.fd >= 0) {
        m_sys.closeHciSocket(it->second.fd);
      }
      m_openAdapters.erase(it);
    }
  }

  Result<void> FreeBsdNetgraphBackend::updateScanEnable(OpenAdapter& ad) {
    std::uint8_t scan = 0x00U;
    if (ad.powered) {
      if (ad.pairable) {
        scan |= 0x02U;
      }
      if (ad.discoverable) {
        scan |= 0x01U;
      }
    }
    return m_sys.writeHciPacket(ad.fd, hci::buildWriteScanEnableCmd(scan));
  }

  Result<void> FreeBsdNetgraphBackend::setPowered(std::string_view adapterId, bool powered) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    it->second.powered = powered;
    return updateScanEnable(it->second);
  }

  Result<void> FreeBsdNetgraphBackend::setDiscoverable(std::string_view adapterId, bool discoverable) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    it->second.discoverable = discoverable;
    return updateScanEnable(it->second);
  }

  Result<void> FreeBsdNetgraphBackend::setPairable(std::string_view adapterId, bool pairable) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    it->second.pairable = pairable;
    return updateScanEnable(it->second);
  }

  Result<void> FreeBsdNetgraphBackend::setLocalName(std::string_view adapterId, std::string_view alias) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, hci::buildWriteLocalNameCmd(alias));
  }

  Result<void> FreeBsdNetgraphBackend::startDiscovery(std::string_view adapterId) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, hci::buildInquiryCmd(8U, 0U));
  }

  Result<void> FreeBsdNetgraphBackend::stopDiscovery(std::string_view adapterId) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, hci::buildSimpleCmd(hci::kOpInquiryCancel));
  }

  Result<void> FreeBsdNetgraphBackend::connectDevice(std::string_view adapterId, const BdAddr& addr) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, hci::buildCreateConnectionCmd(addr, 0x01U));
  }

  Result<void> FreeBsdNetgraphBackend::disconnectDevice(std::string_view adapterId, std::uint16_t handle) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, hci::buildDisconnectCmd(handle, 0x13U));
  }

  Result<void> FreeBsdNetgraphBackend::pairDevice(std::string_view adapterId, const BdAddr& addr) {
    return connectDevice(adapterId, addr);
  }

  Result<void> FreeBsdNetgraphBackend::cancelPairing(std::string_view adapterId, const BdAddr& /*addr*/) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return {};
  }

  Result<void> FreeBsdNetgraphBackend::sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    return m_sys.writeHciPacket(it->second.fd, pkt);
  }

  std::vector<std::string> FreeBsdNetgraphBackend::querySdpUuids(std::string_view adapterId, const BdAddr& addr) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return {};
    }
    return m_sys.querySdpUuids(it->second.localAddr, addr);
  }

  std::vector<int> FreeBsdNetgraphBackend::eventFileDescriptors() const {
    std::vector<int> fds;
    fds.reserve(m_openAdapters.size());
    for (const auto& [id, ad] : m_openAdapters) {
      if (ad.fd >= 0) {
        fds.push_back(ad.fd);
      }
    }
    return fds;
  }

  Result<void> FreeBsdNetgraphBackend::processEvents(int fd) {
    std::string adapterId;
    for (const auto& [id, ad] : m_openAdapters) {
      if (ad.fd == fd) {
        adapterId = id;
        break;
      }
    }
    if (adapterId.empty()) {
      return makeError(BluezError::DoesNotExist, "unknown HCI fd");
    }
    for (int i = 0; i < 16; ++i) {
      auto pkt = m_sys.readHciPacket(fd);
      if (!pkt.has_value()) {
        return std::unexpected(pkt.error());
      }
      if (pkt->empty()) {
        break;
      }
      if (const auto ev = hci::decodeHciEvent(*pkt); ev.has_value() && m_callback) {
        m_callback(adapterId, *ev);
      }
    }
    return {};
  }

  void FreeBsdNetgraphBackend::setEventCallback(HciEventCallback callback) { m_callback = std::move(callback); }

} // namespace bsdbluezd

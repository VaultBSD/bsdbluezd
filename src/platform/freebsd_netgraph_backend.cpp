/* SPDX-License-Identifier: BSD-3-Clause */
#include "platform/freebsd_netgraph_backend.hpp"

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
#include <variant>
#include <vector>

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
#define L2CAP_SOCKET_CHECKED
#include <bluetooth.h>
#include <chrono>
#include <csignal>
#include <ctime>
#include <map>
#include <poll.h>
#include <sdp.h>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#endif

namespace bsdbluezd {

  namespace {

    template <class... Ts> struct Overloaded : Ts... {
      using Ts::operator()...;
    };

    void logDecodedHciEvent(std::string_view adapterId, const hci::DecodedHciEvent& ev) {
      std::visit(
          Overloaded{
              [&](const hci::EvtConnectionComplete& e) {
                (void)std::fprintf(
                    stderr,
                    "bsdbluezd[%.*s]: HCI Connection_Complete status=%#04x handle=%#06x link_type=%u addr=%s enc=%u\n",
                    static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.status),
                    static_cast<unsigned>(e.handle), static_cast<unsigned>(e.linkType), e.address.toString().c_str(),
                    static_cast<unsigned>(e.encryptionEnabled)
                );
              },
              [&](const hci::EvtDisconnectionComplete& e) {
                (void)std::fprintf(
                    stderr, "bsdbluezd[%.*s]: HCI Disconnection_Complete status=%#04x handle=%#06x reason=%#04x\n",
                    static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.status),
                    static_cast<unsigned>(e.handle), static_cast<unsigned>(e.reason)
                );
              },
              [&](const hci::EvtAuthenticationComplete& e) {
                (void)std::fprintf(
                    stderr, "bsdbluezd[%.*s]: HCI Authentication_Complete status=%#04x handle=%#06x\n",
                    static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.status),
                    static_cast<unsigned>(e.handle)
                );
              },
              [&](const hci::EvtEncryptionChange& e) {
                (void)std::fprintf(
                    stderr, "bsdbluezd[%.*s]: HCI Encryption_Change status=%#04x handle=%#06x enabled=%u\n",
                    static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.status),
                    static_cast<unsigned>(e.handle), static_cast<unsigned>(e.enabled)
                );
              },
              [&](const hci::EvtLinkKeyRequest& e) {
                (void)std::fprintf(
                    stderr, "bsdbluezd[%.*s]: HCI Link_Key_Request addr=%s\n", static_cast<int>(adapterId.size()),
                    adapterId.data(), e.address.toString().c_str()
                );
              },
              [&](const hci::EvtLinkKeyNotification& e) {
                (void)std::fprintf(
                    stderr, "bsdbluezd[%.*s]: HCI Link_Key_Notification addr=%s key_type=%u\n",
                    static_cast<int>(adapterId.size()), adapterId.data(), e.address.toString().c_str(),
                    static_cast<unsigned>(e.keyType)
                );
              },
              [&](const hci::EvtCommandComplete& e) {
                if (e.status != 0U) {
                  (void)std::fprintf(
                      stderr, "bsdbluezd[%.*s]: HCI Command_Complete opcode=%#06x status=%#04x\n",
                      static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.opcode),
                      static_cast<unsigned>(e.status)
                  );
                }
              },
              [&](const hci::EvtCommandStatus& e) {
                if (e.status != 0U) {
                  (void)std::fprintf(
                      stderr, "bsdbluezd[%.*s]: HCI Command_Status opcode=%#06x status=%#04x\n",
                      static_cast<int>(adapterId.size()), adapterId.data(), static_cast<unsigned>(e.opcode),
                      static_cast<unsigned>(e.status)
                  );
                }
              },
              [](const auto&) {},
          },
          ev
      );
      (void)std::fflush(stderr);
    }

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

        std::array<ng_hci_node_con_ep, 16> cons{};
        struct ng_btsocket_hci_raw_con_list cl{};
        cl.num_connections = static_cast<u_int32_t>(cons.size());
        cl.connections = cons.data();
        if (::ioctl(s, SIOC_HCI_RAW_NODE_GET_CON_LIST, &cl) == 0) {
          for (std::uint32_t ci = 0U; ci < cl.num_connections; ++ci) {
            if (cons[ci].link_type == NG_HCI_LINK_ACL && cons[ci].state == NG_HCI_CON_OPEN) {
              const std::array<std::uint8_t, 6> rle = {
                  cons[ci].bdaddr.b[0], cons[ci].bdaddr.b[1], cons[ci].bdaddr.b[2],
                  cons[ci].bdaddr.b[3], cons[ci].bdaddr.b[4], cons[ci].bdaddr.b[5],
              };
              info.activeConnections.push_back(
                  ActiveConnection{
                      .address = BdAddr::fromLittleEndian(rle),
                      .handle = cons[ci].con_handle,
                  }
              );
            }
          }
        }
        ::bt_devclose(s);
      }

      ctx->out->push_back(std::move(info));
      return 0;
    }

    void ensureSspAndScEnabled(int hfd) {
      auto readU8 = [hfd](std::uint16_t opcode, std::uint8_t& outVal) -> bool {
        std::array<std::uint8_t, 4> rp{};
        struct bt_devreq req{};
        req.opcode = opcode;
        req.rparam = rp.data();
        req.rlen = rp.size();
        if (::bt_devreq(hfd, &req, 2) == 0 && rp[0] == 0U) {
          outVal = rp[1];
          return true;
        }
        return false;
      };
      auto writeU8 = [hfd](std::uint16_t opcode, std::uint8_t val) {
        std::uint8_t status = 0U;
        struct bt_devreq req{};
        req.opcode = opcode;
        req.cparam = &val;
        req.clen = sizeof(val);
        req.rparam = &status;
        req.rlen = sizeof(status);
        (void)::bt_devreq(hfd, &req, 2);
      };

      std::array<std::uint8_t, 8> evMask = {0xffU, 0xffU, 0xfbU, 0xffU, 0x07U, 0xf8U, 0xbfU, 0x3dU};
      {
        std::uint8_t status = 0U;
        struct bt_devreq req{};
        req.opcode = hci::kOpSetEventMask;
        req.cparam = evMask.data();
        req.clen = evMask.size();
        req.rparam = &status;
        req.rlen = sizeof(status);
        (void)::bt_devreq(hfd, &req, 2);
      }

      std::uint8_t origScan = 0U;
      (void)readU8(hci::kOpReadScanEnable, origScan);
      std::uint8_t sspMode = 0U;
      const bool haveSsp = readU8(hci::kOpReadSimplePairingMode, sspMode);
      std::uint8_t scHost = 0U;
      const bool haveSc = readU8(hci::kOpReadSecureConnectionsHostSupport, scHost);

      if ((haveSsp && sspMode != 1U) || (haveSc && scHost != 1U)) {
        if (origScan != 0U) {
          writeU8(hci::kOpWriteScanEnable, 0x00U);
        }
        if (haveSsp && sspMode != 1U) {
          writeU8(hci::kOpWriteSimplePairingMode, 0x01U);
        }
        if (haveSc && scHost != 1U) {
          writeU8(hci::kOpWriteSecureConnectionsHostSupport, 0x01U);
        }
        if (origScan != 0U) {
          writeU8(hci::kOpWriteScanEnable, origScan);
        }
      }
    }

    void appendNormalizedUuid(std::vector<std::string>& out, std::string_view rawUuid) {
      if (const auto nu = normalizeUuid(rawUuid)) {
        if (std::ranges::find(out, *nu) == out.end()) {
          out.push_back(*nu);
        }
      }
    }

    std::size_t appendSdpUuidsFromElement(std::span<const std::uint8_t> raw, std::vector<std::string>& out, int depth) {
      if (raw.empty() || depth > 4) {
        return raw.size();
      }
      static constexpr char kHex[] = "0123456789abcdef";
      const std::uint8_t tag = raw[0];
      if (tag == SDP_DATA_UUID16 && raw.size() >= 3U) {
        const std::array<char, 4> hex{
            kHex[(raw[1] >> 4U) & 0xFU], kHex[raw[1] & 0xFU], kHex[(raw[2] >> 4U) & 0xFU], kHex[raw[2] & 0xFU]
        };
        appendNormalizedUuid(out, std::string_view(hex.data(), hex.size()));
        return 3U;
      }
      if (tag == SDP_DATA_UUID32 && raw.size() >= 5U) {
        std::array<char, 8> hex{};
        for (std::size_t i = 0U; i < 4U; ++i) {
          hex[i * 2U] = kHex[(raw[1U + i] >> 4U) & 0xFU];
          hex[(i * 2U) + 1U] = kHex[raw[1U + i] & 0xFU];
        }
        appendNormalizedUuid(out, std::string_view(hex.data(), hex.size()));
        return 5U;
      }
      if (tag == SDP_DATA_UUID128 && raw.size() >= 17U) {
        std::string u128;
        u128.reserve(36U);
        for (std::size_t i = 0U; i < 16U; ++i) {
          if (i == 4U || i == 6U || i == 8U || i == 10U) {
            u128.push_back('-');
          }
          u128.push_back(kHex[(raw[1U + i] >> 4U) & 0xFU]);
          u128.push_back(kHex[raw[1U + i] & 0xFU]);
        }
        appendNormalizedUuid(out, u128);
        return 17U;
      }

      std::size_t hdrLen = 0U;
      std::size_t payloadLen = 0U;
      if ((tag == SDP_DATA_SEQ8 || tag == SDP_DATA_ALT8) && raw.size() >= 2U) {
        hdrLen = 2U;
        payloadLen = raw[1];
      } else if ((tag == SDP_DATA_SEQ16 || tag == SDP_DATA_ALT16) && raw.size() >= 3U) {
        hdrLen = 3U;
        payloadLen = (static_cast<std::size_t>(raw[1]) << 8U) | raw[2];
      } else if (tag == SDP_DATA_SEQ32 && raw.size() >= 5U) {
        hdrLen = 5U;
        payloadLen = (static_cast<std::size_t>(raw[1]) << 24U)
            | (static_cast<std::size_t>(raw[2]) << 16U)
            | (static_cast<std::size_t>(raw[3]) << 8U)
            | raw[4];
      } else {
        return raw.size();
      }
      const std::size_t avail = std::min(payloadLen, raw.size() - hdrLen);
      std::size_t off = 0U;
      while (off < avail) {
        const std::size_t consumed = appendSdpUuidsFromElement(raw.subspan(hdrLen + off, avail - off), out, depth + 1);
        if (consumed == 0U) {
          break;
        }
        off += consumed;
      }
      return hdrLen + avail;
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

        ensureSspAndScEnabled(fd);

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
        if (xs == nullptr || ::sdp_error(xs) != 0) {
          if (xs != nullptr) {
            ::sdp_close(xs);
          }
          return {};
        }
        std::uint16_t serv = SDP_SERVICE_CLASS_PUBLIC_BROWSE_GROUP;
        std::uint32_t attrs[1] = {SDP_ATTR_RANGE(SDP_ATTR_SERVICE_CLASS_ID_LIST, SDP_ATTR_SERVICE_CLASS_ID_LIST)};
        constexpr std::size_t kMaxSdpAttrs = 32U;
        constexpr std::size_t kSdpBufBytes = 256U;
        std::array<std::array<std::uint8_t, kSdpBufBytes>, kMaxSdpAttrs> bufs{};
        std::array<sdp_attr_t, kMaxSdpAttrs> values{};
        for (std::size_t i = 0U; i < kMaxSdpAttrs; ++i) {
          values[i].flags = SDP_ATTR_INVALID;
          values[i].attr = 0U;
          values[i].vlen = static_cast<std::uint32_t>(kSdpBufBytes);
          values[i].value = bufs[i].data();
        }
        std::vector<std::string> uuids;
        if (::sdp_search(xs, 1U, &serv, 1U, attrs, static_cast<std::uint32_t>(kMaxSdpAttrs), values.data()) == 0) {
          for (const auto& v : values) {
            if (v.flags == SDP_ATTR_OK && v.value != nullptr && v.vlen > 0U) {
              (void)appendSdpUuidsFromElement(
                  std::span<const std::uint8_t>(v.value, std::min<std::size_t>(v.vlen, kSdpBufBytes)), uuids, 0
              );
            }
          }
        }
        ::sdp_close(xs);
        return uuids;
      }

      Result<int> openL2capHoldSocket(const BdAddr& localAddr, const BdAddr& remoteAddr) override {
        const int fd = ::socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK, BLUETOOTH_PROTO_L2CAP);
        if (fd < 0) {
          const int err = errno;
          return makeError(BluezError::Failed, "L2CAP socket failed: " + std::string(std::strerror(err)), err);
        }
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

        struct sockaddr_l2cap localSa{};
        localSa.l2cap_len = sizeof(localSa);
        localSa.l2cap_family = AF_BLUETOOTH;
        const auto localLe = localAddr.toLittleEndian();
        std::memcpy(localSa.l2cap_bdaddr.b, localLe.data(), 6U);
        if (::bind(fd, reinterpret_cast<const struct sockaddr*>(&localSa), sizeof(localSa)) < 0) {
          const int err = errno;
          ::close(fd);
          return makeError(BluezError::Failed, "L2CAP bind failed: " + std::string(std::strerror(err)), err);
        }

        struct sockaddr_l2cap remoteSa{};
        remoteSa.l2cap_len = sizeof(remoteSa);
        remoteSa.l2cap_family = AF_BLUETOOTH;
        const auto remoteLe = remoteAddr.toLittleEndian();
        std::memcpy(remoteSa.l2cap_bdaddr.b, remoteLe.data(), 6U);
        remoteSa.l2cap_psm = htole16(NG_L2CAP_PSM_SDP);
        if (::connect(fd, reinterpret_cast<const struct sockaddr*>(&remoteSa), sizeof(remoteSa)) < 0
            && errno != EINPROGRESS) {
          const int err = errno;
          ::close(fd);
          return makeError(BluezError::Failed, "L2CAP connect failed: " + std::string(std::strerror(err)), err);
        }
        return fd;
      }

      void closeL2capSocket(int fd) noexcept override {
        if (fd >= 0) {
          ::close(fd);
        }
      }

      Result<int> openSdpListener() override {
        const int fd = ::socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK, BLUETOOTH_PROTO_L2CAP);
        if (fd < 0) {
          const int err = errno;
          return makeError(BluezError::Failed, "SDP L2CAP socket failed: " + std::string(std::strerror(err)), err);
        }
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

        struct sockaddr_l2cap localSa{};
        localSa.l2cap_len = sizeof(localSa);
        localSa.l2cap_family = AF_BLUETOOTH;
        localSa.l2cap_psm = htole16(NG_L2CAP_PSM_SDP);
        if (::bind(fd, reinterpret_cast<const struct sockaddr*>(&localSa), sizeof(localSa)) < 0) {
          const int err = errno;
          ::close(fd);
          return makeError(BluezError::Failed, "SDP L2CAP bind failed: " + std::string(std::strerror(err)), err);
        }
        if (::listen(fd, 8) < 0) {
          const int err = errno;
          ::close(fd);
          return makeError(BluezError::Failed, "SDP L2CAP listen failed: " + std::string(std::strerror(err)), err);
        }
        return fd;
      }

      Result<int> acceptSdpClient(int listenFd) override {
        const int cfd = ::accept(listenFd, nullptr, nullptr);
        if (cfd < 0) {
          const int err = errno;
          if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return -1;
          }
          return makeError(BluezError::Failed, "SDP accept failed: " + std::string(std::strerror(err)), err);
        }
        const int flags = ::fcntl(cfd, F_GETFL, 0);
        if (flags >= 0) {
          (void)::fcntl(
              cfd, F_SETFL, static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK))
          );
        }
        (void)::fcntl(cfd, F_SETFD, FD_CLOEXEC);
        return cfd;
      }

      Result<std::vector<std::uint8_t>> recvSdpPdu(int clientFd) override {
        std::array<std::uint8_t, 4096> buf{};
        const ssize_t n = ::recv(clientFd, buf.data(), buf.size(), 0);
        if (n < 0) {
          const int err = errno;
          if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return std::vector<std::uint8_t>{};
          }
          return makeError(BluezError::Failed, "SDP recv failed: " + std::string(std::strerror(err)), err);
        }
        if (n == 0) {
          return makeError(BluezError::DoesNotExist, "SDP client EOF");
        }
        return std::vector<std::uint8_t>(buf.begin(), buf.begin() + n);
      }

      Result<void> sendSdpPdu(int clientFd, std::span<const std::uint8_t> pdu) override {
        if (clientFd < 0 || pdu.empty()) {
          return makeError(BluezError::InvalidArguments, "invalid SDP PDU send");
        }
        const ssize_t n = ::send(clientFd, pdu.data(), pdu.size(), MSG_NOSIGNAL);
        if (n < 0 || static_cast<std::size_t>(n) != pdu.size()) {
          const int err = errno;
          return makeError(BluezError::Failed, "SDP send failed: " + std::string(std::strerror(err)), err);
        }
        return {};
      }

      void closeSdpSocket(int fd) noexcept override {
        if (fd >= 0) {
          ::close(fd);
        }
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

    [[nodiscard]] std::string_view trimAscii(std::string_view sv) noexcept {
      while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1U);
      }
      while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1U);
      }
      return sv;
    }

    [[nodiscard]] std::string lowerAscii(std::string_view sv) {
      std::string out;
      out.reserve(sv.size());
      for (const char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
      }
      return out;
    }

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    [[nodiscard]] std::optional<AudioRuntimeStatus> readA2dpStateFile(std::string_view path) {
      if (path.empty()) {
        return std::nullopt;
      }
      const std::string pathStr(path);
      const int fd = ::open(pathStr.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd < 0) {
        return std::nullopt;
      }
      std::array<char, 4096> buf{};
      std::size_t total = 0U;
      while (total < buf.size()) {
        const ssize_t n = ::read(fd, buf.data() + total, buf.size() - total);
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (n == 0) {
          break;
        }
        total += static_cast<std::size_t>(n);
      }
      (void)::close(fd);
      return FreeBsdNetgraphBackend::parseA2dpStateContent(std::string_view(buf.data(), total));
    }
#endif

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    constexpr std::uint8_t kHelperOpOpenL2capHold = 1U;
    constexpr std::uint8_t kHelperOpCloseL2capHold = 2U;
    constexpr std::uint8_t kHelperOpQuerySdp = 3U;
    constexpr std::uint8_t kHelperOpStartAudio = 4U;
    constexpr std::uint8_t kHelperOpStopAudio = 5U;
    constexpr std::uint8_t kHelperOpSwitchCodec = 6U;
    constexpr std::uint8_t kHelperOpQueryAudioStatus = 7U;

    volatile std::sig_atomic_t g_helperSigchldFd = -1; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

    void onHelperSigchld(int /*sig*/) noexcept {
      const int fd = static_cast<int>(g_helperSigchldFd);
      if (fd >= 0) {
        const std::uint8_t byte = 1U;
        (void)::write(fd, &byte, sizeof(byte));
      }
    }

    struct HelperAudioPaths {
      std::string stateFilePath;
      std::string a2dpBin;
      std::string hfpBin;
    };

    struct HelperAudioChild {
      std::int64_t pid = -1;
      int ctrlFd = -1;
      bool ctrlReady = false;
      std::string ctrlBuf;
      std::string adapterId;
      std::string addr;
      AudioProfile profile = AudioProfile::Off;
      AudioCodec codec = AudioCodec::None;
      AudioQuality quality = AudioQuality::High;
      std::uint32_t sampleRate = 48000U;
      std::string stateFilePath;
    };

    void closeChildCtrlFd(HelperAudioChild& child) noexcept {
      if (child.ctrlFd >= 0) {
        (void)::close(child.ctrlFd);
        child.ctrlFd = -1;
      }
      child.ctrlReady = false;
      child.ctrlBuf.clear();
    }

    struct HelperAudioSession {
      HelperAudioChild a2dpChild;
      HelperAudioChild hfpChild;
      AudioProfile activeProfile = AudioProfile::Off;
    };

    void unlinkStateFile(std::string_view path) noexcept {
      if (!path.empty()) {
        const std::string p(path);
        (void)::unlink(p.c_str());
      }
    }

    bool writeAllFd(int fd, const void* buf, std::size_t len) noexcept {
      const auto* ptr = static_cast<const std::uint8_t*>(buf);
      std::size_t done = 0U;
      while (done < len) {
        const ssize_t n = ::write(fd, ptr + done, len - done);
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          return false;
        }
        if (n == 0) {
          return false;
        }
        done += static_cast<std::size_t>(n);
      }
      return true;
    }

    bool readExactFd(int fd, void* buf, std::size_t len) noexcept {
      auto* ptr = static_cast<std::uint8_t*>(buf);
      std::size_t done = 0U;
      while (done < len) {
        const ssize_t n = ::read(fd, ptr + done, len - done);
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          return false;
        }
        if (n == 0) {
          return false;
        }
        done += static_cast<std::size_t>(n);
      }
      return true;
    }

    void stopChildAudioProcesses(std::span<HelperAudioChild* const> children, bool verbose) noexcept {
      struct PendingStop {
        HelperAudioChild* child = nullptr;
        pid_t pid = -1;
        bool exited = false;
      };
      std::vector<PendingStop> pending;
      pending.reserve(children.size());

      for (HelperAudioChild* child : children) {
        if (child == nullptr || child->pid <= 0) {
          continue;
        }
        const pid_t pid = static_cast<pid_t>(child->pid);
        if (::kill(pid, SIGTERM) == 0) {
          int st = 0;
          if (::waitpid(pid, &st, WNOHANG) == 0) {
            pending.push_back(PendingStop{.child = child, .pid = pid, .exited = false});
          }
        } else {
          int st = 0;
          (void)::waitpid(pid, &st, WNOHANG);
        }
      }

      if (!pending.empty()) {
        const int kq = ::kqueue();
        if (kq >= 0) {
          std::size_t remaining = 0U;
          for (auto& item : pending) {
            struct kevent kev{};
            EV_SET(
                &kev, static_cast<uintptr_t>(item.pid), EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr
            );
            if (::kevent(kq, &kev, 1, nullptr, 0, nullptr) == 0) {
              ++remaining;
            } else {
              int st = 0;
              if (::waitpid(item.pid, &st, WNOHANG) != 0) {
                item.exited = true;
              }
            }
          }

          const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
          std::vector<struct kevent> out(pending.size());
          while (remaining > 0U) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
              break;
            }
            const auto remNs = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now);
            const struct timespec timeout{
                .tv_sec = static_cast<time_t>(remNs.count() / 1'000'000'000LL),
                .tv_nsec = static_cast<long>(remNs.count() % 1'000'000'000LL),
            };
            const int kr = ::kevent(kq, nullptr, 0, out.data(), static_cast<int>(out.size()), &timeout);
            if (kr < 0) {
              if (errno == EINTR) {
                continue;
              }
              break;
            }
            if (kr == 0) {
              break;
            }
            for (int i = 0; i < kr; ++i) {
              const pid_t exitedPid = static_cast<pid_t>(out[static_cast<std::size_t>(i)].ident);
              for (auto& item : pending) {
                if (!item.exited && item.pid == exitedPid) {
                  int st = 0;
                  (void)::waitpid(item.pid, &st, WNOHANG);
                  item.exited = true;
                  --remaining;
                  break;
                }
              }
            }
          }
          (void)::close(kq);
        }

        for (auto& item : pending) {
          if (item.exited) {
            continue;
          }
          int st = 0;
          if (::waitpid(item.pid, &st, WNOHANG) == 0) {
            (void)::kill(item.pid, SIGKILL);
            while (::waitpid(item.pid, &st, 0) < 0 && errno == EINTR) {
            }
          }
        }
      }

      for (HelperAudioChild* child : children) {
        if (child == nullptr) {
          continue;
        }
        if (child->pid > 0 && verbose) {
          const pid_t pid = static_cast<pid_t>(child->pid);
          (void)std::fprintf(
              stderr, "bsdbluezd: stopped %s pid=%ld for %s\n",
              (child->profile == AudioProfile::A2dpSink) ? "bta2dpd" : "bthfpd", static_cast<long>(pid),
              child->addr.c_str()
          );
          (void)std::fflush(stderr);
        }
        if (child->profile == AudioProfile::A2dpSink) {
          unlinkStateFile(child->stateFilePath);
        }
        closeChildCtrlFd(*child);
        *child = HelperAudioChild{};
      }
    }

    void stopChildAudioProcess(HelperAudioChild& child, bool verbose) noexcept {
      const std::array<HelperAudioChild*, 1> targets{&child};
      stopChildAudioProcesses(targets, verbose);
    }

    void reapExitedAudioChild(HelperAudioChild& child) noexcept {
      if (child.pid > 0) {
        int st = 0;
        const pid_t pid = static_cast<pid_t>(child.pid);
        const pid_t wr = ::waitpid(pid, &st, WNOHANG);
        if (wr == pid || (wr < 0 && errno == ECHILD)) {
          if (child.profile == AudioProfile::A2dpSink) {
            unlinkStateFile(child.stateFilePath);
          }
          closeChildCtrlFd(child);
          child = HelperAudioChild{};
        }
      }
    }

    void reapExitedAudioChildren(HelperAudioSession& session) noexcept {
      reapExitedAudioChild(session.a2dpChild);
      reapExitedAudioChild(session.hfpChild);
    }

    void stopAllAudioChildren(HelperAudioSession& session, std::string_view fallbackStateFile, bool verbose) noexcept {
      const std::array<HelperAudioChild*, 2> targets{&session.a2dpChild, &session.hfpChild};
      stopChildAudioProcesses(targets, verbose);
      unlinkStateFile(fallbackStateFile);
      session.activeProfile = AudioProfile::Off;
    }

    void stopMatchingAudioChildren(HelperAudioSession& session, std::string_view addrStr, bool verbose) noexcept {
      std::array<HelperAudioChild*, 2> targets{};
      std::size_t count = 0U;
      if (session.a2dpChild.pid > 0 && session.a2dpChild.addr == addrStr) {
        targets[count++] = &session.a2dpChild;
      }
      if (session.hfpChild.pid > 0 && session.hfpChild.addr == addrStr) {
        targets[count++] = &session.hfpChild;
      }
      if (count > 0U) {
        stopChildAudioProcesses(std::span<HelperAudioChild* const>(targets.data(), count), verbose);
      }
      if (session.a2dpChild.pid <= 0 && session.hfpChild.pid <= 0) {
        session.activeProfile = AudioProfile::Off;
      }
    }

    [[nodiscard]] bool isChildAliveForTarget(
        const HelperAudioChild& child, std::string_view adapterId, std::string_view addrStr
    ) noexcept {
      return child.pid > 0
          && ::kill(static_cast<pid_t>(child.pid), 0) == 0
          && child.adapterId == adapterId
          && child.addr == addrStr;
    }

    AudioRuntimeStatus buildAudioRuntimeStatus(HelperAudioChild& child, std::string_view adapterId) {
      reapExitedAudioChild(child);
      if (child.pid <= 0 || ::kill(static_cast<pid_t>(child.pid), 0) != 0) {
        if (child.pid > 0) {
          if (child.profile == AudioProfile::A2dpSink) {
            unlinkStateFile(child.stateFilePath);
          }
          closeChildCtrlFd(child);
          child = HelperAudioChild{};
        }
        return AudioRuntimeStatus{.running = false};
      }
      if (!adapterId.empty() && !child.adapterId.empty() && child.adapterId != adapterId) {
        return AudioRuntimeStatus{.running = false};
      }

      AudioRuntimeStatus st{};
      st.running = true;
      st.addr = child.addr;
      st.profile = child.profile;
      st.codec = child.codec;
      st.sampleRate = child.sampleRate;
      if (child.profile == AudioProfile::A2dpSink) {
        st.channels = 2U;
        if (const auto parsed = readA2dpStateFile(child.stateFilePath); parsed.has_value()) {
          if (parsed->codec != AudioCodec::None) {
            st.codec = parsed->codec;
          }
          if (parsed->sampleRate != 0U) {
            st.sampleRate = parsed->sampleRate;
          }
          if (parsed->channels != 0U) {
            st.channels = parsed->channels;
          }
        }
      } else if (child.profile == AudioProfile::HfpHf) {
        st.channels = 1U;
      }
      return st;
    }

    AudioRuntimeStatus buildSessionRuntimeStatus(HelperAudioSession& session, std::string_view adapterId) {
      reapExitedAudioChildren(session);
      if (session.activeProfile == AudioProfile::A2dpSink) {
        return buildAudioRuntimeStatus(session.a2dpChild, adapterId);
      }
      if (session.activeProfile == AudioProfile::HfpHf) {
        return buildAudioRuntimeStatus(session.hfpChild, adapterId);
      }
      return AudioRuntimeStatus{.running = false};
    }

    [[nodiscard]] bool ensureChildCtrlReady(HelperAudioChild& child, int timeoutMs);

    std::array<std::int32_t, 3> startChildAudioProcess(
        HelperAudioChild& child, std::string_view adapterId, std::string_view hciNode, std::string_view ubtNode,
        std::string_view addrStr, const AudioSessionRequest& req, const HelperAudioPaths& paths, bool verbose
    ) {
      reapExitedAudioChild(child);

      if (req.profile == AudioProfile::Off) {
        stopChildAudioProcess(child, verbose);
        return {0, 0, 0};
      }

      if (child.pid > 0
          && ::kill(static_cast<pid_t>(child.pid), 0) == 0
          && child.adapterId == adapterId
          && child.addr == addrStr
          && child.profile == req.profile
          && child.codec == req.codec
          && child.quality == req.quality
          && child.sampleRate == req.sampleRate) {
        return {0, 0, 0};
      }

      auto args = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
          hciNode, ubtNode, addrStr, req, verbose, paths.stateFilePath, paths.a2dpBin, paths.hfpBin
      );
      if (args.empty()) {
        return {1, static_cast<std::int32_t>(BluezError::InvalidArguments), EINVAL};
      }
      if (::access(args[0].c_str(), X_OK) != 0) {
        const int err = errno != 0 ? errno : ENOENT;
        if (verbose) {
          (void)std::fprintf(stderr, "bsdbluezd: audio daemon unavailable: %s\n", args[0].c_str());
          (void)std::fflush(stderr);
        }
        return {1, static_cast<std::int32_t>(BluezError::NotAvailable), err};
      }

      stopChildAudioProcess(child, verbose);
      if (req.profile == AudioProfile::A2dpSink) {
        unlinkStateFile(paths.stateFilePath);
      }

      std::vector<char*> argvVec;
      argvVec.reserve(args.size() + 1U);
      for (auto& a : args) {
        argvVec.push_back(a.data());
      }
      argvVec.push_back(nullptr);

      std::array<int, 2> execPipe{-1, -1};
      if (::pipe2(execPipe.data(), O_CLOEXEC) < 0) {
        const int err = errno;
        return {1, static_cast<std::int32_t>(BluezError::Failed), err};
      }

      std::array<int, 2> ctrlPair{-1, -1};
      if (req.profile == AudioProfile::A2dpSink || req.profile == AudioProfile::HfpHf) {
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ctrlPair.data()) < 0) {
          ctrlPair = {-1, -1};
        }
      }

      const pid_t pid = ::fork();
      if (pid < 0) {
        const int err = errno;
        (void)::close(execPipe[0]);
        (void)::close(execPipe[1]);
        if (ctrlPair[0] >= 0) {
          (void)::close(ctrlPair[0]);
        }
        if (ctrlPair[1] >= 0) {
          (void)::close(ctrlPair[1]);
        }
        return {1, static_cast<std::int32_t>(BluezError::Failed), err};
      }
      if (pid == 0) {
        (void)::close(execPipe[0]);
        if (ctrlPair[0] >= 0) {
          (void)::close(ctrlPair[0]);
        }
        if (ctrlPair[1] == 3) {
          const int moved = ::fcntl(ctrlPair[1], F_DUPFD, 5);
          if (moved < 0) {
            ::_exit(127);
          }
          (void)::close(ctrlPair[1]);
          ctrlPair[1] = moved;
        }
        if (execPipe[1] != 3) {
          if (::dup2(execPipe[1], 3) < 0) {
            ::_exit(127);
          }
          (void)::close(execPipe[1]);
        }
        (void)::fcntl(3, F_SETFD, FD_CLOEXEC);
        if (ctrlPair[1] >= 0) {
          if (ctrlPair[1] != 4) {
            if (::dup2(ctrlPair[1], 4) < 0) {
              ::_exit(127);
            }
            (void)::close(ctrlPair[1]);
          }
          const int fdFlags = ::fcntl(4, F_GETFD, 0);
          if (fdFlags >= 0) {
            (void)::fcntl(4, F_SETFD, static_cast<int>(static_cast<unsigned>(fdFlags) & ~static_cast<unsigned>(FD_CLOEXEC)));
          }
          if (req.profile == AudioProfile::HfpHf) {
            (void)::unsetenv("BTA2DPD_CTRL_FD");
            (void)::setenv("BTHFPD_CTRL_FD", "4", 1);
          } else {
            (void)::unsetenv("BTHFPD_CTRL_FD");
            (void)::setenv("BTA2DPD_CTRL_FD", "4", 1);
          }
          ::closefrom(5);
        } else {
          (void)::unsetenv("BTA2DPD_CTRL_FD");
          (void)::unsetenv("BTHFPD_CTRL_FD");
          ::closefrom(4);
        }
        ::execv(args[0].c_str(), argvVec.data());
        const int err = errno != 0 ? errno : ENOEXEC;
        (void)writeAllFd(3, &err, sizeof(err));
        ::_exit(127);
      }

      (void)::close(execPipe[1]);
      if (ctrlPair[1] >= 0) {
        (void)::close(ctrlPair[1]);
      }
      std::array<std::uint8_t, sizeof(int)> errBuf{};
      std::size_t got = 0U;
      while (got < errBuf.size()) {
        const ssize_t n = ::read(execPipe[0], errBuf.data() + got, errBuf.size() - got);
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (n == 0) {
          break;
        }
        got += static_cast<std::size_t>(n);
      }
      (void)::close(execPipe[0]);

      if (got > 0U) {
        if (ctrlPair[0] >= 0) {
          (void)::close(ctrlPair[0]);
        }
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        if (req.profile == AudioProfile::A2dpSink) {
          unlinkStateFile(paths.stateFilePath);
        }
        int execErr = ENOEXEC;
        if (got == errBuf.size()) {
          std::memcpy(&execErr, errBuf.data(), sizeof(execErr));
          if (execErr == 0) {
            execErr = ENOEXEC;
          }
        }
        return {1, static_cast<std::int32_t>(BluezError::Failed), execErr};
      }

      if (ctrlPair[0] >= 0) {
        const int fl = ::fcntl(ctrlPair[0], F_GETFL, 0);
        if (fl >= 0) {
          (void)::fcntl(ctrlPair[0], F_SETFL, static_cast<int>(static_cast<unsigned>(fl) | static_cast<unsigned>(O_NONBLOCK)));
        }
      }
      child.pid = static_cast<std::int64_t>(pid);
      child.ctrlFd = ctrlPair[0];
      child.ctrlReady = false;
      child.ctrlBuf.clear();
      child.adapterId = std::string(adapterId);
      child.addr = std::string(addrStr);
      child.profile = req.profile;
      child.codec = req.codec;
      child.quality = req.quality;
      child.sampleRate = req.sampleRate;
      child.stateFilePath = (req.profile == AudioProfile::A2dpSink) ? paths.stateFilePath : std::string{};
      if (child.ctrlFd >= 0) {
        (void)ensureChildCtrlReady(child, 2000);
      }
      if (verbose) {
        (void)std::fprintf(
            stderr, "bsdbluezd[%.*s]: started %s pid=%ld for %.*s (codec=%s quality=%s)\n",
            static_cast<int>(adapterId.size()), adapterId.data(), args[0].c_str(), static_cast<long>(pid),
            static_cast<int>(addrStr.size()), addrStr.data(), audioCodecToString(req.codec),
            audioQualityToString(req.quality)
        );
        (void)std::fflush(stderr);
      }
      return {0, 0, 0};
    }

    [[nodiscard]] bool readCtrlLine(HelperAudioChild& child, std::string& lineOut, int timeoutMs) {
      lineOut.clear();
      if (child.ctrlFd < 0) {
        return false;
      }
      struct timespec startTs{};
      (void)::clock_gettime(CLOCK_MONOTONIC, &startTs);
      for (;;) {
        if (const auto nlPos = child.ctrlBuf.find('\n'); nlPos != std::string::npos) {
          lineOut = child.ctrlBuf.substr(0U, nlPos);
          if (!lineOut.empty() && lineOut.back() == '\r') {
            lineOut.pop_back();
          }
          child.ctrlBuf.erase(0U, nlPos + 1U);
          return true;
        }
        if (child.ctrlBuf.size() >= 1024U) {
          closeChildCtrlFd(child);
          return false;
        }

        struct timespec nowTs{};
        (void)::clock_gettime(CLOCK_MONOTONIC, &nowTs);
        const long elapsedMs =
            ((nowTs.tv_sec - startTs.tv_sec) * 1000L) + ((nowTs.tv_nsec - startTs.tv_nsec) / 1000000L);
        const int remMs = timeoutMs - static_cast<int>(elapsedMs);
        if (remMs <= 0) {
          return false;
        }

        pollfd pfd{.fd = child.ctrlFd, .events = POLLIN, .revents = 0};
        const int pr = ::poll(&pfd, 1U, remMs);
        if (pr < 0) {
          if (errno == EINTR) {
            continue;
          }
          closeChildCtrlFd(child);
          return false;
        }
        if (pr == 0) {
          return false;
        }
        if ((static_cast<unsigned>(pfd.revents) & static_cast<unsigned>(POLLERR | POLLHUP | POLLNVAL)) != 0U
            && (static_cast<unsigned>(pfd.revents) & static_cast<unsigned>(POLLIN)) == 0U) {
          closeChildCtrlFd(child);
          return false;
        }

        std::array<char, 256> buf{};
        const ssize_t n = ::read(child.ctrlFd, buf.data(), buf.size());
        if (n < 0) {
          if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
          }
          closeChildCtrlFd(child);
          return false;
        }
        if (n == 0) {
          closeChildCtrlFd(child);
          return false;
        }
        child.ctrlBuf.append(buf.data(), static_cast<std::size_t>(n));
      }
    }

    [[nodiscard]] bool ensureChildCtrlReady(HelperAudioChild& child, int timeoutMs) {
      if (child.ctrlFd < 0) {
        return false;
      }
      if (child.ctrlReady) {
        return true;
      }
      std::string line;
      if (!readCtrlLine(child, line, timeoutMs) || line != "READY") {
        closeChildCtrlFd(child);
        return false;
      }
      child.ctrlReady = true;
      return true;
    }

    [[nodiscard]] bool
    sendChildCtrlCommand(HelperAudioChild& child, std::string_view cmd, std::string& replyOut, int timeoutMs) {
      replyOut.clear();
      if (!ensureChildCtrlReady(child, 250)) {
        return false;
      }
      std::size_t done = 0U;
      while (done < cmd.size()) {
        const ssize_t w = ::send(child.ctrlFd, cmd.data() + done, cmd.size() - done, MSG_NOSIGNAL);
        if (w < 0) {
          if (errno == EINTR) {
            continue;
          }
          if (errno == EAGAIN || errno == EWOULDBLOCK) {
            pollfd pfd{.fd = child.ctrlFd, .events = POLLOUT, .revents = 0};
            if (::poll(&pfd, 1U, 200) <= 0) {
              closeChildCtrlFd(child);
              return false;
            }
            continue;
          }
          closeChildCtrlFd(child);
          return false;
        }
        if (w == 0) {
          closeChildCtrlFd(child);
          return false;
        }
        done += static_cast<std::size_t>(w);
      }
      if (!readCtrlLine(child, replyOut, timeoutMs)) {
        closeChildCtrlFd(child);
        return false;
      }
      return replyOut.starts_with("OK");
    }

    std::array<std::int32_t, 3> switchA2dpChildAudioCodec(
        HelperAudioChild& child, std::string_view adapterId, std::string_view hciNode, std::string_view ubtNode,
        std::string_view addrStr, const AudioSessionRequest& req, const HelperAudioPaths& paths, bool verbose
    ) {
      reapExitedAudioChild(child);
      if (isChildAliveForTarget(child, adapterId, addrStr)
          && child.profile == AudioProfile::A2dpSink
          && child.ctrlFd >= 0) {
        const std::string codecStr = (req.codec == AudioCodec::Sbc) ? "sbc" : "aac";
        const std::string qualStr = audioQualityToString(req.quality);
        const std::uint32_t rate =
            (req.sampleRate == 44100U || req.sampleRate == 48000U) ? req.sampleRate : 48000U;
        const std::string cmd = "CODEC " + codecStr + " " + qualStr + " " + std::to_string(rate) + "\n";
        std::string reply;
        if (sendChildCtrlCommand(child, cmd, reply, 3000)) {
          child.codec = req.codec;
          child.quality = req.quality;
          child.sampleRate = rate;
          if (reply.find("codec=sbc") != std::string::npos) {
            child.codec = AudioCodec::Sbc;
          } else if (reply.find("codec=aac") != std::string::npos) {
            child.codec = AudioCodec::Aac;
          }
          if (reply.find("rate=44100") != std::string::npos) {
            child.sampleRate = 44100U;
          } else if (reply.find("rate=48000") != std::string::npos) {
            child.sampleRate = 48000U;
          }
          if (verbose) {
            (void)std::fprintf(
                stderr, "bsdbluezd[%.*s]: live-switched bta2dpd pid=%ld -> %s (%s)\n",
                static_cast<int>(adapterId.size()), adapterId.data(), static_cast<long>(child.pid),
                audioCodecToString(child.codec), reply.c_str()
            );
            (void)std::fflush(stderr);
          }
          return {0, 0, 0};
        }
      }
      return startChildAudioProcess(child, adapterId, hciNode, ubtNode, addrStr, req, paths, verbose);
    }

    std::array<std::int32_t, 3> switchChildAudioCodec(
        HelperAudioChild& child, std::string_view adapterId, std::string_view hciNode, std::string_view ubtNode,
        std::string_view addrStr, const AudioSessionRequest& req, const HelperAudioPaths& paths, bool verbose
    ) {
      reapExitedAudioChild(child);
      if (req.profile == AudioProfile::HfpHf
          && child.pid > 0
          && child.addr == addrStr
          && child.profile == AudioProfile::HfpHf) {
        bool switched = false;
        if (child.ctrlFd >= 0) {
          const std::string cmd = std::string("CODEC ") + audioCodecToString(req.codec) + "\n";
          std::string reply;
          switched = sendChildCtrlCommand(child, cmd, reply, 2000);
        }
        if (!switched) {
          const int sig = (req.codec == AudioCodec::Cvsd) ? SIGUSR2 : SIGUSR1;
          switched = (::kill(static_cast<pid_t>(child.pid), sig) == 0);
        }
        if (switched) {
          child.codec = req.codec;
          child.quality = req.quality;
          child.sampleRate = (req.codec == AudioCodec::Cvsd) ? 8000U : 16000U;
          if (verbose) {
            (void)std::fprintf(
                stderr, "bsdbluezd[%.*s]: switched bthfpd pid=%ld -> %s\n", static_cast<int>(adapterId.size()),
                adapterId.data(), static_cast<long>(child.pid), audioCodecToString(req.codec)
            );
            (void)std::fflush(stderr);
          }
          return {0, 0, 0};
        }
      }
      return startChildAudioProcess(child, adapterId, hciNode, ubtNode, addrStr, req, paths, verbose);
    }

    std::array<std::int32_t, 3> startAudioSessionChildren(
        HelperAudioSession& session, std::string_view adapterId, std::string_view hciNode, std::string_view ubtNode,
        std::string_view addrStr, const AudioSessionRequest& req, const HelperAudioPaths& paths, bool verbose
    ) {
      reapExitedAudioChildren(session);
      if (req.profile == AudioProfile::Off) {
        stopAllAudioChildren(session, paths.stateFilePath, verbose);
        return {0, 0, 0};
      }

      if (session.a2dpChild.pid > 0
          && (session.a2dpChild.adapterId != adapterId || session.a2dpChild.addr != addrStr)) {
        stopChildAudioProcess(session.a2dpChild, verbose);
      }
      if (session.hfpChild.pid > 0 && (session.hfpChild.adapterId != adapterId || session.hfpChild.addr != addrStr)) {
        stopChildAudioProcess(session.hfpChild, verbose);
      }

      const bool wantA2dp = req.enableA2dp || req.profile == AudioProfile::A2dpSink;
      const bool wantHfp = req.enableHfp || req.profile == AudioProfile::HfpHf;
      if (!wantA2dp) {
        stopChildAudioProcess(session.a2dpChild, verbose);
      }
      if (!wantHfp) {
        stopChildAudioProcess(session.hfpChild, verbose);
      }

      session.activeProfile = req.profile;

      auto ensureA2dpStandbyOrSuspend = [&]() {
        if (!wantA2dp || req.profile != AudioProfile::HfpHf) {
          return;
        }
        if (!isChildAliveForTarget(session.a2dpChild, adapterId, addrStr)) {
          AudioSessionRequest a2dpReq{};
          a2dpReq.profile = AudioProfile::A2dpSink;
          a2dpReq.codec = AudioCodec::Aac;
          a2dpReq.quality = req.quality;
          a2dpReq.sampleRate = 48000U;
          a2dpReq.enableA2dp = true;
          a2dpReq.enableHfp = wantHfp;
          const auto r =
              startChildAudioProcess(session.a2dpChild, adapterId, hciNode, ubtNode, addrStr, a2dpReq, paths, verbose);
          if (r[0] != 0 && verbose) {
            (void)std::fprintf(
                stderr, "bsdbluezd[%.*s]: concurrent bta2dpd start skipped/failed (err=%d)\n",
                static_cast<int>(adapterId.size()), adapterId.data(), r[2]
            );
            (void)std::fflush(stderr);
          }
        }
        if (isChildAliveForTarget(session.a2dpChild, adapterId, addrStr) && session.a2dpChild.ctrlFd >= 0) {
          std::string reply;
          (void)sendChildCtrlCommand(session.a2dpChild, "SUSPEND\n", reply, 2000);
        }
      };

      auto ensureHfpStandbyOrSuspend = [&]() {
        if (!wantHfp || req.profile != AudioProfile::A2dpSink) {
          return;
        }
        if (!isChildAliveForTarget(session.hfpChild, adapterId, addrStr)) {
          AudioSessionRequest hfpReq{};
          hfpReq.profile = AudioProfile::HfpHf;
          hfpReq.codec = AudioCodec::None;
          hfpReq.quality = req.quality;
          hfpReq.sampleRate = 16000U;
          hfpReq.enableA2dp = wantA2dp;
          hfpReq.enableHfp = true;
          const auto r =
              startChildAudioProcess(session.hfpChild, adapterId, hciNode, ubtNode, addrStr, hfpReq, paths, verbose);
          if (r[0] != 0 && verbose) {
            (void)std::fprintf(
                stderr, "bsdbluezd[%.*s]: concurrent bthfpd start skipped/failed (err=%d)\n",
                static_cast<int>(adapterId.size()), adapterId.data(), r[2]
            );
            (void)std::fflush(stderr);
          }
        }
        if (isChildAliveForTarget(session.hfpChild, adapterId, addrStr) && session.hfpChild.ctrlFd >= 0) {
          std::string reply;
          (void)sendChildCtrlCommand(session.hfpChild, "SUSPEND\n", reply, 3500);
        }
      };

      // Suspend the outgoing profile helper first so radio / USB ISOC resources are
      // cleanly quiesced before resuming or starting the target profile helper.
      if (req.profile == AudioProfile::A2dpSink) {
        ensureHfpStandbyOrSuspend();
      } else if (req.profile == AudioProfile::HfpHf) {
        ensureA2dpStandbyOrSuspend();
      }

      if (wantA2dp && req.profile == AudioProfile::A2dpSink) {
        if (!isChildAliveForTarget(session.a2dpChild, adapterId, addrStr)) {
          AudioSessionRequest a2dpReq{};
          a2dpReq.profile = AudioProfile::A2dpSink;
          a2dpReq.codec = (req.codec != AudioCodec::None) ? req.codec : AudioCodec::Aac;
          a2dpReq.quality = req.quality;
          a2dpReq.sampleRate = (req.sampleRate != 0U) ? req.sampleRate : 48000U;
          a2dpReq.enableA2dp = true;
          a2dpReq.enableHfp = wantHfp;
          const auto r =
              startChildAudioProcess(session.a2dpChild, adapterId, hciNode, ubtNode, addrStr, a2dpReq, paths, verbose);
          if (r[0] != 0) {
            stopAllAudioChildren(session, paths.stateFilePath, verbose);
            return r;
          }
        } else {
          bool resumed = true;
          if (session.a2dpChild.ctrlFd >= 0) {
            std::string reply;
            resumed = sendChildCtrlCommand(session.a2dpChild, "RESUME\n", reply, 1500);
          }
          if (!resumed) {
            AudioSessionRequest a2dpReq = req;
            a2dpReq.profile = AudioProfile::A2dpSink;
            a2dpReq.codec = (req.codec != AudioCodec::None) ? req.codec : AudioCodec::Aac;
            a2dpReq.sampleRate = (req.sampleRate != 0U) ? req.sampleRate : 48000U;
            a2dpReq.enableA2dp = true;
            a2dpReq.enableHfp = wantHfp;
            const auto r =
                startChildAudioProcess(session.a2dpChild, adapterId, hciNode, ubtNode, addrStr, a2dpReq, paths, verbose);
            if (r[0] != 0) {
              return r;
            }
          } else {
            const bool needCodecUpdate =
                (req.codec != AudioCodec::None && req.codec != session.a2dpChild.codec)
                || req.quality != session.a2dpChild.quality
                || (req.sampleRate != 0U && req.sampleRate != session.a2dpChild.sampleRate);
            if (needCodecUpdate) {
              AudioSessionRequest a2dpReq = req;
              a2dpReq.profile = AudioProfile::A2dpSink;
              const auto r = switchA2dpChildAudioCodec(
                  session.a2dpChild, adapterId, hciNode, ubtNode, addrStr, a2dpReq, paths, verbose
              );
              if (r[0] != 0) {
                return r;
              }
            }
          }
        }
      }

      if (wantHfp && req.profile == AudioProfile::HfpHf) {
        if (!isChildAliveForTarget(session.hfpChild, adapterId, addrStr)) {
          AudioSessionRequest hfpReq{};
          hfpReq.profile = AudioProfile::HfpHf;
          hfpReq.codec = req.codec;
          hfpReq.quality = req.quality;
          hfpReq.sampleRate = (req.sampleRate != 0U) ? req.sampleRate : 16000U;
          hfpReq.enableA2dp = wantA2dp;
          hfpReq.enableHfp = true;
          const auto r =
              startChildAudioProcess(session.hfpChild, adapterId, hciNode, ubtNode, addrStr, hfpReq, paths, verbose);
          if (r[0] != 0) {
            stopAllAudioChildren(session, paths.stateFilePath, verbose);
            return r;
          }
        } else {
          bool resumed = true;
          if (session.hfpChild.ctrlFd >= 0) {
            std::string reply;
            resumed = sendChildCtrlCommand(session.hfpChild, "RESUME\n", reply, 1500);
          }
          if (!resumed) {
            AudioSessionRequest hfpReq = req;
            hfpReq.profile = AudioProfile::HfpHf;
            hfpReq.sampleRate = (req.sampleRate != 0U) ? req.sampleRate : 16000U;
            hfpReq.enableA2dp = wantA2dp;
            hfpReq.enableHfp = true;
            const auto r =
                startChildAudioProcess(session.hfpChild, adapterId, hciNode, ubtNode, addrStr, hfpReq, paths, verbose);
            if (r[0] != 0) {
              return r;
            }
          } else if (req.codec != AudioCodec::None && req.codec != session.hfpChild.codec) {
            AudioSessionRequest hfpReq = req;
            hfpReq.profile = AudioProfile::HfpHf;
            const auto r = switchChildAudioCodec(
                session.hfpChild, adapterId, hciNode, ubtNode, addrStr, hfpReq, paths, verbose
            );
            if (r[0] != 0) {
              return r;
            }
          }
        }
      }

      return {0, 0, 0};
    }

    std::array<std::int32_t, 3> switchSessionAudioCodec(
        HelperAudioSession& session, std::string_view adapterId, std::string_view hciNode, std::string_view ubtNode,
        std::string_view addrStr, const AudioSessionRequest& req, const HelperAudioPaths& paths, bool verbose
    ) {
      reapExitedAudioChildren(session);
      if (req.profile == AudioProfile::Off) {
        return {1, static_cast<std::int32_t>(BluezError::NotSupported), EINVAL};
      }
      session.activeProfile = req.profile;
      if (req.profile == AudioProfile::A2dpSink) {
        AudioSessionRequest a2dpReq = req;
        a2dpReq.profile = AudioProfile::A2dpSink;
        return switchA2dpChildAudioCodec(
            session.a2dpChild, adapterId, hciNode, ubtNode, addrStr, a2dpReq, paths, verbose
        );
      }
      if (req.profile == AudioProfile::HfpHf) {
        AudioSessionRequest hfpReq = req;
        hfpReq.profile = AudioProfile::HfpHf;
        return switchChildAudioCodec(session.hfpChild, adapterId, hciNode, ubtNode, addrStr, hfpReq, paths, verbose);
      }
      return {1, static_cast<std::int32_t>(BluezError::NotSupported), EINVAL};
    }

    int
    runNetgraphHelperLoop(int sockFd, IFreeBsdBtSyscalls& sys, const HelperAudioPaths& paths, bool verbose) noexcept {
      std::map<std::int32_t, int> heldFds;
      std::int32_t nextToken = 1;
      HelperAudioSession audioSession{};

      std::array<int, 2> sigPipe{-1, -1};
      const bool haveSigPipe = (::pipe2(sigPipe.data(), O_CLOEXEC | O_NONBLOCK) == 0);
      if (haveSigPipe) {
        g_helperSigchldFd = sigPipe[1];
        struct sigaction sa{};
        sa.sa_handler = onHelperSigchld;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
        (void)::sigaction(SIGCHLD, &sa, nullptr);
      }

      for (;;) {
        reapExitedAudioChildren(audioSession);
        std::array<pollfd, 2> pfds{};
        nfds_t nfds = 1U;
        pfds[0] = pollfd{.fd = sockFd, .events = POLLIN, .revents = 0};
        if (haveSigPipe) {
          pfds[1] = pollfd{.fd = sigPipe[0], .events = POLLIN, .revents = 0};
          nfds = 2U;
        }
        const bool anyChildRunning = (audioSession.a2dpChild.pid > 0 || audioSession.hfpChild.pid > 0);
        const int timeoutMs = (!haveSigPipe && anyChildRunning) ? 200 : -1;
        const int pr = ::poll(pfds.data(), nfds, timeoutMs);
        if (pr < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (haveSigPipe && (static_cast<unsigned>(pfds[1].revents) & static_cast<unsigned>(POLLIN)) != 0U) {
          std::array<std::uint8_t, 64> drain{};
          while (::read(sigPipe[0], drain.data(), drain.size()) > 0) {
          }
          reapExitedAudioChildren(audioSession);
        }
        if ((static_cast<unsigned>(pfds[0].revents) & static_cast<unsigned>(POLLIN | POLLERR | POLLHUP)) == 0U) {
          continue;
        }

        std::uint8_t op = 0U;
        if (!readExactFd(sockFd, &op, sizeof(op))) {
          break;
        }
        if (op == kHelperOpOpenL2capHold) {
          std::array<std::uint8_t, 12> addrs{};
          if (!readExactFd(sockFd, addrs.data(), addrs.size())) {
            break;
          }
          const BdAddr local = BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6>(addrs.data(), 6U));
          const BdAddr remote = BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6>(addrs.data() + 6U, 6U));
          auto r = sys.openL2capHoldSocket(local, remote);
          std::array<std::int32_t, 3> reply{0, 0, 0};
          if (r.has_value()) {
            const std::int32_t tok = nextToken++;
            heldFds.emplace(tok, *r);
            reply[0] = 0;
            reply[1] = tok;
            reply[2] = 0;
          } else {
            reply[0] = 1;
            reply[1] = static_cast<std::int32_t>(r.error().code);
            reply[2] = r.error().errnum;
          }
          if (!writeAllFd(sockFd, reply.data(), sizeof(reply))) {
            break;
          }
        } else if (op == kHelperOpCloseL2capHold) {
          std::int32_t tok = 0;
          if (!readExactFd(sockFd, &tok, sizeof(tok))) {
            break;
          }
          if (const auto hit = heldFds.find(tok); hit != heldFds.end()) {
            sys.closeL2capSocket(hit->second);
            heldFds.erase(hit);
          }
          const std::int32_t ok = 0;
          if (!writeAllFd(sockFd, &ok, sizeof(ok))) {
            break;
          }
        } else if (op == kHelperOpQuerySdp) {
          std::array<std::uint8_t, 12> addrs{};
          if (!readExactFd(sockFd, addrs.data(), addrs.size())) {
            break;
          }
          const BdAddr local = BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6>(addrs.data(), 6U));
          const BdAddr remote = BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6>(addrs.data() + 6U, 6U));
          const auto uuids = sys.querySdpUuids(local, remote);
          const auto count = static_cast<std::uint32_t>(uuids.size());
          if (!writeAllFd(sockFd, &count, sizeof(count))) {
            break;
          }
          bool writeFailed = false;
          for (const auto& u : uuids) {
            const auto ulen = static_cast<std::uint16_t>(std::min<std::size_t>(u.size(), 64U));
            if (!writeAllFd(sockFd, &ulen, sizeof(ulen)) || (ulen > 0U && !writeAllFd(sockFd, u.data(), ulen))) {
              writeFailed = true;
              break;
            }
          }
          if (writeFailed) {
            break;
          }
        } else if (op == kHelperOpStartAudio || op == kHelperOpSwitchCodec) {
          std::array<std::uint8_t, 21> hdr{};
          if (!readExactFd(sockFd, hdr.data(), hdr.size())) {
            break;
          }
          const bool vFlag = hdr[0] != 0U;
          const std::uint8_t enableFlags = hdr[1];
          AudioSessionRequest req{};
          req.enableA2dp = (enableFlags & 1U) != 0U;
          req.enableHfp = (enableFlags & 2U) != 0U;
          req.profile = static_cast<AudioProfile>(hdr[2]);
          req.codec = static_cast<AudioCodec>(hdr[3]);
          req.quality = static_cast<AudioQuality>(hdr[4]);
          std::memcpy(&req.sampleRate, hdr.data() + 5U, sizeof(req.sampleRate));
          const std::size_t adLen = (static_cast<std::size_t>(hdr[9]) << 8U) | hdr[10];
          const std::size_t hciLen = (static_cast<std::size_t>(hdr[11]) << 8U) | hdr[12];
          const std::size_t ubtLen = (static_cast<std::size_t>(hdr[13]) << 8U) | hdr[14];
          const BdAddr remote = BdAddr::fromLittleEndian(std::span<const std::uint8_t, 6>(hdr.data() + 15U, 6U));
          std::string adapterStr(adLen, '\0');
          std::string hciStr(hciLen, '\0');
          std::string ubtStr(ubtLen, '\0');
          if ((adLen > 0U && !readExactFd(sockFd, adapterStr.data(), adLen))
              || (hciLen > 0U && !readExactFd(sockFd, hciStr.data(), hciLen))
              || (ubtLen > 0U && !readExactFd(sockFd, ubtStr.data(), ubtLen))) {
            break;
          }
          const auto reply = (op == kHelperOpSwitchCodec)
              ? switchSessionAudioCodec(
                    audioSession, adapterStr, hciStr, ubtStr, remote.toString(), req, paths, verbose || vFlag
                )
              : startAudioSessionChildren(
                    audioSession, adapterStr, hciStr, ubtStr, remote.toString(), req, paths, verbose || vFlag
                );
          if (!writeAllFd(sockFd, reply.data(), sizeof(reply))) {
            break;
          }
        } else if (op == kHelperOpStopAudio) {
          std::array<std::uint8_t, 6> rbytes{};
          if (!readExactFd(sockFd, rbytes.data(), rbytes.size())) {
            break;
          }
          reapExitedAudioChildren(audioSession);
          const BdAddr remote = BdAddr::fromLittleEndian(rbytes);
          if (remote.isZero()) {
            stopAllAudioChildren(audioSession, paths.stateFilePath, verbose);
          } else {
            stopMatchingAudioChildren(audioSession, remote.toString(), verbose);
          }
          const std::int32_t ok = 0;
          if (!writeAllFd(sockFd, &ok, sizeof(ok))) {
            break;
          }
        } else if (op == kHelperOpQueryAudioStatus) {
          std::uint16_t adLen = 0U;
          if (!readExactFd(sockFd, &adLen, sizeof(adLen))) {
            break;
          }
          const std::size_t boundedAdLen = std::min<std::size_t>(adLen, 64U);
          std::string adapterStr(boundedAdLen, '\0');
          if (boundedAdLen > 0U && !readExactFd(sockFd, adapterStr.data(), boundedAdLen)) {
            break;
          }
          const AudioRuntimeStatus st = buildSessionRuntimeStatus(audioSession, adapterStr);
          std::array<std::uint8_t, 16> hdr{};
          hdr[0] = st.running ? 1U : 0U;
          hdr[1] = static_cast<std::uint8_t>(st.profile);
          hdr[2] = static_cast<std::uint8_t>(st.codec);
          hdr[3] = st.channels;
          std::memcpy(hdr.data() + 4U, &st.sampleRate, sizeof(st.sampleRate));
          const auto addrLen = static_cast<std::uint16_t>(std::min<std::size_t>(st.addr.size(), 64U));
          hdr[8] = static_cast<std::uint8_t>((addrLen >> 8U) & 0xFFU);
          hdr[9] = static_cast<std::uint8_t>(addrLen & 0xFFU);
          if (!writeAllFd(sockFd, hdr.data(), hdr.size())
              || (addrLen > 0U && !writeAllFd(sockFd, st.addr.data(), addrLen))) {
            break;
          }
        } else {
          break;
        }
      }

      if (haveSigPipe) {
        struct sigaction saDfl{};
        saDfl.sa_handler = SIG_DFL;
        sigemptyset(&saDfl.sa_mask);
        (void)::sigaction(SIGCHLD, &saDfl, nullptr);
        g_helperSigchldFd = -1;
        (void)::close(sigPipe[0]);
        (void)::close(sigPipe[1]);
      }

      stopAllAudioChildren(audioSession, paths.stateFilePath, verbose);
      for (const auto& [tok, lfd] : heldFds) {
        (void)tok;
        sys.closeL2capSocket(lfd);
      }
      heldFds.clear();
      return 0;
    }
#endif

  } // namespace

  std::unique_ptr<IFreeBsdBtSyscalls> createPlatformBtSyscalls() {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    return std::make_unique<RealFreeBsdBtSyscalls>();
#else
    return std::make_unique<StubFreeBsdBtSyscalls>();
#endif
  }

  struct FreeBsdNetgraphBackend::AudioSessionImpl {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    HelperAudioSession session;
#endif
  };

  FreeBsdNetgraphBackend::FreeBsdNetgraphBackend(
      IFreeBsdBtSyscalls& syscalls, std::string adapterPrefix, bool disableHotplugAfterSandbox, bool verbose
  )
      : m_sys(syscalls), m_adapterPrefix(std::move(adapterPrefix)), m_disableHotplug(disableHotplugAfterSandbox),
        m_verbose(verbose), m_audioSession(std::make_unique<AudioSessionImpl>()) {}

  FreeBsdNetgraphBackend::~FreeBsdNetgraphBackend() {
    stopAudioSession("", BdAddr{});
    closeSdpSockets();
    for (const auto& [id, ad] : m_openAdapters) {
      for (const auto& [addr, lfd] : ad.l2capHoldFds) {
        closeHoldHandle(lfd);
      }
      if (ad.fd >= 0) {
        m_sys.closeHciSocket(ad.fd);
      }
    }
    m_openAdapters.clear();
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      (void)::close(m_helperFd);
      m_helperFd = -1;
    }
    if (m_helperPid > 0) {
      int st = 0;
      (void)::waitpid(static_cast<pid_t>(m_helperPid), &st, 0);
      m_helperPid = -1;
    }
#endif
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
    for (const auto& conn : kit->second.activeConnections) {
      if (conn.handle != 0U) {
        ad.handleToAddr[conn.handle] = conn.address.toString();
      }
    }
    m_openAdapters.emplace(ad.adapterId, ad);
    ensureSdpListener();

    // Enable RSSI + EIR inquiry results (mode 0x02) best-effort.
    std::ignore = m_sys.writeHciPacket(ad.fd, hci::buildWriteUint8Cmd(hci::kOpWriteInquiryMode, 0x02U));
    // Raise BR/EDR Page Timeout to 10.24s (0x4000 * 0.625ms) best-effort.
    std::ignore = m_sys.writeHciPacket(ad.fd, hci::buildWritePageTimeoutCmd(0x4000U));
    return {};
  }

  void FreeBsdNetgraphBackend::closeAdapter(std::string_view adapterId) {
    stopAudioSession(adapterId, BdAddr{});
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it != m_openAdapters.end()) {
      for (const auto& [addr, lfd] : it->second.l2capHoldFds) {
        closeHoldHandle(lfd);
      }
      if (it->second.fd >= 0) {
        m_sys.closeHciSocket(it->second.fd);
      }
      m_openAdapters.erase(it);
    }
    if (m_openAdapters.empty()) {
      closeSdpSockets();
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
    auto res = updateScanEnable(it->second);
    if (res.has_value()) {
      if (powered) {
        // Raise BR/EDR Page Timeout to 10.24s (0x4000 * 0.625ms) best-effort.
        std::ignore = m_sys.writeHciPacket(it->second.fd, hci::buildWritePageTimeoutCmd(0x4000U));
      } else {
        for (const auto& [addrKey, lfd] : it->second.l2capHoldFds) {
          closeHoldHandle(lfd);
        }
        it->second.l2capHoldFds.clear();
      }
    }
    return res;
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
    auto& ad = it->second;
    const std::string addrKey = addr.toString();
    if (const auto holdIt = ad.l2capHoldFds.find(addrKey); holdIt != ad.l2capHoldFds.end()) {
      closeHoldHandle(holdIt->second);
      ad.l2capHoldFds.erase(holdIt);
    }
    const auto l2 = openHoldHandle(ad.localAddr, addr);
    if (l2.has_value()) {
      ad.l2capHoldFds.emplace(addrKey, *l2);
      if (m_verbose) {
        (void)std::fprintf(
            stderr, "bsdbluezd[%s]: opened L2CAP hold socket fd=%d to %s\n", ad.adapterId.c_str(), *l2, addrKey.c_str()
        );
        (void)std::fflush(stderr);
      }
      return {};
    }
    if (l2.error().code != BluezError::NotSupported) {
      if (m_verbose) {
        (void)std::fprintf(
            stderr, "bsdbluezd[%s]: L2CAP hold connect to %s failed: %s\n", ad.adapterId.c_str(), addrKey.c_str(),
            l2.error().message.c_str()
        );
        (void)std::fflush(stderr);
      }
      return std::unexpected(l2.error());
    }
    return m_sys.writeHciPacket(ad.fd, hci::buildCreateConnectionCmd(addr, 0x01U));
  }

  void FreeBsdNetgraphBackend::cancelConnect(std::string_view adapterId, const BdAddr& addr) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return;
    }
    releaseL2capHold(it->second, addr.toString());
  }

  Result<void> FreeBsdNetgraphBackend::disconnectDevice(std::string_view adapterId, std::uint16_t handle) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not open");
    }
    auto& ad = it->second;
    if (const auto hit = ad.handleToAddr.find(handle); hit != ad.handleToAddr.end()) {
      if (const auto fit = ad.l2capHoldFds.find(hit->second); fit != ad.l2capHoldFds.end()) {
        closeHoldHandle(fit->second);
        ad.l2capHoldFds.erase(fit);
      }
      ad.handleToAddr.erase(hit);
    }
    return m_sys.writeHciPacket(ad.fd, hci::buildDisconnectCmd(handle, 0x13U));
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

  Result<int> FreeBsdNetgraphBackend::prepareForSandbox() {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      return m_helperFd;
    }
    std::array<int, 2> sv{-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv.data()) < 0) {
      const int err = errno;
      return makeError(BluezError::Failed, "socketpair(helper) failed: " + std::string(std::strerror(err)), err);
    }
    const pid_t child = ::fork();
    if (child < 0) {
      const int err = errno;
      (void)::close(sv[0]);
      (void)::close(sv[1]);
      return makeError(BluezError::Failed, "fork(helper) failed: " + std::string(std::strerror(err)), err);
    }
    if (child == 0) {
      (void)::close(sv[0]);
      if (sv[1] != 3) {
        if (::dup2(sv[1], 3) < 0) {
          ::_exit(127);
        }
        (void)::close(sv[1]);
      }
      ::closefrom(4);
      const HelperAudioPaths paths{
          .stateFilePath = m_a2dpStateFile,
          .a2dpBin = m_a2dpDaemonBin,
          .hfpBin = m_hfpDaemonBin,
      };
      const int rc = runNetgraphHelperLoop(3, m_sys, paths, m_verbose);
      ::_exit(rc);
    }
    (void)::close(sv[1]);
    m_helperFd = sv[0];
    m_helperPid = static_cast<std::int64_t>(child);
    return m_helperFd;
#else
    (void)m_helperPid;
    return m_helperFd;
#endif
  }

  Result<int> FreeBsdNetgraphBackend::openHoldHandle(const BdAddr& localAddr, const BdAddr& remoteAddr) {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      const auto localLe = localAddr.toLittleEndian();
      const auto remoteLe = remoteAddr.toLittleEndian();
      std::array<std::uint8_t, 13> req{};
      req[0] = kHelperOpOpenL2capHold;
      std::memcpy(req.data() + 1U, localLe.data(), 6U);
      std::memcpy(req.data() + 7U, remoteLe.data(), 6U);
      std::array<std::int32_t, 3> reply{};
      if (!writeAllFd(m_helperFd, req.data(), req.size()) || !readExactFd(m_helperFd, reply.data(), sizeof(reply))) {
        return makeError(BluezError::Failed, "L2CAP helper IPC failed", EIO);
      }
      if (reply[0] == 0) {
        return static_cast<int>(reply[1]);
      }
      return makeError(
          static_cast<BluezError>(reply[1]), "L2CAP hold failed: " + std::string(std::strerror(reply[2])), reply[2]
      );
    }
#endif
    return m_sys.openL2capHoldSocket(localAddr, remoteAddr);
  }

  void FreeBsdNetgraphBackend::closeHoldHandle(int handleOrFd) noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      std::array<std::uint8_t, 5> req{};
      req[0] = kHelperOpCloseL2capHold;
      const auto tok = static_cast<std::int32_t>(handleOrFd);
      std::memcpy(req.data() + 1U, &tok, sizeof(tok));
      std::int32_t ok = 0;
      if (writeAllFd(m_helperFd, req.data(), req.size())) {
        (void)readExactFd(m_helperFd, &ok, sizeof(ok));
      }
      return;
    }
#endif
    m_sys.closeL2capSocket(handleOrFd);
  }

  void FreeBsdNetgraphBackend::ensureL2capHold(OpenAdapter& ad, const BdAddr& addr) noexcept {
    const std::string addrKey = addr.toString();
    if (ad.l2capHoldFds.contains(addrKey)) {
      return;
    }
    const auto l2 = openHoldHandle(ad.localAddr, addr);
    if (l2.has_value()) {
      ad.l2capHoldFds.emplace(addrKey, *l2);
      if (m_verbose) {
        (void)std::fprintf(
            stderr, "bsdbluezd[%s]: opened L2CAP hold socket fd=%d to %s\n", ad.adapterId.c_str(), *l2, addrKey.c_str()
        );
        (void)std::fflush(stderr);
      }
    }
  }

  void FreeBsdNetgraphBackend::releaseL2capHold(OpenAdapter& ad, const std::string& addrKey) noexcept {
    if (const auto fit = ad.l2capHoldFds.find(addrKey); fit != ad.l2capHoldFds.end()) {
      const int lfd = fit->second;
      closeHoldHandle(lfd);
      ad.l2capHoldFds.erase(fit);
      if (m_verbose) {
        (void)std::fprintf(
            stderr, "bsdbluezd[%s]: released L2CAP hold socket fd=%d for %s\n", ad.adapterId.c_str(), lfd,
            addrKey.c_str()
        );
        (void)std::fflush(stderr);
      }
    }
  }

  bool FreeBsdNetgraphBackend::hasL2capHold(std::string_view adapterId, const BdAddr& addr) const noexcept {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return false;
    }
    return it->second.l2capHoldFds.contains(addr.toString());
  }

  void FreeBsdNetgraphBackend::setA2dpStateFilePath(std::string path) { m_a2dpStateFile = std::move(path); }

  void FreeBsdNetgraphBackend::setAudioDaemonPathsForTest(std::string a2dpBin, std::string hfpBin) {
    m_a2dpDaemonBin = std::move(a2dpBin);
    m_hfpDaemonBin = std::move(hfpBin);
  }

  std::optional<AudioRuntimeStatus> FreeBsdNetgraphBackend::parseA2dpStateContent(std::string_view content) {
    AudioRuntimeStatus out{};
    out.profile = AudioProfile::A2dpSink;
    bool sawAny = false;
    std::size_t pos = 0U;
    while (pos <= content.size()) {
      const std::size_t nl = content.find('\n', pos);
      const std::string_view rawLine =
          (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
      const std::string_view line = trimAscii(rawLine);
      if (!line.empty() && line.front() != '#') {
        if (const std::size_t eq = line.find('='); eq != std::string_view::npos) {
          const std::string_view key = trimAscii(line.substr(0U, eq));
          const std::string_view val = trimAscii(line.substr(eq + 1U));
          if (key == "codec") {
            if (const auto parsed = parseAudioCodec(lowerAscii(val));
                parsed.has_value() && (*parsed == AudioCodec::Aac || *parsed == AudioCodec::Sbc)) {
              out.codec = *parsed;
              sawAny = true;
            }
          } else if (key == "sample_rate") {
            std::uint32_t rate = 0U;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), rate);
            if (ec == std::errc{} && ptr == val.data() + val.size() && rate >= 8000U && rate <= 384000U) {
              out.sampleRate = rate;
              sawAny = true;
            }
          } else if (key == "channels") {
            std::uint8_t ch = 0U;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), ch);
            if (ec == std::errc{} && ptr == val.data() + val.size() && ch >= 1U && ch <= 8U) {
              out.channels = ch;
              sawAny = true;
            }
          }
        }
      }
      if (nl == std::string_view::npos) {
        break;
      }
      pos = nl + 1U;
    }
    if (!sawAny) {
      return std::nullopt;
    }
    return out;
  }

  std::vector<std::string> FreeBsdNetgraphBackend::buildAudioDaemonArgs(
      std::string_view hciNode, std::string_view ubtNode, std::string_view addrStr, const AudioSessionRequest& request,
      bool verbose, std::string_view stateFilePath, std::string_view a2dpBin, std::string_view hfpBin
  ) {
    if (request.profile == AudioProfile::A2dpSink) {
      const std::string codecStr = (request.codec == AudioCodec::Sbc) ? "sbc" : "aac";
      const std::string qualStr = audioQualityToString(request.quality);
      const std::uint32_t rate =
          (request.sampleRate == 44100U || request.sampleRate == 48000U) ? request.sampleRate : 48000U;
      const std::string_view binPath = a2dpBin.empty() ? std::string_view("/usr/local/sbin/bta2dpd") : a2dpBin;
      std::vector<std::string> args{
          std::string(binPath),
          "-f",
          "-u",
          std::string(hciNode),
          "-d",
          std::string(addrStr),
          "-c",
          codecStr,
          "-q",
          qualStr,
          "-r",
          std::to_string(rate),
          "-n",
          "dsp.bta2dp",
      };
      if (!stateFilePath.empty()) {
        args.emplace_back("-s");
        args.emplace_back(stateFilePath);
      }
      if (verbose) {
        args.emplace_back("-v");
      }
      return args;
    }
    if (request.profile == AudioProfile::HfpHf) {
      std::string codecStr = "auto";
      if (request.codec == AudioCodec::Msbc) {
        codecStr = "msbc";
      } else if (request.codec == AudioCodec::Cvsd) {
        codecStr = "cvsd";
      }
      const std::string_view binPath = hfpBin.empty() ? std::string_view("/usr/local/sbin/bthfpd") : hfpBin;
      std::vector<std::string> args{
          std::string(binPath),
          "-f",
          "-u",
          std::string(hciNode),
          "-b",
          std::string(ubtNode),
          "-d",
          std::string(addrStr),
          "-p",
          "auto",
          "-c",
          codecStr,
          "-n",
          "dsp.bthfp",
      };
      if (verbose) {
        args.emplace_back("-v");
      }
      return args;
    }
    return {};
  }

  std::vector<std::string> FreeBsdNetgraphBackend::querySdpUuids(std::string_view adapterId, const BdAddr& addr) {
    const auto it = m_openAdapters.find(std::string(adapterId));
    if (it == m_openAdapters.end()) {
      return {};
    }
    // Release any PSM=SDP L2CAP hold socket before libsdp opens its own SDP client channel.
    releaseL2capHold(it->second, addr.toString());
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      const auto localLe = it->second.localAddr.toLittleEndian();
      const auto remoteLe = addr.toLittleEndian();
      std::array<std::uint8_t, 13> req{};
      req[0] = kHelperOpQuerySdp;
      std::memcpy(req.data() + 1U, localLe.data(), 6U);
      std::memcpy(req.data() + 7U, remoteLe.data(), 6U);
      std::uint32_t count = 0U;
      if (!writeAllFd(m_helperFd, req.data(), req.size()) || !readExactFd(m_helperFd, &count, sizeof(count))) {
        return {};
      }
      std::vector<std::string> out;
      out.reserve(std::min<std::uint32_t>(count, 64U));
      for (std::uint32_t i = 0U; i < count; ++i) {
        std::uint16_t ulen = 0U;
        if (!readExactFd(m_helperFd, &ulen, sizeof(ulen))) {
          break;
        }
        std::string u(ulen, '\0');
        if (ulen > 0U && !readExactFd(m_helperFd, u.data(), ulen)) {
          break;
        }
        out.push_back(std::move(u));
      }
      return out;
    }
#endif
    return m_sys.querySdpUuids(it->second.localAddr, addr);
  }

  void FreeBsdNetgraphBackend::stopTrackedAudioProcesses(const BdAddr& addr) noexcept {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    auto& session = m_audioSession->session;
    if (addr.isZero()) {
      stopAllAudioChildren(session, m_a2dpStateFile, m_verbose);
    } else {
      stopMatchingAudioChildren(session, addr.toString(), m_verbose);
    }
#else
    (void)addr;
    (void)m_audioSession;
#endif
  }

  Result<void> FreeBsdNetgraphBackend::dispatchAudioHelperOp(
      std::uint8_t op, std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request
  ) {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    std::string addrStr = addr.toString();
    std::string hciNode = "ubt0hci";
    if (const auto ait = m_openAdapters.find(std::string(adapterId)); ait != m_openAdapters.end()) {
      if (!ait->second.netgraphNode.empty()) {
        hciNode = ait->second.netgraphNode;
      }
    } else if (
        const auto kit = m_knownAdapters.find(std::string(adapterId));
        kit != m_knownAdapters.end() && !kit->second.netgraphNode.empty()
    ) {
      hciNode = kit->second.netgraphNode;
    }
    std::string ubtNode = hciNode;
    if (ubtNode.ends_with("hci")) {
      ubtNode.resize(ubtNode.size() - 3U);
    }

    std::array<std::int32_t, 3> reply{0, 0, 0};
    if (m_helperFd >= 0) {
      const auto remoteLe = addr.toLittleEndian();
      const auto adLen = static_cast<std::uint16_t>(std::min<std::size_t>(adapterId.size(), 64U));
      const auto hciLen = static_cast<std::uint16_t>(std::min<std::size_t>(hciNode.size(), 64U));
      const auto ubtLen = static_cast<std::uint16_t>(std::min<std::size_t>(ubtNode.size(), 64U));
      std::array<std::uint8_t, 22> hdr{};
      hdr[0] = op;
      hdr[1] = m_verbose ? 1U : 0U;
      hdr[2] = static_cast<std::uint8_t>((request.enableA2dp ? 1U : 0U) | (request.enableHfp ? 2U : 0U));
      hdr[3] = static_cast<std::uint8_t>(request.profile);
      hdr[4] = static_cast<std::uint8_t>(request.codec);
      hdr[5] = static_cast<std::uint8_t>(request.quality);
      std::memcpy(hdr.data() + 6U, &request.sampleRate, sizeof(request.sampleRate));
      hdr[10] = static_cast<std::uint8_t>((adLen >> 8U) & 0xFFU);
      hdr[11] = static_cast<std::uint8_t>(adLen & 0xFFU);
      hdr[12] = static_cast<std::uint8_t>((hciLen >> 8U) & 0xFFU);
      hdr[13] = static_cast<std::uint8_t>(hciLen & 0xFFU);
      hdr[14] = static_cast<std::uint8_t>((ubtLen >> 8U) & 0xFFU);
      hdr[15] = static_cast<std::uint8_t>(ubtLen & 0xFFU);
      std::memcpy(hdr.data() + 16U, remoteLe.data(), 6U);
      if (!writeAllFd(m_helperFd, hdr.data(), hdr.size())
          || (adLen > 0U && !writeAllFd(m_helperFd, adapterId.data(), adLen))
          || (hciLen > 0U && !writeAllFd(m_helperFd, hciNode.data(), hciLen))
          || (ubtLen > 0U && !writeAllFd(m_helperFd, ubtNode.data(), ubtLen))
          || !readExactFd(m_helperFd, reply.data(), sizeof(reply))) {
        return makeError(BluezError::Failed, "audio helper IPC failed", EIO);
      }
    } else {
      const HelperAudioPaths paths{
          .stateFilePath = m_a2dpStateFile,
          .a2dpBin = m_a2dpDaemonBin,
          .hfpBin = m_hfpDaemonBin,
      };
      reply = (op == kHelperOpSwitchCodec)
          ? switchSessionAudioCodec(
                m_audioSession->session, adapterId, hciNode, ubtNode, addrStr, request, paths, m_verbose
            )
          : startAudioSessionChildren(
                m_audioSession->session, adapterId, hciNode, ubtNode, addrStr, request, paths, m_verbose
            );
    }

    if (reply[0] != 0) {
      return makeError(
          static_cast<BluezError>(reply[1]), "audio session operation failed: " + std::string(std::strerror(reply[2])),
          reply[2]
      );
    }
    return {};
#else
    (void)op;
    (void)adapterId;
    (void)addr;
    (void)request;
    (void)m_verbose;
    return {};
#endif
  }

  Result<void> FreeBsdNetgraphBackend::setAudioSession(
      std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request
  ) {
    if (request.profile == AudioProfile::Off) {
      if (const auto ait = m_openAdapters.find(std::string(adapterId)); ait != m_openAdapters.end()) {
        ensureL2capHold(ait->second, addr);
      }
      stopAudioSession(adapterId, addr);
      return {};
    }
    if (const auto ait = m_openAdapters.find(std::string(adapterId)); ait != m_openAdapters.end()) {
      releaseL2capHold(ait->second, addr.toString());
    }
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    return dispatchAudioHelperOp(kHelperOpStartAudio, adapterId, addr, request);
#else
    (void)adapterId;
    (void)addr;
    return {};
#endif
  }

  Result<void> FreeBsdNetgraphBackend::switchAudioCodec(
      std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request
  ) {
    if (request.profile == AudioProfile::Off) {
      return makeError(BluezError::NotSupported, "cannot switch codec when audio profile is off");
    }
    if (const auto ait = m_openAdapters.find(std::string(adapterId)); ait != m_openAdapters.end()) {
      releaseL2capHold(ait->second, addr.toString());
    }
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    return dispatchAudioHelperOp(kHelperOpSwitchCodec, adapterId, addr, request);
#else
    (void)adapterId;
    (void)addr;
    return {};
#endif
  }

  void FreeBsdNetgraphBackend::stopAudioSession(std::string_view /*adapterId*/, const BdAddr& addr) {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      const auto remoteLe = addr.toLittleEndian();
      std::array<std::uint8_t, 7> req{};
      req[0] = kHelperOpStopAudio;
      std::memcpy(req.data() + 1U, remoteLe.data(), 6U);
      std::int32_t ok = 0;
      if (writeAllFd(m_helperFd, req.data(), req.size())) {
        (void)readExactFd(m_helperFd, &ok, sizeof(ok));
      }
      return;
    }
    const std::string addrStr = addr.toString();
    const auto& session = m_audioSession->session;
    const bool hasMatchingChild = (session.a2dpChild.pid > 0 && (addr.isZero() || session.a2dpChild.addr == addrStr))
        || (session.hfpChild.pid > 0 && (addr.isZero() || session.hfpChild.addr == addrStr));
    if (hasMatchingChild) {
      stopTrackedAudioProcesses(addr);
    } else if (addr.isZero() && !m_a2dpStateFile.empty()) {
      (void)::unlink(m_a2dpStateFile.c_str());
    }
#else
    stopTrackedAudioProcesses(addr);
    if (addr.isZero() && !m_a2dpStateFile.empty()) {
      (void)::unlink(m_a2dpStateFile.c_str());
    }
#endif
  }

  std::optional<AudioRuntimeStatus> FreeBsdNetgraphBackend::queryAudioStatus(std::string_view adapterId) {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    if (m_helperFd >= 0) {
      const auto adLen = static_cast<std::uint16_t>(std::min<std::size_t>(adapterId.size(), 64U));
      std::array<std::uint8_t, 3> req{};
      req[0] = kHelperOpQueryAudioStatus;
      std::memcpy(req.data() + 1U, &adLen, sizeof(adLen));
      std::array<std::uint8_t, 16> hdr{};
      if (!writeAllFd(m_helperFd, req.data(), req.size())
          || (adLen > 0U && !writeAllFd(m_helperFd, adapterId.data(), adLen))
          || !readExactFd(m_helperFd, hdr.data(), hdr.size())) {
        return std::nullopt;
      }
      const auto addrLen =
          static_cast<std::uint16_t>((static_cast<unsigned>(hdr[8]) << 8U) | static_cast<unsigned>(hdr[9]));
      const std::size_t boundedAddrLen = std::min<std::size_t>(addrLen, 64U);
      std::string addr(boundedAddrLen, '\0');
      if (boundedAddrLen > 0U && !readExactFd(m_helperFd, addr.data(), boundedAddrLen)) {
        return std::nullopt;
      }
      AudioRuntimeStatus st{};
      st.running = (hdr[0] != 0U);
      st.profile = static_cast<AudioProfile>(hdr[1]);
      st.codec = static_cast<AudioCodec>(hdr[2]);
      st.channels = hdr[3];
      std::memcpy(&st.sampleRate, hdr.data() + 4U, sizeof(st.sampleRate));
      st.addr = std::move(addr);
      return st;
    }

    return buildSessionRuntimeStatus(m_audioSession->session, adapterId);
#else
    (void)adapterId;
    return std::nullopt;
#endif
  }

  void FreeBsdNetgraphBackend::ensureSdpListener() noexcept {
    if (m_sdpListenAttempted || m_sdpListenFd >= 0) {
      return;
    }
    m_sdpListenAttempted = true;
    auto sdpRes = m_sys.openSdpListener();
    if (sdpRes.has_value()) {
      m_sdpListenFd = *sdpRes;
      if (m_verbose) {
        (void)std::fprintf(stderr, "bsdbluezd: embedded SDP L2CAP PSM 1 listener active fd=%d\n", m_sdpListenFd);
        (void)std::fflush(stderr);
      }
      return;
    }
    if (sdpRes.error().errnum == EADDRINUSE) {
      (void)std::fprintf(
          stderr, "bsdbluezd: warning: SDP L2CAP PSM 1 listener disabled (%s — legacy sdpd running?)\n",
          sdpRes.error().message.c_str()
      );
      (void)std::fflush(stderr);
    } else if (m_verbose || sdpRes.error().code != BluezError::NotSupported) {
      (void)std::fprintf(
          stderr, "bsdbluezd: warning: SDP L2CAP PSM 1 listener unavailable: %s\n", sdpRes.error().message.c_str()
      );
      (void)std::fflush(stderr);
    }
  }

  void FreeBsdNetgraphBackend::closeSdpSockets() noexcept {
    for (const int cfd : m_sdpClientFds) {
      m_sys.closeSdpSocket(cfd);
    }
    m_sdpClientFds.clear();
    if (m_sdpListenFd >= 0) {
      m_sys.closeSdpSocket(m_sdpListenFd);
      m_sdpListenFd = -1;
    }
    m_sdpListenAttempted = false;
  }

  Result<void> FreeBsdNetgraphBackend::processSdpListenEvents() {
    constexpr std::size_t kMaxSdpClients = 16U;
    for (int i = 0; i < 16; ++i) {
      auto cfd = m_sys.acceptSdpClient(m_sdpListenFd);
      if (!cfd.has_value()) {
        return std::unexpected(cfd.error());
      }
      if (*cfd < 0) {
        break;
      }
      if (m_sdpClientFds.size() >= kMaxSdpClients) {
        m_sys.closeSdpSocket(*cfd);
        continue;
      }
      m_sdpClientFds.push_back(*cfd);
      if (m_verbose) {
        (void)std::fprintf(stderr, "bsdbluezd: accepted SDP client fd=%d\n", *cfd);
        (void)std::fflush(stderr);
      }
    }
    return {};
  }

  Result<void> FreeBsdNetgraphBackend::processSdpClientEvents(int clientFd) {
    for (int i = 0; i < 16; ++i) {
      auto pdu = m_sys.recvSdpPdu(clientFd);
      if (!pdu.has_value()) {
        m_sys.closeSdpSocket(clientFd);
        std::erase(m_sdpClientFds, clientFd);
        if (pdu.error().code == BluezError::DoesNotExist) {
          return {};
        }
        return std::unexpected(pdu.error());
      }
      if (pdu->empty()) {
        break;
      }
      const auto reply = m_sdpServer.handlePdu(*pdu);
      if (!reply.empty()) {
        if (auto sr = m_sys.sendSdpPdu(clientFd, reply); !sr.has_value()) {
          m_sys.closeSdpSocket(clientFd);
          std::erase(m_sdpClientFds, clientFd);
          return std::unexpected(sr.error());
        }
      }
    }
    return {};
  }

  std::vector<int> FreeBsdNetgraphBackend::eventFileDescriptors() const {
    std::vector<int> fds;
    fds.reserve(m_openAdapters.size() + (m_sdpListenFd >= 0 ? 1U : 0U) + m_sdpClientFds.size());
    for (const auto& [id, ad] : m_openAdapters) {
      if (ad.fd >= 0) {
        fds.push_back(ad.fd);
      }
    }
    if (m_sdpListenFd >= 0) {
      fds.push_back(m_sdpListenFd);
    }
    for (const int cfd : m_sdpClientFds) {
      if (cfd >= 0) {
        fds.push_back(cfd);
      }
    }
    return fds;
  }

  Result<void> FreeBsdNetgraphBackend::processEvents(int fd) {
    if (fd >= 0 && fd == m_sdpListenFd) {
      return processSdpListenEvents();
    }
    if (std::ranges::find(m_sdpClientFds, fd) != m_sdpClientFds.end()) {
      return processSdpClientEvents(fd);
    }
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
      if (const auto ev = hci::decodeHciEvent(*pkt); ev.has_value()) {
        if (m_verbose) {
          logDecodedHciEvent(adapterId, *ev);
        }
        if (const auto* cc = std::get_if<hci::EvtConnectionComplete>(&*ev);
            cc != nullptr && cc->linkType == hci::kLinkTypeAcl) {
          if (const auto ait = m_openAdapters.find(adapterId); ait != m_openAdapters.end()) {
            const std::string addrKey = cc->address.toString();
            if (cc->status == 0U) {
              ait->second.handleToAddr[cc->handle] = addrKey;
            } else if (const auto fit = ait->second.l2capHoldFds.find(addrKey); fit != ait->second.l2capHoldFds.end()) {
              closeHoldHandle(fit->second);
              ait->second.l2capHoldFds.erase(fit);
            }
          }
        } else if (
            const auto* dc = std::get_if<hci::EvtDisconnectionComplete>(&*ev); dc != nullptr && dc->status == 0U
        ) {
          if (const auto ait = m_openAdapters.find(adapterId); ait != m_openAdapters.end()) {
            if (const auto hit = ait->second.handleToAddr.find(dc->handle); hit != ait->second.handleToAddr.end()) {
              if (const auto fit = ait->second.l2capHoldFds.find(hit->second); fit != ait->second.l2capHoldFds.end()) {
                closeHoldHandle(fit->second);
                ait->second.l2capHoldFds.erase(fit);
              }
              ait->second.handleToAddr.erase(hit);
            }
          }
        }
        if (m_callback) {
          m_callback(adapterId, *ev);
        }
      }
    }
    return {};
  }

  void FreeBsdNetgraphBackend::setEventCallback(HciEventCallback callback) { m_callback = std::move(callback); }

} // namespace bsdbluezd

/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/sdp_server.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  class IFreeBsdBtSyscalls {
  public:
    virtual ~IFreeBsdBtSyscalls() = default;

    [[nodiscard]] virtual Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view prefix) = 0;
    [[nodiscard]] virtual Result<int> openHciSocket(std::string_view netgraphNode) = 0;
    virtual void closeHciSocket(int fd) noexcept = 0;
    [[nodiscard]] virtual Result<void> writeHciPacket(int fd, std::span<const std::uint8_t> pkt) = 0;
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> readHciPacket(int fd) = 0;
    [[nodiscard]] virtual std::vector<std::string> querySdpUuids(const BdAddr& localAddr, const BdAddr& remoteAddr) = 0;
    [[nodiscard]] virtual Result<int> openL2capHoldSocket(const BdAddr& /*localAddr*/, const BdAddr& /*remoteAddr*/) {
      return makeError(BluezError::NotSupported, "L2CAP socket not supported");
    }
    virtual void closeL2capSocket(int /*fd*/) noexcept {}
    [[nodiscard]] virtual Result<int> openSdpListener() {
      return makeError(BluezError::NotSupported, "SDP L2CAP listener not supported");
    }
    [[nodiscard]] virtual Result<int> acceptSdpClient(int /*listenFd*/) {
      return makeError(BluezError::NotSupported, "SDP accept not supported");
    }
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> recvSdpPdu(int /*clientFd*/) {
      return makeError(BluezError::NotSupported, "SDP recv not supported");
    }
    [[nodiscard]] virtual Result<void> sendSdpPdu(int /*clientFd*/, std::span<const std::uint8_t> /*pdu*/) {
      return makeError(BluezError::NotSupported, "SDP send not supported");
    }
    virtual void closeSdpSocket(int /*fd*/) noexcept {}
    [[nodiscard]] virtual Result<int> openL2capChannel(
        const BdAddr& /*localAddr*/, const BdAddr& /*remoteAddr*/, AddressType /*addressType*/, bool /*isBle*/,
        std::uint16_t /*psm*/, std::uint16_t /*cid*/
    ) {
      return makeError(BluezError::NotSupported, "L2CAP channel not supported");
    }
    [[nodiscard]] virtual Result<int> openL2capPsmListener(std::uint16_t /*psm*/) {
      return makeError(BluezError::NotSupported, "L2CAP PSM listener not supported");
    }
    [[nodiscard]] virtual Result<int> acceptL2capClient(int /*listenFd*/, BdAddr& /*outRemoteAddr*/) {
      return makeError(BluezError::NotSupported, "L2CAP accept not supported");
    }
    [[nodiscard]] virtual Result<bool> checkL2capConnected(int /*fd*/) { return true; }
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> recvL2capPacket(int /*fd*/) {
      return makeError(BluezError::NotSupported, "L2CAP recv not supported");
    }
    [[nodiscard]] virtual Result<void> sendL2capPacket(int /*fd*/, std::span<const std::uint8_t> /*data*/) {
      return makeError(BluezError::NotSupported, "L2CAP send not supported");
    }
    [[nodiscard]] virtual Result<int> openUinputDevice(const UinputDeviceConfig& /*cfg*/) {
      return makeError(BluezError::NotSupported, "uinput not supported");
    }
    [[nodiscard]] virtual Result<void> writeUinputEvents(int /*fd*/, std::span<const hid::EvdevEvent> /*events*/) {
      return {};
    }
    virtual void closeUinputDevice(int /*fd*/) noexcept {}
  };

  [[nodiscard]] std::unique_ptr<IFreeBsdBtSyscalls> createPlatformBtSyscalls();

  class FreeBsdNetgraphBackend final : public IAdapterBackend {
  public:
    FreeBsdNetgraphBackend(
        IFreeBsdBtSyscalls& syscalls, std::string adapterPrefix = "ubt", bool disableHotplugAfterSandbox = false,
        bool verbose = false
    );
    ~FreeBsdNetgraphBackend() override;

    FreeBsdNetgraphBackend(const FreeBsdNetgraphBackend&) = delete;
    FreeBsdNetgraphBackend& operator=(const FreeBsdNetgraphBackend&) = delete;
    FreeBsdNetgraphBackend(FreeBsdNetgraphBackend&&) = delete;
    FreeBsdNetgraphBackend& operator=(FreeBsdNetgraphBackend&&) = delete;

    [[nodiscard]] Result<std::vector<AdapterInfo>> enumerateAdapters() override;
    [[nodiscard]] Result<void> openAdapter(std::string_view adapterId) override;
    void closeAdapter(std::string_view adapterId) override;

    [[nodiscard]] Result<void> setPowered(std::string_view adapterId, bool powered) override;
    [[nodiscard]] Result<void> setDiscoverable(std::string_view adapterId, bool discoverable) override;
    [[nodiscard]] Result<void> setPairable(std::string_view adapterId, bool pairable) override;
    [[nodiscard]] Result<void> setLocalName(std::string_view adapterId, std::string_view alias) override;

    [[nodiscard]] Result<void> startDiscovery(std::string_view adapterId) override;
    [[nodiscard]] Result<void> stopDiscovery(std::string_view adapterId) override;

    [[nodiscard]] Result<void> connectDevice(std::string_view adapterId, const BdAddr& addr) override;
    void cancelConnect(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] Result<void> disconnectDevice(std::string_view adapterId, std::uint16_t handle) override;
    [[nodiscard]] Result<void> pairDevice(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] Result<void> cancelPairing(std::string_view adapterId, const BdAddr& addr) override;

    [[nodiscard]] Result<void> sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) override;
    [[nodiscard]] std::vector<std::string> querySdpUuids(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] Result<void>
    setAudioSession(std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request) override;
    [[nodiscard]] Result<void>
    switchAudioCodec(std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request) override;
    void stopAudioSession(std::string_view adapterId, const BdAddr& addr) override;
    [[nodiscard]] std::optional<AudioRuntimeStatus> queryAudioStatus(std::string_view adapterId) override;
    [[nodiscard]] bool hasL2capHold(std::string_view adapterId, const BdAddr& addr) const noexcept override;

    /// @brief Default state file path passed via `-s` to `bta2dpd`.
    static constexpr std::string_view kDefaultA2dpStateFile = "/var/run/bsdbluezd-a2dp.state";

    /// @brief Override the state file path passed via `-s` to `bta2dpd` (useful for tests).
    void setA2dpStateFilePath(std::string path);

    /// @brief Override the audio daemon executable paths (useful for tests).
    void setAudioDaemonPathsForTest(std::string a2dpBin, std::string hfpBin);

    /// @brief Parse `bta2dpd` state file content (`codec=...`, `sample_rate=...`, `channels=...`).
    [[nodiscard]] static std::optional<AudioRuntimeStatus> parseA2dpStateContent(std::string_view content);

    /// @brief Netgraph hook specification for plumbing `<hciNode>:sco` to `btsock_sco:<ubtNode>sco`.
    struct ScoNetgraphHookSpec {
      std::string hciPath;  ///< Target HCI Netgraph node path (`<hciNode>:`).
      std::string peerPath; ///< Peer Netgraph node path (`btsock_sco:`).
      std::string ourHook;  ///< Hook name on the HCI node (`sco`).
      std::string peerHook; ///< Hook name on `btsock_sco:` (`<ubtNode>sco`).
    };

    /// @brief Build a validated Netgraph SCO hook connection specification.
    [[nodiscard]] static std::optional<ScoNetgraphHookSpec>
    buildScoNetgraphHookSpec(std::string_view hciNode, std::string_view ubtNode);

    /// @brief Build argv vector for `/usr/local/sbin/bta2dpd` or `/usr/local/sbin/bthfpd`.
    [[nodiscard]] static std::vector<std::string> buildAudioDaemonArgs(
        std::string_view hciNode, std::string_view ubtNode, std::string_view addrStr,
        const AudioSessionRequest& request, bool verbose, std::string_view stateFilePath = kDefaultA2dpStateFile,
        std::string_view a2dpBin = "/usr/local/sbin/bta2dpd", std::string_view hfpBin = "/usr/local/sbin/bthfpd"
    );
    [[nodiscard]] std::vector<int> eventFileDescriptors() const override;
    [[nodiscard]] std::vector<int> writeEventFileDescriptors() const override;
    [[nodiscard]] Result<void> processEvents(int fd) override;
    [[nodiscard]] Result<void> processWriteEvents(int fd) override;

    [[nodiscard]] Result<int> openL2capChannel(
        std::string_view adapterId, const BdAddr& remoteAddr, AddressType addressType, bool isBle, std::uint16_t psm,
        std::uint16_t cid
    ) override;
    [[nodiscard]] Result<int> openL2capPsmListener(std::uint16_t psm) override;
    [[nodiscard]] Result<int> acceptL2capClient(int listenFd, BdAddr& outRemoteAddr) override;
    [[nodiscard]] Result<bool> checkL2capConnected(int fd) override;
    [[nodiscard]] Result<std::vector<std::uint8_t>> recvL2capPacket(int fd) override;
    [[nodiscard]] Result<void> sendL2capPacket(int fd, std::span<const std::uint8_t> data) override;
    void closeChannelFd(int fd) override;
    [[nodiscard]] Result<int> openUinputDevice(const UinputDeviceConfig& cfg) override;
    [[nodiscard]] Result<void> writeUinputEvents(int fd, std::span<const hid::EvdevEvent> events) override;
    void closeUinputDevice(int fd) override;
    void watchChannelFd(int fd, bool wantWrite) override;
    void unwatchChannelFd(int fd) override;

    /// @brief Fork an unsandboxed helper process (FreeBSD only) before entering Capsicum capability mode.
    /// @return Helper IPC socket file descriptor on FreeBSD, or -1 when no helper is required.
    [[nodiscard]] Result<int> prepareForSandbox();

    /// @brief Return the IPC socket file descriptor for the pre-forked Capsicum helper, or -1.
    [[nodiscard]] int helperFileDescriptor() const noexcept { return m_helperFd; }

    void setEventCallback(HciEventCallback callback) override;
    void setChannelEventCallback(ChannelEventCallback callback) override;

  private:
    struct OpenAdapter {
      std::string adapterId;
      std::string netgraphNode;
      BdAddr localAddr{};
      int fd = -1;
      bool powered = true;
      bool discoverable = false;
      bool pairable = true;
      bool leScanEnabled = false;
      std::map<std::string, int> l2capHoldFds;
      std::map<std::uint16_t, std::string> handleToAddr;
      std::vector<std::string> pendingLeConnects;
      std::vector<std::string> pendingClassicConnects;
    };

    struct AudioSessionImpl;

    [[nodiscard]] Result<void> updateScanEnable(OpenAdapter& ad);
    [[nodiscard]] Result<int> openHoldHandle(const BdAddr& localAddr, const BdAddr& remoteAddr);
    void closeHoldHandle(int handleOrFd) noexcept;
    void ensureL2capHold(OpenAdapter& ad, const BdAddr& addr) noexcept;
    void releaseL2capHold(OpenAdapter& ad, const std::string& addrKey) noexcept;
    void stopTrackedAudioProcesses(const BdAddr& addr) noexcept;
    [[nodiscard]] Result<void> dispatchAudioHelperOp(
        std::uint8_t op, std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request
    );

    void ensureSdpListener() noexcept;
    void closeSdpSockets() noexcept;
    [[nodiscard]] Result<void> processSdpListenEvents();
    [[nodiscard]] Result<void> processSdpClientEvents(int clientFd);

    IFreeBsdBtSyscalls& m_sys;
    std::string m_adapterPrefix;
    bool m_disableHotplug = false;
    bool m_verbose = false;
    int m_helperFd = -1;
    std::int64_t m_helperPid = -1;
    int m_sdpListenFd = -1;
    bool m_sdpListenAttempted = false;
    std::vector<int> m_sdpClientFds;
    SdpServer m_sdpServer;
    std::string m_a2dpStateFile = std::string(kDefaultA2dpStateFile);
    std::string m_a2dpDaemonBin = "/usr/local/sbin/bta2dpd";
    std::string m_hfpDaemonBin = "/usr/local/sbin/bthfpd";
    std::unique_ptr<AudioSessionImpl> m_audioSession;
    std::map<std::string, OpenAdapter> m_openAdapters;
    std::map<std::string, AdapterInfo> m_knownAdapters;
    std::map<int, bool> m_watchedChannelFds;
    HciEventCallback m_callback;
    ChannelEventCallback m_channelCallback;
  };

} // namespace bsdbluezd

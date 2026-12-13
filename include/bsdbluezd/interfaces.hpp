/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hcsecd_keys.hpp"
#include "bsdbluezd/hid_report.hpp"
#include "bsdbluezd/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  /// @brief Open ACL connection discovered on an adapter during enumeration.
  struct ActiveConnection {
    /// @brief Remote Bluetooth device address.
    BdAddr address{};
    /// @brief Controller HCI ACL connection handle.
    std::uint16_t handle = 0;
  };

  struct AdapterInfo {
    std::string id;           // e.g. "hci0"
    std::string netgraphNode; // e.g. "ubt0hci"
    BdAddr address{};
    std::string name;
    std::uint32_t deviceClass = 0x00010C;
    bool powered = true;
    bool discoverable = false;
    bool pairable = true;
    std::vector<ActiveConnection> activeConnections;
  };

  /// @brief Desired audio backend session configuration for an active audio device.
  struct AudioSessionRequest {
    /// @brief Active audio profile (`a2dp_sink`, `hfp_hf`, or `off`).
    AudioProfile profile = AudioProfile::Off;
    /// @brief Preferred codec for the profile (`aac`, `sbc`, `msbc`, `cvsd`, or `none`).
    AudioCodec codec = AudioCodec::None;
    /// @brief Encoding quality preset (`high`, `medium`, `low`).
    AudioQuality quality = AudioQuality::High;
    /// @brief Requested output sample rate in Hz.
    std::uint32_t sampleRate = 48000U;
    /// @brief Keep `bta2dpd` running concurrently when the device supports A2DP sink.
    bool enableA2dp = false;
    /// @brief Keep `bthfpd` running concurrently when the device supports HFP HF.
    bool enableHfp = false;

    bool operator==(const AudioSessionRequest&) const = default;
  };

  /// @brief Live audio child daemon runtime status reported by the platform backend.
  struct AudioRuntimeStatus {
    /// @brief True when the audio daemon child process is currently alive.
    bool running = false;
    /// @brief Canonical remote Bluetooth device address associated with the active audio session.
    std::string addr;
    /// @brief Active audio profile (`a2dp_sink`, `hfp_hf`, or `off`).
    AudioProfile profile = AudioProfile::Off;
    /// @brief Negotiated sample rate in Hz (e.g. `44100` or `48000`).
    std::uint32_t sampleRate = 0U;
    /// @brief Negotiated audio channel count.
    std::uint8_t channels = 0U;
    /// @brief Negotiated audio codec.
    AudioCodec codec = AudioCodec::None;

    bool operator==(const AudioRuntimeStatus&) const = default;
  };

  struct UinputDeviceConfig {
    std::string name;
    std::string phys;
    std::string uniq;
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    std::uint16_t version = 0;
    bool hasPointer = false;
    std::vector<std::uint16_t> keyCodes;
    std::vector<std::uint16_t> relCodes;
  };

  class IAdapterBackend {
  public:
    using HciEventCallback = std::function<void(std::string_view adapterId, const hci::DecodedHciEvent&)>;
    using ChannelEventCallback = std::function<void(int fd, bool readable, bool writable)>;

    virtual ~IAdapterBackend() = default;

    [[nodiscard]] virtual Result<std::vector<AdapterInfo>> enumerateAdapters() = 0;
    [[nodiscard]] virtual Result<void> openAdapter(std::string_view adapterId) = 0;
    virtual void closeAdapter(std::string_view adapterId) = 0;

    [[nodiscard]] virtual Result<void> setPowered(std::string_view adapterId, bool powered) = 0;
    [[nodiscard]] virtual Result<void> setDiscoverable(std::string_view adapterId, bool discoverable) = 0;
    [[nodiscard]] virtual Result<void> setPairable(std::string_view adapterId, bool pairable) = 0;
    [[nodiscard]] virtual Result<void> setLocalName(std::string_view adapterId, std::string_view alias) = 0;

    [[nodiscard]] virtual Result<void> startDiscovery(std::string_view adapterId) = 0;
    [[nodiscard]] virtual Result<void> stopDiscovery(std::string_view adapterId) = 0;

    [[nodiscard]] virtual Result<void> connectDevice(std::string_view adapterId, const BdAddr& addr) = 0;
    /// @brief Cancel an in-progress connection attempt and close any lingering L2CAP hold socket.
    virtual void cancelConnect(std::string_view /*adapterId*/, const BdAddr& /*addr*/) {}
    [[nodiscard]] virtual Result<void> disconnectDevice(std::string_view adapterId, std::uint16_t handle) = 0;
    [[nodiscard]] virtual Result<void> pairDevice(std::string_view adapterId, const BdAddr& addr) = 0;
    [[nodiscard]] virtual Result<void> cancelPairing(std::string_view adapterId, const BdAddr& addr) = 0;

    [[nodiscard]] virtual Result<void>
    sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) = 0;
    [[nodiscard]] virtual std::vector<std::string> querySdpUuids(std::string_view adapterId, const BdAddr& addr) = 0;
    /// @brief Start or switch the mutually exclusive audio backend session for a connected audio device.
    /// @param adapterId Local adapter identifier (e.g. "hci0").
    /// @param addr Remote Bluetooth device address.
    /// @param request Desired audio profile, codec, and quality parameters.
    [[nodiscard]] virtual Result<void> setAudioSession(
        std::string_view /*adapterId*/, const BdAddr& /*addr*/, const AudioSessionRequest& /*request*/
    ) {
      return {};
    }
    /// @brief Switch the codec or quality of an active audio session without dropping ACL.
    /// @param adapterId Local adapter identifier (e.g. "hci0").
    /// @param addr Remote Bluetooth device address.
    /// @param request Updated codec, quality, and sample rate parameters.
    [[nodiscard]] virtual Result<void> switchAudioCodec(
        std::string_view /*adapterId*/, const BdAddr& /*addr*/, const AudioSessionRequest& /*request*/
    ) {
      return {};
    }
    /// @brief Stop any active audio backend session associated with a device.
    /// @param adapterId Local adapter identifier (e.g. "hci0").
    /// @param addr Remote Bluetooth device address, or zero address to stop any session on the adapter.
    virtual void stopAudioSession(std::string_view /*adapterId*/, const BdAddr& /*addr*/) {}
    /// @brief Query the live status and negotiated parameters of the active audio daemon on an adapter.
    /// @param adapterId Local adapter identifier (e.g. "hci0").
    /// @return Live runtime status, or `std::nullopt` if the backend does not track live audio child state.
    [[nodiscard]] virtual std::optional<AudioRuntimeStatus> queryAudioStatus(std::string_view /*adapterId*/) {
      return std::nullopt;
    }
    /// @brief Return whether an L2CAP ACL hold socket is currently held for the device.
    [[nodiscard]] virtual bool hasL2capHold(std::string_view /*adapterId*/, const BdAddr& /*addr*/) const noexcept {
      return false;
    }

    /// @brief Open a non-blocking L2CAP SEQPACKET channel (Classic PSM or BLE Fixed CID).
    [[nodiscard]] virtual Result<int> openL2capChannel(
        std::string_view /*adapterId*/, const BdAddr& /*remoteAddr*/, AddressType /*addressType*/, bool /*isBle*/,
        std::uint16_t /*psm*/, std::uint16_t /*cid*/
    ) {
      return makeError(BluezError::NotSupported, "L2CAP channel not supported");
    }

    /// @brief Open a non-blocking listening L2CAP SEQPACKET socket on a Classic PSM.
    [[nodiscard]] virtual Result<int> openL2capPsmListener(std::uint16_t /*psm*/) {
      return makeError(BluezError::NotSupported, "L2CAP PSM listener not supported");
    }

    /// @brief Accept a pending incoming L2CAP client connection (-1 if none queued).
    [[nodiscard]] virtual Result<int> acceptL2capClient(int /*listenFd*/, BdAddr& /*outRemoteAddr*/) {
      return makeError(BluezError::NotSupported, "L2CAP accept not supported");
    }

    /// @brief Check whether a non-blocking L2CAP connect() completed successfully.
    [[nodiscard]] virtual Result<bool> checkL2capConnected(int /*fd*/) { return true; }

    /// @brief Receive a single L2CAP SEQPACKET frame (empty vector on EAGAIN).
    [[nodiscard]] virtual Result<std::vector<std::uint8_t>> recvL2capPacket(int /*fd*/) {
      return makeError(BluezError::NotSupported, "L2CAP recv not supported");
    }

    /// @brief Send a single L2CAP SEQPACKET frame.
    [[nodiscard]] virtual Result<void> sendL2capPacket(int /*fd*/, std::span<const std::uint8_t> /*data*/) {
      return makeError(BluezError::NotSupported, "L2CAP send not supported");
    }

    /// @brief Close a channel or listener file descriptor opened via this backend.
    virtual void closeChannelFd(int /*fd*/) {}

    /// @brief Create a virtual evdev input device via /dev/uinput.
    [[nodiscard]] virtual Result<int> openUinputDevice(const UinputDeviceConfig& /*cfg*/) {
      return makeError(BluezError::NotSupported, "uinput not supported");
    }

    /// @brief Inject evdev input events into an opened virtual uinput device.
    [[nodiscard]] virtual Result<void> writeUinputEvents(int /*fd*/, std::span<const hid::EvdevEvent> /*events*/) {
      return {};
    }

    /// @brief Destroy and close an opened virtual uinput device.
    virtual void closeUinputDevice(int /*fd*/) {}

    /// @brief Register an active channel/listener fd for read (and optional write) polling.
    virtual void watchChannelFd(int /*fd*/, bool /*wantWrite*/) {}

    /// @brief Remove a channel/listener fd from polling.
    virtual void unwatchChannelFd(int /*fd*/) {}

    [[nodiscard]] virtual std::vector<int> eventFileDescriptors() const = 0;
    [[nodiscard]] virtual std::vector<int> writeEventFileDescriptors() const { return {}; }
    [[nodiscard]] virtual Result<void> processEvents(int fd) = 0;
    [[nodiscard]] virtual Result<void> processWriteEvents(int /*fd*/) { return {}; }

    virtual void setEventCallback(HciEventCallback callback) = 0;
    virtual void setChannelEventCallback(ChannelEventCallback /*callback*/) {}
  };

  class IDeviceStore {
  public:
    virtual ~IDeviceStore() = default;

    [[nodiscard]] virtual Result<void> saveAdapter(const AdapterState& adapter) = 0;
    [[nodiscard]] virtual Result<std::optional<std::string>> loadAdapterAlias(const BdAddr& adapterAddr) = 0;
    [[nodiscard]] virtual Result<void> saveDevice(const BdAddr& adapterAddr, const DeviceState& device) = 0;
    [[nodiscard]] virtual Result<void> removeDevice(const BdAddr& adapterAddr, const BdAddr& deviceAddr) = 0;
    [[nodiscard]] virtual Result<std::vector<DeviceState>>
    loadDevices(std::string_view adapterPath, const BdAddr& adapterAddr) = 0;
    [[nodiscard]] virtual std::vector<HcsecdKeyEntry> loadLegacyKeys() = 0;
  };

  class IAuthPolicy {
  public:
    virtual ~IAuthPolicy() = default;

    [[nodiscard]] virtual Result<void> authorize(std::string_view sender, std::string_view actionId) = 0;
  };

  class IAgentClient {
  public:
    using ReplyCallback = std::function<void(const PairingReply&)>;

    virtual ~IAgentClient() = default;

    virtual void request(const AgentRegistration& agent, const PairingRequest& req, ReplyCallback cb) = 0;
    virtual void cancel(const AgentRegistration& agent) = 0;
    virtual void release(const AgentRegistration& agent) = 0;
  };

  class IEventNotifier {
  public:
    virtual ~IEventNotifier() = default;

    virtual void notify(const ManagerEvent& event) = 0;
  };

  class ISandbox {
  public:
    virtual ~ISandbox() = default;

    [[nodiscard]] virtual Result<void> prepare(AuthMode authMode) = 0;
    [[nodiscard]] virtual Result<bool> enter() = 0;
    [[nodiscard]] virtual bool active() const noexcept = 0;
  };

} // namespace bsdbluezd

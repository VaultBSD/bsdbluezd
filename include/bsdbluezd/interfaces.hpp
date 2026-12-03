/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hcsecd_keys.hpp"
#include "bsdbluezd/types.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd {

  struct AdapterInfo {
    std::string id;           // e.g. "hci0"
    std::string netgraphNode; // e.g. "ubt0hci"
    BdAddr address{};
    std::string name;
    std::uint32_t deviceClass = 0x00010C;
    bool powered = true;
    bool discoverable = false;
    bool pairable = true;
    std::vector<BdAddr> activeConnections;
  };

  class IAdapterBackend {
  public:
    using HciEventCallback = std::function<void(std::string_view adapterId, const hci::DecodedHciEvent&)>;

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
    [[nodiscard]] virtual Result<void> disconnectDevice(std::string_view adapterId, std::uint16_t handle) = 0;
    [[nodiscard]] virtual Result<void> pairDevice(std::string_view adapterId, const BdAddr& addr) = 0;
    [[nodiscard]] virtual Result<void> cancelPairing(std::string_view adapterId, const BdAddr& addr) = 0;

    [[nodiscard]] virtual Result<void>
    sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) = 0;
    [[nodiscard]] virtual std::vector<std::string> querySdpUuids(std::string_view adapterId, const BdAddr& addr) = 0;
    [[nodiscard]] virtual std::vector<int> eventFileDescriptors() const = 0;
    [[nodiscard]] virtual Result<void> processEvents(int fd) = 0;

    virtual void setEventCallback(HciEventCallback callback) = 0;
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

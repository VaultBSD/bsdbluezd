/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bsdbluezd {

  struct ManagerOptions {
    std::uint32_t defaultDiscoverableTimeout = 180;
    std::uint32_t defaultPairableTimeout = 0;
  };

  struct ManagedSnapshot {
    std::vector<AdapterState> adapters;
    std::vector<DeviceState> devices;
  };

  class BluetoothManager {
  public:
    using CompletionCallback = std::function<void(Result<void>)>;

    BluetoothManager(
        IAdapterBackend& backend, IDeviceStore& store, AgentRegistry& agents, IAgentClient& agentClient,
        IEventNotifier& notifier, ManagerOptions opts = {}
    );

    BluetoothManager(const BluetoothManager&) = delete;
    BluetoothManager& operator=(const BluetoothManager&) = delete;

    [[nodiscard]] Result<void> initialize(std::uint64_t nowMs);
    [[nodiscard]] Result<void> syncAdapters(std::uint64_t nowMs);
    void setNowMs(std::uint64_t nowMs);
    [[nodiscard]] std::optional<std::uint64_t> nextDeadlineMs() const;
    void tick(std::uint64_t nowMs);
    void onAdapterHotplug(std::uint64_t nowMs);
    void onBusOwnerVanished(std::string_view sender);

    [[nodiscard]] ManagedSnapshot snapshot() const;
    [[nodiscard]] std::optional<AdapterState> getAdapter(std::string_view adapterPath) const;
    [[nodiscard]] std::optional<DeviceState> getDevice(std::string_view devicePath) const;

    // Adapter1 operations
    [[nodiscard]] Result<void> setAdapterProperty(
        std::string_view adapterPath, std::string_view name, const PropertyValue& value, std::uint64_t nowMs
    );
    [[nodiscard]] Result<void> startDiscovery(std::string_view adapterPath, std::string_view sender);
    [[nodiscard]] Result<void> stopDiscovery(std::string_view adapterPath, std::string_view sender);
    [[nodiscard]] Result<void>
    setDiscoveryFilter(std::string_view adapterPath, std::string_view sender, const DiscoveryFilter& filter);
    [[nodiscard]] static std::vector<std::string> supportedDiscoveryFilters();
    [[nodiscard]] Result<void> removeDevice(std::string_view adapterPath, std::string_view devicePath);
    [[nodiscard]] Result<std::string>
    connectDevice(std::string_view adapterPath, const BdAddr& addr, AddressType addrType);

    // Device1 operations
    [[nodiscard]] Result<void>
    setDeviceProperty(std::string_view devicePath, std::string_view name, const PropertyValue& value);
    void connectDeviceAsync(std::string_view devicePath, const CompletionCallback& cb);
    [[nodiscard]] Result<void> disconnectDevice(std::string_view devicePath);
    void connectProfileAsync(std::string_view devicePath, std::string_view uuid, const CompletionCallback& cb);
    [[nodiscard]] Result<void> disconnectProfile(std::string_view devicePath, std::string_view uuid);
    [[nodiscard]] Result<void> setAudioProfile(std::string_view devicePath, std::string_view profile);
    [[nodiscard]] Result<void>
    setAudioCodec(std::string_view devicePath, std::string_view codec, std::string_view quality);
    void pairDeviceAsync(std::string_view devicePath, std::string_view callerSender, const CompletionCallback& cb);
    [[nodiscard]] Result<void> cancelPairing(std::string_view devicePath);

    // Battery helper (updated from HFP / UPower / GAP battery events)
    [[nodiscard]] Result<void> updateDeviceBattery(
        std::string_view devicePath, std::optional<std::uint8_t> percentage, std::string_view source = "HFP"
    );

    // Backend HCI event entrypoint
    void handleHciEvent(std::string_view adapterId, const hci::DecodedHciEvent& event);

  private:
    struct PendingOp {
      CompletionCallback cb;
      bool isPair = false;
      std::string initiatorSender;
      std::uint64_t startedMs = 0;
      std::uint8_t retries = 0;
    };

    struct DeferredConnect {
      std::string devicePath;
      BdAddr addr{};
      bool isPair = false;
      std::uint8_t retryCount = 0;
      std::uint64_t notBeforeMs = 0;
    };

    struct ReadyConnect {
      std::string adapterId;
      std::string devicePath;
      BdAddr addr{};
      bool isPair = false;
    };

    struct AdapterEntry {
      AdapterState state;
      std::map<std::string, DiscoveryFilter> activeDiscoverySenders;
      std::map<std::string, DiscoveryFilter> senderFilters;
      bool inquiryCancelPending = false;
      std::uint64_t inquiryCancelDeadlineMs = 0;
      std::vector<DeferredConnect> deferredConnects;
    };

    struct AudioSessionStart {
      std::string adapterId;
      BdAddr addr{};
      AudioSessionRequest request;
    };

    [[nodiscard]] static AudioSessionRequest makeAudioSessionRequest(const AudioState& audio) noexcept;
    static void reconcileAudioStateLocked(
        DeviceState& dev, std::vector<ManagerEvent>& events, bool emitEvents, const AudioState* explicitPrev = nullptr
    );
    void deactivateOtherAudioDevicesLocked(std::string_view activeDevicePath, std::vector<ManagerEvent>& events);
    void revertFailedAudioSession(std::string_view adapterId, const BdAddr& addr, std::vector<ManagerEvent>& events);
    [[nodiscard]] std::vector<std::string> collectActiveAudioAdapterIdsLocked() const;
    void reconcileAudioRuntimeStatus(const std::vector<std::string>& adapterIds, std::vector<ManagerEvent>& events);

    void adoptAdapterLocked(
        const AdapterInfo& info, std::uint64_t nowMs, std::vector<ManagerEvent>& events,
        std::vector<AudioSessionStart>& pendingAudioStarts
    );
    [[nodiscard]] static std::uint32_t parseAdapterIndex(std::string_view adapterId) noexcept;
    [[nodiscard]] static bool matchesFilter(const DeviceState& dev, const DiscoveryFilter& filter);
    [[nodiscard]] static bool passesAnyDiscoveryFilterLocked(const AdapterEntry& adapter, const DeviceState& dev);
    static void cancelDiscoveryForConnectLocked(
        AdapterEntry& adapter, std::uint64_t nowMs, std::vector<ManagerEvent>& events, bool& needStopDiscovery
    );
    static void enqueueDeferredConnectLocked(AdapterEntry& adapter, DeferredConnect item);
    static void collectReadyDeferredConnectsLocked(
        AdapterEntry& adapter, std::uint64_t nowMs, std::vector<ReadyConnect>& out
    );
    void executeReadyConnects(const std::vector<ReadyConnect>& readyConnects);
    void eraseDeferredConnectLocked(std::string_view devPath);
    void clearInquiryCancelAndCollectLocked(std::string_view adapterId, std::vector<ReadyConnect>& out);
    DeviceState& ensureDeviceLocked(AdapterEntry& adapter, const BdAddr& addr, bool& created);
    static void clearBatteryLocked(DeviceState& dev, std::vector<ManagerEvent>& events);
    void
    settlePendingOpsLocked(const std::string& devPath, Result<void> result, std::vector<CompletionCallback>& callbacks);
    void settleConnectOpsLocked(const std::string& devPath, std::vector<CompletionCallback>& callbacks);
    [[nodiscard]] bool hasPendingPairLocked(const std::string& devPath) const;
    [[nodiscard]] std::string pendingOwnerHintLocked(const std::string& devPath) const;
    void dispatchEvents(const std::vector<ManagerEvent>& events);

    void
    onInquiryEntryLocked(AdapterEntry& adapter, const hci::DiscoveryEntry& entry, std::vector<ManagerEvent>& events);
    void onConnectionCompleteLocked(
        AdapterEntry& adapter, const hci::EvtConnectionComplete& ev, std::vector<ManagerEvent>& events,
        std::vector<CompletionCallback>& callbacks
    );
    void onDisconnectionCompleteLocked(
        AdapterEntry& adapter, const hci::EvtDisconnectionComplete& ev, std::vector<ManagerEvent>& events,
        std::vector<CompletionCallback>& callbacks, std::optional<BdAddr>& stoppedAudioAddr
    );

    IAdapterBackend& m_backend;
    IDeviceStore& m_store;
    AgentRegistry& m_agents;
    IAgentClient& m_agentClient;
    IEventNotifier& m_notifier;
    ManagerOptions m_opts;

    mutable std::mutex m_mutex;
    std::map<std::string, AdapterEntry> m_adaptersByPath; // key: "/org/bluez/hciN"
    std::unordered_map<std::string, std::string> m_adapterPathById;
    std::map<std::string, DeviceState> m_devicesByPath; // key: "/org/bluez/hciN/dev_..."
    std::unordered_map<std::string, std::vector<PendingOp>> m_pendingOps;
    std::set<std::string> m_pendingSspDevices;
    std::uint64_t m_lastNowMs = 0;
  };

} // namespace bsdbluezd

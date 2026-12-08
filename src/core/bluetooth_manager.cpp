/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/bluetooth_manager.hpp"

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace bsdbluezd {

  namespace {

    template <class... Ts> struct Overloaded : Ts... {
      using Ts::operator()...;
    };

    [[nodiscard]] std::string toLowerCopy(std::string_view sv) {
      std::string out;
      out.reserve(sv.size());
      for (const char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
      }
      return out;
    }

    [[nodiscard]] bool ciContains(std::string_view haystack, std::string_view needle) {
      if (needle.empty()) {
        return true;
      }
      const std::string h = toLowerCopy(haystack);
      const std::string n = toLowerCopy(needle);
      return h.contains(n);
    }

    inline constexpr std::uint64_t kInquiryCancelFallbackMs = 250ULL;
    inline constexpr std::uint64_t kCommandDisallowedRetryMs = 150ULL;
    inline constexpr std::uint64_t kConnectTimeoutMs = 18000ULL;
    inline constexpr std::uint64_t kPairTimeoutMs = 45000ULL;

    bool mergeUuids(std::vector<std::string>& target, const std::vector<std::string>& incoming) {
      const std::size_t before = target.size();
      for (const auto& u : incoming) {
        if (std::ranges::find(target, u) == target.end()) {
          target.push_back(u);
        }
      }
      return target.size() != before;
    }

  } // namespace

  BluetoothManager::BluetoothManager(
      IAdapterBackend& backend, IDeviceStore& store, AgentRegistry& agents, IAgentClient& agentClient,
      IEventNotifier& notifier, ManagerOptions opts
  )
      : m_backend(backend), m_store(store), m_agents(agents), m_agentClient(agentClient), m_notifier(notifier),
        m_opts(opts) {
    m_backend.setEventCallback([this](std::string_view adapterId, const hci::DecodedHciEvent& ev) {
      handleHciEvent(adapterId, ev);
    });
  }

  std::uint32_t BluetoothManager::parseAdapterIndex(std::string_view adapterId) noexcept {
    if (adapterId.starts_with("hci")) {
      std::uint32_t idx = 0U;
      const auto sub = adapterId.substr(3U);
      if (!sub.empty() && std::from_chars(sub.data(), sub.data() + sub.size(), idx).ec == std::errc{}) {
        return idx;
      }
    }
    return 0U;
  }

  Result<void> BluetoothManager::initialize(std::uint64_t nowMs) { return syncAdapters(nowMs); }

  Result<void> BluetoothManager::syncAdapters(std::uint64_t nowMs) {
    auto listed = m_backend.enumerateAdapters();
    if (!listed.has_value()) {
      return std::unexpected(listed.error());
    }

    std::vector<ManagerEvent> events;
    std::vector<AudioSessionStart> pendingAudioStarts;
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;

      std::set<std::string> seenPaths;
      for (const auto& info : *listed) {
        const std::uint32_t idx = parseAdapterIndex(info.id);
        const std::string path = adapterObjectPath(idx);
        seenPaths.insert(path);
        adoptAdapterLocked(info, nowMs, events, pendingAudioStarts);
      }

      std::vector<std::string> goneAdapters;
      for (const auto& [path, entry] : m_adaptersByPath) {
        if (!seenPaths.contains(path)) {
          goneAdapters.push_back(path);
        }
      }
      for (const auto& apath : goneAdapters) {
        std::vector<std::string> goneDevs;
        for (const auto& [dpath, dev] : m_devicesByPath) {
          if (dev.adapterPath == apath) {
            goneDevs.push_back(dpath);
          }
        }
        for (const auto& dpath : goneDevs) {
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::DeviceRemoved,
                  .objectPath = dpath,
                  .device = m_devicesByPath.at(dpath),
              }
          );
          m_devicesByPath.erase(dpath);
        }
        const auto& adapter = m_adaptersByPath.at(apath);
        m_backend.closeAdapter(adapter.state.id);
        m_adapterPathById.erase(adapter.state.id);
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterRemoved,
                .objectPath = apath,
                .adapter = adapter.state,
            }
        );
        m_adaptersByPath.erase(apath);
      }
    }

    for (const auto& req : pendingAudioStarts) {
      if (const auto r = m_backend.setAudioSession(req.adapterId, req.addr, req.request); !r.has_value()) {
        revertFailedAudioSession(req.adapterId, req.addr, events);
      }
    }
    std::vector<std::string> activeAudioAdapterIds;
    {
      const std::scoped_lock lock(m_mutex);
      activeAudioAdapterIds = collectActiveAudioAdapterIdsLocked();
    }
    reconcileAudioRuntimeStatus(activeAudioAdapterIds, events);
    dispatchEvents(events);
    return {};
  }

  void BluetoothManager::adoptAdapterLocked(
      const AdapterInfo& info, std::uint64_t nowMs, std::vector<ManagerEvent>& events,
      std::vector<AudioSessionStart>& pendingAudioStarts
  ) {
    const std::uint32_t idx = parseAdapterIndex(info.id);
    const std::string path = adapterObjectPath(idx);
    auto existing = m_adaptersByPath.find(path);
    if (existing != m_adaptersByPath.end()) {
      AdapterState& st = existing->second.state;
      std::vector<std::string> changed;
      if (st.powered != info.powered) {
        st.powered = info.powered;
        st.powerState = st.powered ? PowerState::On : PowerState::Off;
        changed.emplace_back("Powered");
        changed.emplace_back("PowerState");
      }
      if (st.discoverable != info.discoverable) {
        st.discoverable = info.discoverable;
        changed.emplace_back("Discoverable");
      }
      if (st.pairable != info.pairable) {
        st.pairable = info.pairable;
        changed.emplace_back("Pairable");
      }
      if (!info.name.empty() && st.name != info.name) {
        const bool aliasTrackedName = (st.alias == st.name || st.alias.empty());
        st.name = info.name;
        changed.emplace_back("Name");
        if (aliasTrackedName) {
          st.alias = info.name;
          changed.emplace_back("Alias");
        }
      }
      if (!changed.empty()) {
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = path,
                .changedProperties = std::move(changed),
                .adapter = st,
            }
        );
      }
      return;
    }

    std::ignore = m_backend.openAdapter(info.id);

    AdapterEntry entry{};
    entry.state.id = info.id;
    entry.state.path = path;
    entry.state.netgraphNode = info.netgraphNode;
    entry.state.address = info.address;
    entry.state.name = info.name.empty() ? ("FreeBSD-" + info.id) : info.name;
    entry.state.alias = entry.state.name;
    entry.state.deviceClass = info.deviceClass;
    entry.state.powered = info.powered;
    entry.state.powerState = info.powered ? PowerState::On : PowerState::Off;
    entry.state.discoverable = info.discoverable;
    entry.state.discoverableTimeout = m_opts.defaultDiscoverableTimeout;
    entry.state.pairable = info.pairable;
    entry.state.pairableTimeout = m_opts.defaultPairableTimeout;
    entry.state.uuids = {
        "00001800-0000-1000-8000-00805f9b34fb", // Generic Access
        "00001801-0000-1000-8000-00805f9b34fb", // Generic Attribute
        "0000110a-0000-1000-8000-00805f9b34fb", // A2DP Audio Source
        "0000111f-0000-1000-8000-00805f9b34fb", // Handsfree Audio Gateway
        "00001112-0000-1000-8000-00805f9b34fb", // Headset Audio Gateway
        "00001200-0000-1000-8000-00805f9b34fb", // PnP Information
    };

    if (const auto storedAlias = m_store.loadAdapterAlias(info.address);
        storedAlias.has_value() && storedAlias->has_value() && !(*storedAlias)->empty()) {
      entry.state.alias = **storedAlias;
    }
    if (entry.state.discoverable && entry.state.discoverableTimeout > 0U) {
      entry.state.discoverableDeadlineMs =
          nowMs + (static_cast<std::uint64_t>(entry.state.discoverableTimeout) * 1000ULL);
    }
    if (entry.state.pairable && entry.state.pairableTimeout > 0U) {
      entry.state.pairableDeadlineMs = nowMs + (static_cast<std::uint64_t>(entry.state.pairableTimeout) * 1000ULL);
    }

    m_adapterPathById[info.id] = path;
    m_adaptersByPath.emplace(path, entry);
    events.push_back(
        ManagerEvent{
            .kind = ManagerEventKind::AdapterAdded,
            .objectPath = path,
            .adapter = entry.state,
        }
    );

    // Load persisted paired devices + import legacy /var/db/hcsecd.keys devices.
    if (const auto storedDevs = m_store.loadDevices(path, info.address); storedDevs.has_value()) {
      for (const auto& d : *storedDevs) {
        m_devicesByPath[d.path] = d;
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::DeviceAdded,
                .objectPath = d.path,
                .device = d,
            }
        );
      }
    }

    for (const auto& legacy : m_store.loadLegacyKeys()) {
      if (legacy.address.isZero()) {
        continue;
      }
      const std::string dpath = deviceObjectPath(path, legacy.address);
      if (m_devicesByPath.contains(dpath)) {
        auto& existingDev = m_devicesByPath.at(dpath);
        if (legacy.hasKey && !existingDev.hasLinkKey) {
          existingDev.hasLinkKey = true;
          existingDev.linkKey = legacy.key;
          existingDev.paired = true;
          existingDev.bonded = true;
          std::ignore = m_store.saveDevice(info.address, existingDev);
        }
        continue;
      }
      DeviceState d{};
      d.adapterPath = path;
      d.path = dpath;
      d.address = legacy.address;
      d.name = legacy.name.empty() ? legacy.address.toString() : legacy.name;
      d.alias = d.name;
      d.paired = legacy.hasKey;
      d.bonded = legacy.hasKey;
      d.trusted = legacy.hasKey;
      d.hasLinkKey = legacy.hasKey;
      d.linkKey = legacy.key;
      m_devicesByPath.emplace(dpath, d);
      std::ignore = m_store.saveDevice(info.address, d);
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DeviceAdded,
              .objectPath = dpath,
              .device = d,
          }
      );
    }

    // Mark active ACL connections reported at enumeration time.
    for (const auto& conn : info.activeConnections) {
      bool created = false;
      auto& dev = ensureDeviceLocked(m_adaptersByPath.at(path), conn.address, created);
      dev.connected = true;
      dev.aclHandle = conn.handle;
      if (!dev.servicesResolved) {
        if (const auto sdpUuids = m_backend.querySdpUuids(info.id, conn.address); !sdpUuids.empty()) {
          mergeUuids(dev.uuids, sdpUuids);
          dev.servicesResolved = true;
        }
      }
      reconcileAudioStateLocked(dev, events, !created);
      if (dev.connected && dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
        deactivateOtherAudioDevicesLocked(dev.path, events);
        pendingAudioStarts.clear();
        pendingAudioStarts.push_back(
            AudioSessionStart{
                .adapterId = info.id,
                .addr = conn.address,
                .request = makeAudioSessionRequest(dev.audio),
            }
        );
      }
      if (created) {
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::DeviceAdded,
                .objectPath = dev.path,
                .device = dev,
            }
        );
      }
    }
  }

  void BluetoothManager::setNowMs(std::uint64_t nowMs) {
    const std::scoped_lock lock(m_mutex);
    m_lastNowMs = nowMs;
  }

  std::optional<std::uint64_t> BluetoothManager::nextDeadlineMs() const {
    const std::scoped_lock lock(m_mutex);
    std::optional<std::uint64_t> earliest;
    const auto updateMin = [&](std::uint64_t candidate) {
      if (!earliest.has_value() || candidate < *earliest) {
        earliest = candidate;
      }
    };
    for (const auto& [path, entry] : m_adaptersByPath) {
      if (entry.inquiryCancelPending) {
        if (entry.inquiryCancelDeadlineMs > 0U) {
          updateMin(entry.inquiryCancelDeadlineMs);
        }
      } else if (entry.state.powered) {
        for (const auto& dc : entry.deferredConnects) {
          if (dc.notBeforeMs > 0U) {
            updateMin(dc.notBeforeMs);
          }
        }
      }
      if (entry.state.discoverable && entry.state.discoverableDeadlineMs > 0U) {
        updateMin(entry.state.discoverableDeadlineMs);
      }
      if (entry.state.pairable && entry.state.pairableDeadlineMs > 0U) {
        updateMin(entry.state.pairableDeadlineMs);
      }
    }
    for (const auto& [dpath, ops] : m_pendingOps) {
      for (const auto& op : ops) {
        updateMin(op.startedMs + (op.isPair ? kPairTimeoutMs : kConnectTimeoutMs));
      }
    }
    return earliest;
  }

  void BluetoothManager::tick(std::uint64_t nowMs) {
    std::vector<ManagerEvent> events;
    std::vector<std::string> activeAudioAdapterIds;
    std::vector<ReadyConnect> readyConnects;
    std::vector<std::pair<std::string, BdAddr>> cancelConnectTargets;
    std::vector<CompletionCallback> expiredCallbacks;
    const auto timeoutErr = makeError(BluezError::ConnectionAttemptFailed, "HCI connection timed out");
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;

      // Expire timed-out pending connect/pair operations before flushing deferred connects.
      std::vector<std::string> emptiedPaths;
      for (auto& [dpath, ops] : m_pendingOps) {
        std::vector<PendingOp> remaining;
        for (auto& op : ops) {
          const std::uint64_t limitMs = op.isPair ? kPairTimeoutMs : kConnectTimeoutMs;
          if (nowMs >= op.startedMs && (nowMs - op.startedMs) >= limitMs) {
            if (op.cb) {
              expiredCallbacks.push_back(std::move(op.cb));
            }
          } else {
            remaining.push_back(std::move(op));
          }
        }
        if (remaining.empty()) {
          emptiedPaths.push_back(dpath);
        } else {
          ops = std::move(remaining);
        }
      }
      for (const auto& dpath : emptiedPaths) {
        m_pendingOps.erase(dpath);
        m_pendingSspDevices.erase(dpath);
        eraseDeferredConnectLocked(dpath);
        if (const auto dit = m_devicesByPath.find(dpath); dit != m_devicesByPath.end()) {
          if (const auto ait = m_adaptersByPath.find(dit->second.adapterPath); ait != m_adaptersByPath.end()) {
            cancelConnectTargets.emplace_back(ait->second.state.id, dit->second.address);
          }
        }
      }

      for (auto& [path, entry] : m_adaptersByPath) {
        if (entry.state.discoverable
            && entry.state.discoverableDeadlineMs > 0U
            && nowMs >= entry.state.discoverableDeadlineMs) {
          if (m_backend.setDiscoverable(entry.state.id, false).has_value()) {
            entry.state.discoverable = false;
            entry.state.discoverableDeadlineMs = 0U;
            events.push_back(
                ManagerEvent{
                    .kind = ManagerEventKind::AdapterPropertiesChanged,
                    .objectPath = path,
                    .changedProperties = {"Discoverable"},
                    .adapter = entry.state,
                }
            );
          }
        }
        if (entry.state.pairable && entry.state.pairableDeadlineMs > 0U && nowMs >= entry.state.pairableDeadlineMs) {
          if (m_backend.setPairable(entry.state.id, false).has_value()) {
            entry.state.pairable = false;
            entry.state.pairableDeadlineMs = 0U;
            events.push_back(
                ManagerEvent{
                    .kind = ManagerEventKind::AdapterPropertiesChanged,
                    .objectPath = path,
                    .changedProperties = {"Pairable"},
                    .adapter = entry.state,
                }
            );
          }
        }
        collectReadyDeferredConnectsLocked(entry, nowMs, readyConnects);
      }
      activeAudioAdapterIds = collectActiveAudioAdapterIdsLocked();
    }
    for (const auto& [cid, caddr] : cancelConnectTargets) {
      m_backend.cancelConnect(cid, caddr);
    }
    for (auto& cb : expiredCallbacks) {
      if (cb) {
        cb(timeoutErr);
      }
    }
    executeReadyConnects(readyConnects);
    reconcileAudioRuntimeStatus(activeAudioAdapterIds, events);
    dispatchEvents(events);
  }

  void BluetoothManager::onAdapterHotplug(std::uint64_t nowMs) { std::ignore = syncAdapters(nowMs); }

  void BluetoothManager::onBusOwnerVanished(std::string_view sender) {
    if (sender.empty()) {
      return;
    }
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      for (auto& [path, entry] : m_adaptersByPath) {
        entry.senderFilters.erase(std::string(sender));
        if (entry.activeDiscoverySenders.erase(std::string(sender)) > 0U
            && entry.activeDiscoverySenders.empty()
            && entry.state.discovering) {
          if (m_backend.stopDiscovery(entry.state.id).has_value()) {
            entry.inquiryCancelPending = true;
            entry.inquiryCancelDeadlineMs = m_lastNowMs + kInquiryCancelFallbackMs;
          }
          entry.state.discovering = false;
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::AdapterPropertiesChanged,
                  .objectPath = path,
                  .changedProperties = {"Discovering"},
                  .adapter = entry.state,
              }
          );
        }
      }
    }
    dispatchEvents(events);
  }

  ManagedSnapshot BluetoothManager::snapshot() const {
    const std::scoped_lock lock(m_mutex);
    ManagedSnapshot out;
    out.adapters.reserve(m_adaptersByPath.size());
    for (const auto& [path, entry] : m_adaptersByPath) {
      out.adapters.push_back(entry.state);
    }
    out.devices.reserve(m_devicesByPath.size());
    for (const auto& [path, dev] : m_devicesByPath) {
      out.devices.push_back(dev);
    }
    return out;
  }

  std::optional<AdapterState> BluetoothManager::getAdapter(std::string_view adapterPath) const {
    const std::scoped_lock lock(m_mutex);
    const auto it = m_adaptersByPath.find(std::string(adapterPath));
    if (it == m_adaptersByPath.end()) {
      return std::nullopt;
    }
    return it->second.state;
  }

  std::optional<DeviceState> BluetoothManager::getDevice(std::string_view devicePath) const {
    const std::scoped_lock lock(m_mutex);
    const auto it = m_devicesByPath.find(std::string(devicePath));
    if (it == m_devicesByPath.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  Result<void> BluetoothManager::setAdapterProperty(
      std::string_view adapterPath, std::string_view name, const PropertyValue& value, std::uint64_t nowMs
  ) {
    std::vector<ManagerEvent> events;
    std::vector<CompletionCallback> callbacks;
    std::string stopAudioAdapterId;
    std::vector<std::pair<std::string, BdAddr>> cancelConnectTargets;
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;
      auto it = m_adaptersByPath.find(std::string(adapterPath));
      if (it == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      AdapterEntry& entry = it->second;
      AdapterState& st = entry.state;

      if (name == "Powered") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "Powered expects boolean");
        }
        if (st.powered == value.boolVal) {
          return {};
        }
        if (auto r = m_backend.setPowered(st.id, value.boolVal); !r.has_value()) {
          return r;
        }
        st.powered = value.boolVal;
        st.powerState = value.boolVal ? PowerState::On : PowerState::Off;
        std::vector<std::string> changed{"Powered", "PowerState"};
        if (!value.boolVal) {
          if (st.discovering) {
            std::ignore = m_backend.stopDiscovery(st.id);
            st.discovering = false;
            entry.activeDiscoverySenders.clear();
            changed.emplace_back("Discovering");
          }
          entry.inquiryCancelPending = false;
          entry.inquiryCancelDeadlineMs = 0U;
          entry.deferredConnects.clear();
          if (st.discoverable) {
            st.discoverable = false;
            st.discoverableDeadlineMs = 0U;
            changed.emplace_back("Discoverable");
          }
          stopAudioAdapterId = st.id;
          for (auto& [dpath, dev] : m_devicesByPath) {
            if (dev.adapterPath == adapterPath) {
              if (dev.connected) {
                dev.connected = false;
                dev.aclHandle = 0;
                dev.rssi.reset();
                clearBatteryLocked(dev, events);
                reconcileAudioStateLocked(dev, events, true);
                events.push_back(
                    ManagerEvent{
                        .kind = ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dpath,
                        .changedProperties = {"Connected"},
                        .device = dev,
                    }
                );
              }
              if (!dev.connected && m_pendingOps.contains(dpath)) {
                cancelConnectTargets.emplace_back(st.id, dev.address);
              }
              settlePendingOpsLocked(dpath, makeError(BluezError::NotReady, "adapter powered off"), callbacks);
            }
          }
        }
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = std::move(changed),
                .adapter = st,
            }
        );
      } else if (name == "Discoverable") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "Discoverable expects boolean");
        }
        if (!st.powered && value.boolVal) {
          return makeError(BluezError::NotReady, "adapter is not powered");
        }
        if (auto r = m_backend.setDiscoverable(st.id, value.boolVal); !r.has_value()) {
          return r;
        }
        st.discoverable = value.boolVal;
        st.discoverableDeadlineMs = (value.boolVal && st.discoverableTimeout > 0U)
            ? (nowMs + (static_cast<std::uint64_t>(st.discoverableTimeout) * 1000ULL))
            : 0ULL;
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = {"Discoverable"},
                .adapter = st,
            }
        );
      } else if (name == "DiscoverableTimeout") {
        if (value.kind != PropertyValueKind::Uint32) {
          return makeError(BluezError::InvalidArguments, "DiscoverableTimeout expects uint32");
        }
        st.discoverableTimeout = value.u32Val;
        if (st.discoverable) {
          st.discoverableDeadlineMs =
              value.u32Val > 0U ? (nowMs + (static_cast<std::uint64_t>(value.u32Val) * 1000ULL)) : 0ULL;
        }
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = {"DiscoverableTimeout"},
                .adapter = st,
            }
        );
      } else if (name == "Pairable") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "Pairable expects boolean");
        }
        if (auto r = m_backend.setPairable(st.id, value.boolVal); !r.has_value()) {
          return r;
        }
        st.pairable = value.boolVal;
        st.pairableDeadlineMs = (value.boolVal && st.pairableTimeout > 0U)
            ? (nowMs + (static_cast<std::uint64_t>(st.pairableTimeout) * 1000ULL))
            : 0ULL;
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = {"Pairable"},
                .adapter = st,
            }
        );
      } else if (name == "PairableTimeout") {
        if (value.kind != PropertyValueKind::Uint32) {
          return makeError(BluezError::InvalidArguments, "PairableTimeout expects uint32");
        }
        st.pairableTimeout = value.u32Val;
        if (st.pairable) {
          st.pairableDeadlineMs =
              value.u32Val > 0U ? (nowMs + (static_cast<std::uint64_t>(value.u32Val) * 1000ULL)) : 0ULL;
        }
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = {"PairableTimeout"},
                .adapter = st,
            }
        );
      } else if (name == "Alias") {
        if (value.kind != PropertyValueKind::String || !isValidUtf8Text(value.strVal, 248U)) {
          return makeError(BluezError::InvalidArguments, "Alias expects valid UTF-8 string <= 248 bytes");
        }
        const std::string targetAlias = value.strVal.empty() ? st.name : value.strVal;
        if (auto r = m_backend.setLocalName(st.id, targetAlias); !r.has_value()) {
          return r;
        }
        st.alias = targetAlias;
        std::ignore = m_store.saveAdapter(st);
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = st.path,
                .changedProperties = {"Alias"},
                .adapter = st,
            }
        );
      } else {
        return makeError(BluezError::InvalidArguments, "read-only or unknown Adapter1 property: " + std::string(name));
      }
    }

    dispatchEvents(events);
    if (!stopAudioAdapterId.empty()) {
      m_backend.stopAudioSession(stopAudioAdapterId, BdAddr{});
    }
    for (const auto& [cid, caddr] : cancelConnectTargets) {
      m_backend.cancelConnect(cid, caddr);
    }
    for (auto& cb : callbacks) {
      if (cb) {
        cb(makeError(BluezError::NotReady, "adapter powered off"));
      }
    }
    return {};
  }

  Result<void> BluetoothManager::startDiscovery(std::string_view adapterPath, std::string_view sender) {
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      auto it = m_adaptersByPath.find(std::string(adapterPath));
      if (it == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      AdapterEntry& entry = it->second;
      if (!entry.state.powered) {
        return makeError(BluezError::NotReady, "adapter is not powered");
      }
      const std::string senderKey = sender.empty() ? std::string("_anon") : std::string(sender);
      if (entry.activeDiscoverySenders.contains(senderKey)) {
        return makeError(BluezError::InProgress, "discovery already active for caller");
      }
      DiscoveryFilter filter{};
      if (const auto fit = entry.senderFilters.find(senderKey); fit != entry.senderFilters.end()) {
        filter = fit->second;
      }
      const bool needStart = entry.activeDiscoverySenders.empty();
      entry.activeDiscoverySenders.emplace(senderKey, std::move(filter));
      if (needStart) {
        if (auto r = m_backend.startDiscovery(entry.state.id); !r.has_value()) {
          entry.activeDiscoverySenders.erase(senderKey);
          return r;
        }
        entry.state.discovering = true;
        if (entry.deferredConnects.empty()) {
          entry.inquiryCancelPending = false;
          entry.inquiryCancelDeadlineMs = 0U;
        }
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = entry.state.path,
                .changedProperties = {"Discovering"},
                .adapter = entry.state,
            }
        );
      }
    }
    dispatchEvents(events);
    return {};
  }

  Result<void> BluetoothManager::stopDiscovery(std::string_view adapterPath, std::string_view sender) {
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      auto it = m_adaptersByPath.find(std::string(adapterPath));
      if (it == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      AdapterEntry& entry = it->second;
      const std::string senderKey = sender.empty() ? std::string("_anon") : std::string(sender);
      if (entry.activeDiscoverySenders.erase(senderKey) == 0U) {
        return makeError(BluezError::Failed, "no discovery started by caller");
      }
      if (entry.activeDiscoverySenders.empty() && entry.state.discovering) {
        if (auto r = m_backend.stopDiscovery(entry.state.id); !r.has_value()) {
          return r;
        }
        entry.state.discovering = false;
        entry.inquiryCancelPending = true;
        entry.inquiryCancelDeadlineMs = m_lastNowMs + kInquiryCancelFallbackMs;
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AdapterPropertiesChanged,
                .objectPath = entry.state.path,
                .changedProperties = {"Discovering"},
                .adapter = entry.state,
            }
        );
      }
    }
    dispatchEvents(events);
    return {};
  }

  Result<void> BluetoothManager::setDiscoveryFilter(
      std::string_view adapterPath, std::string_view sender, const DiscoveryFilter& filter
  ) {
    if (filter.transport != "auto" && filter.transport != "bredr" && filter.transport != "le") {
      return makeError(BluezError::InvalidArguments, "unsupported discovery transport: " + filter.transport);
    }
    if (!isValidUtf8Text(filter.pattern, 248U)) {
      return makeError(BluezError::InvalidArguments, "invalid discovery pattern");
    }
    const std::scoped_lock lock(m_mutex);
    auto it = m_adaptersByPath.find(std::string(adapterPath));
    if (it == m_adaptersByPath.end()) {
      return makeError(BluezError::DoesNotExist, "adapter not found");
    }
    const std::string senderKey = sender.empty() ? std::string("_anon") : std::string(sender);
    it->second.senderFilters[senderKey] = filter;
    if (auto actIt = it->second.activeDiscoverySenders.find(senderKey);
        actIt != it->second.activeDiscoverySenders.end()) {
      actIt->second = filter;
    }
    return {};
  }

  std::vector<std::string> BluetoothManager::supportedDiscoveryFilters() {
    return {"UUIDs", "RSSI", "Pathloss", "Transport", "DuplicateData", "Discoverable", "Pattern"};
  }

  Result<void> BluetoothManager::removeDevice(std::string_view adapterPath, std::string_view devicePath) {
    std::vector<ManagerEvent> events;
    std::vector<CompletionCallback> callbacks;
    std::string stopAdapterId;
    BdAddr stopAddr{};
    {
      const std::scoped_lock lock(m_mutex);
      const auto ait = m_adaptersByPath.find(std::string(adapterPath));
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end() || dit->second.adapterPath != adapterPath) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      stopAdapterId = ait->second.state.id;
      stopAddr = dit->second.address;
      if (dit->second.connected && dit->second.aclHandle != 0U) {
        std::ignore = m_backend.disconnectDevice(ait->second.state.id, dit->second.aclHandle);
      }
      settlePendingOpsLocked(dit->second.path, makeError(BluezError::DoesNotExist, "device removed"), callbacks);
      std::ignore = m_store.removeDevice(ait->second.state.address, dit->second.address);
      clearBatteryLocked(dit->second, events);
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DeviceRemoved,
              .objectPath = dit->second.path,
              .device = dit->second,
          }
      );
      m_devicesByPath.erase(dit);
    }
    dispatchEvents(events);
    m_backend.cancelConnect(stopAdapterId, stopAddr);
    m_backend.stopAudioSession(stopAdapterId, stopAddr);
    for (auto& cb : callbacks) {
      if (cb) {
        cb(makeError(BluezError::DoesNotExist, "device removed"));
      }
    }
    return {};
  }

  Result<std::string>
  BluetoothManager::connectDevice(std::string_view adapterPath, const BdAddr& addr, AddressType addrType) {
    if (addr.isZero()) {
      return makeError(BluezError::InvalidArguments, "zero Bluetooth address");
    }
    std::vector<ManagerEvent> events;
    std::string createdPath;
    std::string adapterId;
    bool needStopDiscovery = false;
    bool deferConnect = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto ait = m_adaptersByPath.find(std::string(adapterPath));
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      if (!ait->second.state.powered) {
        return makeError(BluezError::NotReady, "adapter is not powered");
      }
      adapterId = ait->second.state.id;
      cancelDiscoveryForConnectLocked(ait->second, m_lastNowMs, events, needStopDiscovery);
      bool created = false;
      auto& dev = ensureDeviceLocked(ait->second, addr, created);
      dev.addressType = addrType;
      createdPath = dev.path;
      if (created) {
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::DeviceAdded,
                .objectPath = dev.path,
                .device = dev,
            }
        );
      }
      if (ait->second.inquiryCancelPending) {
        deferConnect = true;
        enqueueDeferredConnectLocked(
            ait->second,
            DeferredConnect{
                .devicePath = dev.path,
                .addr = addr,
                .isPair = false,
                .retryCount = 0U,
                .notBeforeMs = 0U,
            }
        );
      }
    }
    if (needStopDiscovery) {
      if (!m_backend.stopDiscovery(adapterId).has_value()) {
        std::vector<ReadyConnect> ready;
        {
          const std::scoped_lock lock(m_mutex);
          clearInquiryCancelAndCollectLocked(adapterId, ready);
          std::erase_if(ready, [&](const ReadyConnect& rc) { return rc.devicePath == createdPath; });
        }
        executeReadyConnects(ready);
        deferConnect = false;
      }
    }
    dispatchEvents(events);
    if (!deferConnect) {
      if (auto r = m_backend.connectDevice(adapterId, addr); !r.has_value()) {
        return std::unexpected(r.error());
      }
    }
    return createdPath;
  }

  Result<void>
  BluetoothManager::setDeviceProperty(std::string_view devicePath, std::string_view name, const PropertyValue& value) {
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      DeviceState& dev = dit->second;
      const auto ait = m_adaptersByPath.find(dev.adapterPath);
      const BdAddr adapterAddr = (ait != m_adaptersByPath.end()) ? ait->second.state.address : BdAddr{};

      if (name == "Trusted") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "Trusted expects boolean");
        }
        dev.trusted = value.boolVal;
      } else if (name == "Blocked") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "Blocked expects boolean");
        }
        dev.blocked = value.boolVal;
        if (dev.blocked && dev.connected && dev.aclHandle != 0U && ait != m_adaptersByPath.end()) {
          std::ignore = m_backend.disconnectDevice(ait->second.state.id, dev.aclHandle);
        }
      } else if (name == "WakeAllowed") {
        if (value.kind != PropertyValueKind::Bool) {
          return makeError(BluezError::InvalidArguments, "WakeAllowed expects boolean");
        }
        dev.wakeAllowed = value.boolVal;
      } else if (name == "Alias") {
        if (value.kind != PropertyValueKind::String || !isValidUtf8Text(value.strVal, 248U)) {
          return makeError(BluezError::InvalidArguments, "Alias expects valid UTF-8 string <= 248 bytes");
        }
        if (!value.strVal.empty()) {
          dev.alias = value.strVal;
        } else {
          dev.alias = dev.name.empty() ? dev.address.toString() : dev.name;
        }
      } else {
        return makeError(BluezError::InvalidArguments, "read-only or unknown Device1 property: " + std::string(name));
      }

      if (!adapterAddr.isZero()) {
        std::ignore = m_store.saveDevice(adapterAddr, dev);
      }
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DevicePropertiesChanged,
              .objectPath = dev.path,
              .changedProperties = {std::string(name)},
              .device = dev,
          }
      );
    }
    dispatchEvents(events);
    return {};
  }

  void BluetoothManager::connectDeviceAsync(std::string_view devicePath, const CompletionCallback& cb) {
    std::vector<ManagerEvent> events;
    std::string adapterId;
    BdAddr addr{};
    bool needStopDiscovery = false;
    bool deferConnect = false;
    bool coalesced = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        cb(makeError(BluezError::DoesNotExist, "device not found"));
        return;
      }
      if (dit->second.blocked) {
        cb(makeError(BluezError::Failed, "device is blocked"));
        return;
      }
      if (dit->second.connected) {
        cb({});
        return;
      }
      const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
      if (ait == m_adaptersByPath.end() || !ait->second.state.powered) {
        cb(makeError(BluezError::NotReady, "adapter is not powered"));
        return;
      }
      auto& ops = m_pendingOps[std::string(devicePath)];
      if (!ops.empty()) {
        ops.push_back(PendingOp{.cb = cb, .isPair = false, .startedMs = m_lastNowMs});
        coalesced = true;
      } else {
        adapterId = ait->second.state.id;
        addr = dit->second.address;
        cancelDiscoveryForConnectLocked(ait->second, m_lastNowMs, events, needStopDiscovery);
        ops.push_back(PendingOp{.cb = cb, .isPair = false, .startedMs = m_lastNowMs});
        if (ait->second.inquiryCancelPending) {
          deferConnect = true;
          enqueueDeferredConnectLocked(
              ait->second,
              DeferredConnect{
                  .devicePath = std::string(devicePath),
                  .addr = addr,
                  .isPair = false,
                  .retryCount = 0U,
                  .notBeforeMs = 0U,
              }
          );
        }
      }
    }

    if (coalesced) {
      return;
    }

    if (needStopDiscovery) {
      if (!m_backend.stopDiscovery(adapterId).has_value()) {
        std::vector<ReadyConnect> ready;
        {
          const std::scoped_lock lock(m_mutex);
          clearInquiryCancelAndCollectLocked(adapterId, ready);
        }
        dispatchEvents(events);
        executeReadyConnects(ready);
        return;
      }
    }
    dispatchEvents(events);

    if (deferConnect) {
      return;
    }

    if (auto r = m_backend.connectDevice(adapterId, addr); !r.has_value()) {
      std::vector<CompletionCallback> callbacks;
      {
        const std::scoped_lock lock(m_mutex);
        settlePendingOpsLocked(std::string(devicePath), r, callbacks);
      }
      for (auto& fn : callbacks) {
        if (fn) {
          fn(r);
        }
      }
    }
  }

  Result<void> BluetoothManager::disconnectDevice(std::string_view devicePath) {
    std::vector<ManagerEvent> events;
    std::string stopAdapterId;
    BdAddr stopAddr{};
    std::uint16_t aclHandle = 0U;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      if (!dit->second.connected) {
        return makeError(BluezError::NotConnected, "device is not connected");
      }
      const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      stopAdapterId = ait->second.state.id;
      stopAddr = dit->second.address;
      aclHandle = dit->second.aclHandle;
    }

    // Update immediately only for handle=0 stubs; real HCI adapters emit DisconnectionComplete.
    if (aclHandle == 0U) {
      if (auto r = m_backend.disconnectDevice(stopAdapterId, aclHandle); !r.has_value()) {
        return r;
      }
      {
        const std::scoped_lock lock(m_mutex);
        if (auto dit = m_devicesByPath.find(std::string(devicePath));
            dit != m_devicesByPath.end() && dit->second.connected && dit->second.aclHandle == 0U) {
          dit->second.connected = false;
          clearBatteryLocked(dit->second, events);
          reconcileAudioStateLocked(dit->second, events, true);
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::DevicePropertiesChanged,
                  .objectPath = dit->second.path,
                  .changedProperties = {"Connected"},
                  .device = dit->second,
              }
          );
        }
      }
      dispatchEvents(events);
      m_backend.stopAudioSession(stopAdapterId, stopAddr);
      return {};
    }

    // Stop HFP/SCO child sessions before issuing ACL HCI_Disconnect so eSCO/RFCOMM tear down cleanly first.
    m_backend.stopAudioSession(stopAdapterId, stopAddr);
    if (auto r = m_backend.disconnectDevice(stopAdapterId, aclHandle); !r.has_value()) {
      return r;
    }
    return {};
  }

  void BluetoothManager::connectProfileAsync(
      std::string_view devicePath, std::string_view uuid, const CompletionCallback& cb
  ) {
    const auto norm = normalizeUuid(uuid);
    if (!norm.has_value()) {
      cb(makeError(BluezError::InvalidArguments, "invalid UUID"));
      return;
    }
    const bool wantsA2dp = isA2dpAudioUuid(*norm);
    const bool wantsHfp = isHfpAudioUuid(*norm);
    bool alreadyConnected = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        cb(makeError(BluezError::DoesNotExist, "device not found"));
        return;
      }
      if (dit->second.blocked) {
        cb(makeError(BluezError::Failed, "device is blocked"));
        return;
      }
      alreadyConnected = dit->second.connected;
      if (!alreadyConnected) {
        if (wantsA2dp) {
          dit->second.audio.activeProfile = AudioProfile::A2dpSink;
          dit->second.audio.hasProfileOverride = true;
        } else if (wantsHfp) {
          dit->second.audio.activeProfile = AudioProfile::HfpHf;
          dit->second.audio.hasProfileOverride = true;
        }
      }
    }
    if (alreadyConnected) {
      if (wantsA2dp) {
        cb(setAudioProfile(devicePath, "a2dp_sink"));
      } else if (wantsHfp) {
        cb(setAudioProfile(devicePath, "hfp_hf"));
      } else {
        cb({});
      }
      return;
    }
    connectDeviceAsync(devicePath, cb);
  }

  Result<void> BluetoothManager::disconnectProfile(std::string_view devicePath, std::string_view uuid) {
    const auto norm = normalizeUuid(uuid);
    if (!norm.has_value()) {
      return makeError(BluezError::InvalidArguments, "invalid UUID");
    }
    const bool isA2dp = isA2dpAudioUuid(*norm);
    const bool isHfp = isHfpAudioUuid(*norm);
    bool deactivateAudioOnly = false;
    bool keepForHold = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      if (!dit->second.connected) {
        return makeError(BluezError::NotConnected, "device is not connected");
      }
      const auto& dev = dit->second;
      if ((isA2dp && dev.audio.activeProfile == AudioProfile::A2dpSink)
          || (isHfp && dev.audio.activeProfile == AudioProfile::HfpHf)) {
        deactivateAudioOnly = true;
      } else if (const auto ait = m_adaptersByPath.find(dev.adapterPath); ait != m_adaptersByPath.end()) {
        keepForHold = m_backend.hasL2capHold(ait->second.state.id, dev.address);
      }
    }
    if (deactivateAudioOnly) {
      return setAudioProfile(devicePath, "off");
    }
    if (keepForHold) {
      return {};
    }
    return disconnectDevice(devicePath);
  }

  Result<void> BluetoothManager::setAudioProfile(std::string_view devicePath, std::string_view profile) {
    const auto parsedProfile = parseAudioProfile(profile);
    if (!parsedProfile.has_value()) {
      return makeError(BluezError::InvalidArguments, "invalid audio profile: " + std::string(profile));
    }

    std::string adapterId;
    BdAddr addr{};
    bool connected = false;
    AudioSessionRequest req{};
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      const DeviceState& dev = dit->second;
      if (!dev.audio.present()
          || std::ranges::find(dev.audio.availableProfiles, profile) == dev.audio.availableProfiles.end()) {
        return makeError(BluezError::NotSupported, "audio profile not supported by device");
      }
      const auto ait = m_adaptersByPath.find(dev.adapterPath);
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      adapterId = ait->second.state.id;
      addr = dev.address;
      connected = dev.connected;
      AudioState target = dev.audio;
      target.activeProfile = *parsedProfile;
      req = makeAudioSessionRequest(target);
    }

    if (connected) {
      if (auto r = m_backend.setAudioSession(adapterId, addr, req); !r.has_value()) {
        return r;
      }
    }

    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      DeviceState& dev = dit->second;
      const AudioState prev = dev.audio;
      dev.audio.activeProfile = *parsedProfile;
      dev.audio.hasProfileOverride = true;
      reconcileAudioStateLocked(dev, events, true, &prev);
      if (dev.connected && dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
        deactivateOtherAudioDevicesLocked(dev.path, events);
      }
      if (const auto ait = m_adaptersByPath.find(dev.adapterPath);
          ait != m_adaptersByPath.end() && !ait->second.state.address.isZero()) {
        std::ignore = m_store.saveDevice(ait->second.state.address, dev);
      }
    }
    dispatchEvents(events);
    return {};
  }

  Result<void>
  BluetoothManager::setAudioCodec(std::string_view devicePath, std::string_view codec, std::string_view quality) {
    const auto parsedCodec = parseAudioCodec(codec);
    if (!parsedCodec.has_value() || *parsedCodec == AudioCodec::None) {
      return makeError(BluezError::InvalidArguments, "invalid audio codec: " + std::string(codec));
    }
    std::optional<AudioQuality> parsedQuality;
    if (!quality.empty()) {
      parsedQuality = parseAudioQuality(quality);
      if (!parsedQuality.has_value()) {
        return makeError(BluezError::InvalidArguments, "invalid audio quality: " + std::string(quality));
      }
    }

    std::string adapterId;
    BdAddr addr{};
    bool connected = false;
    AudioSessionRequest req{};
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      const DeviceState& dev = dit->second;
      if (!dev.audio.present() || dev.audio.activeProfile == AudioProfile::Off) {
        return makeError(BluezError::NotSupported, "no active audio profile");
      }
      const auto allowed = dev.audio.availableCodecs();
      if (std::ranges::find(allowed, codec) == allowed.end()) {
        return makeError(BluezError::InvalidArguments, "codec not valid for active audio profile");
      }
      const auto ait = m_adaptersByPath.find(dev.adapterPath);
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      adapterId = ait->second.state.id;
      addr = dev.address;
      connected = dev.connected;
      AudioState target = dev.audio;
      if (target.activeProfile == AudioProfile::A2dpSink) {
        target.preferredA2dpCodec = *parsedCodec;
      } else if (target.activeProfile == AudioProfile::HfpHf) {
        target.preferredHfpCodec = *parsedCodec;
      }
      if (parsedQuality.has_value()) {
        target.quality = *parsedQuality;
      }
      req = makeAudioSessionRequest(target);
    }

    if (connected) {
      if (auto r = m_backend.switchAudioCodec(adapterId, addr, req); !r.has_value()) {
        return r;
      }
    }

    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      DeviceState& dev = dit->second;
      const AudioState prev = dev.audio;
      if (dev.audio.activeProfile == AudioProfile::A2dpSink) {
        dev.audio.preferredA2dpCodec = *parsedCodec;
      } else if (dev.audio.activeProfile == AudioProfile::HfpHf) {
        dev.audio.preferredHfpCodec = *parsedCodec;
      }
      if (parsedQuality.has_value()) {
        dev.audio.quality = *parsedQuality;
      }
      reconcileAudioStateLocked(dev, events, true, &prev);
      if (dev.connected && dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
        deactivateOtherAudioDevicesLocked(dev.path, events);
      }
      if (const auto ait = m_adaptersByPath.find(dev.adapterPath);
          ait != m_adaptersByPath.end() && !ait->second.state.address.isZero()) {
        std::ignore = m_store.saveDevice(ait->second.state.address, dev);
      }
    }
    dispatchEvents(events);
    return {};
  }

  void BluetoothManager::pairDeviceAsync(
      std::string_view devicePath, std::string_view callerSender, const CompletionCallback& cb
  ) {
    std::vector<ManagerEvent> events;
    std::string adapterId;
    BdAddr addr{};
    std::uint16_t existingHandle = 0U;
    bool alreadyConnectedWithHandle = false;
    bool needStopDiscovery = false;
    bool deferConnect = false;
    bool coalesced = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        cb(makeError(BluezError::DoesNotExist, "device not found"));
        return;
      }
      if (dit->second.paired) {
        cb(makeError(BluezError::AlreadyExists, "device already paired"));
        return;
      }
      if (dit->second.blocked) {
        cb(makeError(BluezError::Failed, "device is blocked"));
        return;
      }
      const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
      if (ait == m_adaptersByPath.end() || !ait->second.state.powered) {
        cb(makeError(BluezError::NotReady, "adapter is not powered"));
        return;
      }
      adapterId = ait->second.state.id;
      addr = dit->second.address;
      alreadyConnectedWithHandle = dit->second.connected && dit->second.aclHandle != 0U;
      existingHandle = dit->second.aclHandle;
      auto& ops = m_pendingOps[std::string(devicePath)];
      if (!alreadyConnectedWithHandle && !ops.empty()) {
        ops.push_back(
            PendingOp{
                .cb = cb,
                .isPair = true,
                .initiatorSender = std::string(callerSender),
                .startedMs = m_lastNowMs,
            }
        );
        coalesced = true;
      } else {
        if (!alreadyConnectedWithHandle) {
          cancelDiscoveryForConnectLocked(ait->second, m_lastNowMs, events, needStopDiscovery);
        }
        ops.push_back(
            PendingOp{
                .cb = cb,
                .isPair = true,
                .initiatorSender = std::string(callerSender),
                .startedMs = m_lastNowMs,
            }
        );
        if (!alreadyConnectedWithHandle && ait->second.inquiryCancelPending) {
          deferConnect = true;
          enqueueDeferredConnectLocked(
              ait->second,
              DeferredConnect{
                  .devicePath = std::string(devicePath),
                  .addr = addr,
                  .isPair = true,
                  .retryCount = 0U,
                  .notBeforeMs = 0U,
              }
          );
        }
      }
    }

    if (coalesced) {
      return;
    }

    if (needStopDiscovery) {
      if (!m_backend.stopDiscovery(adapterId).has_value()) {
        std::vector<ReadyConnect> ready;
        {
          const std::scoped_lock lock(m_mutex);
          clearInquiryCancelAndCollectLocked(adapterId, ready);
        }
        dispatchEvents(events);
        executeReadyConnects(ready);
        return;
      }
    }
    dispatchEvents(events);

    if (deferConnect) {
      return;
    }

    const Result<void> cmdRes = alreadyConnectedWithHandle
        ? m_backend.sendHciCommand(adapterId, hci::buildAuthenticationRequestedCmd(existingHandle))
        : m_backend.pairDevice(adapterId, addr);
    if (!cmdRes.has_value()) {
      std::vector<CompletionCallback> callbacks;
      {
        const std::scoped_lock lock(m_mutex);
        settlePendingOpsLocked(std::string(devicePath), cmdRes, callbacks);
      }
      for (auto& fn : callbacks) {
        if (fn) {
          fn(cmdRes);
        }
      }
    }
  }

  Result<void> BluetoothManager::cancelPairing(std::string_view devicePath) {
    std::vector<CompletionCallback> callbacks;
    std::string adapterId;
    BdAddr addr{};
    std::string ownerHint;
    bool shouldCancelConnect = false;
    {
      const std::scoped_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      adapterId = ait->second.state.id;
      addr = dit->second.address;
      shouldCancelConnect = !dit->second.connected;
      const std::string dpath(devicePath);
      m_pendingSspDevices.erase(dpath);
      ownerHint = pendingOwnerHintLocked(dpath);
      settlePendingOpsLocked(dpath, makeError(BluezError::AuthenticationCanceled, "pairing canceled"), callbacks);
    }

    if (shouldCancelConnect) {
      m_backend.cancelConnect(adapterId, addr);
    }
    std::ignore = m_backend.cancelPairing(adapterId, addr);
    if (const auto agent = m_agents.selectAgent(ownerHint)) {
      m_agentClient.cancel(*agent);
    }
    for (auto& cb : callbacks) {
      if (cb) {
        cb(makeError(BluezError::AuthenticationCanceled, "pairing canceled"));
      }
    }
    return {};
  }

  Result<void> BluetoothManager::updateDeviceBattery(
      std::string_view devicePath, std::optional<std::uint8_t> percentage, std::string_view source
  ) {
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      DeviceState& dev = dit->second;
      if (!percentage.has_value()) {
        clearBatteryLocked(dev, events);
      } else {
        const std::uint8_t pct = std::min<std::uint8_t>(*percentage, 100U);
        const bool wasPresent = dev.battery.present;
        dev.battery.present = true;
        dev.battery.percentage = pct;
        dev.battery.source = std::string(source);
        if (!wasPresent) {
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::BatteryAdded,
                  .objectPath = dev.path,
                  .device = dev,
              }
          );
        } else {
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::BatteryPropertiesChanged,
                  .objectPath = dev.path,
                  .changedProperties = {"Percentage"},
                  .device = dev,
              }
          );
        }
      }
    }
    dispatchEvents(events);
    return {};
  }

  AudioSessionRequest BluetoothManager::makeAudioSessionRequest(const AudioState& audio) noexcept {
    AudioSessionRequest req{};
    req.profile = audio.activeProfile;
    req.codec = audio.activeCodec();
    req.quality = audio.quality;
    if (audio.activeProfile == AudioProfile::A2dpSink) {
      req.sampleRate = 48000U;
    } else if (audio.activeProfile == AudioProfile::HfpHf) {
      req.sampleRate = (req.codec == AudioCodec::Cvsd) ? 8000U : 16000U;
    } else {
      req.sampleRate = 0U;
    }
    if (audio.activeProfile != AudioProfile::Off) {
      const bool hasA2dp = std::ranges::find(audio.availableProfiles, "a2dp_sink") != audio.availableProfiles.end();
      const bool hasHfp = std::ranges::find(audio.availableProfiles, "hfp_hf") != audio.availableProfiles.end();
      req.enableA2dp = hasA2dp || audio.activeProfile == AudioProfile::A2dpSink;
      req.enableHfp = hasHfp || audio.activeProfile == AudioProfile::HfpHf;
    }
    return req;
  }

  void BluetoothManager::deactivateOtherAudioDevicesLocked(
      std::string_view activeDevicePath, std::vector<ManagerEvent>& events
  ) {
    for (auto& [otherPath, otherDev] : m_devicesByPath) {
      if (otherPath == activeDevicePath
          || !otherDev.connected
          || !otherDev.audio.present()
          || otherDev.audio.activeProfile == AudioProfile::Off) {
        continue;
      }
      const AudioState prev = otherDev.audio;
      otherDev.audio.activeProfile = AudioProfile::Off;
      otherDev.audio.hasProfileOverride = true;
      reconcileAudioStateLocked(otherDev, events, true, &prev);
    }
  }

  void BluetoothManager::revertFailedAudioSession(
      std::string_view adapterId, const BdAddr& addr, std::vector<ManagerEvent>& events
  ) {
    const std::scoped_lock lock(m_mutex);
    const auto pathIt = m_adapterPathById.find(std::string(adapterId));
    if (pathIt == m_adapterPathById.end()) {
      return;
    }
    const std::string dpath = deviceObjectPath(pathIt->second, addr);
    const auto dit = m_devicesByPath.find(dpath);
    if (dit == m_devicesByPath.end()) {
      return;
    }
    DeviceState& dev = dit->second;
    if (!dev.audio.present() || dev.audio.activeProfile == AudioProfile::Off) {
      return;
    }
    const AudioState prev = dev.audio;
    dev.audio.activeProfile = AudioProfile::Off;
    dev.audio.hasProfileOverride = true;
    reconcileAudioStateLocked(dev, events, true, &prev);
  }

  std::vector<std::string> BluetoothManager::collectActiveAudioAdapterIdsLocked() const {
    std::vector<std::string> adapterIds;
    for (const auto& [dpath, dev] : m_devicesByPath) {
      (void)dpath;
      if (!dev.connected || !dev.audio.present() || dev.audio.activeProfile == AudioProfile::Off) {
        continue;
      }
      if (const auto ait = m_adaptersByPath.find(dev.adapterPath);
          ait != m_adaptersByPath.end() && std::ranges::find(adapterIds, ait->second.state.id) == adapterIds.end()) {
        adapterIds.push_back(ait->second.state.id);
      }
    }
    return adapterIds;
  }

  void BluetoothManager::reconcileAudioRuntimeStatus(
      const std::vector<std::string>& adapterIds, std::vector<ManagerEvent>& events
  ) {
    if (adapterIds.empty()) {
      return;
    }
    std::vector<std::pair<std::string, AudioRuntimeStatus>> polled;
    polled.reserve(adapterIds.size());
    for (const auto& adapterId : adapterIds) {
      if (auto status = m_backend.queryAudioStatus(adapterId); status.has_value()) {
        polled.emplace_back(adapterId, std::move(*status));
      }
    }
    if (polled.empty()) {
      return;
    }

    const std::scoped_lock lock(m_mutex);
    for (const auto& [adapterId, status] : polled) {
      const auto pathIt = m_adapterPathById.find(adapterId);
      if (pathIt == m_adapterPathById.end()) {
        continue;
      }
      for (auto& [dpath, dev] : m_devicesByPath) {
        if (dev.adapterPath != pathIt->second
            || !dev.connected
            || !dev.audio.present()
            || dev.audio.activeProfile == AudioProfile::Off) {
          continue;
        }
        if (!status.running || status.addr != dev.address.toString()) {
          const AudioState prev = dev.audio;
          dev.audio.activeProfile = AudioProfile::Off;
          dev.audio.hasProfileOverride = true;
          reconcileAudioStateLocked(dev, events, true, &prev);
          continue;
        }

        std::vector<std::string> changed;
        if (status.codec != AudioCodec::None && status.codec != dev.audio.activeCodec()) {
          if (dev.audio.activeProfile == AudioProfile::A2dpSink
              && (status.codec == AudioCodec::Aac || status.codec == AudioCodec::Sbc)) {
            dev.audio.preferredA2dpCodec = status.codec;
            changed.emplace_back("ActiveCodec");
          } else if (
              dev.audio.activeProfile == AudioProfile::HfpHf
              && (status.codec == AudioCodec::Msbc || status.codec == AudioCodec::Cvsd)
          ) {
            dev.audio.preferredHfpCodec = status.codec;
            changed.emplace_back("ActiveCodec");
          }
        }
        if (status.sampleRate != 0U && status.sampleRate != dev.audio.sampleRate) {
          dev.audio.sampleRate = status.sampleRate;
          changed.emplace_back("SampleRate");
        }
        if (status.channels != 0U && status.channels != dev.audio.channels) {
          dev.audio.channels = status.channels;
          changed.emplace_back("Channels");
        }
        if (!changed.empty()) {
          events.push_back(
              ManagerEvent{
                  .kind = ManagerEventKind::AudioPropertiesChanged,
                  .objectPath = dpath,
                  .changedProperties = std::move(changed),
                  .device = dev,
              }
          );
        }
      }
    }
  }

  void BluetoothManager::reconcileAudioStateLocked(
      DeviceState& dev, std::vector<ManagerEvent>& events, bool emitEvents, const AudioState* explicitPrev
  ) {
    const AudioState prev = explicitPrev != nullptr ? *explicitPrev : dev.audio;
    const bool wasPresent = prev.present();
    const auto prevCodecs = prev.availableCodecs();
    const AudioCodec prevActiveCodec = prev.activeCodec();

    bool hasA2dp = false;
    bool hasHfp = false;
    for (const auto& u : dev.uuids) {
      hasA2dp = hasA2dp || isA2dpAudioUuid(u);
      hasHfp = hasHfp || isHfpAudioUuid(u);
    }

    std::vector<std::string> avail;
    if (hasA2dp) {
      avail.emplace_back("a2dp_sink");
    }
    if (hasHfp) {
      avail.emplace_back("hfp_hf");
    }
    if (hasA2dp || hasHfp) {
      avail.emplace_back("off");
    }
    dev.audio.availableProfiles = std::move(avail);

    if (dev.audio.availableProfiles.empty()) {
      dev.audio.activeProfile = AudioProfile::Off;
      dev.audio.dspDevice.clear();
      dev.audio.sampleRate = 0U;
      dev.audio.channels = 0U;
      if (emitEvents && wasPresent) {
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::AudioRemoved,
                .objectPath = dev.path,
                .device = dev,
            }
        );
      }
      return;
    }

    const std::string curProfStr = audioProfileToString(dev.audio.activeProfile);
    const bool curSupported =
        std::ranges::find(dev.audio.availableProfiles, curProfStr) != dev.audio.availableProfiles.end();
    if (!dev.audio.hasProfileOverride || !curSupported) {
      dev.audio.activeProfile = hasA2dp ? AudioProfile::A2dpSink : AudioProfile::HfpHf;
    }

    if (dev.connected) {
      if (dev.audio.activeProfile == AudioProfile::A2dpSink) {
        dev.audio.dspDevice = "/dev/dsp.bta2dp";
        if (prev.activeProfile != AudioProfile::A2dpSink || dev.audio.sampleRate == 0U) {
          dev.audio.sampleRate = 48000U;
        }
        if (prev.activeProfile != AudioProfile::A2dpSink || dev.audio.channels == 0U) {
          dev.audio.channels = 2U;
        }
      } else if (dev.audio.activeProfile == AudioProfile::HfpHf) {
        dev.audio.dspDevice = "/dev/dsp.bthfp";
        if (prev.activeProfile != AudioProfile::HfpHf
            || prev.activeCodec() != dev.audio.activeCodec()
            || dev.audio.sampleRate == 0U) {
          dev.audio.sampleRate = (dev.audio.preferredHfpCodec == AudioCodec::Cvsd) ? 8000U : 16000U;
        }
        if (prev.activeProfile != AudioProfile::HfpHf || dev.audio.channels == 0U) {
          dev.audio.channels = 1U;
        }
      } else {
        dev.audio.dspDevice.clear();
        dev.audio.sampleRate = 0U;
        dev.audio.channels = 0U;
      }
    } else {
      dev.audio.dspDevice.clear();
      dev.audio.sampleRate = 0U;
      dev.audio.channels = 0U;
    }

    if (!emitEvents) {
      return;
    }

    if (!wasPresent) {
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::AudioAdded,
              .objectPath = dev.path,
              .device = dev,
          }
      );
      return;
    }

    std::vector<std::string> changed;
    if (prev.availableProfiles != dev.audio.availableProfiles) {
      changed.emplace_back("AvailableProfiles");
    }
    if (prev.activeProfile != dev.audio.activeProfile) {
      changed.emplace_back("ActiveProfile");
    }
    if (prevCodecs != dev.audio.availableCodecs()) {
      changed.emplace_back("AvailableCodecs");
    }
    if (prevActiveCodec != dev.audio.activeCodec()) {
      changed.emplace_back("ActiveCodec");
    }
    if (prev.quality != dev.audio.quality) {
      changed.emplace_back("AudioQuality");
    }
    if (prev.dspDevice != dev.audio.dspDevice) {
      changed.emplace_back("DspDevice");
    }
    if (prev.sampleRate != dev.audio.sampleRate) {
      changed.emplace_back("SampleRate");
    }
    if (prev.channels != dev.audio.channels) {
      changed.emplace_back("Channels");
    }
    if (!changed.empty()) {
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::AudioPropertiesChanged,
              .objectPath = dev.path,
              .changedProperties = std::move(changed),
              .device = dev,
          }
      );
    }
  }

  void BluetoothManager::clearBatteryLocked(DeviceState& dev, std::vector<ManagerEvent>& events) {
    if (!dev.battery.present) {
      return;
    }
    dev.battery = BatteryState{};
    events.push_back(
        ManagerEvent{
            .kind = ManagerEventKind::BatteryRemoved,
            .objectPath = dev.path,
            .device = dev,
        }
    );
  }

  bool BluetoothManager::matchesFilter(const DeviceState& dev, const DiscoveryFilter& filter) {
    if (filter.rssi.has_value() && (!dev.rssi.has_value() || *dev.rssi < *filter.rssi)) {
      return false;
    }
    if (!filter.pattern.empty()) {
      const bool nameMatch = ciContains(dev.name, filter.pattern)
          || ciContains(dev.alias, filter.pattern)
          || ciContains(dev.address.toString(), filter.pattern);
      if (!nameMatch) {
        return false;
      }
    }
    if (!filter.uuids.empty()) {
      bool anyUuid = false;
      for (const auto& req : filter.uuids) {
        if (std::ranges::find(dev.uuids, req) != dev.uuids.end()) {
          anyUuid = true;
          break;
        }
      }
      if (!anyUuid) {
        return false;
      }
    }
    return true;
  }

  bool BluetoothManager::passesAnyDiscoveryFilterLocked(const AdapterEntry& adapter, const DeviceState& dev) {
    if (adapter.activeDiscoverySenders.empty()) {
      return true;
    }
    return std::ranges::any_of(adapter.activeDiscoverySenders, [&](const auto& kv) {
      return matchesFilter(dev, kv.second);
    });
  }

  void BluetoothManager::cancelDiscoveryForConnectLocked(
      AdapterEntry& adapter, std::uint64_t nowMs, std::vector<ManagerEvent>& events, bool& needStopDiscovery
  ) {
    needStopDiscovery = false;
    if (!adapter.state.discovering && adapter.activeDiscoverySenders.empty()) {
      return;
    }
    adapter.state.discovering = false;
    adapter.activeDiscoverySenders.clear();
    adapter.inquiryCancelPending = true;
    adapter.inquiryCancelDeadlineMs = nowMs + kInquiryCancelFallbackMs;
    events.push_back(
        ManagerEvent{
            .kind = ManagerEventKind::AdapterPropertiesChanged,
            .objectPath = adapter.state.path,
            .changedProperties = {"Discovering"},
            .adapter = adapter.state,
        }
    );
    needStopDiscovery = true;
  }

  void BluetoothManager::enqueueDeferredConnectLocked(AdapterEntry& adapter, DeferredConnect item) {
    const auto it = std::ranges::find_if(adapter.deferredConnects, [&](const DeferredConnect& existing) {
      return existing.devicePath == item.devicePath;
    });
    if (it != adapter.deferredConnects.end()) {
      it->isPair = it->isPair && item.isPair;
      it->retryCount = std::max(it->retryCount, item.retryCount);
      it->notBeforeMs = std::max(it->notBeforeMs, item.notBeforeMs);
      return;
    }
    adapter.deferredConnects.push_back(std::move(item));
  }

  void BluetoothManager::collectReadyDeferredConnectsLocked(
      AdapterEntry& adapter, std::uint64_t nowMs, std::vector<ReadyConnect>& out
  ) {
    if (adapter.inquiryCancelPending) {
      if (adapter.inquiryCancelDeadlineMs > 0U && nowMs >= adapter.inquiryCancelDeadlineMs) {
        adapter.inquiryCancelPending = false;
        adapter.inquiryCancelDeadlineMs = 0U;
      } else {
        return;
      }
    }
    if (adapter.deferredConnects.empty() || !adapter.state.powered) {
      return;
    }
    std::vector<DeferredConnect> remaining;
    for (auto& item : adapter.deferredConnects) {
      if (item.notBeforeMs == 0U || nowMs >= item.notBeforeMs) {
        out.push_back(
            ReadyConnect{
                .adapterId = adapter.state.id,
                .devicePath = item.devicePath,
                .addr = item.addr,
                .isPair = item.isPair,
            }
        );
      } else {
        remaining.push_back(std::move(item));
      }
    }
    adapter.deferredConnects = std::move(remaining);
  }

  void BluetoothManager::executeReadyConnects(const std::vector<ReadyConnect>& readyConnects) {
    for (const auto& rc : readyConnects) {
      const Result<void> res =
          rc.isPair ? m_backend.pairDevice(rc.adapterId, rc.addr) : m_backend.connectDevice(rc.adapterId, rc.addr);
      if (!res.has_value()) {
        std::vector<CompletionCallback> callbacks;
        {
          const std::scoped_lock lock(m_mutex);
          settlePendingOpsLocked(rc.devicePath, res, callbacks);
        }
        for (auto& fn : callbacks) {
          if (fn) {
            fn(res);
          }
        }
      }
    }
  }

  void BluetoothManager::eraseDeferredConnectLocked(std::string_view devPath) {
    for (auto& [path, entry] : m_adaptersByPath) {
      std::erase_if(entry.deferredConnects, [&](const DeferredConnect& dc) { return dc.devicePath == devPath; });
    }
  }

  void
  BluetoothManager::clearInquiryCancelAndCollectLocked(std::string_view adapterId, std::vector<ReadyConnect>& out) {
    if (const auto pathIt = m_adapterPathById.find(std::string(adapterId)); pathIt != m_adapterPathById.end()) {
      if (const auto ait = m_adaptersByPath.find(pathIt->second); ait != m_adaptersByPath.end()) {
        ait->second.inquiryCancelPending = false;
        ait->second.inquiryCancelDeadlineMs = 0U;
        collectReadyDeferredConnectsLocked(ait->second, m_lastNowMs, out);
      }
    }
  }

  DeviceState& BluetoothManager::ensureDeviceLocked(AdapterEntry& adapter, const BdAddr& addr, bool& created) {
    const std::string path = deviceObjectPath(adapter.state.path, addr);
    if (const auto it = m_devicesByPath.find(path); it != m_devicesByPath.end()) {
      created = false;
      return it->second;
    }
    created = true;
    DeviceState dev{};
    dev.adapterPath = adapter.state.path;
    dev.path = path;
    dev.address = addr;
    dev.alias = addr.toString();
    auto [inserted, ok] = m_devicesByPath.emplace(path, std::move(dev));
    return inserted->second;
  }

  void BluetoothManager::settlePendingOpsLocked(
      const std::string& devPath, Result<void> /*result*/, std::vector<CompletionCallback>& callbacks
  ) {
    eraseDeferredConnectLocked(devPath);
    const auto it = m_pendingOps.find(devPath);
    if (it == m_pendingOps.end()) {
      return;
    }
    for (auto& op : it->second) {
      if (op.cb) {
        callbacks.push_back(std::move(op.cb));
      }
    }
    m_pendingOps.erase(it);
  }

  void
  BluetoothManager::settleConnectOpsLocked(const std::string& devPath, std::vector<CompletionCallback>& callbacks) {
    eraseDeferredConnectLocked(devPath);
    const auto it = m_pendingOps.find(devPath);
    if (it == m_pendingOps.end()) {
      return;
    }
    std::vector<PendingOp> remaining;
    for (auto& op : it->second) {
      if (op.isPair) {
        remaining.push_back(std::move(op));
      } else if (op.cb) {
        callbacks.push_back(std::move(op.cb));
      }
    }
    if (remaining.empty()) {
      m_pendingOps.erase(it);
    } else {
      it->second = std::move(remaining);
    }
  }

  bool BluetoothManager::hasPendingPairLocked(const std::string& devPath) const {
    const auto it = m_pendingOps.find(devPath);
    if (it == m_pendingOps.end()) {
      return false;
    }
    return std::ranges::any_of(it->second, [](const PendingOp& op) { return op.isPair; });
  }

  std::string BluetoothManager::pendingOwnerHintLocked(const std::string& devPath) const {
    const auto it = m_pendingOps.find(devPath);
    if (it == m_pendingOps.end()) {
      return {};
    }
    for (const auto& op : it->second) {
      if (!op.initiatorSender.empty()) {
        return op.initiatorSender;
      }
    }
    return {};
  }

  void BluetoothManager::dispatchEvents(const std::vector<ManagerEvent>& events) {
    for (const auto& ev : events) {
      m_notifier.notify(ev);
    }
  }

  void BluetoothManager::onInquiryEntryLocked(
      AdapterEntry& adapter, const hci::DiscoveryEntry& entry, std::vector<ManagerEvent>& events
  ) {
    if (entry.address.isZero()) {
      return;
    }
    bool created = false;
    DeviceState& dev = ensureDeviceLocked(adapter, entry.address, created);
    std::vector<std::string> changed;

    if (entry.deviceClass != 0U && dev.deviceClass != entry.deviceClass) {
      dev.deviceClass = entry.deviceClass;
      changed.emplace_back("Class");
      const std::string_view newIcon = hci::iconForClassOfDevice(entry.deviceClass);
      if (!newIcon.empty() && dev.icon != newIcon) {
        dev.icon = std::string(newIcon);
        changed.emplace_back("Icon");
      }
    }
    if (entry.rssi.has_value()) {
      const auto rssiVal = static_cast<std::int16_t>(static_cast<int>(*entry.rssi));
      if (!dev.rssi.has_value() || *dev.rssi != rssiVal) {
        dev.rssi = rssiVal;
        changed.emplace_back("RSSI");
      }
    }
    if (!entry.eir.localName.empty() && dev.name != entry.eir.localName) {
      const bool updateAlias = (dev.alias == dev.name || dev.alias == dev.address.toString() || dev.alias.empty());
      dev.name = entry.eir.localName;
      changed.emplace_back("Name");
      if (updateAlias) {
        dev.alias = entry.eir.localName;
        changed.emplace_back("Alias");
      }
    }
    if (entry.eir.txPower.has_value()) {
      const auto txVal = static_cast<std::int16_t>(static_cast<int>(*entry.eir.txPower));
      if (!dev.txPower.has_value() || *dev.txPower != txVal) {
        dev.txPower = txVal;
        changed.emplace_back("TxPower");
      }
    }
    if (entry.eir.appearance.has_value() && dev.appearance != *entry.eir.appearance) {
      dev.appearance = *entry.eir.appearance;
      changed.emplace_back("Appearance");
    }
    if (!entry.eir.serviceUuids.empty() && mergeUuids(dev.uuids, entry.eir.serviceUuids)) {
      changed.emplace_back("UUIDs");
    }
    reconcileAudioStateLocked(dev, events, !created);

    if (!passesAnyDiscoveryFilterLocked(adapter, dev)) {
      if (created) {
        m_devicesByPath.erase(dev.path);
      }
      return;
    }

    if (created) {
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DeviceAdded,
              .objectPath = dev.path,
              .device = dev,
          }
      );
    } else if (!changed.empty()) {
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DevicePropertiesChanged,
              .objectPath = dev.path,
              .changedProperties = std::move(changed),
              .device = dev,
          }
      );
    }
  }

  void BluetoothManager::onConnectionCompleteLocked(
      AdapterEntry& adapter, const hci::EvtConnectionComplete& ev, std::vector<ManagerEvent>& events,
      std::vector<CompletionCallback>& callbacks
  ) {
    if (ev.linkType != hci::kLinkTypeAcl) {
      return;
    }
    if (ev.status != 0U) {
      const std::string path = deviceObjectPath(adapter.state.path, ev.address);
      settlePendingOpsLocked(
          path, makeError(hci::mapHciStatusToBluezError(ev.status), "HCI connection failed"), callbacks
      );
      return;
    }
    bool created = false;
    DeviceState& dev = ensureDeviceLocked(adapter, ev.address, created);
    dev.connected = true;
    dev.aclHandle = ev.handle;

    bool uuidsChanged = false;
    const bool deferSdpUntilEncrypted =
        (ev.encryptionEnabled == 0U) && (dev.paired || dev.hasLinkKey || hasPendingPairLocked(dev.path));
    if (!deferSdpUntilEncrypted) {
      if (const auto sdpUuids = m_backend.querySdpUuids(adapter.state.id, ev.address); !sdpUuids.empty()) {
        uuidsChanged = mergeUuids(dev.uuids, sdpUuids);
        dev.servicesResolved = true;
      }
    }
    reconcileAudioStateLocked(dev, events, !created);
    if (dev.connected && dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
      deactivateOtherAudioDevicesLocked(dev.path, events);
    }

    if (created) {
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DeviceAdded,
              .objectPath = dev.path,
              .device = dev,
          }
      );
    } else {
      std::vector<std::string> changed{"Connected", "ServicesResolved"};
      if (uuidsChanged) {
        changed.emplace_back("UUIDs");
      }
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DevicePropertiesChanged,
              .objectPath = dev.path,
              .changedProperties = std::move(changed),
              .device = dev,
          }
      );
    }
    settleConnectOpsLocked(dev.path, callbacks);
  }

  void BluetoothManager::onDisconnectionCompleteLocked(
      AdapterEntry& adapter, const hci::EvtDisconnectionComplete& ev, std::vector<ManagerEvent>& events,
      std::vector<CompletionCallback>& callbacks, std::optional<BdAddr>& stoppedAudioAddr
  ) {
    if (ev.status != 0U) {
      return;
    }
    for (auto& [dpath, dev] : m_devicesByPath) {
      if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
        dev.connected = false;
        dev.aclHandle = 0U;
        dev.rssi.reset();
        stoppedAudioAddr = dev.address;
        clearBatteryLocked(dev, events);
        reconcileAudioStateLocked(dev, events, true);
        events.push_back(
            ManagerEvent{
                .kind = ManagerEventKind::DevicePropertiesChanged,
                .objectPath = dpath,
                .changedProperties = {"Connected"},
                .device = dev,
            }
        );
        settlePendingOpsLocked(dpath, makeError(hci::mapHciStatusToBluezError(ev.reason), "disconnected"), callbacks);
        break;
      }
    }
  }

  void BluetoothManager::handleHciEvent(std::string_view adapterId, const hci::DecodedHciEvent& event) {
    std::vector<ManagerEvent> events;
    std::vector<CompletionCallback> callbacks;
    Result<void> opResult = {};

    struct AgentDispatch {
      AgentRegistration agent;
      PairingRequest req;
      std::string adapterId;
      BdAddr addr{};
    };
    std::optional<AgentDispatch> pendingAgentDispatch;
    std::vector<std::uint8_t> immediateHciReply;
    std::optional<AudioSessionStart> pendingAudioStart;
    std::optional<BdAddr> stoppedAudioAddr;
    std::vector<ReadyConnect> readyConnects;
    std::vector<std::pair<std::string, BdAddr>> cancelConnectTargets;

    {
      const std::scoped_lock lock(m_mutex);
      const auto pathIt = m_adapterPathById.find(std::string(adapterId));
      if (pathIt == m_adapterPathById.end()) {
        return;
      }
      auto ait = m_adaptersByPath.find(pathIt->second);
      if (ait == m_adaptersByPath.end()) {
        return;
      }
      AdapterEntry& adapter = ait->second;

      std::visit(
          Overloaded{
              [&](const hci::EvtInquiryComplete&) {
                if (adapter.inquiryCancelPending) {
                  adapter.inquiryCancelPending = false;
                  adapter.inquiryCancelDeadlineMs = 0U;
                  collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
                }
                if (!adapter.activeDiscoverySenders.empty() && adapter.state.powered && adapter.state.discovering) {
                  // BlueZ keeps inquiry scanning continuous until all discovery clients call StopDiscovery.
                  std::ignore = m_backend.startDiscovery(adapter.state.id);
                }
              },
              [&](const hci::EvtCommandComplete& ev) {
                if (ev.opcode == hci::kOpInquiryCancel && adapter.inquiryCancelPending) {
                  adapter.inquiryCancelPending = false;
                  adapter.inquiryCancelDeadlineMs = 0U;
                  collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
                }
              },
              [&](const hci::EvtCommandStatus& ev) {
                if (ev.opcode == hci::kOpCreateConnection && ev.status != 0U) {
                  const auto err =
                      makeError(hci::mapHciStatusToBluezError(ev.status), "HCI connection command rejected");
                  std::vector<std::string> candidatePaths;
                  for (const auto& [dpath, ops] : m_pendingOps) {
                    if (ops.empty()) {
                      continue;
                    }
                    const auto dit = m_devicesByPath.find(dpath);
                    if (dit == m_devicesByPath.end()
                        || dit->second.adapterPath != adapter.state.path
                        || dit->second.connected) {
                      continue;
                    }
                    const bool isDeferred =
                        std::ranges::any_of(adapter.deferredConnects, [&](const DeferredConnect& dc) {
                          return dc.devicePath == dpath;
                        });
                    if (!isDeferred) {
                      candidatePaths.push_back(dpath);
                    }
                  }
                  for (const auto& dpath : candidatePaths) {
                    const auto dit = m_devicesByPath.find(dpath);
                    if (dit == m_devicesByPath.end()) {
                      continue;
                    }
                    const BdAddr devAddr = dit->second.address;
                    cancelConnectTargets.emplace_back(adapter.state.id, devAddr);
                    auto& ops = m_pendingOps.at(dpath);
                    const bool canRetry = (ev.status == 0x0CU)
                        && std::ranges::any_of(ops, [](const PendingOp& op) { return op.retries == 0U; });
                    if (canRetry) {
                      for (auto& op : ops) {
                        ++op.retries;
                      }
                      const bool allPair = std::ranges::all_of(ops, [](const PendingOp& op) { return op.isPair; });
                      enqueueDeferredConnectLocked(
                          adapter,
                          DeferredConnect{
                              .devicePath = dpath,
                              .addr = devAddr,
                              .isPair = allPair,
                              .retryCount = 1U,
                              .notBeforeMs = m_lastNowMs + kCommandDisallowedRetryMs,
                          }
                      );
                    } else {
                      opResult = err;
                      settlePendingOpsLocked(dpath, err, callbacks);
                    }
                  }
                }
              },
              [&](const hci::EvtInquiryResult& ev) {
                for (const auto& entry : ev.entries) {
                  onInquiryEntryLocked(adapter, entry, events);
                }
              },
              [&](const hci::EvtRemoteNameComplete& ev) {
                if (ev.status != 0U || ev.name.empty()) {
                  return;
                }
                bool created = false;
                DeviceState& dev = ensureDeviceLocked(adapter, ev.address, created);
                if (dev.name != ev.name) {
                  const bool updateAlias =
                      (dev.alias == dev.name || dev.alias == dev.address.toString() || dev.alias.empty());
                  dev.name = ev.name;
                  if (updateAlias) {
                    dev.alias = ev.name;
                  }
                  events.push_back(
                      ManagerEvent{
                          .kind = created ? ManagerEventKind::DeviceAdded : ManagerEventKind::DevicePropertiesChanged,
                          .objectPath = dev.path,
                          .changedProperties = {"Name", "Alias"},
                          .device = dev,
                      }
                  );
                }
              },
              [&](const hci::EvtConnectionComplete& ev) {
                if (ev.linkType != hci::kLinkTypeAcl) {
                  return;
                }
                if (ev.status != 0U) {
                  opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "HCI connection failed");
                  cancelConnectTargets.emplace_back(adapter.state.id, ev.address);
                }
                onConnectionCompleteLocked(adapter, ev, events, callbacks);
                if (ev.status == 0U) {
                  const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                  if (const auto dit = m_devicesByPath.find(dpath); dit != m_devicesByPath.end()) {
                    if (ev.encryptionEnabled == 0U
                        && (dit->second.paired || dit->second.hasLinkKey || hasPendingPairLocked(dpath))) {
                      immediateHciReply = hci::buildAuthenticationRequestedCmd(ev.handle);
                    } else if (
                        ev.encryptionEnabled != 0U
                        && dit->second.audio.present()
                        && dit->second.audio.activeProfile != AudioProfile::Off
                    ) {
                      pendingAudioStart = AudioSessionStart{
                          .adapterId = adapter.state.id,
                          .addr = dit->second.address,
                          .request = makeAudioSessionRequest(dit->second.audio),
                      };
                    }
                  }
                }
              },
              [&](const hci::EvtDisconnectionComplete& ev) {
                opResult = makeError(hci::mapHciStatusToBluezError(ev.reason), "HCI disconnected");
                onDisconnectionCompleteLocked(adapter, ev, events, callbacks, stoppedAudioAddr);
              },
              [&](const hci::EvtIoCapabilityRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dpath));
                const std::uint8_t ioCap =
                    agent.has_value() ? hci::capabilityToIoCap(agent->capability) : static_cast<std::uint8_t>(0x03U);
                immediateHciReply = hci::buildIoCapReplyCmd(ev.address, ioCap, 0x04U);
              },
              [&](const hci::EvtUserConfirmationRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dpath))) {
                  m_pendingSspDevices.insert(dpath);
                  pendingAgentDispatch = AgentDispatch{
                      .agent = *agent,
                      .req =
                          PairingRequest{
                              .kind = PairingKind::Confirmation, .devicePath = dpath, .passkey = ev.numericValue
                          },
                      .adapterId = adapter.state.id,
                      .addr = ev.address,
                  };
                } else {
                  immediateHciReply = hci::buildBdAddrOnlyCmd(hci::kOpUserConfirmationNegReply, ev.address);
                }
              },
              [&](const hci::EvtUserPasskeyRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dpath))) {
                  pendingAgentDispatch = AgentDispatch{
                      .agent = *agent,
                      .req = PairingRequest{.kind = PairingKind::Passkey, .devicePath = dpath},
                      .adapterId = adapter.state.id,
                      .addr = ev.address,
                  };
                } else {
                  immediateHciReply = hci::buildBdAddrOnlyCmd(hci::kOpUserPasskeyNegReply, ev.address);
                }
              },
              [&](const hci::EvtUserPasskeyNotification& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dpath))) {
                  pendingAgentDispatch = AgentDispatch{
                      .agent = *agent,
                      .req =
                          PairingRequest{
                              .kind = PairingKind::DisplayPasskey,
                              .devicePath = dpath,
                              .passkey = ev.passkey,
                              .entered = 0U
                          },
                      .adapterId = adapter.state.id,
                      .addr = ev.address,
                  };
                }
              },
              [&](const hci::EvtPinCodeRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dpath))) {
                  pendingAgentDispatch = AgentDispatch{
                      .agent = *agent,
                      .req = PairingRequest{.kind = PairingKind::PinCode, .devicePath = dpath},
                      .adapterId = adapter.state.id,
                      .addr = ev.address,
                  };
                } else {
                  immediateHciReply = hci::buildBdAddrOnlyCmd(hci::kOpPinCodeRequestNegReply, ev.address);
                }
              },
              [&](const hci::EvtLinkKeyRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto dit = m_devicesByPath.find(dpath);
                    dit != m_devicesByPath.end() && dit->second.hasLinkKey) {
                  immediateHciReply = hci::buildLinkKeyReplyCmd(ev.address, dit->second.linkKey);
                } else {
                  immediateHciReply = hci::buildBdAddrOnlyCmd(hci::kOpLinkKeyRequestNegReply, ev.address);
                }
              },
              [&](const hci::EvtLinkKeyNotification& ev) {
                bool created = false;
                DeviceState& dev = ensureDeviceLocked(adapter, ev.address, created);
                dev.linkKey = ev.linkKey;
                dev.linkKeyType = ev.keyType;
                dev.hasLinkKey = true;
                dev.paired = true;
                dev.bonded = true;
                std::ignore = m_store.saveDevice(adapter.state.address, dev);
                events.push_back(
                    ManagerEvent{
                        .kind = created ? ManagerEventKind::DeviceAdded : ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dev.path,
                        .changedProperties = {"Paired", "Bonded"},
                        .device = dev,
                    }
                );
                settlePendingOpsLocked(dev.path, {}, callbacks);
              },
              [&](const hci::EvtSimplePairingComplete& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                m_pendingSspDevices.erase(dpath);
                if (ev.status != 0U) {
                  opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "simple pairing failed");
                  settlePendingOpsLocked(dpath, opResult, callbacks);
                }
              },
              [&](const hci::EvtAuthenticationComplete& ev) {
                for (auto& [dpath, dev] : m_devicesByPath) {
                  if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
                    if (ev.status == 0U) {
                      dev.paired = true;
                      std::ignore = m_store.saveDevice(adapter.state.address, dev);
                      events.push_back(
                          ManagerEvent{
                              .kind = ManagerEventKind::DevicePropertiesChanged,
                              .objectPath = dpath,
                              .changedProperties = {"Paired"},
                              .device = dev,
                          }
                      );
                      immediateHciReply = hci::buildSetConnectionEncryptionCmd(ev.handle, true);
                    } else {
                      opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "authentication failed");
                    }
                    settlePendingOpsLocked(dpath, opResult, callbacks);
                    break;
                  }
                }
              },
              [&](const hci::EvtEncryptionChange& ev) {
                if (ev.status != 0U || ev.enabled == 0U) {
                  return;
                }
                for (auto& [dpath, dev] : m_devicesByPath) {
                  if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
                    if (!dev.servicesResolved) {
                      if (const auto sdpUuids = m_backend.querySdpUuids(adapter.state.id, dev.address);
                          !sdpUuids.empty()) {
                        mergeUuids(dev.uuids, sdpUuids);
                        dev.servicesResolved = true;
                        reconcileAudioStateLocked(dev, events, true);
                        if (dev.connected && dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
                          deactivateOtherAudioDevicesLocked(dev.path, events);
                        }
                        std::ignore = m_store.saveDevice(adapter.state.address, dev);
                        events.push_back(
                            ManagerEvent{
                                .kind = ManagerEventKind::DevicePropertiesChanged,
                                .objectPath = dpath,
                                .changedProperties = {"UUIDs", "ServicesResolved"},
                                .device = dev,
                            }
                        );
                      }
                    }
                    if (dev.audio.present() && dev.audio.activeProfile != AudioProfile::Off) {
                      deactivateOtherAudioDevicesLocked(dev.path, events);
                      pendingAudioStart = AudioSessionStart{
                          .adapterId = adapter.state.id,
                          .addr = dev.address,
                          .request = makeAudioSessionRequest(dev.audio),
                      };
                    }
                    break;
                  }
                }
              },
              [&](const auto&) {},
          },
          event
      );
    }

    if (stoppedAudioAddr.has_value()) {
      dispatchEvents(events);
      events.clear();
      m_backend.stopAudioSession(adapterId, *stoppedAudioAddr);
    }
    if (pendingAudioStart.has_value()) {
      if (const auto r = m_backend.setAudioSession(
              pendingAudioStart->adapterId, pendingAudioStart->addr, pendingAudioStart->request
          );
          !r.has_value()) {
        revertFailedAudioSession(pendingAudioStart->adapterId, pendingAudioStart->addr, events);
      }
    }
    if (!immediateHciReply.empty()) {
      std::ignore = m_backend.sendHciCommand(adapterId, immediateHciReply);
    }
    if (pendingAgentDispatch.has_value()) {
      const auto& dispatch = *pendingAgentDispatch;
      m_agentClient.request(dispatch.agent, dispatch.req, [this, dispatch](const PairingReply& reply) {
        std::vector<std::uint8_t> cmd;
        switch (dispatch.req.kind) {
        case PairingKind::Confirmation:
          cmd = hci::buildBdAddrOnlyCmd(
              reply.accepted ? hci::kOpUserConfirmationReply : hci::kOpUserConfirmationNegReply, dispatch.addr
          );
          break;
        case PairingKind::Passkey:
          cmd = reply.accepted ? hci::buildUserPasskeyReplyCmd(dispatch.addr, reply.passkey)
                               : hci::buildBdAddrOnlyCmd(hci::kOpUserPasskeyNegReply, dispatch.addr);
          break;
        case PairingKind::PinCode:
          cmd = reply.accepted ? hci::buildPinCodeReplyCmd(dispatch.addr, reply.pinCode)
                               : hci::buildBdAddrOnlyCmd(hci::kOpPinCodeRequestNegReply, dispatch.addr);
          break;
        default:
          break;
        }
        if (!cmd.empty()) {
          std::ignore = m_backend.sendHciCommand(dispatch.adapterId, cmd);
        }
        if (!reply.accepted) {
          std::vector<CompletionCallback> rejCbs;
          const auto err = makeError(reply.rejectError, "rejected by agent");
          {
            const std::scoped_lock lock(m_mutex);
            m_pendingSspDevices.erase(dispatch.req.devicePath);
            settlePendingOpsLocked(dispatch.req.devicePath, err, rejCbs);
          }
          for (auto& fn : rejCbs) {
            if (fn) {
              fn(err);
            }
          }
        }
      });
    }

    for (const auto& [cid, caddr] : cancelConnectTargets) {
      m_backend.cancelConnect(cid, caddr);
    }
    executeReadyConnects(readyConnects);
    dispatchEvents(events);
    for (auto& fn : callbacks) {
      if (fn) {
        fn(opResult);
      }
    }
  }

} // namespace bsdbluezd

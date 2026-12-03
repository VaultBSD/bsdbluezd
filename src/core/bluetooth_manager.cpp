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

    void mergeUuids(std::vector<std::string>& target, const std::vector<std::string>& incoming) {
      for (const auto& u : incoming) {
        if (std::ranges::find(target, u) == target.end()) {
          target.push_back(u);
        }
      }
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
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;

      std::set<std::string> seenPaths;
      for (const auto& info : *listed) {
        const std::uint32_t idx = parseAdapterIndex(info.id);
        const std::string path = adapterObjectPath(idx);
        seenPaths.insert(path);
        adoptAdapterLocked(info, nowMs, events);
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

    dispatchEvents(events);
    return {};
  }

  void BluetoothManager::adoptAdapterLocked(
      const AdapterInfo& info, std::uint64_t nowMs, std::vector<ManagerEvent>& events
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
        "0000111e-0000-1000-8000-00805f9b34fb", // Handsfree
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
    for (const auto& remote : info.activeConnections) {
      bool created = false;
      auto& dev = ensureDeviceLocked(m_adaptersByPath.at(path), remote, created);
      dev.connected = true;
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

  void BluetoothManager::tick(std::uint64_t nowMs) {
    std::vector<ManagerEvent> events;
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;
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
      }
    }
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
          std::ignore = m_backend.stopDiscovery(entry.state.id);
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
    {
      const std::scoped_lock lock(m_mutex);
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
          if (st.discoverable) {
            st.discoverable = false;
            st.discoverableDeadlineMs = 0U;
            changed.emplace_back("Discoverable");
          }
          for (auto& [dpath, dev] : m_devicesByPath) {
            if (dev.adapterPath == adapterPath) {
              if (dev.connected) {
                dev.connected = false;
                dev.aclHandle = 0;
                dev.rssi.reset();
                clearBatteryLocked(dev, events);
                events.push_back(
                    ManagerEvent{
                        .kind = ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dpath,
                        .changedProperties = {"Connected"},
                        .device = dev,
                    }
                );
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
    {
      const std::scoped_lock lock(m_mutex);
      const auto ait = m_adaptersByPath.find(std::string(adapterPath));
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      if (!ait->second.state.powered) {
        return makeError(BluezError::NotReady, "adapter is not powered");
      }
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
      if (auto r = m_backend.connectDevice(ait->second.state.id, addr); !r.has_value()) {
        return std::unexpected(r.error());
      }
    }
    dispatchEvents(events);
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
    std::string adapterId;
    BdAddr addr{};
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
      adapterId = ait->second.state.id;
      addr = dit->second.address;
      m_pendingOps[std::string(devicePath)].push_back(PendingOp{.cb = cb, .isPair = false});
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
    {
      const std::scoped_lock lock(m_mutex);
      auto dit = m_devicesByPath.find(std::string(devicePath));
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
      if (auto r = m_backend.disconnectDevice(ait->second.state.id, dit->second.aclHandle); !r.has_value()) {
        return r;
      }
      // Update immediately only if backend doesn't emit async handle=0 stub; real HCI also sends DisconnectionComplete.
      if (dit->second.aclHandle == 0U) {
        dit->second.connected = false;
        clearBatteryLocked(dit->second, events);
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
    connectDeviceAsync(devicePath, cb);
  }

  Result<void> BluetoothManager::disconnectProfile(std::string_view devicePath, std::string_view uuid) {
    const auto norm = normalizeUuid(uuid);
    if (!norm.has_value()) {
      return makeError(BluezError::InvalidArguments, "invalid UUID");
    }
    return disconnectDevice(devicePath);
  }

  void BluetoothManager::pairDeviceAsync(
      std::string_view devicePath, std::string_view callerSender, const CompletionCallback& cb
  ) {
    std::string adapterId;
    BdAddr addr{};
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
      m_pendingOps[std::string(devicePath)].push_back(
          PendingOp{.cb = cb, .isPair = true, .initiatorSender = std::string(callerSender)}
      );
    }

    if (auto r = m_backend.pairDevice(adapterId, addr); !r.has_value()) {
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

  Result<void> BluetoothManager::cancelPairing(std::string_view devicePath) {
    std::vector<CompletionCallback> callbacks;
    std::string adapterId;
    BdAddr addr{};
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
      m_pendingSspDevices.erase(std::string(devicePath));
      settlePendingOpsLocked(
          std::string(devicePath), makeError(BluezError::AuthenticationCanceled, "pairing canceled"), callbacks
      );
    }

    std::ignore = m_backend.cancelPairing(adapterId, addr);
    if (const auto agent = m_agents.selectAgent()) {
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
    if (!entry.eir.serviceUuids.empty()) {
      const std::size_t before = dev.uuids.size();
      mergeUuids(dev.uuids, entry.eir.serviceUuids);
      if (dev.uuids.size() != before) {
        changed.emplace_back("UUIDs");
      }
    }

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

    if (const auto sdpUuids = m_backend.querySdpUuids(adapter.state.id, ev.address); !sdpUuids.empty()) {
      mergeUuids(dev.uuids, sdpUuids);
      dev.servicesResolved = true;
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
      events.push_back(
          ManagerEvent{
              .kind = ManagerEventKind::DevicePropertiesChanged,
              .objectPath = dev.path,
              .changedProperties = {"Connected", "ServicesResolved"},
              .device = dev,
          }
      );
    }
    settlePendingOpsLocked(dev.path, {}, callbacks);
  }

  void BluetoothManager::onDisconnectionCompleteLocked(
      AdapterEntry& adapter, const hci::EvtDisconnectionComplete& ev, std::vector<ManagerEvent>& events,
      std::vector<CompletionCallback>& callbacks
  ) {
    if (ev.status != 0U) {
      return;
    }
    for (auto& [dpath, dev] : m_devicesByPath) {
      if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
        dev.connected = false;
        dev.aclHandle = 0U;
        dev.rssi.reset();
        clearBatteryLocked(dev, events);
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
                if (!adapter.activeDiscoverySenders.empty() && adapter.state.powered && adapter.state.discovering) {
                  // BlueZ keeps inquiry scanning continuous until all discovery clients call StopDiscovery.
                  std::ignore = m_backend.startDiscovery(adapter.state.id);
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
                if (ev.status != 0U) {
                  opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "HCI connection failed");
                }
                onConnectionCompleteLocked(adapter, ev, events, callbacks);
              },
              [&](const hci::EvtDisconnectionComplete& ev) {
                opResult = makeError(hci::mapHciStatusToBluezError(ev.reason), "HCI disconnected");
                onDisconnectionCompleteLocked(adapter, ev, events, callbacks);
              },
              [&](const hci::EvtIoCapabilityRequest& ev) {
                std::string ownerHint;
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto pit = m_pendingOps.find(dpath); pit != m_pendingOps.end() && !pit->second.empty()) {
                  ownerHint = pit->second.front().initiatorSender;
                }
                const auto agent = m_agents.selectAgent(ownerHint);
                const std::uint8_t ioCap =
                    agent.has_value() ? hci::capabilityToIoCap(agent->capability) : static_cast<std::uint8_t>(0x03U);
                immediateHciReply = hci::buildIoCapReplyCmd(ev.address, ioCap, 0x05U);
              },
              [&](const hci::EvtUserConfirmationRequest& ev) {
                const std::string dpath = deviceObjectPath(adapter.state.path, ev.address);
                if (const auto agent = m_agents.selectAgent()) {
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
                if (const auto agent = m_agents.selectAgent()) {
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
                if (const auto agent = m_agents.selectAgent()) {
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
                if (const auto agent = m_agents.selectAgent()) {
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
                    } else {
                      opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "authentication failed");
                    }
                    settlePendingOpsLocked(dpath, opResult, callbacks);
                    break;
                  }
                }
              },
              [&](const auto&) {},
          },
          event
      );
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

    dispatchEvents(events);
    for (auto& fn : callbacks) {
      if (fn) {
        fn(opResult);
      }
    }
  }

} // namespace bsdbluezd

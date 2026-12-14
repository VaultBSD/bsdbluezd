/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/bluetooth_manager.hpp"

#include "bsdbluezd/ble_protocol.hpp"
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hid_report.hpp"
#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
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

    [[nodiscard]] bool hasUuidPrefix(const std::vector<std::string>& uuids, std::string_view prefix) noexcept {
      return std::ranges::any_of(uuids, [prefix](const std::string& u) { return u.starts_with(prefix); });
    }

    [[nodiscard]] bool isBleDevice(const DeviceState& dev) noexcept {
      return (dev.transport == DeviceTransport::Le)
          || (dev.addressType == AddressType::Random && dev.transport != DeviceTransport::BrEdr)
          || (dev.transport == DeviceTransport::Dual
              && hasUuidPrefix(dev.uuids, "00001812-")
              && !hasUuidPrefix(dev.uuids, "00001124-")
              && !dev.audio.present());
    }

    [[nodiscard]] bool isClassicHidDevice(const DeviceState& dev) noexcept {
      return (((dev.deviceClass >> 8U) & 0x1FU) == 0x05U) || hasUuidPrefix(dev.uuids, "00001124-");
    }

    [[nodiscard]] hid::HidReportMap reportMapOrFallback(const DeviceState& dev) {
      if (!dev.hidReportMap.empty()) {
        auto parsed = hid::parseHidReportDescriptor(dev.hidReportMap);
        if (!parsed.inputReports.empty()) {
          return parsed;
        }
      }
      if (dev.appearance == 0x03C2U
          || dev.icon == "input-mouse"
          || ((dev.deviceClass & 0xC0U) == 0x80U)
          || ciContains(dev.name, "mouse")
          || ciContains(dev.name, "trackpad")) {
        return hid::createBootMouseReportMap();
      }
      return hid::createBootKeyboardReportMap();
    }

    [[nodiscard]] UinputDeviceConfig buildUinputConfig(const DeviceState& dev, const hid::HidReportMap& map) {
      UinputDeviceConfig cfg;
      cfg.name = dev.name.empty() ? dev.alias : dev.name;
      cfg.phys = dev.adapterPath;
      cfg.uniq = dev.address.toString();
      cfg.vendorId = dev.vendorId;
      cfg.productId = dev.productId;
      cfg.version = dev.productVersion;
      cfg.hasPointer = map.capabilities.hasPointer;
      cfg.keyCodes = map.capabilities.keyCodes;
      cfg.relCodes = map.capabilities.relCodes;
      if (cfg.keyCodes.empty() && cfg.hasPointer) {
        cfg.keyCodes.push_back(hid::kBtnLeft);
      }
      return cfg;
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
    m_backend.setChannelEventCallback([this](int fd, bool readable, bool writable) {
      handleChannelEvent(fd, readable, writable);
    });
  }

  BluetoothManager::~BluetoothManager() {
    m_backend.setChannelEventCallback({});
    std::vector<int> channelFds;
    std::vector<int> uinputFds;
    {
      const std::scoped_lock lock(m_mutex);
      for (const auto& [dpath, sess] : m_sessionsByPath) {
        (void)dpath;
        if (sess->attFd >= 0) {
          channelFds.push_back(sess->attFd);
        }
        if (sess->smpFd >= 0) {
          channelFds.push_back(sess->smpFd);
        }
        if (sess->sdpFd >= 0) {
          channelFds.push_back(sess->sdpFd);
        }
        if (sess->ctrlFd >= 0) {
          channelFds.push_back(sess->ctrlFd);
        }
        if (sess->intrFd >= 0) {
          channelFds.push_back(sess->intrFd);
        }
        if (sess->uinputFd >= 0) {
          uinputFds.push_back(sess->uinputFd);
        }
      }
      if (m_hidCtrlListenFd >= 0) {
        channelFds.push_back(m_hidCtrlListenFd);
        m_hidCtrlListenFd = -1;
      }
      if (m_hidIntrListenFd >= 0) {
        channelFds.push_back(m_hidIntrListenFd);
        m_hidIntrListenFd = -1;
      }
      m_sessionsByPath.clear();
      m_fdToDevicePath.clear();
    }
    for (const int cfd : channelFds) {
      m_backend.closeChannelFd(cfd);
    }
    for (const int ufd : uinputFds) {
      m_backend.closeUinputDevice(ufd);
    }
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
    if (!m_adaptersByPath.empty()) {
      ensureHidListeners();
    }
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
      if (!isBleDevice(dev) && !dev.servicesResolved) {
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
    SessionActions sessActions;
    const auto timeoutErr = makeError(BluezError::ConnectionAttemptFailed, "HCI connection timed out");
    {
      const std::scoped_lock lock(m_mutex);
      m_lastNowMs = nowMs;

      // Expire timed-out pending connect/pair operations before flushing deferred connects.
      std::vector<std::string> emptiedPaths;
      for (auto& [dpath, ops] : m_pendingOps) {
        const auto dit = m_devicesByPath.find(dpath);
        const bool bleWaitingForAcl = (dit != m_devicesByPath.end())
            && isBleDevice(dit->second)
            && !dit->second.connected
            && (dit->second.aclHandle == 0U);
        std::vector<PendingOp> remaining;
        for (auto& op : ops) {
          const std::uint64_t limitMs = (op.isPair && !bleWaitingForAcl) ? kPairTimeoutMs : kConnectTimeoutMs;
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
        (void)std::fprintf(stderr, "bsdbluezd: pending operation timed out for %s\n", dpath.c_str());
        (void)std::fflush(stderr);
        m_pendingOps.erase(dpath);
        m_pendingSspDevices.erase(dpath);
        eraseDeferredConnectLocked(dpath);
        if (const auto dit = m_devicesByPath.find(dpath); dit != m_devicesByPath.end()) {
          BdAddr cancelAddr = dit->second.address;
          if (const auto sit = m_sessionsByPath.find(dpath);
              sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
            cancelAddr = sit->second->address;
            if (!sit->second->leAclConnected && !sit->second->attConnected && dit->second.aclHandle == 0U) {
              if (const auto ait = m_adaptersByPath.find(dit->second.adapterPath); ait != m_adaptersByPath.end()) {
                ait->second.leCancelPending = true;
                ait->second.leCancelDeadlineMs = nowMs + 250ULL;
              }
            }
          }
          if (!dit->second.connected) {
            teardownDeviceSessionLocked(dpath, sessActions);
            if (dit->second.aclHandle != 0U && isBleDevice(dit->second)) {
              if (const auto ait = m_adaptersByPath.find(dit->second.adapterPath); ait != m_adaptersByPath.end()) {
                sessActions.disconnectHandles.emplace_back(ait->second.state.id, dit->second.aclHandle);
                dit->second.aclHandle = 0U;
              }
            }
          }
          if (const auto ait = m_adaptersByPath.find(dit->second.adapterPath); ait != m_adaptersByPath.end()) {
            cancelConnectTargets.emplace_back(ait->second.state.id, cancelAddr);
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
    executeSessionActions(sessActions);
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
    SessionActions sessActions;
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
              teardownDeviceSessionLocked(dpath, sessActions);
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
    executeSessionActions(sessActions);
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
    SessionActions sessActions;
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
      teardownDeviceSessionLocked(dit->second.path, sessActions);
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
    executeSessionActions(sessActions);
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
    bool waitBle = false;
    std::optional<DeviceState> bleConnectDev;
    SessionActions preSessActions;
    std::vector<std::pair<std::string, BdAddr>> preCancelTargets;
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
      if (addrType == AddressType::Random && dev.transport == DeviceTransport::Auto) {
        dev.transport = DeviceTransport::Le;
      }
      createdPath = dev.path;
      if (isBleDevice(dev)) {
        bleConnectDev = dev;
        waitBle = !m_sessionsByPath.contains(dev.path)
            && hasBlockingBleConnectLocked(ait->second, dev.path, preSessActions, preCancelTargets);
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
      if (ait->second.inquiryCancelPending || waitBle) {
        deferConnect = true;
        enqueueDeferredConnectLocked(
            ait->second,
            DeferredConnect{
                .devicePath = dev.path,
                .addr = addr,
                .isPair = false,
                .wantConnect = true,
                .retryCount = 0U,
                .notBeforeMs = 0U,
            }
        );
      }
    }
    executeSessionActions(preSessActions);
    for (const auto& [cid, caddr] : preCancelTargets) {
      m_backend.cancelConnect(cid, caddr);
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
        deferConnect = waitBle;
      }
    }
    dispatchEvents(events);
    if (!deferConnect) {
      if (bleConnectDev.has_value()) {
        if (auto r = startBleTransport(adapterId, *bleConnectDev, false, true); !r.has_value()) {
          return std::unexpected(r.error());
        }
        return createdPath;
      }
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
    bool waitBle = false;
    bool coalesced = false;
    std::optional<DeviceState> bleConnectDev;
    SessionActions preSessActions;
    std::vector<std::pair<std::string, BdAddr>> preCancelTargets;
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
      if (isBleDevice(dit->second)) {
        bleConnectDev = dit->second;
      }
      auto& ops = m_pendingOps[std::string(devicePath)];
      if (!ops.empty()) {
        ops.push_back(PendingOp{.cb = cb, .isPair = false, .startedMs = m_lastNowMs});
        coalesced = true;
        if (bleConnectDev.has_value()) {
          if (const auto sit = m_sessionsByPath.find(std::string(devicePath));
              sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
            sit->second->wantConnect = true;
            if (sit->second->attConnected
                && (!sit->second->wantPair || dit->second.paired)
                && !sit->second->gatt.has_value()) {
              sit->second->gatt.emplace();
              sit->second->gatt->start();
              processGattActionsLocked(sit->second, dit->second, ait->second.state, preSessActions);
            }
          }
          for (auto& dc : ait->second.deferredConnects) {
            if (dc.devicePath == devicePath) {
              dc.wantConnect = true;
            }
          }
        }
      } else {
        adapterId = ait->second.state.id;
        addr = dit->second.address;
        cancelDiscoveryForConnectLocked(ait->second, m_lastNowMs, events, needStopDiscovery);
        ops.push_back(PendingOp{.cb = cb, .isPair = false, .startedMs = m_lastNowMs});
        waitBle = bleConnectDev.has_value()
            && !m_sessionsByPath.contains(std::string(devicePath))
            && hasBlockingBleConnectLocked(ait->second, devicePath, preSessActions, preCancelTargets);
        if (ait->second.inquiryCancelPending || waitBle) {
          deferConnect = true;
          enqueueDeferredConnectLocked(
              ait->second,
              DeferredConnect{
                  .devicePath = std::string(devicePath),
                  .addr = addr,
                  .isPair = false,
                  .wantConnect = true,
                  .retryCount = 0U,
                  .notBeforeMs = 0U,
              }
          );
        }
      }
    }
    executeSessionActions(preSessActions);
    for (const auto& [cid, caddr] : preCancelTargets) {
      m_backend.cancelConnect(cid, caddr);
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

    const Result<void> res = bleConnectDev.has_value() ? startBleTransport(adapterId, *bleConnectDev, false, true)
                                                       : m_backend.connectDevice(adapterId, addr);
    if (!res.has_value()) {
      std::vector<CompletionCallback> callbacks;
      {
        const std::scoped_lock lock(m_mutex);
        settlePendingOpsLocked(std::string(devicePath), res, callbacks);
      }
      for (auto& fn : callbacks) {
        if (fn) {
          fn(res);
        }
      }
    }
  }

  Result<void> BluetoothManager::disconnectDevice(std::string_view devicePath) {
    std::vector<ManagerEvent> events;
    std::string stopAdapterId;
    BdAddr stopAddr{};
    std::uint16_t aclHandle = 0U;
    SessionActions sessActions;
    {
      std::unique_lock lock(m_mutex);
      const auto dit = m_devicesByPath.find(std::string(devicePath));
      if (dit == m_devicesByPath.end()) {
        return makeError(BluezError::DoesNotExist, "device not found");
      }
      if (!dit->second.connected) {
        const std::string dpath(devicePath);
        const bool hasPendingConnect = (m_pendingOps.contains(dpath) && !m_pendingOps.at(dpath).empty())
            || m_sessionsByPath.contains(dpath)
            || dit->second.aclHandle != 0U
            ||
            [&] {
              const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
              if (ait == m_adaptersByPath.end()) {
                return false;
              }
              return std::ranges::any_of(ait->second.deferredConnects, [&](const DeferredConnect& dc) {
                return dc.devicePath == dpath;
              });
            }();
        if (hasPendingConnect) {
          // BlueZ Device1.Disconnect also cancels an in-flight Connect attempt before Connected=true.
          lock.unlock();
          return cancelPairing(devicePath);
        }
        return makeError(BluezError::NotConnected, "device is not connected");
      }
      const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
      if (ait == m_adaptersByPath.end()) {
        return makeError(BluezError::DoesNotExist, "adapter not found");
      }
      stopAdapterId = ait->second.state.id;
      stopAddr = dit->second.address;
      aclHandle = dit->second.aclHandle;
      teardownDeviceSessionLocked(dit->second.path, sessActions);
    }
    executeSessionActions(sessActions);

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
    bool waitBle = false;
    bool coalesced = false;
    std::optional<DeviceState> blePairDev;
    SessionActions preSessActions;
    std::vector<std::pair<std::string, BdAddr>> preCancelTargets;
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
      if (isBleDevice(dit->second)) {
        blePairDev = dit->second;
      }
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
        if (blePairDev.has_value()) {
          if (const auto sit = m_sessionsByPath.find(std::string(devicePath));
              sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
            sit->second->wantPair = true;
            if (sit->second->smpConnected && !sit->second->smp.has_value()) {
              BdAddr connectAddr = dit->second.address;
              if (const auto activeIt = m_activeBleAddrByPath.find(std::string(devicePath));
                  activeIt != m_activeBleAddrByPath.end()) {
                connectAddr = activeIt->second;
              }
              sit->second->smp.emplace(
                  makeBleSmpConfigLocked(ait->second.state, connectAddr, dit->second.addressType, dit->second.path)
              );
              sit->second->smp->startPairing();
              processSmpActionsLocked(sit->second, dit->second, ait->second.state, preSessActions);
            }
          }
          for (auto& dc : ait->second.deferredConnects) {
            if (dc.devicePath == devicePath) {
              dc.isPair = true;
            }
          }
        }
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
        waitBle = !alreadyConnectedWithHandle
            && blePairDev.has_value()
            && !m_sessionsByPath.contains(std::string(devicePath))
            && hasBlockingBleConnectLocked(ait->second, devicePath, preSessActions, preCancelTargets);
        if (!alreadyConnectedWithHandle && (ait->second.inquiryCancelPending || waitBle)) {
          deferConnect = true;
          enqueueDeferredConnectLocked(
              ait->second,
              DeferredConnect{
                  .devicePath = std::string(devicePath),
                  .addr = addr,
                  .isPair = true,
                  .wantConnect = false,
                  .retryCount = 0U,
                  .notBeforeMs = 0U,
              }
          );
        }
      }
    }
    executeSessionActions(preSessActions);
    for (const auto& [cid, caddr] : preCancelTargets) {
      m_backend.cancelConnect(cid, caddr);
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

    Result<void> cmdRes = {};
    if (blePairDev.has_value()) {
      cmdRes = startBleTransport(adapterId, *blePairDev, true, false);
    } else if (alreadyConnectedWithHandle) {
      cmdRes = m_backend.sendHciCommand(adapterId, hci::buildAuthenticationRequestedCmd(existingHandle));
    } else {
      cmdRes = m_backend.pairDevice(adapterId, addr);
    }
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
    SessionActions sessActions;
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
      eraseDeferredConnectLocked(dpath);
      if (shouldCancelConnect) {
        if (const auto sit = m_sessionsByPath.find(dpath);
            sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
          addr = sit->second->address;
          if (!sit->second->leAclConnected && !sit->second->attConnected && dit->second.aclHandle == 0U) {
            ait->second.leCancelPending = true;
            ait->second.leCancelDeadlineMs = m_lastNowMs + 250ULL;
          }
        }
        teardownDeviceSessionLocked(dpath, sessActions);
        if (dit->second.aclHandle != 0U) {
          sessActions.disconnectHandles.emplace_back(adapterId, dit->second.aclHandle);
          dit->second.aclHandle = 0U;
        }
      }
      ownerHint = pendingOwnerHintLocked(dpath);
      settlePendingOpsLocked(dpath, makeError(BluezError::AuthenticationCanceled, "pairing canceled"), callbacks);
    }

    executeSessionActions(sessActions);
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
    if (filter.transport == "bredr" && dev.transport == DeviceTransport::Le) {
      return false;
    }
    if (filter.transport == "le" && dev.transport == DeviceTransport::BrEdr) {
      return false;
    }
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
      it->isPair = it->isPair || item.isPair;
      it->wantConnect = it->wantConnect || item.wantConnect;
      it->retryCount = std::max(it->retryCount, item.retryCount);
      it->notBeforeMs = std::max(it->notBeforeMs, item.notBeforeMs);
      return;
    }
    adapter.deferredConnects.push_back(std::move(item));
  }

  bool BluetoothManager::hasBlockingBleConnectLocked(
      AdapterEntry& adapter, std::string_view targetDevicePath, SessionActions& sessActions,
      std::vector<std::pair<std::string, BdAddr>>& cancelTargets
  ) {
    std::vector<std::string> cancelPaths;
    bool blocking = false;
    for (const auto& [otherPath, sess] : m_sessionsByPath) {
      if (otherPath == targetDevicePath
          || sess->mode != HidBleSession::Mode::Ble
          || sess->leAclConnected
          || sess->attConnected) {
        continue;
      }
      const auto dit = m_devicesByPath.find(otherPath);
      if (dit == m_devicesByPath.end() || dit->second.adapterPath != adapter.state.path) {
        continue;
      }
      const auto oit = m_pendingOps.find(otherPath);
      if (oit == m_pendingOps.end() || oit->second.empty()) {
        cancelTargets.emplace_back(adapter.state.id, sess->address);
        cancelPaths.push_back(otherPath);
        adapter.leCancelPending = true;
        adapter.leCancelDeadlineMs = m_lastNowMs + 250ULL;
        blocking = true;
      } else {
        blocking = true;
      }
    }
    for (const auto& cpath : cancelPaths) {
      teardownDeviceSessionLocked(cpath, sessActions);
    }
    if (adapter.leCancelPending) {
      if (adapter.leCancelDeadlineMs > 0U && m_lastNowMs >= adapter.leCancelDeadlineMs) {
        adapter.leCancelPending = false;
        adapter.leCancelDeadlineMs = 0U;
      } else {
        return true;
      }
    }
    return blocking;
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
    if (adapter.leCancelPending) {
      if (adapter.leCancelDeadlineMs > 0U && nowMs >= adapter.leCancelDeadlineMs) {
        adapter.leCancelPending = false;
        adapter.leCancelDeadlineMs = 0U;
      } else {
        return;
      }
    }
    if (adapter.deferredConnects.empty() || !adapter.state.powered) {
      return;
    }
    bool bleCreateBusy = false;
    for (const auto& [spath, sess] : m_sessionsByPath) {
      if (sess->mode != HidBleSession::Mode::Ble || sess->leAclConnected || sess->attConnected) {
        continue;
      }
      if (const auto dit = m_devicesByPath.find(spath);
          dit != m_devicesByPath.end() && dit->second.adapterPath == adapter.state.path) {
        bleCreateBusy = true;
        break;
      }
    }
    std::vector<DeferredConnect> remaining;
    for (auto& item : adapter.deferredConnects) {
      const auto dit = m_devicesByPath.find(item.devicePath);
      const bool itemIsBle = (dit != m_devicesByPath.end()) && isBleDevice(dit->second);
      const bool timeReady = (item.notBeforeMs == 0U || nowMs >= item.notBeforeMs);
      if (timeReady && (!itemIsBle || !bleCreateBusy)) {
        if (itemIsBle) {
          bleCreateBusy = true;
        }
        out.push_back(
            ReadyConnect{
                .adapterId = adapter.state.id,
                .devicePath = item.devicePath,
                .addr = item.addr,
                .isPair = item.isPair,
                .wantConnect = item.wantConnect,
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
      std::optional<DeviceState> bleDev;
      {
        const std::scoped_lock lock(m_mutex);
        if (const auto dit = m_devicesByPath.find(rc.devicePath);
            dit != m_devicesByPath.end() && isBleDevice(dit->second)) {
          bleDev = dit->second;
        }
      }
      Result<void> res;
      if (bleDev.has_value()) {
        res = startBleTransport(rc.adapterId, *bleDev, rc.isPair, rc.wantConnect || !rc.isPair);
      } else {
        res = rc.isPair ? m_backend.pairDevice(rc.adapterId, rc.addr) : m_backend.connectDevice(rc.adapterId, rc.addr);
      }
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
    const DeviceTransport nextTransport =
        (dev.transport == DeviceTransport::Le || dev.transport == DeviceTransport::Dual) ? DeviceTransport::Dual
                                                                                         : DeviceTransport::BrEdr;
    if (dev.transport != nextTransport) {
      dev.transport = nextTransport;
    }

    if (entry.deviceClass != 0U && dev.deviceClass != entry.deviceClass) {
      dev.deviceClass = entry.deviceClass;
      changed.emplace_back("Class");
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
    const std::string_view inferredIcon = hci::inferDeviceIcon(dev.deviceClass, dev.appearance, dev.uuids, dev.name);
    if (!inferredIcon.empty() && dev.icon != inferredIcon) {
      dev.icon = std::string(inferredIcon);
      changed.emplace_back("Icon");
    }
    if (dev.name.empty() && adapter.pendingRemoteNameQueue.size() < 16U) {
      const bool alreadyQueued =
          std::ranges::any_of(adapter.pendingRemoteNameQueue, [&](const auto& q) { return q.first == entry.address; });
      if (!alreadyQueued) {
        adapter.pendingRemoteNameQueue.emplace_back(entry.address, static_cast<std::uint8_t>(0x01U));
      }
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

  void BluetoothManager::onLeAdvReportLocked(
      AdapterEntry& adapter, const hci::LeAdvertisingReportItem& item, std::vector<ManagerEvent>& events,
      std::optional<std::pair<std::string, BdAddr>>& autoReconnectTarget
  ) {
    if (item.address.isZero()) {
      return;
    }
    const auto eir = hci::parseEirData(item.data);
    BdAddr canonicalAddr = item.address;
    AddressType canonicalType = item.addressType;
    bool resolvedBondedRpa = false;

    if (item.addressType == AddressType::Random && (item.address.bytes[0] & 0xC0U) == 0x40U) {
      const std::string rpaKey = adapter.state.path + "|" + item.address.toString();
      if (const auto rit = m_rpaToIdentityByAdapter.find(rpaKey); rit != m_rpaToIdentityByAdapter.end()) {
        canonicalAddr = rit->second;
        resolvedBondedRpa = true;
      } else {
        for (const auto& [dpath, existingDev] : m_devicesByPath) {
          (void)dpath;
          if (existingDev.adapterPath == adapter.state.path
              && existingDev.hasIrk
              && ble::resolveRpa(item.address, existingDev.irk)) {
            canonicalAddr = existingDev.address;
            canonicalType = existingDev.addressType;
            m_rpaToIdentityByAdapter[rpaKey] = canonicalAddr;
            resolvedBondedRpa = true;
            break;
          }
        }
      }
    }

    const std::string existingPath = deviceObjectPath(adapter.state.path, canonicalAddr);
    const bool knownDevice = m_devicesByPath.contains(existingPath);
    // Filter out anonymous non-connectable beacons unless the device is already known or advertises metadata.
    if (!knownDevice
        && !resolvedBondedRpa
        && item.eventType == 0x03U
        && eir.localName.empty()
        && eir.serviceUuids.empty()
        && !eir.appearance.has_value()) {
      return;
    }

    bool created = false;
    DeviceState& dev = ensureDeviceLocked(adapter, canonicalAddr, created);
    if (created) {
      dev.addressType = canonicalType;
      dev.transport = DeviceTransport::Le;
    } else if (dev.transport == DeviceTransport::BrEdr || dev.transport == DeviceTransport::Dual) {
      dev.transport = DeviceTransport::Dual;
    } else {
      dev.transport = DeviceTransport::Le;
    }
    if (resolvedBondedRpa) {
      m_activeBleAddrByPath[dev.path] = item.address;
    }

    std::vector<std::string> changed;
    if (item.rssi.has_value()) {
      const auto rssiVal = static_cast<std::int16_t>(static_cast<int>(*item.rssi));
      if (!dev.rssi.has_value() || *dev.rssi != rssiVal) {
        dev.rssi = rssiVal;
        changed.emplace_back("RSSI");
      }
    }
    if (!eir.localName.empty() && dev.name != eir.localName) {
      const bool updateAlias = (dev.alias == dev.name || dev.alias == dev.address.toString() || dev.alias.empty());
      dev.name = eir.localName;
      changed.emplace_back("Name");
      if (updateAlias) {
        dev.alias = eir.localName;
        changed.emplace_back("Alias");
      }
    }
    if (eir.txPower.has_value()) {
      const auto txVal = static_cast<std::int16_t>(static_cast<int>(*eir.txPower));
      if (!dev.txPower.has_value() || *dev.txPower != txVal) {
        dev.txPower = txVal;
        changed.emplace_back("TxPower");
      }
    }
    if (eir.appearance.has_value() && dev.appearance != *eir.appearance) {
      dev.appearance = *eir.appearance;
      changed.emplace_back("Appearance");
    }
    if (!eir.serviceUuids.empty() && mergeUuids(dev.uuids, eir.serviceUuids)) {
      changed.emplace_back("UUIDs");
    }
    const std::string_view inferredIcon = hci::inferDeviceIcon(dev.deviceClass, dev.appearance, dev.uuids, dev.name);
    if (!inferredIcon.empty() && dev.icon != inferredIcon) {
      dev.icon = std::string(inferredIcon);
      changed.emplace_back("Icon");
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

    // Reconnect bonded trusted BLE HID devices automatically when they emit a connectable advertisement,
    // unless any user connect/pair or pre-ACL LE attempt is currently active on the adapter.
    if (!dev.connected
        && dev.paired
        && dev.trusted
        && !dev.blocked
        && (item.eventType == 0x00U || item.eventType == 0x01U || item.eventType == 0x04U)
        && hasUuidPrefix(dev.uuids, "00001812-")
        && !m_sessionsByPath.contains(dev.path)
        && !adapter.inquiryCancelPending
        && !adapter.leCancelPending) {
      bool adapterConnectBusy = false;
      for (const auto& [opath, ops] : m_pendingOps) {
        if (!ops.empty()) {
          if (const auto oit = m_devicesByPath.find(opath);
              oit != m_devicesByPath.end() && oit->second.adapterPath == adapter.state.path) {
            adapterConnectBusy = true;
            break;
          }
        }
      }
      if (!adapterConnectBusy) {
        for (const auto& [spath, sess] : m_sessionsByPath) {
          if (sess->mode == HidBleSession::Mode::Ble && !sess->leAclConnected && !sess->attConnected) {
            if (const auto sitDev = m_devicesByPath.find(spath);
                sitDev != m_devicesByPath.end() && sitDev->second.adapterPath == adapter.state.path) {
              adapterConnectBusy = true;
              break;
            }
          }
        }
      }
      if (!adapterConnectBusy) {
        const auto nextAllowed = m_autoReconnectNextMs.find(dev.path);
        if (nextAllowed == m_autoReconnectNextMs.end() || m_lastNowMs >= nextAllowed->second) {
          m_autoReconnectNextMs[dev.path] = m_lastNowMs + 5000ULL;
          autoReconnectTarget = std::pair<std::string, BdAddr>{dev.path, item.address};
        }
      }
    }
  }

  void BluetoothManager::onConnectionCompleteLocked(
      AdapterEntry& adapter, const hci::EvtConnectionComplete& ev, std::vector<ManagerEvent>& events,
      std::vector<CompletionCallback>& callbacks, std::optional<DeviceState>& classicHidStart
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
    if (dev.transport == DeviceTransport::Auto) {
      dev.transport = DeviceTransport::BrEdr;
    }

    bool uuidsChanged = false;
    const bool deferSdpUntilEncrypted =
        (ev.encryptionEnabled == 0U) && (dev.paired || dev.hasLinkKey || hasPendingPairLocked(dev.path));
    if (!deferSdpUntilEncrypted) {
      if (const auto sdpUuids = m_backend.querySdpUuids(adapter.state.id, ev.address); !sdpUuids.empty()) {
        uuidsChanged = mergeUuids(dev.uuids, sdpUuids);
        dev.servicesResolved = true;
      }
      if (isClassicHidDevice(dev) && !m_sessionsByPath.contains(dev.path)) {
        classicHidStart = dev;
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
      std::vector<CompletionCallback>& callbacks, std::optional<BdAddr>& stoppedAudioAddr, SessionActions& sessActions
  ) {
    if (ev.status != 0U) {
      return;
    }
    for (auto& [dpath, dev] : m_devicesByPath) {
      if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
        const bool wasConnected = dev.connected;
        teardownDeviceSessionLocked(dpath, sessActions);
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
        bool deferredReconnect = false;
        if (!wasConnected && isBleDevice(dev) && dev.paired) {
          if (const auto oit = m_pendingOps.find(dpath); oit != m_pendingOps.end() && !oit->second.empty()) {
            const bool hasPairOp = std::ranges::any_of(oit->second, [](const PendingOp& op) { return op.isPair; });
            const bool canRetry =
                !hasPairOp && std::ranges::any_of(oit->second, [](const PendingOp& op) { return op.retries == 0U; });
            if (canRetry) {
              for (auto& op : oit->second) {
                ++op.retries;
              }
              enqueueDeferredConnectLocked(
                  adapter,
                  DeferredConnect{
                      .devicePath = dpath,
                      .addr = dev.address,
                      .isPair = false,
                      .wantConnect = true,
                      .retryCount = 1U,
                      .notBeforeMs = m_lastNowMs + 250ULL,
                  }
              );
              deferredReconnect = true;
            }
          }
        }
        if (!deferredReconnect) {
          settlePendingOpsLocked(dpath, makeError(hci::mapHciStatusToBluezError(ev.reason), "disconnected"), callbacks);
        }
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
    std::optional<DeviceState> classicHidStart;
    std::optional<std::pair<std::string, DeviceState>> bleAutoReconnect;
    SessionActions sessActions;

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
                if (adapter.state.powered && !adapter.remoteNameInFlight && !adapter.pendingRemoteNameQueue.empty()) {
                  const auto next = adapter.pendingRemoteNameQueue.front();
                  adapter.pendingRemoteNameQueue.erase(adapter.pendingRemoteNameQueue.begin());
                  adapter.remoteNameInFlight = true;
                  immediateHciReply = hci::buildRemoteNameRequestCmd(next.first, next.second);
                } else if (
                    !adapter.activeDiscoverySenders.empty() && adapter.state.powered && adapter.state.discovering
                ) {
                  // BlueZ keeps inquiry scanning continuous until all discovery clients call StopDiscovery.
                  std::ignore = m_backend.startDiscovery(adapter.state.id);
                }
              },
              [&](const hci::EvtCommandComplete& ev) {
                if (ev.opcode == hci::kOpInquiryCancel && adapter.inquiryCancelPending) {
                  adapter.inquiryCancelPending = false;
                  adapter.inquiryCancelDeadlineMs = 0U;
                  collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
                } else if (
                    ev.opcode == hci::kOpLeCreateConnectionCancel && ev.status != 0U && adapter.leCancelPending
                ) {
                  adapter.leCancelPending = false;
                  adapter.leCancelDeadlineMs = 0U;
                  collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
                }
              },
              [&](const hci::EvtCommandStatus& ev) {
                if ((ev.opcode == hci::kOpCreateConnection || ev.opcode == hci::kOpLeCreateConnection)
                    && ev.status != 0U) {
                  const bool isLeCmd = (ev.opcode == hci::kOpLeCreateConnection);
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
                        || dit->second.connected
                        || isBleDevice(dit->second) != isLeCmd) {
                      continue;
                    }
                    if (isLeCmd) {
                      if (const auto sit = m_sessionsByPath.find(dpath); sit != m_sessionsByPath.end()
                          && sit->second->mode == HidBleSession::Mode::Ble
                          && (sit->second->leAclConnected || sit->second->attConnected)) {
                        continue;
                      }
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
                    (void)std::fprintf(
                        stderr, "bsdbluezd: HCI cmd 0x%04x rejected status=0x%02x for %s\n",
                        static_cast<unsigned>(ev.opcode), static_cast<unsigned>(ev.status), dpath.c_str()
                    );
                    (void)std::fflush(stderr);
                    BdAddr devAddr = dit->second.address;
                    if (isLeCmd) {
                      if (const auto sit = m_sessionsByPath.find(dpath);
                          sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                        devAddr = sit->second->address;
                      }
                    }
                    cancelConnectTargets.emplace_back(adapter.state.id, devAddr);
                    if (isLeCmd) {
                      teardownDeviceSessionLocked(dpath, sessActions);
                    }
                    auto& ops = m_pendingOps.at(dpath);
                    const bool canRetry = (ev.status == 0x0CU)
                        && std::ranges::any_of(ops, [](const PendingOp& op) { return op.retries == 0U; });
                    if (canRetry) {
                      for (auto& op : ops) {
                        ++op.retries;
                      }
                      const bool hasPair = std::ranges::any_of(ops, [](const PendingOp& op) { return op.isPair; });
                      const bool hasConnect = std::ranges::any_of(ops, [](const PendingOp& op) { return !op.isPair; });
                      enqueueDeferredConnectLocked(
                          adapter,
                          DeferredConnect{
                              .devicePath = dpath,
                              .addr = dit->second.address,
                              .isPair = hasPair,
                              .wantConnect = hasConnect,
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
                adapter.remoteNameInFlight = false;
                if (ev.status == 0U && !ev.name.empty()) {
                  bool created = false;
                  DeviceState& dev = ensureDeviceLocked(adapter, ev.address, created);
                  std::vector<std::string> changed;
                  if (dev.name != ev.name) {
                    const bool updateAlias =
                        (dev.alias == dev.name || dev.alias == dev.address.toString() || dev.alias.empty());
                    dev.name = ev.name;
                    changed.emplace_back("Name");
                    if (updateAlias) {
                      dev.alias = ev.name;
                      changed.emplace_back("Alias");
                    }
                  }
                  const std::string_view inferred =
                      hci::inferDeviceIcon(dev.deviceClass, dev.appearance, dev.uuids, dev.name);
                  if (!inferred.empty() && dev.icon != inferred) {
                    dev.icon = std::string(inferred);
                    changed.emplace_back("Icon");
                  }
                  if (created || !changed.empty()) {
                    events.push_back(
                        ManagerEvent{
                            .kind = created ? ManagerEventKind::DeviceAdded : ManagerEventKind::DevicePropertiesChanged,
                            .objectPath = dev.path,
                            .changedProperties = std::move(changed),
                            .device = dev,
                        }
                    );
                  }
                }
                if (adapter.state.powered && !adapter.pendingRemoteNameQueue.empty()) {
                  const auto next = adapter.pendingRemoteNameQueue.front();
                  adapter.pendingRemoteNameQueue.erase(adapter.pendingRemoteNameQueue.begin());
                  adapter.remoteNameInFlight = true;
                  immediateHciReply = hci::buildRemoteNameRequestCmd(next.first, next.second);
                } else if (
                    !adapter.activeDiscoverySenders.empty()
                    && adapter.state.powered
                    && adapter.state.discovering
                    && !adapter.inquiryCancelPending
                ) {
                  std::ignore = m_backend.startDiscovery(adapter.state.id);
                }
              },
              [&](const hci::EvtConnectionComplete& ev) {
                if (ev.linkType != hci::kLinkTypeAcl) {
                  return;
                }
                if (ev.status != 0U) {
                  const std::string errPath = deviceObjectPath(adapter.state.path, ev.address);
                  if (const auto sit = m_sessionsByPath.find(errPath);
                      sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                    return;
                  }
                  opResult = makeError(hci::mapHciStatusToBluezError(ev.status), "HCI connection failed");
                  cancelConnectTargets.emplace_back(adapter.state.id, ev.address);
                }
                onConnectionCompleteLocked(adapter, ev, events, callbacks, classicHidStart);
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
                onDisconnectionCompleteLocked(adapter, ev, events, callbacks, stoppedAudioAddr, sessActions);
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
                for (auto& [dpath, dev] : m_devicesByPath) {
                  if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
                    if (ev.status != 0U || ev.enabled == 0U) {
                      (void)std::fprintf(
                          stderr, "bsdbluezd: EncryptionChange failed handle=0x%04x status=0x%02x enabled=%u (%s)\n",
                          static_cast<unsigned>(ev.handle), static_cast<unsigned>(ev.status),
                          static_cast<unsigned>(ev.enabled), dpath.c_str()
                      );
                      (void)std::fflush(stderr);
                      if (const auto sit = m_sessionsByPath.find(dpath);
                          sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                        teardownDeviceSessionLocked(dpath, sessActions);
                        if (!dev.connected && dev.aclHandle != 0U) {
                          sessActions.disconnectHandles.emplace_back(adapter.state.id, dev.aclHandle);
                          dev.aclHandle = 0U;
                        }
                        opResult = makeError(
                            hci::mapHciStatusToBluezError(
                                ev.status != 0U ? ev.status : static_cast<std::uint8_t>(0x05U)
                            ),
                            "LE encryption failed"
                        );
                        settlePendingOpsLocked(dpath, opResult, callbacks);
                      }
                      break;
                    }
                    if (const auto sit = m_sessionsByPath.find(dpath);
                        sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                      if (sit->second->smp.has_value()) {
                        sit->second->smp->onEncryptionEnabled();
                        processSmpActionsLocked(sit->second, dev, adapter.state, sessActions);
                      }
                      if (sit->second->gatt.has_value()) {
                        sit->second->gatt->onEncryptionEnabled();
                        processGattActionsLocked(sit->second, dev, adapter.state, sessActions);
                      }
                    }
                    if (!isBleDevice(dev) && !dev.servicesResolved) {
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
                    if (!isBleDevice(dev) && isClassicHidDevice(dev) && !m_sessionsByPath.contains(dpath)) {
                      classicHidStart = dev;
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
              [&](const hci::EvtLeAdvertisingReport& ev) {
                for (const auto& rep : ev.reports) {
                  std::optional<std::pair<std::string, BdAddr>> target;
                  onLeAdvReportLocked(adapter, rep, events, target);
                  if (target.has_value() && !bleAutoReconnect.has_value()) {
                    if (const auto dit = m_devicesByPath.find(target->first); dit != m_devicesByPath.end()) {
                      bleAutoReconnect = {adapter.state.id, dit->second};
                    }
                  }
                }
              },
              [&](const hci::EvtLeConnectionComplete& ev) {
                adapter.leCancelPending = false;
                adapter.leCancelDeadlineMs = 0U;
                BdAddr resolved = ev.address;
                const std::string rpaKey = adapter.state.path + "|" + ev.address.toString();
                if (const auto rit = m_rpaToIdentityByAdapter.find(rpaKey); rit != m_rpaToIdentityByAdapter.end()) {
                  resolved = rit->second;
                }
                const std::string dpath = deviceObjectPath(adapter.state.path, resolved);
                if (ev.status != 0U) {
                  (void)std::fprintf(
                      stderr, "bsdbluezd: LE connection failed peer=%s status=0x%02x (%s)\n",
                      resolved.toString().c_str(), static_cast<unsigned>(ev.status), dpath.c_str()
                  );
                  (void)std::fflush(stderr);
                  const auto err = makeError(hci::mapHciStatusToBluezError(ev.status), "LE connection failed");
                  opResult = err;
                  if (const auto sit = m_sessionsByPath.find(dpath);
                      sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                    teardownDeviceSessionLocked(dpath, sessActions);
                  }
                  settlePendingOpsLocked(dpath, err, callbacks);
                  collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
                  if (!adapter.activeDiscoverySenders.empty() && adapter.state.powered && adapter.state.discovering) {
                    immediateHciReply = hci::buildLeSetScanEnableCmd(true, false);
                  }
                  return;
                }
                bool created = false;
                DeviceState& dev = ensureDeviceLocked(adapter, resolved, created);
                if (created) {
                  dev.addressType = ev.peerAddressType;
                  dev.transport = DeviceTransport::Le;
                  events.push_back(
                      ManagerEvent{
                          .kind = ManagerEventKind::DeviceAdded,
                          .objectPath = dpath,
                          .device = dev,
                      }
                  );
                }
                dev.aclHandle = ev.handle;
                if (const auto sit = m_sessionsByPath.find(dpath);
                    sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
                  sit->second->leAclConnected = true;
                  if (dev.paired && dev.hasLtk && !sit->second->triedSavedLtk && !sit->second->wantPair) {
                    sit->second->triedSavedLtk = true;
                    immediateHciReply = hci::buildLeEnableEncryptionCmd(ev.handle, dev.ltkRand, dev.ltkEdiv, dev.ltk);
                  }
                }
                collectReadyDeferredConnectsLocked(adapter, m_lastNowMs, readyConnects);
              },
              [&](const hci::EvtLeLongTermKeyRequest& ev) {
                for (const auto& [dpath, dev] : m_devicesByPath) {
                  (void)dpath;
                  if (dev.adapterPath == adapter.state.path && dev.aclHandle == ev.handle) {
                    if (dev.hasLtk && dev.ltkEdiv == ev.encryptedDiversifier && dev.ltkRand == ev.randomNumber) {
                      immediateHciReply = hci::buildLeLtkReplyCmd(ev.handle, dev.ltk);
                    } else {
                      immediateHciReply = hci::buildLeLtkNegReplyCmd(ev.handle);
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
    executeSessionActions(sessActions);
    if (classicHidStart.has_value()) {
      std::ignore = startClassicHidSession(adapterId, *classicHidStart);
    }
    if (bleAutoReconnect.has_value()) {
      std::ignore = startBleTransport(bleAutoReconnect->first, bleAutoReconnect->second, false, true);
    }
    for (auto& fn : callbacks) {
      if (fn) {
        fn(opResult);
      }
    }
  }

  void BluetoothManager::ensureHidListeners() {
    if (m_hidCtrlListenFd < 0) {
      if (auto r = m_backend.openL2capPsmListener(0x0011U); r.has_value()) {
        m_hidCtrlListenFd = *r;
        m_backend.watchChannelFd(m_hidCtrlListenFd, false);
      }
    }
    if (m_hidIntrListenFd < 0) {
      if (auto r = m_backend.openL2capPsmListener(0x0013U); r.has_value()) {
        m_hidIntrListenFd = *r;
        m_backend.watchChannelFd(m_hidIntrListenFd, false);
      }
    }
  }

  void BluetoothManager::teardownDeviceSessionLocked(std::string_view devPath, SessionActions& actions) {
    const auto sit = m_sessionsByPath.find(std::string(devPath));
    if (sit == m_sessionsByPath.end()) {
      return;
    }
    const auto sess = sit->second;
    auto dropFd = [&](int& fd) {
      if (fd >= 0) {
        m_fdToDevicePath.erase(fd);
        actions.unwatchAndCloseFds.push_back(fd);
        fd = -1;
      }
    };
    dropFd(sess->attFd);
    dropFd(sess->smpFd);
    dropFd(sess->sdpFd);
    dropFd(sess->ctrlFd);
    dropFd(sess->intrFd);
    if (sess->uinputFd >= 0) {
      if (sess->reportSession.has_value()) {
        if (auto rel = sess->reportSession->releaseAllPressedKeys(); !rel.empty()) {
          actions.uinputWrites.emplace_back(sess->uinputFd, std::move(rel));
        }
      }
      actions.closeUinputFds.push_back(sess->uinputFd);
      sess->uinputFd = -1;
    }
    m_sessionsByPath.erase(sit);
  }

  ble::SmpConfig BluetoothManager::makeBleSmpConfigLocked(
      const AdapterState& adapter, const BdAddr& peerAddr, AddressType peerAddrType, const std::string& devPath
  ) const {
    ble::SmpConfig scfg{};
    scfg.localAddress = adapter.address;
    scfg.localAddressType = AddressType::Public;
    scfg.peerAddress = peerAddr;
    scfg.peerAddressType = peerAddrType;
    const auto ag = m_agents.selectAgent(pendingOwnerHintLocked(devPath));
    scfg.ioCapability = ag.has_value() ? hci::capabilityToSmpIoCap(ag->capability) : static_cast<std::uint8_t>(0x04U);
    scfg.mitm = ag.has_value() && ag->capability != AgentCapability::NoInputNoOutput;
    std::random_device rd;
    for (auto& b : scfg.entropy) {
      b = static_cast<std::uint8_t>(rd() & 0xFFU);
    }
    static constexpr std::array<std::uint8_t, 16> kIrkSalt = {
        'b', 's', 'd', 'b', 'l', 'u', 'e', 'z', 'd', '-', 'i', 'r', 'k', '-', 'v', '1',
    };
    std::array<std::uint8_t, 16> addrBlock{};
    std::ranges::copy(adapter.address.bytes, addrBlock.begin());
    addrBlock[6] = 0x5AU;
    addrBlock[7] = 0xA5U;
    scfg.localIrk = ble::aes128EncryptBlock(kIrkSalt, addrBlock);
    return scfg;
  }

  void BluetoothManager::executeSessionActions(SessionActions& actions) {
    for (const auto& [fd, wantW] : actions.watchFds) {
      m_backend.watchChannelFd(fd, wantW);
    }
    for (const int fd : actions.unwatchAndCloseFds) {
      m_backend.closeChannelFd(fd);
    }
    for (const auto& [adId, handle] : actions.disconnectHandles) {
      std::ignore = m_backend.disconnectDevice(adId, handle);
    }
    for (const auto& [ufd, evs] : actions.uinputWrites) {
      std::ignore = m_backend.writeUinputEvents(ufd, evs);
    }
    for (const int ufd : actions.closeUinputFds) {
      m_backend.closeUinputDevice(ufd);
    }
    for (const auto& [fd, pkt] : actions.sendPackets) {
      std::ignore = m_backend.sendL2capPacket(fd, pkt);
    }
    for (const auto& [adId, cmd] : actions.hciCommands) {
      std::ignore = m_backend.sendHciCommand(adId, cmd);
    }
    if (actions.openBleSmp.has_value()) {
      const auto& req = *actions.openBleSmp;
      auto smpRes =
          m_backend.openL2capChannel(req.adapterId, req.address, req.addressType, true, 0U, ble::kL2capCidSmp);
      int watchFd = -1;
      int closeStaleFd = -1;
      std::optional<Error> pairFailErr;
      std::vector<CompletionCallback> pairFailCbs;
      {
        const std::scoped_lock lock(m_mutex);
        const auto sit = m_sessionsByPath.find(req.devicePath);
        const auto dit = m_devicesByPath.find(req.devicePath);
        if (sit == m_sessionsByPath.end() || sit->second->mode != HidBleSession::Mode::Ble || sit->second->attFd < 0) {
          if (smpRes.has_value()) {
            closeStaleFd = *smpRes;
          }
        } else if (smpRes.has_value() && sit->second->smpFd < 0) {
          sit->second->smpFd = *smpRes;
          m_fdToDevicePath[*smpRes] = req.devicePath;
          watchFd = *smpRes;
        } else if (smpRes.has_value()) {
          closeStaleFd = *smpRes;
        } else {
          (void)std::fprintf(
              stderr, "bsdbluezd: failed to open SMP channel for %s: %s\n", req.devicePath.c_str(),
              smpRes.error().message.c_str()
          );
          (void)std::fflush(stderr);
          if (sit->second->wantPair && dit != m_devicesByPath.end() && !dit->second.paired) {
            pairFailErr = smpRes.error();
            settlePendingOpsLocked(req.devicePath, std::unexpected(*pairFailErr), pairFailCbs);
          }
        }
      }
      if (watchFd >= 0) {
        m_backend.watchChannelFd(watchFd, true);
      }
      if (closeStaleFd >= 0) {
        m_backend.closeChannelFd(closeStaleFd);
      }
      if (pairFailErr.has_value()) {
        for (auto& fn : pairFailCbs) {
          if (fn) {
            fn(std::unexpected(*pairFailErr));
          }
        }
      }
    }
    dispatchEvents(actions.events);
    for (auto& [fn, res] : actions.callbacks) {
      if (fn) {
        fn(res);
      }
    }

    for (const auto& prompt : actions.agentPrompts) {
      const auto& [adId, peerAddr, req, agentReg, sess] = prompt;
      (void)adId;
      (void)peerAddr;
      m_agentClient.request(agentReg, req, [this, req, sess](const PairingReply& reply) {
        SessionActions followUp;
        {
          const std::scoped_lock lock(m_mutex);
          sess->agentPromptInFlight = false;
          const auto dit = m_devicesByPath.find(req.devicePath);
          if (dit != m_devicesByPath.end() && sess->smp.has_value()) {
            const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
            if (ait != m_adaptersByPath.end()) {
              if (req.kind == PairingKind::Confirmation) {
                sess->smp->provideConfirmation(reply.accepted);
              } else if (req.kind == PairingKind::Passkey) {
                sess->smp->providePasskey(reply.accepted ? std::optional<std::uint32_t>(reply.passkey) : std::nullopt);
              }
              processSmpActionsLocked(sess, dit->second, ait->second.state, followUp);
            }
          }
        }
        executeSessionActions(followUp);
      });
    }
  }

  void BluetoothManager::ensureSessionUinputLocked(
      const std::shared_ptr<HidBleSession>& sess, const DeviceState& dev, SessionActions& actions
  ) {
    (void)actions;
    if (sess->uinputFd >= 0) {
      return;
    }
    hid::HidReportMap map = reportMapOrFallback(dev);
    sess->reportSession.emplace(map);
    const UinputDeviceConfig cfg = buildUinputConfig(dev, map);
    if (auto ures = m_backend.openUinputDevice(cfg); ures.has_value()) {
      sess->uinputFd = *ures;
    }
  }

  Result<void> BluetoothManager::startBleTransport(
      std::string_view adapterId, const DeviceState& dev, bool wantPair, bool wantConnect
  ) {
    BdAddr connectAddr = dev.address;
    {
      const std::scoped_lock lock(m_mutex);
      if (const auto activeIt = m_activeBleAddrByPath.find(dev.path); activeIt != m_activeBleAddrByPath.end()) {
        connectAddr = activeIt->second;
      }
      if (const auto sit = m_sessionsByPath.find(dev.path);
          sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble) {
        sit->second->wantPair = sit->second->wantPair || wantPair;
        sit->second->wantConnect = sit->second->wantConnect || wantConnect;
        if (sit->second->attConnected) {
          SessionActions actions;
          const auto dit = m_devicesByPath.find(dev.path);
          const auto ait = m_adaptersByPath.find(dev.adapterPath);
          if (dit != m_devicesByPath.end() && ait != m_adaptersByPath.end()) {
            if (wantPair && !sit->second->smp.has_value() && sit->second->smpConnected) {
              const ble::SmpConfig scfg =
                  makeBleSmpConfigLocked(ait->second.state, connectAddr, dev.addressType, dev.path);
              sit->second->smp.emplace(scfg);
              sit->second->smp->startPairing();
              processSmpActionsLocked(sit->second, dit->second, ait->second.state, actions);
            }
            if (wantConnect && !sit->second->gatt.has_value()) {
              sit->second->gatt.emplace();
              sit->second->gatt->start();
              processGattActionsLocked(sit->second, dit->second, ait->second.state, actions);
            }
          }
          executeSessionActions(actions);
        }
        return {};
      }
    }

    // Open ATT (CID 0x0004) first; FreeBSD ng_l2cap leaves a second simultaneous fixed-CID
    // socket stuck in W4_L2CAP_CON_RSP unless ATT finishes connecting before opening SMP (CID 0x0006).
    auto attRes = m_backend.openL2capChannel(adapterId, connectAddr, dev.addressType, true, 0U, ble::kL2capCidAtt);
    if (!attRes.has_value()) {
      return std::unexpected(attRes.error());
    }

    SessionActions actions;
    {
      const std::scoped_lock lock(m_mutex);
      auto sess = std::make_shared<HidBleSession>();
      sess->mode = HidBleSession::Mode::Ble;
      sess->devicePath = dev.path;
      sess->adapterId = std::string(adapterId);
      sess->address = connectAddr;
      sess->addressType = dev.addressType;
      sess->wantPair = wantPair;
      sess->wantConnect = wantConnect;
      sess->attFd = *attRes;
      sess->smpFd = -1;
      m_sessionsByPath[dev.path] = sess;
      m_fdToDevicePath[*attRes] = dev.path;
      actions.watchFds.emplace_back(*attRes, true);
    }
    executeSessionActions(actions);
    return {};
  }

  void BluetoothManager::processSmpActionsLocked(
      const std::shared_ptr<HidBleSession>& sess, DeviceState& dev, const AdapterState& adapter, SessionActions& actions
  ) {
    if (!sess->smp.has_value()) {
      return;
    }
    for (const auto& act : sess->smp->takeActions()) {
      std::visit(
          Overloaded{
              [&](const ble::SmpActionSendPdu& a) {
                if (sess->smpFd >= 0) {
                  actions.sendPackets.emplace_back(sess->smpFd, a.pdu);
                }
              },
              [&](const ble::SmpActionEnableEncryption& a) {
                if (dev.aclHandle != 0U) {
                  actions.hciCommands.emplace_back(
                      adapter.id, hci::buildLeEnableEncryptionCmd(dev.aclHandle, a.randomNumber, a.ediv, a.key)
                  );
                }
              },
              [&](const ble::SmpActionAskConfirmation& a) {
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dev.path))) {
                  sess->agentPromptInFlight = true;
                  actions.agentPrompts.emplace_back(
                      adapter.id, dev.address,
                      PairingRequest{.kind = PairingKind::Confirmation, .devicePath = dev.path, .passkey = a.passkey},
                      *agent, sess
                  );
                } else {
                  sess->smp->provideConfirmation(true);
                }
              },
              [&](const ble::SmpActionAskPasskey&) {
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dev.path))) {
                  sess->agentPromptInFlight = true;
                  actions.agentPrompts.emplace_back(
                      adapter.id, dev.address, PairingRequest{.kind = PairingKind::Passkey, .devicePath = dev.path},
                      *agent, sess
                  );
                } else {
                  sess->smp->providePasskey(std::nullopt);
                }
              },
              [&](const ble::SmpActionDisplayPasskey& a) {
                if (const auto agent = m_agents.selectAgent(pendingOwnerHintLocked(dev.path))) {
                  actions.agentPrompts.emplace_back(
                      adapter.id, dev.address,
                      PairingRequest{.kind = PairingKind::DisplayPasskey, .devicePath = dev.path, .passkey = a.passkey},
                      *agent, sess
                  );
                }
              },
              [&](const ble::SmpActionPairingSucceeded& a) {
                (void)std::fprintf(
                    stderr, "bsdbluezd: SMP pairing succeeded for %s hasLtk=%d hasIrk=%d\n", dev.path.c_str(),
                    a.keys.hasLtk ? 1 : 0, a.keys.hasIrk ? 1 : 0
                );
                (void)std::fflush(stderr);
                dev.paired = true;
                dev.bonded = true;
                if (a.keys.hasLtk) {
                  dev.hasLtk = true;
                  dev.ltk = a.keys.ltk;
                  dev.ltkEdiv = a.keys.ediv;
                  dev.ltkRand = a.keys.rand;
                  dev.ltkAuthenticated = a.keys.authenticated;
                  dev.ltkKeySize = a.keys.keySize;
                }
                if (a.keys.hasIrk) {
                  dev.hasIrk = true;
                  dev.irk = a.keys.irk;
                }
                std::ignore = m_store.saveDevice(adapter.address, dev);
                actions.events.push_back(
                    ManagerEvent{
                        .kind = ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dev.path,
                        .changedProperties = {"Paired", "Bonded"},
                        .device = dev,
                    }
                );
                // Settle pending Pair() operations cleanly while preserving Connect() if also requested.
                if (const auto oit = m_pendingOps.find(dev.path); oit != m_pendingOps.end()) {
                  std::vector<PendingOp> keepConnects;
                  for (auto& op : oit->second) {
                    if (op.isPair) {
                      actions.callbacks.emplace_back(std::move(op.cb), Result<void>{});
                    } else {
                      keepConnects.push_back(std::move(op));
                    }
                  }
                  if (keepConnects.empty()) {
                    eraseDeferredConnectLocked(dev.path);
                    m_pendingOps.erase(oit);
                  } else {
                    oit->second = std::move(keepConnects);
                  }
                }
                if (sess->gatt.has_value()) {
                  sess->gatt->onEncryptionEnabled();
                  processGattActionsLocked(sess, dev, adapter, actions);
                } else if (sess->attConnected) {
                  sess->gatt.emplace();
                  sess->gatt->start();
                  processGattActionsLocked(sess, dev, adapter, actions);
                }
              },
              [&](const ble::SmpActionPairingFailed& a) {
                (void)std::fprintf(
                    stderr, "bsdbluezd: SMP pairing failed for %s reason=0x%02x\n", dev.path.c_str(),
                    static_cast<unsigned>(a.reason)
                );
                (void)std::fflush(stderr);
                const auto err = makeError(
                    BluezError::AuthenticationFailed, "SMP pairing failed reason=" + std::to_string(a.reason)
                );
                sess->smp.reset();
                std::vector<CompletionCallback> cbs;
                settlePendingOpsLocked(dev.path, err, cbs);
                for (auto& fn : cbs) {
                  actions.callbacks.emplace_back(std::move(fn), err);
                }
              },
          },
          act
      );
    }
  }

  void BluetoothManager::processGattActionsLocked(
      const std::shared_ptr<HidBleSession>& sess, DeviceState& dev, const AdapterState& adapter, SessionActions& actions
  ) {
    if (!sess->gatt.has_value()) {
      return;
    }
    for (const auto& act : sess->gatt->takeActions()) {
      std::visit(
          Overloaded{
              [&](const ble::GattActionSendAtt& a) {
                if (sess->attFd >= 0) {
                  actions.sendPackets.emplace_back(sess->attFd, a.pdu);
                }
              },
              [&](const ble::GattActionNeedEncryption&) {
                if (dev.hasLtk && !sess->triedSavedLtk && dev.aclHandle != 0U) {
                  sess->triedSavedLtk = true;
                  actions.hciCommands.emplace_back(
                      adapter.id, hci::buildLeEnableEncryptionCmd(dev.aclHandle, dev.ltkRand, dev.ltkEdiv, dev.ltk)
                  );
                } else if (!sess->smp.has_value() && sess->smpFd >= 0) {
                  const ble::SmpConfig scfg =
                      makeBleSmpConfigLocked(adapter, sess->address, sess->addressType, dev.path);
                  sess->smp.emplace(scfg);
                  if (sess->smpConnected) {
                    sess->smp->startPairing();
                    processSmpActionsLocked(sess, dev, adapter, actions);
                  } else {
                    sess->wantPair = true;
                  }
                }
              },
              [&](const ble::GattActionMetadataUpdated& a) {
                std::vector<std::string> changed;
                if (a.name.has_value() && !a.name->empty() && isValidUtf8Text(*a.name, 248U) && dev.name != *a.name) {
                  const bool updateAlias =
                      (dev.alias == dev.name || dev.alias == dev.address.toString() || dev.alias.empty());
                  dev.name = *a.name;
                  changed.emplace_back("Name");
                  if (updateAlias) {
                    dev.alias = *a.name;
                    changed.emplace_back("Alias");
                  }
                }
                if (a.appearance.has_value() && *a.appearance != 0U && dev.appearance != *a.appearance) {
                  dev.appearance = *a.appearance;
                  changed.emplace_back("Appearance");
                }
                if (!a.serviceUuids.empty() && mergeUuids(dev.uuids, a.serviceUuids)) {
                  changed.emplace_back("UUIDs");
                }
                if (a.vendorId.has_value() && *a.vendorId != 0U) {
                  dev.vendorIdSource = a.vendorIdSource.value_or(0U);
                  dev.vendorId = *a.vendorId;
                  dev.productId = a.productId.value_or(0U);
                  dev.productVersion = a.productVersion.value_or(0U);
                  changed.emplace_back("Modalias");
                }
                const std::string_view inferred =
                    hci::inferDeviceIcon(dev.deviceClass, dev.appearance, dev.uuids, dev.name);
                if (!inferred.empty() && dev.icon != inferred) {
                  dev.icon = std::string(inferred);
                  changed.emplace_back("Icon");
                }
                if (!changed.empty()) {
                  actions.events.push_back(
                      ManagerEvent{
                          .kind = ManagerEventKind::DevicePropertiesChanged,
                          .objectPath = dev.path,
                          .changedProperties = std::move(changed),
                          .device = dev,
                      }
                  );
                }
              },
              [&](const ble::GattActionReportMapReady& a) {
                dev.hidReportMap = a.reportMap;
                std::ignore = m_store.saveDevice(adapter.address, dev);
                ensureSessionUinputLocked(sess, dev, actions);
              },
              [&](const ble::GattActionBatteryLevel& a) {
                const bool wasPresent = dev.battery.present;
                dev.battery.present = true;
                dev.battery.percentage = a.level;
                actions.events.push_back(
                    ManagerEvent{
                        .kind =
                            wasPresent ? ManagerEventKind::BatteryPropertiesChanged : ManagerEventKind::BatteryAdded,
                        .objectPath = dev.path,
                        .changedProperties =
                            wasPresent ? std::vector<std::string>{"Percentage"} : std::vector<std::string>{},
                        .device = dev,
                    }
                );
              },
              [&](const ble::GattActionInputReport& a) {
                ensureSessionUinputLocked(sess, dev, actions);
                if (sess->uinputFd >= 0 && sess->reportSession.has_value()) {
                  std::vector<std::uint8_t> buf;
                  const bool hasRid = (a.reportId != 0U) || sess->reportSession->map().usesReportIds;
                  if (a.reportId != 0U) {
                    buf.reserve(1U + a.payload.size());
                    buf.push_back(a.reportId);
                    buf.insert(buf.end(), a.payload.begin(), a.payload.end());
                  } else {
                    buf = a.payload;
                  }
                  auto evs = sess->reportSession->decodeInputReport(buf, hasRid);
                  if (!evs.empty()) {
                    actions.uinputWrites.emplace_back(sess->uinputFd, std::move(evs));
                  }
                }
              },
              [&](const ble::GattActionReady&) {
                (void)std::fprintf(stderr, "bsdbluezd: GATT HOGP ready for %s\n", dev.path.c_str());
                (void)std::fflush(stderr);
                ensureSessionUinputLocked(sess, dev, actions);
                dev.connected = true;
                dev.servicesResolved = true;
                std::ignore = m_store.saveDevice(adapter.address, dev);
                actions.events.push_back(
                    ManagerEvent{
                        .kind = ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dev.path,
                        .changedProperties = {"Connected", "ServicesResolved", "UUIDs"},
                        .device = dev,
                    }
                );
                std::vector<CompletionCallback> cbs;
                settleConnectOpsLocked(dev.path, cbs);
                for (auto& fn : cbs) {
                  actions.callbacks.emplace_back(std::move(fn), Result<void>{});
                }
                if (const auto ait = m_adaptersByPath.find(dev.adapterPath); ait != m_adaptersByPath.end()
                    && ait->second.state.discovering
                    && !ait->second.activeDiscoverySenders.empty()) {
                  actions.hciCommands.emplace_back(adapter.id, hci::buildLeSetScanEnableCmd(true, false));
                }
              },
              [&](const ble::GattActionFailed& a) {
                const auto err = makeError(BluezError::Failed, a.message);
                std::vector<CompletionCallback> cbs;
                settlePendingOpsLocked(dev.path, err, cbs);
                for (auto& fn : cbs) {
                  actions.callbacks.emplace_back(std::move(fn), err);
                }
              },
          },
          act
      );
    }
  }

  Result<void>
  BluetoothManager::startClassicHidSession(std::string_view adapterId, const DeviceState& dev, bool allowSdp) {
    if (allowSdp && dev.hidReportMap.empty()) {
      auto sdpRes = m_backend.openL2capChannel(adapterId, dev.address, AddressType::Public, false, 0x0001U, 0U);
      if (sdpRes.has_value()) {
        SessionActions actions;
        {
          const std::scoped_lock lock(m_mutex);
          auto sess = std::make_shared<HidBleSession>();
          sess->mode = HidBleSession::Mode::ClassicSdp;
          sess->devicePath = dev.path;
          sess->adapterId = std::string(adapterId);
          sess->address = dev.address;
          sess->sdpFd = *sdpRes;
          sess->sdpTid = 1U;
          sess->sdpQueryUuid = 0x1124U;
          m_sessionsByPath[dev.path] = sess;
          m_fdToDevicePath[*sdpRes] = dev.path;
          actions.watchFds.emplace_back(*sdpRes, true);
        }
        executeSessionActions(actions);
        return {};
      }
    }

    auto ctrlRes =
        m_backend.openL2capChannel(adapterId, dev.address, AddressType::Public, false, dev.hidControlPsm, 0U);
    if (!ctrlRes.has_value()) {
      return {};
    }
    auto intrRes =
        m_backend.openL2capChannel(adapterId, dev.address, AddressType::Public, false, dev.hidInterruptPsm, 0U);
    if (!intrRes.has_value()) {
      m_backend.closeChannelFd(*ctrlRes);
      return {};
    }

    SessionActions actions;
    {
      const std::scoped_lock lock(m_mutex);
      auto sess = std::make_shared<HidBleSession>();
      sess->mode = HidBleSession::Mode::ClassicHid;
      sess->devicePath = dev.path;
      sess->adapterId = std::string(adapterId);
      sess->address = dev.address;
      sess->ctrlFd = *ctrlRes;
      sess->intrFd = *intrRes;
      m_sessionsByPath[dev.path] = sess;
      m_fdToDevicePath[*ctrlRes] = dev.path;
      m_fdToDevicePath[*intrRes] = dev.path;
      actions.watchFds.emplace_back(*ctrlRes, true);
      actions.watchFds.emplace_back(*intrRes, true);
    }
    executeSessionActions(actions);
    return {};
  }

  void BluetoothManager::handleChannelEvent(int fd, bool readable, bool writable) {
    if (fd < 0) {
      return;
    }

    // Handle incoming PSM 0x0011 (HID Control) / PSM 0x0013 (HID Interrupt) wake-up connections.
    if (fd == m_hidCtrlListenFd || fd == m_hidIntrListenFd) {
      const bool isControl = (fd == m_hidCtrlListenFd);
      for (int i = 0; i < 8; ++i) {
        BdAddr remoteAddr{};
        auto cfd = m_backend.acceptL2capClient(fd, remoteAddr);
        if (!cfd.has_value() || *cfd < 0) {
          break;
        }
        SessionActions actions;
        bool accepted = false;
        {
          const std::scoped_lock lock(m_mutex);
          for (auto& [dpath, dev] : m_devicesByPath) {
            if (dev.address == remoteAddr && dev.paired && dev.trusted && !dev.blocked) {
              const auto ait = m_adaptersByPath.find(dev.adapterPath);
              if (ait == m_adaptersByPath.end() || !ait->second.state.powered) {
                break;
              }
              std::shared_ptr<HidBleSession> sess;
              if (const auto sit = m_sessionsByPath.find(dpath); sit != m_sessionsByPath.end()) {
                sess = sit->second;
              } else {
                sess = std::make_shared<HidBleSession>();
                sess->mode = HidBleSession::Mode::ClassicHid;
                sess->devicePath = dpath;
                sess->adapterId = ait->second.state.id;
                sess->address = dev.address;
                m_sessionsByPath[dpath] = sess;
              }
              if (isControl) {
                if (sess->ctrlFd >= 0) {
                  m_fdToDevicePath.erase(sess->ctrlFd);
                  actions.unwatchAndCloseFds.push_back(sess->ctrlFd);
                }
                sess->ctrlFd = *cfd;
                sess->ctrlConnected = true;
              } else {
                if (sess->intrFd >= 0) {
                  m_fdToDevicePath.erase(sess->intrFd);
                  actions.unwatchAndCloseFds.push_back(sess->intrFd);
                }
                sess->intrFd = *cfd;
                sess->intrConnected = true;
                ensureSessionUinputLocked(sess, dev, actions);
              }
              m_fdToDevicePath[*cfd] = dpath;
              actions.watchFds.emplace_back(*cfd, false);
              if (!dev.connected) {
                dev.connected = true;
                actions.events.push_back(
                    ManagerEvent{
                        .kind = ManagerEventKind::DevicePropertiesChanged,
                        .objectPath = dpath,
                        .changedProperties = {"Connected"},
                        .device = dev,
                    }
                );
              }
              accepted = true;
              break;
            }
          }
        }
        executeSessionActions(actions);
        if (!accepted) {
          m_backend.closeChannelFd(*cfd);
        }
      }
      return;
    }

    if (writable) {
      const auto connCheck = m_backend.checkL2capConnected(fd);
      SessionActions actions;
      std::vector<ReadyConnect> writeReadyConnects;
      bool reopenHidAfterSdp = false;
      {
        const std::scoped_lock lock(m_mutex);
        const auto fdit = m_fdToDevicePath.find(fd);
        if (fdit == m_fdToDevicePath.end()) {
          return;
        }
        const auto sit = m_sessionsByPath.find(fdit->second);
        const auto dit = m_devicesByPath.find(fdit->second);
        if (sit == m_sessionsByPath.end() || dit == m_devicesByPath.end()) {
          return;
        }
        const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
        if (ait == m_adaptersByPath.end()) {
          return;
        }
        const auto sess = sit->second;
        if (!connCheck.has_value()) {
          (void)std::fprintf(
              stderr, "bsdbluezd: L2CAP connect check failed for %s fd=%d: %s\n", dit->second.path.c_str(), fd,
              connCheck.error().message.c_str()
          );
          (void)std::fflush(stderr);
          const Result<void> err = std::unexpected(connCheck.error());
          const bool wasBle = (sess->mode == HidBleSession::Mode::Ble);
          teardownDeviceSessionLocked(dit->second.path, actions);
          if (wasBle && !dit->second.connected && dit->second.aclHandle != 0U) {
            actions.disconnectHandles.emplace_back(ait->second.state.id, dit->second.aclHandle);
            dit->second.aclHandle = 0U;
          }
          std::vector<CompletionCallback> cbs;
          settlePendingOpsLocked(dit->second.path, err, cbs);
          for (auto& fn : cbs) {
            actions.callbacks.emplace_back(std::move(fn), err);
          }
          if (wasBle) {
            collectReadyDeferredConnectsLocked(ait->second, m_lastNowMs, writeReadyConnects);
          }
        } else if (*connCheck) {
          actions.watchFds.emplace_back(fd, false); // Clear POLLOUT once connected.
          if (fd == sess->attFd) {
            sess->attConnected = true;
            (void)std::fprintf(stderr, "bsdbluezd: ATT channel connected for %s fd=%d\n", dit->second.path.c_str(), fd);
            (void)std::fflush(stderr);
            if (sess->smpFd < 0) {
              actions.openBleSmp = SessionActions::OpenBleSmpAction{
                  .adapterId = ait->second.state.id,
                  .devicePath = dit->second.path,
                  .address = sess->address,
                  .addressType = sess->addressType,
              };
            }
            if (sess->wantConnect && (!sess->wantPair || dit->second.paired) && !sess->gatt.has_value()) {
              sess->gatt.emplace();
              sess->gatt->start();
              processGattActionsLocked(sess, dit->second, ait->second.state, actions);
            }
            collectReadyDeferredConnectsLocked(ait->second, m_lastNowMs, writeReadyConnects);
          } else if (fd == sess->smpFd) {
            sess->smpConnected = true;
            (void)std::fprintf(stderr, "bsdbluezd: SMP channel connected for %s fd=%d\n", dit->second.path.c_str(), fd);
            (void)std::fflush(stderr);
            if (sess->wantPair && !sess->smp.has_value()) {
              const ble::SmpConfig scfg =
                  makeBleSmpConfigLocked(ait->second.state, sess->address, sess->addressType, dit->second.path);
              sess->smp.emplace(scfg);
              sess->smp->startPairing();
              processSmpActionsLocked(sess, dit->second, ait->second.state, actions);
            } else if (sess->smp.has_value()) {
              sess->smp->startPairing();
              processSmpActionsLocked(sess, dit->second, ait->second.state, actions);
            }
          } else if (fd == sess->sdpFd) {
            sess->sdpConnected = true;
            actions.sendPackets.emplace_back(
                fd, hid::buildSdpServiceSearchAttrRequest(sess->sdpTid, sess->sdpQueryUuid)
            );
          } else if (fd == sess->ctrlFd) {
            sess->ctrlConnected = true;
            if (sess->intrConnected) {
              ensureSessionUinputLocked(sess, dit->second, actions);
            }
          } else if (fd == sess->intrFd) {
            sess->intrConnected = true;
            ensureSessionUinputLocked(sess, dit->second, actions);
          }
        }
        (void)reopenHidAfterSdp;
      }
      executeSessionActions(actions);
      executeReadyConnects(writeReadyConnects);
    }

    if (readable) {
      for (int i = 0; i < 16; ++i) {
        auto pktRes = m_backend.recvL2capPacket(fd);
        if (!pktRes.has_value()) {
          SessionActions actions;
          {
            const std::scoped_lock lock(m_mutex);
            const auto fdit = m_fdToDevicePath.find(fd);
            if (fdit != m_fdToDevicePath.end()) {
              const std::string devPath = fdit->second;
              const auto sit = m_sessionsByPath.find(devPath);
              const bool wasBle = (sit != m_sessionsByPath.end() && sit->second->mode == HidBleSession::Mode::Ble);
              teardownDeviceSessionLocked(devPath, actions);
              if (const auto dit = m_devicesByPath.find(devPath); dit != m_devicesByPath.end()) {
                if (dit->second.connected) {
                  dit->second.connected = false;
                  dit->second.aclHandle = 0U;
                  clearBatteryLocked(dit->second, actions.events);
                  actions.events.push_back(
                      ManagerEvent{
                          .kind = ManagerEventKind::DevicePropertiesChanged,
                          .objectPath = devPath,
                          .changedProperties = {"Connected"},
                          .device = dit->second,
                      }
                  );
                }
                if (wasBle) {
                  if (!dit->second.connected && dit->second.aclHandle != 0U) {
                    if (const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
                        ait != m_adaptersByPath.end()) {
                      actions.disconnectHandles.emplace_back(ait->second.state.id, dit->second.aclHandle);
                      dit->second.aclHandle = 0U;
                    }
                  }
                  (void)std::fprintf(
                      stderr, "bsdbluezd: BLE channel error on %s fd=%d: %s\n", devPath.c_str(), fd,
                      pktRes.error().message.c_str()
                  );
                  (void)std::fflush(stderr);
                  const Result<void> err = std::unexpected(pktRes.error());
                  std::vector<CompletionCallback> cbs;
                  settlePendingOpsLocked(devPath, err, cbs);
                  for (auto& fn : cbs) {
                    actions.callbacks.emplace_back(std::move(fn), err);
                  }
                }
              }
            }
          }
          executeSessionActions(actions);
          break;
        }
        if (pktRes->empty()) {
          break;
        }

        SessionActions actions;
        std::optional<std::pair<std::string, DeviceState>> nextClassicHid;
        {
          const std::scoped_lock lock(m_mutex);
          const auto fdit = m_fdToDevicePath.find(fd);
          if (fdit == m_fdToDevicePath.end()) {
            break;
          }
          const auto sit = m_sessionsByPath.find(fdit->second);
          const auto dit = m_devicesByPath.find(fdit->second);
          if (sit == m_sessionsByPath.end() || dit == m_devicesByPath.end()) {
            break;
          }
          const auto ait = m_adaptersByPath.find(dit->second.adapterPath);
          if (ait == m_adaptersByPath.end()) {
            break;
          }
          const auto sess = sit->second;
          auto& dev = dit->second;
          const auto& pkt = *pktRes;

          if (fd == sess->attFd) {
            if (sess->gatt.has_value()) {
              sess->gatt->onPdu(pkt);
              processGattActionsLocked(sess, dev, ait->second.state, actions);
            } else if (auto srvReply = ble::buildAttServerReply(pkt); srvReply.has_value()) {
              actions.sendPackets.emplace_back(fd, std::move(*srvReply));
            }
          } else if (fd == sess->smpFd) {
            if (!sess->smp.has_value() && !pkt.empty() && pkt[0] == 0x0BU && dev.hasLtk && !sess->wantPair) {
              if (!sess->triedSavedLtk && dev.aclHandle != 0U) {
                sess->triedSavedLtk = true;
                actions.hciCommands.emplace_back(
                    ait->second.state.id,
                    hci::buildLeEnableEncryptionCmd(dev.aclHandle, dev.ltkRand, dev.ltkEdiv, dev.ltk)
                );
              }
            } else {
              if (!sess->smp.has_value() && !pkt.empty() && pkt[0] == 0x0BU) {
                const ble::SmpConfig scfg =
                    makeBleSmpConfigLocked(ait->second.state, sess->address, sess->addressType, dev.path);
                sess->smp.emplace(scfg);
              }
              if (sess->smp.has_value()) {
                sess->smp->onPdu(pkt);
                processSmpActionsLocked(sess, dev, ait->second.state, actions);
              }
            }
          } else if (fd == sess->sdpFd) {
            if (const auto rep = hid::parseSdpServiceSearchAttrResponse(pkt, sess->sdpTid); rep.has_value()) {
              sess->sdpAttrAccum.insert(
                  sess->sdpAttrAccum.end(), rep->attributeListsPayload.begin(), rep->attributeListsPayload.end()
              );
              if (!rep->complete) {
                ++sess->sdpTid;
                actions.sendPackets.emplace_back(
                    fd, hid::buildSdpServiceSearchAttrRequest(sess->sdpTid, sess->sdpQueryUuid, rep->continuationState)
                );
              } else {
                hid::SdpHidInfo sdpInfo;
                hid::parseSdpHidAttributeList(sess->sdpAttrAccum, sdpInfo);
                if (sdpInfo.hasHidRecord) {
                  mergeUuids(dev.uuids, {"00001124-0000-1000-8000-00805f9b34fb"});
                  dev.hidControlPsm = sdpInfo.controlPsm;
                  dev.hidInterruptPsm = sdpInfo.interruptPsm;
                  dev.hidBootDevice = sdpInfo.bootDevice;
                  if (!sdpInfo.reportDescriptor.empty()) {
                    dev.hidReportMap = std::move(sdpInfo.reportDescriptor);
                  }
                  dev.servicesResolved = true;
                }
                if (sdpInfo.hasPnpRecord && sdpInfo.vendorId != 0U) {
                  dev.vendorIdSource = sdpInfo.vendorIdSource;
                  dev.vendorId = sdpInfo.vendorId;
                  dev.productId = sdpInfo.productId;
                  dev.productVersion = sdpInfo.productVersion;
                }
                if (sess->sdpQueryUuid == 0x1124U) {
                  sess->sdpQueryUuid = 0x1200U;
                  sess->sdpAttrAccum.clear();
                  ++sess->sdpTid;
                  actions.sendPackets.emplace_back(
                      fd, hid::buildSdpServiceSearchAttrRequest(sess->sdpTid, sess->sdpQueryUuid)
                  );
                } else {
                  std::ignore = m_store.saveDevice(ait->second.state.address, dev);
                  actions.events.push_back(
                      ManagerEvent{
                          .kind = ManagerEventKind::DevicePropertiesChanged,
                          .objectPath = dev.path,
                          .changedProperties = {"UUIDs", "ServicesResolved", "Modalias"},
                          .device = dev,
                      }
                  );
                  teardownDeviceSessionLocked(dev.path, actions);
                  nextClassicHid = {ait->second.state.id, dev};
                }
              }
            }
          } else if (fd == sess->ctrlFd) {
            if (!pkt.empty()) {
              const auto msgType = static_cast<std::uint8_t>((static_cast<unsigned>(pkt[0]) >> 4U) & 0x0FU);
              if (msgType == 0x06U || msgType == 0x07U) { // GET_PROTOCOL / SET_PROTOCOL
                actions.sendPackets.emplace_back(fd, std::vector<std::uint8_t>{0x00U});
              } else if (msgType == 0x04U || msgType == 0x05U) {
                actions.sendPackets.emplace_back(fd, std::vector<std::uint8_t>{0x04U});
              }
            }
          } else if (fd == sess->intrFd && pkt.size() > 1U && (pkt[0] & 0xF0U) == 0xA0U) {
            ensureSessionUinputLocked(sess, dev, actions);
            if (sess->uinputFd >= 0 && sess->reportSession.has_value()) {
              auto evs = sess->reportSession->decodeInputReport(
                  std::span<const std::uint8_t>(pkt).subspan(1U), sess->reportSession->map().usesReportIds
              );
              if (!evs.empty()) {
                actions.uinputWrites.emplace_back(sess->uinputFd, std::move(evs));
              }
            }
          }
        }
        executeSessionActions(actions);
        if (nextClassicHid.has_value()) {
          std::ignore = startClassicHidSession(nextClassicHid->first, nextClassicHid->second, false);
        }
      }
    }
  }

} // namespace bsdbluezd

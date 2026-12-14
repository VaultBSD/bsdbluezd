/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

export module bsdbluez.applet.model;
import bsdbluez.applet.types;

namespace bsdbluez::applet {

  /// @brief Resolved menu action target returned when a menu ID is activated.
  export struct ResolvedMenuAction {
    MenuActionKind kind = MenuActionKind::None; ///< Operation to execute.
    std::string targetPath;                     ///< Adapter or device D-Bus path.
    std::string actionArg;                      ///< Optional action argument (e.g. profile or codec:quality).

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const ResolvedMenuAction&) const = default;
  };

  /// @brief Pure C++23 reactive state model backing both the tray menu and manager window.
  export class AppletStateModel {
  public:
    /// @brief Construct a disconnected model with initial menu layout populated.
    AppletStateModel() { rebuildMenuCache(); }

    /// @brief Update whether org.bluez is currently owned on D-Bus.
    /// @param available True if org.bluez is online.
    void setDaemonAvailable(bool available) {
      if (m_daemonAvailable == available) {
        return;
      }
      m_daemonAvailable = available;
      if (!available) {
        m_adapters.clear();
        m_devices.clear();
        m_activeAdapterPath.clear();
      }
      ++m_revision;
      rebuildMenuCache();
    }

    /// @brief Return whether org.bluez is currently online.
    [[nodiscard]] bool daemonAvailable() const noexcept { return m_daemonAvailable; }

    /// @brief Replace all tracked adapters with a fresh ManagedObjects snapshot.
    /// @param adapters New adapter list.
    void setAdapters(std::vector<AdapterSnapshot> adapters) {
      std::ranges::sort(adapters, [](const AdapterSnapshot& a, const AdapterSnapshot& b) { return a.path < b.path; });
      if (adapters == m_adapters) {
        return;
      }
      m_adapters = std::move(adapters);
      reconcileActiveAdapter();
      rebuildMenuCache();
    }

    /// @brief Insert or update a single adapter snapshot.
    /// @param adapter Updated adapter state.
    void upsertAdapter(AdapterSnapshot adapter) {
      const auto it =
          std::ranges::find_if(m_adapters, [&](const AdapterSnapshot& cur) { return cur.path == adapter.path; });
      if (it != m_adapters.end()) {
        if (*it == adapter) {
          return;
        }
        *it = std::move(adapter);
      } else {
        m_adapters.push_back(std::move(adapter));
        std::ranges::sort(m_adapters, [](const AdapterSnapshot& a, const AdapterSnapshot& b) {
          return a.path < b.path;
        });
      }
      reconcileActiveAdapter();
      rebuildMenuCache();
    }

    /// @brief Remove an adapter and all devices belonging to it.
    /// @param adapterPath D-Bus path of the removed adapter.
    void removeAdapter(std::string_view adapterPath) {
      const std::string prefix = std::string(adapterPath) + '/';
      const std::size_t removedAdapters =
          std::erase_if(m_adapters, [&](const AdapterSnapshot& cur) { return cur.path == adapterPath; });
      const std::size_t removedDevices = std::erase_if(m_devices, [&](const DeviceSnapshot& cur) {
        return cur.adapterPath == adapterPath || (cur.adapterPath.empty() && cur.path.starts_with(prefix));
      });
      if (removedAdapters == 0U && removedDevices == 0U) {
        return;
      }
      reconcileActiveAdapter();
      rebuildMenuCache();
    }

    /// @brief Replace all tracked devices with a fresh ManagedObjects snapshot.
    /// @param devices New device list.
    /// @note Sorts initially when empty so paired devices start at top; on subsequent refreshes,
    ///       preserves existing device row order and appends newly discovered devices at the bottom.
    void setDevices(std::vector<DeviceSnapshot> devices) {
      std::vector<DeviceSnapshot> next;
      if (m_devices.empty()) {
        next = std::move(devices);
        sortDeviceVec(next);
      } else {
        std::unordered_map<std::string, DeviceSnapshot> incomingByPath;
        incomingByPath.reserve(devices.size());
        std::vector<std::string> incomingOrder;
        incomingOrder.reserve(devices.size());
        for (auto& d : devices) {
          incomingOrder.push_back(d.path);
          incomingByPath.insert_or_assign(d.path, std::move(d));
        }
        next.reserve(incomingByPath.size());
        std::unordered_set<std::string> placed;
        placed.reserve(incomingByPath.size());
        for (const auto& existing : m_devices) {
          if (const auto it = incomingByPath.find(existing.path); it != incomingByPath.end()) {
            next.push_back(std::move(it->second));
            placed.insert(existing.path);
          }
        }
        for (const auto& path : incomingOrder) {
          if (!placed.contains(path)) {
            if (const auto it = incomingByPath.find(path); it != incomingByPath.end()) {
              next.push_back(std::move(it->second));
              placed.insert(path);
            }
          }
        }
      }
      if (next == m_devices) {
        return;
      }
      m_devices = std::move(next);
      rebuildMenuCache();
    }

    /// @brief Insert or update a single device snapshot without shifting existing device order.
    /// @param device Updated device state.
    void upsertDevice(DeviceSnapshot device) {
      const auto it =
          std::ranges::find_if(m_devices, [&](const DeviceSnapshot& cur) { return cur.path == device.path; });
      if (it != m_devices.end()) {
        if (*it == device) {
          return;
        }
        *it = std::move(device);
      } else {
        m_devices.push_back(std::move(device));
      }
      rebuildMenuCache();
    }

    /// @brief Remove a single device snapshot by D-Bus path.
    /// @param devicePath Device D-Bus object path.
    void removeDevice(std::string_view devicePath) {
      const std::size_t erased =
          std::erase_if(m_devices, [&](const DeviceSnapshot& cur) { return cur.path == devicePath; });
      if (erased == 0U) {
        return;
      }
      rebuildMenuCache();
    }

    /// @brief Select which adapter is active when multiple adapters exist.
    /// @param adapterPath Adapter D-Bus object path.
    void selectAdapter(std::string_view adapterPath) {
      const bool exists =
          std::ranges::any_of(m_adapters, [&](const AdapterSnapshot& a) { return a.path == adapterPath; });
      if (!exists || m_activeAdapterPath == adapterPath) {
        return;
      }
      m_activeAdapterPath = std::string(adapterPath);
      rebuildMenuCache();
    }

    /// @brief Update selected tray icon rendering style and refresh DBusMenu state.
    /// @param style New tray icon style preference.
    void setTrayIconStyle(TrayIconStyle style) {
      if (m_trayIconStyle == style) {
        return;
      }
      m_trayIconStyle = style;
      rebuildMenuCache();
    }

    /// @brief Return currently active tray icon rendering style preference.
    [[nodiscard]] TrayIconStyle trayIconStyle() const noexcept { return m_trayIconStyle; }

    /// @brief Record the most recent status or error notice for banner display.
    /// @param message Human-readable status text.
    /// @param isError True to style as an error banner.
    void setStatusBanner(std::string message, bool isError) {
      if (m_statusMessage == message && m_statusIsError == isError) {
        return;
      }
      m_statusMessage = std::move(message);
      m_statusIsError = isError;
    }

    /// @brief Return all known Bluetooth adapters sorted by object path.
    [[nodiscard]] const std::vector<AdapterSnapshot>& adapters() const noexcept { return m_adapters; }

    /// @brief Return the currently selected adapter if any adapter is present.
    [[nodiscard]] std::optional<AdapterSnapshot> activeAdapter() const {
      for (const auto& a : m_adapters) {
        if (a.path == m_activeAdapterPath) {
          return a;
        }
      }
      if (!m_adapters.empty()) {
        return m_adapters.front();
      }
      return std::nullopt;
    }

    /// @brief Return all tracked devices sorted by connection state, pairing state, and name.
    [[nodiscard]] const std::vector<DeviceSnapshot>& allDevices() const noexcept { return m_devices; }

    /// @brief Return devices currently connected to the active adapter (or any adapter).
    [[nodiscard]] std::vector<DeviceSnapshot> connectedDevices() const {
      std::vector<DeviceSnapshot> out;
      for (const auto& d : m_devices) {
        if (d.connected && matchesActiveAdapter(d)) {
          out.push_back(d);
        }
      }
      return out;
    }

    /// @brief Return paired or newly discovered devices not yet connected on the active adapter.
    [[nodiscard]] std::vector<DeviceSnapshot> availableDevices() const {
      std::vector<DeviceSnapshot> out;
      for (const auto& d : m_devices) {
        if (!d.connected && matchesActiveAdapter(d)) {
          out.push_back(d);
        }
      }
      return out;
    }

    /// @brief Look up a device snapshot by exact object path.
    [[nodiscard]] std::optional<DeviceSnapshot> findDevice(std::string_view devicePath) const {
      for (const auto& d : m_devices) {
        if (d.path == devicePath) {
          return d;
        }
      }
      return std::nullopt;
    }

    /// @brief Compute overall tray visual state from daemon, adapter, and connected device states.
    [[nodiscard]] TrayVisualState visualState() const noexcept {
      if (!m_daemonAvailable || m_adapters.empty()) {
        return TrayVisualState::Unavailable;
      }
      const auto ad = activeAdapter();
      if (!ad.has_value() || !ad->powered) {
        return TrayVisualState::Disabled;
      }
      const bool hasConnected = std::ranges::any_of(m_devices, [&](const DeviceSnapshot& d) {
        return d.connected && matchesActiveAdapter(d);
      });
      if (hasConnected) {
        return TrayVisualState::Connected;
      }
      if (ad->discovering) {
        return TrayVisualState::Discovering;
      }
      return TrayVisualState::Ready;
    }

    /// @brief Return concise StatusNotifierItem tooltip title.
    [[nodiscard]] std::string tooltipTitle() const {
      switch (visualState()) {
      case TrayVisualState::Unavailable:
        return "Bluetooth Unavailable";
      case TrayVisualState::Disabled:
        return "Bluetooth Off";
      case TrayVisualState::Ready:
        return "Bluetooth On";
      case TrayVisualState::Discovering:
        return "Bluetooth Scanning...";
      case TrayVisualState::Connected: {
        const auto conns = connectedDevices();
        return "Bluetooth Connected (" + std::to_string(conns.size()) + ")";
      }
      }
      return "Bluetooth";
    }

    /// @brief Return detailed StatusNotifierItem tooltip body listing active adapter and connected devices.
    [[nodiscard]] std::string tooltipBody() const {
      if (!m_daemonAvailable) {
        return "org.bluez daemon is offline (start bsdbluezd)";
      }
      const auto ad = activeAdapter();
      if (!ad.has_value()) {
        return "No Bluetooth adapter detected";
      }
      if (!ad->powered) {
        return displayNameForAdapter(*ad) + " is powered off";
      }
      const auto conns = connectedDevices();
      if (conns.empty()) {
        return ad->discovering ? "Scanning for nearby Bluetooth devices..." : "No connected devices";
      }
      std::string summary;
      for (std::size_t i = 0U; i < conns.size(); ++i) {
        if (i > 0U) {
          summary.push_back('\n');
        }
        summary += displayNameForDevice(conns[i]);
        if (const auto bat = formatBatteryLabel(conns[i].batteryPct); !bat.empty()) {
          summary += " (" + bat + ")";
        }
      }
      return summary;
    }

    /// @brief Return most recent status or error banner message.
    [[nodiscard]] const std::string& statusMessage() const noexcept { return m_statusMessage; }

    /// @brief Return true when the current status banner represents an error condition.
    [[nodiscard]] bool statusIsError() const noexcept { return m_statusIsError; }

    /// @brief Return monotonic com.canonical.dbusmenu layout revision counter (>= 1).
    [[nodiscard]] std::uint32_t menuRevision() const noexcept { return m_revision; }

    /// @brief Return the precomputed com.canonical.dbusmenu tree rooted at ID 0.
    [[nodiscard]] const MenuNode& menuTree() const noexcept { return m_menuRoot; }

    /// @brief Resolve a menu item ID into a concrete action and target path.
    [[nodiscard]] std::optional<ResolvedMenuAction> resolveMenuAction(std::int32_t itemId) const {
      const auto it = m_actionsById.find(itemId);
      if (it == m_actionsById.end()) {
        return std::nullopt;
      }
      return it->second;
    }

  private:
    static constexpr std::int32_t kIdHeader = 1;
    static constexpr std::int32_t kIdPower = 2;
    static constexpr std::int32_t kIdDiscoverable = 3;
    static constexpr std::int32_t kIdScan = 4;
    static constexpr std::int32_t kIdSepTop = 5;
    static constexpr std::int32_t kIdConnectedSection = 6;
    static constexpr std::int32_t kIdAvailableSection = 7;
    static constexpr std::int32_t kIdSepBottom = 8;
    static constexpr std::int32_t kIdOpenManager = 9;
    static constexpr std::int32_t kIdQuit = 10;
    static constexpr std::int32_t kIdTrayIconStyleMenu = 11;
    static constexpr std::int32_t kIdTrayIconStyleAuto = 12;
    static constexpr std::int32_t kIdTrayIconStyleMonochrome = 13;
    static constexpr std::int32_t kIdTrayIconStyleMonoLight = 14;
    static constexpr std::int32_t kIdTrayIconStyleMonoDark = 15;
    static constexpr std::int32_t kIdTrayIconStyleColor = 16;
    static constexpr std::int32_t kIdDynamicStart = 100;

    [[nodiscard]] bool matchesActiveAdapter(const DeviceSnapshot& dev) const {
      if (m_activeAdapterPath.empty()) {
        return true;
      }
      if (!dev.adapterPath.empty()) {
        return dev.adapterPath == m_activeAdapterPath;
      }
      return dev.path.starts_with(m_activeAdapterPath + '/');
    }

    void reconcileActiveAdapter() {
      if (m_adapters.empty()) {
        m_activeAdapterPath.clear();
        return;
      }
      const bool keepCurrent =
          std::ranges::any_of(m_adapters, [&](const AdapterSnapshot& a) { return a.path == m_activeAdapterPath; });
      if (!keepCurrent) {
        m_activeAdapterPath = m_adapters.front().path;
      }
    }

    [[nodiscard]] static std::string displayNameForAdapter(const AdapterSnapshot& ad) {
      if (auto clean = sanitizeDisplayText(ad.alias); !clean.empty()) {
        return clean;
      }
      return ad.address;
    }

    static void sortDeviceVec(std::vector<DeviceSnapshot>& devs) {
      std::ranges::sort(devs, [](const DeviceSnapshot& a, const DeviceSnapshot& b) {
        const int ra = deviceCategoryRank(a);
        const int rb = deviceCategoryRank(b);
        if (ra != rb) {
          return ra < rb;
        }
        const std::string na = displayNameForDevice(a);
        const std::string nb = displayNameForDevice(b);
        if (na != nb) {
          return na < nb;
        }
        return a.path < b.path;
      });
    }

    [[nodiscard]] std::int32_t
    allocateStableId(const std::string& targetPath, MenuActionKind kind, const std::string& arg = {}) {
      const auto key = std::make_tuple(targetPath, kind, arg);
      if (const auto it = m_stableMenuIds.find(key); it != m_stableMenuIds.end()) {
        return it->second;
      }
      const std::int32_t allocated = m_nextMenuId++;
      m_stableMenuIds.emplace(key, allocated);
      return allocated;
    }

    void rebuildMenuCache() {
      const MenuNode prevMenu = std::move(m_menuRoot);
      m_actionsById.clear();
      m_menuRoot = MenuNode{.id = 0, .childrenDisplay = "submenu"};

      const auto addAction = [&](MenuNode node) {
        if (node.actionKind != MenuActionKind::None) {
          m_actionsById[node.id] = ResolvedMenuAction{
              .kind = node.actionKind,
              .targetPath = node.targetPath,
              .actionArg = node.actionArg,
          };
        }
        m_menuRoot.children.push_back(std::move(node));
      };

      const auto ad = activeAdapter();
      std::string headerLabel = "No Bluetooth Adapter";
      if (!m_daemonAvailable) {
        headerLabel = "Bluetooth: Service Offline";
      } else if (ad.has_value()) {
        headerLabel = "Adapter: " + displayNameForAdapter(*ad);
      }

      addAction(
          MenuNode{
              .id = kIdHeader,
              .label = headerLabel,
              .iconName = std::string(trayIconName(visualState())),
              .enabled = false,
          }
      );

      const bool hasAdapter = m_daemonAvailable && ad.has_value();
      const bool powered = hasAdapter && ad->powered;
      const bool discoverable = powered && ad->discoverable;
      const bool discovering = powered && ad->discovering;

      addAction(
          MenuNode{
              .id = kIdPower,
              .label = powered ? "Power Off Bluetooth" : "Power On Bluetooth",
              .iconName = powered ? "bluetooth-active" : "bluetooth-disabled",
              .enabled = hasAdapter,
              .toggleType = "checkmark",
              .toggleState = powered ? 1 : 0,
              .actionKind = MenuActionKind::TogglePower,
              .targetPath = ad.has_value() ? ad->path : std::string{},
          }
      );

      addAction(
          MenuNode{
              .id = kIdDiscoverable,
              .label = "Discoverable",
              .iconName = "view-visible",
              .enabled = powered,
              .toggleType = "checkmark",
              .toggleState = discoverable ? 1 : 0,
              .actionKind = MenuActionKind::ToggleDiscoverable,
              .targetPath = ad.has_value() ? ad->path : std::string{},
          }
      );

      addAction(
          MenuNode{
              .id = kIdScan,
              .label = discovering ? "Stop Scanning" : "Scan for Devices",
              .iconName = discovering ? "process-stop" : "system-search",
              .enabled = powered,
              .actionKind = MenuActionKind::ToggleScan,
              .targetPath = ad.has_value() ? ad->path : std::string{},
          }
      );

      addAction(MenuNode{.id = kIdSepTop, .type = "separator"});

      const auto conns = connectedDevices();
      if (!conns.empty()) {
        addAction(
            MenuNode{
                .id = kIdConnectedSection,
                .label = "Connected Devices",
                .enabled = false,
            }
        );
        for (const auto& d : conns) {
          std::string label = displayNameForDevice(d);
          if (const auto bat = formatBatteryLabel(d.batteryPct); !bat.empty()) {
            label += " (" + bat + ")";
          }
          const std::int32_t rowId = allocateStableId(d.path, MenuActionKind::None);
          const std::int32_t discId = allocateStableId(d.path, MenuActionKind::DisconnectDevice);
          const std::int32_t forgetId = allocateStableId(d.path, MenuActionKind::ForgetDevice);

          std::vector<MenuNode> rowChildren;
          if (!d.availableAudioProfiles.empty()) {
            const std::int32_t profMenuId = allocateStableId(d.path, MenuActionKind::None, "audio_profile_menu");
            MenuNode profMenu{
                .id = profMenuId,
                .label = "Audio Profile",
                .iconName = "audio-headphones",
                .childrenDisplay = "submenu",
            };
            for (const auto& prof : d.availableAudioProfiles) {
              const std::int32_t pItemId = allocateStableId(d.path, MenuActionKind::SetAudioProfile, prof);
              MenuNode pNode{
                  .id = pItemId,
                  .label = audioProfileLabel(prof),
                  .toggleType = "radio",
                  .toggleState = (d.activeAudioProfile == prof) ? 1 : 0,
                  .actionKind = MenuActionKind::SetAudioProfile,
                  .targetPath = d.path,
                  .actionArg = prof,
              };
              m_actionsById[pItemId] = ResolvedMenuAction{
                  .kind = pNode.actionKind,
                  .targetPath = pNode.targetPath,
                  .actionArg = pNode.actionArg,
              };
              profMenu.children.push_back(std::move(pNode));
            }
            rowChildren.push_back(std::move(profMenu));

            const std::int32_t codecMenuId = allocateStableId(d.path, MenuActionKind::None, "audio_codec_menu");
            const bool codecEnabled = (d.activeAudioProfile != "off" && !d.availableAudioCodecs.empty());
            MenuNode codecMenu{
                .id = codecMenuId,
                .label = "Audio Codec",
                .iconName = "preferences-desktop-sound",
                .enabled = codecEnabled,
                .childrenDisplay = codecEnabled ? "submenu" : "",
            };
            if (codecEnabled) {
              const std::string curQual = d.audioQuality.empty() ? std::string("high") : d.audioQuality;
              if (d.activeAudioProfile == "a2dp_sink") {
                for (const auto& codec : d.availableAudioCodecs) {
                  for (const std::string_view qual : {"high", "medium", "low"}) {
                    std::string arg = codec;
                    arg.push_back(':');
                    arg.append(qual);
                    const std::int32_t cItemId = allocateStableId(d.path, MenuActionKind::SetAudioCodec, arg);
                    MenuNode cNode{
                        .id = cItemId,
                        .label = audioCodecLabel(codec, qual),
                        .toggleType = "radio",
                        .toggleState = (d.activeAudioCodec == codec && curQual == qual) ? 1 : 0,
                        .actionKind = MenuActionKind::SetAudioCodec,
                        .targetPath = d.path,
                        .actionArg = arg,
                    };
                    m_actionsById[cItemId] = ResolvedMenuAction{
                        .kind = cNode.actionKind,
                        .targetPath = cNode.targetPath,
                        .actionArg = cNode.actionArg,
                    };
                    codecMenu.children.push_back(std::move(cNode));
                  }
                }
              } else {
                for (const auto& codec : d.availableAudioCodecs) {
                  std::string arg = codec;
                  arg.push_back(':');
                  arg.append(curQual);
                  const std::int32_t cItemId = allocateStableId(d.path, MenuActionKind::SetAudioCodec, arg);
                  MenuNode cNode{
                      .id = cItemId,
                      .label = audioCodecLabel(codec),
                      .toggleType = "radio",
                      .toggleState = (d.activeAudioCodec == codec) ? 1 : 0,
                      .actionKind = MenuActionKind::SetAudioCodec,
                      .targetPath = d.path,
                      .actionArg = arg,
                  };
                  m_actionsById[cItemId] = ResolvedMenuAction{
                      .kind = cNode.actionKind,
                      .targetPath = cNode.targetPath,
                      .actionArg = cNode.actionArg,
                  };
                  codecMenu.children.push_back(std::move(cNode));
                }
              }
            }
            rowChildren.push_back(std::move(codecMenu));
            rowChildren.push_back(
                MenuNode{
                    .id = allocateStableId(d.path, MenuActionKind::None, "audio_sep"),
                    .type = "separator",
                }
            );
          }

          MenuNode discNode{
              .id = discId,
              .label = "Disconnect",
              .iconName = "network-disconnect",
              .actionKind = MenuActionKind::DisconnectDevice,
              .targetPath = d.path,
          };
          MenuNode forgetNode{
              .id = forgetId,
              .label = "Forget Device",
              .iconName = "edit-delete",
              .actionKind = MenuActionKind::ForgetDevice,
              .targetPath = d.path,
          };
          m_actionsById[discId] = ResolvedMenuAction{.kind = discNode.actionKind, .targetPath = discNode.targetPath};
          m_actionsById[forgetId] =
              ResolvedMenuAction{.kind = forgetNode.actionKind, .targetPath = forgetNode.targetPath};
          rowChildren.push_back(std::move(discNode));
          rowChildren.push_back(std::move(forgetNode));

          MenuNode row{
              .id = rowId,
              .label = std::move(label),
              .iconName = iconNameForDevice(d.icon, d.deviceClass, d.appearance, d.uuids),
              .childrenDisplay = "submenu",
              .children = std::move(rowChildren),
          };
          m_menuRoot.children.push_back(std::move(row));
        }
      }

      const auto avail = availableDevices();
      if (!avail.empty()) {
        addAction(
            MenuNode{
                .id = kIdAvailableSection,
                .label = "Available Devices",
                .enabled = false,
            }
        );
        constexpr std::size_t kMaxMenuDevices = 12U;
        const std::size_t limit = std::min(avail.size(), kMaxMenuDevices);
        for (std::size_t i = 0U; i < limit; ++i) {
          const auto& d = avail[i];
          std::string label = displayNameForDevice(d);
          if (d.paired || d.bonded) {
            label += " [Paired]";
          }
          if (d.paired || d.bonded) {
            const std::int32_t rowId = allocateStableId(d.path, MenuActionKind::None);
            const std::int32_t connId = allocateStableId(d.path, MenuActionKind::ConnectDevice);
            const std::int32_t forgetId = allocateStableId(d.path, MenuActionKind::ForgetDevice);
            MenuNode connNode{
                .id = connId,
                .label = "Connect",
                .iconName = "network-connect",
                .enabled = powered,
                .actionKind = MenuActionKind::ConnectDevice,
                .targetPath = d.path,
            };
            MenuNode forgetNode{
                .id = forgetId,
                .label = "Forget Device",
                .iconName = "edit-delete",
                .enabled = hasAdapter,
                .actionKind = MenuActionKind::ForgetDevice,
                .targetPath = d.path,
            };
            m_actionsById[connId] = ResolvedMenuAction{.kind = connNode.actionKind, .targetPath = connNode.targetPath};
            m_actionsById[forgetId] =
                ResolvedMenuAction{.kind = forgetNode.actionKind, .targetPath = forgetNode.targetPath};
            m_menuRoot.children.push_back(
                MenuNode{
                    .id = rowId,
                    .label = std::move(label),
                    .iconName = iconNameForDevice(d.icon, d.deviceClass, d.appearance, d.uuids),
                    .enabled = hasAdapter,
                    .childrenDisplay = "submenu",
                    .children = {std::move(connNode), std::move(forgetNode)},
                }
            );
          } else {
            const std::int32_t rowId = allocateStableId(d.path, MenuActionKind::ConnectDevice);
            addAction(
                MenuNode{
                    .id = rowId,
                    .label = "Connect: " + label,
                    .iconName = iconNameForDevice(d.icon, d.deviceClass, d.appearance, d.uuids),
                    .enabled = powered,
                    .actionKind = MenuActionKind::ConnectDevice,
                    .targetPath = d.path,
                }
            );
          }
        }
      }

      addAction(MenuNode{.id = kIdSepBottom, .type = "separator"});
      {
        std::vector<MenuNode> styleChildren;
        const std::array<std::pair<TrayIconStyle, std::int32_t>, 5> styleOptions = {{
            {TrayIconStyle::Auto, kIdTrayIconStyleAuto},
            {TrayIconStyle::Monochrome, kIdTrayIconStyleMonochrome},
            {TrayIconStyle::MonochromeLight, kIdTrayIconStyleMonoLight},
            {TrayIconStyle::MonochromeDark, kIdTrayIconStyleMonoDark},
            {TrayIconStyle::Color, kIdTrayIconStyleColor},
        }};
        for (const auto& [optStyle, optId] : styleOptions) {
          MenuNode item{
              .id = optId,
              .label = std::string(trayIconStyleLabel(optStyle)),
              .toggleType = "radio",
              .toggleState = (m_trayIconStyle == optStyle) ? 1 : 0,
              .actionKind = MenuActionKind::SetTrayIconStyle,
              .actionArg = std::string(trayIconStyleId(optStyle)),
          };
          m_actionsById[optId] = ResolvedMenuAction{
              .kind = MenuActionKind::SetTrayIconStyle,
              .targetPath = {},
              .actionArg = item.actionArg,
          };
          styleChildren.push_back(std::move(item));
        }
        m_menuRoot.children.push_back(
            MenuNode{
                .id = kIdTrayIconStyleMenu,
                .label = "Tray Icon Style",
                .iconName = "preferences-desktop-icons",
                .childrenDisplay = "submenu",
                .children = std::move(styleChildren),
            }
        );
      }
      addAction(
          MenuNode{
              .id = kIdOpenManager,
              .label = "Open Bluetooth Manager...",
              .iconName = "preferences-system-bluetooth",
              .actionKind = MenuActionKind::OpenWindow,
          }
      );
      addAction(
          MenuNode{
              .id = kIdQuit,
              .label = "Quit",
              .iconName = "application-exit",
              .actionKind = MenuActionKind::Quit,
          }
      );

      std::erase_if(m_stableMenuIds, [&](const auto& entry) {
        const std::string& path = std::get<0>(entry.first);
        const bool isActiveDevice =
            std::ranges::any_of(m_devices, [&](const DeviceSnapshot& dev) { return dev.path == path; });
        const bool isActiveAdapter =
            std::ranges::any_of(m_adapters, [&](const AdapterSnapshot& adp) { return adp.path == path; });
        return !isActiveDevice && !isActiveAdapter;
      });

      if (m_menuRoot != prevMenu) {
        ++m_revision;
      }
    }

    bool m_daemonAvailable = false;
    TrayIconStyle m_trayIconStyle = TrayIconStyle::Auto;
    std::vector<AdapterSnapshot> m_adapters;
    std::vector<DeviceSnapshot> m_devices;
    std::string m_activeAdapterPath;
    std::string m_statusMessage;
    bool m_statusIsError = false;
    std::uint32_t m_revision = 1U;
    std::int32_t m_nextMenuId = kIdDynamicStart;
    std::map<std::tuple<std::string, MenuActionKind, std::string>, std::int32_t> m_stableMenuIds;
    MenuNode m_menuRoot{.id = 0, .childrenDisplay = "submenu"};
    std::unordered_map<std::int32_t, ResolvedMenuAction> m_actionsById;
  };

} // namespace bsdbluez::applet

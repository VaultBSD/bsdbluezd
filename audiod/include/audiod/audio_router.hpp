/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "audiod/route_state.hpp"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bsdbluez::audiod {

  inline constexpr const char* kBtSinkName = "bsdbluez_headset";
  inline constexpr const char* kBtSourceName = "bsdbluez_headset_mic";
  inline constexpr const char* kNullSinkName = "auto_null";
  inline constexpr const char* kDefaultDspPath = "/dev/dsp.bthfp";
  inline constexpr const char* kRouterBusName = "org.vaultbsd.BsdBluez.AudioRouter";

  struct OssModuleArgs {
    std::string device;
    std::string sinkName;
    std::string sourceName;
    std::string record;
    std::string rate;
    std::string channels;
    std::string sinkProperties;
    std::string sourceProperties;

    bool operator==(const OssModuleArgs&) const = default;
  };

  struct PulseSinkInfo {
    std::uint32_t index = 0U;
    std::string name;
    std::string description;
    std::string proplistDeviceDescription;
    std::string proplistProductName;
    std::string proplistCardName;
    std::uint32_t ownerModule = 0U;

    bool operator==(const PulseSinkInfo&) const = default;
  };

  struct PulseSourceInfo {
    std::uint32_t index = 0U;
    std::string name;
    std::string description;
    bool isMonitor = false;
    std::uint32_t ownerModule = 0U;

    bool operator==(const PulseSourceInfo&) const = default;
  };

  struct PulseModuleInfo {
    std::uint32_t index = 0U;
    std::string name;
    std::string argument;
    OssModuleArgs parsedOssArgs;

    bool operator==(const PulseModuleInfo&) const = default;
  };

  struct PulseStreamInfo {
    std::uint32_t index = 0U;
    std::string name;
    std::uint32_t targetIndex = 0U;
    bool hasTargetIndex = false;
    std::string streamRestoreId;

    bool operator==(const PulseStreamInfo&) const = default;
  };

  struct PulseSnapshot {
    bool available = false;
    std::string defaultSinkName;
    std::string defaultSourceName;
    std::vector<PulseSinkInfo> sinks;
    std::vector<PulseSourceInfo> sources;
    std::vector<PulseModuleInfo> modules;
    std::vector<PulseStreamInfo> sinkInputs;
    std::vector<PulseStreamInfo> sourceOutputs;
  };

  struct StreamRestoreEntry {
    std::string name;
    std::string device;
    int mute = 0;
    bool hasVolume = false;
    std::uint32_t volumePercent = 100U;
    std::uint8_t channels = 2U;

    bool operator==(const StreamRestoreEntry&) const = default;
  };

  struct BtAudioTarget {
    std::string objectPath;
    std::string alias;
    std::string profile;   // "a2dp_sink", "hfp_hf", or "off"
    std::string dspDevice; // e.g. "/dev/dsp.bta2dp" or "/dev/dsp.bthfp"
    std::uint32_t sampleRate = 0U;
    std::uint8_t channels = 0U;
    bool connected = false;

    [[nodiscard]] bool isAudioActive() const noexcept {
      return connected && (profile == "a2dp_sink" || profile == "hfp_hf") && !dspDevice.empty();
    }

    bool operator==(const BtAudioTarget&) const = default;
  };

  struct ModuleOssLoadParams {
    std::string device;
    std::string sinkName;
    std::string sourceName;
    std::uint32_t rate = 48000U;
    std::uint8_t channels = 2U;
    bool recordZero = true;
    std::string sinkDescription;
    std::string sinkIconName;
    std::string sourceDescription;
    std::string sourceIconName;
    std::string argumentString;
  };

  struct RouterOps {
    std::function<bool(const std::string& path)> checkDeviceAccessible;
    std::function<void(const std::string& path, std::function<void()> onReady, std::function<void()> onTimeout)>
        watchDevicePath;
    std::function<void()> unwatchDevicePath;

    std::function<std::optional<int>()> getDefaultSoundUnit;
    std::function<bool(int unit)> setDefaultSoundUnit;

    std::function<RouteState()> loadRouteState;
    std::function<bool(const RouteState&)> saveRouteState;

    std::function<void(const std::string& sinkName, std::function<void(bool)> done)> setDefaultSink;
    std::function<void(const std::string& sourceName, std::function<void(bool)> done)> setDefaultSource;
    std::function<void(std::uint32_t index, const std::string& sinkName, std::function<void(bool)> done)> moveSinkInput;
    std::function<void(std::uint32_t index, const std::string& sourceName, std::function<void(bool)> done)>
        moveSourceOutput;
    std::function<void(const ModuleOssLoadParams& params, std::function<void(std::optional<std::uint32_t>)> done)>
        loadModuleOss;
    std::function<void(std::uint32_t index, std::function<void(bool)> done)> unloadModule;
    std::function<void(std::function<void(PulseSnapshot)> done)> refreshSnapshot;
    std::function<void(std::function<void(std::vector<StreamRestoreEntry>)> done)> readStreamRestore;
    std::function<void(std::vector<std::string> entryNames, std::function<void(bool)> done)> clearStreamRestoreDevices;
  };

  // Pure helper functions (exposed for unit tests and runtime reuse).
  [[nodiscard]] std::string sanitizeProplistValue(std::string_view raw, std::string_view fallback = "Bluetooth Headset");
  [[nodiscard]] bool isValidOssDevicePath(std::string_view path) noexcept;
  [[nodiscard]] std::optional<int> parseOssUnitFromNodeName(std::string_view nodeName, std::string_view prefix) noexcept;
  [[nodiscard]] bool containsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept;
  [[nodiscard]] bool isHdmiSink(const PulseSinkInfo& sink) noexcept;
  [[nodiscard]] OssModuleArgs parseOssModuleArgs(std::string_view argument);
  [[nodiscard]] bool isBsdBluezModule(const PulseModuleInfo& mod) noexcept;
  [[nodiscard]] std::uint32_t effectiveSampleRate(const BtAudioTarget& target) noexcept;
  [[nodiscard]] std::uint8_t effectiveChannelCount(const BtAudioTarget& target) noexcept;
  [[nodiscard]] bool moduleMatchesTarget(const PulseModuleInfo& mod, const BtAudioTarget& target) noexcept;
  [[nodiscard]] ModuleOssLoadParams buildModuleOssLoadParams(const BtAudioTarget& target);

  [[nodiscard]] std::string
  resolveFallbackSink(const PulseSnapshot& snap, std::string_view preferredSink, std::optional<int> defaultUnit);
  [[nodiscard]] std::string
  resolveFallbackSource(const PulseSnapshot& snap, std::string_view preferredSource, std::optional<int> defaultUnit);

  class AudioRouter {
  public:
    explicit AudioRouter(RouterOps ops, std::filesystem::path statePath = {});

    void start();
    void resetPulseState();
    void onPulseSnapshot(const PulseSnapshot& snap);
    void onStreamRestoreSnapshot(std::vector<StreamRestoreEntry> entries);
    void onBtTargetChanged(std::optional<BtAudioTarget> target, bool initialQueryCompleted = true);
    void onDeviceReady();
    void onDeviceWaitTimeout();

    [[nodiscard]] const RouteState& state() const noexcept { return m_state; }
    [[nodiscard]] bool internalTransition() const noexcept { return m_internalTransition; }
    [[nodiscard]] bool executingPlan() const noexcept { return m_executingPlan; }
    [[nodiscard]] bool waitingForDevice() const noexcept { return !m_waitingDevicePath.empty(); }

  private:
    struct TargetKey {
      std::string objectPath;
      std::string profile;
      std::string dspDevice;
      std::uint32_t sampleRate = 0U;
      std::uint8_t channels = 0U;

      bool operator==(const TargetKey&) const = default;
    };

    using StepFn = std::function<void(std::function<void()> done)>;

    [[nodiscard]] static TargetKey makeTargetKey(const BtAudioTarget& target);
    [[nodiscard]] static bool hasSinkNamed(const PulseSnapshot& snap, std::string_view name) noexcept;
    [[nodiscard]] static bool hasRealSourceNamed(const PulseSnapshot& snap, std::string_view name) noexcept;
    [[nodiscard]] static bool isIgnoredSource(const PulseSnapshot& snap, std::string_view name) noexcept;

    void persistIfDirty();
    void stopDeviceWatch();
    void startDeviceWatch(const std::string& dspPath);

    bool observePulseDefaults(const PulseSnapshot& snap);
    void evaluateState();

    void beginRestorePlan(bool isRealDisconnect, bool emergencyDspShutdown);
    void beginAttachPlan(const BtAudioTarget& target);
    void enqueueStep(StepFn step);
    void runNextStep();
    void finishPlan();
    void cancelPlan();

    [[nodiscard]] std::optional<std::string> intentionalPinForStream(std::string_view restoreId) const;
    void appendScrubPlan(bool movedOffDsp0);

    RouterOps m_ops;
    std::filesystem::path m_statePath;

    RouteState m_state;
    RouteState m_lastPersistedState;
    bool m_started = false;

    PulseSnapshot m_lastSnapshot;
    bool m_hasPulseSnapshot = false;
    bool m_hasDbusInitial = false;

    std::vector<StreamRestoreEntry> m_tdbEntries;
    bool m_hasTdbSnapshot = false;

    std::optional<BtAudioTarget> m_btTarget;
    std::optional<TargetKey> m_attachedTargetKey;
    std::optional<TargetKey> m_suppressedTargetKey;
    bool m_btSourceRouted = false;

    std::string m_waitingDevicePath;
    bool m_internalTransition = false;
    bool m_executingPlan = false;
    bool m_reconcileAfterPlan = false;
    bool m_stepRunning = false;
    std::uint64_t m_planGeneration = 0U;
    std::deque<StepFn> m_steps;

    std::unordered_set<std::string> m_routerMovedRestoreIds;
    std::unordered_set<std::string> m_preMoveIntentionalPins;
    bool m_lastRestoreMovedOffDsp0 = false;
  };

} // namespace bsdbluez::audiod

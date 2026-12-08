/* SPDX-License-Identifier: BSD-3-Clause */
#include "audiod/audio_router.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bsdbluez::audiod {

  namespace {

    [[nodiscard]] std::string unquoteTokenValue(std::string_view sv) {
      if (sv.size() >= 2U
          && ((sv.front() == '"' && sv.back() == '"') || (sv.front() == '\'' && sv.back() == '\''))) {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
      }
      std::string out;
      out.reserve(sv.size());
      for (std::size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '\\' && i + 1U < sv.size()) {
          out.push_back(sv[i + 1U]);
          ++i;
          continue;
        }
        out.push_back(sv[i]);
      }
      return out;
    }

    [[nodiscard]] std::vector<std::string_view> splitPulseArgTokens(std::string_view text) {
      std::vector<std::string_view> tokens;
      std::size_t i = 0;
      const std::size_t n = text.size();
      while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(text[i])) != 0) {
          ++i;
        }
        if (i >= n) {
          break;
        }
        const std::size_t start = i;
        char quote = '\0';
        while (i < n) {
          const char ch = text[i];
          if (quote != '\0') {
            if (ch == '\\' && i + 1U < n) {
              i += 2U;
              continue;
            }
            if (ch == quote) {
              quote = '\0';
            }
            ++i;
            continue;
          }
          if (ch == '"' || ch == '\'') {
            quote = ch;
            ++i;
            continue;
          }
          if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            break;
          }
          ++i;
        }
        tokens.push_back(text.substr(start, i - start));
      }
      return tokens;
    }

    [[nodiscard]] std::optional<std::uint32_t> findSinkIndex(const PulseSnapshot& snap, std::string_view name) noexcept {
      for (const auto& sink : snap.sinks) {
        if (sink.name == name) {
          return sink.index;
        }
      }
      return std::nullopt;
    }

    [[nodiscard]] std::optional<std::uint32_t>
    findSourceIndex(const PulseSnapshot& snap, std::string_view name) noexcept {
      for (const auto& src : snap.sources) {
        if (src.name == name) {
          return src.index;
        }
      }
      return std::nullopt;
    }

    [[nodiscard]] bool isNonBtRealSink(std::string_view name) noexcept {
      return !name.empty() && name != kBtSinkName && name != kNullSinkName;
    }

    [[nodiscard]] bool isNonBtRealSource(const PulseSourceInfo& src) noexcept {
      return !src.name.empty()
          && !src.isMonitor
          && !src.name.ends_with(".monitor")
          && src.name != kBtSourceName
          && src.name != kNullSinkName;
    }

    [[nodiscard]] std::optional<std::uint32_t> parseUint32Strict(std::string_view sv) noexcept {
      if (sv.empty()) {
        return std::nullopt;
      }
      std::uint32_t val = 0U;
      const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
      if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return std::nullopt;
      }
      return val;
    }

  } // namespace

  std::string sanitizeProplistValue(std::string_view raw, std::string_view fallback) {
    std::string out;
    out.reserve(raw.size());
    bool prevSpace = true;
    for (const char rawCh : raw) {
      const auto ch = static_cast<unsigned char>(rawCh);
      if (ch < 0x20U || ch == 0x7FU || ch == '\'' || ch == '"' || ch == '\\' || std::isspace(ch) != 0) {
        if (!prevSpace) {
          out.push_back(' ');
          prevSpace = true;
        }
        continue;
      }
      out.push_back(rawCh);
      prevSpace = false;
    }
    while (!out.empty() && out.back() == ' ') {
      out.pop_back();
    }
    if (out.empty()) {
      return std::string(fallback);
    }
    return out;
  }

  bool isValidOssDevicePath(std::string_view path) noexcept {
    if (!path.starts_with("/dev/") || path.size() <= 5U) {
      return false;
    }
    return std::ranges::none_of(path, [](char rawCh) noexcept {
      const auto ch = static_cast<unsigned char>(rawCh);
      return ch < 0x20U || ch == 0x7FU || ch == '"' || ch == '\'' || ch == '\\' || std::isspace(ch) != 0;
    });
  }

  std::optional<int> parseOssUnitFromNodeName(std::string_view nodeName, std::string_view prefix) noexcept {
    if (!nodeName.starts_with(prefix)) {
      return std::nullopt;
    }
    const std::string_view suffix = nodeName.substr(prefix.size());
    if (suffix.empty()) {
      return std::nullopt;
    }
    int unit = -1;
    const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), unit);
    if (ec != std::errc{} || ptr != suffix.data() + suffix.size() || unit < 0) {
      return std::nullopt;
    }
    return unit;
  }

  bool containsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
      return true;
    }
    if (haystack.size() < needle.size()) {
      return false;
    }
    const auto it = std::ranges::search(haystack, needle, [](char a, char b) noexcept {
      return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    return !it.empty();
  }

  bool isHdmiSink(const PulseSinkInfo& sink) noexcept {
    return containsAsciiCaseInsensitive(sink.name, "hdmi")
        || containsAsciiCaseInsensitive(sink.description, "hdmi")
        || containsAsciiCaseInsensitive(sink.proplistDeviceDescription, "hdmi")
        || containsAsciiCaseInsensitive(sink.proplistProductName, "hdmi")
        || containsAsciiCaseInsensitive(sink.proplistCardName, "hdmi");
  }

  OssModuleArgs parseOssModuleArgs(std::string_view argument) {
    OssModuleArgs args;
    for (const std::string_view token : splitPulseArgTokens(argument)) {
      const std::size_t eqPos = token.find('=');
      if (eqPos == std::string_view::npos || eqPos == 0U) {
        continue;
      }
      const std::string_view key = token.substr(0, eqPos);
      std::string val = unquoteTokenValue(token.substr(eqPos + 1U));
      if (key == "device") {
        args.device = std::move(val);
      } else if (key == "sink_name") {
        args.sinkName = std::move(val);
      } else if (key == "source_name") {
        args.sourceName = std::move(val);
      } else if (key == "record") {
        args.record = std::move(val);
      } else if (key == "rate") {
        args.rate = std::move(val);
      } else if (key == "channels") {
        args.channels = std::move(val);
      } else if (key == "sink_properties") {
        args.sinkProperties = std::move(val);
      } else if (key == "source_properties") {
        args.sourceProperties = std::move(val);
      }
    }
    return args;
  }

  bool isBsdBluezModule(const PulseModuleInfo& mod) noexcept {
    if (mod.name != "module-oss") {
      return false;
    }
    return mod.parsedOssArgs.sinkName == kBtSinkName || mod.parsedOssArgs.sourceName == kBtSourceName;
  }

  std::uint32_t effectiveSampleRate(const BtAudioTarget& target) noexcept {
    if (target.sampleRate > 0U) {
      return target.sampleRate;
    }
    return (target.profile == "a2dp_sink") ? 48000U : 16000U;
  }

  std::uint8_t effectiveChannelCount(const BtAudioTarget& target) noexcept {
    if (target.channels > 0U) {
      return target.channels;
    }
    return (target.profile == "a2dp_sink") ? 2U : 1U;
  }

  bool moduleMatchesTarget(const PulseModuleInfo& mod, const BtAudioTarget& target) noexcept {
    if (mod.name != "module-oss" || target.dspDevice.empty()) {
      return false;
    }
    if (mod.parsedOssArgs.sinkName != kBtSinkName || mod.parsedOssArgs.device != target.dspDevice) {
      return false;
    }
    const std::uint32_t wantRate = effectiveSampleRate(target);
    const std::uint8_t wantChannels = effectiveChannelCount(target);
    if (!mod.parsedOssArgs.rate.empty()) {
      const auto parsedRate = parseUint32Strict(mod.parsedOssArgs.rate);
      if (parsedRate.has_value() && *parsedRate != wantRate) {
        return false;
      }
    }
    if (!mod.parsedOssArgs.channels.empty()) {
      const auto parsedCh = parseUint32Strict(mod.parsedOssArgs.channels);
      if (parsedCh.has_value() && *parsedCh != wantChannels) {
        return false;
      }
    }
    if (target.profile == "a2dp_sink") {
      return mod.parsedOssArgs.record == "0" && mod.parsedOssArgs.sourceName.empty();
    }
    if (target.profile == "hfp_hf") {
      return mod.parsedOssArgs.sourceName == kBtSourceName && mod.parsedOssArgs.record != "0";
    }
    return false;
  }

  ModuleOssLoadParams buildModuleOssLoadParams(const BtAudioTarget& target) {
    ModuleOssLoadParams params;
    const bool isA2dp = (target.profile == "a2dp_sink");
    params.device = target.dspDevice;
    params.sinkName = kBtSinkName;
    params.rate = effectiveSampleRate(target);
    params.channels = effectiveChannelCount(target);
    params.recordZero = isA2dp;
    const std::string safeDesc = sanitizeProplistValue(target.alias);
    params.sinkDescription = safeDesc;
    params.sinkIconName = isA2dp ? "audio-headphones" : "audio-headset";

    params.argumentString = "device=" + params.device + " sink_name=" + params.sinkName;
    if (isA2dp) {
      params.argumentString += " sink_properties='device.description=\"" + safeDesc
          + "\" device.icon_name=audio-headphones'"
          + " rate=" + std::to_string(params.rate)
          + " channels=" + std::to_string(static_cast<unsigned>(params.channels))
          + " record=0";
    } else {
      params.sourceName = kBtSourceName;
      params.sourceDescription = safeDesc;
      params.sourceIconName = "audio-headset";
      params.argumentString += " source_name=" + params.sourceName
          + " sink_properties='device.description=\"" + safeDesc
          + "\" device.icon_name=audio-headset'"
          + " source_properties='device.description=\"" + safeDesc
          + "\" device.icon_name=audio-headset'"
          + " rate=" + std::to_string(params.rate)
          + " channels=" + std::to_string(static_cast<unsigned>(params.channels));
    }
    return params;
  }

  std::string
  resolveFallbackSink(const PulseSnapshot& snap, std::string_view preferredSink, std::optional<int> defaultUnit) {
    // (1) Persisted preferred_sink if present, not BT, not auto_null.
    if (isNonBtRealSink(preferredSink) && findSinkIndex(snap, preferredSink).has_value()) {
      return std::string(preferredSink);
    }

    // (2) oss_output.dsp<hw.snd.default_unit>
    if (defaultUnit.has_value() && *defaultUnit >= 0) {
      const std::string unitSink = "oss_output.dsp" + std::to_string(*defaultUnit);
      if (findSinkIndex(snap, unitSink).has_value()) {
        return unitSink;
      }
    }

    // (3) First non-HDMI, non-BT, non-auto_null sink.
    for (const auto& sink : snap.sinks) {
      if (isNonBtRealSink(sink.name) && !isHdmiSink(sink)) {
        return sink.name;
      }
    }

    // (4) First non-BT, non-auto_null sink.
    for (const auto& sink : snap.sinks) {
      if (isNonBtRealSink(sink.name)) {
        return sink.name;
      }
    }
    return {};
  }

  std::string
  resolveFallbackSource(const PulseSnapshot& snap, std::string_view preferredSource, std::optional<int> defaultUnit) {
    // (1) Persisted preferred_source if present and non-monitor, non-BT, non-auto_null.
    if (!preferredSource.empty() && preferredSource != kBtSourceName && preferredSource != kNullSinkName
        && !preferredSource.ends_with(".monitor")) {
      for (const auto& src : snap.sources) {
        if (src.name == preferredSource && isNonBtRealSource(src)) {
          return src.name;
        }
      }
    }

    // (2) oss_input.dsp<hw.snd.default_unit>
    if (defaultUnit.has_value() && *defaultUnit >= 0) {
      const std::string unitSource = "oss_input.dsp" + std::to_string(*defaultUnit);
      for (const auto& src : snap.sources) {
        if (src.name == unitSource && isNonBtRealSource(src)) {
          return src.name;
        }
      }
    }

    // (3) First real non-monitor, non-BT, non-auto_null source.
    for (const auto& src : snap.sources) {
      if (isNonBtRealSource(src)) {
        return src.name;
      }
    }
    return {};
  }

  AudioRouter::AudioRouter(RouterOps ops, std::filesystem::path statePath)
      : m_ops(std::move(ops)), m_statePath(std::move(statePath)) {}

  void AudioRouter::start() {
    if (m_started) {
      return;
    }
    m_started = true;
    if (m_ops.loadRouteState) {
      m_state = m_ops.loadRouteState();
    } else if (!m_statePath.empty()) {
      m_state = loadRouteState(m_statePath);
    }
    // Sanitize persisted fields in case an older file stored invalid values.
    if (m_state.preferredSink == kBtSinkName || m_state.preferredSink == kNullSinkName) {
      m_state.preferredSink.clear();
    }
    if (m_state.preferredSource == kBtSourceName
        || m_state.preferredSource == kNullSinkName
        || m_state.preferredSource.ends_with(".monitor")) {
      m_state.preferredSource.clear();
    }
    m_lastPersistedState = m_state;
  }

  void AudioRouter::resetPulseState() {
    cancelPlan();
    stopDeviceWatch();
    m_hasPulseSnapshot = false;
    m_hasTdbSnapshot = false;
    m_lastSnapshot = PulseSnapshot{};
    m_internalTransition = false;
    m_reconcileAfterPlan = false;
    m_attachedTargetKey.reset();
  }

  void AudioRouter::onStreamRestoreSnapshot(std::vector<StreamRestoreEntry> entries) {
    m_tdbEntries = std::move(entries);
    m_hasTdbSnapshot = true;
  }

  void AudioRouter::onPulseSnapshot(const PulseSnapshot& snap) {
    if (!m_started) {
      start();
    }
    m_lastSnapshot = snap;
    m_hasPulseSnapshot = snap.available;
    if (!snap.available) {
      return;
    }
    if (m_executingPlan) {
      m_reconcileAfterPlan = true;
      return;
    }
    if (!m_hasDbusInitial) {
      return;
    }
    evaluateState();
  }

  void AudioRouter::onBtTargetChanged(std::optional<BtAudioTarget> target, bool initialQueryCompleted) {
    if (!m_started) {
      start();
    }
    if (initialQueryCompleted) {
      m_hasDbusInitial = true;
    }

    const std::optional<BtAudioTarget> prevTarget = m_btTarget;
    if (target.has_value() && !target->isAudioActive()) {
      target.reset();
    }

    // Reset user_overrode_bt on fresh connect or disconnect.
    if (!target.has_value()) {
      if (prevTarget.has_value()) {
        m_state.userOverrodeBt = false;
      }
      m_suppressedTargetKey.reset();
    } else {
      const bool freshConnect = !prevTarget.has_value() || prevTarget->objectPath != target->objectPath;
      if (freshConnect) {
        m_state.userOverrodeBt = false;
      }
      if (m_suppressedTargetKey.has_value() && makeTargetKey(*target) != *m_suppressedTargetKey) {
        m_suppressedTargetKey.reset();
      }
    }

    m_btTarget = std::move(target);
    persistIfDirty();

    if (!m_hasPulseSnapshot || !m_hasDbusInitial) {
      return;
    }
    if (m_executingPlan) {
      m_reconcileAfterPlan = true;
      return;
    }
    evaluateState();
  }

  void AudioRouter::onDeviceReady() {
    if (m_waitingDevicePath.empty()) {
      return;
    }
    const std::string waiting = m_waitingDevicePath;
    if (m_ops.checkDeviceAccessible && !m_ops.checkDeviceAccessible(waiting)) {
      return;
    }
    stopDeviceWatch();
    if (!m_hasPulseSnapshot || !m_hasDbusInitial || m_executingPlan) {
      m_reconcileAfterPlan = true;
      return;
    }
    evaluateState();
  }

  void AudioRouter::onDeviceWaitTimeout() {
    if (m_waitingDevicePath.empty()) {
      return;
    }
    const std::string waiting = m_waitingDevicePath;
    stopDeviceWatch();
    if (m_ops.checkDeviceAccessible && m_ops.checkDeviceAccessible(waiting)) {
      if (!m_hasPulseSnapshot || !m_hasDbusInitial || m_executingPlan) {
        m_reconcileAfterPlan = true;
        return;
      }
      evaluateState();
      return;
    }
    if (m_btTarget.has_value() && m_btTarget->dspDevice == waiting) {
      m_suppressedTargetKey = makeTargetKey(*m_btTarget);
    }
  }

  AudioRouter::TargetKey AudioRouter::makeTargetKey(const BtAudioTarget& target) {
    return TargetKey{
        .objectPath = target.objectPath,
        .profile = target.profile,
        .dspDevice = target.dspDevice,
        .sampleRate = effectiveSampleRate(target),
        .channels = effectiveChannelCount(target),
    };
  }

  bool AudioRouter::hasSinkNamed(const PulseSnapshot& snap, std::string_view name) noexcept {
    return findSinkIndex(snap, name).has_value();
  }

  bool AudioRouter::hasRealSourceNamed(const PulseSnapshot& snap, std::string_view name) noexcept {
    for (const auto& src : snap.sources) {
      if (src.name == name && !src.isMonitor && !src.name.ends_with(".monitor")) {
        return true;
      }
    }
    return false;
  }

  bool AudioRouter::isIgnoredSource(const PulseSnapshot& snap, std::string_view name) noexcept {
    if (name.empty() || name == kNullSinkName || name == kBtSourceName || name.ends_with(".monitor")) {
      return true;
    }
    for (const auto& src : snap.sources) {
      if (src.name == name && src.isMonitor) {
        return true;
      }
    }
    return false;
  }

  void AudioRouter::persistIfDirty() {
    if (m_state == m_lastPersistedState) {
      return;
    }
    if (m_ops.saveRouteState) {
      if (m_ops.saveRouteState(m_state)) {
        m_lastPersistedState = m_state;
      }
    } else if (!m_statePath.empty()) {
      if (saveRouteStateAtomic(m_statePath, m_state)) {
        m_lastPersistedState = m_state;
      }
    } else {
      m_lastPersistedState = m_state;
    }
  }

  void AudioRouter::stopDeviceWatch() {
    m_waitingDevicePath.clear();
    if (m_ops.unwatchDevicePath) {
      m_ops.unwatchDevicePath();
    }
  }

  void AudioRouter::startDeviceWatch(const std::string& dspPath) {
    if (m_waitingDevicePath == dspPath) {
      return;
    }
    stopDeviceWatch();
    m_waitingDevicePath = dspPath;
    if (m_ops.watchDevicePath) {
      m_ops.watchDevicePath(
          dspPath, [this]() { onDeviceReady(); }, [this]() { onDeviceWaitTimeout(); }
      );
    }
  }

  bool AudioRouter::observePulseDefaults(const PulseSnapshot& snap) {
    if (m_internalTransition) {
      return false;
    }

    const bool btSinkExists = hasSinkNamed(snap, kBtSinkName);
    const bool btSourceExists = hasRealSourceNamed(snap, kBtSourceName);
    bool emergencyFallback = false;

    // 2x2 SERVER | CHANGE invariant for sink:
    const std::string& defSink = snap.defaultSinkName;
    if (defSink == kBtSinkName) {
      if (m_state.btRouted && m_state.userOverrodeBt) {
        // User manually switched back to BT sink while connected.
        m_state.userOverrodeBt = false;
      }
    } else if (!defSink.empty() && defSink != kNullSinkName) {
      if (!m_state.btRouted) {
        m_state.preferredSink = defSink;
      } else if (btSinkExists) {
        // Manual user switch away from BT while AirPods are still connected.
        m_state.preferredSink = defSink;
        m_state.userOverrodeBt = true;
      } else {
        // bt_routed && !btSinkExists -> DSP shutdown emergency fallback: NEVER save X!
        emergencyFallback = true;
      }
    } else if (m_state.btRouted && !btSinkExists) {
      emergencyFallback = true;
    }

    // Mirrored logic for source:
    // Note: if emergencyFallback already triggered (m_state.btRouted && !btSinkExists, e.g. DSP shutdown or reboot
    // recovery), never overwrite preferred_source with PulseAudio's fallback source (e.g. oss_input.dsp0).
    const std::string& defSource = snap.defaultSourceName;
    if (!emergencyFallback) {
      if (!isIgnoredSource(snap, defSource)) {
        if (!m_btSourceRouted) {
          m_state.preferredSource = defSource;
        } else if (btSourceExists) {
          // User manually switched microphone away from BT mic during HFP call.
          m_state.preferredSource = defSource;
        } else {
          // HFP mic vanished unexpectedly: NEVER save oss_input.dsp0!
          emergencyFallback = true;
        }
      } else if (m_btSourceRouted && !btSourceExists) {
        emergencyFallback = true;
      }
    }

    persistIfDirty();
    return emergencyFallback;
  }

  void AudioRouter::evaluateState() {
    if (!m_hasPulseSnapshot || !m_hasDbusInitial || m_executingPlan) {
      return;
    }

    const bool emergencyDspShutdown = observePulseDefaults(m_lastSnapshot);
    if (emergencyDspShutdown) {
      if (m_btTarget.has_value()) {
        m_suppressedTargetKey = makeTargetKey(*m_btTarget);
      }
      stopDeviceWatch();
      beginRestorePlan(/*isRealDisconnect=*/false, /*emergencyDspShutdown=*/true);
      return;
    }

    const bool hasAnyBtModule = std::ranges::any_of(m_lastSnapshot.modules, isBsdBluezModule);
    const bool btSinkExists = hasSinkNamed(m_lastSnapshot, kBtSinkName);
    const bool btSourceExists = hasRealSourceNamed(m_lastSnapshot, kBtSourceName);

    // No active BT audio device on D-Bus:
    if (!m_btTarget.has_value()) {
      stopDeviceWatch();
      m_attachedTargetKey.reset();
      const bool needsRestore = m_state.btRouted
          || m_btSourceRouted
          || hasAnyBtModule
          || btSinkExists
          || btSourceExists
          || m_lastSnapshot.defaultSinkName == kBtSinkName
          || m_lastSnapshot.defaultSourceName == kBtSourceName;
      if (needsRestore) {
        beginRestorePlan(/*isRealDisconnect=*/true, /*emergencyDspShutdown=*/false);
      }
      return;
    }

    const BtAudioTarget target = *m_btTarget;
    const TargetKey wantKey = makeTargetKey(target);

    if (m_suppressedTargetKey.has_value() && wantKey == *m_suppressedTargetKey) {
      return;
    }

    // Check if already attached cleanly with matching module & routing state.
    std::vector<const PulseModuleInfo*> btModules;
    for (const auto& mod : m_lastSnapshot.modules) {
      if (isBsdBluezModule(mod)) {
        btModules.push_back(&mod);
      }
    }

    const bool matchingModuleLoaded = (btModules.size() == 1U && moduleMatchesTarget(*btModules[0], target));
    const bool sinkRoutedOk = m_state.userOverrodeBt || (m_lastSnapshot.defaultSinkName == kBtSinkName);
    const bool sourceRoutedOk = (target.profile != "hfp_hf")
        ? (m_lastSnapshot.defaultSourceName != kBtSourceName)
        : (m_lastSnapshot.defaultSourceName == kBtSourceName);

    if (matchingModuleLoaded && m_state.btRouted && m_attachedTargetKey == wantKey && sinkRoutedOk && sourceRoutedOk) {
      stopDeviceWatch();
      return;
    }

    // Wait for target /dev/dsp.* accessibility BEFORE unloading old module-oss (zero speaker leak on A2DP<->HFP).
    if (!isValidOssDevicePath(target.dspDevice)) {
      return;
    }
    if (m_ops.checkDeviceAccessible && !m_ops.checkDeviceAccessible(target.dspDevice)) {
      startDeviceWatch(target.dspDevice);
      return;
    }

    stopDeviceWatch();
    beginAttachPlan(target);
  }

  std::optional<std::string> AudioRouter::intentionalPinForStream(std::string_view restoreId) const {
    if (restoreId.empty()) {
      return std::nullopt;
    }
    for (const auto& entry : m_tdbEntries) {
      if (entry.name == restoreId && !entry.device.empty() && entry.device != kBtSinkName
          && entry.device != kBtSourceName) {
        return entry.device;
      }
    }
    return std::nullopt;
  }

  void AudioRouter::appendScrubPlan(bool movedOffDsp0) {
    if (!m_ops.readStreamRestore || !m_ops.clearStreamRestoreDevices) {
      return;
    }
    enqueueStep([this, movedOffDsp0](std::function<void()> done) {
      m_ops.readStreamRestore([this, movedOffDsp0, done = std::move(done)](std::vector<StreamRestoreEntry> entries) {
        m_tdbEntries = std::move(entries);
        m_hasTdbSnapshot = true;

        std::unordered_set<std::string> scrubSet;
        for (const auto& entry : m_tdbEntries) {
          if (entry.device.empty()) {
            continue;
          }
          if (entry.device == kBtSinkName || entry.device == kBtSourceName) {
            scrubSet.insert(entry.name);
            continue;
          }
          if (movedOffDsp0 && entry.device == "oss_output.dsp0"
              && !m_preMoveIntentionalPins.contains(entry.name)) {
            scrubSet.insert(entry.name);
            continue;
          }
          if (m_routerMovedRestoreIds.contains(entry.name)
              && !m_preMoveIntentionalPins.contains(entry.name)) {
            scrubSet.insert(entry.name);
          }
        }
        if (scrubSet.empty()) {
          done();
          return;
        }
        std::vector<std::string> toClear(scrubSet.begin(), scrubSet.end());
        m_ops.clearStreamRestoreDevices(std::move(toClear), [done = std::move(done)](bool) { done(); });
      });
    });
  }

  void AudioRouter::beginRestorePlan(bool isRealDisconnect, bool emergencyDspShutdown) {
    m_executingPlan = true;
    m_internalTransition = true;
    m_reconcileAfterPlan = false;
    m_routerMovedRestoreIds.clear();
    m_preMoveIntentionalPins.clear();
    m_lastRestoreMovedOffDsp0 = false;

    const std::optional<int> defaultUnit =
        m_ops.getDefaultSoundUnit ? m_ops.getDefaultSoundUnit() : std::nullopt;
    const std::string fallbackSink = resolveFallbackSink(m_lastSnapshot, m_state.preferredSink, defaultUnit);
    const std::string fallbackSource = resolveFallbackSource(m_lastSnapshot, m_state.preferredSource, defaultUnit);

    const bool restoreSinkDefault = !m_state.userOverrodeBt && !fallbackSink.empty();
    const bool restoreSource = (m_btSourceRouted || hasRealSourceNamed(m_lastSnapshot, kBtSourceName)
        || m_lastSnapshot.defaultSourceName == kBtSourceName
        || (!m_state.preferredSource.empty() && m_lastSnapshot.defaultSourceName == "oss_input.dsp0"
            && m_state.preferredSource != "oss_input.dsp0"))
        && !fallbackSource.empty();

    // Step 1: Immediately restore default sink & OSS dunit BEFORE reading TDB or unloading modules (<1ms response).
    if (restoreSinkDefault && m_lastSnapshot.defaultSinkName != fallbackSink && m_ops.setDefaultSink) {
      enqueueStep([this, fallbackSink](std::function<void()> done) {
        m_ops.setDefaultSink(fallbackSink, [done = std::move(done)](bool) { done(); });
      });
    }
    if (restoreSinkDefault && m_ops.setDefaultSoundUnit) {
      if (const auto unit = parseOssUnitFromNodeName(fallbackSink, "oss_output.dsp"); unit.has_value()) {
        enqueueStep([this, u = *unit](std::function<void()> done) {
          (void)m_ops.setDefaultSoundUnit(u);
          done();
        });
      }
    }
    if (restoreSource && m_lastSnapshot.defaultSourceName != fallbackSource && m_ops.setDefaultSource) {
      enqueueStep([this, fallbackSource](std::function<void()> done) {
        m_ops.setDefaultSource(fallbackSource, [done = std::move(done)](bool) { done(); });
      });
    }

    // Step 2: Refresh TDB snapshot if not cached yet so intentional per-app pins are respected.
    if (!m_hasTdbSnapshot && m_ops.readStreamRestore) {
      enqueueStep([this](std::function<void()> done) {
        m_ops.readStreamRestore([this, done = std::move(done)](std::vector<StreamRestoreEntry> entries) {
          m_tdbEntries = std::move(entries);
          m_hasTdbSnapshot = true;
          done();
        });
      });
    }

    // Step 3: Move active streams off BT (or off oss_output.dsp0 on emergency fallback) BEFORE unloading modules.
    enqueueStep([this, fallbackSink, fallbackSource, restoreSinkDefault, restoreSource, isRealDisconnect,
                 emergencyDspShutdown](std::function<void()> done) {
      for (const auto& entry : m_tdbEntries) {
        if (!entry.device.empty() && entry.device != kBtSinkName && entry.device != kBtSourceName) {
          if (!(emergencyDspShutdown && entry.device == "oss_output.dsp0")) {
            m_preMoveIntentionalPins.insert(entry.name);
          }
        }
      }

      const std::optional<std::uint32_t> btSinkIdx = findSinkIndex(m_lastSnapshot, kBtSinkName);
      const std::optional<std::uint32_t> dsp0Idx = findSinkIndex(m_lastSnapshot, "oss_output.dsp0");
      const std::optional<std::uint32_t> fallbackSinkIdx = findSinkIndex(m_lastSnapshot, fallbackSink);
      const bool btSinkPresent = btSinkIdx.has_value();

      if (restoreSinkDefault && m_ops.moveSinkInput) {
        for (const auto& si : m_lastSnapshot.sinkInputs) {
          if (fallbackSinkIdx.has_value() && si.hasTargetIndex && si.targetIndex == *fallbackSinkIdx) {
            continue;
          }
          const bool onBt = btSinkIdx.has_value() && si.hasTargetIndex && si.targetIndex == *btSinkIdx;
          const bool dumpedOnDsp0 = (!btSinkPresent && (emergencyDspShutdown || m_state.btRouted)
              && fallbackSink != "oss_output.dsp0" && dsp0Idx.has_value() && si.hasTargetIndex
              && si.targetIndex == *dsp0Idx);
          if (!onBt && !dumpedOnDsp0) {
            continue;
          }
          if (const auto pin = intentionalPinForStream(si.streamRestoreId);
              pin.has_value() && !(dumpedOnDsp0 && *pin == "oss_output.dsp0")) {
            continue;
          }
          if (dumpedOnDsp0) {
            m_lastRestoreMovedOffDsp0 = true;
          }
          if (!si.streamRestoreId.empty()) {
            m_routerMovedRestoreIds.insert(si.streamRestoreId);
          }
          enqueueStep([this, idx = si.index, fallbackSink](std::function<void()> stepDone) {
            m_ops.moveSinkInput(idx, fallbackSink, [stepDone = std::move(stepDone)](bool) { stepDone(); });
          });
        }
      }

      if (restoreSource && m_ops.moveSourceOutput) {
        std::unordered_set<std::uint32_t> monitorIndices;
        for (const auto& src : m_lastSnapshot.sources) {
          if (src.isMonitor || src.name.ends_with(".monitor")) {
            monitorIndices.insert(src.index);
          }
        }
        const std::optional<std::uint32_t> btSrcIdx = findSourceIndex(m_lastSnapshot, kBtSourceName);
        const std::optional<std::uint32_t> dsp0SrcIdx = findSourceIndex(m_lastSnapshot, "oss_input.dsp0");
        const std::optional<std::uint32_t> fallbackSrcIdx = findSourceIndex(m_lastSnapshot, fallbackSource);
        const bool btSrcPresent = btSrcIdx.has_value();

        for (const auto& so : m_lastSnapshot.sourceOutputs) {
          if (so.hasTargetIndex && monitorIndices.contains(so.targetIndex)) {
            continue;
          }
          if (fallbackSrcIdx.has_value() && so.hasTargetIndex && so.targetIndex == *fallbackSrcIdx) {
            continue;
          }
          const bool onBt = btSrcIdx.has_value() && so.hasTargetIndex && so.targetIndex == *btSrcIdx;
          const bool dumpedOnDsp0 = (!btSrcPresent && m_btSourceRouted && fallbackSource != "oss_input.dsp0"
              && dsp0SrcIdx.has_value() && so.hasTargetIndex && so.targetIndex == *dsp0SrcIdx);
          if (!onBt && !dumpedOnDsp0) {
            continue;
          }
          if (const auto pin = intentionalPinForStream(so.streamRestoreId);
              pin.has_value() && !(dumpedOnDsp0 && *pin == "oss_input.dsp0")) {
            continue;
          }
          if (!so.streamRestoreId.empty()) {
            m_routerMovedRestoreIds.insert(so.streamRestoreId);
          }
          enqueueStep([this, idx = so.index, fallbackSource](std::function<void()> stepDone) {
            m_ops.moveSourceOutput(idx, fallbackSource, [stepDone = std::move(stepDone)](bool) { stepDone(); });
          });
        }
      }

      // Step 4: Unload any remaining bsdbluez_headset modules.
      if (m_ops.unloadModule) {
        for (const auto& mod : m_lastSnapshot.modules) {
          if (isBsdBluezModule(mod)) {
            enqueueStep([this, modIdx = mod.index](std::function<void()> stepDone) {
              m_ops.unloadModule(modIdx, [stepDone = std::move(stepDone)](bool) { stepDone(); });
            });
          }
        }
      }

      // Step 5: Update state & persist, scrub TDB, then refresh snapshot.
      enqueueStep([this, isRealDisconnect, emergencyDspShutdown](std::function<void()> stepDone) {
        m_state.btRouted = false;
        m_btSourceRouted = false;
        m_attachedTargetKey.reset();
        if (isRealDisconnect || emergencyDspShutdown) {
          m_state.userOverrodeBt = false;
        }
        persistIfDirty();
        stepDone();
      });

      appendScrubPlan(m_lastRestoreMovedOffDsp0 || emergencyDspShutdown);

      if (m_ops.refreshSnapshot) {
        enqueueStep([this](std::function<void()> stepDone) {
          m_ops.refreshSnapshot([this, stepDone = std::move(stepDone)](PulseSnapshot snap) {
            if (snap.available) {
              m_lastSnapshot = std::move(snap);
              m_hasPulseSnapshot = true;
            }
            stepDone();
          });
        });
      }

      done();
    });

    runNextStep();
  }

  void AudioRouter::beginAttachPlan(const BtAudioTarget& target) {
    m_executingPlan = true;
    m_internalTransition = true;
    m_reconcileAfterPlan = false;
    m_routerMovedRestoreIds.clear();
    m_preMoveIntentionalPins.clear();

    // Capture current non-BT defaults before touching anything.
    if (!m_state.btRouted && !m_lastSnapshot.defaultSinkName.empty()
        && m_lastSnapshot.defaultSinkName != kBtSinkName
        && m_lastSnapshot.defaultSinkName != kNullSinkName) {
      m_state.preferredSink = m_lastSnapshot.defaultSinkName;
    }
    if (!m_btSourceRouted && !isIgnoredSource(m_lastSnapshot, m_lastSnapshot.defaultSourceName)) {
      m_state.preferredSource = m_lastSnapshot.defaultSourceName;
    }

    const bool isHfp = (target.profile == "hfp_hf");
    const std::optional<int> defaultUnit =
        m_ops.getDefaultSoundUnit ? m_ops.getDefaultSoundUnit() : std::nullopt;
    const std::string fallbackSource = resolveFallbackSource(m_lastSnapshot, m_state.preferredSource, defaultUnit);

    if (!m_hasTdbSnapshot && m_ops.readStreamRestore) {
      enqueueStep([this](std::function<void()> done) {
        m_ops.readStreamRestore([this, done = std::move(done)](std::vector<StreamRestoreEntry> entries) {
          m_tdbEntries = std::move(entries);
          m_hasTdbSnapshot = true;
          done();
        });
      });
    }

    // Check existing modules: keep matching module if unique, otherwise unload stale ones (without speaker bounce!).
    std::vector<const PulseModuleInfo*> btModules;
    for (const auto& mod : m_lastSnapshot.modules) {
      if (isBsdBluezModule(mod)) {
        btModules.push_back(&mod);
      }
    }
    const bool alreadyMatches = (btModules.size() == 1U && moduleMatchesTarget(*btModules[0], target));

    if (!alreadyMatches) {
      // If transitioning HFP -> A2DP, restore source to preferred/fallback before unloading the HFP module.
      if (!isHfp && (m_btSourceRouted || m_lastSnapshot.defaultSourceName == kBtSourceName)
          && !fallbackSource.empty()) {
        if (m_ops.setDefaultSource) {
          enqueueStep([this, fallbackSource](std::function<void()> done) {
            m_ops.setDefaultSource(fallbackSource, [done = std::move(done)](bool) { done(); });
          });
        }
        if (m_ops.moveSourceOutput) {
          const std::optional<std::uint32_t> btSrcIdx = findSourceIndex(m_lastSnapshot, kBtSourceName);
          if (btSrcIdx.has_value()) {
            for (const auto& so : m_lastSnapshot.sourceOutputs) {
              if (so.hasTargetIndex && so.targetIndex == *btSrcIdx) {
                if (!so.streamRestoreId.empty()) {
                  m_routerMovedRestoreIds.insert(so.streamRestoreId);
                }
                enqueueStep([this, idx = so.index, fallbackSource](std::function<void()> done) {
                  m_ops.moveSourceOutput(idx, fallbackSource, [done = std::move(done)](bool) { done(); });
                });
              }
            }
          }
        }
      }

      if (m_ops.unloadModule) {
        for (const auto* mod : btModules) {
          enqueueStep([this, modIdx = mod->index](std::function<void()> done) {
            m_ops.unloadModule(modIdx, [done = std::move(done)](bool) { done(); });
          });
        }
      }

      if (m_ops.loadModuleOss) {
        const ModuleOssLoadParams loadParams = buildModuleOssLoadParams(target);
        enqueueStep([this, loadParams](std::function<void()> done) {
          m_ops.loadModuleOss(loadParams, [done = std::move(done)](std::optional<std::uint32_t>) { done(); });
        });
      }

      if (m_ops.refreshSnapshot) {
        enqueueStep([this](std::function<void()> done) {
          m_ops.refreshSnapshot([this, done = std::move(done)](PulseSnapshot snap) {
            if (snap.available) {
              m_lastSnapshot = std::move(snap);
              m_hasPulseSnapshot = true;
            }
            done();
          });
        });
      }
    }

    // Route default sink/source & streams using refreshed snapshot.
    enqueueStep([this, target, isHfp](std::function<void()> done) {
      for (const auto& entry : m_tdbEntries) {
        if (!entry.device.empty() && entry.device != kBtSinkName && entry.device != kBtSourceName) {
          m_preMoveIntentionalPins.insert(entry.name);
        }
      }

      const std::optional<std::uint32_t> btSinkIdx = findSinkIndex(m_lastSnapshot, kBtSinkName);
      if (!btSinkIdx.has_value()) {
        // Module failed to create sink; suppress this target until disconnect/change to prevent retry loops.
        m_suppressedTargetKey = makeTargetKey(target);
        done();
        return;
      }

      if (!m_state.userOverrodeBt) {
        if (m_lastSnapshot.defaultSinkName != kBtSinkName && m_ops.setDefaultSink) {
          enqueueStep([this](std::function<void()> stepDone) {
            m_ops.setDefaultSink(kBtSinkName, [stepDone = std::move(stepDone)](bool) { stepDone(); });
          });
        }
        if (m_ops.moveSinkInput) {
          for (const auto& si : m_lastSnapshot.sinkInputs) {
            if (si.hasTargetIndex && si.targetIndex == *btSinkIdx) {
              continue;
            }
            if (intentionalPinForStream(si.streamRestoreId).has_value()) {
              continue;
            }
            if (!si.streamRestoreId.empty()) {
              m_routerMovedRestoreIds.insert(si.streamRestoreId);
            }
            enqueueStep([this, idx = si.index](std::function<void()> stepDone) {
              m_ops.moveSinkInput(idx, kBtSinkName, [stepDone = std::move(stepDone)](bool) { stepDone(); });
            });
          }
        }
      }

      if (isHfp) {
        const std::optional<std::uint32_t> btSrcIdx = findSourceIndex(m_lastSnapshot, kBtSourceName);
        if (btSrcIdx.has_value()) {
          if (m_lastSnapshot.defaultSourceName != kBtSourceName && m_ops.setDefaultSource) {
            enqueueStep([this](std::function<void()> stepDone) {
              m_ops.setDefaultSource(kBtSourceName, [stepDone = std::move(stepDone)](bool) { stepDone(); });
            });
          }
          if (m_ops.moveSourceOutput) {
            std::unordered_set<std::uint32_t> monitorIndices;
            for (const auto& src : m_lastSnapshot.sources) {
              if (src.isMonitor || src.name.ends_with(".monitor")) {
                monitorIndices.insert(src.index);
              }
            }
            for (const auto& so : m_lastSnapshot.sourceOutputs) {
              if (so.hasTargetIndex && monitorIndices.contains(so.targetIndex)) {
                continue;
              }
              if (so.hasTargetIndex && so.targetIndex == *btSrcIdx) {
                continue;
              }
              if (intentionalPinForStream(so.streamRestoreId).has_value()) {
                continue;
              }
              if (!so.streamRestoreId.empty()) {
                m_routerMovedRestoreIds.insert(so.streamRestoreId);
              }
              enqueueStep([this, idx = so.index](std::function<void()> stepDone) {
                m_ops.moveSourceOutput(idx, kBtSourceName, [stepDone = std::move(stepDone)](bool) { stepDone(); });
              });
            }
          }
          m_btSourceRouted = true;
        }
      } else {
        m_btSourceRouted = false;
      }

      enqueueStep([this, target](std::function<void()> stepDone) {
        m_state.btRouted = true;
        m_attachedTargetKey = makeTargetKey(target);
        persistIfDirty();
        stepDone();
      });

      appendScrubPlan(/*movedOffDsp0=*/false);

      if (m_ops.refreshSnapshot) {
        enqueueStep([this](std::function<void()> stepDone) {
          m_ops.refreshSnapshot([this, stepDone = std::move(stepDone)](PulseSnapshot snap) {
            if (snap.available) {
              m_lastSnapshot = std::move(snap);
              m_hasPulseSnapshot = true;
            }
            stepDone();
          });
        });
      }

      done();
    });

    runNextStep();
  }

  void AudioRouter::enqueueStep(StepFn step) { m_steps.push_back(std::move(step)); }

  void AudioRouter::runNextStep() {
    if (m_stepRunning) {
      return;
    }
    struct StepState {
      bool inStep = true;
      bool completedSync = false;
      bool doneCalled = false;
    };
    while (!m_steps.empty()) {
      auto step = std::move(m_steps.front());
      m_steps.pop_front();
      auto st = std::make_shared<StepState>();
      const std::uint64_t gen = m_planGeneration;
      m_stepRunning = true;
      step([this, gen, st]() {
        if (st->doneCalled || gen != m_planGeneration) {
          return;
        }
        st->doneCalled = true;
        if (st->inStep) {
          st->completedSync = true;
        } else {
          m_stepRunning = false;
          runNextStep();
        }
      });
      st->inStep = false;
      if (!st->completedSync) {
        return;
      }
      m_stepRunning = false;
      if (gen != m_planGeneration) {
        return;
      }
    }
    finishPlan();
  }

  void AudioRouter::finishPlan() {
    m_executingPlan = false;
    m_internalTransition = false;
    m_stepRunning = false;
    if (m_reconcileAfterPlan) {
      m_reconcileAfterPlan = false;
      evaluateState();
    }
  }

  void AudioRouter::cancelPlan() {
    ++m_planGeneration;
    m_steps.clear();
    m_stepRunning = false;
    m_executingPlan = false;
    m_internalTransition = false;
    m_reconcileAfterPlan = false;
  }

} // namespace bsdbluez::audiod

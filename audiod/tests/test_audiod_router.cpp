/* SPDX-License-Identifier: BSD-3-Clause */
#include "audiod/audio_router.hpp"
#include "audiod/route_state.hpp"
#include "test_check.hpp"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace {

  using namespace bsdbluez::audiod;

  struct MockPulseHarness {
    PulseSnapshot snap;
    std::vector<StreamRestoreEntry> tdb;
    RouteState persisted;
    bool hasPersisted = false;

    std::optional<int> hwDefaultUnit = 3;
    std::vector<int> setUnitCalls;
    bool dspAccessible = true;
    bool watchStarted = false;
    std::function<void()> pendingReadyCb;
    std::function<void()> pendingTimeoutCb;

    std::vector<std::string> opsLog;
    std::uint32_t nextModIndex = 100U;
    std::uint32_t nextNodeIndex = 200U;
    bool failLoadModule = false;
    bool asyncMode = false;
    std::deque<std::function<void()>> deferredCallbacks;

    template <typename Fn>
    void dispatchCallback(Fn&& fn) {
      if (asyncMode) {
        deferredCallbacks.emplace_back(std::forward<Fn>(fn));
      } else {
        fn();
      }
    }

    void drainAsyncCallbacks() {
      while (!deferredCallbacks.empty()) {
        auto cb = std::move(deferredCallbacks.front());
        deferredCallbacks.pop_front();
        cb();
      }
    }

    MockPulseHarness() {
      snap.available = true;
      snap.defaultSinkName = "oss_output.dsp3";
      snap.defaultSourceName = "oss_input.dsp3";
      snap.sinks = {
          PulseSinkInfo{0U, "oss_output.dsp0", "ATI R6xx HDMI", "ATI R6xx HDMI", "", "", 10U},
          PulseSinkInfo{1U, "oss_output.dsp1", "ATI R6xx HDMI", "ATI R6xx HDMI", "", "", 11U},
          PulseSinkInfo{3U, "oss_output.dsp3", "Realtek ALC294 Analog", "Realtek ALC294 Analog", "", "", 13U},
          PulseSinkInfo{4U, "oss_output.dsp4", "Realtek ALC294 Headphones", "Realtek ALC294 Headphones", "", "", 14U},
      };
      snap.sources = {
          PulseSourceInfo{0U, "oss_output.dsp0.monitor", "Monitor of HDMI", true, 10U},
          PulseSourceInfo{1U, "oss_output.dsp3.monitor", "Monitor of Analog", true, 13U},
          PulseSourceInfo{2U, "oss_input.dsp0", "HDMI Input", false, 10U},
          PulseSourceInfo{3U, "oss_input.dsp3", "Realtek ALC294 Mic", false, 13U},
      };
    }

    RouterOps makeOps() {
      return RouterOps{
          .checkDeviceAccessible = [this](const std::string&) { return dspAccessible; },
          .watchDevicePath =
              [this](const std::string&, std::function<void()> onReady, std::function<void()> onTimeout) {
                watchStarted = true;
                pendingReadyCb = std::move(onReady);
                pendingTimeoutCb = std::move(onTimeout);
              },
          .unwatchDevicePath =
              [this]() {
                watchStarted = false;
                pendingReadyCb = nullptr;
                pendingTimeoutCb = nullptr;
              },
          .getDefaultSoundUnit = [this]() { return hwDefaultUnit; },
          .setDefaultSoundUnit =
              [this](int unit) {
                setUnitCalls.push_back(unit);
                opsLog.push_back("set-dunit:" + std::to_string(unit));
                return true;
              },
          .loadRouteState =
              [this]() {
                return hasPersisted ? persisted : RouteState{};
              },
          .saveRouteState =
              [this](const RouteState& st) {
                persisted = st;
                hasPersisted = true;
                return true;
              },
          .setDefaultSink =
              [this](const std::string& sinkName, std::function<void(bool)> done) {
                opsLog.push_back("set-default-sink:" + sinkName);
                snap.defaultSinkName = sinkName;
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
          .setDefaultSource =
              [this](const std::string& sourceName, std::function<void(bool)> done) {
                opsLog.push_back("set-default-source:" + sourceName);
                snap.defaultSourceName = sourceName;
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
          .moveSinkInput =
              [this](std::uint32_t index, const std::string& sinkName, std::function<void(bool)> done) {
                opsLog.push_back("move-sink-input:" + std::to_string(index) + "->" + sinkName);
                std::uint32_t targetIdx = 0U;
                for (const auto& s : snap.sinks) {
                  if (s.name == sinkName) {
                    targetIdx = s.index;
                    break;
                  }
                }
                for (auto& si : snap.sinkInputs) {
                  if (si.index == index) {
                    si.targetIndex = targetIdx;
                    si.hasTargetIndex = true;
                    // Simulate PulseAudio module-stream-restore saving device on move!
                    if (!si.streamRestoreId.empty()) {
                      bool found = false;
                      for (auto& e : tdb) {
                        if (e.name == si.streamRestoreId) {
                          e.device = sinkName;
                          found = true;
                          break;
                        }
                      }
                      if (!found) {
                        tdb.push_back(StreamRestoreEntry{si.streamRestoreId, sinkName, 0, true, 85U, 2U});
                      }
                    }
                    break;
                  }
                }
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
          .moveSourceOutput =
              [this](std::uint32_t index, const std::string& sourceName, std::function<void(bool)> done) {
                opsLog.push_back("move-source-output:" + std::to_string(index) + "->" + sourceName);
                std::uint32_t targetIdx = 0U;
                for (const auto& s : snap.sources) {
                  if (s.name == sourceName) {
                    targetIdx = s.index;
                    break;
                  }
                }
                for (auto& so : snap.sourceOutputs) {
                  if (so.index == index) {
                    so.targetIndex = targetIdx;
                    so.hasTargetIndex = true;
                    if (!so.streamRestoreId.empty()) {
                      bool found = false;
                      for (auto& e : tdb) {
                        if (e.name == so.streamRestoreId) {
                          e.device = sourceName;
                          found = true;
                          break;
                        }
                      }
                      if (!found) {
                        tdb.push_back(StreamRestoreEntry{so.streamRestoreId, sourceName, 0, true, 90U, 1U});
                      }
                    }
                    break;
                  }
                }
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
          .loadModuleOss =
              [this](const ModuleOssLoadParams& params, std::function<void(std::optional<std::uint32_t>)> done) {
                opsLog.push_back("load-module-oss:" + params.argumentString);
                if (failLoadModule) {
                  dispatchCallback([done = std::move(done)]() { done(std::nullopt); });
                  return;
                }
                const std::uint32_t modIdx = nextModIndex++;
                PulseModuleInfo mod;
                mod.index = modIdx;
                mod.name = "module-oss";
                mod.argument = params.argumentString;
                mod.parsedOssArgs = parseOssModuleArgs(params.argumentString);
                snap.modules.push_back(mod);

                const std::uint32_t sinkIdx = nextNodeIndex++;
                snap.sinks.push_back(
                    PulseSinkInfo{sinkIdx, kBtSinkName, params.sinkDescription, params.sinkDescription, "", "", modIdx}
                );
                if (!params.sourceName.empty()) {
                  const std::uint32_t srcIdx = nextNodeIndex++;
                  snap.sources.push_back(
                      PulseSourceInfo{srcIdx, kBtSourceName, params.sourceDescription, false, modIdx}
                  );
                }
                dispatchCallback([done = std::move(done), modIdx]() { done(modIdx); });
              },
          .unloadModule =
              [this](std::uint32_t index, std::function<void(bool)> done) {
                opsLog.push_back("unload-module:" + std::to_string(index));
                std::erase_if(snap.modules, [index](const PulseModuleInfo& m) { return m.index == index; });
                std::erase_if(snap.sinks, [index](const PulseSinkInfo& s) { return s.ownerModule == index; });
                std::erase_if(snap.sources, [index](const PulseSourceInfo& s) { return s.ownerModule == index; });
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
          .refreshSnapshot =
              [this](std::function<void(PulseSnapshot)> done) {
                dispatchCallback([this, done = std::move(done)]() { done(snap); });
              },
          .readStreamRestore =
              [this](std::function<void(std::vector<StreamRestoreEntry>)> done) {
                dispatchCallback([this, done = std::move(done)]() { done(tdb); });
              },
          .clearStreamRestoreDevices =
              [this](std::vector<std::string> entryNames, std::function<void(bool)> done) {
                opsLog.push_back("clear-tdb:" + std::to_string(entryNames.size()));
                for (auto& e : tdb) {
                  if (std::ranges::find(entryNames, e.name) != entryNames.end()) {
                    e.device.clear();
                  }
                }
                dispatchCallback([done = std::move(done)]() { done(true); });
              },
      };
    }

    void simulateBtDspShutdown() {
      std::vector<std::uint32_t> btMods;
      for (const auto& m : snap.modules) {
        if (isBsdBluezModule(m)) {
          btMods.push_back(m.index);
        }
      }
      std::erase_if(snap.modules, isBsdBluezModule);
      std::erase_if(snap.sinks, [](const PulseSinkInfo& s) { return s.name == kBtSinkName; });
      std::erase_if(snap.sources, [](const PulseSourceInfo& s) { return s.name == kBtSourceName; });
      // PulseAudio picks index 0 (oss_output.dsp0 / oss_input.dsp0) as emergency fallback!
      snap.defaultSinkName = "oss_output.dsp0";
      for (auto& si : snap.sinkInputs) {
        si.targetIndex = 0U;
        si.hasTargetIndex = true;
      }
    }
  };

  BtAudioTarget makeA2dpTarget(std::string alias = "AirPods Pro") {
    return BtAudioTarget{
        .objectPath = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF",
        .alias = std::move(alias),
        .profile = "a2dp_sink",
        .dspDevice = "/dev/dsp.bta2dp",
        .sampleRate = 48000U,
        .channels = 2U,
        .connected = true,
    };
  }

  BtAudioTarget makeHfpTarget(std::string alias = "AirPods Pro") {
    return BtAudioTarget{
        .objectPath = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF",
        .alias = std::move(alias),
        .profile = "hfp_hf",
        .dspDevice = "/dev/dsp.bthfp",
        .sampleRate = 16000U,
        .channels = 1U,
        .connected = true,
    };
  }

  void testRouteStatePersistence() {
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "bsdbluez_audiod_test_state";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    const std::filesystem::path filePath = tmpDir / "bsdbluez" / "audio-route.json";
    RouteState st{
        .preferredSink = "oss_output.dsp3",
        .preferredSource = "oss_input.dsp3",
        .btRouted = true,
        .userOverrodeBt = false,
    };
    TEST_CHECK(saveRouteStateAtomic(filePath, st));
    TEST_CHECK(std::filesystem::exists(filePath));
    const RouteState loaded = loadRouteState(filePath);
    TEST_CHECK(loaded == st);

    // Ensure no leftover .tmp files exist.
    int fileCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(filePath.parent_path())) {
      (void)entry;
      ++fileCount;
    }
    TEST_CHECK(fileCount == 1);

    // Corrupt JSON returns default safely.
    const RouteState bad = parseRouteStateJson("{not valid json");
    TEST_CHECK(bad == RouteState{});

    // Escaped quotes round-trip cleanly.
    RouteState quoted{
        .preferredSink = "sink.\"quoted\"\\name",
        .preferredSource = "src\t1",
        .btRouted = false,
        .userOverrodeBt = true,
    };
    TEST_CHECK(parseRouteStateJson(serializeRouteStateJson(quoted)) == quoted);

    std::filesystem::remove_all(tmpDir, ec);
  }

  void testHelpersAndFallbackHierarchy() {
    TEST_CHECK(sanitizeProplistValue("  Vasyl's \"AirPods\"\\Pro \n ") == "Vasyl s AirPods Pro");
    TEST_CHECK(sanitizeProplistValue("''\"\"\\") == "Bluetooth Headset");
    TEST_CHECK(isValidOssDevicePath("/dev/dsp.bta2dp"));
    TEST_CHECK(!isValidOssDevicePath("/dev/"));
    TEST_CHECK(!isValidOssDevicePath("/tmp/dsp"));
    TEST_CHECK(!isValidOssDevicePath("/dev/dsp bad"));

    TEST_CHECK(parseOssUnitFromNodeName("oss_output.dsp3", "oss_output.dsp") == std::optional<int>(3));
    TEST_CHECK(parseOssUnitFromNodeName("oss_output.dsp12", "oss_output.dsp") == std::optional<int>(12));
    TEST_CHECK(!parseOssUnitFromNodeName("oss_output.dsp3.0", "oss_output.dsp").has_value());
    TEST_CHECK(!parseOssUnitFromNodeName("bsdbluez_headset", "oss_output.dsp").has_value());

    PulseSnapshot snap;
    snap.sinks = {
        PulseSinkInfo{0U, "oss_output.dsp0", "ATI R6xx HDMI", "", "", "", 1U},
        PulseSinkInfo{1U, "oss_output.dsp1", "Monitor", "DisplayPort/HDMI Audio", "", "", 2U},
        PulseSinkInfo{3U, "oss_output.dsp3", "Realtek ALC294 Analog", "", "", "", 3U},
        PulseSinkInfo{4U, "oss_output.dsp4", "Realtek ALC294 Headphones", "", "", "", 4U},
        PulseSinkInfo{5U, kNullSinkName, "Dummy Output", "", "", "", 5U},
        PulseSinkInfo{6U, kBtSinkName, "AirPods", "", "", "", 6U},
    };
    // 1) preferred_sink present -> picks preferred_sink.
    TEST_CHECK(resolveFallbackSink(snap, "oss_output.dsp4", 3) == "oss_output.dsp4");
    // 2) preferred_sink unplugged -> picks oss_output.dsp<hw.snd.default_unit>.
    TEST_CHECK(resolveFallbackSink(snap, "oss_output.dsp9", 3) == "oss_output.dsp3");
    // 3) default_unit missing -> picks first non-HDMI non-BT non-auto_null.
    TEST_CHECK(resolveFallbackSink(snap, "oss_output.dsp9", 7) == "oss_output.dsp3");
    // Remove dsp3 -> picks dsp4, skipping HDMI dsp0/dsp1.
    std::erase_if(snap.sinks, [](const PulseSinkInfo& s) { return s.name == "oss_output.dsp3"; });
    TEST_CHECK(resolveFallbackSink(snap, "oss_output.dsp9", 3) == "oss_output.dsp4");
    // Remove dsp4 -> picks dsp0 (HDMI), never auto_null or bsdbluez_headset.
    std::erase_if(snap.sinks, [](const PulseSinkInfo& s) { return s.name == "oss_output.dsp4"; });
    TEST_CHECK(resolveFallbackSink(snap, "", std::nullopt) == "oss_output.dsp0");
    // Only auto_null + bsdbluez_headset -> empty.
    std::erase_if(snap.sinks, [](const PulseSinkInfo& s) {
      return s.name == "oss_output.dsp0" || s.name == "oss_output.dsp1";
    });
    TEST_CHECK(resolveFallbackSink(snap, "", std::nullopt).empty());

    // Sources hierarchy.
    snap.sources = {
        PulseSourceInfo{0U, "oss_output.dsp0.monitor", "Monitor", true, 1U},
        PulseSourceInfo{1U, kBtSourceName, "AirPods Mic", false, 6U},
        PulseSourceInfo{2U, "oss_input.dsp0", "HDMI Mic", false, 1U},
        PulseSourceInfo{3U, "oss_input.dsp3", "Analog Mic", false, 3U},
    };
    TEST_CHECK(resolveFallbackSource(snap, "oss_input.dsp0", 3) == "oss_input.dsp0");
    TEST_CHECK(resolveFallbackSource(snap, "oss_input.dsp9", 3) == "oss_input.dsp3");
    TEST_CHECK(resolveFallbackSource(snap, "", std::nullopt) == "oss_input.dsp0");
  }

  void testDspShutdownEmergencyRestoreAndTdbScrubbing() {
    MockPulseHarness h;
    // Firefox is unpinned (no TDB entry or empty); Discord is intentionally pinned to dsp4.
    h.tdb = {
        StreamRestoreEntry{"sink-input-by-application-name:Firefox", "", 1, true, 75U, 2U},
        StreamRestoreEntry{"sink-input-by-application-name:Discord", "oss_output.dsp4", 0, true, 90U, 2U},
    };
    h.snap.sinkInputs = {
        PulseStreamInfo{11U, "Firefox", 3U, true, "sink-input-by-application-name:Firefox"},
        PulseStreamInfo{12U, "Discord", 4U, true, "sink-input-by-application-name:Discord"},
    };

    AudioRouter router(h.makeOps());
    router.start();
    router.onStreamRestoreSnapshot(h.tdb);
    router.onBtTargetChanged(std::nullopt, true);
    router.onPulseSnapshot(h.snap);

    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");
    TEST_CHECK(!router.state().btRouted);

    // Connect AirPods (A2DP).
    h.opsLog.clear();
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(router.state().btRouted);
    TEST_CHECK(!router.state().userOverrodeBt);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
    // Firefox moved to bsdbluez_headset; Discord stayed on dsp4!
    TEST_CHECK(h.snap.sinkInputs[0].targetIndex != 4U);
    TEST_CHECK(h.snap.sinkInputs[1].targetIndex == 4U);
    // Firefox's TDB pin was scrubbed to empty while preserving mute=1 and volume=75; Discord's pin was preserved!
    TEST_CHECK(h.tdb[0].device.empty());
    TEST_CHECK(h.tdb[0].mute == 1);
    TEST_CHECK(h.tdb[0].volumePercent == 75U);
    TEST_CHECK(h.tdb[1].device == "oss_output.dsp4");

    // Simulate DSP shutdown BEFORE D-Bus Connected=false arrives!
    h.opsLog.clear();
    h.setUnitCalls.clear();
    h.simulateBtDspShutdown();
    router.onPulseSnapshot(h.snap);

    // Must IMMEDIATELY restore oss_output.dsp3 without saving oss_output.dsp0!
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");
    TEST_CHECK(h.setUnitCalls.size() == 1U && h.setUnitCalls[0] == 3);
    // Firefox moved off dsp0 to dsp3; Discord stayed on dsp4 (wait: simulateBtDspShutdown put all on 0, check Firefox moved to 3).
    TEST_CHECK(h.snap.sinkInputs[0].targetIndex == 3U);
    // Firefox TDB pin scrubbed again; Discord TDB pin still preserved!
    TEST_CHECK(h.tdb[0].device.empty());
    TEST_CHECK(h.tdb[1].device == "oss_output.dsp4");

    // Even if another snapshot arrives while D-Bus still has stale Connected=true, router must NOT re-attach!
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");

    // 1s later D-Bus Connected=false arrives: preferred_sink remains dsp3, no extra moves.
    h.opsLog.clear();
    router.onBtTargetChanged(std::nullopt);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");
    TEST_CHECK(h.opsLog.empty());
  }

  void testManualSwitchWhileConnected() {
    MockPulseHarness h;
    AudioRouter router(h.makeOps());
    router.start();
    router.onBtTargetChanged(makeA2dpTarget());
    router.onPulseSnapshot(h.snap);

    TEST_CHECK(router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);

    // User manually switches to wired headphones (dsp4) while AirPods are still connected.
    h.opsLog.clear();
    h.snap.defaultSinkName = "oss_output.dsp4";
    router.onPulseSnapshot(h.snap);

    TEST_CHECK(router.state().preferredSink == "oss_output.dsp4");
    TEST_CHECK(router.state().userOverrodeBt);
    TEST_CHECK(router.state().btRouted);
    // Must NOT pull default sink back to BT!
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp4");
    TEST_CHECK(h.opsLog.empty());

    // User switches back to bsdbluez_headset manually -> clears userOverrodeBt.
    h.snap.defaultSinkName = kBtSinkName;
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(!router.state().userOverrodeBt);

    // User switches back to dsp4 again -> re-sets userOverrodeBt.
    h.snap.defaultSinkName = "oss_output.dsp4";
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().userOverrodeBt);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp4");

    // AirPods disconnect -> stay on dsp4 (do NOT revert to dsp3)!
    router.onBtTargetChanged(std::nullopt);
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(!router.state().userOverrodeBt);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp4");
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp4");

    // Fresh reconnect resets userOverrodeBt and routes to BT again.
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(router.state().btRouted);
    TEST_CHECK(!router.state().userOverrodeBt);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
  }

  void testRebootLoginRecovery() {
    MockPulseHarness h;
    h.hasPersisted = true;
    h.persisted = RouteState{
        .preferredSink = "oss_output.dsp3",
        .preferredSource = "oss_input.dsp3",
        .btRouted = true,
        .userOverrodeBt = false,
    };
    // Simulate reboot where module-default-device-restore failed to find bsdbluez_headset and booted on dsp0!
    h.snap.defaultSinkName = "oss_output.dsp0";
    h.snap.defaultSourceName = "oss_input.dsp0";
    h.snap.sinkInputs = {PulseStreamInfo{20U, "Music", 0U, true, "sink-input-by-application-name:Music"}};

    AudioRouter router(h.makeOps());
    router.start();
    router.onPulseSnapshot(h.snap);
    // D-Bus says no active BT device after startup query.
    router.onBtTargetChanged(std::nullopt, true);

    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");
    TEST_CHECK(router.state().preferredSource == "oss_input.dsp3");
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");
    TEST_CHECK(h.snap.defaultSourceName == "oss_input.dsp3");
    TEST_CHECK(h.snap.sinkInputs[0].targetIndex == 3U);
    TEST_CHECK(h.setUnitCalls.size() == 1U && h.setUnitCalls[0] == 3);
  }

  void testA2dpHfpTransitionAndDeviceReadiness() {
    MockPulseHarness h;
    h.snap.sinkInputs = {PulseStreamInfo{31U, "Call", 3U, true, "sink-input-by-application-name:Call"}};
    h.snap.sourceOutputs = {PulseStreamInfo{41U, "MicRec", 3U, true, "source-output-by-application-name:MicRec"}};

    AudioRouter router(h.makeOps());
    router.start();
    router.onBtTargetChanged(makeA2dpTarget());
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
    TEST_CHECK(h.snap.defaultSourceName == "oss_input.dsp3");

    // Switch to HFP while /dev/dsp.bthfp is NOT ready yet!
    h.opsLog.clear();
    h.dspAccessible = false;
    router.onBtTargetChanged(makeHfpTarget());
    TEST_CHECK(router.waitingForDevice());
    TEST_CHECK(h.watchStarted);
    // Old A2DP module must NOT be unloaded before /dev/dsp.bthfp becomes accessible (zero speaker leak)!
    TEST_CHECK(h.opsLog.empty());
    TEST_CHECK(h.snap.modules.size() == 1U);

    // /dev/dsp.bthfp becomes accessible via devd event!
    h.dspAccessible = true;
    TEST_CHECK(static_cast<bool>(h.pendingReadyCb));
    h.pendingReadyCb();

    TEST_CHECK(!router.waitingForDevice());
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
    TEST_CHECK(h.snap.defaultSourceName == kBtSourceName);
    // Verify we NEVER set default sink to oss_output.dsp3 mid-transition (zero speaker leak!).
    for (const auto& op : h.opsLog) {
      TEST_CHECK(op != "set-default-sink:oss_output.dsp3");
    }

    // Switch back HFP -> A2DP: source must restore to oss_input.dsp3, sink stays on bsdbluez_headset without bouncing.
    h.opsLog.clear();
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
    TEST_CHECK(h.snap.defaultSourceName == "oss_input.dsp3");
    for (const auto& op : h.opsLog) {
      TEST_CHECK(op != "set-default-sink:oss_output.dsp3");
    }

    // While in A2DP mode (no BT mic), changing default source must update preferredSource without false emergency restore!
    h.snap.defaultSourceName = "oss_input.dsp0";
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().preferredSource == "oss_input.dsp0");
    TEST_CHECK(router.state().btRouted);
  }

  void testDeviceWaitTimeoutAbortsCleanly() {
    MockPulseHarness h;
    h.dspAccessible = false;
    AudioRouter router(h.makeOps());
    router.start();
    router.onPulseSnapshot(h.snap);
    router.onBtTargetChanged(makeA2dpTarget());

    TEST_CHECK(router.waitingForDevice());
    TEST_CHECK(h.watchStarted);
    TEST_CHECK(static_cast<bool>(h.pendingTimeoutCb));

    h.pendingTimeoutCb();
    TEST_CHECK(!router.waitingForDevice());
    TEST_CHECK(!h.watchStarted);
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");
  }

  void testLoadModuleFailureDoesNotLoop() {
    MockPulseHarness h;
    h.failLoadModule = true;
    AudioRouter router(h.makeOps());
    router.start();
    router.onPulseSnapshot(h.snap);

    h.opsLog.clear();
    router.onBtTargetChanged(makeA2dpTarget());
    const auto loadCount = std::ranges::count_if(h.opsLog, [](const std::string& s) {
      return s.starts_with("load-module-oss:");
    });
    TEST_CHECK(loadCount == 1);
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");

    // Additional snapshots must not re-attempt load-module-oss for the suppressed target.
    h.opsLog.clear();
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(h.opsLog.empty());

    // Disconnect clears suppression so subsequent reconnect attaches cleanly.
    router.onBtTargetChanged(std::nullopt);
    h.failLoadModule = false;
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
  }

  void testNeverSaveAutoNullAndSuspendedModuleDisconnect() {
    MockPulseHarness h;
    AudioRouter router(h.makeOps());
    router.start();
    router.onBtTargetChanged(std::nullopt, true);
    h.snap.defaultSinkName = kNullSinkName;
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().preferredSink.empty());

    // Now real sink appears.
    h.snap.defaultSinkName = "oss_output.dsp3";
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");

    // Connect BT, then disconnect via D-Bus while module-oss is still present (e.g. module-suspend-on-idle).
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(h.snap.modules.size() == 1U);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);

    h.opsLog.clear();
    router.onBtTargetChanged(std::nullopt);
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");
    TEST_CHECK(h.snap.modules.empty());

    // Verify set-default-sink occurred BEFORE unload-module!
    auto itSet = std::ranges::find(h.opsLog, std::string("set-default-sink:oss_output.dsp3"));
    auto itUnload = std::ranges::find_if(h.opsLog, [](const std::string& s) {
      return s.starts_with("unload-module:");
    });
    TEST_CHECK(itSet != h.opsLog.end());
    TEST_CHECK(itUnload != h.opsLog.end());
    TEST_CHECK(itSet < itUnload);
  }

  void testAsyncCallbacksUnderDeferredExecution() {
    MockPulseHarness h;
    h.asyncMode = true;
    h.snap.sinkInputs = {PulseStreamInfo{77U, "Firefox", 3U, true, "sink-input-by-application-name:Firefox"}};

    AudioRouter router(h.makeOps());
    router.start();
    router.onBtTargetChanged(std::nullopt, true);
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");

    // Connect BT with async callbacks firing strictly after onBtTargetChanged returns.
    router.onBtTargetChanged(makeA2dpTarget());
    TEST_CHECK(router.executingPlan());
    TEST_CHECK(!h.deferredCallbacks.empty());
    h.drainAsyncCallbacks();
    TEST_CHECK(!router.executingPlan());
    TEST_CHECK(!router.internalTransition());
    TEST_CHECK(router.state().btRouted);
    TEST_CHECK(h.snap.defaultSinkName == kBtSinkName);
    TEST_CHECK(h.tdb.size() == 1U && h.tdb[0].device.empty());

    // Simulate DSP shutdown asynchronously.
    h.simulateBtDspShutdown();
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.executingPlan());
    h.drainAsyncCallbacks();
    TEST_CHECK(!router.executingPlan());
    TEST_CHECK(!router.internalTransition());
    TEST_CHECK(!router.state().btRouted);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp3");
    TEST_CHECK(h.snap.defaultSinkName == "oss_output.dsp3");
    TEST_CHECK(h.snap.sinkInputs[0].targetIndex == 3U);

    // Subsequent SERVER | CHANGE after async restore must be observed normally (not ignored!).
    router.onBtTargetChanged(std::nullopt);
    h.snap.defaultSinkName = "oss_output.dsp4";
    router.onPulseSnapshot(h.snap);
    TEST_CHECK(router.state().preferredSink == "oss_output.dsp4");
  }

} // namespace

int main() {
  testRouteStatePersistence();
  testHelpersAndFallbackHierarchy();
  testDspShutdownEmergencyRestoreAndTdbScrubbing();
  testManualSwitchWhileConnected();
  testRebootLoginRecovery();
  testA2dpHfpTransitionAndDeviceReadiness();
  testDeviceWaitTimeoutAbortsCleanly();
  testLoadModuleFailureDoesNotLoop();
  testNeverSaveAutoNullAndSuspendedModuleDisconnect();
  testAsyncCallbacksUnderDeferredExecution();
  std::printf("test_audiod_router: all checks passed\n");
  return 0;
}

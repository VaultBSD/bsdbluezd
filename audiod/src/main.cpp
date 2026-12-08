/* SPDX-License-Identifier: BSD-3-Clause */
#include "audiod/audio_router.hpp"
#include "audiod/route_state.hpp"
#include "dbus_watcher.hpp"
#include "freebsd_sys.hpp"
#include "pulse_client.hpp"

#include <pulse/mainloop-signal.h>
#include <pulse/mainloop.h>

#include <csignal>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

  void onSignal(pa_mainloop_api* api, pa_signal_event* /*e*/, int /*sig*/, void* /*userdata*/) {
    if (api != nullptr) {
      api->quit(api, 0);
    }
  }

} // namespace

int main() {
  using namespace bsdbluez::audiod;

  pa_mainloop* ml = ::pa_mainloop_new();
  if (ml == nullptr) {
    std::fprintf(stderr, "bsdbluez-audiod: failed to create pa_mainloop\n");
    return 1;
  }
  pa_mainloop_api* api = ::pa_mainloop_get_api(ml);

  if (::pa_signal_init(api) != 0) {
    std::fprintf(stderr, "bsdbluez-audiod: failed to initialize signal handler\n");
    ::pa_mainloop_free(ml);
    return 1;
  }
  pa_signal_event* sigIntEv = ::pa_signal_new(SIGINT, onSignal, nullptr);
  pa_signal_event* sigTermEv = ::pa_signal_new(SIGTERM, onSignal, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  std::unique_ptr<AudioRouter> router;
  std::unique_ptr<PulseClient> pulse;
  std::unique_ptr<DbusWatcher> dbus;
  auto devWatcher = std::make_unique<DeviceReadinessWatcher>(api);

  dbus = std::make_unique<DbusWatcher>(
      api,
      DbusWatcher::Callbacks{
          .onBtTargetChanged =
              [&router](std::optional<BtAudioTarget> target, bool initialCompleted) {
                if (router != nullptr) {
                  router->onBtTargetChanged(std::move(target), initialCompleted);
                }
              },
          .onSessionBusDisconnected =
              [api]() {
                if (api != nullptr) {
                  api->quit(api, 0);
                }
              },
      }
  );

  const auto lockRes = dbus->acquireSessionLock();
  if (lockRes == DbusWatcher::LockResult::AlreadyOwned) {
    dbus->stop();
    ::pa_signal_free(sigIntEv);
    ::pa_signal_free(sigTermEv);
    ::pa_signal_done();
    ::pa_mainloop_free(ml);
    return 0;
  }
  if (lockRes == DbusWatcher::LockResult::Error) {
    std::fprintf(stderr, "bsdbluez-audiod: failed to acquire session D-Bus lock %s\n", kRouterBusName);
    dbus->stop();
    ::pa_signal_free(sigIntEv);
    ::pa_signal_free(sigTermEv);
    ::pa_signal_done();
    ::pa_mainloop_free(ml);
    return 1;
  }

  pulse = std::make_unique<PulseClient>(
      api,
      PulseClient::Callbacks{
          .onSnapshot =
              [&router](const PulseSnapshot& snap) {
                if (router != nullptr) {
                  router->onPulseSnapshot(snap);
                }
              },
          .onStreamRestore =
              [&router](std::vector<StreamRestoreEntry> entries) {
                if (router != nullptr) {
                  router->onStreamRestoreSnapshot(std::move(entries));
                }
              },
          .onDisconnected =
              [&router]() {
                if (router != nullptr) {
                  router->resetPulseState();
                }
              },
      }
  );

  const std::filesystem::path statePath = resolveDefaultRouteStatePath();

  RouterOps ops{
      .checkDeviceAccessible = defaultCheckDeviceAccessible,
      .watchDevicePath =
          [&devWatcher](const std::string& path, std::function<void()> onReady, std::function<void()> onTimeout) {
            devWatcher->start(path, std::move(onReady), std::move(onTimeout));
          },
      .unwatchDevicePath = [&devWatcher]() { devWatcher->stop(); },
      .getDefaultSoundUnit = freebsdGetDefaultSoundUnit,
      .setDefaultSoundUnit = freebsdSetDefaultSoundUnit,
      .loadRouteState = [statePath]() { return loadRouteState(statePath); },
      .saveRouteState = [statePath](const RouteState& st) { return saveRouteStateAtomic(statePath, st); },
      .setDefaultSink =
          [&pulse](const std::string& sinkName, std::function<void(bool)> done) {
            pulse->setDefaultSink(sinkName, std::move(done));
          },
      .setDefaultSource =
          [&pulse](const std::string& sourceName, std::function<void(bool)> done) {
            pulse->setDefaultSource(sourceName, std::move(done));
          },
      .moveSinkInput =
          [&pulse](std::uint32_t index, const std::string& sinkName, std::function<void(bool)> done) {
            pulse->moveSinkInput(index, sinkName, std::move(done));
          },
      .moveSourceOutput =
          [&pulse](std::uint32_t index, const std::string& sourceName, std::function<void(bool)> done) {
            pulse->moveSourceOutput(index, sourceName, std::move(done));
          },
      .loadModuleOss =
          [&pulse](const ModuleOssLoadParams& params, std::function<void(std::optional<std::uint32_t>)> done) {
            pulse->loadModuleOss(params, std::move(done));
          },
      .unloadModule =
          [&pulse](std::uint32_t index, std::function<void(bool)> done) {
            pulse->unloadModule(index, std::move(done));
          },
      .refreshSnapshot =
          [&pulse](std::function<void(PulseSnapshot)> done) { pulse->refreshSnapshot(std::move(done)); },
      .readStreamRestore =
          [&pulse](std::function<void(std::vector<StreamRestoreEntry>)> done) {
            pulse->readStreamRestore(std::move(done));
          },
      .clearStreamRestoreDevices =
          [&pulse](std::vector<std::string> entryNames, std::function<void(bool)> done) {
            pulse->clearStreamRestoreDevices(std::move(entryNames), std::move(done));
          },
  };

  router = std::make_unique<AudioRouter>(std::move(ops), statePath);
  router->start();

  if (!dbus->startSystemWatcher()) {
    std::fprintf(stderr, "bsdbluez-audiod: warning: system D-Bus unavailable at startup\n");
    router->onBtTargetChanged(std::nullopt, true);
  }
  pulse->start();

  int retVal = 0;
  (void)::pa_mainloop_run(ml, &retVal);

  devWatcher->stop();
  pulse->stop();
  dbus->stop();
  router.reset();

  ::pa_signal_free(sigIntEv);
  ::pa_signal_free(sigTermEv);
  ::pa_signal_done();
  ::pa_mainloop_free(ml);
  return retVal;
}

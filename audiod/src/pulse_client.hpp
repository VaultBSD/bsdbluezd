/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "audiod/audio_router.hpp"

#include <pulse/ext-stream-restore.h>
#include <pulse/mainloop-api.h>
#include <pulse/pulseaudio.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bsdbluez::audiod {

  class PulseClient {
  public:
    struct Callbacks {
      std::function<void(const PulseSnapshot&)> onSnapshot;
      std::function<void(std::vector<StreamRestoreEntry>)> onStreamRestore;
      std::function<void()> onDisconnected;
    };

    PulseClient(pa_mainloop_api* api, Callbacks callbacks) noexcept;
    ~PulseClient();

    PulseClient(const PulseClient&) = delete;
    PulseClient& operator=(const PulseClient&) = delete;

    void start();
    void stop();

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    void refreshSnapshot(std::function<void(PulseSnapshot)> done);
    void setDefaultSink(const std::string& sinkName, std::function<void(bool)> done);
    void setDefaultSource(const std::string& sourceName, std::function<void(bool)> done);
    void moveSinkInput(std::uint32_t index, const std::string& sinkName, std::function<void(bool)> done);
    void moveSourceOutput(std::uint32_t index, const std::string& sourceName, std::function<void(bool)> done);
    void loadModuleOss(const ModuleOssLoadParams& params, std::function<void(std::optional<std::uint32_t>)> done);
    void unloadModule(std::uint32_t index, std::function<void(bool)> done);
    void readStreamRestore(std::function<void(std::vector<StreamRestoreEntry>)> done);
    void clearStreamRestoreDevices(std::vector<std::string> entryNames, std::function<void(bool)> done);

  private:
    struct PendingReq {
      virtual ~PendingReq() = default;
    };

    struct FullStreamRestoreRecord {
      std::string name;
      std::string device;
      pa_channel_map channelMap{};
      pa_cvolume volume{};
      int mute = 0;
    };

    template <typename T>
    T* addPendingReq(std::unique_ptr<T> req) {
      T* raw = req.get();
      m_pendingReqs.emplace(raw, std::move(req));
      return raw;
    }

    template <typename T>
    std::unique_ptr<T> takePendingReq(void* raw) noexcept {
      const auto it = m_pendingReqs.find(raw);
      if (it == m_pendingReqs.end()) {
        return nullptr;
      }
      auto base = std::move(it->second);
      m_pendingReqs.erase(it);
      return std::unique_ptr<T>(static_cast<T*>(base.release()));
    }

    void connectContext();
    void teardownContext(bool scheduleReconnect);
    void scheduleTeardownAndReconnect();
    void scheduleReconnectTimer();
    void cancelTimersAndDefers() noexcept;
    void scheduleSubscribeRefresh();

    static void onContextState(pa_context* ctx, void* userdata);
    static void onSubscribeEvent(pa_context* ctx, pa_subscription_event_type_t t, std::uint32_t idx, void* userdata);
    static void onSubscribeRefreshDefer(pa_mainloop_api* api, pa_defer_event* ev, void* userdata);
    static void onTeardownDefer(pa_mainloop_api* api, pa_defer_event* ev, void* userdata);
    static void onReconnectTimer(pa_mainloop_api* api, pa_time_event* ev, const struct timeval* tv, void* userdata);
    static void onExtStreamRestoreSubscribe(pa_context* ctx, void* userdata);

    void handleContextReady();
    void readStreamRestoreFull(std::function<void(std::vector<FullStreamRestoreRecord>)> done);

    pa_mainloop_api* m_api = nullptr;
    Callbacks m_callbacks;
    pa_context* m_ctx = nullptr;
    bool m_ready = false;
    bool m_stopping = false;
    bool m_refreshQueued = false;
    bool m_snapshotInFlight = false;
    bool m_snapshotDirty = false;
    bool m_streamRestoreAvailable = false;

    std::uint32_t m_reconnectBackoffMs = 250U;
    pa_time_event* m_reconnectTimer = nullptr;
    pa_defer_event* m_refreshDefer = nullptr;
    pa_defer_event* m_teardownDefer = nullptr;

    std::unordered_map<void*, std::unique_ptr<PendingReq>> m_pendingReqs;
  };

} // namespace bsdbluez::audiod

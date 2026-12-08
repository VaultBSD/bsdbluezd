/* SPDX-License-Identifier: BSD-3-Clause */
#include "pulse_client.hpp"

#include <pulse/timeval.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bsdbluez::audiod {

  namespace {

    constexpr std::uint32_t kMinReconnectMs = 250U;
    constexpr std::uint32_t kMaxReconnectMs = 5000U;

    [[nodiscard]] std::string safeStr(const char* p) { return (p != nullptr) ? std::string(p) : std::string(); }

    [[nodiscard]] std::string proplistGetStr(pa_proplist* pl, const char* key) {
      if (pl == nullptr) {
        return {};
      }
      const char* v = ::pa_proplist_gets(pl, key);
      return (v != nullptr) ? std::string(v) : std::string();
    }

    void unrefOp(pa_operation* op) noexcept {
      if (op != nullptr) {
        ::pa_operation_unref(op);
      }
    }

  } // namespace

  PulseClient::PulseClient(pa_mainloop_api* api, Callbacks callbacks) noexcept
      : m_api(api), m_callbacks(std::move(callbacks)) {}

  PulseClient::~PulseClient() { stop(); }

  void PulseClient::start() {
    m_stopping = false;
    connectContext();
  }

  void PulseClient::stop() {
    m_stopping = true;
    teardownContext(false);
    cancelTimersAndDefers();
  }

  void PulseClient::cancelTimersAndDefers() noexcept {
    if (m_api == nullptr) {
      return;
    }
    if (m_reconnectTimer != nullptr) {
      m_api->time_free(m_reconnectTimer);
      m_reconnectTimer = nullptr;
    }
    if (m_refreshDefer != nullptr) {
      m_api->defer_free(m_refreshDefer);
      m_refreshDefer = nullptr;
    }
    if (m_teardownDefer != nullptr) {
      m_api->defer_free(m_teardownDefer);
      m_teardownDefer = nullptr;
    }
    m_refreshQueued = false;
  }

  void PulseClient::connectContext() {
    if (m_stopping || m_api == nullptr || m_ctx != nullptr) {
      return;
    }
    pa_proplist* pl = ::pa_proplist_new();
    if (pl != nullptr) {
      (void)::pa_proplist_sets(pl, PA_PROP_APPLICATION_NAME, "bsdbluez-audiod");
      (void)::pa_proplist_sets(pl, PA_PROP_APPLICATION_ID, kRouterBusName);
    }
    m_ctx = ::pa_context_new_with_proplist(m_api, "bsdbluez-audiod", pl);
    if (pl != nullptr) {
      ::pa_proplist_free(pl);
    }
    if (m_ctx == nullptr) {
      scheduleReconnectTimer();
      return;
    }
    ::pa_context_set_state_callback(m_ctx, onContextState, this);
    ::pa_context_set_subscribe_callback(m_ctx, onSubscribeEvent, this);
    if (::pa_context_connect(m_ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
      teardownContext(true);
    }
  }

  void PulseClient::teardownContext(bool scheduleReconnect) {
    const bool wasReady = m_ready;
    m_ready = false;
    m_snapshotInFlight = false;
    m_snapshotDirty = false;
    m_streamRestoreAvailable = false;
    m_pendingReqs.clear();

    if (m_ctx != nullptr) {
      ::pa_context_set_state_callback(m_ctx, nullptr, nullptr);
      ::pa_context_set_subscribe_callback(m_ctx, nullptr, nullptr);
      ::pa_ext_stream_restore_set_subscribe_cb(m_ctx, nullptr, nullptr);
      ::pa_context_disconnect(m_ctx);
      ::pa_context_unref(m_ctx);
      m_ctx = nullptr;
    }
    if (wasReady && m_callbacks.onDisconnected) {
      m_callbacks.onDisconnected();
    }
    if (scheduleReconnect && !m_stopping) {
      scheduleReconnectTimer();
    }
  }

  void PulseClient::scheduleTeardownAndReconnect() {
    if (m_stopping || m_api == nullptr) {
      return;
    }
    if (m_teardownDefer == nullptr) {
      m_teardownDefer = m_api->defer_new(m_api, onTeardownDefer, this);
    } else {
      m_api->defer_enable(m_teardownDefer, 1);
    }
  }

  void PulseClient::onTeardownDefer(pa_mainloop_api* api, pa_defer_event* ev, void* userdata) {
    if (api != nullptr && ev != nullptr) {
      api->defer_enable(ev, 0);
    }
    auto* self = static_cast<PulseClient*>(userdata);
    if (self != nullptr && !self->m_stopping) {
      self->teardownContext(true);
    }
  }

  void PulseClient::scheduleReconnectTimer() {
    if (m_stopping || m_api == nullptr) {
      return;
    }
    struct timeval tv{};
    (void)::pa_gettimeofday(&tv);
    (void)::pa_timeval_add(&tv, static_cast<pa_usec_t>(m_reconnectBackoffMs) * 1000ULL);
    if (m_reconnectTimer == nullptr) {
      m_reconnectTimer = m_api->time_new(m_api, &tv, onReconnectTimer, this);
    } else {
      m_api->time_restart(m_reconnectTimer, &tv);
    }
    m_reconnectBackoffMs = std::min(m_reconnectBackoffMs * 2U, kMaxReconnectMs);
  }

  void PulseClient::onReconnectTimer(
      pa_mainloop_api* api, pa_time_event* ev, const struct timeval* /*tv*/, void* userdata
  ) {
    auto* self = static_cast<PulseClient*>(userdata);
    if (self == nullptr) {
      return;
    }
    if (api != nullptr && ev != nullptr) {
      api->time_free(ev);
      self->m_reconnectTimer = nullptr;
    }
    self->connectContext();
  }

  void PulseClient::onContextState(pa_context* ctx, void* userdata) {
    auto* self = static_cast<PulseClient*>(userdata);
    if (self == nullptr || ctx != self->m_ctx) {
      return;
    }
    const pa_context_state_t st = ::pa_context_get_state(ctx);
    switch (st) {
    case PA_CONTEXT_READY:
      self->handleContextReady();
      break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
      self->scheduleTeardownAndReconnect();
      break;
    default:
      break;
    }
  }

  void PulseClient::handleContextReady() {
    m_ready = true;
    m_reconnectBackoffMs = kMinReconnectMs;
    if (m_api != nullptr && m_reconnectTimer != nullptr) {
      m_api->time_free(m_reconnectTimer);
      m_reconnectTimer = nullptr;
    }

    const auto mask = static_cast<pa_subscription_mask_t>(
        PA_SUBSCRIPTION_MASK_SERVER | PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE
        | PA_SUBSCRIPTION_MASK_MODULE | PA_SUBSCRIPTION_MASK_SINK_INPUT | PA_SUBSCRIPTION_MASK_SOURCE_OUTPUT
    );
    unrefOp(::pa_context_subscribe(m_ctx, mask, nullptr, nullptr));

    struct TestReq : PendingReq {
      PulseClient* client = nullptr;
      explicit TestReq(PulseClient* c) : client(c) {}
    };
    auto* treq = addPendingReq(std::make_unique<TestReq>(this));
    unrefOp(::pa_ext_stream_restore_test(
        m_ctx,
        [](pa_context* c, std::uint32_t version, void* ud) {
          auto* r = static_cast<TestReq*>(ud);
          PulseClient* client = r->client;
          auto owned = client->takePendingReq<TestReq>(ud);
          if (!owned || !client->m_ready || c != client->m_ctx) {
            return;
          }
          client->m_streamRestoreAvailable = (version > 0U);
          if (client->m_streamRestoreAvailable) {
            ::pa_ext_stream_restore_set_subscribe_cb(c, onExtStreamRestoreSubscribe, client);
            unrefOp(::pa_ext_stream_restore_subscribe(c, 1, nullptr, nullptr));
            client->readStreamRestore([client](std::vector<StreamRestoreEntry> entries) {
              if (client->m_callbacks.onStreamRestore) {
                client->m_callbacks.onStreamRestore(std::move(entries));
              }
            });
          }
        },
        treq
    ));

    scheduleSubscribeRefresh();
  }

  void PulseClient::onExtStreamRestoreSubscribe(pa_context* /*ctx*/, void* userdata) {
    auto* self = static_cast<PulseClient*>(userdata);
    if (self == nullptr || !self->m_ready) {
      return;
    }
    self->readStreamRestore([self](std::vector<StreamRestoreEntry> entries) {
      if (self->m_callbacks.onStreamRestore) {
        self->m_callbacks.onStreamRestore(std::move(entries));
      }
    });
  }

  void PulseClient::onSubscribeEvent(
      pa_context* /*ctx*/, pa_subscription_event_type_t /*t*/, std::uint32_t /*idx*/, void* userdata
  ) {
    auto* self = static_cast<PulseClient*>(userdata);
    if (self != nullptr && self->m_ready) {
      self->scheduleSubscribeRefresh();
    }
  }

  void PulseClient::scheduleSubscribeRefresh() {
    if (m_stopping || !m_ready || m_api == nullptr) {
      return;
    }
    if (m_snapshotInFlight) {
      m_snapshotDirty = true;
      return;
    }
    if (m_refreshQueued) {
      return;
    }
    m_refreshQueued = true;
    if (m_refreshDefer == nullptr) {
      m_refreshDefer = m_api->defer_new(m_api, onSubscribeRefreshDefer, this);
    } else {
      m_api->defer_enable(m_refreshDefer, 1);
    }
  }

  void PulseClient::onSubscribeRefreshDefer(pa_mainloop_api* api, pa_defer_event* ev, void* userdata) {
    if (api != nullptr && ev != nullptr) {
      api->defer_enable(ev, 0);
    }
    auto* self = static_cast<PulseClient*>(userdata);
    if (self == nullptr || self->m_stopping || !self->m_ready) {
      return;
    }
    self->m_refreshQueued = false;
    if (self->m_snapshotInFlight) {
      self->m_snapshotDirty = true;
      return;
    }
    self->m_snapshotInFlight = true;
    self->m_snapshotDirty = false;
    self->refreshSnapshot([self](PulseSnapshot snap) {
      self->m_snapshotInFlight = false;
      if (self->m_callbacks.onSnapshot && snap.available) {
        self->m_callbacks.onSnapshot(snap);
      }
      if (self->m_snapshotDirty && self->m_ready && !self->m_stopping) {
        self->scheduleSubscribeRefresh();
      }
    });
  }

  void PulseClient::refreshSnapshot(std::function<void(PulseSnapshot)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(PulseSnapshot{});
      }
      return;
    }

    struct SnapBundle : PendingReq {
      PulseClient* client = nullptr;
      PulseSnapshot snap;
      int remaining = 6;
      std::function<void(PulseSnapshot)> done;
      SnapBundle(PulseClient* c, std::function<void(PulseSnapshot)> cb) : client(c), done(std::move(cb)) {
        snap.available = true;
      }
    };

    auto* bundle = addPendingReq(std::make_unique<SnapBundle>(this, std::move(done)));
    auto onServer = [](pa_context* /*c*/, const pa_server_info* i, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (i != nullptr) {
        b->snap.defaultSinkName = safeStr(i->default_sink_name);
        b->snap.defaultSourceName = safeStr(i->default_source_name);
      } else {
        b->snap.available = false;
      }
      if (--b->remaining == 0) {
        auto owned = b->client->takePendingReq<SnapBundle>(b);
        if (owned && owned->done) {
          owned->done(std::move(owned->snap));
        }
      }
    };

    auto onSink = [](pa_context* /*c*/, const pa_sink_info* i, int eol, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (eol != 0) {
        if (eol < 0) {
          b->snap.available = false;
        }
        if (--b->remaining == 0) {
          auto owned = b->client->takePendingReq<SnapBundle>(b);
          if (owned && owned->done) {
            owned->done(std::move(owned->snap));
          }
        }
        return;
      }
      if (i != nullptr) {
        PulseSinkInfo info;
        info.index = i->index;
        info.name = safeStr(i->name);
        info.description = safeStr(i->description);
        info.proplistDeviceDescription = proplistGetStr(i->proplist, PA_PROP_DEVICE_DESCRIPTION);
        info.proplistProductName = proplistGetStr(i->proplist, PA_PROP_DEVICE_PRODUCT_NAME);
        info.proplistCardName = proplistGetStr(i->proplist, "alsa.card_name");
        info.ownerModule = i->owner_module;
        b->snap.sinks.push_back(std::move(info));
      }
    };

    auto onSource = [](pa_context* /*c*/, const pa_source_info* i, int eol, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (eol != 0) {
        if (eol < 0) {
          b->snap.available = false;
        }
        if (--b->remaining == 0) {
          auto owned = b->client->takePendingReq<SnapBundle>(b);
          if (owned && owned->done) {
            owned->done(std::move(owned->snap));
          }
        }
        return;
      }
      if (i != nullptr) {
        PulseSourceInfo info;
        info.index = i->index;
        info.name = safeStr(i->name);
        info.description = safeStr(i->description);
        const std::string devClass = proplistGetStr(i->proplist, PA_PROP_DEVICE_CLASS);
        info.isMonitor = (i->monitor_of_sink != PA_INVALID_INDEX) || (devClass == "monitor")
            || info.name.ends_with(".monitor");
        info.ownerModule = i->owner_module;
        b->snap.sources.push_back(std::move(info));
      }
    };

    auto onModule = [](pa_context* /*c*/, const pa_module_info* i, int eol, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (eol != 0) {
        if (eol < 0) {
          b->snap.available = false;
        }
        if (--b->remaining == 0) {
          auto owned = b->client->takePendingReq<SnapBundle>(b);
          if (owned && owned->done) {
            owned->done(std::move(owned->snap));
          }
        }
        return;
      }
      if (i != nullptr) {
        PulseModuleInfo mod;
        mod.index = i->index;
        mod.name = safeStr(i->name);
        mod.argument = safeStr(i->argument);
        if (mod.name == "module-oss") {
          mod.parsedOssArgs = parseOssModuleArgs(mod.argument);
        }
        b->snap.modules.push_back(std::move(mod));
      }
    };

    auto onSinkInput = [](pa_context* /*c*/, const pa_sink_input_info* i, int eol, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (eol != 0) {
        if (eol < 0) {
          b->snap.available = false;
        }
        if (--b->remaining == 0) {
          auto owned = b->client->takePendingReq<SnapBundle>(b);
          if (owned && owned->done) {
            owned->done(std::move(owned->snap));
          }
        }
        return;
      }
      if (i != nullptr) {
        PulseStreamInfo stream;
        stream.index = i->index;
        stream.name = safeStr(i->name);
        if (i->sink != PA_INVALID_INDEX) {
          stream.targetIndex = i->sink;
          stream.hasTargetIndex = true;
        }
        stream.streamRestoreId = proplistGetStr(i->proplist, "module-stream-restore.id");
        b->snap.sinkInputs.push_back(std::move(stream));
      }
    };

    auto onSourceOutput = [](pa_context* /*c*/, const pa_source_output_info* i, int eol, void* ud) {
      auto* b = static_cast<SnapBundle*>(ud);
      if (eol != 0) {
        if (eol < 0) {
          b->snap.available = false;
        }
        if (--b->remaining == 0) {
          auto owned = b->client->takePendingReq<SnapBundle>(b);
          if (owned && owned->done) {
            owned->done(std::move(owned->snap));
          }
        }
        return;
      }
      if (i != nullptr) {
        PulseStreamInfo stream;
        stream.index = i->index;
        stream.name = safeStr(i->name);
        if (i->source != PA_INVALID_INDEX) {
          stream.targetIndex = i->source;
          stream.hasTargetIndex = true;
        }
        stream.streamRestoreId = proplistGetStr(i->proplist, "module-stream-restore.id");
        b->snap.sourceOutputs.push_back(std::move(stream));
      }
    };

    unrefOp(::pa_context_get_server_info(m_ctx, onServer, bundle));
    unrefOp(::pa_context_get_sink_info_list(m_ctx, onSink, bundle));
    unrefOp(::pa_context_get_source_info_list(m_ctx, onSource, bundle));
    unrefOp(::pa_context_get_module_info_list(m_ctx, onModule, bundle));
    unrefOp(::pa_context_get_sink_input_info_list(m_ctx, onSinkInput, bundle));
    unrefOp(::pa_context_get_source_output_info_list(m_ctx, onSourceOutput, bundle));
  }

  void PulseClient::setDefaultSink(const std::string& sinkName, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(false);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(bool)> done;
      Req(PulseClient* c, std::function<void(bool)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_set_default_sink(
        m_ctx, sinkName.c_str(),
        [](pa_context* /*c*/, int success, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            owned->done(success != 0);
          }
        },
        req
    ));
  }

  void PulseClient::setDefaultSource(const std::string& sourceName, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(false);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(bool)> done;
      Req(PulseClient* c, std::function<void(bool)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_set_default_source(
        m_ctx, sourceName.c_str(),
        [](pa_context* /*c*/, int success, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            owned->done(success != 0);
          }
        },
        req
    ));
  }

  void PulseClient::moveSinkInput(std::uint32_t index, const std::string& sinkName, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(false);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(bool)> done;
      Req(PulseClient* c, std::function<void(bool)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_move_sink_input_by_name(
        m_ctx, index, sinkName.c_str(),
        [](pa_context* /*c*/, int success, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            owned->done(success != 0);
          }
        },
        req
    ));
  }

  void
  PulseClient::moveSourceOutput(std::uint32_t index, const std::string& sourceName, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(false);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(bool)> done;
      Req(PulseClient* c, std::function<void(bool)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_move_source_output_by_name(
        m_ctx, index, sourceName.c_str(),
        [](pa_context* /*c*/, int success, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            owned->done(success != 0);
          }
        },
        req
    ));
  }

  void PulseClient::loadModuleOss(
      const ModuleOssLoadParams& params, std::function<void(std::optional<std::uint32_t>)> done
  ) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(std::nullopt);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(std::optional<std::uint32_t>)> done;
      Req(PulseClient* c, std::function<void(std::optional<std::uint32_t>)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_load_module(
        m_ctx, "module-oss", params.argumentString.c_str(),
        [](pa_context* /*c*/, std::uint32_t idx, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            if (idx == PA_INVALID_INDEX) {
              owned->done(std::nullopt);
            } else {
              owned->done(idx);
            }
          }
        },
        req
    ));
  }

  void PulseClient::unloadModule(std::uint32_t index, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr) {
      if (done) {
        done(false);
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::function<void(bool)> done;
      Req(PulseClient* c, std::function<void(bool)> cb) : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_context_unload_module(
        m_ctx, index,
        [](pa_context* /*c*/, int success, void* ud) {
          auto* r = static_cast<Req*>(ud);
          auto owned = r->client->takePendingReq<Req>(ud);
          if (owned && owned->done) {
            owned->done(success != 0);
          }
        },
        req
    ));
  }

  void PulseClient::readStreamRestoreFull(std::function<void(std::vector<FullStreamRestoreRecord>)> done) {
    if (!m_ready || m_ctx == nullptr || !m_streamRestoreAvailable) {
      if (done) {
        done({});
      }
      return;
    }
    struct Req : PendingReq {
      PulseClient* client = nullptr;
      std::vector<FullStreamRestoreRecord> records;
      std::function<void(std::vector<FullStreamRestoreRecord>)> done;
      Req(PulseClient* c, std::function<void(std::vector<FullStreamRestoreRecord>)> cb)
          : client(c), done(std::move(cb)) {}
    };
    auto* req = addPendingReq(std::make_unique<Req>(this, std::move(done)));
    unrefOp(::pa_ext_stream_restore_read(
        m_ctx,
        [](pa_context* /*c*/, const pa_ext_stream_restore_info* info, int eol, void* ud) {
          auto* r = static_cast<Req*>(ud);
          if (eol != 0) {
            auto owned = r->client->takePendingReq<Req>(ud);
            if (owned && owned->done) {
              owned->done(std::move(owned->records));
            }
            return;
          }
          if (info != nullptr && info->name != nullptr) {
            FullStreamRestoreRecord rec;
            rec.name = info->name;
            rec.device = safeStr(info->device);
            rec.channelMap = info->channel_map;
            rec.volume = info->volume;
            rec.mute = info->mute;
            r->records.push_back(std::move(rec));
          }
        },
        req
    ));
  }

  void PulseClient::readStreamRestore(std::function<void(std::vector<StreamRestoreEntry>)> done) {
    readStreamRestoreFull([done = std::move(done)](std::vector<FullStreamRestoreRecord> records) {
      std::vector<StreamRestoreEntry> entries;
      entries.reserve(records.size());
      for (const auto& rec : records) {
        StreamRestoreEntry e;
        e.name = rec.name;
        e.device = rec.device;
        e.mute = rec.mute;
        e.hasVolume = (::pa_cvolume_valid(&rec.volume) != 0);
        e.channels = rec.channelMap.channels;
        entries.push_back(std::move(e));
      }
      if (done) {
        done(std::move(entries));
      }
    });
  }

  void PulseClient::clearStreamRestoreDevices(std::vector<std::string> entryNames, std::function<void(bool)> done) {
    if (!m_ready || m_ctx == nullptr || !m_streamRestoreAvailable || entryNames.empty()) {
      if (done) {
        done(true);
      }
      return;
    }
    std::unordered_set<std::string> targetSet(entryNames.begin(), entryNames.end());
    readStreamRestoreFull([this, targetSet = std::move(targetSet), done = std::move(done)](
                              std::vector<FullStreamRestoreRecord> records
                          ) mutable {
      if (!m_ready || m_ctx == nullptr) {
        if (done) {
          done(false);
        }
        return;
      }
      std::vector<FullStreamRestoreRecord> matched;
      std::vector<pa_ext_stream_restore_info> payload;
      for (auto& rec : records) {
        if (!rec.device.empty() && targetSet.contains(rec.name)) {
          matched.push_back(std::move(rec));
        }
      }
      if (matched.empty()) {
        if (done) {
          done(true);
        }
        return;
      }
      payload.reserve(matched.size());
      for (const auto& rec : matched) {
        pa_ext_stream_restore_info item{};
        item.name = rec.name.c_str();
        item.channel_map = rec.channelMap;
        item.volume = rec.volume;
        item.device = nullptr; // Clear device pin while preserving volume, mute, channel_map.
        item.mute = rec.mute;
        payload.push_back(item);
      }
      struct WriteReq : PendingReq {
        PulseClient* client = nullptr;
        std::vector<FullStreamRestoreRecord> keepAlive;
        std::function<void(bool)> done;
        WriteReq(PulseClient* c, std::vector<FullStreamRestoreRecord> k, std::function<void(bool)> cb)
            : client(c), keepAlive(std::move(k)), done(std::move(cb)) {}
      };
      auto* req = addPendingReq(std::make_unique<WriteReq>(this, std::move(matched), std::move(done)));
      unrefOp(::pa_ext_stream_restore_write(
          m_ctx, PA_UPDATE_REPLACE, payload.data(), static_cast<unsigned>(payload.size()), 0,
          [](pa_context* /*c*/, int success, void* ud) {
            auto* r = static_cast<WriteReq*>(ud);
            auto owned = r->client->takePendingReq<WriteReq>(ud);
            if (owned && owned->done) {
              owned->done(success != 0);
            }
          },
          req
      ));
    });
  }

} // namespace bsdbluez::audiod

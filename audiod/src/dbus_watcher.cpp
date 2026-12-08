/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus_watcher.hpp"

#include <pulse/timeval.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluez::audiod {

  namespace {

    constexpr const char* kBluezService = "org.bluez";
    constexpr const char* kObjectManagerIface = "org.freedesktop.DBus.ObjectManager";
    constexpr const char* kPropertiesIface = "org.freedesktop.DBus.Properties";
    constexpr const char* kDeviceIface = "org.bluez.Device1";
    constexpr const char* kAudioIface = "org.vaultbsd.bsdbluezd.Audio1";

    constexpr const char* kMatchNameOwner =
        "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
        "member='NameOwnerChanged',arg0='org.bluez'";
    constexpr const char* kMatchInterfacesAdded =
        "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'";
    constexpr const char* kMatchInterfacesRemoved =
        "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesRemoved'";
    constexpr const char* kMatchPropertiesChanged =
        "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'";

    struct DbusErr {
      DBusError err{};
      DbusErr() noexcept { ::dbus_error_init(&err); }
      ~DbusErr() { ::dbus_error_free(&err); }
      DbusErr(const DbusErr&) = delete;
      DbusErr& operator=(const DbusErr&) = delete;
    };

    [[nodiscard]] pa_io_event_flags_t dbusFlagsToPa(unsigned int flags) noexcept {
      unsigned int out = PA_IO_EVENT_NULL;
      if ((flags & DBUS_WATCH_READABLE) != 0U) {
        out |= PA_IO_EVENT_INPUT;
      }
      if ((flags & DBUS_WATCH_WRITABLE) != 0U) {
        out |= PA_IO_EVENT_OUTPUT;
      }
      return static_cast<pa_io_event_flags_t>(out);
    }

    [[nodiscard]] unsigned int paFlagsToDbus(pa_io_event_flags_t events) noexcept {
      unsigned int out = 0U;
      if ((events & PA_IO_EVENT_INPUT) != 0) {
        out |= DBUS_WATCH_READABLE;
      }
      if ((events & PA_IO_EVENT_OUTPUT) != 0) {
        out |= DBUS_WATCH_WRITABLE;
      }
      if ((events & PA_IO_EVENT_HANGUP) != 0) {
        out |= DBUS_WATCH_HANGUP;
      }
      if ((events & PA_IO_EVENT_ERROR) != 0) {
        out |= DBUS_WATCH_ERROR;
      }
      return out;
    }

    [[nodiscard]] std::optional<bool> readVariantBool(DBusMessageIter* varIt) noexcept {
      if (varIt == nullptr || ::dbus_message_iter_get_arg_type(varIt) != DBUS_TYPE_VARIANT) {
        return std::nullopt;
      }
      DBusMessageIter inner{};
      ::dbus_message_iter_recurse(varIt, &inner);
      if (::dbus_message_iter_get_arg_type(&inner) != DBUS_TYPE_BOOLEAN) {
        return std::nullopt;
      }
      dbus_bool_t bv = FALSE;
      ::dbus_message_iter_get_basic(&inner, &bv);
      return bv != FALSE;
    }

    [[nodiscard]] std::optional<std::string> readVariantString(DBusMessageIter* varIt) {
      if (varIt == nullptr || ::dbus_message_iter_get_arg_type(varIt) != DBUS_TYPE_VARIANT) {
        return std::nullopt;
      }
      DBusMessageIter inner{};
      ::dbus_message_iter_recurse(varIt, &inner);
      if (::dbus_message_iter_get_arg_type(&inner) != DBUS_TYPE_STRING) {
        return std::nullopt;
      }
      const char* s = nullptr;
      ::dbus_message_iter_get_basic(&inner, &s);
      return std::string(s != nullptr ? s : "");
    }

    [[nodiscard]] std::optional<std::uint32_t> readVariantUint32(DBusMessageIter* varIt) noexcept {
      if (varIt == nullptr || ::dbus_message_iter_get_arg_type(varIt) != DBUS_TYPE_VARIANT) {
        return std::nullopt;
      }
      DBusMessageIter inner{};
      ::dbus_message_iter_recurse(varIt, &inner);
      switch (::dbus_message_iter_get_arg_type(&inner)) {
      case DBUS_TYPE_BYTE: {
        std::uint8_t v = 0U;
        ::dbus_message_iter_get_basic(&inner, &v);
        return static_cast<std::uint32_t>(v);
      }
      case DBUS_TYPE_UINT16: {
        dbus_uint16_t v = 0U;
        ::dbus_message_iter_get_basic(&inner, &v);
        return static_cast<std::uint32_t>(v);
      }
      case DBUS_TYPE_UINT32: {
        dbus_uint32_t v = 0U;
        ::dbus_message_iter_get_basic(&inner, &v);
        return static_cast<std::uint32_t>(v);
      }
      case DBUS_TYPE_INT32: {
        dbus_int32_t v = 0;
        ::dbus_message_iter_get_basic(&inner, &v);
        return (v >= 0) ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(v)) : std::nullopt;
      }
      default:
        return std::nullopt;
      }
    }

  } // namespace

  DbusLoopBridge::DbusLoopBridge(pa_mainloop_api* api, DBusConnection* conn, bool isPrivate) noexcept
      : m_api(api), m_conn(conn), m_isPrivate(isPrivate) {}

  DbusLoopBridge::~DbusLoopBridge() { detach(); }

  void DbusLoopBridge::attach() {
    if (m_attached || m_api == nullptr || m_conn == nullptr) {
      return;
    }
    m_dispatchDefer = m_api->defer_new(m_api, onDispatchDefer, this);
    if (m_dispatchDefer != nullptr) {
      m_api->defer_enable(m_dispatchDefer, 0);
    }
    ::dbus_connection_set_dispatch_status_function(m_conn, onDispatchStatus, this, nullptr);
    (void)::dbus_connection_set_watch_functions(m_conn, addWatch, removeWatch, toggledWatch, this, nullptr);
    (void)::dbus_connection_set_timeout_functions(m_conn, addTimeout, removeTimeout, toggledTimeout, this, nullptr);
    m_attached = true;
    scheduleDispatch();
  }

  void DbusLoopBridge::detach() noexcept {
    if (m_conn != nullptr) {
      if (m_attached) {
        ::dbus_connection_set_dispatch_status_function(m_conn, nullptr, nullptr, nullptr);
        (void)::dbus_connection_set_watch_functions(m_conn, nullptr, nullptr, nullptr, nullptr, nullptr);
        (void)::dbus_connection_set_timeout_functions(m_conn, nullptr, nullptr, nullptr, nullptr, nullptr);
        m_attached = false;
      }
      if (m_isPrivate) {
        ::dbus_connection_close(m_conn);
      }
      ::dbus_connection_unref(m_conn);
      m_conn = nullptr;
    }
    if (m_api != nullptr && m_dispatchDefer != nullptr) {
      m_api->defer_free(m_dispatchDefer);
      m_dispatchDefer = nullptr;
    }
  }

  void DbusLoopBridge::scheduleDispatch() noexcept {
    if (m_api == nullptr || m_conn == nullptr || m_dispatchDefer == nullptr) {
      return;
    }
    if (::dbus_connection_get_dispatch_status(m_conn) == DBUS_DISPATCH_DATA_REMAINS) {
      m_api->defer_enable(m_dispatchDefer, 1);
    }
  }

  dbus_bool_t DbusLoopBridge::addWatch(DBusWatch* watch, void* data) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    if (self == nullptr || watch == nullptr) {
      return FALSE;
    }
    auto* ctx = new WatchCtx{self, watch, nullptr};
    ::dbus_watch_set_data(
        watch, ctx, [](void* ptr) {
          auto* c = static_cast<WatchCtx*>(ptr);
          if (c->bridge != nullptr && c->bridge->m_api != nullptr && c->io != nullptr) {
            c->bridge->m_api->io_free(c->io);
            c->io = nullptr;
          }
          delete c;
        }
    );
    self->updateWatchIo(ctx);
    return TRUE;
  }

  void DbusLoopBridge::removeWatch(DBusWatch* watch, void* /*data*/) {
    if (watch != nullptr) {
      ::dbus_watch_set_data(watch, nullptr, nullptr);
    }
  }

  void DbusLoopBridge::toggledWatch(DBusWatch* watch, void* data) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    auto* ctx = (watch != nullptr) ? static_cast<WatchCtx*>(::dbus_watch_get_data(watch)) : nullptr;
    if (self != nullptr && ctx != nullptr) {
      self->updateWatchIo(ctx);
    }
  }

  void DbusLoopBridge::updateWatchIo(WatchCtx* ctx) {
    if (m_api == nullptr || ctx == nullptr || ctx->watch == nullptr) {
      return;
    }
    if (::dbus_watch_get_enabled(ctx->watch) == 0) {
      if (ctx->io != nullptr) {
        m_api->io_free(ctx->io);
        ctx->io = nullptr;
      }
      return;
    }
    const int fd = ::dbus_watch_get_unix_fd(ctx->watch);
    const pa_io_event_flags_t flags = dbusFlagsToPa(::dbus_watch_get_flags(ctx->watch));
    if (ctx->io == nullptr) {
      ctx->io = m_api->io_new(m_api, fd, flags, onWatchIo, ctx);
    } else {
      m_api->io_enable(ctx->io, flags);
    }
  }

  void DbusLoopBridge::onWatchIo(
      pa_mainloop_api* /*api*/, pa_io_event* /*ev*/, int /*fd*/, pa_io_event_flags_t events, void* data
  ) {
    auto* ctx = static_cast<WatchCtx*>(data);
    if (ctx == nullptr || ctx->watch == nullptr || ctx->bridge == nullptr) {
      return;
    }
    DbusLoopBridge* bridge = ctx->bridge;
    (void)::dbus_watch_handle(ctx->watch, paFlagsToDbus(events));
    bridge->scheduleDispatch();
  }

  dbus_bool_t DbusLoopBridge::addTimeout(DBusTimeout* timeout, void* data) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    if (self == nullptr || timeout == nullptr) {
      return FALSE;
    }
    auto* ctx = new TimeoutCtx{self, timeout, nullptr};
    ::dbus_timeout_set_data(
        timeout, ctx, [](void* ptr) {
          auto* c = static_cast<TimeoutCtx*>(ptr);
          if (c->bridge != nullptr && c->bridge->m_api != nullptr && c->timer != nullptr) {
            c->bridge->m_api->time_free(c->timer);
            c->timer = nullptr;
          }
          delete c;
        }
    );
    self->armTimeoutTimer(ctx);
    return TRUE;
  }

  void DbusLoopBridge::removeTimeout(DBusTimeout* timeout, void* /*data*/) {
    if (timeout != nullptr) {
      ::dbus_timeout_set_data(timeout, nullptr, nullptr);
    }
  }

  void DbusLoopBridge::toggledTimeout(DBusTimeout* timeout, void* data) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    auto* ctx = (timeout != nullptr) ? static_cast<TimeoutCtx*>(::dbus_timeout_get_data(timeout)) : nullptr;
    if (self != nullptr && ctx != nullptr) {
      self->armTimeoutTimer(ctx);
    }
  }

  void DbusLoopBridge::armTimeoutTimer(TimeoutCtx* ctx) {
    if (m_api == nullptr || ctx == nullptr || ctx->timeout == nullptr) {
      return;
    }
    if (::dbus_timeout_get_enabled(ctx->timeout) == 0) {
      if (ctx->timer != nullptr) {
        m_api->time_free(ctx->timer);
        ctx->timer = nullptr;
      }
      return;
    }
    const int intervalMs = std::max(0, ::dbus_timeout_get_interval(ctx->timeout));
    struct timeval tv{};
    (void)::pa_gettimeofday(&tv);
    (void)::pa_timeval_add(&tv, static_cast<pa_usec_t>(intervalMs) * 1000ULL);
    if (ctx->timer == nullptr) {
      ctx->timer = m_api->time_new(m_api, &tv, onTimeoutTimer, ctx);
    } else {
      m_api->time_restart(ctx->timer, &tv);
    }
  }

  void DbusLoopBridge::onTimeoutTimer(
      pa_mainloop_api* /*api*/, pa_time_event* /*ev*/, const struct timeval* /*tv*/, void* data
  ) {
    auto* ctx = static_cast<TimeoutCtx*>(data);
    if (ctx == nullptr || ctx->timeout == nullptr || ctx->bridge == nullptr) {
      return;
    }
    DBusTimeout* t = ctx->timeout;
    DbusLoopBridge* bridge = ctx->bridge;
    (void)::dbus_timeout_handle(t);
    // Note: dbus_timeout_handle may remove/free ctx via removeTimeout; re-query data safely if still attached.
    if (bridge->m_conn != nullptr) {
      bridge->scheduleDispatch();
    }
  }

  void DbusLoopBridge::onDispatchStatus(
      DBusConnection* /*conn*/, DBusDispatchStatus newStatus, void* data
  ) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    if (self != nullptr && self->m_api != nullptr && self->m_dispatchDefer != nullptr) {
      self->m_api->defer_enable(self->m_dispatchDefer, (newStatus == DBUS_DISPATCH_DATA_REMAINS) ? 1 : 0);
    }
  }

  void DbusLoopBridge::onDispatchDefer(pa_mainloop_api* api, pa_defer_event* ev, void* data) {
    auto* self = static_cast<DbusLoopBridge*>(data);
    if (self == nullptr || self->m_conn == nullptr) {
      if (api != nullptr && ev != nullptr) {
        api->defer_enable(ev, 0);
      }
      return;
    }
    while (self->m_conn != nullptr && ::dbus_connection_get_dispatch_status(self->m_conn) == DBUS_DISPATCH_DATA_REMAINS) {
      (void)::dbus_connection_dispatch(self->m_conn);
    }
    if (api != nullptr && ev != nullptr && (self->m_conn == nullptr
        || ::dbus_connection_get_dispatch_status(self->m_conn) != DBUS_DISPATCH_DATA_REMAINS)) {
      api->defer_enable(ev, 0);
    }
  }

  DbusWatcher::DbusWatcher(pa_mainloop_api* api, Callbacks callbacks) noexcept
      : m_api(api), m_callbacks(std::move(callbacks)) {}

  DbusWatcher::~DbusWatcher() { stop(); }

  DbusWatcher::LockResult DbusWatcher::acquireSessionLock() {
    DbusErr err;
    DBusConnection* conn = ::dbus_bus_get_private(DBUS_BUS_SESSION, &err.err);
    if (conn == nullptr || ::dbus_error_is_set(&err.err) != 0) {
      if (conn != nullptr) {
        ::dbus_connection_close(conn);
        ::dbus_connection_unref(conn);
      }
      return LockResult::Error;
    }
    ::dbus_connection_set_exit_on_disconnect(conn, FALSE);

    DbusErr reqErr;
    const int rc = ::dbus_bus_request_name(conn, kRouterBusName, DBUS_NAME_FLAG_DO_NOT_QUEUE, &reqErr.err);
    if (::dbus_error_is_set(&reqErr.err) != 0) {
      ::dbus_connection_close(conn);
      ::dbus_connection_unref(conn);
      return LockResult::Error;
    }
    if (rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER && rc != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER) {
      ::dbus_connection_close(conn);
      ::dbus_connection_unref(conn);
      return LockResult::AlreadyOwned;
    }

    m_sessionConn = conn;
    if (::dbus_connection_add_filter(m_sessionConn, sessionFilter, this, nullptr) != 0) {
      m_sessionFilterAdded = true;
    }
    m_sessionBridge = std::make_unique<DbusLoopBridge>(m_api, m_sessionConn, true);
    m_sessionBridge->attach();
    ::dbus_connection_flush(m_sessionConn);
    return LockResult::Acquired;
  }

  bool DbusWatcher::startSystemWatcher() {
    DbusErr err;
    DBusConnection* conn = ::dbus_bus_get_private(DBUS_BUS_SYSTEM, &err.err);
    if (conn == nullptr || ::dbus_error_is_set(&err.err) != 0) {
      if (conn != nullptr) {
        ::dbus_connection_close(conn);
        ::dbus_connection_unref(conn);
      }
      return false;
    }
    ::dbus_connection_set_exit_on_disconnect(conn, FALSE);
    m_systemConn = conn;

    if (::dbus_connection_add_filter(m_systemConn, systemFilter, this, nullptr) != 0) {
      m_systemFilterAdded = true;
    }
    for (const char* rule : {kMatchNameOwner, kMatchInterfacesAdded, kMatchInterfacesRemoved, kMatchPropertiesChanged}) {
      DbusErr matchErr;
      ::dbus_bus_add_match(m_systemConn, rule, &matchErr.err);
    }

    m_systemBridge = std::make_unique<DbusLoopBridge>(m_api, m_systemConn, true);
    m_systemBridge->attach();

    queryManagedObjectsAsync();
    return true;
  }

  void DbusWatcher::stop() noexcept {
    if (m_pendingManagedCall != nullptr) {
      ::dbus_pending_call_cancel(m_pendingManagedCall);
      ::dbus_pending_call_unref(m_pendingManagedCall);
      m_pendingManagedCall = nullptr;
    }
    if (m_systemConn != nullptr && m_systemFilterAdded) {
      ::dbus_connection_remove_filter(m_systemConn, systemFilter, this);
      m_systemFilterAdded = false;
    }
    m_systemBridge.reset(); // Closes and unrefs m_systemConn
    m_systemConn = nullptr;

    if (m_sessionConn != nullptr && m_sessionFilterAdded) {
      ::dbus_connection_remove_filter(m_sessionConn, sessionFilter, this);
      m_sessionFilterAdded = false;
    }
    m_sessionBridge.reset(); // Closes and unrefs m_sessionConn
    m_sessionConn = nullptr;
  }

  DBusHandlerResult DbusWatcher::sessionFilter(DBusConnection* /*conn*/, DBusMessage* msg, void* userdata) {
    auto* self = static_cast<DbusWatcher*>(userdata);
    if (self == nullptr || msg == nullptr) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    if (::dbus_message_is_signal(msg, DBUS_INTERFACE_LOCAL, "Disconnected") != 0) {
      if (self->m_callbacks.onSessionBusDisconnected) {
        self->m_callbacks.onSessionBusDisconnected();
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  DBusHandlerResult DbusWatcher::systemFilter(DBusConnection* /*conn*/, DBusMessage* msg, void* userdata) {
    auto* self = static_cast<DbusWatcher*>(userdata);
    if (self == nullptr || msg == nullptr) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    if (::dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (::dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged") != 0) {
      const char* name = nullptr;
      const char* oldOwner = nullptr;
      const char* newOwner = nullptr;
      DbusErr err;
      if (::dbus_message_get_args(
              msg, &err.err, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &oldOwner, DBUS_TYPE_STRING, &newOwner,
              DBUS_TYPE_INVALID
          ) != 0
          && name != nullptr
          && std::string_view(name) == kBluezService) {
        if (newOwner == nullptr || newOwner[0] == '\0') {
          self->m_devices.clear();
          self->emitCurrentTarget(true);
        } else {
          self->queryManagedObjectsAsync();
        }
      }
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (::dbus_message_is_signal(msg, kObjectManagerIface, "InterfacesAdded") != 0) {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) != 0 && ::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
        const char* path = nullptr;
        ::dbus_message_iter_get_basic(&it, &path);
        ::dbus_message_iter_next(&it);
        if (path != nullptr && ::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
          auto& dev = self->m_devices[path];
          dev.objectPath = path;
          self->applyInterfaceMap(dev, &it);
          self->emitCurrentTarget(true);
        }
      }
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (::dbus_message_is_signal(msg, kObjectManagerIface, "InterfacesRemoved") != 0) {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) != 0 && ::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
        const char* path = nullptr;
        ::dbus_message_iter_get_basic(&it, &path);
        ::dbus_message_iter_next(&it);
        if (path != nullptr && ::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
          const auto devIt = self->m_devices.find(path);
          if (devIt != self->m_devices.end()) {
            bool eraseDev = false;
            DBusMessageIter arrIt{};
            ::dbus_message_iter_recurse(&it, &arrIt);
            while (::dbus_message_iter_get_arg_type(&arrIt) == DBUS_TYPE_STRING) {
              const char* iface = nullptr;
              ::dbus_message_iter_get_basic(&arrIt, &iface);
              if (iface != nullptr) {
                const std::string_view ifaceSv(iface);
                if (ifaceSv == kDeviceIface) {
                  eraseDev = true;
                } else if (ifaceSv == kAudioIface) {
                  devIt->second.hasAudioIface = false;
                  devIt->second.activeProfile.clear();
                  devIt->second.dspDevice.clear();
                  devIt->second.sampleRate = 0U;
                  devIt->second.channels = 0U;
                }
              }
              ::dbus_message_iter_next(&arrIt);
            }
            if (eraseDev) {
              self->m_devices.erase(devIt);
            }
            self->emitCurrentTarget(true);
          }
        }
      }
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (::dbus_message_is_signal(msg, kPropertiesIface, "PropertiesChanged") != 0) {
      const char* path = ::dbus_message_get_path(msg);
      if (path == nullptr) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) == 0 || ::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      const char* iface = nullptr;
      ::dbus_message_iter_get_basic(&it, &iface);
      if (iface == nullptr) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      const std::string_view ifaceSv(iface);
      if (ifaceSv != kDeviceIface && ifaceSv != kAudioIface) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      const auto devIt = self->m_devices.find(path);
      if (devIt == self->m_devices.end()) {
        self->queryManagedObjectsAsync();
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      ::dbus_message_iter_next(&it);
      if (::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
        self->applyPropertiesDict(devIt->second, ifaceSv, &it);
        ::dbus_message_iter_next(&it);
      }
      if (::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
        self->applyInvalidatedProps(devIt->second, ifaceSv, &it);
      }
      self->emitCurrentTarget(true);
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  void DbusWatcher::queryManagedObjectsAsync() {
    if (m_systemConn == nullptr) {
      return;
    }
    if (m_pendingManagedCall != nullptr) {
      ::dbus_pending_call_cancel(m_pendingManagedCall);
      ::dbus_pending_call_unref(m_pendingManagedCall);
      m_pendingManagedCall = nullptr;
    }
    DBusMessage* msg = ::dbus_message_new_method_call(kBluezService, "/", kObjectManagerIface, "GetManagedObjects");
    if (msg == nullptr) {
      emitCurrentTarget(true);
      return;
    }
    DBusPendingCall* pending = nullptr;
    const dbus_bool_t ok = ::dbus_connection_send_with_reply(m_systemConn, msg, &pending, 4000);
    ::dbus_message_unref(msg);
    if (ok == 0 || pending == nullptr) {
      emitCurrentTarget(true);
      return;
    }
    m_pendingManagedCall = pending;
    (void)::dbus_pending_call_set_notify(pending, onGetManagedObjectsReply, this, nullptr);
    ::dbus_connection_flush(m_systemConn);
    if (m_systemBridge != nullptr) {
      m_systemBridge->scheduleDispatch();
    }
  }

  void DbusWatcher::onGetManagedObjectsReply(DBusPendingCall* pending, void* userdata) {
    auto* self = static_cast<DbusWatcher*>(userdata);
    if (self == nullptr || pending != self->m_pendingManagedCall) {
      return;
    }
    self->m_pendingManagedCall = nullptr;
    DBusMessage* reply = ::dbus_pending_call_steal_reply(pending);
    ::dbus_pending_call_unref(pending);
    if (reply == nullptr) {
      self->m_devices.clear();
      self->emitCurrentTarget(true);
      return;
    }

    if (::dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
      ::dbus_message_unref(reply);
      self->m_devices.clear();
      self->emitCurrentTarget(true);
      return;
    }

    DBusMessageIter it{};
    if (::dbus_message_iter_init(reply, &it) == 0 || ::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) {
      ::dbus_message_unref(reply);
      self->m_devices.clear();
      self->emitCurrentTarget(true);
      return;
    }

    self->m_devices.clear();
    DBusMessageIter objEntry{};
    ::dbus_message_iter_recurse(&it, &objEntry);
    while (::dbus_message_iter_get_arg_type(&objEntry) == DBUS_TYPE_DICT_ENTRY) {
      DBusMessageIter kv{};
      ::dbus_message_iter_recurse(&objEntry, &kv);
      if (::dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_OBJECT_PATH) {
        const char* path = nullptr;
        ::dbus_message_iter_get_basic(&kv, &path);
        ::dbus_message_iter_next(&kv);
        if (path != nullptr && ::dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_ARRAY) {
          CachedDevice dev;
          dev.objectPath = path;
          self->applyInterfaceMap(dev, &kv);
          if (!dev.alias.empty() || !dev.name.empty() || dev.connected || dev.hasAudioIface) {
            self->m_devices.emplace(dev.objectPath, std::move(dev));
          }
        }
      }
      ::dbus_message_iter_next(&objEntry);
    }

    ::dbus_message_unref(reply);
    self->emitCurrentTarget(true);
  }

  void DbusWatcher::applyInterfaceMap(CachedDevice& dev, DBusMessageIter* ifacesDict) {
    DBusMessageIter entry{};
    ::dbus_message_iter_recurse(ifacesDict, &entry);
    while (::dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_DICT_ENTRY) {
      DBusMessageIter kv{};
      ::dbus_message_iter_recurse(&entry, &kv);
      if (::dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_STRING) {
        const char* iface = nullptr;
        ::dbus_message_iter_get_basic(&kv, &iface);
        ::dbus_message_iter_next(&kv);
        if (iface != nullptr && ::dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_ARRAY) {
          const std::string_view ifaceSv(iface);
          if (ifaceSv == kDeviceIface || ifaceSv == kAudioIface) {
            applyPropertiesDict(dev, ifaceSv, &kv);
          }
        }
      }
      ::dbus_message_iter_next(&entry);
    }
  }

  void DbusWatcher::applyPropertiesDict(CachedDevice& dev, std::string_view iface, DBusMessageIter* propsDict) {
    if (iface == kAudioIface) {
      dev.hasAudioIface = true;
    }
    DBusMessageIter entry{};
    ::dbus_message_iter_recurse(propsDict, &entry);
    while (::dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_DICT_ENTRY) {
      DBusMessageIter kv{};
      ::dbus_message_iter_recurse(&entry, &kv);
      if (::dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_STRING) {
        const char* key = nullptr;
        ::dbus_message_iter_get_basic(&kv, &key);
        ::dbus_message_iter_next(&kv);
        if (key != nullptr) {
          const std::string_view keySv(key);
          if (iface == kDeviceIface) {
            if (keySv == "Connected") {
              if (const auto v = readVariantBool(&kv); v.has_value()) {
                dev.connected = *v;
              }
            } else if (keySv == "Alias") {
              if (const auto v = readVariantString(&kv); v.has_value()) {
                dev.alias = *v;
              }
            } else if (keySv == "Name") {
              if (const auto v = readVariantString(&kv); v.has_value()) {
                dev.name = *v;
              }
            }
          } else if (iface == kAudioIface) {
            if (keySv == "ActiveProfile") {
              if (const auto v = readVariantString(&kv); v.has_value()) {
                dev.activeProfile = *v;
              }
            } else if (keySv == "DspDevice") {
              if (const auto v = readVariantString(&kv); v.has_value()) {
                dev.dspDevice = *v;
              }
            } else if (keySv == "SampleRate") {
              if (const auto v = readVariantUint32(&kv); v.has_value()) {
                dev.sampleRate = *v;
              }
            } else if (keySv == "Channels") {
              if (const auto v = readVariantUint32(&kv); v.has_value()) {
                dev.channels = static_cast<std::uint8_t>(std::min<std::uint32_t>(*v, 255U));
              }
            }
          }
        }
      }
      ::dbus_message_iter_next(&entry);
    }
  }

  void DbusWatcher::applyInvalidatedProps(CachedDevice& dev, std::string_view iface, DBusMessageIter* invArr) {
    DBusMessageIter arrIt{};
    ::dbus_message_iter_recurse(invArr, &arrIt);
    while (::dbus_message_iter_get_arg_type(&arrIt) == DBUS_TYPE_STRING) {
      const char* key = nullptr;
      ::dbus_message_iter_get_basic(&arrIt, &key);
      if (key != nullptr) {
        const std::string_view keySv(key);
        if (iface == kDeviceIface && keySv == "Connected") {
          dev.connected = false;
        } else if (iface == kAudioIface) {
          if (keySv == "ActiveProfile") {
            dev.activeProfile.clear();
          } else if (keySv == "DspDevice") {
            dev.dspDevice.clear();
          }
        }
      }
      ::dbus_message_iter_next(&arrIt);
    }
  }

  void DbusWatcher::emitCurrentTarget(bool initialCompleted) {
    std::optional<BtAudioTarget> chosen;
    std::vector<const CachedDevice*> sorted;
    sorted.reserve(m_devices.size());
    for (const auto& [path, dev] : m_devices) {
      sorted.push_back(&dev);
    }
    std::ranges::sort(sorted, [](const CachedDevice* a, const CachedDevice* b) {
      return a->objectPath < b->objectPath;
    });

    for (const CachedDevice* dev : sorted) {
      if (!dev->connected || !dev->hasAudioIface) {
        continue;
      }
      if (dev->activeProfile != "a2dp_sink" && dev->activeProfile != "hfp_hf") {
        continue;
      }
      if (!isValidOssDevicePath(dev->dspDevice)) {
        continue;
      }
      BtAudioTarget t;
      t.objectPath = dev->objectPath;
      t.alias = !dev->alias.empty() ? dev->alias : dev->name;
      t.profile = dev->activeProfile;
      t.dspDevice = dev->dspDevice;
      t.sampleRate = dev->sampleRate;
      t.channels = dev->channels;
      t.connected = true;
      chosen = std::move(t);
      break;
    }

    if (!m_emittedInitial || chosen != m_lastTarget) {
      m_emittedInitial = true;
      m_lastTarget = chosen;
      if (m_callbacks.onBtTargetChanged) {
        m_callbacks.onBtTargetChanged(std::move(chosen), initialCompleted);
      }
    }
  }

} // namespace bsdbluez::audiod

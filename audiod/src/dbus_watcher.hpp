/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "audiod/audio_router.hpp"

#include <dbus/dbus.h>
#include <pulse/mainloop-api.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace bsdbluez::audiod {

  class DbusLoopBridge {
  public:
    DbusLoopBridge(pa_mainloop_api* api, DBusConnection* conn, bool isPrivate) noexcept;
    ~DbusLoopBridge();

    DbusLoopBridge(const DbusLoopBridge&) = delete;
    DbusLoopBridge& operator=(const DbusLoopBridge&) = delete;

    void attach();
    void detach() noexcept;
    void scheduleDispatch() noexcept;

  private:
    struct WatchCtx {
      DbusLoopBridge* bridge = nullptr;
      DBusWatch* watch = nullptr;
      pa_io_event* io = nullptr;
    };

    struct TimeoutCtx {
      DbusLoopBridge* bridge = nullptr;
      DBusTimeout* timeout = nullptr;
      pa_time_event* timer = nullptr;
    };

    static dbus_bool_t addWatch(DBusWatch* watch, void* data);
    static void removeWatch(DBusWatch* watch, void* data);
    static void toggledWatch(DBusWatch* watch, void* data);
    static void onWatchIo(pa_mainloop_api* api, pa_io_event* ev, int fd, pa_io_event_flags_t events, void* data);

    static dbus_bool_t addTimeout(DBusTimeout* timeout, void* data);
    static void removeTimeout(DBusTimeout* timeout, void* data);
    static void toggledTimeout(DBusTimeout* timeout, void* data);
    static void onTimeoutTimer(pa_mainloop_api* api, pa_time_event* ev, const struct timeval* tv, void* data);

    static void onDispatchStatus(DBusConnection* conn, DBusDispatchStatus newStatus, void* data);
    static void onDispatchDefer(pa_mainloop_api* api, pa_defer_event* ev, void* data);

    void updateWatchIo(WatchCtx* ctx);
    void armTimeoutTimer(TimeoutCtx* ctx);

    pa_mainloop_api* m_api = nullptr;
    DBusConnection* m_conn = nullptr;
    bool m_isPrivate = false;
    bool m_attached = false;
    pa_defer_event* m_dispatchDefer = nullptr;
  };

  class DbusWatcher {
  public:
    enum class LockResult {
      Acquired,
      AlreadyOwned,
      Error,
    };

    struct Callbacks {
      std::function<void(std::optional<BtAudioTarget>, bool initialCompleted)> onBtTargetChanged;
      std::function<void()> onSessionBusDisconnected;
    };

    DbusWatcher(pa_mainloop_api* api, Callbacks callbacks) noexcept;
    ~DbusWatcher();

    DbusWatcher(const DbusWatcher&) = delete;
    DbusWatcher& operator=(const DbusWatcher&) = delete;

    [[nodiscard]] LockResult acquireSessionLock();
    [[nodiscard]] bool startSystemWatcher();
    void stop() noexcept;

  private:
    struct CachedDevice {
      std::string objectPath;
      bool connected = false;
      std::string alias;
      std::string name;
      bool hasAudioIface = false;
      std::string activeProfile;
      std::string dspDevice;
      std::uint32_t sampleRate = 0U;
      std::uint8_t channels = 0U;
    };

    static DBusHandlerResult sessionFilter(DBusConnection* conn, DBusMessage* msg, void* userdata);
    static DBusHandlerResult systemFilter(DBusConnection* conn, DBusMessage* msg, void* userdata);
    static void onGetManagedObjectsReply(DBusPendingCall* pending, void* userdata);

    void queryManagedObjectsAsync();
    void applyInterfaceMap(CachedDevice& dev, DBusMessageIter* ifacesDict);
    void applyPropertiesDict(CachedDevice& dev, std::string_view iface, DBusMessageIter* propsDict);
    void applyInvalidatedProps(CachedDevice& dev, std::string_view iface, DBusMessageIter* invArr);
    void emitCurrentTarget(bool initialCompleted);

    pa_mainloop_api* m_api = nullptr;
    Callbacks m_callbacks;

    DBusConnection* m_sessionConn = nullptr;
    std::unique_ptr<DbusLoopBridge> m_sessionBridge;
    bool m_sessionFilterAdded = false;

    DBusConnection* m_systemConn = nullptr;
    std::unique_ptr<DbusLoopBridge> m_systemBridge;
    bool m_systemFilterAdded = false;
    DBusPendingCall* m_pendingManagedCall = nullptr;

    std::unordered_map<std::string, CachedDevice> m_devices;
    std::optional<BtAudioTarget> m_lastTarget;
    bool m_emittedInitial = false;
  };

} // namespace bsdbluez::audiod

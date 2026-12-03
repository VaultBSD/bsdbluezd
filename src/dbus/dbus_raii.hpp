/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <dbus/dbus.h>
#include <memory>

namespace bsdbluezd {

  struct DbusMessageUnref {
    void operator()(DBusMessage* msg) const noexcept {
      if (msg != nullptr) {
        ::dbus_message_unref(msg);
      }
    }
  };

  struct DbusPendingCallUnref {
    void operator()(DBusPendingCall* call) const noexcept {
      if (call != nullptr) {
        ::dbus_pending_call_unref(call);
      }
    }
  };

  struct DbusConnectionUnref {
    void operator()(DBusConnection* conn) const noexcept {
      if (conn != nullptr) {
        ::dbus_connection_unref(conn);
      }
    }
  };

  using UniqueDbusMessage = std::unique_ptr<DBusMessage, DbusMessageUnref>;
  using UniqueDbusPendingCall = std::unique_ptr<DBusPendingCall, DbusPendingCallUnref>;
  using UniqueDbusConnection = std::unique_ptr<DBusConnection, DbusConnectionUnref>;

  struct UniqueDbusError {
    DBusError err{};

    UniqueDbusError() noexcept { ::dbus_error_init(&err); }
    ~UniqueDbusError() { ::dbus_error_free(&err); }

    UniqueDbusError(const UniqueDbusError&) = delete;
    UniqueDbusError& operator=(const UniqueDbusError&) = delete;
    UniqueDbusError(UniqueDbusError&&) = delete;
    UniqueDbusError& operator=(UniqueDbusError&&) = delete;
  };

} // namespace bsdbluezd

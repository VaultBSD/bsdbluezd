/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus/dbus_auth.hpp"

#include "bsdbluezd/types.hpp"
#include "dbus/dbus_raii.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dbus/dbus.h>
#include <expected>
#include <grp.h>
#include <optional>
#include <pwd.h>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
#include <libcasper.h>
// FreeBSD <casper/*.h> headers require <libcasper.h> first.
#include <casper/cap_grp.h>
#include <casper/cap_pwd.h>
#endif

namespace bsdbluezd {

  namespace {

    [[nodiscard]] Result<void> queryPolkit(DBusConnection* conn, const char* sender, const char* actionId) {
      const UniqueDbusMessage req(
          ::dbus_message_new_method_call(
              "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
              "org.freedesktop.PolicyKit1.Authority", "CheckAuthorization"
          )
      );
      if (req == nullptr) {
        return makeError(BluezError::Failed, "failed to allocate Polkit request", ENOMEM);
      }

      DBusMessageIter iter{};
      ::dbus_message_iter_init_append(req.get(), &iter);

      const char* subjectKind = "system-bus-name";
      const char* keyName = "name";
      DBusMessageIter subjectStruct{};
      DBusMessageIter subjectDict{};
      DBusMessageIter subjectEntry{};
      DBusMessageIter subjectVar{};

      bool ok = ::dbus_message_iter_open_container(&iter, DBUS_TYPE_STRUCT, nullptr, &subjectStruct) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&subjectStruct, DBUS_TYPE_STRING, &subjectKind) != 0;
      ok = ok && ::dbus_message_iter_open_container(&subjectStruct, DBUS_TYPE_ARRAY, "{sv}", &subjectDict) != 0;
      ok = ok && ::dbus_message_iter_open_container(&subjectDict, DBUS_TYPE_DICT_ENTRY, nullptr, &subjectEntry) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&subjectEntry, DBUS_TYPE_STRING, &keyName) != 0;
      ok = ok && ::dbus_message_iter_open_container(&subjectEntry, DBUS_TYPE_VARIANT, "s", &subjectVar) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&subjectVar, DBUS_TYPE_STRING, &sender) != 0;
      ok = ok && ::dbus_message_iter_close_container(&subjectEntry, &subjectVar) != 0;
      ok = ok && ::dbus_message_iter_close_container(&subjectDict, &subjectEntry) != 0;
      ok = ok && ::dbus_message_iter_close_container(&subjectStruct, &subjectDict) != 0;
      ok = ok && ::dbus_message_iter_close_container(&iter, &subjectStruct) != 0;

      ok = ok && ::dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &actionId) != 0;

      DBusMessageIter detailsDict{};
      ok = ok && ::dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{ss}", &detailsDict) != 0;
      ok = ok && ::dbus_message_iter_close_container(&iter, &detailsDict) != 0;

      const dbus_uint32_t flags = 1U;
      const char* cancelId = "";
      ok = ok && ::dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &flags) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &cancelId) != 0;

      if (!ok) {
        return makeError(BluezError::Failed, "failed to serialize Polkit request", ENOMEM);
      }

      UniqueDbusError err;
      const UniqueDbusMessage reply(::dbus_connection_send_with_reply_and_block(conn, req.get(), 5000, &err.err));
      if (reply == nullptr) {
        const char* msg = err.err.message != nullptr ? err.err.message : err.err.name;
        return makeError(
            BluezError::NotAuthorized, "Polkit authorization failed: " + std::string(msg != nullptr ? msg : "error"),
            EACCES
        );
      }

      DBusMessageIter repIt{};
      dbus_bool_t isAuthorized = FALSE;
      if (::dbus_message_iter_init(reply.get(), &repIt) != 0
          && ::dbus_message_iter_get_arg_type(&repIt) == DBUS_TYPE_STRUCT) {
        DBusMessageIter resStruct{};
        ::dbus_message_iter_recurse(&repIt, &resStruct);
        if (::dbus_message_iter_get_arg_type(&resStruct) == DBUS_TYPE_BOOLEAN) {
          ::dbus_message_iter_get_basic(&resStruct, &isAuthorized);
        }
      }
      if (isAuthorized == FALSE) {
        return makeError(
            BluezError::NotAuthorized, "not authorized for action '" + std::string(actionId) + "'", EACCES
        );
      }
      return {};
    }

  } // namespace

  bool uidInPrivilegedGroups(uid_t uid, const AuthBackend* backend) {
    if (uid == 0U) {
      return true;
    }

    const long pwBufLen = ::sysconf(_SC_GETPW_R_SIZE_MAX);
    const std::size_t bufSize = (pwBufLen > 0) ? static_cast<std::size_t>(pwBufLen) : 4096U;
    std::vector<char> pwBuf(bufSize);

    struct passwd pwd{};
    struct passwd* pwRes = nullptr;
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_CASPER)
    if (backend != nullptr && backend->capPwd != nullptr && backend->capGrp != nullptr) {
      if (::cap_getpwuid_r(static_cast<cap_channel_t*>(backend->capPwd), uid, &pwd, pwBuf.data(), pwBuf.size(), &pwRes)
              != 0
          || pwRes == nullptr) {
        return false;
      }
      const long grBufLen = ::sysconf(_SC_GETGR_R_SIZE_MAX);
      const std::size_t grSize = (grBufLen > 0) ? static_cast<std::size_t>(grBufLen) : 4096U;
      std::vector<char> grBuf(grSize);
      static constexpr std::array<const char*, 3> kPrivilegedGroups = {"wheel", "operator", "sudo"};
      for (const char* gname : kPrivilegedGroups) {
        struct group grp{};
        struct group* grRes = nullptr;
        if (::cap_getgrnam_r(
                static_cast<cap_channel_t*>(backend->capGrp), gname, &grp, grBuf.data(), grBuf.size(), &grRes
            ) == 0
            && grRes != nullptr) {
          if (pwd.pw_gid == grp.gr_gid) {
            return true;
          }
          if (grp.gr_mem != nullptr) {
            for (std::size_t idx = 0U; grp.gr_mem[idx] != nullptr; ++idx) {
              if (std::strcmp(grp.gr_mem[idx], pwd.pw_name) == 0) {
                return true;
              }
            }
          }
        }
      }
      return false;
    }
#else
    (void)backend;
#endif
    if (::getpwuid_r(uid, &pwd, pwBuf.data(), pwBuf.size(), &pwRes) != 0 || pwRes == nullptr) {
      return false;
    }

    int ngroups = 32;
    std::vector<gid_t> groups(static_cast<std::size_t>(ngroups));
    if (::getgrouplist(pwd.pw_name, pwd.pw_gid, groups.data(), &ngroups) < 0) {
      groups.resize(static_cast<std::size_t>(ngroups));
      if (::getgrouplist(pwd.pw_name, pwd.pw_gid, groups.data(), &ngroups) < 0) {
        return false;
      }
    }

    const long grBufLen = ::sysconf(_SC_GETGR_R_SIZE_MAX);
    const std::size_t grSize = (grBufLen > 0) ? static_cast<std::size_t>(grBufLen) : 4096U;
    std::vector<char> grBuf(grSize);

    for (int i = 0; i < ngroups; ++i) {
      struct group grp{};
      struct group* grRes = nullptr;
      if (::getgrgid_r(
              static_cast<gid_t>(groups[static_cast<std::size_t>(i)]), &grp, grBuf.data(), grBuf.size(), &grRes
          ) == 0
          && grRes != nullptr) {
        const std::string_view gname(grRes->gr_name);
        if (gname == "wheel" || gname == "operator" || gname == "sudo") {
          return true;
        }
      }
    }
    return false;
  }

  bool checkUidAuth(AuthMode mode, std::optional<uid_t> uid, const AuthBackend* backend) {
    if (mode == AuthMode::None) {
      return true;
    }
    if (!uid.has_value()) {
      return false;
    }
    if (*uid == 0U) {
      return true;
    }
    if (mode == AuthMode::Wheel) {
      return uidInPrivilegedGroups(*uid, backend);
    }
    return false;
  }

  std::optional<uid_t> querySenderUid(DBusConnection* conn, const char* sender) {
    if (conn == nullptr || sender == nullptr || sender[0] == '\0') {
      return std::nullopt;
    }
    const UniqueDbusMessage req(
        ::dbus_message_new_method_call(
            "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixUser"
        )
    );
    if (req == nullptr) {
      return std::nullopt;
    }
    if (::dbus_message_append_args(req.get(), DBUS_TYPE_STRING, &sender, DBUS_TYPE_INVALID) == 0) {
      return std::nullopt;
    }

    UniqueDbusError err;
    const UniqueDbusMessage reply(::dbus_connection_send_with_reply_and_block(conn, req.get(), 2000, &err.err));
    if (reply == nullptr) {
      return std::nullopt;
    }
    dbus_uint32_t rawUid = 0U;
    if (::dbus_message_get_args(reply.get(), &err.err, DBUS_TYPE_UINT32, &rawUid, DBUS_TYPE_INVALID) == 0) {
      return std::nullopt;
    }
    return static_cast<uid_t>(rawUid);
  }

  DbusAuthPolicy::DbusAuthPolicy(DBusConnection* conn, AuthMode mode, const AuthBackend* backend) noexcept
      : m_conn(conn), m_mode(mode), m_backend(backend) {}

  Result<void> DbusAuthPolicy::authorize(std::string_view sender, std::string_view actionId) {
    if (m_mode == AuthMode::None) {
      return {};
    }
    if (m_conn == nullptr || sender.empty() || actionId.empty()) {
      return makeError(BluezError::NotAuthorized, "missing caller identity", EACCES);
    }
    const std::string senderStr(sender);
    const std::optional<uid_t> uid = querySenderUid(m_conn, senderStr.c_str());
    if (!uid.has_value()) {
      return makeError(BluezError::NotAuthorized, "cannot resolve caller UID", EACCES);
    }
    if (*uid == 0U) {
      return {};
    }
    if (m_mode == AuthMode::Root || m_mode == AuthMode::Wheel) {
      if (checkUidAuth(m_mode, uid, m_backend)) {
        return {};
      }
      return makeError(
          BluezError::NotAuthorized, "uid " + std::to_string(*uid) + " not authorized for " + authModeToString(m_mode),
          EACCES
      );
    }
    const std::string actionStr(actionId);
    return queryPolkit(m_conn, senderStr.c_str(), actionStr.c_str());
  }

} // namespace bsdbluezd

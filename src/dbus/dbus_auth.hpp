/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"

#include <dbus/dbus.h>
#include <optional>
#include <string_view>
#include <sys/types.h>

namespace bsdbluezd {

  inline constexpr const char* kActionAdapterControl = "org.vaultbsd.bsdbluezd.adapter-control";
  inline constexpr const char* kActionDeviceManage = "org.vaultbsd.bsdbluezd.device-manage";
  inline constexpr const char* kActionAgentRegister = "org.vaultbsd.bsdbluezd.agent-register";

  struct AuthBackend {
    void* capPwd = nullptr;
    void* capGrp = nullptr;
  };

  [[nodiscard]] bool uidInPrivilegedGroups(uid_t uid, const AuthBackend* backend = nullptr);
  [[nodiscard]] bool checkUidAuth(AuthMode mode, std::optional<uid_t> uid, const AuthBackend* backend = nullptr);
  [[nodiscard]] std::optional<uid_t> querySenderUid(DBusConnection* conn, const char* sender);

  class DbusAuthPolicy final : public IAuthPolicy {
  public:
    DbusAuthPolicy(DBusConnection* conn, AuthMode mode, const AuthBackend* backend = nullptr) noexcept;

    [[nodiscard]] Result<void> authorize(std::string_view sender, std::string_view actionId) override;
    void setConnection(DBusConnection* conn) noexcept { m_conn = conn; }

  private:
    DBusConnection* m_conn = nullptr;
    AuthMode m_mode = AuthMode::Polkit;
    const AuthBackend* m_backend = nullptr;
  };

} // namespace bsdbluezd

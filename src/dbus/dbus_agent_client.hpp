/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"

#include <dbus/dbus.h>

namespace bsdbluezd {

  class DbusAgentClient final : public IAgentClient {
  public:
    explicit DbusAgentClient(DBusConnection* conn = nullptr) noexcept;

    void setConnection(DBusConnection* conn) noexcept { m_conn = conn; }

    void request(const AgentRegistration& agent, const PairingRequest& req, ReplyCallback cb) override;
    void cancel(const AgentRegistration& agent) override;
    void release(const AgentRegistration& agent) override;

  private:
    DBusConnection* m_conn = nullptr;
  };

} // namespace bsdbluezd

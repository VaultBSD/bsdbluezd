/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus/dbus_agent_client.hpp"

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "dbus/dbus_codec.hpp"
#include "dbus/dbus_raii.hpp"

#include <cstdint>
#include <cstring>
#include <dbus/dbus.h>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>

namespace bsdbluezd {

  namespace {

    struct PendingAgentContext {
      PairingKind kind = PairingKind::Confirmation;
      IAgentClient::ReplyCallback callback;
    };

    void freeAgentContext(void* data) { delete static_cast<PendingAgentContext*>(data); }

    [[nodiscard]] BluezError mapDbusErrorName(const char* name) noexcept {
      if (name == nullptr) {
        return BluezError::AuthenticationFailed;
      }
      const std::string_view sv(name);
      if (sv == "org.bluez.Error.Canceled") {
        return BluezError::AuthenticationCanceled;
      }
      if (sv == "org.bluez.Error.Rejected") {
        return BluezError::AuthenticationRejected;
      }
      return BluezError::AuthenticationFailed;
    }

    void onAgentReply(DBusPendingCall* pending, void* userData) {
      auto* ctx = static_cast<PendingAgentContext*>(userData);
      if (ctx == nullptr || !ctx->callback) {
        return;
      }
      const UniqueDbusMessage reply(::dbus_pending_call_steal_reply(pending));
      if (reply == nullptr) {
        ctx->callback(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
        return;
      }
      if (::dbus_message_get_type(reply.get()) == DBUS_MESSAGE_TYPE_ERROR) {
        ctx->callback(
            PairingReply{.accepted = false, .rejectError = mapDbusErrorName(::dbus_message_get_error_name(reply.get()))}
        );
        return;
      }

      PairingReply result{.accepted = true};
      UniqueDbusError err;
      if (ctx->kind == PairingKind::PinCode) {
        const char* pin = nullptr;
        if (::dbus_message_get_args(reply.get(), &err.err, DBUS_TYPE_STRING, &pin, DBUS_TYPE_INVALID) == 0
            || pin == nullptr) {
          ctx->callback(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected});
          return;
        }
        result.pinCode = pin;
      } else if (ctx->kind == PairingKind::Passkey) {
        dbus_uint32_t pk = 0U;
        if (::dbus_message_get_args(reply.get(), &err.err, DBUS_TYPE_UINT32, &pk, DBUS_TYPE_INVALID) == 0) {
          ctx->callback(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected});
          return;
        }
        result.passkey = pk;
      }
      ctx->callback(result);
    }

  } // namespace

  DbusAgentClient::DbusAgentClient(DBusConnection* conn) noexcept : m_conn(conn) {}

  void DbusAgentClient::request(const AgentRegistration& agent, const PairingRequest& req, ReplyCallback cb) {
    if (m_conn == nullptr) {
      if (cb) {
        cb(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }

    const char* methodName = nullptr;
    switch (req.kind) {
    case PairingKind::PinCode:
      methodName = "RequestPinCode";
      break;
    case PairingKind::DisplayPinCode:
      methodName = "DisplayPinCode";
      break;
    case PairingKind::Passkey:
      methodName = "RequestPasskey";
      break;
    case PairingKind::DisplayPasskey:
      methodName = "DisplayPasskey";
      break;
    case PairingKind::Confirmation:
      methodName = "RequestConfirmation";
      break;
    case PairingKind::Authorization:
      methodName = "RequestAuthorization";
      break;
    case PairingKind::AuthorizeService:
      methodName = "AuthorizeService";
      break;
    }
    if (methodName == nullptr) {
      if (cb) {
        cb(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }

    const UniqueDbusMessage msg(
        ::dbus_message_new_method_call(
            agent.ownerBusName.c_str(), agent.objectPath.c_str(), dbus::kAgentInterface, methodName
        )
    );
    if (msg == nullptr) {
      if (cb) {
        cb(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }

    const char* devPath = req.devicePath.c_str();
    bool ok = false;
    switch (req.kind) {
    case PairingKind::PinCode:
    case PairingKind::Passkey:
    case PairingKind::Authorization:
      ok = ::dbus_message_append_args(msg.get(), DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_INVALID) != 0;
      break;
    case PairingKind::DisplayPinCode: {
      const char* pin = req.pinCode.c_str();
      ok = ::dbus_message_append_args(
               msg.get(), DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_STRING, &pin, DBUS_TYPE_INVALID
           )
          != 0;
      break;
    }
    case PairingKind::DisplayPasskey: {
      const dbus_uint32_t pk = req.passkey;
      const dbus_uint16_t ent = req.entered;
      ok = ::dbus_message_append_args(
               msg.get(), DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_UINT32, &pk, DBUS_TYPE_UINT16, &ent,
               DBUS_TYPE_INVALID
           )
          != 0;
      break;
    }
    case PairingKind::Confirmation: {
      const dbus_uint32_t pk = req.passkey;
      ok = ::dbus_message_append_args(
               msg.get(), DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_UINT32, &pk, DBUS_TYPE_INVALID
           )
          != 0;
      break;
    }
    case PairingKind::AuthorizeService: {
      const char* uuid = req.serviceUuid.c_str();
      ok = ::dbus_message_append_args(
               msg.get(), DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID
           )
          != 0;
      break;
    }
    }

    if (!ok) {
      if (cb) {
        cb(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }

    DBusPendingCall* rawPending = nullptr;
    if (::dbus_connection_send_with_reply(m_conn, msg.get(), &rawPending, 30000) == 0 || rawPending == nullptr) {
      if (cb) {
        cb(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }
    const UniqueDbusPendingCall pending(rawPending);
    auto ctx = std::make_unique<PendingAgentContext>(PendingAgentContext{
        .kind = req.kind,
        .callback = std::move(cb),
    });
    if (::dbus_pending_call_set_notify(pending.get(), onAgentReply, ctx.get(), freeAgentContext) == 0) {
      if (ctx->callback) {
        ctx->callback(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationFailed});
      }
      return;
    }
    std::ignore = ctx.release();
    ::dbus_connection_flush(m_conn);
  }

  void DbusAgentClient::cancel(const AgentRegistration& agent) {
    if (m_conn == nullptr) {
      return;
    }
    const UniqueDbusMessage msg(
        ::dbus_message_new_method_call(
            agent.ownerBusName.c_str(), agent.objectPath.c_str(), dbus::kAgentInterface, "Cancel"
        )
    );
    if (msg != nullptr) {
      ::dbus_message_set_no_reply(msg.get(), TRUE);
      (void)::dbus_connection_send(m_conn, msg.get(), nullptr);
      ::dbus_connection_flush(m_conn);
    }
  }

  void DbusAgentClient::release(const AgentRegistration& agent) {
    if (m_conn == nullptr) {
      return;
    }
    const UniqueDbusMessage msg(
        ::dbus_message_new_method_call(
            agent.ownerBusName.c_str(), agent.objectPath.c_str(), dbus::kAgentInterface, "Release"
        )
    );
    if (msg != nullptr) {
      ::dbus_message_set_no_reply(msg.get(), TRUE);
      (void)::dbus_connection_send(m_conn, msg.get(), nullptr);
      ::dbus_connection_flush(m_conn);
    }
  }

} // namespace bsdbluezd

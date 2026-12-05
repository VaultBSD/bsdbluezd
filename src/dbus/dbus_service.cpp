/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus/dbus_service.hpp"

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "dbus/dbus_auth.hpp"
#include "dbus/dbus_codec.hpp"
#include "dbus/dbus_raii.hpp"
#include "dbus/introspect.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <dbus/dbus.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace bsdbluezd::dbus {

  namespace {

    constexpr const char* kNameOwnerMatch = "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                                            "interface='org.freedesktop.DBus',member='NameOwnerChanged'";

    [[nodiscard]] std::string extractLeafName(std::string_view path) {
      const std::size_t pos = path.rfind('/');
      return (pos == std::string_view::npos) ? std::string(path) : std::string(path.substr(pos + 1U));
    }

  } // namespace

  DbusService::DbusService(BluetoothManager& manager, AgentRegistry& agents, IAuthPolicy& auth) noexcept
      : m_manager(manager), m_agents(agents), m_auth(auth) {}

  DbusService::~DbusService() { detach(); }

  std::uint64_t DbusService::currentTimeMs() const noexcept {
    if (m_nowMs != 0U) {
      return m_nowMs;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
  }

  Result<void> DbusService::attach(DBusConnection* conn, std::string serviceName) {
    if (conn == nullptr) {
      return makeError(BluezError::Failed, "null DBusConnection");
    }
    detach();
    m_conn = conn;
    m_serviceName = std::move(serviceName);

    UniqueDbusError err;
    const int rc = ::dbus_bus_request_name(m_conn, m_serviceName.c_str(), DBUS_NAME_FLAG_REPLACE_EXISTING, &err.err);
    if (::dbus_error_is_set(&err.err) != 0) {
      const std::string msg = err.err.message != nullptr ? err.err.message : "dbus_bus_request_name failed";
      m_conn = nullptr;
      return makeError(BluezError::Failed, msg);
    }
    if (rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER && rc != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER) {
      m_conn = nullptr;
      return makeError(BluezError::AlreadyExists, "failed to acquire bus name " + m_serviceName);
    }

    if (::dbus_connection_add_filter(m_conn, dbusFilterTrampoline, this, nullptr) == 0) {
      m_conn = nullptr;
      return makeError(BluezError::Failed, "dbus_connection_add_filter failed");
    }
    m_filterAdded = true;

    UniqueDbusError matchErr;
    ::dbus_bus_add_match(m_conn, kNameOwnerMatch, &matchErr.err);

    static const DBusObjectPathVTable kVTable{
        .unregister_function = nullptr,
        .message_function = dbusMessageTrampoline,
        .dbus_internal_pad1 = nullptr,
        .dbus_internal_pad2 = nullptr,
        .dbus_internal_pad3 = nullptr,
        .dbus_internal_pad4 = nullptr,
    };
    if (::dbus_connection_register_fallback(m_conn, "/", &kVTable, this) == 0) {
      detach();
      return makeError(BluezError::Failed, "dbus_connection_register_fallback failed");
    }
    m_fallbackRegistered = true;
    ::dbus_connection_flush(m_conn);
    return {};
  }

  void DbusService::detach() noexcept {
    if (m_conn == nullptr) {
      return;
    }
    if (m_fallbackRegistered) {
      ::dbus_connection_unregister_object_path(m_conn, "/");
      m_fallbackRegistered = false;
    }
    if (m_filterAdded) {
      UniqueDbusError matchErr;
      ::dbus_bus_remove_match(m_conn, kNameOwnerMatch, &matchErr.err);
      ::dbus_connection_remove_filter(m_conn, dbusFilterTrampoline, this);
      m_filterAdded = false;
    }
    m_conn = nullptr;
  }

  DBusHandlerResult DbusService::dbusFilterTrampoline(DBusConnection* /*conn*/, DBusMessage* msg, void* userData) {
    auto* self = static_cast<DbusService*>(userData);
    if (self == nullptr || msg == nullptr) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    if (::dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged") != 0) {
      const char* name = nullptr;
      const char* oldOwner = nullptr;
      const char* newOwner = nullptr;
      UniqueDbusError err;
      if (::dbus_message_get_args(
              msg, &err.err, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &oldOwner, DBUS_TYPE_STRING, &newOwner,
              DBUS_TYPE_INVALID
          ) != 0
          && name != nullptr
          && (newOwner == nullptr || newOwner[0] == '\0')) {
        self->m_agents.onBusOwnerVanished(name);
        self->m_manager.onBusOwnerVanished(name);
      }
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  DBusHandlerResult DbusService::dbusMessageTrampoline(DBusConnection* /*conn*/, DBusMessage* msg, void* userData) {
    auto* self = static_cast<DbusService*>(userData);
    if (self == nullptr || msg == nullptr) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    return self->handleMessage(msg);
  }

  void DbusService::sendMessage(DBusMessage* msg) const noexcept {
    if (m_conn != nullptr && msg != nullptr) {
      std::ignore = ::dbus_connection_send(m_conn, msg, nullptr);
      ::dbus_connection_flush(m_conn);
    }
  }

  void DbusService::sendErrorReply(DBusMessage* req, const Error& err) const {
    if (m_conn == nullptr || req == nullptr) {
      return;
    }
    const UniqueDbusMessage reply(::dbus_message_new_error(req, bluezErrorName(err.code), err.message.c_str()));
    sendMessage(reply.get());
  }

  void DbusService::sendDbusErrorReply(DBusMessage* req, const char* errorName, const char* msgText) const {
    if (m_conn == nullptr || req == nullptr) {
      return;
    }
    const UniqueDbusMessage reply(::dbus_message_new_error(req, errorName, msgText));
    sendMessage(reply.get());
  }

  void DbusService::sendEmptyReply(DBusMessage* req) const {
    if (m_conn == nullptr || req == nullptr) {
      return;
    }
    const UniqueDbusMessage reply(::dbus_message_new_method_return(req));
    sendMessage(reply.get());
  }

  void DbusService::sendAsyncResult(DBusMessage* req, const Result<void>& res) const {
    if (res.has_value()) {
      sendEmptyReply(req);
    } else {
      sendErrorReply(req, res.error());
    }
  }

  DBusHandlerResult DbusService::handleMessage(DBusMessage* msg) {
    if (::dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    const char* path = ::dbus_message_get_path(msg);
    const char* iface = ::dbus_message_get_interface(msg);
    const char* method = ::dbus_message_get_member(msg);
    if (path == nullptr || method == nullptr) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    const std::string_view pathSv(path);
    const std::string_view ifaceSv(iface != nullptr ? iface : "");

    if (ifaceSv == kPeerInterface) {
      return handlePeer(msg, method);
    }
    if (ifaceSv == kIntrospectableInterface) {
      return handleIntrospect(msg, path);
    }
    if (pathSv == "/" && (ifaceSv == kObjectManagerInterface || ifaceSv.empty())) {
      return handleObjectManager(msg, method);
    }
    if (pathSv == "/org/bluez") {
      if (ifaceSv == kAgentManagerInterface) {
        return handleAgentManager(msg, method);
      }
      if (ifaceSv == kProfileManagerInterface) {
        return handleProfileManager(msg, method);
      }
    }
    if (ifaceSv == kPropertiesInterface) {
      return handleProperties(msg, path, method);
    }
    if (ifaceSv == kAdapterInterface) {
      return handleAdapter(msg, path, method);
    }
    if (ifaceSv == kDeviceInterface) {
      return handleDevice(msg, path, method);
    }
    if (ifaceSv == kAudioInterface) {
      return handleAudio(msg, path, method);
    }

    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown object path or interface");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handlePeer(DBusMessage* msg, const char* method) const {
    const std::string_view m(method);
    if (m == "Ping") {
      sendEmptyReply(msg);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "GetMachineId") {
      struct DbusFreeDeleter {
        void operator()(char* p) const noexcept { ::dbus_free(p); }
      };
      const std::unique_ptr<char, DbusFreeDeleter> uuid(::dbus_get_local_machine_id());
      const char* safeUuid = (uuid != nullptr) ? uuid.get() : "00000000000000000000000000000000";
      const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
      if (reply != nullptr
          && ::dbus_message_append_args(reply.get(), DBUS_TYPE_STRING, &safeUuid, DBUS_TYPE_INVALID) != 0) {
        sendMessage(reply.get());
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown Peer method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleIntrospect(DBusMessage* msg, const char* path) const {
    const std::string_view p(path);
    const auto snap = m_manager.snapshot();
    std::string xml;
    if (p == "/") {
      xml = rootIntrospectionXml();
    } else if (p == "/org") {
      xml = "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
            "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
            "<node>\n  <node name=\"bluez\"/>\n</node>\n";
    } else if (p == "/org/bluez") {
      std::vector<std::string> names;
      names.reserve(snap.adapters.size());
      for (const auto& a : snap.adapters) {
        names.push_back(a.id);
      }
      xml = bluezRootIntrospectionXml(names);
    } else if (const auto adapter = m_manager.getAdapter(p)) {
      std::vector<std::string> comps;
      for (const auto& d : snap.devices) {
        if (d.adapterPath == adapter->path) {
          comps.push_back(extractLeafName(d.path));
        }
      }
      xml = adapterIntrospectionXml(comps);
    } else if (const auto dev = m_manager.getDevice(p)) {
      xml = deviceIntrospectionXml(dev->battery.present, dev->audio.present());
    } else {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Unknown object path");
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
    const char* xmlPtr = xml.c_str();
    if (reply != nullptr
        && ::dbus_message_append_args(reply.get(), DBUS_TYPE_STRING, &xmlPtr, DBUS_TYPE_INVALID) != 0) {
      sendMessage(reply.get());
    }
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleObjectManager(DBusMessage* msg, const char* method) const {
    if (std::string_view(method) != "GetManagedObjects") {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown ObjectManager method");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    const auto snap = m_manager.snapshot();
    const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
    if (reply == nullptr) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    DBusMessageIter iter{};
    ::dbus_message_iter_init_append(reply.get(), &iter);
    if (!appendManagedObjects(&iter, snap.adapters, snap.devices)) {
      sendDbusErrorReply(msg, DBUS_ERROR_NO_MEMORY, "Failed to encode managed objects");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    sendMessage(reply.get());
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleAgentManager(DBusMessage* msg, const char* method) const {
    const char* senderPtr = ::dbus_message_get_sender(msg);
    const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
    if (const auto auth = m_auth.authorize(sender, kActionAgentRegister); !auth.has_value()) {
      sendErrorReply(msg, auth.error());
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const std::string_view m(method);
    UniqueDbusError err;
    if (m == "RegisterAgent") {
      const char* agentPath = nullptr;
      const char* cap = nullptr;
      if (::dbus_message_get_args(
              msg, &err.err, DBUS_TYPE_OBJECT_PATH, &agentPath, DBUS_TYPE_STRING, &cap, DBUS_TYPE_INVALID
          )
          == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path, string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(
          msg, m_agents.registerAgent(sender, agentPath != nullptr ? agentPath : "", cap != nullptr ? cap : "")
      );
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "UnregisterAgent") {
      const char* agentPath = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_OBJECT_PATH, &agentPath, DBUS_TYPE_INVALID) == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_agents.unregisterAgent(sender, agentPath != nullptr ? agentPath : ""));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "RequestDefaultAgent") {
      const char* agentPath = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_OBJECT_PATH, &agentPath, DBUS_TYPE_INVALID) == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_agents.requestDefaultAgent(agentPath != nullptr ? agentPath : ""));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown AgentManager1 method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleProfileManager(DBusMessage* msg, const char* method) const {
    const char* senderPtr = ::dbus_message_get_sender(msg);
    const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
    if (const auto auth = m_auth.authorize(sender, kActionAgentRegister); !auth.has_value()) {
      sendErrorReply(msg, auth.error());
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const std::string_view m(method);
    if (m == "RegisterProfile") {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) == 0 || ::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_OBJECT_PATH) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path, string, dict)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const char* ppath = nullptr;
      ::dbus_message_iter_get_basic(&it, &ppath);
      ::dbus_message_iter_next(&it);
      if (::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected UUID string");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const char* uuid = nullptr;
      ::dbus_message_iter_get_basic(&it, &uuid);
      ::dbus_message_iter_next(&it);
      auto prof = decodeProfileRegistration(sender, ppath != nullptr ? ppath : "", uuid != nullptr ? uuid : "", &it);
      if (!prof.has_value()) {
        sendErrorReply(msg, prof.error());
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_agents.registerProfile(*prof));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "UnregisterProfile") {
      UniqueDbusError err;
      const char* ppath = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_OBJECT_PATH, &ppath, DBUS_TYPE_INVALID) == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_agents.unregisterProfile(sender, ppath != nullptr ? ppath : ""));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown ProfileManager1 method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleProperties(DBusMessage* msg, const char* path, const char* method) const {
    const std::string_view m(method);
    const std::string_view p(path);
    const auto adapter = m_manager.getAdapter(p);
    const auto dev = m_manager.getDevice(p);
    if (!adapter.has_value() && !dev.has_value()) {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Unknown object path");
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "GetAll") {
      UniqueDbusError err;
      const char* iface = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID) == 0
          || iface == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const std::string_view ifaceSv(iface);
      const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
      DBusMessageIter it{};
      ::dbus_message_iter_init_append(reply.get(), &it);
      bool encoded = false;
      if (adapter.has_value() && ifaceSv == kAdapterInterface) {
        encoded = appendAdapterPropertiesDict(&it, *adapter);
      } else if (dev.has_value() && ifaceSv == kDeviceInterface) {
        encoded = appendDevicePropertiesDict(&it, *dev);
      } else if (dev.has_value() && ifaceSv == kBatteryInterface && dev->battery.present) {
        encoded = appendBatteryPropertiesDict(&it, dev->battery);
      } else if (dev.has_value() && ifaceSv == kAudioInterface && dev->audio.present()) {
        encoded = appendAudioPropertiesDict(&it, dev->audio);
      } else {
        sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_INTERFACE, "Unknown interface");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      if (encoded) {
        sendMessage(reply.get());
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "Get") {
      UniqueDbusError err;
      const char* iface = nullptr;
      const char* propName = nullptr;
      if (::dbus_message_get_args(
              msg, &err.err, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &propName, DBUS_TYPE_INVALID
          ) == 0
          || iface == nullptr
          || propName == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string, string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const std::string_view ifaceSv(iface);
      Result<PropertyValue> val = makeError(BluezError::InvalidArguments, "Unknown interface");
      if (adapter.has_value() && ifaceSv == kAdapterInterface) {
        val = getAdapterPropertyValue(*adapter, propName);
      } else if (dev.has_value() && ifaceSv == kDeviceInterface) {
        val = getDevicePropertyValue(*dev, propName);
      } else if (dev.has_value() && ifaceSv == kBatteryInterface) {
        val = getBatteryPropertyValue(dev->battery, propName);
      } else if (dev.has_value() && ifaceSv == kAudioInterface) {
        val = getAudioPropertyValue(dev->audio, propName);
      } else {
        sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_INTERFACE, "Unknown interface");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      if (!val.has_value()) {
        sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_PROPERTY, val.error().message.c_str());
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
      DBusMessageIter it{};
      ::dbus_message_iter_init_append(reply.get(), &it);
      if (appendPropertyValue(&it, *val)) {
        sendMessage(reply.get());
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "Set") {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) == 0 || ::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string, string, variant)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const char* iface = nullptr;
      ::dbus_message_iter_get_basic(&it, &iface);
      ::dbus_message_iter_next(&it);
      if (::dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected property name string");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const char* propName = nullptr;
      ::dbus_message_iter_get_basic(&it, &propName);
      ::dbus_message_iter_next(&it);
      const auto val = readVariantPropertyValue(&it);
      if (iface == nullptr || propName == nullptr || !val.has_value()) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Invalid variant property value");
        return DBUS_HANDLER_RESULT_HANDLED;
      }

      const char* senderPtr = ::dbus_message_get_sender(msg);
      const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
      const char* actionId = adapter.has_value() ? kActionAdapterControl : kActionDeviceManage;
      if (const auto auth = m_auth.authorize(sender, actionId); !auth.has_value()) {
        sendErrorReply(msg, auth.error());
        return DBUS_HANDLER_RESULT_HANDLED;
      }

      const std::string_view ifaceSv(iface);
      if (adapter.has_value() && ifaceSv == kAdapterInterface) {
        sendAsyncResult(msg, m_manager.setAdapterProperty(p, propName, *val, currentTimeMs()));
      } else if (dev.has_value() && ifaceSv == kDeviceInterface) {
        sendAsyncResult(msg, m_manager.setDeviceProperty(p, propName, *val));
      } else {
        sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_INTERFACE, "Unknown or read-only interface");
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown Properties method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleAdapter(DBusMessage* msg, const char* path, const char* method) const {
    const std::string_view m(method);
    if (!m_manager.getAdapter(path).has_value()) {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Adapter not found");
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "GetDiscoveryFilters") {
      const auto filters = BluetoothManager::supportedDiscoveryFilters();
      std::vector<const char*> ptrs;
      ptrs.reserve(filters.size());
      for (const auto& f : filters) {
        ptrs.push_back(f.c_str());
      }
      const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
      const char** arr = ptrs.data();
      const int len = static_cast<int>(ptrs.size());
      if (reply != nullptr
          && ::dbus_message_append_args(reply.get(), DBUS_TYPE_ARRAY, DBUS_TYPE_STRING, &arr, len, DBUS_TYPE_INVALID)
              != 0) {
        sendMessage(reply.get());
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const char* senderPtr = ::dbus_message_get_sender(msg);
    const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
    if (const auto auth = m_auth.authorize(sender, kActionAdapterControl); !auth.has_value()) {
      sendErrorReply(msg, auth.error());
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "StartDiscovery") {
      sendAsyncResult(msg, m_manager.startDiscovery(path, sender));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "StopDiscovery") {
      sendAsyncResult(msg, m_manager.stopDiscovery(path, sender));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "SetDiscoveryFilter") {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected discovery filter dict");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      auto f = decodeDiscoveryFilter(&it);
      if (!f.has_value()) {
        sendErrorReply(msg, f.error());
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_manager.setDiscoveryFilter(path, sender, *f));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "RemoveDevice") {
      UniqueDbusError err;
      const char* devPath = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_OBJECT_PATH, &devPath, DBUS_TYPE_INVALID) == 0
          || devPath == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (object_path)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_manager.removeDevice(path, devPath));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "ConnectDevice") {
      DBusMessageIter it{};
      if (::dbus_message_iter_init(msg, &it) == 0) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected properties dict");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      auto parsed = decodeConnectDeviceDict(&it);
      if (!parsed.has_value()) {
        sendErrorReply(msg, parsed.error());
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      auto res = m_manager.connectDevice(path, parsed->first, parsed->second);
      if (!res.has_value()) {
        sendErrorReply(msg, res.error());
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      const UniqueDbusMessage reply(::dbus_message_new_method_return(msg));
      const char* objPath = res->c_str();
      if (reply != nullptr
          && ::dbus_message_append_args(reply.get(), DBUS_TYPE_OBJECT_PATH, &objPath, DBUS_TYPE_INVALID) != 0) {
        sendMessage(reply.get());
      }
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown Adapter1 method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleDevice(DBusMessage* msg, const char* path, const char* method) {
    const std::string_view m(method);
    if (!m_manager.getDevice(path).has_value()) {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Device not found");
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const char* senderPtr = ::dbus_message_get_sender(msg);
    const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
    if (const auto auth = m_auth.authorize(sender, kActionDeviceManage); !auth.has_value()) {
      sendErrorReply(msg, auth.error());
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    auto makeSharedReq = [msg] {
      ::dbus_message_ref(msg);
      return std::shared_ptr<DBusMessage>(msg, DbusMessageUnref{});
    };

    if (m == "Connect") {
      auto reqPtr = makeSharedReq();
      m_manager.connectDeviceAsync(path, [this, reqPtr](Result<void> res) { sendAsyncResult(reqPtr.get(), res); });
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "Disconnect") {
      sendAsyncResult(msg, m_manager.disconnectDevice(path));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "ConnectProfile") {
      UniqueDbusError err;
      const char* uuid = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID) == 0 || uuid == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      auto reqPtr = makeSharedReq();
      m_manager.connectProfileAsync(path, uuid, [this, reqPtr](Result<void> res) {
        sendAsyncResult(reqPtr.get(), res);
      });
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "DisconnectProfile") {
      UniqueDbusError err;
      const char* uuid = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_STRING, &uuid, DBUS_TYPE_INVALID) == 0 || uuid == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_manager.disconnectProfile(path, uuid));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "Pair") {
      auto reqPtr = makeSharedReq();
      m_manager.pairDeviceAsync(path, sender, [this, reqPtr](Result<void> res) { sendAsyncResult(reqPtr.get(), res); });
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "CancelPairing") {
      sendAsyncResult(msg, m_manager.cancelPairing(path));
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown Device1 method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  DBusHandlerResult DbusService::handleAudio(DBusMessage* msg, const char* path, const char* method) {
    const std::string_view m(method);
    if (!m_manager.getDevice(path).has_value()) {
      sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_OBJECT, "Device not found");
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    const char* senderPtr = ::dbus_message_get_sender(msg);
    const std::string_view sender(senderPtr != nullptr ? senderPtr : "");
    if (const auto auth = m_auth.authorize(sender, kActionDeviceManage); !auth.has_value()) {
      sendErrorReply(msg, auth.error());
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (m == "SetProfile") {
      UniqueDbusError err;
      const char* profile = nullptr;
      if (::dbus_message_get_args(msg, &err.err, DBUS_TYPE_STRING, &profile, DBUS_TYPE_INVALID) == 0
          || profile == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_manager.setAudioProfile(path, profile));
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (m == "SetCodec") {
      UniqueDbusError err;
      const char* codec = nullptr;
      const char* quality = nullptr;
      if (::dbus_message_get_args(
              msg, &err.err, DBUS_TYPE_STRING, &codec, DBUS_TYPE_STRING, &quality, DBUS_TYPE_INVALID
          ) == 0
          || codec == nullptr
          || quality == nullptr) {
        sendDbusErrorReply(msg, DBUS_ERROR_INVALID_ARGS, "Expected (string, string)");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      sendAsyncResult(msg, m_manager.setAudioCodec(path, codec, quality));
      return DBUS_HANDLER_RESULT_HANDLED;
    }

    sendDbusErrorReply(msg, DBUS_ERROR_UNKNOWN_METHOD, "Unknown Audio1 method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  void DbusService::emitPropertiesChanged(
      const std::string& path, const char* iface, const AdapterState* adapter, const DeviceState* dev,
      const BatteryState* battery, const AudioState* audio, const std::vector<std::string>& changed
  ) const {
    if (m_conn == nullptr) {
      return;
    }
    const UniqueDbusMessage sig(::dbus_message_new_signal(path.c_str(), kPropertiesInterface, "PropertiesChanged"));
    if (sig == nullptr) {
      return;
    }
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(sig.get(), &it);
    bool ok = ::dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface) != 0;
    if (adapter != nullptr) {
      ok = ok && appendAdapterChangedDict(&it, *adapter, changed);
    } else if (battery != nullptr) {
      ok = ok && appendBatteryChangedDict(&it, *battery, changed);
    } else if (audio != nullptr) {
      ok = ok && appendAudioChangedDict(&it, *audio, changed);
    } else if (dev != nullptr) {
      ok = ok && appendDeviceChangedDict(&it, *dev, changed);
    } else {
      return;
    }
    DBusMessageIter inv{};
    ok = ok && ::dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &inv) != 0;
    ok = ok && ::dbus_message_iter_close_container(&it, &inv) != 0;
    if (ok) {
      sendMessage(sig.get());
    }
  }

  void DbusService::emitInterfacesAdded(
      const std::string& path, ManagerEventKind kind, const AdapterState* adapter, const DeviceState* dev
  ) const {
    if (m_conn == nullptr) {
      return;
    }
    const UniqueDbusMessage sig(::dbus_message_new_signal("/", kObjectManagerInterface, "InterfacesAdded"));
    if (sig == nullptr) {
      return;
    }
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(sig.get(), &it);
    const char* pathPtr = path.c_str();
    bool ok = ::dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &pathPtr) != 0;
    if (kind == ManagerEventKind::AdapterAdded && adapter != nullptr) {
      ok = ok && appendInterfacesAddedAdapter(&it, *adapter);
    } else if (kind == ManagerEventKind::DeviceAdded && dev != nullptr) {
      ok = ok && appendInterfacesAddedDevice(&it, *dev);
    } else if (kind == ManagerEventKind::BatteryAdded && dev != nullptr) {
      ok = ok && appendInterfacesAddedBattery(&it, *dev);
    } else if (kind == ManagerEventKind::AudioAdded && dev != nullptr) {
      ok = ok && appendInterfacesAddedAudio(&it, *dev);
    } else {
      return;
    }
    if (ok) {
      sendMessage(sig.get());
    }
  }

  void DbusService::emitInterfacesRemoved(const std::string& path, const std::vector<std::string>& interfaces) const {
    if (m_conn == nullptr) {
      return;
    }
    const UniqueDbusMessage sig(::dbus_message_new_signal("/", kObjectManagerInterface, "InterfacesRemoved"));
    if (sig == nullptr) {
      return;
    }
    DBusMessageIter it{};
    ::dbus_message_iter_init_append(sig.get(), &it);
    const char* pathPtr = path.c_str();
    bool ok = ::dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &pathPtr) != 0;
    DBusMessageIter arr{};
    ok = ok && ::dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &arr) != 0;
    for (const auto& iface : interfaces) {
      const char* s = iface.c_str();
      ok = ok && ::dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &s) != 0;
    }
    ok = ok && ::dbus_message_iter_close_container(&it, &arr) != 0;
    if (ok) {
      sendMessage(sig.get());
    }
  }

  void DbusService::notify(const ManagerEvent& event) {
    if (m_conn == nullptr) {
      return;
    }
    switch (event.kind) {
    case ManagerEventKind::AdapterAdded:
      if (event.adapter.has_value()) {
        emitInterfacesAdded(event.objectPath, ManagerEventKind::AdapterAdded, &*event.adapter, nullptr);
      }
      break;
    case ManagerEventKind::AdapterRemoved:
      emitInterfacesRemoved(event.objectPath, {kAdapterInterface});
      break;
    case ManagerEventKind::AdapterPropertiesChanged:
      if (event.adapter.has_value()) {
        emitPropertiesChanged(
            event.objectPath, kAdapterInterface, &*event.adapter, nullptr, nullptr, nullptr, event.changedProperties
        );
      }
      break;
    case ManagerEventKind::DeviceAdded:
      if (event.device.has_value()) {
        emitInterfacesAdded(event.objectPath, ManagerEventKind::DeviceAdded, nullptr, &*event.device);
      }
      break;
    case ManagerEventKind::DeviceRemoved: {
      std::vector<std::string> ifaces{kDeviceInterface};
      if (event.device.has_value() && event.device->battery.present) {
        ifaces.emplace_back(kBatteryInterface);
      }
      if (event.device.has_value() && event.device->audio.present()) {
        ifaces.emplace_back(kAudioInterface);
      }
      emitInterfacesRemoved(event.objectPath, ifaces);
      break;
    }
    case ManagerEventKind::DevicePropertiesChanged:
      if (event.device.has_value()) {
        emitPropertiesChanged(
            event.objectPath, kDeviceInterface, nullptr, &*event.device, nullptr, nullptr, event.changedProperties
        );
      }
      break;
    case ManagerEventKind::BatteryAdded:
      if (event.device.has_value()) {
        emitInterfacesAdded(event.objectPath, ManagerEventKind::BatteryAdded, nullptr, &*event.device);
      }
      break;
    case ManagerEventKind::BatteryRemoved:
      emitInterfacesRemoved(event.objectPath, {kBatteryInterface});
      break;
    case ManagerEventKind::BatteryPropertiesChanged:
      if (event.device.has_value()) {
        emitPropertiesChanged(
            event.objectPath, kBatteryInterface, nullptr, &*event.device, &event.device->battery, nullptr,
            event.changedProperties
        );
      }
      break;
    case ManagerEventKind::AudioAdded:
      if (event.device.has_value()) {
        emitInterfacesAdded(event.objectPath, ManagerEventKind::AudioAdded, nullptr, &*event.device);
      }
      break;
    case ManagerEventKind::AudioRemoved:
      emitInterfacesRemoved(event.objectPath, {kAudioInterface});
      break;
    case ManagerEventKind::AudioPropertiesChanged:
      if (event.device.has_value()) {
        emitPropertiesChanged(
            event.objectPath, kAudioInterface, nullptr, &*event.device, nullptr, &event.device->audio,
            event.changedProperties
        );
      }
      break;
    }
  }

} // namespace bsdbluezd::dbus

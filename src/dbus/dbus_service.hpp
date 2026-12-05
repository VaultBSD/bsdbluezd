/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"

#include <cstdint>
#include <dbus/dbus.h>
#include <string>

namespace bsdbluezd::dbus {

  class DbusService final : public IEventNotifier {
  public:
    DbusService(BluetoothManager& manager, AgentRegistry& agents, IAuthPolicy& auth) noexcept;
    ~DbusService() override;

    DbusService(const DbusService&) = delete;
    DbusService& operator=(const DbusService&) = delete;
    DbusService(DbusService&&) = delete;
    DbusService& operator=(DbusService&&) = delete;

    [[nodiscard]] Result<void> attach(DBusConnection* conn, std::string serviceName = "org.bluez");
    void detach() noexcept;

    [[nodiscard]] DBusHandlerResult handleMessage(DBusMessage* msg);
    void notify(const ManagerEvent& event) override;
    void setNowMsProvider(std::uint64_t nowMs) noexcept { m_nowMs = nowMs; }

  private:
    static DBusHandlerResult dbusFilterTrampoline(DBusConnection* conn, DBusMessage* msg, void* userData);
    static DBusHandlerResult dbusMessageTrampoline(DBusConnection* conn, DBusMessage* msg, void* userData);

    void sendMessage(DBusMessage* msg) const noexcept;
    void sendErrorReply(DBusMessage* req, const Error& err) const;
    void sendDbusErrorReply(DBusMessage* req, const char* errorName, const char* msgText) const;
    void sendEmptyReply(DBusMessage* req) const;
    void sendAsyncResult(DBusMessage* req, const Result<void>& res) const;

    DBusHandlerResult handlePeer(DBusMessage* msg, const char* method) const;
    DBusHandlerResult handleIntrospect(DBusMessage* msg, const char* path) const;
    DBusHandlerResult handleObjectManager(DBusMessage* msg, const char* method) const;
    DBusHandlerResult handleAgentManager(DBusMessage* msg, const char* method) const;
    DBusHandlerResult handleProfileManager(DBusMessage* msg, const char* method) const;
    DBusHandlerResult handleProperties(DBusMessage* msg, const char* path, const char* method) const;
    DBusHandlerResult handleAdapter(DBusMessage* msg, const char* path, const char* method) const;
    DBusHandlerResult handleDevice(DBusMessage* msg, const char* path, const char* method);
    DBusHandlerResult handleAudio(DBusMessage* msg, const char* path, const char* method);

    void emitPropertiesChanged(
        const std::string& path, const char* iface, const AdapterState* adapter, const DeviceState* dev,
        const BatteryState* battery, const AudioState* audio, const std::vector<std::string>& changed
    ) const;
    void emitInterfacesAdded(
        const std::string& path, ManagerEventKind kind, const AdapterState* adapter, const DeviceState* dev
    ) const;
    void emitInterfacesRemoved(const std::string& path, const std::vector<std::string>& interfaces) const;

    [[nodiscard]] std::uint64_t currentTimeMs() const noexcept;

    BluetoothManager& m_manager;
    AgentRegistry& m_agents;
    IAuthPolicy& m_auth;
    DBusConnection* m_conn = nullptr;
    std::string m_serviceName = "org.bluez";
    bool m_filterAdded = false;
    bool m_fallbackRegistered = false;
    std::uint64_t m_nowMs = 0;
  };

} // namespace bsdbluezd::dbus

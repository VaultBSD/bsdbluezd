/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <dbus/dbus.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd::dbus {

  inline constexpr const char* kObjectManagerInterface = "org.freedesktop.DBus.ObjectManager";
  inline constexpr const char* kPropertiesInterface = "org.freedesktop.DBus.Properties";
  inline constexpr const char* kIntrospectableInterface = "org.freedesktop.DBus.Introspectable";
  inline constexpr const char* kPeerInterface = "org.freedesktop.DBus.Peer";
  inline constexpr const char* kAgentManagerInterface = "org.bluez.AgentManager1";
  inline constexpr const char* kProfileManagerInterface = "org.bluez.ProfileManager1";
  inline constexpr const char* kAdapterInterface = "org.bluez.Adapter1";
  inline constexpr const char* kDeviceInterface = "org.bluez.Device1";
  inline constexpr const char* kBatteryInterface = "org.bluez.Battery1";
  inline constexpr const char* kAudioInterface = "org.vaultbsd.bsdbluezd.Audio1";
  inline constexpr const char* kAgentInterface = "org.bluez.Agent1";

  [[nodiscard]] bool appendVariantBool(DBusMessageIter* iter, bool v);
  [[nodiscard]] bool appendVariantUint8(DBusMessageIter* iter, std::uint8_t v);
  [[nodiscard]] bool appendVariantInt16(DBusMessageIter* iter, std::int16_t v);
  [[nodiscard]] bool appendVariantUint16(DBusMessageIter* iter, std::uint16_t v);
  [[nodiscard]] bool appendVariantUint32(DBusMessageIter* iter, std::uint32_t v);
  [[nodiscard]] bool appendVariantString(DBusMessageIter* iter, const char* v);
  [[nodiscard]] bool appendVariantObjectPath(DBusMessageIter* iter, const char* v);
  [[nodiscard]] bool appendVariantStringArray(DBusMessageIter* iter, const std::vector<std::string>& arr);
  [[nodiscard]] bool appendPropertyValue(DBusMessageIter* iter, const PropertyValue& val);

  [[nodiscard]] std::optional<PropertyValue> readVariantPropertyValue(DBusMessageIter* variantIter);

  [[nodiscard]] Result<PropertyValue> getAdapterPropertyValue(const AdapterState& adapter, std::string_view name);
  [[nodiscard]] Result<PropertyValue> getDevicePropertyValue(const DeviceState& dev, std::string_view name);
  [[nodiscard]] Result<PropertyValue> getBatteryPropertyValue(const BatteryState& battery, std::string_view name);
  [[nodiscard]] Result<PropertyValue> getAudioPropertyValue(const AudioState& audio, std::string_view name);

  [[nodiscard]] bool appendAdapterPropertiesDict(DBusMessageIter* iter, const AdapterState& adapter);
  [[nodiscard]] bool appendDevicePropertiesDict(DBusMessageIter* iter, const DeviceState& dev);
  [[nodiscard]] bool appendBatteryPropertiesDict(DBusMessageIter* iter, const BatteryState& battery);
  [[nodiscard]] bool appendAudioPropertiesDict(DBusMessageIter* iter, const AudioState& audio);

  [[nodiscard]] bool
  appendAdapterChangedDict(DBusMessageIter* iter, const AdapterState& adapter, const std::vector<std::string>& names);
  [[nodiscard]] bool
  appendDeviceChangedDict(DBusMessageIter* iter, const DeviceState& dev, const std::vector<std::string>& names);
  [[nodiscard]] bool
  appendBatteryChangedDict(DBusMessageIter* iter, const BatteryState& battery, const std::vector<std::string>& names);
  [[nodiscard]] bool
  appendAudioChangedDict(DBusMessageIter* iter, const AudioState& audio, const std::vector<std::string>& names);

  [[nodiscard]] bool appendManagedObjects(
      DBusMessageIter* iter, const std::vector<AdapterState>& adapters, const std::vector<DeviceState>& devices
  );
  [[nodiscard]] bool appendInterfacesAddedAdapter(DBusMessageIter* iter, const AdapterState& adapter);
  [[nodiscard]] bool appendInterfacesAddedDevice(DBusMessageIter* iter, const DeviceState& dev);
  [[nodiscard]] bool appendInterfacesAddedBattery(DBusMessageIter* iter, const DeviceState& dev);
  [[nodiscard]] bool appendInterfacesAddedAudio(DBusMessageIter* iter, const DeviceState& dev);

  [[nodiscard]] Result<DiscoveryFilter> decodeDiscoveryFilter(DBusMessageIter* dictIter);
  [[nodiscard]] Result<std::pair<BdAddr, AddressType>> decodeConnectDeviceDict(DBusMessageIter* dictIter);
  [[nodiscard]] Result<ProfileRegistration> decodeProfileRegistration(
      std::string_view owner, std::string_view objectPath, std::string_view uuid, DBusMessageIter* dictIter
  );

} // namespace bsdbluezd::dbus

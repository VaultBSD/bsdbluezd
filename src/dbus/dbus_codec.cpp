/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus/dbus_codec.hpp"

#include "bsdbluezd/types.hpp"

#include <array>
#include <cstdint>
#include <dbus/dbus.h>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd::dbus {

  namespace {

    [[nodiscard]] bool appendDictEntry(DBusMessageIter* dictIter, const char* key, const PropertyValue& val) {
      DBusMessageIter entry{};
      if (::dbus_message_iter_open_container(dictIter, DBUS_TYPE_DICT_ENTRY, nullptr, &entry) == 0) {
        return false;
      }
      bool ok = ::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key) != 0;
      ok = ok && appendPropertyValue(&entry, val);
      return ::dbus_message_iter_close_container(dictIter, &entry) != 0 && ok;
    }

    template <typename T>
    [[nodiscard]] bool appendBasicVariant(DBusMessageIter* iter, const char* sig, int dbusType, T value) {
      DBusMessageIter var{};
      if (::dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, sig, &var) == 0) {
        return false;
      }
      const bool ok = ::dbus_message_iter_append_basic(&var, dbusType, &value) != 0;
      return ::dbus_message_iter_close_container(iter, &var) != 0 && ok;
    }

    [[nodiscard]] Result<void> forEachDictVariantEntry(
        DBusMessageIter* dictIter, const std::function<Result<void>(std::string_view, const PropertyValue&)>& visitor
    ) {
      if (dictIter == nullptr || ::dbus_message_iter_get_arg_type(dictIter) != DBUS_TYPE_ARRAY) {
        return makeError(BluezError::InvalidArguments, "expected dictionary argument");
      }
      DBusMessageIter entry{};
      ::dbus_message_iter_recurse(dictIter, &entry);
      while (::dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter kv{};
        ::dbus_message_iter_recurse(&entry, &kv);
        if (::dbus_message_iter_get_arg_type(&kv) != DBUS_TYPE_STRING) {
          return makeError(BluezError::InvalidArguments, "expected string dictionary key");
        }
        const char* key = nullptr;
        ::dbus_message_iter_get_basic(&kv, &key);
        ::dbus_message_iter_next(&kv);
        const auto val = readVariantPropertyValue(&kv);
        if (!val.has_value() || key == nullptr) {
          return makeError(BluezError::InvalidArguments, "invalid variant dictionary value");
        }
        if (auto r = visitor(std::string_view(key), *val); !r.has_value()) {
          return r;
        }
        ::dbus_message_iter_next(&entry);
      }
      return {};
    }

  } // namespace

  bool appendVariantBool(DBusMessageIter* iter, bool v) {
    const dbus_bool_t bv = v ? TRUE : FALSE;
    return appendBasicVariant(iter, DBUS_TYPE_BOOLEAN_AS_STRING, DBUS_TYPE_BOOLEAN, bv);
  }

  bool appendVariantUint8(DBusMessageIter* iter, std::uint8_t v) {
    return appendBasicVariant(iter, DBUS_TYPE_BYTE_AS_STRING, DBUS_TYPE_BYTE, v);
  }

  bool appendVariantInt16(DBusMessageIter* iter, std::int16_t v) {
    return appendBasicVariant(iter, DBUS_TYPE_INT16_AS_STRING, DBUS_TYPE_INT16, static_cast<dbus_int16_t>(v));
  }

  bool appendVariantUint16(DBusMessageIter* iter, std::uint16_t v) {
    return appendBasicVariant(iter, DBUS_TYPE_UINT16_AS_STRING, DBUS_TYPE_UINT16, static_cast<dbus_uint16_t>(v));
  }

  bool appendVariantUint32(DBusMessageIter* iter, std::uint32_t v) {
    return appendBasicVariant(iter, DBUS_TYPE_UINT32_AS_STRING, DBUS_TYPE_UINT32, static_cast<dbus_uint32_t>(v));
  }

  bool appendVariantString(DBusMessageIter* iter, const char* v) {
    return appendBasicVariant(iter, DBUS_TYPE_STRING_AS_STRING, DBUS_TYPE_STRING, v);
  }

  bool appendVariantObjectPath(DBusMessageIter* iter, const char* v) {
    return appendBasicVariant(iter, DBUS_TYPE_OBJECT_PATH_AS_STRING, DBUS_TYPE_OBJECT_PATH, v);
  }

  bool appendVariantStringArray(DBusMessageIter* iter, const std::vector<std::string>& arr) {
    DBusMessageIter var{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_VARIANT, "as", &var) == 0) {
      return false;
    }
    DBusMessageIter sub{};
    if (::dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING_AS_STRING, &sub) == 0) {
      ::dbus_message_iter_close_container(iter, &var);
      return false;
    }
    bool ok = true;
    for (const auto& s : arr) {
      const char* ptr = s.c_str();
      ok = ok && ::dbus_message_iter_append_basic(&sub, DBUS_TYPE_STRING, &ptr) != 0;
    }
    const bool closedSub = ::dbus_message_iter_close_container(&var, &sub) != 0;
    const bool closedVar = ::dbus_message_iter_close_container(iter, &var) != 0;
    return ok && closedSub && closedVar;
  }

  bool appendPropertyValue(DBusMessageIter* iter, const PropertyValue& val) {
    switch (val.kind) {
    case PropertyValueKind::Bool:
      return appendVariantBool(iter, val.boolVal);
    case PropertyValueKind::Uint8:
      return appendVariantUint8(iter, val.u8Val);
    case PropertyValueKind::Int16:
      return appendVariantInt16(iter, val.i16Val);
    case PropertyValueKind::Uint16:
      return appendVariantUint16(iter, val.u16Val);
    case PropertyValueKind::Uint32:
      return appendVariantUint32(iter, val.u32Val);
    case PropertyValueKind::String:
      return appendVariantString(iter, val.strVal.c_str());
    case PropertyValueKind::ObjectPath:
      return appendVariantObjectPath(iter, val.strVal.c_str());
    case PropertyValueKind::StringArray:
      return appendVariantStringArray(iter, val.strArrayVal);
    }
    return false;
  }

  std::optional<PropertyValue> readVariantPropertyValue(DBusMessageIter* variantIter) {
    if (variantIter == nullptr || ::dbus_message_iter_get_arg_type(variantIter) != DBUS_TYPE_VARIANT) {
      return std::nullopt;
    }
    DBusMessageIter inner{};
    ::dbus_message_iter_recurse(variantIter, &inner);
    const int argType = ::dbus_message_iter_get_arg_type(&inner);
    switch (argType) {
    case DBUS_TYPE_BOOLEAN: {
      dbus_bool_t bv = FALSE;
      ::dbus_message_iter_get_basic(&inner, &bv);
      return PropertyValue::fromBool(bv != FALSE);
    }
    case DBUS_TYPE_BYTE: {
      std::uint8_t v = 0U;
      ::dbus_message_iter_get_basic(&inner, &v);
      return PropertyValue::fromUint8(v);
    }
    case DBUS_TYPE_INT16: {
      dbus_int16_t v = 0;
      ::dbus_message_iter_get_basic(&inner, &v);
      return PropertyValue::fromInt16(v);
    }
    case DBUS_TYPE_UINT16: {
      dbus_uint16_t v = 0U;
      ::dbus_message_iter_get_basic(&inner, &v);
      return PropertyValue::fromUint16(v);
    }
    case DBUS_TYPE_UINT32: {
      dbus_uint32_t v = 0U;
      ::dbus_message_iter_get_basic(&inner, &v);
      return PropertyValue::fromUint32(v);
    }
    case DBUS_TYPE_STRING: {
      const char* s = nullptr;
      ::dbus_message_iter_get_basic(&inner, &s);
      return PropertyValue::fromString(s != nullptr ? s : "");
    }
    case DBUS_TYPE_OBJECT_PATH: {
      const char* s = nullptr;
      ::dbus_message_iter_get_basic(&inner, &s);
      return PropertyValue::fromObjectPath(s != nullptr ? s : "");
    }
    case DBUS_TYPE_ARRAY: {
      if (::dbus_message_iter_get_element_type(&inner) != DBUS_TYPE_STRING) {
        return std::nullopt;
      }
      std::vector<std::string> items;
      DBusMessageIter arrIt{};
      ::dbus_message_iter_recurse(&inner, &arrIt);
      while (::dbus_message_iter_get_arg_type(&arrIt) == DBUS_TYPE_STRING) {
        const char* item = nullptr;
        ::dbus_message_iter_get_basic(&arrIt, &item);
        if (item != nullptr) {
          items.emplace_back(item);
        }
        ::dbus_message_iter_next(&arrIt);
      }
      return PropertyValue::fromStringArray(std::move(items));
    }
    default:
      return std::nullopt;
    }
  }

  Result<PropertyValue> getAdapterPropertyValue(const AdapterState& adapter, std::string_view name) {
    if (name == "Address") {
      return PropertyValue::fromString(adapter.address.toString());
    }
    if (name == "AddressType") {
      return PropertyValue::fromString(addressTypeToString(adapter.addressType));
    }
    if (name == "Name") {
      return PropertyValue::fromString(adapter.name);
    }
    if (name == "Alias") {
      return PropertyValue::fromString(adapter.alias);
    }
    if (name == "Class") {
      return PropertyValue::fromUint32(adapter.deviceClass);
    }
    if (name == "Powered") {
      return PropertyValue::fromBool(adapter.powered);
    }
    if (name == "PowerState") {
      return PropertyValue::fromString(powerStateToString(adapter.powerState));
    }
    if (name == "Discoverable") {
      return PropertyValue::fromBool(adapter.discoverable);
    }
    if (name == "DiscoverableTimeout") {
      return PropertyValue::fromUint32(adapter.discoverableTimeout);
    }
    if (name == "Pairable") {
      return PropertyValue::fromBool(adapter.pairable);
    }
    if (name == "PairableTimeout") {
      return PropertyValue::fromUint32(adapter.pairableTimeout);
    }
    if (name == "Discovering") {
      return PropertyValue::fromBool(adapter.discovering);
    }
    if (name == "UUIDs") {
      return PropertyValue::fromStringArray(adapter.uuids);
    }
    if (name == "Modalias") {
      return PropertyValue::fromString(adapter.modalias);
    }
    if (name == "Roles") {
      return PropertyValue::fromStringArray(adapter.roles);
    }
    return makeError(BluezError::InvalidArguments, "unknown Adapter1 property: " + std::string(name));
  }

  Result<PropertyValue> getDevicePropertyValue(const DeviceState& dev, std::string_view name) {
    if (name == "Address") {
      return PropertyValue::fromString(dev.address.toString());
    }
    if (name == "AddressType") {
      return PropertyValue::fromString(addressTypeToString(dev.addressType));
    }
    if (name == "Name") {
      return PropertyValue::fromString(dev.name.empty() ? dev.alias : dev.name);
    }
    if (name == "Alias") {
      return PropertyValue::fromString(dev.alias.empty() ? dev.address.toString() : dev.alias);
    }
    if (name == "Class") {
      return PropertyValue::fromUint32(dev.deviceClass);
    }
    if (name == "Appearance") {
      return PropertyValue::fromUint16(dev.appearance);
    }
    if (name == "Icon") {
      return PropertyValue::fromString(dev.icon);
    }
    if (name == "Paired") {
      return PropertyValue::fromBool(dev.paired);
    }
    if (name == "Bonded") {
      return PropertyValue::fromBool(dev.bonded);
    }
    if (name == "Trusted") {
      return PropertyValue::fromBool(dev.trusted);
    }
    if (name == "Blocked") {
      return PropertyValue::fromBool(dev.blocked);
    }
    if (name == "LegacyPairing") {
      return PropertyValue::fromBool(dev.legacyPairing);
    }
    if (name == "Connected") {
      return PropertyValue::fromBool(dev.connected);
    }
    if (name == "UUIDs") {
      return PropertyValue::fromStringArray(dev.uuids);
    }
    if (name == "Modalias") {
      if (!dev.modalias.empty()) {
        return PropertyValue::fromString(dev.modalias);
      }
      if (dev.vendorId != 0U) {
        static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                      '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
        auto pushU16Hex = [&](std::string& s, std::uint16_t v) {
          s.push_back(kHex[(static_cast<unsigned>(v) >> 12U) & 0x0FU]);
          s.push_back(kHex[(static_cast<unsigned>(v) >> 8U) & 0x0FU]);
          s.push_back(kHex[(static_cast<unsigned>(v) >> 4U) & 0x0FU]);
          s.push_back(kHex[static_cast<unsigned>(v) & 0x0FU]);
        };
        std::string mod = "bluetooth:v";
        pushU16Hex(mod, dev.vendorId);
        mod.push_back('p');
        pushU16Hex(mod, dev.productId);
        mod.push_back('d');
        pushU16Hex(mod, dev.productVersion);
        return PropertyValue::fromString(std::move(mod));
      }
      return PropertyValue::fromString(dev.modalias);
    }
    if (name == "Adapter") {
      return PropertyValue::fromObjectPath(dev.adapterPath);
    }
    if (name == "ServicesResolved") {
      return PropertyValue::fromBool(dev.servicesResolved);
    }
    if (name == "WakeAllowed") {
      return PropertyValue::fromBool(dev.wakeAllowed);
    }
    if (name == "RSSI") {
      if (!dev.rssi.has_value()) {
        return makeError(BluezError::DoesNotExist, "RSSI not available");
      }
      return PropertyValue::fromInt16(*dev.rssi);
    }
    if (name == "TxPower") {
      if (!dev.txPower.has_value()) {
        return makeError(BluezError::DoesNotExist, "TxPower not available");
      }
      return PropertyValue::fromInt16(*dev.txPower);
    }
    return makeError(BluezError::InvalidArguments, "unknown Device1 property: " + std::string(name));
  }

  Result<PropertyValue> getBatteryPropertyValue(const BatteryState& battery, std::string_view name) {
    if (!battery.present) {
      return makeError(BluezError::DoesNotExist, "Battery1 not present");
    }
    if (name == "Percentage") {
      return PropertyValue::fromUint8(battery.percentage);
    }
    if (name == "Source") {
      return PropertyValue::fromString(battery.source);
    }
    return makeError(BluezError::InvalidArguments, "unknown Battery1 property: " + std::string(name));
  }

  Result<PropertyValue> getAudioPropertyValue(const AudioState& audio, std::string_view name) {
    if (!audio.present()) {
      return makeError(BluezError::DoesNotExist, "Audio1 not present");
    }
    if (name == "AvailableProfiles") {
      return PropertyValue::fromStringArray(audio.availableProfiles);
    }
    if (name == "ActiveProfile") {
      return PropertyValue::fromString(audioProfileToString(audio.activeProfile));
    }
    if (name == "AvailableCodecs") {
      return PropertyValue::fromStringArray(audio.availableCodecs());
    }
    if (name == "ActiveCodec") {
      return PropertyValue::fromString(audioCodecToString(audio.activeCodec()));
    }
    if (name == "AudioQuality") {
      return PropertyValue::fromString(audioQualityToString(audio.quality));
    }
    if (name == "DspDevice") {
      return PropertyValue::fromString(audio.dspDevice);
    }
    if (name == "SampleRate") {
      return PropertyValue::fromUint32(audio.sampleRate);
    }
    if (name == "Channels") {
      return PropertyValue::fromUint8(audio.channels);
    }
    return makeError(BluezError::InvalidArguments, "unknown Audio1 property: " + std::string(name));
  }

  bool appendAdapterPropertiesDict(DBusMessageIter* iter, const AdapterState& adapter) {
    static constexpr std::array<const char*, 15> kProps = {
        "Address",      "AddressType",         "Name",     "Alias",           "Class",       "Powered", "PowerState",
        "Discoverable", "DiscoverableTimeout", "Pairable", "PairableTimeout", "Discovering", "UUIDs",   "Modalias",
        "Roles",
    };
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const char* name : kProps) {
      const auto val = getAdapterPropertyValue(adapter, name);
      if (val.has_value()) {
        ok = ok && appendDictEntry(&dict, name, *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendDevicePropertiesDict(DBusMessageIter* iter, const DeviceState& dev) {
    static constexpr std::array<const char*, 18> kBaseProps = {
        "Address",          "AddressType", "Name",    "Alias",         "Class",     "Appearance", "Icon",     "Paired",
        "Bonded",           "Trusted",     "Blocked", "LegacyPairing", "Connected", "UUIDs",      "Modalias", "Adapter",
        "ServicesResolved", "WakeAllowed",
    };
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const char* name : kBaseProps) {
      if (std::string_view(name) == "Icon" && dev.icon.empty()) {
        continue;
      }
      if (std::string_view(name) == "Modalias" && dev.modalias.empty() && dev.vendorId == 0U) {
        continue;
      }
      const auto val = getDevicePropertyValue(dev, name);
      if (val.has_value()) {
        ok = ok && appendDictEntry(&dict, name, *val);
      }
    }
    if (dev.rssi.has_value()) {
      ok = ok && appendDictEntry(&dict, "RSSI", PropertyValue::fromInt16(*dev.rssi));
    }
    if (dev.txPower.has_value()) {
      ok = ok && appendDictEntry(&dict, "TxPower", PropertyValue::fromInt16(*dev.txPower));
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendBatteryPropertiesDict(DBusMessageIter* iter, const BatteryState& battery) {
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = appendDictEntry(&dict, "Percentage", PropertyValue::fromUint8(battery.percentage));
    ok = ok && appendDictEntry(&dict, "Source", PropertyValue::fromString(battery.source));
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendAudioPropertiesDict(DBusMessageIter* iter, const AudioState& audio) {
    static constexpr std::array<const char*, 8> kAudioProps = {
        "AvailableProfiles", "ActiveProfile", "AvailableCodecs", "ActiveCodec",
        "AudioQuality",      "DspDevice",     "SampleRate",      "Channels",
    };
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const char* name : kAudioProps) {
      if (const auto val = getAudioPropertyValue(audio, name); val.has_value()) {
        ok = ok && appendDictEntry(&dict, name, *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool
  appendAdapterChangedDict(DBusMessageIter* iter, const AdapterState& adapter, const std::vector<std::string>& names) {
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const auto& name : names) {
      if (const auto val = getAdapterPropertyValue(adapter, name); val.has_value()) {
        ok = ok && appendDictEntry(&dict, name.c_str(), *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendDeviceChangedDict(DBusMessageIter* iter, const DeviceState& dev, const std::vector<std::string>& names) {
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const auto& name : names) {
      if (const auto val = getDevicePropertyValue(dev, name); val.has_value()) {
        ok = ok && appendDictEntry(&dict, name.c_str(), *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool
  appendBatteryChangedDict(DBusMessageIter* iter, const BatteryState& battery, const std::vector<std::string>& names) {
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const auto& name : names) {
      if (const auto val = getBatteryPropertyValue(battery, name); val.has_value()) {
        ok = ok && appendDictEntry(&dict, name.c_str(), *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendAudioChangedDict(DBusMessageIter* iter, const AudioState& audio, const std::vector<std::string>& names) {
    DBusMessageIter dict{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sv}", &dict) == 0) {
      return false;
    }
    bool ok = true;
    for (const auto& name : names) {
      if (const auto val = getAudioPropertyValue(audio, name); val.has_value()) {
        ok = ok && appendDictEntry(&dict, name.c_str(), *val);
      }
    }
    return ::dbus_message_iter_close_container(iter, &dict) != 0 && ok;
  }

  bool appendInterfacesAddedAdapter(DBusMessageIter* iter, const AdapterState& adapter) {
    DBusMessageIter ifaces{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces) == 0) {
      return false;
    }
    DBusMessageIter entry{};
    if (::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &entry) == 0) {
      ::dbus_message_iter_close_container(iter, &ifaces);
      return false;
    }
    const char* iface = kAdapterInterface;
    bool ok = ::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &iface) != 0;
    ok = ok && appendAdapterPropertiesDict(&entry, adapter);
    ok = ::dbus_message_iter_close_container(&ifaces, &entry) != 0 && ok;
    return ::dbus_message_iter_close_container(iter, &ifaces) != 0 && ok;
  }

  bool appendInterfacesAddedDevice(DBusMessageIter* iter, const DeviceState& dev) {
    DBusMessageIter ifaces{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces) == 0) {
      return false;
    }
    bool ok = true;
    {
      DBusMessageIter entry{};
      ok = ok && ::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &entry) != 0;
      const char* iface = kDeviceInterface;
      ok = ok && ::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &iface) != 0;
      ok = ok && appendDevicePropertiesDict(&entry, dev);
      ok = ok && ::dbus_message_iter_close_container(&ifaces, &entry) != 0;
    }
    if (ok && dev.battery.present) {
      DBusMessageIter bentry{};
      ok = ::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &bentry) != 0;
      const char* biface = kBatteryInterface;
      ok = ok && ::dbus_message_iter_append_basic(&bentry, DBUS_TYPE_STRING, &biface) != 0;
      ok = ok && appendBatteryPropertiesDict(&bentry, dev.battery);
      ok = ok && ::dbus_message_iter_close_container(&ifaces, &bentry) != 0;
    }
    if (ok && dev.audio.present()) {
      DBusMessageIter aentry{};
      ok = ::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &aentry) != 0;
      const char* aiface = kAudioInterface;
      ok = ok && ::dbus_message_iter_append_basic(&aentry, DBUS_TYPE_STRING, &aiface) != 0;
      ok = ok && appendAudioPropertiesDict(&aentry, dev.audio);
      ok = ok && ::dbus_message_iter_close_container(&ifaces, &aentry) != 0;
    }
    return ::dbus_message_iter_close_container(iter, &ifaces) != 0 && ok;
  }

  bool appendInterfacesAddedBattery(DBusMessageIter* iter, const DeviceState& dev) {
    DBusMessageIter ifaces{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces) == 0) {
      return false;
    }
    DBusMessageIter bentry{};
    bool ok = ::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &bentry) != 0;
    const char* biface = kBatteryInterface;
    ok = ok && ::dbus_message_iter_append_basic(&bentry, DBUS_TYPE_STRING, &biface) != 0;
    ok = ok && appendBatteryPropertiesDict(&bentry, dev.battery);
    ok = ok && ::dbus_message_iter_close_container(&ifaces, &bentry) != 0;
    return ::dbus_message_iter_close_container(iter, &ifaces) != 0 && ok;
  }

  bool appendInterfacesAddedAudio(DBusMessageIter* iter, const DeviceState& dev) {
    DBusMessageIter ifaces{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{sa{sv}}", &ifaces) == 0) {
      return false;
    }
    DBusMessageIter aentry{};
    bool ok = ::dbus_message_iter_open_container(&ifaces, DBUS_TYPE_DICT_ENTRY, nullptr, &aentry) != 0;
    const char* aiface = kAudioInterface;
    ok = ok && ::dbus_message_iter_append_basic(&aentry, DBUS_TYPE_STRING, &aiface) != 0;
    ok = ok && appendAudioPropertiesDict(&aentry, dev.audio);
    ok = ok && ::dbus_message_iter_close_container(&ifaces, &aentry) != 0;
    return ::dbus_message_iter_close_container(iter, &ifaces) != 0 && ok;
  }

  bool appendManagedObjects(
      DBusMessageIter* iter, const std::vector<AdapterState>& adapters, const std::vector<DeviceState>& devices
  ) {
    DBusMessageIter objects{};
    if (::dbus_message_iter_open_container(iter, DBUS_TYPE_ARRAY, "{oa{sa{sv}}}", &objects) == 0) {
      return false;
    }
    bool ok = true;
    for (const auto& adapter : adapters) {
      DBusMessageIter objEntry{};
      const char* pathPtr = adapter.path.c_str();
      ok = ok && ::dbus_message_iter_open_container(&objects, DBUS_TYPE_DICT_ENTRY, nullptr, &objEntry) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&objEntry, DBUS_TYPE_OBJECT_PATH, &pathPtr) != 0;
      ok = ok && appendInterfacesAddedAdapter(&objEntry, adapter);
      ok = ok && ::dbus_message_iter_close_container(&objects, &objEntry) != 0;
    }
    for (const auto& dev : devices) {
      DBusMessageIter objEntry{};
      const char* pathPtr = dev.path.c_str();
      ok = ok && ::dbus_message_iter_open_container(&objects, DBUS_TYPE_DICT_ENTRY, nullptr, &objEntry) != 0;
      ok = ok && ::dbus_message_iter_append_basic(&objEntry, DBUS_TYPE_OBJECT_PATH, &pathPtr) != 0;
      ok = ok && appendInterfacesAddedDevice(&objEntry, dev);
      ok = ok && ::dbus_message_iter_close_container(&objects, &objEntry) != 0;
    }
    return ::dbus_message_iter_close_container(iter, &objects) != 0 && ok;
  }

  Result<DiscoveryFilter> decodeDiscoveryFilter(DBusMessageIter* dictIter) {
    DiscoveryFilter filter{};
    auto r = forEachDictVariantEntry(dictIter, [&](std::string_view k, const PropertyValue& val) -> Result<void> {
      if (k == "UUIDs" && val.kind == PropertyValueKind::StringArray) {
        for (const auto& u : val.strArrayVal) {
          const auto nu = normalizeUuid(u);
          if (!nu.has_value()) {
            return makeError(BluezError::InvalidArguments, "invalid UUID in filter: " + u);
          }
          filter.uuids.push_back(*nu);
        }
      } else if (k == "RSSI" && val.kind == PropertyValueKind::Int16) {
        filter.rssi = val.i16Val;
      } else if (k == "Pathloss" && val.kind == PropertyValueKind::Uint16) {
        filter.pathloss = val.u16Val;
      } else if (k == "Transport" && val.kind == PropertyValueKind::String) {
        filter.transport = val.strVal;
      } else if (k == "DuplicateData" && val.kind == PropertyValueKind::Bool) {
        filter.duplicateData = val.boolVal;
      } else if (k == "Discoverable" && val.kind == PropertyValueKind::Bool) {
        filter.discoverable = val.boolVal;
      } else if (k == "Pattern" && val.kind == PropertyValueKind::String) {
        filter.pattern = val.strVal;
      } else {
        return makeError(BluezError::InvalidArguments, "invalid discovery filter field: " + std::string(k));
      }
      return {};
    });
    if (!r.has_value()) {
      return std::unexpected(r.error());
    }
    return filter;
  }

  Result<std::pair<BdAddr, AddressType>> decodeConnectDeviceDict(DBusMessageIter* dictIter) {
    std::optional<BdAddr> addr;
    AddressType addrType = AddressType::Public;
    auto r = forEachDictVariantEntry(dictIter, [&](std::string_view k, const PropertyValue& val) -> Result<void> {
      if (k == "Address" && val.kind == PropertyValueKind::String) {
        addr = BdAddr::parse(val.strVal);
      } else if (k == "AddressType" && val.kind == PropertyValueKind::String) {
        if (val.strVal == "random") {
          addrType = AddressType::Random;
        } else if (val.strVal != "public") {
          return makeError(BluezError::InvalidArguments, "invalid AddressType");
        }
      }
      return {};
    });
    if (!r.has_value()) {
      return std::unexpected(r.error());
    }
    if (!addr.has_value()) {
      return makeError(BluezError::InvalidArguments, "ConnectDevice requires valid Address");
    }
    return std::pair<BdAddr, AddressType>{*addr, addrType};
  }

  Result<ProfileRegistration> decodeProfileRegistration(
      std::string_view owner, std::string_view objectPath, std::string_view uuid, DBusMessageIter* dictIter
  ) {
    ProfileRegistration p{};
    p.ownerBusName = std::string(owner);
    p.objectPath = std::string(objectPath);
    p.uuid = std::string(uuid);

    auto r = forEachDictVariantEntry(dictIter, [&](std::string_view k, const PropertyValue& val) -> Result<void> {
      if (k == "Name" && val.kind == PropertyValueKind::String) {
        p.name = val.strVal;
      } else if (k == "Service" && val.kind == PropertyValueKind::String) {
        p.service = val.strVal;
      } else if (k == "Role" && val.kind == PropertyValueKind::String) {
        p.role = val.strVal;
      } else if (k == "Channel" && val.kind == PropertyValueKind::Uint16) {
        p.channel = val.u16Val;
      } else if (k == "PSM" && val.kind == PropertyValueKind::Uint16) {
        p.psm = val.u16Val;
      } else if (k == "RequireAuthentication" && val.kind == PropertyValueKind::Bool) {
        p.requireAuthentication = val.boolVal;
      } else if (k == "RequireAuthorization" && val.kind == PropertyValueKind::Bool) {
        p.requireAuthorization = val.boolVal;
      } else if (k == "AutoConnect" && val.kind == PropertyValueKind::Bool) {
        p.autoConnect = val.boolVal;
      }
      return {};
    });
    if (!r.has_value()) {
      return std::unexpected(r.error());
    }
    return p;
  }

} // namespace bsdbluezd::dbus

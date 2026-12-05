/* SPDX-License-Identifier: BSD-3-Clause */
#include "dbus/introspect.hpp"

#include <string>
#include <vector>

namespace bsdbluezd::dbus {

  namespace {

    constexpr const char* kIntrospectHeader =
        "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
        "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
        "<node>\n"
        "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
        "    <method name=\"Introspect\">\n"
        "      <arg name=\"xml_data\" type=\"s\" direction=\"out\"/>\n"
        "    </method>\n"
        "  </interface>\n"
        "  <interface name=\"org.freedesktop.DBus.Peer\">\n"
        "    <method name=\"Ping\"/>\n"
        "    <method name=\"GetMachineId\">\n"
        "      <arg name=\"machine_uuid\" type=\"s\" direction=\"out\"/>\n"
        "    </method>\n"
        "  </interface>\n";

    constexpr const char* kPropertiesInterfaceXml =
        "  <interface name=\"org.freedesktop.DBus.Properties\">\n"
        "    <method name=\"Get\">\n"
        "      <arg name=\"interface\" type=\"s\" direction=\"in\"/>\n"
        "      <arg name=\"name\" type=\"s\" direction=\"in\"/>\n"
        "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n"
        "    </method>\n"
        "    <method name=\"Set\">\n"
        "      <arg name=\"interface\" type=\"s\" direction=\"in\"/>\n"
        "      <arg name=\"name\" type=\"s\" direction=\"in\"/>\n"
        "      <arg name=\"value\" type=\"v\" direction=\"in\"/>\n"
        "    </method>\n"
        "    <method name=\"GetAll\">\n"
        "      <arg name=\"interface\" type=\"s\" direction=\"in\"/>\n"
        "      <arg name=\"properties\" type=\"a{sv}\" direction=\"out\"/>\n"
        "    </method>\n"
        "    <signal name=\"PropertiesChanged\">\n"
        "      <arg name=\"interface\" type=\"s\"/>\n"
        "      <arg name=\"changed_properties\" type=\"a{sv}\"/>\n"
        "      <arg name=\"invalidated_properties\" type=\"as\"/>\n"
        "    </signal>\n"
        "  </interface>\n";

  } // namespace

  std::string rootIntrospectionXml() {
    std::string xml = kIntrospectHeader;
    xml += "  <interface name=\"org.freedesktop.DBus.ObjectManager\">\n"
           "    <method name=\"GetManagedObjects\">\n"
           "      <arg name=\"objects\" type=\"a{oa{sa{sv}}}\" direction=\"out\"/>\n"
           "    </method>\n"
           "    <signal name=\"InterfacesAdded\">\n"
           "      <arg name=\"object\" type=\"o\"/>\n"
           "      <arg name=\"interfaces\" type=\"a{sa{sv}}\"/>\n"
           "    </signal>\n"
           "    <signal name=\"InterfacesRemoved\">\n"
           "      <arg name=\"object\" type=\"o\"/>\n"
           "      <arg name=\"interfaces\" type=\"as\"/>\n"
           "    </signal>\n"
           "  </interface>\n"
           "  <node name=\"org\"/>\n"
           "</node>\n";
    return xml;
  }

  std::string bluezRootIntrospectionXml(const std::vector<std::string>& adapterNames) {
    std::string xml = kIntrospectHeader;
    xml += "  <interface name=\"org.bluez.AgentManager1\">\n"
           "    <method name=\"RegisterAgent\">\n"
           "      <arg name=\"agent\" type=\"o\" direction=\"in\"/>\n"
           "      <arg name=\"capability\" type=\"s\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"UnregisterAgent\">\n"
           "      <arg name=\"agent\" type=\"o\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"RequestDefaultAgent\">\n"
           "      <arg name=\"agent\" type=\"o\" direction=\"in\"/>\n"
           "    </method>\n"
           "  </interface>\n"
           "  <interface name=\"org.bluez.ProfileManager1\">\n"
           "    <method name=\"RegisterProfile\">\n"
           "      <arg name=\"profile\" type=\"o\" direction=\"in\"/>\n"
           "      <arg name=\"uuid\" type=\"s\" direction=\"in\"/>\n"
           "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"UnregisterProfile\">\n"
           "      <arg name=\"profile\" type=\"o\" direction=\"in\"/>\n"
           "    </method>\n"
           "  </interface>\n";
    for (const auto& name : adapterNames) {
      xml += "  <node name=\"" + name + "\"/>\n";
    }
    xml += "</node>\n";
    return xml;
  }

  std::string adapterIntrospectionXml(const std::vector<std::string>& deviceComponents) {
    std::string xml = kIntrospectHeader;
    xml += kPropertiesInterfaceXml;
    xml += "  <interface name=\"org.bluez.Adapter1\">\n"
           "    <method name=\"StartDiscovery\"/>\n"
           "    <method name=\"SetDiscoveryFilter\">\n"
           "      <arg name=\"properties\" type=\"a{sv}\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"StopDiscovery\"/>\n"
           "    <method name=\"RemoveDevice\">\n"
           "      <arg name=\"device\" type=\"o\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"GetDiscoveryFilters\">\n"
           "      <arg name=\"filters\" type=\"as\" direction=\"out\"/>\n"
           "    </method>\n"
           "    <method name=\"ConnectDevice\">\n"
           "      <arg name=\"properties\" type=\"a{sv}\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <property name=\"Address\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"AddressType\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Name\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Alias\" type=\"s\" access=\"readwrite\"/>\n"
           "    <property name=\"Class\" type=\"u\" access=\"read\"/>\n"
           "    <property name=\"Powered\" type=\"b\" access=\"readwrite\"/>\n"
           "    <property name=\"PowerState\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Discoverable\" type=\"b\" access=\"readwrite\"/>\n"
           "    <property name=\"DiscoverableTimeout\" type=\"u\" access=\"readwrite\"/>\n"
           "    <property name=\"Pairable\" type=\"b\" access=\"readwrite\"/>\n"
           "    <property name=\"PairableTimeout\" type=\"u\" access=\"readwrite\"/>\n"
           "    <property name=\"Discovering\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"UUIDs\" type=\"as\" access=\"read\"/>\n"
           "    <property name=\"Modalias\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Roles\" type=\"as\" access=\"read\"/>\n"
           "  </interface>\n";
    for (const auto& comp : deviceComponents) {
      xml += "  <node name=\"" + comp + "\"/>\n";
    }
    xml += "</node>\n";
    return xml;
  }

  std::string deviceIntrospectionXml(bool withBattery, bool withAudio) {
    std::string xml = kIntrospectHeader;
    xml += kPropertiesInterfaceXml;
    xml += "  <interface name=\"org.bluez.Device1\">\n"
           "    <method name=\"Disconnect\"/>\n"
           "    <method name=\"Connect\"/>\n"
           "    <method name=\"ConnectProfile\">\n"
           "      <arg name=\"UUID\" type=\"s\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"DisconnectProfile\">\n"
           "      <arg name=\"UUID\" type=\"s\" direction=\"in\"/>\n"
           "    </method>\n"
           "    <method name=\"Pair\"/>\n"
           "    <method name=\"CancelPairing\"/>\n"
           "    <property name=\"Address\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"AddressType\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Name\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Alias\" type=\"s\" access=\"readwrite\"/>\n"
           "    <property name=\"Class\" type=\"u\" access=\"read\"/>\n"
           "    <property name=\"Appearance\" type=\"q\" access=\"read\"/>\n"
           "    <property name=\"Icon\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Paired\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"Bonded\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"Trusted\" type=\"b\" access=\"readwrite\"/>\n"
           "    <property name=\"Blocked\" type=\"b\" access=\"readwrite\"/>\n"
           "    <property name=\"LegacyPairing\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"RSSI\" type=\"n\" access=\"read\"/>\n"
           "    <property name=\"Connected\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"UUIDs\" type=\"as\" access=\"read\"/>\n"
           "    <property name=\"Modalias\" type=\"s\" access=\"read\"/>\n"
           "    <property name=\"Adapter\" type=\"o\" access=\"read\"/>\n"
           "    <property name=\"TxPower\" type=\"n\" access=\"read\"/>\n"
           "    <property name=\"ServicesResolved\" type=\"b\" access=\"read\"/>\n"
           "    <property name=\"WakeAllowed\" type=\"b\" access=\"readwrite\"/>\n"
           "  </interface>\n";
    if (withBattery) {
      xml += "  <interface name=\"org.bluez.Battery1\">\n"
             "    <property name=\"Percentage\" type=\"y\" access=\"read\"/>\n"
             "    <property name=\"Source\" type=\"s\" access=\"read\"/>\n"
             "  </interface>\n";
    }
    if (withAudio) {
      xml += "  <interface name=\"org.vaultbsd.bsdbluezd.Audio1\">\n"
             "    <method name=\"SetProfile\">\n"
             "      <arg name=\"profile\" type=\"s\" direction=\"in\"/>\n"
             "    </method>\n"
             "    <method name=\"SetCodec\">\n"
             "      <arg name=\"codec\" type=\"s\" direction=\"in\"/>\n"
             "      <arg name=\"quality\" type=\"s\" direction=\"in\"/>\n"
             "    </method>\n"
             "    <property name=\"AvailableProfiles\" type=\"as\" access=\"read\"/>\n"
             "    <property name=\"ActiveProfile\" type=\"s\" access=\"read\"/>\n"
             "    <property name=\"AvailableCodecs\" type=\"as\" access=\"read\"/>\n"
             "    <property name=\"ActiveCodec\" type=\"s\" access=\"read\"/>\n"
             "    <property name=\"AudioQuality\" type=\"s\" access=\"read\"/>\n"
             "    <property name=\"DspDevice\" type=\"s\" access=\"read\"/>\n"
             "    <property name=\"SampleRate\" type=\"u\" access=\"read\"/>\n"
             "    <property name=\"Channels\" type=\"y\" access=\"read\"/>\n"
             "  </interface>\n";
    }
    xml += "</node>\n";
    return xml;
  }

} // namespace bsdbluezd::dbus

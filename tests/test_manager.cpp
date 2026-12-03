/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "platform/freebsd_netgraph_backend.hpp"
#include "tests/mock_backend.hpp"
#include "tests/test_check.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {

  using namespace bsdbluezd;

  class MockBtSyscalls final : public IFreeBsdBtSyscalls {
  public:
    Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view /*prefix*/) override {
      if (m_failEnum) {
        return makeError(BluezError::Failed, "enum fail");
      }
      return std::vector<AdapterInfo>{
          AdapterInfo{
              .id = "",
              .netgraphNode = "ubt0hci",
              .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
              .name = "flowx13",
              .powered = true,
              .discoverable = false,
              .pairable = true,
          },
          AdapterInfo{
              .id = "hci7",
              .netgraphNode = "ubt7hci",
              .address = *BdAddr::parse("B0:60:88:AE:1B:C7"),
              .name = "flowx13-7",
              .powered = false,
          },
      };
    }
    Result<int> openHciSocket(std::string_view /*netgraphNode*/) override {
      if (m_failOpen) {
        return makeError(BluezError::Failed, "open fail");
      }
      return 42;
    }
    void closeHciSocket(int fd) noexcept override { m_closedFd = fd; }
    Result<void> writeHciPacket(int /*fd*/, std::span<const std::uint8_t> pkt) override {
      m_written.emplace_back(pkt.begin(), pkt.end());
      return {};
    }
    Result<std::vector<std::uint8_t>> readHciPacket(int /*fd*/) override {
      if (m_failRead) {
        return makeError(BluezError::Failed, "read fail");
      }
      if (m_rxQueue.empty()) {
        return std::vector<std::uint8_t>{};
      }
      auto pkt = std::move(m_rxQueue.front());
      m_rxQueue.erase(m_rxQueue.begin());
      return pkt;
    }
    std::vector<std::string> querySdpUuids(const BdAddr& /*local*/, const BdAddr& /*remote*/) override {
      return {"0000111e-0000-1000-8000-00805f9b34fb"};
    }

    bool m_failEnum = false;
    bool m_failOpen = false;
    bool m_failRead = false;
    int m_closedFd = -1;
    std::vector<std::vector<std::uint8_t>> m_written;
    std::vector<std::vector<std::uint8_t>> m_rxQueue;
  };

  void testNetgraphBackend() {
    MockBtSyscalls sys;
    FreeBsdNetgraphBackend ng(sys, "ubt", true);
    TEST_CHECK(ng.openAdapter("hci0").error().code == BluezError::DoesNotExist);

    sys.m_failEnum = true;
    TEST_CHECK(!ng.enumerateAdapters().has_value());
    sys.m_failEnum = false;

    const auto ads = ng.enumerateAdapters();
    TEST_CHECK(ads.has_value() && ads->size() == 2U && ads->at(0).id == "hci0" && ads->at(1).id == "hci7");

    const auto raddr = *BdAddr::parse("6C:12:70:1E:F8:90");
    TEST_CHECK(!ng.setPowered("hci0", true).has_value());
    TEST_CHECK(!ng.setDiscoverable("hci0", true).has_value());
    TEST_CHECK(!ng.setPairable("hci0", true).has_value());
    TEST_CHECK(!ng.setLocalName("hci0", "x").has_value());
    TEST_CHECK(!ng.startDiscovery("hci0").has_value());
    TEST_CHECK(!ng.stopDiscovery("hci0").has_value());
    TEST_CHECK(!ng.connectDevice("hci0", raddr).has_value());
    TEST_CHECK(!ng.disconnectDevice("hci0", 1U).has_value());
    TEST_CHECK(!ng.cancelPairing("hci0", raddr).has_value());
    TEST_CHECK(!ng.sendHciCommand("hci0", {}).has_value());
    TEST_CHECK(ng.querySdpUuids("hci0", raddr).empty());
    TEST_CHECK(!ng.processEvents(42).has_value());

    sys.m_failOpen = true;
    TEST_CHECK(!ng.openAdapter("hci0").has_value());
    sys.m_failOpen = false;

    TEST_CHECK(ng.openAdapter("hci0").has_value());
    TEST_CHECK(ng.openAdapter("hci0").has_value());
    TEST_CHECK(ng.eventFileDescriptors() == std::vector<int>{42});
    TEST_CHECK(ng.setPowered("hci0", true).has_value());
    TEST_CHECK(ng.setDiscoverable("hci0", true).has_value());
    TEST_CHECK(ng.setPairable("hci0", false).has_value());
    TEST_CHECK(ng.setLocalName("hci0", "FlowX13").has_value());
    TEST_CHECK(ng.startDiscovery("hci0").has_value());
    TEST_CHECK(ng.stopDiscovery("hci0").has_value());
    TEST_CHECK(ng.connectDevice("hci0", raddr).has_value());
    TEST_CHECK(ng.pairDevice("hci0", raddr).has_value());
    TEST_CHECK(ng.cancelPairing("hci0", raddr).has_value());
    TEST_CHECK(ng.disconnectDevice("hci0", 0x000CU).has_value());
    TEST_CHECK(ng.sendHciCommand("hci0", hci::buildSimpleCmd(hci::kOpInquiryCancel)).has_value());
    TEST_CHECK(!ng.querySdpUuids("hci0", raddr).empty());

    int eventsSeen = 0;
    ng.setEventCallback([&](std::string_view id, const hci::DecodedHciEvent&) {
      TEST_CHECK(id == "hci0");
      ++eventsSeen;
    });
    sys.m_rxQueue.push_back({hci::kHciPacketEvent, hci::kEvtInquiryComplete, 1, 0});
    TEST_CHECK(ng.processEvents(42).has_value());
    TEST_CHECK(eventsSeen == 1);

    sys.m_failRead = true;
    TEST_CHECK(!ng.processEvents(42).has_value());
    sys.m_failRead = false;
    ng.closeAdapter("hci0");
    TEST_CHECK(sys.m_closedFd == 42);
  }

  void
  testManagerAdapterAndDiscovery(BluetoothManager& mgr, test::MockAdapterBackend& backend, const BdAddr& sonyAddr) {
    TEST_CHECK(mgr.syncAdapters(1500).has_value());
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->powered);
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(true), 2000).has_value());

    TEST_CHECK(!mgr.setAdapterProperty("/missing", "Powered", PropertyValue::fromBool(true), 2000).has_value());
    TEST_CHECK(!mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromString("x"), 2000).has_value());
    TEST_CHECK(
        !mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromString("x"), 2000).has_value()
    );
    TEST_CHECK(!mgr.setAdapterProperty("/org/bluez/hci0", "DiscoverableTimeout", PropertyValue::fromBool(true), 2000)
                    .has_value());
    TEST_CHECK(
        !mgr.setAdapterProperty("/org/bluez/hci0", "Pairable", PropertyValue::fromString("x"), 2000).has_value()
    );
    TEST_CHECK(
        !mgr.setAdapterProperty("/org/bluez/hci0", "PairableTimeout", PropertyValue::fromBool(true), 2000).has_value()
    );
    TEST_CHECK(!mgr.setAdapterProperty("/org/bluez/hci0", "Alias", PropertyValue::fromBool(true), 2000).has_value());
    TEST_CHECK(!mgr.setAdapterProperty("/org/bluez/hci0", "Address", PropertyValue::fromString("x"), 2000).has_value());

    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "DiscoverableTimeout", PropertyValue::fromUint32(10U), 2000)
                   .has_value());
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(true), 2000).has_value()
    );
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "PairableTimeout", PropertyValue::fromUint32(5U), 2000).has_value()
    );
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Pairable", PropertyValue::fromBool(true), 2000).has_value());
    mgr.tick(15000);
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discoverable);
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->pairable);

    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Alias", PropertyValue::fromString("Custom Name"), 15000).has_value()
    );
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->alias == "Custom Name");
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Alias", PropertyValue::fromString(""), 15000).has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->alias == "flowx13-v2");

    TEST_CHECK(!mgr.startDiscovery("/missing", ":1.5").has_value());
    TEST_CHECK(!mgr.stopDiscovery("/missing", ":1.5").has_value());
    TEST_CHECK(!mgr.stopDiscovery("/org/bluez/hci0", ":1.5").has_value());

    DiscoveryFilter badFilter{};
    badFilter.transport = "wifi";
    TEST_CHECK(!mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.5", badFilter).has_value());
    badFilter.transport = "auto";
    badFilter.pattern = "bad\npat";
    TEST_CHECK(!mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.5", badFilter).has_value());
    TEST_CHECK(!mgr.setDiscoveryFilter("/missing", ":1.5", DiscoveryFilter{}).has_value());

    DiscoveryFilter filter{};
    filter.rssi = -70;
    filter.pattern = "Sony";
    filter.uuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
    TEST_CHECK(mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.5", filter).has_value());
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.5").has_value());
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.5").error().code == BluezError::InProgress);
    filter.pattern.clear();
    TEST_CHECK(mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.5", filter).has_value());
    filter.pattern = "Sony";
    TEST_CHECK(mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.5", filter).has_value());

    mgr.handleHciEvent("hci0", hci::EvtInquiryComplete{.status = 0U});
    TEST_CHECK(backend.m_startDiscoveryCount >= 2);

    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{
                .address = *BdAddr::parse("22:33:44:55:66:77"),
                .deviceClass = 0x240418U,
                .rssi = -90,
            }}
        }
    );
    TEST_CHECK(!mgr.getDevice("/org/bluez/hci0/dev_22_33_44_55_66_77").has_value());

    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{
                .address = sonyAddr,
                .deviceClass = 0x240418U,
                .rssi = -45,
                .eir = hci::EirData{
                    .localName = "Sony XM5",
                    .serviceUuids = {"0000111e-0000-1000-8000-00805f9b34fb"},
                    .txPower = -4,
                    .appearance = 0x03C2U,
                },
            }}
        }
    );
    const std::string sonyPath = "/org/bluez/hci0/dev_11_22_33_44_55_66";
    TEST_CHECK(mgr.getDevice(sonyPath).has_value());
    TEST_CHECK(mgr.getDevice(sonyPath)->txPower == -4);

    mgr.handleHciEvent(
        "hci0", hci::EvtRemoteNameComplete{.status = 0U, .address = sonyAddr, .name = "Sony WH-1000XM5"}
    );
    TEST_CHECK(mgr.getDevice(sonyPath)->name == "Sony WH-1000XM5");

    mgr.onBusOwnerVanished(":1.5");
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discovering);
  }

  void testManagerPairingAndConnect(
      BluetoothManager& mgr, test::MockAdapterBackend& backend, test::MockAgentClient& agentClient,
      const BdAddr& sonyAddr
  ) {
    const std::string sonyPath = "/org/bluez/hci0/dev_11_22_33_44_55_66";
    agentClient.setAutoReply(false, PairingReply{.accepted = true});
    mgr.handleHciEvent("hci0", hci::EvtUserPasskeyNotification{.address = sonyAddr, .passkey = 424242U});

    mgr.handleHciEvent("hci0", hci::EvtUserPasskeyRequest{.address = sonyAddr});
    agentClient.deliverPendingReply(PairingReply{.accepted = true, .passkey = 123456U});

    mgr.handleHciEvent("hci0", hci::EvtPinCodeRequest{.address = sonyAddr});
    agentClient.deliverPendingReply(PairingReply{.accepted = true, .pinCode = "0000"});

    bool rejPair = false;
    mgr.pairDeviceAsync(sonyPath, ":1.10", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      rejPair = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtIoCapabilityRequest{.address = sonyAddr});
    mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = sonyAddr, .numericValue = 987654U});
    agentClient.deliverPendingReply(PairingReply{.accepted = false, .rejectError = BluezError::AuthenticationRejected});
    TEST_CHECK(rejPair);

    agentClient.setAutoReply(true, PairingReply{.accepted = true});
    bool cancelDone = false;
    mgr.pairDeviceAsync(sonyPath, ":1.10", [&](Result<void> r) {
      TEST_CHECK(!r.has_value() && r.error().code == BluezError::AuthenticationCanceled);
      cancelDone = true;
    });
    TEST_CHECK(mgr.cancelPairing(sonyPath).has_value());
    TEST_CHECK(cancelDone);
    TEST_CHECK(!mgr.cancelPairing("/missing").has_value());

    bool pairCompleted = false;
    mgr.pairDeviceAsync(sonyPath, ":1.10", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      pairCompleted = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtSimplePairingComplete{.status = 0U, .address = sonyAddr});
    mgr.handleHciEvent("hci0", hci::EvtLinkKeyNotification{.address = sonyAddr, .linkKey = {9}, .keyType = 4U});
    TEST_CHECK(pairCompleted);
    TEST_CHECK(mgr.getDevice(sonyPath)->paired);

    mgr.handleHciEvent("hci0", hci::EvtLinkKeyRequest{.address = sonyAddr});
    mgr.handleHciEvent("hci0", hci::EvtLinkKeyRequest{.address = *BdAddr::parse("99:88:77:66:55:44")});
    mgr.handleHciEvent("hci0", hci::EvtSimplePairingComplete{.status = 0x05U, .address = sonyAddr});

    TEST_CHECK(!mgr.connectDevice("/missing", sonyAddr, AddressType::Public).has_value());
    TEST_CHECK(!mgr.connectDevice("/org/bluez/hci0", BdAddr{}, AddressType::Public).has_value());
    TEST_CHECK(
        mgr.connectDevice("/org/bluez/hci0", *BdAddr::parse("AA:11:00:00:00:01"), AddressType::Random).has_value()
    );

    bool badProfCb = false;
    mgr.connectProfileAsync(sonyPath, "bad-uuid", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      badProfCb = true;
    });
    TEST_CHECK(badProfCb);
    TEST_CHECK(!mgr.disconnectProfile(sonyPath, "bad-uuid").has_value());

    backend.m_sdpUuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
    bool connDone = false;
    mgr.connectProfileAsync(sonyPath, "111e", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      connDone = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0015U, .address = sonyAddr});
    TEST_CHECK(connDone);
    mgr.handleHciEvent("hci0", hci::EvtAuthenticationComplete{.status = 0U, .handle = 0x0015U});
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{.status = 0x04U, .handle = 0U, .address = *BdAddr::parse("33:33:33:33:33:33")}
    );

    TEST_CHECK(!mgr.updateDeviceBattery("/missing", 50U).has_value());
    TEST_CHECK(mgr.updateDeviceBattery(sonyPath, 85U).has_value());
    TEST_CHECK(mgr.updateDeviceBattery(sonyPath, 150U).has_value());
    TEST_CHECK(mgr.getDevice(sonyPath)->battery.percentage == 100U);
    TEST_CHECK(mgr.updateDeviceBattery(sonyPath, std::nullopt).has_value());
    TEST_CHECK(!mgr.getDevice(sonyPath)->battery.present);

    TEST_CHECK(mgr.setDeviceProperty(sonyPath, "WakeAllowed", PropertyValue::fromBool(true)).has_value());
    TEST_CHECK(mgr.setDeviceProperty(sonyPath, "Alias", PropertyValue::fromString("My XM5")).has_value());
    TEST_CHECK(mgr.setDeviceProperty(sonyPath, "Alias", PropertyValue::fromString("")).has_value());
    TEST_CHECK(mgr.setDeviceProperty(sonyPath, "Blocked", PropertyValue::fromBool(true)).has_value());
    TEST_CHECK(!mgr.setDeviceProperty(sonyPath, "Unknown", PropertyValue::fromBool(true)).has_value());
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0015U, .reason = 0x16U});
    TEST_CHECK(!mgr.getDevice(sonyPath)->connected);

    TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC")->connected);
    TEST_CHECK(mgr.disconnectDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC").has_value());
    TEST_CHECK(!mgr.getDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC")->connected);

    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.9").has_value());
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 16000).has_value());
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->powered);
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(true), 16000).error().code
        == BluezError::NotReady
    );
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.9").error().code == BluezError::NotReady);

    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", sonyPath).has_value());
    TEST_CHECK(!mgr.getDevice(sonyPath).has_value());
    mgr.handleHciEvent("unknown_hci", hci::EvtInquiryComplete{.status = 0U});

    backend.m_adapters.clear();
    mgr.onAdapterHotplug(17000);
    TEST_CHECK(mgr.snapshot().adapters.empty());
  }

  void testManagerErrorBranches() {
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto aaddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto daddr = *BdAddr::parse("12:34:56:78:9A:BC");
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = aaddr,
            .name = "err-hci0",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    // Inquiry zero address ignored & filter misses
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = BdAddr{}}}});
    mgr.handleHciEvent("hci0", hci::EvtRemoteNameComplete{.status = 0x05U, .address = daddr, .name = ""});

    // Add device via inquiry, then test error paths
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = daddr, .rssi = -55}}});
    const std::string dpath = "/org/bluez/hci0/dev_12_34_56_78_9A_BC";
    TEST_CHECK(mgr.getDevice(dpath).has_value());

    // No agent registered -> immediate negative HCI replies for SSP/PIN
    mgr.handleHciEvent("hci0", hci::EvtIoCapabilityRequest{.address = daddr});
    mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = daddr, .numericValue = 111111U});
    mgr.handleHciEvent("hci0", hci::EvtUserPasskeyRequest{.address = daddr});
    mgr.handleHciEvent("hci0", hci::EvtPinCodeRequest{.address = daddr});
    TEST_CHECK(backend.m_sentCommands.size() >= 4U);

    // Wrong property types on device
    TEST_CHECK(!mgr.setDeviceProperty("/missing", "Trusted", PropertyValue::fromBool(true)).has_value());
    TEST_CHECK(!mgr.setDeviceProperty(dpath, "Trusted", PropertyValue::fromString("x")).has_value());
    TEST_CHECK(!mgr.setDeviceProperty(dpath, "Blocked", PropertyValue::fromString("x")).has_value());
    TEST_CHECK(!mgr.setDeviceProperty(dpath, "WakeAllowed", PropertyValue::fromString("x")).has_value());
    TEST_CHECK(!mgr.setDeviceProperty(dpath, "Alias", PropertyValue::fromBool(true)).has_value());

    // Async connect & disconnect & pair negative branches
    bool done = false;
    mgr.connectDeviceAsync("/missing", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);
    done = false;
    mgr.pairDeviceAsync("/missing", ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);
    TEST_CHECK(!mgr.disconnectDevice("/missing").has_value());
    TEST_CHECK(!mgr.disconnectDevice(dpath).has_value());

    // Backend failures
    backend.m_failNextOp = true;
    TEST_CHECK(!mgr.connectDevice("/org/bluez/hci0", daddr, AddressType::Public).has_value());
    backend.m_failNextOp = true;
    done = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);
    backend.m_failNextOp = true;
    done = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);

    // Connect -> AuthenticationComplete failure -> DisconnectProfile -> Block -> RemoveDevice
    done = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      done = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0021U, .address = daddr});
    TEST_CHECK(done);
    mgr.handleHciEvent("hci0", hci::EvtAuthenticationComplete{.status = 0x05U, .handle = 0x0021U});
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0x0CU, .handle = 0x0021U, .reason = 0x16U});
    TEST_CHECK(mgr.disconnectProfile(dpath, "111e").has_value());
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0021U, .reason = 0x16U});

    // Blocked device rejects Connect/Pair
    TEST_CHECK(mgr.setDeviceProperty(dpath, "Blocked", PropertyValue::fromBool(true)).has_value());
    done = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);
    done = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      done = true;
    });
    TEST_CHECK(done);

    TEST_CHECK(mgr.setDeviceProperty(dpath, "Blocked", PropertyValue::fromBool(false)).has_value());
    TEST_CHECK(mgr.updateDeviceBattery(dpath, 77U).has_value());

    // Powered off while discoverable + connected + pending op
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(true), 200U).has_value()
    );
    done = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      done = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0022U, .address = daddr});
    TEST_CHECK(done);
    bool pendingOnPowerOff = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      pendingOnPowerOff = true;
    });
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 300U).has_value());
    TEST_CHECK(pendingOnPowerOff);
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 300U).has_value());
    backend.m_failNextOp = true;
    TEST_CHECK(!mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(true), 300U).has_value());
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(true), 300U).has_value());

    // syncAdapters updates name+alias when alias==name, and connection complete creates new device
    backend.m_adapters[0].name = "err-hci0-renamed";
    TEST_CHECK(mgr.syncAdapters(350U).has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->alias == "err-hci0-renamed");

    const auto newAddr = *BdAddr::parse("AB:CD:EF:01:02:03");
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0033U, .address = newAddr});
    TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_AB_CD_EF_01_02_03")->connected);

    // Filter pattern & UUID misses + empty sender vanished
    DiscoveryFilter patF{};
    patF.pattern = "NoMatch";
    TEST_CHECK(mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.2", patF).has_value());
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.2").has_value());
    mgr.handleHciEvent(
        "hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = *BdAddr::parse("44:55:66:77:88:99")}}}
    );
    patF.pattern.clear();
    patF.uuids = {"111e"};
    TEST_CHECK(mgr.setDiscoveryFilter("/org/bluez/hci0", ":1.2", patF).has_value());
    mgr.handleHciEvent(
        "hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = *BdAddr::parse("44:55:66:77:88:99")}}}
    );
    mgr.onBusOwnerVanished("");
    mgr.onBusOwnerVanished(":1.2");
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0033U, .enabled = 1U});
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{});
    mgr.handleHciEvent("hci0", hci::EvtCommandStatus{});
    mgr.handleHciEvent("hci0", hci::EvtIoCapabilityResponse{.address = daddr});

    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", dpath).has_value());
    TEST_CHECK(!mgr.removeDevice("/missing", dpath).has_value());
  }

  void testManagerAdditionalEdgeCases() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.1", "/org/test/Agent", "DisplayYesNo").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto aaddr = *BdAddr::parse("AA:BB:CC:DD:EE:02");
    backend.m_adapters.push_back(
        AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = aaddr, .name = "edge-hci0", .powered = true}
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    // DiscoverableTimeout / PairableTimeout updated while Discoverable / Pairable already true
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(true), 110U).has_value()
    );
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "DiscoverableTimeout", PropertyValue::fromUint32(45U), 120U)
                   .has_value());
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Pairable", PropertyValue::fromBool(true), 130U).has_value());
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "PairableTimeout", PropertyValue::fromUint32(30U), 140U).has_value()
    );

    // Connect device, test already-connected connectAsync, removeDevice while connected & missing device
    const auto daddr = *BdAddr::parse("12:34:56:78:9A:BC");
    const std::string dpath = "/org/bluez/hci0/dev_12_34_56_78_9A_BC";
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = daddr}}});
    TEST_CHECK(!mgr.removeDevice("/org/bluez/hci0", "/org/bluez/hci0/dev_00_00_00_00_00_01").has_value());
    bool done = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      done = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0041U, .address = daddr});
    TEST_CHECK(done);

    bool alreadyDone = false;
    mgr.connectDeviceAsync(dpath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      alreadyDone = true;
    });
    TEST_CHECK(alreadyDone);

    // Cancel pending pairing, then pair device and test already-paired rejection
    bool cancelDone = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      cancelDone = true;
    });
    TEST_CHECK(!mgr.cancelPairing("/org/bluez/hci0/dev_00_00_00_00_00_01").has_value());
    TEST_CHECK(mgr.cancelPairing(dpath).has_value());
    TEST_CHECK(cancelDone);

    bool pairDone = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      pairDone = true;
    });
    mgr.handleHciEvent("hci0", hci::EvtAuthenticationComplete{.status = 0U, .handle = 0x0041U});
    TEST_CHECK(pairDone);

    bool alreadyPairedDone = false;
    mgr.pairDeviceAsync(dpath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      alreadyPairedDone = true;
    });
    TEST_CHECK(alreadyPairedDone);

    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", dpath).has_value());

    // Powered off rejects connectDeviceAsync & pairDeviceAsync
    const auto d2 = *BdAddr::parse("12:34:56:78:9A:BD");
    const std::string d2path = "/org/bluez/hci0/dev_12_34_56_78_9A_BD";
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = d2}}});
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 150U).has_value());
    bool offConnDone = false;
    mgr.connectDeviceAsync(d2path, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      offConnDone = true;
    });
    TEST_CHECK(offConnDone);
    bool offPairDone = false;
    mgr.pairDeviceAsync(d2path, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      offPairDone = true;
    });
    TEST_CHECK(offPairDone);
  }

} // namespace

int main() {
  using namespace bsdbluezd;
  testNetgraphBackend();

  test::MockAdapterBackend backend;
  MemoryDeviceStore store;
  const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
  const auto airpodsAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
  const auto preConnAddr = *BdAddr::parse("70:88:99:AA:BB:CC");

  DeviceState preDev{};
  preDev.adapterPath = "/org/bluez/hci0";
  preDev.address = airpodsAddr;
  preDev.path = deviceObjectPath("/org/bluez/hci0", airpodsAddr);
  preDev.name = "AirPods";
  preDev.alias = "AirPods";
  TEST_CHECK(store.saveDevice(adapterAddr, preDev).has_value());
  TEST_CHECK(store.saveAdapter(AdapterState{.address = adapterAddr, .alias = "SavedAlias"}).has_value());
  store.setLegacyKeys({
      HcsecdKeyEntry{.address = BdAddr{}},
      HcsecdKeyEntry{.address = airpodsAddr, .name = "AirPods Pro 2", .hasKey = true, .key = {1}},
      HcsecdKeyEntry{.address = *BdAddr::parse("55:44:33:22:11:00"), .name = "Legacy Key", .hasKey = true, .key = {2}},
  });

  AgentRegistry agents;
  TEST_CHECK(agents.registerAgent(":1.10", "/org/noctalia/BluetoothAgent", "KeyboardDisplay").has_value());
  test::MockAgentClient agentClient;
  test::MockNotifier notifier;
  backend.m_adapters.push_back(
      AdapterInfo{
          .id = "hci0",
          .netgraphNode = "ubt0hci",
          .address = adapterAddr,
          .name = "flowx13",
          .powered = true,
          .discoverable = true,
          .pairable = true,
          .activeConnections = {preConnAddr},
      }
  );

  BluetoothManager mgr(
      backend, store, agents, agentClient, notifier,
      ManagerOptions{.defaultDiscoverableTimeout = 10, .defaultPairableTimeout = 20}
  );
  backend.m_failEnumerate = true;
  TEST_CHECK(!mgr.initialize(1000).has_value());
  backend.m_failEnumerate = false;
  TEST_CHECK(mgr.initialize(1000).has_value());
  TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->alias == "SavedAlias");
  TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_6C_12_70_1E_F8_90")->paired);
  TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC")->connected);
  TEST_CHECK(BluetoothManager::supportedDiscoveryFilters().size() == 7U);

  backend.m_adapters[0].name = "flowx13-v2";
  backend.m_adapters[0].discoverable = false;
  backend.m_adapters[0].pairable = false;
  backend.m_adapters[0].powered = false;

  const auto sonyAddr = *BdAddr::parse("11:22:33:44:55:66");
  testManagerAdapterAndDiscovery(mgr, backend, sonyAddr);
  testManagerPairingAndConnect(mgr, backend, agentClient, sonyAddr);
  testManagerErrorBranches();
  testManagerAdditionalEdgeCases();
  return 0;
}

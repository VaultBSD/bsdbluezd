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

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
#include <unistd.h>
#endif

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
    Result<int> openL2capHoldSocket(const BdAddr& /*local*/, const BdAddr& /*remote*/) override {
      if (m_failL2cap) {
        return makeError(BluezError::Failed, "l2cap fail");
      }
      return m_nextL2capFd++;
    }
    void closeL2capSocket(int fd) noexcept override { m_closedL2capFds.push_back(fd); }

    bool m_failEnum = false;
    bool m_failOpen = false;
    bool m_failRead = false;
    bool m_failL2cap = false;
    int m_closedFd = -1;
    int m_nextL2capFd = 77;
    std::vector<int> m_closedL2capFds;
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
    TEST_CHECK(!ng.querySdpUuids("hci0", raddr).empty());
    TEST_CHECK(sys.m_closedL2capFds == std::vector<int>{77});
    sys.m_failL2cap = true;
    TEST_CHECK(!ng.connectDevice("hci0", raddr).has_value());
    sys.m_failL2cap = false;
    TEST_CHECK(ng.pairDevice("hci0", raddr).has_value());
    TEST_CHECK(ng.cancelPairing("hci0", raddr).has_value());
    TEST_CHECK(ng.disconnectDevice("hci0", 0x000CU).has_value());
    TEST_CHECK(ng.sendHciCommand("hci0", hci::buildSimpleCmd(hci::kOpInquiryCancel)).has_value());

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

    // Verbose logging, L2CAP hold lifecycle, non-ubt adapter naming, and destructor cleanup.
    class VerboseMockSyscalls final : public IFreeBsdBtSyscalls {
    public:
      Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view /*prefix*/) override {
        return std::vector<AdapterInfo>{
            AdapterInfo{
                .id = "",
                .netgraphNode = "hci1",
                .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
                .name = "hci1",
                .powered = true,
                .activeConnections = {ActiveConnection{
                    .address = *BdAddr::parse("70:88:99:AA:BB:CC"), .handle = 0x0200U
                }},
            },
            AdapterInfo{
                .id = "",
                .netgraphNode = "custom",
                .address = *BdAddr::parse("B0:60:88:AE:1B:C2"),
                .name = "custom",
                .powered = true,
            },
        };
      }
      Result<int> openHciSocket(std::string_view /*node*/) override { return 55; }
      void closeHciSocket(int fd) noexcept override { m_closedHci.push_back(fd); }
      Result<void> writeHciPacket(int /*fd*/, std::span<const std::uint8_t> pkt) override {
        m_tx.emplace_back(pkt.begin(), pkt.end());
        return {};
      }
      Result<std::vector<std::uint8_t>> readHciPacket(int /*fd*/) override {
        if (m_rx.empty()) {
          return std::vector<std::uint8_t>{};
        }
        auto pkt = std::move(m_rx.front());
        m_rx.erase(m_rx.begin());
        return pkt;
      }
      std::vector<std::string> querySdpUuids(const BdAddr& /*l*/, const BdAddr& /*r*/) override { return {}; }
      Result<int> openL2capHoldSocket(const BdAddr& /*l*/, const BdAddr& /*r*/) override {
        if (m_returnNotSupported) {
          return makeError(BluezError::NotSupported, "no l2cap");
        }
        if (m_failL2cap) {
          return makeError(BluezError::Failed, "busy");
        }
        return m_nextFd++;
      }
      void closeL2capSocket(int fd) noexcept override { m_closedL2cap.push_back(fd); }

      bool m_failL2cap = false;
      bool m_returnNotSupported = false;
      int m_nextFd = 90;
      std::vector<int> m_closedHci;
      std::vector<int> m_closedL2cap;
      std::vector<std::vector<std::uint8_t>> m_tx;
      std::vector<std::vector<std::uint8_t>> m_rx;
    } vsys;

    {
      FreeBsdNetgraphBackend ngVerbose(vsys, "ubt", false, true);
      TEST_CHECK(ngVerbose.helperFileDescriptor() == -1);
      const auto vads = ngVerbose.enumerateAdapters();
      TEST_CHECK(vads.has_value() && vads->size() == 2U && vads->at(0).id == "hci1" && vads->at(1).id == "hci0");
      TEST_CHECK(ngVerbose.openAdapter("hci1").has_value());

      const auto d1 = *BdAddr::parse("6C:12:70:1E:F8:90");
      const auto d1Le = d1.toLittleEndian();
      // Open twice replaces first hold socket (fd=90 closed), then failure path, then NotSupported fallback.
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      vsys.m_failL2cap = true;
      TEST_CHECK(!ngVerbose.connectDevice("hci1", d1).has_value());
      vsys.m_failL2cap = false;
      vsys.m_returnNotSupported = true;
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      vsys.m_returnNotSupported = false;
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
      const bool hasBta2dpd = (::access("/usr/local/sbin/bta2dpd", X_OK) == 0);
      const bool hasBthfpd = (::access("/usr/local/sbin/bthfpd", X_OK) == 0);
#else
      constexpr bool hasBta2dpd = true;
      constexpr bool hasBthfpd = true;
#endif
      const auto a2dpRes = ngVerbose.setAudioSession(
          "hci1", d1,
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Aac,
              .quality = AudioQuality::High,
              .sampleRate = 48000U,
          }
      );
      if (hasBta2dpd) {
        TEST_CHECK(a2dpRes.has_value());
      } else {
        TEST_CHECK(!a2dpRes.has_value() && a2dpRes.error().code == BluezError::NotAvailable);
      }
      const auto swRes = ngVerbose.switchAudioCodec(
          "hci1", d1,
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Sbc,
              .quality = AudioQuality::Medium,
              .sampleRate = 48000U,
          }
      );
      if (hasBta2dpd) {
        TEST_CHECK(swRes.has_value());
      } else {
        TEST_CHECK(!swRes.has_value() && swRes.error().code == BluezError::NotAvailable);
      }
      const auto hfpRes = ngVerbose.setAudioSession(
          "hci1", d1,
          AudioSessionRequest{
              .profile = AudioProfile::HfpHf,
              .codec = AudioCodec::Msbc,
              .quality = AudioQuality::High,
              .sampleRate = 16000U,
          }
      );
      if (hasBthfpd) {
        TEST_CHECK(hfpRes.has_value());
      } else {
        TEST_CHECK(!hfpRes.has_value() && hfpRes.error().code == BluezError::NotAvailable);
      }
      ngVerbose.stopAudioSession("hci1", d1);

      // Failed ACL Connection_Complete closes hold fd=91; succeeding ACL Connection_Complete + Disconnection_Complete
      // cleans hold fd=92.
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      vsys.m_rx.push_back({
          hci::kHciPacketEvent,
          hci::kEvtConnectionComplete,
          11,
          0x04U,
          0x00,
          0x00,
          d1Le[0],
          d1Le[1],
          d1Le[2],
          d1Le[3],
          d1Le[4],
          d1Le[5],
          hci::kLinkTypeAcl,
          0x00U,
      });
      TEST_CHECK(ngVerbose.processEvents(55).has_value());
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      vsys.m_rx.push_back({
          hci::kHciPacketEvent,
          hci::kEvtConnectionComplete,
          11,
          0x00U,
          0x01,
          0x02,
          d1Le[0],
          d1Le[1],
          d1Le[2],
          d1Le[3],
          d1Le[4],
          d1Le[5],
          hci::kLinkTypeAcl,
          0x00U,
      });
      vsys.m_rx.push_back({hci::kHciPacketEvent, hci::kEvtAuthenticationComplete, 3, 0x00U, 0x01, 0x02});
      vsys.m_rx.push_back({hci::kHciPacketEvent, hci::kEvtEncryptionChange, 4, 0x00U, 0x01, 0x02, 0x01U});
      vsys.m_rx.push_back(
          {hci::kHciPacketEvent, hci::kEvtLinkKeyRequest, 6, d1Le[0], d1Le[1], d1Le[2], d1Le[3], d1Le[4], d1Le[5]}
      );
      vsys.m_rx.push_back({
          hci::kHciPacketEvent,
          hci::kEvtLinkKeyNotification,
          23,
          d1Le[0],
          d1Le[1],
          d1Le[2],
          d1Le[3],
          d1Le[4],
          d1Le[5],
          1,
          2,
          3,
          4,
          5,
          6,
          7,
          8,
          9,
          10,
          11,
          12,
          13,
          14,
          15,
          16,
          0x04U,
      });
      vsys.m_rx.push_back({hci::kHciPacketEvent, hci::kEvtCommandComplete, 4, 1, 0x0AU, 0x0CU, 0x0CU});
      vsys.m_rx.push_back({hci::kHciPacketEvent, hci::kEvtCommandStatus, 4, 0x02U, 1, 0x06U, 0x04U});
      vsys.m_rx.push_back({hci::kHciPacketEvent, hci::kEvtDisconnectionComplete, 4, 0x00U, 0x01, 0x02, 0x16U});
      TEST_CHECK(ngVerbose.processEvents(55).has_value());

      // Disconnect active seeded handle 0x0200 and leave one hold fd=93 open across ~FreeBsdNetgraphBackend.
      const auto seeded = *BdAddr::parse("70:88:99:AA:BB:CC");
      TEST_CHECK(ngVerbose.connectDevice("hci1", seeded).has_value());
      TEST_CHECK(ngVerbose.disconnectDevice("hci1", 0x0200U).has_value());
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
    }
    TEST_CHECK(vsys.m_closedL2cap.size() >= 5U);
    TEST_CHECK(vsys.m_closedHci == std::vector<int>{55});

    {
      FreeBsdNetgraphBackend ngHelper(vsys, "ubt", false, false);
      TEST_CHECK(ngHelper.helperFileDescriptor() == -1);
      const auto prep = ngHelper.prepareForSandbox();
      TEST_CHECK(prep.has_value());
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
      TEST_CHECK(*prep >= 0);
      TEST_CHECK(ngHelper.helperFileDescriptor() == *prep);
      const auto prepAgain = ngHelper.prepareForSandbox();
      TEST_CHECK(prepAgain.has_value() && *prepAgain == *prep);
#else
      TEST_CHECK(*prep == -1);
      TEST_CHECK(ngHelper.helperFileDescriptor() == -1);
#endif
    }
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
    TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC")->aclHandle == 0x0200U);
    TEST_CHECK(mgr.disconnectDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC").has_value());
    TEST_CHECK(!backend.m_disconnectedHandles.empty() && backend.m_disconnectedHandles.back() == 0x0200U);
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0200U, .reason = 0x16U});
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
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(true), 160U).has_value());

    // Non-ACL (eSCO / SCO) Connection_Complete must be ignored and not clobber dev.aclHandle
    const auto headsetAddr = *BdAddr::parse("12:34:56:78:9A:BE");
    const std::string headsetPath = "/org/bluez/hci0/dev_12_34_56_78_9A_BE";
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = headsetAddr}}});
    backend.m_sdpUuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
    bool bothConnDone = false;
    bool bothPairDone = false;
    mgr.connectDeviceAsync(headsetPath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      bothConnDone = true;
    });
    mgr.pairDeviceAsync(headsetPath, ":1.1", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      bothPairDone = true;
    });
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0200U,
            .address = headsetAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 0U
        }
    );
    TEST_CHECK(bothConnDone);
    TEST_CHECK(!bothPairDone);
    mgr.handleHciEvent("hci0", hci::EvtAuthenticationComplete{.status = 0U, .handle = 0x0200U});
    TEST_CHECK(bothPairDone);
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0200U, .enabled = 1U});
    TEST_CHECK(mgr.getDevice(headsetPath)->connected);
    TEST_CHECK(mgr.getDevice(headsetPath)->servicesResolved);
    TEST_CHECK(mgr.getDevice(headsetPath)->aclHandle == 0x0200U);
    TEST_CHECK(backend.m_audioStarts.size() == 1U);

    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0201U,
            .address = headsetAddr,
            .linkType = hci::kLinkTypeEsco,
            .encryptionEnabled = 1U
        }
    );
    TEST_CHECK(mgr.getDevice(headsetPath)->aclHandle == 0x0200U);

    backend.m_failNextOp = true;
    TEST_CHECK(!mgr.disconnectDevice(headsetPath).has_value());

    backend.m_callSequence.clear();
    TEST_CHECK(mgr.disconnectDevice(headsetPath).has_value());
    TEST_CHECK(!backend.m_disconnectedHandles.empty() && backend.m_disconnectedHandles.back() == 0x0200U);
    TEST_CHECK(backend.m_callSequence.size() == 2U && backend.m_callSequence[0] == "stopAudio");
    TEST_CHECK(backend.m_callSequence[1] == "disconnect");
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0200U, .reason = 0x16U});

    // Zero-handle connection disconnects immediately in manager state without waiting for DisconnectionComplete.
    const auto zeroHandleAddr = *BdAddr::parse("12:34:56:78:9A:BF");
    const std::string zeroHandlePath = "/org/bluez/hci0/dev_12_34_56_78_9A_BF";
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0U,
            .address = zeroHandleAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U
        }
    );
    TEST_CHECK(mgr.getDevice(zeroHandlePath)->connected);
    TEST_CHECK(mgr.disconnectDevice(zeroHandlePath).has_value());
    TEST_CHECK(!mgr.getDevice(zeroHandlePath)->connected);

    // removeDevice with pending async connect notifies waiters of removal.
    bool removedPending = false;
    mgr.connectDeviceAsync(zeroHandlePath, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      removedPending = true;
    });
    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", zeroHandlePath).has_value());
    TEST_CHECK(removedPending);
  }

  void testAudioProfileAndCodecSwitching() {
    // 1. Verify FreeBsdNetgraphBackend::buildAudioDaemonArgs exact CLI flags for bta2dpd and bthfpd.
    {
      const auto a2dpArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
          "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Aac,
              .quality = AudioQuality::High,
              .sampleRate = 48000U,
          },
          true
      );
      TEST_CHECK(
          a2dpArgs
          == (std::vector<std::string>{
              "/usr/local/sbin/bta2dpd", "-f", "-k", "-u", "ubt0hci", "-d", "6C:12:70:1E:F8:90", "-c", "aac", "-q",
              "high", "-r", "48000", "-n", "dsp.bta2dp", "-v"
          })
      );

      const auto sbcArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
          "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Sbc,
              .quality = AudioQuality::Medium,
              .sampleRate = 44100U,
          },
          false
      );
      TEST_CHECK(
          sbcArgs
          == (std::vector<std::string>{
              "/usr/local/sbin/bta2dpd", "-f", "-k", "-u", "ubt0hci", "-d", "6C:12:70:1E:F8:90", "-c", "sbc", "-q",
              "medium", "-r", "44100", "-n", "dsp.bta2dp"
          })
      );

      const auto hfpArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
          "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
          AudioSessionRequest{
              .profile = AudioProfile::HfpHf,
              .codec = AudioCodec::Cvsd,
              .quality = AudioQuality::Low,
              .sampleRate = 8000U,
          },
          false
      );
      TEST_CHECK(
          hfpArgs
          == (std::vector<std::string>{
              "/usr/local/sbin/bthfpd", "-f", "-k", "-u", "ubt0hci", "-b", "ubt0", "-d", "6C:12:70:1E:F8:90", "-p",
              "auto", "-c", "cvsd", "-n", "dsp.bthfp"
          })
      );

      const auto hfpMsbcVerboseArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
          "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
          AudioSessionRequest{
              .profile = AudioProfile::HfpHf,
              .codec = AudioCodec::Msbc,
              .quality = AudioQuality::High,
              .sampleRate = 16000U,
          },
          true
      );
      TEST_CHECK(
          hfpMsbcVerboseArgs
          == (std::vector<std::string>{
              "/usr/local/sbin/bthfpd", "-f", "-k", "-u", "ubt0hci", "-b", "ubt0", "-d", "6C:12:70:1E:F8:90", "-p",
              "auto", "-c", "msbc", "-n", "dsp.bthfp", "-v"
          })
      );
      TEST_CHECK(
          FreeBsdNetgraphBackend::buildAudioDaemonArgs(
              "ubt0hci", "ubt0", "6C:12:70:1E:F8:90", AudioSessionRequest{.profile = AudioProfile::Off}, false
          )
              .empty()
      );

      MockBtSyscalls localSys;
      FreeBsdNetgraphBackend localBackend(localSys, "ubt", true, true);
      TEST_CHECK(localBackend.enumerateAdapters().has_value());
      TEST_CHECK(localBackend.openAdapter("hci0").has_value());
      const auto probeAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
      TEST_CHECK(!localBackend.hasL2capHold("hci0", probeAddr));
      TEST_CHECK(!localBackend.hasL2capHold("missing", probeAddr));
      TEST_CHECK(
          localBackend.setAudioSession("hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::Off}).has_value()
      );
      TEST_CHECK(localBackend.hasL2capHold("hci0", probeAddr));
      TEST_CHECK(!localBackend.querySdpUuids("hci0", probeAddr).empty());
      TEST_CHECK(!localBackend.hasL2capHold("hci0", probeAddr));
      const auto swOff =
          localBackend.switchAudioCodec("hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::Off});
      TEST_CHECK(!swOff.has_value() && swOff.error().code == BluezError::NotSupported);
    }

    // 2. Full BluetoothManager profile/codec switching, ConnectProfile/DisconnectProfile, and persistence.
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto hpAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
    const std::string hpPath = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90";
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    backend.m_sdpUuids = {
        "0000110b-0000-1000-8000-00805f9b34fb",
        "0000111e-0000-1000-8000-00805f9b34fb",
    };
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = hpAddr}}});
    TEST_CHECK(!mgr.getDevice(hpPath)->audio.present());

    bool connOk = false;
    mgr.connectDeviceAsync(hpPath, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      connOk = true;
    });
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0101U,
            .address = hpAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    TEST_CHECK(connOk);
    const auto dev1 = mgr.getDevice(hpPath);
    TEST_CHECK(dev1.has_value());
    TEST_CHECK(dev1->audio.present());
    TEST_CHECK(dev1->audio.availableProfiles == (std::vector<std::string>{"a2dp_sink", "hfp_hf", "off"}));
    TEST_CHECK(dev1->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(dev1->audio.activeCodec() == AudioCodec::Aac);
    TEST_CHECK(dev1->audio.quality == AudioQuality::High);
    TEST_CHECK(dev1->audio.dspDevice == "/dev/dsp.bta2dp");
    TEST_CHECK(dev1->audio.sampleRate == 48000U);
    TEST_CHECK(dev1->audio.channels == 2U);
    TEST_CHECK(!backend.m_audioStarts.empty());
    TEST_CHECK(backend.m_audioStarts.back().second.profile == AudioProfile::A2dpSink);
    TEST_CHECK(backend.m_audioStarts.back().second.codec == AudioCodec::Aac);

    // Switch A2DP codec AAC -> SBC (medium)
    TEST_CHECK(mgr.setAudioCodec(hpPath, "sbc", "medium").has_value());
    TEST_CHECK(!backend.m_codecSwitches.empty());
    TEST_CHECK(backend.m_codecSwitches.back().second.codec == AudioCodec::Sbc);
    TEST_CHECK(backend.m_codecSwitches.back().second.quality == AudioQuality::Medium);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.activeCodec() == AudioCodec::Sbc);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.quality == AudioQuality::Medium);

    // Validation errors
    TEST_CHECK(mgr.setAudioProfile(hpPath, "bad_prof").error().code == BluezError::InvalidArguments);
    TEST_CHECK(mgr.setAudioCodec(hpPath, "msbc", "high").error().code == BluezError::InvalidArguments);
    TEST_CHECK(mgr.setAudioCodec(hpPath, "aac", "ultra").error().code == BluezError::InvalidArguments);

    // Switch to HFP via ConnectProfile("111e") without dropping ACL
    bool profDone = false;
    mgr.connectProfileAsync(hpPath, "111e", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      profDone = true;
    });
    TEST_CHECK(profDone);
    TEST_CHECK(backend.m_disconnectedHandles.empty());
    const auto devHfp = mgr.getDevice(hpPath);
    TEST_CHECK(devHfp->audio.activeProfile == AudioProfile::HfpHf);
    TEST_CHECK(devHfp->audio.activeCodec() == AudioCodec::Msbc);
    TEST_CHECK(devHfp->audio.dspDevice == "/dev/dsp.bthfp");
    TEST_CHECK(devHfp->audio.sampleRate == 16000U);
    TEST_CHECK(devHfp->audio.channels == 1U);

    // Live HFP codec switch mSBC -> CVSD (keep quality with empty string)
    TEST_CHECK(mgr.setAudioCodec(hpPath, "cvsd", "").has_value());
    TEST_CHECK(backend.m_codecSwitches.back().second.profile == AudioProfile::HfpHf);
    TEST_CHECK(backend.m_codecSwitches.back().second.codec == AudioCodec::Cvsd);
    TEST_CHECK(backend.m_codecSwitches.back().second.sampleRate == 8000U);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.sampleRate == 8000U);

    // DisconnectProfile("111e") sets audio to off without dropping ACL
    backend.m_l2capHolds[hpAddr.toString()] = true;
    TEST_CHECK(mgr.disconnectProfile(hpPath, "111e").has_value());
    TEST_CHECK(backend.m_disconnectedHandles.empty());
    TEST_CHECK(mgr.getDevice(hpPath)->connected);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.dspDevice.empty());
    TEST_CHECK(mgr.getDevice(hpPath)->audio.sampleRate == 0U);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.channels == 0U);
    TEST_CHECK(mgr.setAudioCodec(hpPath, "aac", "high").error().code == BluezError::NotSupported);

    // DisconnectProfile while off & hold present still keeps ACL; releasing hold then drops ACL.
    TEST_CHECK(mgr.disconnectProfile(hpPath, "111e").has_value());
    TEST_CHECK(backend.m_disconnectedHandles.empty());
    backend.m_l2capHolds.clear();
    TEST_CHECK(mgr.disconnectProfile(hpPath, "111e").has_value());
    TEST_CHECK(backend.m_disconnectedHandles.size() == 1U && backend.m_disconnectedHandles[0] == 0x0101U);

    // Switch back to A2DP before disconnecting and verify saved preferences survive manager re-init.
    TEST_CHECK(mgr.setAudioProfile(hpPath, "a2dp_sink").has_value());
    TEST_CHECK(mgr.getDevice(hpPath)->audio.preferredA2dpCodec == AudioCodec::Sbc);
    TEST_CHECK(mgr.getDevice(hpPath)->audio.preferredHfpCodec == AudioCodec::Cvsd);

    test::MockNotifier notifier2;
    BluetoothManager mgr2(backend, store, agents, agentClient, notifier2);
    TEST_CHECK(mgr2.initialize(200U).has_value());
    const auto reloaded = mgr2.getDevice(hpPath);
    TEST_CHECK(reloaded.has_value());
    TEST_CHECK(reloaded->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(reloaded->audio.preferredA2dpCodec == AudioCodec::Sbc);
    TEST_CHECK(reloaded->audio.preferredHfpCodec == AudioCodec::Cvsd);
    TEST_CHECK(reloaded->audio.quality == AudioQuality::Medium);
  }

  void testMultiDeviceExclusiveAudio() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto dev1Addr = *BdAddr::parse("6C:12:70:1E:F8:90");
    const auto dev2Addr = *BdAddr::parse("77:88:99:AA:BB:CC");
    const auto dev3Addr = *BdAddr::parse("88:99:AA:BB:CC:DD");
    const std::string dev1Path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90";
    const std::string dev2Path = "/org/bluez/hci0/dev_77_88_99_AA_BB_CC";
    const std::string dev3Path = "/org/bluez/hci0/dev_88_99_AA_BB_CC_DD";

    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    backend.m_sdpUuids = {
        "0000110b-0000-1000-8000-00805f9b34fb",
        "0000111e-0000-1000-8000-00805f9b34fb",
    };

    // Connect device 1 -> becomes active A2DP device.
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0101U,
            .address = dev1Addr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    TEST_CHECK(mgr.getDevice(dev1Path)->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(mgr.getDevice(dev1Path)->audio.dspDevice == "/dev/dsp.bta2dp");
    std::ignore = notifier.takeEvents();

    // Connect device 2 -> preempts device 1 to Off and emits AudioPropertiesChanged for device 1.
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0102U,
            .address = dev2Addr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    const auto d1AfterD2 = mgr.getDevice(dev1Path);
    const auto d2AfterD2 = mgr.getDevice(dev2Path);
    TEST_CHECK(d2AfterD2->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(d2AfterD2->audio.dspDevice == "/dev/dsp.bta2dp");
    TEST_CHECK(d1AfterD2->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(d1AfterD2->audio.dspDevice.empty());
    TEST_CHECK(d1AfterD2->audio.sampleRate == 0U);
    TEST_CHECK(d1AfterD2->audio.channels == 0U);
    const auto evs1 = notifier.takeEvents();
    bool sawDev1AudioOff = false;
    for (const auto& ev : evs1) {
      if (ev.kind == ManagerEventKind::AudioPropertiesChanged
          && ev.objectPath == dev1Path
          && ev.device.has_value()
          && ev.device->audio.activeProfile == AudioProfile::Off
          && ev.device->audio.dspDevice.empty()) {
        sawDev1AudioOff = true;
      }
    }
    TEST_CHECK(sawDev1AudioOff);

    // Switch device 1 back to HFP via setAudioProfile -> preempts device 2 to Off.
    TEST_CHECK(mgr.setAudioProfile(dev1Path, "hfp_hf").has_value());
    const auto d1AfterHfp = mgr.getDevice(dev1Path);
    const auto d2AfterHfp = mgr.getDevice(dev2Path);
    TEST_CHECK(d1AfterHfp->audio.activeProfile == AudioProfile::HfpHf);
    TEST_CHECK(d1AfterHfp->audio.dspDevice == "/dev/dsp.bthfp");
    TEST_CHECK(d2AfterHfp->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(d2AfterHfp->audio.dspDevice.empty());
    TEST_CHECK(d2AfterHfp->audio.sampleRate == 0U);
    TEST_CHECK(d2AfterHfp->audio.channels == 0U);
    const auto evs2 = notifier.takeEvents();
    bool sawDev2AudioOff = false;
    for (const auto& ev : evs2) {
      if (ev.kind == ManagerEventKind::AudioPropertiesChanged
          && ev.objectPath == dev2Path
          && ev.device.has_value()
          && ev.device->audio.activeProfile == AudioProfile::Off
          && ev.device->audio.dspDevice.empty()) {
        sawDev2AudioOff = true;
      }
    }
    TEST_CHECK(sawDev2AudioOff);

    // Connect device 3 unencrypted (paired), then resolve SDP on EvtEncryptionChange -> preempts device 1.
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0103U,
            .address = dev3Addr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 0U,
        }
    );
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0103U, .enabled = 1U});
    TEST_CHECK(mgr.getDevice(dev3Path)->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(mgr.getDevice(dev1Path)->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(mgr.getDevice(dev1Path)->audio.dspDevice.empty());

    // syncAdapters with two pre-existing active audio connections keeps only one active audio session.
    test::MockAdapterBackend syncBackend;
    MemoryDeviceStore syncStore;
    test::MockNotifier syncNotifier;
    syncBackend.m_sdpUuids = {"0000110b-0000-1000-8000-00805f9b34fb"};
    syncBackend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
            .activeConnections = {
                ActiveConnection{.address = dev1Addr, .handle = 0x0201U},
                ActiveConnection{.address = dev2Addr, .handle = 0x0202U},
            },
        }
    );
    BluetoothManager syncMgr(syncBackend, syncStore, agents, agentClient, syncNotifier);
    TEST_CHECK(syncMgr.initialize(200U).has_value());
    TEST_CHECK(syncMgr.getDevice(dev1Path)->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(syncMgr.getDevice(dev1Path)->audio.dspDevice.empty());
    TEST_CHECK(syncMgr.getDevice(dev2Path)->audio.activeProfile == AudioProfile::A2dpSink);
    TEST_CHECK(syncMgr.getDevice(dev2Path)->audio.dspDevice == "/dev/dsp.bta2dp");
    TEST_CHECK(syncBackend.m_audioStarts.size() == 1U);
    TEST_CHECK(syncBackend.m_audioStarts.front().first == dev2Addr);
  }

} // namespace

int main() {
  using namespace bsdbluezd;
  testNetgraphBackend();
  testAudioProfileAndCodecSwitching();
  testMultiDeviceExclusiveAudio();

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
          .activeConnections = {ActiveConnection{.address = preConnAddr, .handle = 0x0200U}},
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
  const auto preConnDev = mgr.getDevice("/org/bluez/hci0/dev_70_88_99_AA_BB_CC");
  TEST_CHECK(preConnDev.has_value() && preConnDev->connected && preConnDev->aclHandle == 0x0200U);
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

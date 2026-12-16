/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/ble_protocol.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "platform/freebsd_netgraph_backend.hpp"
#include "tests/mock_backend.hpp"
#include "tests/test_check.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

  using namespace bsdbluezd;

  class MockBtSyscalls : public IFreeBsdBtSyscalls {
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
    const auto expectedPageTimeout = hci::buildWritePageTimeoutCmd(0x4000U);
    TEST_CHECK(std::ranges::count(sys.m_written, expectedPageTimeout) == 1);
    TEST_CHECK(ng.openAdapter("hci0").has_value());
    TEST_CHECK(ng.eventFileDescriptors() == std::vector<int>{42});
    TEST_CHECK(ng.setPowered("hci0", true).has_value());
    TEST_CHECK(std::ranges::count(sys.m_written, expectedPageTimeout) == 2);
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
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      TEST_CHECK(ngVerbose.hasL2capHold("hci1", d1));
      ngVerbose.cancelConnect("hci1", d1);
      TEST_CHECK(!ngVerbose.hasL2capHold("hci1", d1));
      ngVerbose.cancelConnect("missing-hci", d1);
      // Powering off adapter releases any open L2CAP hold sockets; querySdpUuids re-acquires active hold.
      TEST_CHECK(ngVerbose.connectDevice("hci1", d1).has_value());
      TEST_CHECK(ngVerbose.hasL2capHold("hci1", d1));
      (void)ngVerbose.querySdpUuids("hci1", d1);
      TEST_CHECK(ngVerbose.hasL2capHold("hci1", d1));
      TEST_CHECK(ngVerbose.setPowered("hci1", false).has_value());
      TEST_CHECK(!ngVerbose.hasL2capHold("hci1", d1));
      TEST_CHECK(ngVerbose.setPowered("hci1", true).has_value());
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

  void testManagerNonDefaultAgentRouting() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.1", "/org/default/Agent", "KeyboardDisplay").has_value());
    TEST_CHECK(agents.registerAgent(":1.2", "/org/client/Agent", "NoInputNoOutput").has_value());
    TEST_CHECK(agents.selectAgent()->ownerBusName == ":1.1");

    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("AA:BB:CC:DD:EE:03"),
            .name = "ssp-hci0",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    const auto devAddr = *BdAddr::parse("04:68:74:9D:F5:04");
    const std::string devPath = "/org/bluez/hci0/dev_04_68_74_9D_F5_04";
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = devAddr}}});

    // 1. Non-default client ":1.2" calls Pair() after an unowned connect op; all SSP/PIN prompts and IO cap
    //    must route to ":1.2" (/org/client/Agent), and cancelPairing must cancel on "/org/client/Agent".
    bool connDone = false;
    bool pairDone = false;
    mgr.connectDeviceAsync(devPath, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      connDone = true;
    });
    mgr.pairDeviceAsync(devPath, ":1.2", [&](Result<void> r) {
      TEST_CHECK(!r.has_value() && r.error().code == BluezError::AuthenticationCanceled);
      pairDone = true;
    });

    backend.m_sentCommands.clear();
    mgr.handleHciEvent("hci0", hci::EvtIoCapabilityRequest{.address = devAddr});
    TEST_CHECK(!backend.m_sentCommands.empty());
    TEST_CHECK(backend.m_sentCommands.back().size() == 13U);
    TEST_CHECK(backend.m_sentCommands.back()[10] == 0x03U); // NoInputNoOutput for ":1.2"

    agentClient.setAutoReply(false, PairingReply{.accepted = true});
    mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = devAddr, .numericValue = 111222U});
    TEST_CHECK(agentClient.lastAgent().ownerBusName == ":1.2");
    TEST_CHECK(agentClient.lastAgent().objectPath == "/org/client/Agent");
    agentClient.deliverPendingReply(PairingReply{.accepted = true});

    mgr.handleHciEvent("hci0", hci::EvtUserPasskeyRequest{.address = devAddr});
    TEST_CHECK(agentClient.lastAgent().ownerBusName == ":1.2");
    agentClient.deliverPendingReply(PairingReply{.accepted = true, .passkey = 654321U});

    mgr.handleHciEvent("hci0", hci::EvtUserPasskeyNotification{.address = devAddr, .passkey = 333444U});
    TEST_CHECK(agentClient.lastAgent().ownerBusName == ":1.2");

    mgr.handleHciEvent("hci0", hci::EvtPinCodeRequest{.address = devAddr});
    TEST_CHECK(agentClient.lastAgent().ownerBusName == ":1.2");
    agentClient.deliverPendingReply(PairingReply{.accepted = true, .pinCode = "1234"});

    TEST_CHECK(mgr.cancelPairing(devPath).has_value());
    TEST_CHECK(connDone && pairDone);
    TEST_CHECK(!agentClient.canceledAgents().empty());
    TEST_CHECK(agentClient.canceledAgents().back() == "/org/client/Agent");

    // 2. Default KeyboardDisplay agent maps to BR/EDR IO Cap 0x01 (DisplayYesNo), never 0x04,
    //    and unsolicited requests fall back to the default agent.
    backend.m_sentCommands.clear();
    mgr.handleHciEvent("hci0", hci::EvtIoCapabilityRequest{.address = devAddr});
    TEST_CHECK(!backend.m_sentCommands.empty());
    TEST_CHECK(backend.m_sentCommands.back().size() == 13U);
    TEST_CHECK(backend.m_sentCommands.back()[10] == 0x01U);

    mgr.handleHciEvent("hci0", hci::EvtUserConfirmationRequest{.address = devAddr, .numericValue = 555666U});
    TEST_CHECK(agentClient.lastAgent().ownerBusName == ":1.1");
    TEST_CHECK(agentClient.lastAgent().objectPath == "/org/default/Agent");
    agentClient.deliverPendingReply(PairingReply{.accepted = true});
  }

  void testManagerConnectCancelsDiscovery() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.1", "/org/default/Agent", "KeyboardDisplay").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("AA:BB:CC:DD:EE:04"),
            .name = "disc-hci0",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    const auto devAddr1 = *BdAddr::parse("10:20:30:40:50:01");
    const auto devAddr2 = *BdAddr::parse("10:20:30:40:50:02");
    const auto devAddr3 = *BdAddr::parse("10:20:30:40:50:03");
    const std::string devPath1 = "/org/bluez/hci0/dev_10_20_30_40_50_01";
    const std::string devPath2 = "/org/bluez/hci0/dev_10_20_30_40_50_02";
    const std::string devPath3 = "/org/bluez/hci0/dev_10_20_30_40_50_03";

    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = devAddr1}}});
    mgr.handleHciEvent("hci0", hci::EvtInquiryResult{.entries = {hci::DiscoveryEntry{.address = devAddr3}}});

    const auto hasDiscoveringFalseEvent = [](const std::vector<ManagerEvent>& evs) {
      return std::ranges::any_of(evs, [](const ManagerEvent& ev) {
        return ev.kind == ManagerEventKind::AdapterPropertiesChanged
            && ev.objectPath == "/org/bluez/hci0"
            && std::ranges::contains(ev.changedProperties, std::string("Discovering"))
            && ev.adapter.has_value()
            && !ev.adapter->discovering;
      });
    };

    // 1. connectDeviceAsync while Discovering == true cancels discovery and waits for Inquiry_Cancel completion.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);
    (void)notifier.takeEvents();
    backend.m_callSequence.clear();
    const int startsBefore = backend.m_startDiscoveryCount;
    bool asyncConnDone = false;
    mgr.connectDeviceAsync(devPath1, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      asyncConnDone = true;
    });
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery"}));
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discovering);
    TEST_CHECK(hasDiscoveringFalseEvent(notifier.takeEvents()));
    // InquiryComplete arriving after connect-triggered cancel flushes deferred connect and does not restart inquiry.
    mgr.handleHciEvent("hci0", hci::EvtInquiryComplete{.status = 0U});
    TEST_CHECK(backend.m_startDiscoveryCount == startsBefore);
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery", "connectDevice"}));
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0041U, .address = devAddr1});
    TEST_CHECK(asyncConnDone);

    // 2. connectDevice while Discovering == true cancels discovery and defers connectDevice until InquiryCancel
    // completes.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);
    (void)notifier.takeEvents();
    backend.m_callSequence.clear();
    const auto connRes = mgr.connectDevice("/org/bluez/hci0", devAddr2, AddressType::Public);
    TEST_CHECK(connRes.has_value() && *connRes == devPath2);
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery"}));
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discovering);
    TEST_CHECK(hasDiscoveringFalseEvent(notifier.takeEvents()));
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery", "connectDevice"}));

    // 3. pairDeviceAsync (not already connected with handle) while Discovering == true serializes Inquiry_Cancel first.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);
    (void)notifier.takeEvents();
    backend.m_callSequence.clear();
    bool pairDone = false;
    mgr.pairDeviceAsync(devPath3, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      pairDone = true;
    });
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery"}));
    TEST_CHECK(!mgr.getAdapter("/org/bluez/hci0")->discovering);
    TEST_CHECK(hasDiscoveringFalseEvent(notifier.takeEvents()));
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK((backend.m_callSequence == std::vector<std::string>{"stopDiscovery", "pairDevice"}));
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0x04U, .handle = 0U, .address = devAddr3});
    TEST_CHECK(pairDone);

    // 4. pairDeviceAsync when already connected with ACL handle keeps discovery untouched and sends AuthRequested.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);
    (void)notifier.takeEvents();
    backend.m_callSequence.clear();
    backend.m_sentCommands.clear();
    bool pairConnectedDone = false;
    mgr.pairDeviceAsync(devPath1, ":1.1", [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      pairConnectedDone = true;
    });
    TEST_CHECK(backend.m_callSequence.empty());
    TEST_CHECK(mgr.getAdapter("/org/bluez/hci0")->discovering);
    TEST_CHECK(!hasDiscoveringFalseEvent(notifier.takeEvents()));
    TEST_CHECK(backend.m_sentCommands.size() == 1U);
    mgr.handleHciEvent("hci0", hci::EvtAuthenticationComplete{.status = 0U, .handle = 0x0041U});
    TEST_CHECK(pairConnectedDone);
  }

  void testManagerConnectionReliability() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.1", "/org/default/Agent", "KeyboardDisplay").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("AA:BB:CC:DD:EE:10"),
            .name = "rel-hci0",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000U).has_value());

    const auto addrA = *BdAddr::parse("20:11:22:33:44:01");
    const auto addrB = *BdAddr::parse("20:11:22:33:44:02");
    const auto addrC = *BdAddr::parse("20:11:22:33:44:03");
    const auto addrD = *BdAddr::parse("20:11:22:33:44:04");
    const std::string pathA = "/org/bluez/hci0/dev_20_11_22_33_44_01";
    const std::string pathB = "/org/bluez/hci0/dev_20_11_22_33_44_02";
    const std::string pathC = "/org/bluez/hci0/dev_20_11_22_33_44_03";
    const std::string pathD = "/org/bluez/hci0/dev_20_11_22_33_44_04";
    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {
                hci::DiscoveryEntry{.address = addrA},
                hci::DiscoveryEntry{.address = addrB},
                hci::DiscoveryEntry{.address = addrC},
                hci::DiscoveryEntry{.address = addrD},
            }
        }
    );

    // a) StopDiscovery followed immediately by connectDeviceAsync waits for EvtCommandComplete(kOpInquiryCancel),
    //    EvtInquiryComplete, or 250ms tick() fallback before calling backend.connectDevice().
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.stopDiscovery("/org/bluez/hci0", ":1.1").has_value());
    backend.m_callSequence.clear();
    backend.m_connectedAddrs.clear();
    bool connADone = false;
    mgr.connectDeviceAsync(pathA, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      connADone = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.empty());
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK(backend.m_connectedAddrs == std::vector<BdAddr>{addrA});
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0051U, .address = addrA});
    TEST_CHECK(connADone);

    // 250ms tick() fallback releases deferred connect when neither EvtCommandComplete nor EvtInquiryComplete arrives.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.stopDiscovery("/org/bluez/hci0", ":1.1").has_value());
    backend.m_connectedAddrs.clear();
    bool connBDone = false;
    mgr.connectDeviceAsync(pathB, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      connBDone = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.empty());
    mgr.tick(1100U); // < 250ms fallback
    TEST_CHECK(backend.m_connectedAddrs.empty());
    mgr.tick(1250U); // >= 1000 + 250ms fallback
    TEST_CHECK(backend.m_connectedAddrs == std::vector<BdAddr>{addrB});
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0052U, .address = addrB});
    TEST_CHECK(connBDone);

    // b) EvtCommandStatus(kOpCreateConnection, 0x0C) retries once after 150ms, and repeated 0x0C or non-retryable
    //    error settles pending ops immediately without hanging.
    backend.m_connectedAddrs.clear();
    backend.m_canceledConnects.clear();
    bool retryErrSettled = false;
    Result<void> retryRes{};
    mgr.connectDeviceAsync(pathC, [&](Result<void> r) {
      retryRes = r;
      retryErrSettled = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.size() == 1U);
    // Success CommandStatus (0x00) does nothing.
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x00U, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(!retryErrSettled);
    // First 0x0C (Command Disallowed) closes hold socket and schedules 150ms retry.
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(!retryErrSettled);
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrC});
    mgr.tick(1350U); // +100ms (< 150ms)
    TEST_CHECK(backend.m_connectedAddrs.size() == 1U);
    mgr.tick(1400U); // 1250 + 150ms
    TEST_CHECK(backend.m_connectedAddrs.size() == 2U);
    // Second 0x0C settles immediately with error and invokes cancelConnect.
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(retryErrSettled);
    TEST_CHECK(!retryRes.has_value() && retryRes.error().code == BluezError::NotReady);
    TEST_CHECK(backend.m_canceledConnects.size() == 2U);

    // Non-retryable CommandStatus error (e.g. 0x07 Memory Capacity Exceeded) settles immediately on first error.
    backend.m_connectedAddrs.clear();
    backend.m_canceledConnects.clear();
    bool nonRetrySettled = false;
    Result<void> nonRetryRes{};
    mgr.connectDeviceAsync(pathC, [&](Result<void> r) {
      nonRetryRes = r;
      nonRetrySettled = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.size() == 1U);
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x07U, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(nonRetrySettled);
    TEST_CHECK(!nonRetryRes.has_value());
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrC});

    // c) Concurrent connectDeviceAsync calls for the same device coalesce into one backend.connectDevice() call
    //    and both callbacks settle when EvtConnectionComplete arrives.
    backend.m_connectedAddrs.clear();
    bool coal1 = false;
    bool coal2 = false;
    mgr.connectDeviceAsync(pathC, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      coal1 = true;
    });
    mgr.connectDeviceAsync(pathC, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      coal2 = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.size() == 1U);
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0053U, .address = addrC});
    TEST_CHECK(coal1 && coal2);

    // d) tick() expires stalled m_pendingOps after 18s (connect) and invokes cancelConnect.
    backend.m_connectedAddrs.clear();
    backend.m_canceledConnects.clear();
    bool timedOut = false;
    Result<void> timeoutRes{};
    mgr.connectDeviceAsync(pathD, [&](Result<void> r) {
      timeoutRes = r;
      timedOut = true;
    });
    TEST_CHECK(backend.m_connectedAddrs.size() == 1U);
    mgr.tick(1400U + 17999U);
    TEST_CHECK(!timedOut);
    TEST_CHECK(backend.m_canceledConnects.empty());
    mgr.tick(1400U + 18000U);
    TEST_CHECK(timedOut);
    TEST_CHECK(!timeoutRes.has_value() && timeoutRes.error().code == BluezError::ConnectionAttemptFailed);
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrD});

    // Stalled pair op stays alive past 18s and expires at 45s.
    backend.m_canceledConnects.clear();
    bool pairTimedOut = false;
    Result<void> pairTimeoutRes{};
    mgr.pairDeviceAsync(pathD, ":1.1", [&](Result<void> r) {
      pairTimeoutRes = r;
      pairTimedOut = true;
    });
    mgr.tick(19400U + 18000U);
    TEST_CHECK(!pairTimedOut);
    mgr.tick(19400U + 45000U);
    TEST_CHECK(pairTimedOut);
    TEST_CHECK(!pairTimeoutRes.has_value() && pairTimeoutRes.error().code == BluezError::ConnectionAttemptFailed);
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrD});

    // e) setNowMs() / nextDeadlineMs() tracking across InquiryCancel, 0x0C retry, and PendingOp expiry,
    //    plus cancelPairing and Powered=false hold-socket cleanup.
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());
    mgr.setNowMs(70000U);
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.stopDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{70250U});
    // Restarting discovery clears stale inquiryCancelPending when deferredConnects is empty.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());
    TEST_CHECK(mgr.stopDiscovery("/org/bluez/hci0", ":1.1").has_value());
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());

    // When inquiryCancelPending is true while a 0x0C retry has an earlier notBeforeMs, nextDeadlineMs()
    // reports inquiryCancelDeadlineMs (avoiding a busy-spin before inquiry cancel finishes).
    mgr.setNowMs(70500U);
    bool spinGuardSettled = false;
    mgr.connectDeviceAsync(pathD, [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      spinGuardSettled = true;
    });
    mgr.setNowMs(70510U);
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{70510U + 150U});
    mgr.setNowMs(70520U);
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.stopDiscovery("/org/bluez/hci0", ":1.1").has_value());
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{70520U + 250U});
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{70510U + 150U});
    mgr.tick(70510U + 150U);
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(spinGuardSettled);
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());

    // cancelPairing while unconnected invokes cancelConnect.
    backend.m_canceledConnects.clear();
    bool canceledPairCb = false;
    mgr.setNowMs(71000U);
    mgr.pairDeviceAsync(pathD, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value() && r.error().code == BluezError::AuthenticationCanceled);
      canceledPairCb = true;
    });
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{71000U + 45000U});
    mgr.setNowMs(71010U);
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpCreateConnection}
    );
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{71010U + 150U});
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrD});
    backend.m_canceledConnects.clear();
    TEST_CHECK(mgr.cancelPairing(pathD).has_value());
    TEST_CHECK(canceledPairCb);
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrD});
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());

    // Powered=false while connect is pending invokes cancelConnect and clears deadlines.
    backend.m_canceledConnects.clear();
    bool offPendingCb = false;
    mgr.setNowMs(72000U);
    mgr.connectDeviceAsync(pathD, [&](Result<void> r) {
      TEST_CHECK(!r.has_value() && r.error().code == BluezError::NotReady);
      offPendingCb = true;
    });
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{72000U + 18000U});
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 72050U).has_value()
    );
    TEST_CHECK(offPendingCb);
    TEST_CHECK(backend.m_canceledConnects == std::vector<BdAddr>{addrD});
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());
  }

  void testManagerDeadlinesAndErrorFallbacks() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.1", "/org/default/Agent", "KeyboardDisplay").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("AA:BB:CC:DD:EE:11"),
            .name = "fallback-hci0",
            .powered = true,
        }
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000U).has_value());

    const auto addrB = *BdAddr::parse("20:11:22:33:44:12");
    const auto addrC = *BdAddr::parse("20:11:22:33:44:13");
    const auto addrD = *BdAddr::parse("20:11:22:33:44:14");
    const auto addrE = *BdAddr::parse("20:11:22:33:44:15");
    const std::string pathB = "/org/bluez/hci0/dev_20_11_22_33_44_12";
    const std::string pathC = "/org/bluez/hci0/dev_20_11_22_33_44_13";
    const std::string pathD = "/org/bluez/hci0/dev_20_11_22_33_44_14";
    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {
                hci::DiscoveryEntry{.address = addrB},
                hci::DiscoveryEntry{.address = addrC},
                hci::DiscoveryEntry{.address = addrD},
            }
        }
    );

    // Exercise Discoverable/Pairable deadlines in nextDeadlineMs().
    mgr.setNowMs(73000U);
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "DiscoverableTimeout", PropertyValue::fromUint32(5U), 73000U)
                   .has_value());
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(true), 73000U).has_value()
    );
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{78000U});
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "PairableTimeout", PropertyValue::fromUint32(3U), 73000U).has_value()
    );
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Pairable", PropertyValue::fromBool(true), 73000U).has_value()
    );
    TEST_CHECK(mgr.nextDeadlineMs() == std::optional<std::uint64_t>{76000U});
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Discoverable", PropertyValue::fromBool(false), 73010U).has_value()
    );
    TEST_CHECK(
        mgr.setAdapterProperty("/org/bluez/hci0", "Pairable", PropertyValue::fromBool(false), 73010U).has_value()
    );
    TEST_CHECK(!mgr.nextDeadlineMs().has_value());

    // Duplicate deferred-connect merge + executeReadyConnects error settling.
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    bool deferredErrCb = false;
    Result<void> deferredErrRes{};
    mgr.connectDeviceAsync(pathB, [&](Result<void> r) {
      deferredErrRes = r;
      deferredErrCb = true;
    });
    const auto dupConnRes = mgr.connectDevice("/org/bluez/hci0", addrB, AddressType::Public);
    TEST_CHECK(dupConnRes.has_value());
    backend.m_failNextOp = true;
    mgr.handleHciEvent("hci0", hci::EvtCommandComplete{.opcode = hci::kOpInquiryCancel, .status = 0U});
    TEST_CHECK(deferredErrCb);
    TEST_CHECK(!deferredErrRes.has_value() && deferredErrRes.error().code == BluezError::ConnectionAttemptFailed);

    // stopDiscovery() failures across connectDeviceAsync, pairDeviceAsync, and sync connectDevice.
    backend.m_connectedAddrs.clear();
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    backend.m_failNextOp = true;
    bool failStopAsyncDone = false;
    mgr.connectDeviceAsync(pathC, [&](Result<void> r) {
      TEST_CHECK(r.has_value());
      failStopAsyncDone = true;
    });
    TEST_CHECK(backend.m_connectedAddrs == std::vector<BdAddr>{addrC});
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0U, .handle = 0x0054U, .address = addrC});
    TEST_CHECK(failStopAsyncDone);
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.handle = 0x0054U, .reason = 0x16U});

    backend.m_pairedAddrs.clear();
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    backend.m_failNextOp = true;
    bool failStopPairSettled = false;
    mgr.pairDeviceAsync(pathD, ":1.1", [&](Result<void> r) {
      TEST_CHECK(!r.has_value());
      failStopPairSettled = true;
    });
    TEST_CHECK(backend.m_pairedAddrs == std::vector<BdAddr>{addrD});
    mgr.handleHciEvent("hci0", hci::EvtConnectionComplete{.status = 0x04U, .handle = 0U, .address = addrD});
    TEST_CHECK(failStopPairSettled);

    backend.m_connectedAddrs.clear();
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.1").has_value());
    backend.m_failNextOp = true;
    const auto failStopSyncRes = mgr.connectDevice("/org/bluez/hci0", addrE, AddressType::Public);
    TEST_CHECK(failStopSyncRes.has_value());
    TEST_CHECK(backend.m_connectedAddrs == std::vector<BdAddr>{addrE});
  }

  void testManagerTeardownDispatchesEventsBeforeStopAudio() {
    using namespace bsdbluezd;

    std::vector<std::string> trace;

    class OrderingNotifier final : public IEventNotifier {
    public:
      explicit OrderingNotifier(std::vector<std::string>& log) : m_log(log) {}

      void notify(const ManagerEvent& ev) override {
        if (ev.kind == ManagerEventKind::AudioPropertiesChanged
            && ev.device.has_value()
            && ev.device->audio.dspDevice.empty()
            && std::ranges::find(ev.changedProperties, "DspDevice") != ev.changedProperties.end()) {
          m_log.emplace_back("event:AudioDspCleared");
        }
        if (ev.kind == ManagerEventKind::DevicePropertiesChanged
            && ev.device.has_value()
            && !ev.device->connected
            && std::ranges::find(ev.changedProperties, "Connected") != ev.changedProperties.end()) {
          m_log.emplace_back("event:Connected=false");
        }
        if (ev.kind == ManagerEventKind::AdapterPropertiesChanged
            && ev.adapter.has_value()
            && !ev.adapter->powered
            && std::ranges::find(ev.changedProperties, "Powered") != ev.changedProperties.end()) {
          m_log.emplace_back("event:Powered=false");
        }
        if (ev.kind == ManagerEventKind::DeviceRemoved) {
          m_log.emplace_back("event:DeviceRemoved");
        }
      }

    private:
      std::vector<std::string>& m_log;
    };

    class OrderingBackend final : public IAdapterBackend {
    public:
      OrderingBackend(test::MockAdapterBackend& inner, std::vector<std::string>& log) : m_inner(inner), m_log(log) {}

      Result<std::vector<AdapterInfo>> enumerateAdapters() override { return m_inner.enumerateAdapters(); }
      Result<void> openAdapter(std::string_view adapterId) override { return m_inner.openAdapter(adapterId); }
      void closeAdapter(std::string_view adapterId) override { m_inner.closeAdapter(adapterId); }
      Result<void> setPowered(std::string_view adapterId, bool powered) override {
        return m_inner.setPowered(adapterId, powered);
      }
      Result<void> setDiscoverable(std::string_view adapterId, bool discoverable) override {
        return m_inner.setDiscoverable(adapterId, discoverable);
      }
      Result<void> setPairable(std::string_view adapterId, bool pairable) override {
        return m_inner.setPairable(adapterId, pairable);
      }
      Result<void> setLocalName(std::string_view adapterId, std::string_view alias) override {
        return m_inner.setLocalName(adapterId, alias);
      }
      Result<void> startDiscovery(std::string_view adapterId) override { return m_inner.startDiscovery(adapterId); }
      Result<void> stopDiscovery(std::string_view adapterId) override { return m_inner.stopDiscovery(adapterId); }
      Result<void> connectDevice(std::string_view adapterId, const BdAddr& addr) override {
        return m_inner.connectDevice(adapterId, addr);
      }
      void cancelConnect(std::string_view adapterId, const BdAddr& addr) override {
        m_inner.cancelConnect(adapterId, addr);
      }
      Result<void> disconnectDevice(std::string_view adapterId, std::uint16_t handle) override {
        return m_inner.disconnectDevice(adapterId, handle);
      }
      Result<void> pairDevice(std::string_view adapterId, const BdAddr& addr) override {
        return m_inner.pairDevice(adapterId, addr);
      }
      Result<void> cancelPairing(std::string_view adapterId, const BdAddr& addr) override {
        return m_inner.cancelPairing(adapterId, addr);
      }
      Result<void> sendHciCommand(std::string_view adapterId, std::span<const std::uint8_t> pkt) override {
        return m_inner.sendHciCommand(adapterId, pkt);
      }
      std::vector<std::string> querySdpUuids(std::string_view adapterId, const BdAddr& addr) override {
        return m_inner.querySdpUuids(adapterId, addr);
      }
      Result<void>
      setAudioSession(std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request) override {
        return m_inner.setAudioSession(adapterId, addr, request);
      }
      Result<void>
      switchAudioCodec(std::string_view adapterId, const BdAddr& addr, const AudioSessionRequest& request) override {
        return m_inner.switchAudioCodec(adapterId, addr, request);
      }
      void stopAudioSession(std::string_view adapterId, const BdAddr& addr) override {
        m_log.emplace_back("stopAudioSession");
        m_inner.stopAudioSession(adapterId, addr);
      }
      std::optional<AudioRuntimeStatus> queryAudioStatus(std::string_view adapterId) override {
        return m_inner.queryAudioStatus(adapterId);
      }
      [[nodiscard]] bool hasL2capHold(std::string_view adapterId, const BdAddr& addr) const noexcept override {
        return m_inner.hasL2capHold(adapterId, addr);
      }
      [[nodiscard]] std::vector<int> eventFileDescriptors() const override { return m_inner.eventFileDescriptors(); }
      Result<void> processEvents(int fd) override { return m_inner.processEvents(fd); }
      void setEventCallback(HciEventCallback callback) override { m_inner.setEventCallback(std::move(callback)); }

    private:
      test::MockAdapterBackend& m_inner;
      std::vector<std::string>& m_log;
    };

    test::MockAdapterBackend rawBackend;
    rawBackend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
            .name = "flowx13",
            .powered = true,
        }
    );
    rawBackend.m_sdpUuids = {
        "0000110b-0000-1000-8000-00805f9b34fb",
        "0000111e-0000-1000-8000-00805f9b34fb",
    };

    OrderingBackend backend(rawBackend, trace);
    OrderingNotifier notifier(trace);
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());

    const auto devAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
    const std::string devPath = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90";

    auto connectAudioDevice = [&](std::uint16_t handle) {
      mgr.handleHciEvent(
          "hci0",
          hci::EvtConnectionComplete{
              .status = 0U,
              .handle = handle,
              .address = devAddr,
              .linkType = hci::kLinkTypeAcl,
              .encryptionEnabled = 1U,
          }
      );
      const auto dev = mgr.getDevice(devPath);
      TEST_CHECK(dev.has_value() && dev->connected && dev->audio.activeProfile == AudioProfile::A2dpSink);
    };

    auto indexOf = [&](std::string_view token) -> std::optional<std::size_t> {
      const auto it = std::ranges::find(trace, token);
      if (it == trace.end()) {
        return std::nullopt;
      }
      return static_cast<std::size_t>(std::distance(trace.begin(), it));
    };

    // 1. EvtDisconnectionComplete emits AudioDspCleared & Connected=false before stopAudioSession.
    connectAudioDevice(0x0300U);
    trace.clear();
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0300U, .reason = 0x13U});
    {
      const auto offIdx = indexOf("event:AudioDspCleared");
      const auto connIdx = indexOf("event:Connected=false");
      const auto stopIdx = indexOf("stopAudioSession");
      TEST_CHECK(offIdx.has_value() && connIdx.has_value() && stopIdx.has_value());
      TEST_CHECK(*offIdx < *stopIdx && *connIdx < *stopIdx);
    }

    // 2. setAdapterProperty("Powered", false) emits AudioDspCleared, Connected=false, & Powered=false before
    //    stopAudioSession.
    connectAudioDevice(0x0301U);
    trace.clear();
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(false), 200U).has_value());
    {
      const auto offIdx = indexOf("event:AudioDspCleared");
      const auto connIdx = indexOf("event:Connected=false");
      const auto pwrIdx = indexOf("event:Powered=false");
      const auto stopIdx = indexOf("stopAudioSession");
      TEST_CHECK(offIdx.has_value() && connIdx.has_value() && pwrIdx.has_value() && stopIdx.has_value());
      TEST_CHECK(*offIdx < *stopIdx && *connIdx < *stopIdx && *pwrIdx < *stopIdx);
    }

    // 3. removeDevice() emits DeviceRemoved before stopAudioSession.
    TEST_CHECK(mgr.setAdapterProperty("/org/bluez/hci0", "Powered", PropertyValue::fromBool(true), 300U).has_value());
    connectAudioDevice(0x0302U);
    trace.clear();
    TEST_CHECK(mgr.removeDevice("/org/bluez/hci0", devPath).has_value());
    {
      const auto remIdx = indexOf("event:DeviceRemoved");
      const auto stopIdx = indexOf("stopAudioSession");
      TEST_CHECK(remIdx.has_value() && stopIdx.has_value());
      TEST_CHECK(*remIdx < *stopIdx);
    }

    // 4. disconnectDevice() on handle=0 stub emits AudioDspCleared & Connected=false before stopAudioSession.
    connectAudioDevice(0U);
    trace.clear();
    TEST_CHECK(mgr.disconnectDevice(devPath).has_value());
    {
      const auto offIdx = indexOf("event:AudioDspCleared");
      const auto connIdx = indexOf("event:Connected=false");
      const auto stopIdx = indexOf("stopAudioSession");
      TEST_CHECK(offIdx.has_value() && connIdx.has_value() && stopIdx.has_value());
      TEST_CHECK(*offIdx < *stopIdx && *connIdx < *stopIdx);
    }
  }

  void testBackendSdpListener() {
    class SdpSocketSyscalls final : public IFreeBsdBtSyscalls {
    public:
      Result<std::vector<AdapterInfo>> enumerateHciNodes(std::string_view /*prefix*/) override {
        return std::vector<AdapterInfo>{
            AdapterInfo{
                .id = "hci0",
                .netgraphNode = "ubt0hci",
                .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
                .name = "flowx13",
                .powered = true,
            },
        };
      }
      Result<int> openHciSocket(std::string_view /*node*/) override { return m_nextHciFd++; }
      void closeHciSocket(int /*fd*/) noexcept override {}
      Result<void> writeHciPacket(int /*fd*/, std::span<const std::uint8_t> /*pkt*/) override { return {}; }
      Result<std::vector<std::uint8_t>> readHciPacket(int /*fd*/) override { return std::vector<std::uint8_t>{}; }
      std::vector<std::string> querySdpUuids(const BdAddr& /*l*/, const BdAddr& /*r*/) override { return {}; }

      Result<int> openSdpListener() override {
        if (m_openErr != 0) {
          return makeError(BluezError::Failed, "bind err", m_openErr);
        }
        const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
          return makeError(BluezError::Failed, "socket failed", errno);
        }
        ::unlink(m_sockPath.c_str());
        sockaddr_un sa{};
        sa.sun_family = AF_UNIX;
        std::memcpy(sa.sun_path, m_sockPath.c_str(), m_sockPath.size());
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) < 0 || ::listen(fd, 8) < 0) {
          const int err = errno;
          ::close(fd);
          return makeError(BluezError::Failed, "bind/listen failed", err);
        }
        return fd;
      }

      Result<int> acceptSdpClient(int listenFd) override {
        if (m_failAccept) {
          return makeError(BluezError::Failed, "accept failed", EIO);
        }
        const int cfd = ::accept(listenFd, nullptr, nullptr);
        if (cfd < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return -1;
          }
          return makeError(BluezError::Failed, "accept failed", errno);
        }
        const int flags = ::fcntl(cfd, F_GETFL, 0);
        if (flags >= 0) {
          (void)::fcntl(
              cfd, F_SETFL, static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK))
          );
        }
        return cfd;
      }

      Result<std::vector<std::uint8_t>> recvSdpPdu(int clientFd) override {
        if (m_failRecv) {
          return makeError(BluezError::Failed, "recv failed", EIO);
        }
        std::array<std::uint8_t, 4096> buf{};
        const ssize_t n = ::recv(clientFd, buf.data(), buf.size(), 0);
        if (n < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return std::vector<std::uint8_t>{};
          }
          return makeError(BluezError::Failed, "recv failed", errno);
        }
        if (n == 0) {
          return makeError(BluezError::DoesNotExist, "EOF");
        }
        return std::vector<std::uint8_t>(buf.begin(), buf.begin() + n);
      }

      Result<void> sendSdpPdu(int clientFd, std::span<const std::uint8_t> pdu) override {
        if (m_failSend) {
          return makeError(BluezError::Failed, "send failed", EPIPE);
        }
        const ssize_t n = ::send(clientFd, pdu.data(), pdu.size(), 0);
        if (n < 0 || static_cast<std::size_t>(n) != pdu.size()) {
          return makeError(BluezError::Failed, "send failed", errno);
        }
        return {};
      }

      void closeSdpSocket(int fd) noexcept override {
        if (fd >= 0) {
          ::close(fd);
          m_closedSdp.push_back(fd);
        }
      }

      std::string m_sockPath;
      int m_nextHciFd = 1000;
      int m_openErr = 0;
      bool m_failAccept = false;
      bool m_failRecv = false;
      bool m_failSend = false;
      std::vector<int> m_closedSdp;
    };

    const auto sockPath =
        (std::filesystem::temp_directory_path() / ("bsdbluezd_sdp_test_" + std::to_string(::getpid()) + ".sock"))
            .string();

    // 1. EADDRINUSE & generic failure do not fail openAdapter.
    {
      SdpSocketSyscalls sys;
      sys.m_sockPath = sockPath;
      sys.m_openErr = EADDRINUSE;
      FreeBsdNetgraphBackend ng(sys, "ubt", true, true);
      TEST_CHECK(ng.enumerateAdapters().has_value());
      TEST_CHECK(ng.openAdapter("hci0").has_value());
      TEST_CHECK(ng.eventFileDescriptors().size() == 1U);
      ng.closeAdapter("hci0");
    }
    {
      SdpSocketSyscalls sys;
      sys.m_sockPath = sockPath;
      sys.m_openErr = EACCES;
      FreeBsdNetgraphBackend ng(sys, "ubt", true, false);
      TEST_CHECK(ng.enumerateAdapters().has_value());
      TEST_CHECK(ng.openAdapter("hci0").has_value());
      TEST_CHECK(ng.eventFileDescriptors().size() == 1U);
    }

    // 2. Live AF_UNIX SOCK_SEQPACKET listener accepts peer, answers 0x111F SDP query, handles EOF & errors.
    {
      SdpSocketSyscalls sys;
      sys.m_sockPath = sockPath;
      FreeBsdNetgraphBackend ng(sys, "ubt", true, true);
      TEST_CHECK(ng.enumerateAdapters().has_value());
      TEST_CHECK(ng.openAdapter("hci0").has_value());
      const auto fds0 = ng.eventFileDescriptors();
      TEST_CHECK(fds0.size() == 2U);
      const int listenFd = fds0[1];

      const int cli = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
      TEST_CHECK(cli >= 0);
      sockaddr_un sa{};
      sa.sun_family = AF_UNIX;
      std::memcpy(sa.sun_path, sockPath.c_str(), sockPath.size());
      TEST_CHECK(::connect(cli, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0);

      TEST_CHECK(ng.processEvents(listenFd).has_value());
      const auto fds1 = ng.eventFileDescriptors();
      TEST_CHECK(fds1.size() == 3U);
      const int clientFd = fds1[2];

      // Send BlueZ 0x111F ServiceSearchAttributeRequest
      const std::array<std::uint8_t, 20> query = {
          0x06U, 0x00U, 0x42U, 0x00U, 0x0FU, 0x35U, 0x03U, 0x19U, 0x11U, 0x1FU,
          0xFFU, 0xFFU, 0x35U, 0x05U, 0x0AU, 0x00U, 0x00U, 0xFFU, 0xFFU, 0x00U,
      };
      TEST_CHECK(::send(cli, query.data(), query.size(), 0) == static_cast<ssize_t>(query.size()));
      TEST_CHECK(ng.processEvents(clientFd).has_value());

      std::array<std::uint8_t, 512> respBuf{};
      const ssize_t rlen = ::recv(cli, respBuf.data(), respBuf.size(), 0);
      TEST_CHECK(rlen > 7);
      TEST_CHECK(respBuf[0] == static_cast<std::uint8_t>(SdpPduId::ServiceSearchAttributeResponse));
      TEST_CHECK(respBuf[1] == 0x00U && respBuf[2] == 0x42U);

      // send error closes client
      sys.m_failSend = true;
      TEST_CHECK(::send(cli, query.data(), query.size(), 0) == static_cast<ssize_t>(query.size()));
      TEST_CHECK(!ng.processEvents(clientFd).has_value());
      TEST_CHECK(ng.eventFileDescriptors().size() == 2U);
      sys.m_failSend = false;
      ::close(cli);

      // Second client -> clean EOF removes client
      const int cli2 = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
      TEST_CHECK(cli2 >= 0);
      TEST_CHECK(::connect(cli2, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0);
      TEST_CHECK(ng.processEvents(listenFd).has_value());
      TEST_CHECK(ng.eventFileDescriptors().size() == 3U);
      const int clientFd2 = ng.eventFileDescriptors()[2];
      ::close(cli2);
      TEST_CHECK(ng.processEvents(clientFd2).has_value());
      TEST_CHECK(ng.eventFileDescriptors().size() == 2U);

      // Recv error & accept error paths
      const int cli3 = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
      TEST_CHECK(::connect(cli3, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) == 0);
      TEST_CHECK(ng.processEvents(listenFd).has_value());
      const int clientFd3 = ng.eventFileDescriptors()[2];
      sys.m_failRecv = true;
      TEST_CHECK(!ng.processEvents(clientFd3).has_value());
      sys.m_failRecv = false;
      ::close(cli3);

      sys.m_failAccept = true;
      TEST_CHECK(!ng.processEvents(listenFd).has_value());
      sys.m_failAccept = false;

      ng.closeAdapter("hci0");
      TEST_CHECK(ng.eventFileDescriptors().empty());
      TEST_CHECK(std::ranges::find(sys.m_closedSdp, listenFd) != sys.m_closedSdp.end());
    }
    ::unlink(sockPath.c_str());
  }

  void testScoNetgraphHookSpec() {
    const auto scoSpec = FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt0hci", "ubt0");
    TEST_CHECK(scoSpec.has_value());
    if (scoSpec.has_value()) {
      TEST_CHECK(scoSpec->hciPath == "ubt0hci:");
      TEST_CHECK(scoSpec->peerPath == "btsock_sco:");
      TEST_CHECK(scoSpec->ourHook == "sco");
      TEST_CHECK(scoSpec->peerHook == "ubt0sco");
    }
    const auto scoDerived = FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt1hci", "");
    TEST_CHECK(scoDerived.has_value() && scoDerived->hciPath == "ubt1hci:" && scoDerived->peerHook == "ubt1sco");
    const auto scoFallback = FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("bt0", "");
    TEST_CHECK(scoFallback.has_value() && scoFallback->hciPath == "bt0:" && scoFallback->peerHook == "bt0sco");
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("", "ubt0").has_value());
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt0hci:", "ubt0").has_value());
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt0hci", "ubt0:bad").has_value());
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt 0hci", "ubt0").has_value());
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec(std::string(30U, 'a'), "ubt0").has_value());
    TEST_CHECK(!FreeBsdNetgraphBackend::buildScoNetgraphHookSpec("ubt0hci", std::string(29U, 'b')).has_value());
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
              "/usr/local/sbin/bta2dpd", "-f", "-u", "ubt0hci", "-d", "6C:12:70:1E:F8:90", "-c", "aac", "-q", "high",
              "-r", "48000", "-n", "dsp.bta2dp", "-s", "/var/run/bsdbluezd-a2dp.state", "-v"
          })
      );
      TEST_CHECK(std::ranges::find(a2dpArgs, "-k") == a2dpArgs.end());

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
              "/usr/local/sbin/bta2dpd", "-f", "-u", "ubt0hci", "-d", "6C:12:70:1E:F8:90", "-c", "sbc", "-q", "medium",
              "-r", "44100", "-n", "dsp.bta2dp", "-s", "/var/run/bsdbluezd-a2dp.state"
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
              "/usr/local/sbin/bthfpd", "-f", "-u", "ubt0hci", "-b", "ubt0", "-d", "6C:12:70:1E:F8:90", "-p", "auto",
              "-c", "cvsd", "-n", "dsp.bthfp"
          })
      );
      TEST_CHECK(std::ranges::find(hfpArgs, "-k") == hfpArgs.end());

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
              "/usr/local/sbin/bthfpd", "-f", "-u", "ubt0hci", "-b", "ubt0", "-d", "6C:12:70:1E:F8:90", "-p", "auto",
              "-c", "msbc", "-n", "dsp.bthfp", "-v"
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
      TEST_CHECK(localBackend.hasL2capHold("hci0", probeAddr));
      TEST_CHECK(!localSys.m_closedL2capFds.empty());
      // Releasing PSM=SDP hold before setAudioSession(active) and switchAudioCodec(active).
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
      const bool hasBthfpd = (::access("/usr/local/sbin/bthfpd", X_OK) == 0);
#else
      constexpr bool hasBthfpd = true;
#endif
      TEST_CHECK(
          localBackend.setAudioSession("hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::Off}).has_value()
      );
      TEST_CHECK(localBackend.hasL2capHold("hci0", probeAddr));
      const auto sessHfpRes = localBackend.setAudioSession(
          "hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::HfpHf, .codec = AudioCodec::Msbc}
      );
      if (hasBthfpd) {
        TEST_CHECK(sessHfpRes.has_value());
      } else {
        TEST_CHECK(!sessHfpRes.has_value() && sessHfpRes.error().code == BluezError::NotAvailable);
      }
      TEST_CHECK(!localBackend.hasL2capHold("hci0", probeAddr));

      TEST_CHECK(
          localBackend.setAudioSession("hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::Off}).has_value()
      );
      TEST_CHECK(localBackend.hasL2capHold("hci0", probeAddr));
      const auto swHfpRes = localBackend.switchAudioCodec(
          "hci0", probeAddr, AudioSessionRequest{.profile = AudioProfile::HfpHf, .codec = AudioCodec::Cvsd}
      );
      if (hasBthfpd) {
        TEST_CHECK(swHfpRes.has_value());
      } else {
        TEST_CHECK(!swHfpRes.has_value() && swHfpRes.error().code == BluezError::NotAvailable);
      }
      TEST_CHECK(!localBackend.hasL2capHold("hci0", probeAddr));
      localBackend.stopAudioSession("hci0", probeAddr);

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
    TEST_CHECK(backend.m_audioStarts.back().second.enableA2dp);
    TEST_CHECK(backend.m_audioStarts.back().second.enableHfp);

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
    TEST_CHECK(backend.m_audioStarts.back().second.profile == AudioProfile::HfpHf);
    TEST_CHECK(backend.m_audioStarts.back().second.enableA2dp);
    TEST_CHECK(backend.m_audioStarts.back().second.enableHfp);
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
    TEST_CHECK(backend.m_audioStarts.back().second.profile == AudioProfile::Off);
    TEST_CHECK(!backend.m_audioStarts.back().second.enableA2dp);
    TEST_CHECK(!backend.m_audioStarts.back().second.enableHfp);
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

    // 3. Single-profile devices set only their own enableA2dp / enableHfp flag.
    {
      test::MockAdapterBackend spBackend;
      MemoryDeviceStore spStore;
      AgentRegistry spAgents;
      test::MockAgentClient spAgentClient;
      test::MockNotifier spNotifier;
      spBackend.m_adapters.push_back(
          AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = adAddr, .name = "flowx13", .powered = true}
      );
      BluetoothManager spMgr(spBackend, spStore, spAgents, spAgentClient, spNotifier);
      TEST_CHECK(spMgr.initialize(100U).has_value());

      const auto a2dpOnlyAddr = *BdAddr::parse("11:22:33:44:55:01");
      spBackend.m_sdpUuids = {"0000110b-0000-1000-8000-00805f9b34fb"};
      spMgr.handleHciEvent(
          "hci0",
          hci::EvtConnectionComplete{
              .status = 0U,
              .handle = 0x0111U,
              .address = a2dpOnlyAddr,
              .linkType = hci::kLinkTypeAcl,
              .encryptionEnabled = 1U
          }
      );
      TEST_CHECK(!spBackend.m_audioStarts.empty());
      TEST_CHECK(spBackend.m_audioStarts.back().second.profile == AudioProfile::A2dpSink);
      TEST_CHECK(spBackend.m_audioStarts.back().second.enableA2dp);
      TEST_CHECK(!spBackend.m_audioStarts.back().second.enableHfp);

      const auto hfpOnlyAddr = *BdAddr::parse("11:22:33:44:55:02");
      spBackend.m_sdpUuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
      spMgr.handleHciEvent(
          "hci0",
          hci::EvtConnectionComplete{
              .status = 0U,
              .handle = 0x0112U,
              .address = hfpOnlyAddr,
              .linkType = hci::kLinkTypeAcl,
              .encryptionEnabled = 1U
          }
      );
      TEST_CHECK(spBackend.m_audioStarts.back().second.profile == AudioProfile::HfpHf);
      TEST_CHECK(!spBackend.m_audioStarts.back().second.enableA2dp);
      TEST_CHECK(spBackend.m_audioStarts.back().second.enableHfp);
    }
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

  void testAudioArgsStateParsingAndReconciliation(std::string_view selfExe) {
    using namespace bsdbluezd;
    (void)selfExe;

    // 1. buildAudioDaemonArgs: A2DP passes -s <state_file>; HFP does not.
    const auto a2dpDefaultArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
        "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
        AudioSessionRequest{
            .profile = AudioProfile::A2dpSink,
            .codec = AudioCodec::Aac,
            .quality = AudioQuality::High,
            .sampleRate = 48000U,
        },
        false
    );
    auto findFlagVal = [](const std::vector<std::string>& args, std::string_view flag) -> std::optional<std::string> {
      for (std::size_t i = 0U; i + 1U < args.size(); ++i) {
        if (args[i] == flag) {
          return args[i + 1U];
        }
      }
      return std::nullopt;
    };
    TEST_CHECK(findFlagVal(a2dpDefaultArgs, "-s") == std::optional<std::string>{"/var/run/bsdbluezd-a2dp.state"});

    const auto a2dpCustomArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
        "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
        AudioSessionRequest{
            .profile = AudioProfile::A2dpSink,
            .codec = AudioCodec::Sbc,
            .quality = AudioQuality::Medium,
            .sampleRate = 44100U,
        },
        true, "/tmp/custom-a2dp.state"
    );
    TEST_CHECK(findFlagVal(a2dpCustomArgs, "-s") == std::optional<std::string>{"/tmp/custom-a2dp.state"});
    TEST_CHECK(findFlagVal(a2dpCustomArgs, "-r") == std::optional<std::string>{"44100"});
    TEST_CHECK(std::ranges::find(a2dpCustomArgs, "-v") != a2dpCustomArgs.end());

    const auto hfpArgs = FreeBsdNetgraphBackend::buildAudioDaemonArgs(
        "ubt0hci", "ubt0", "6C:12:70:1E:F8:90",
        AudioSessionRequest{
            .profile = AudioProfile::HfpHf,
            .codec = AudioCodec::Msbc,
            .quality = AudioQuality::High,
            .sampleRate = 16000U,
        },
        false, "/tmp/custom-a2dp.state"
    );
    TEST_CHECK(!findFlagVal(hfpArgs, "-s").has_value());

    // 2. parseA2dpStateContent handles valid, whitespace/comment, and invalid/empty inputs.
    const auto parsedAac441 =
        FreeBsdNetgraphBackend::parseA2dpStateContent("# negotiated\ncodec = aac\r\nsample_rate=44100\nchannels=2\n");
    TEST_CHECK(parsedAac441.has_value());
    TEST_CHECK(parsedAac441->codec == AudioCodec::Aac);
    TEST_CHECK(parsedAac441->sampleRate == 44100U);
    TEST_CHECK(parsedAac441->channels == 2U);

    const auto parsedSbc = FreeBsdNetgraphBackend::parseA2dpStateContent("codec=SBC\nsample_rate=48000\nchannels=2");
    TEST_CHECK(parsedSbc.has_value());
    TEST_CHECK(parsedSbc->codec == AudioCodec::Sbc);
    TEST_CHECK(parsedSbc->sampleRate == 48000U);

    TEST_CHECK(!FreeBsdNetgraphBackend::parseA2dpStateContent("").has_value());
    TEST_CHECK(
        !FreeBsdNetgraphBackend::parseA2dpStateContent("codec=invalid\nsample_rate=0\nchannels=99\n").has_value()
    );

    // 3. Default IAdapterBackend::queryAudioStatus and FreeBsdNetgraphBackend Linux/config helpers.
    MockBtSyscalls sysCfg;
    FreeBsdNetgraphBackend ngCfg(sysCfg, "ubt", false, false);
    ngCfg.setA2dpStateFilePath("/tmp/bsdbluezd-nonexistent.state");
    ngCfg.setAudioDaemonPathsForTest("/usr/bin/false", "/usr/bin/false");
#if !defined(__FreeBSD__) || !defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    TEST_CHECK(!ngCfg.queryAudioStatus("hci0").has_value());
    TEST_CHECK(ngCfg
                   .setAudioSession(
                       "hci0", *BdAddr::parse("6C:12:70:1E:F8:90"),
                       AudioSessionRequest{.profile = AudioProfile::A2dpSink, .codec = AudioCodec::Aac}
                   )
                   .has_value());
    ngCfg.stopAudioSession("hci0", BdAddr{});
#endif

    class MinimalBackend final : public IAdapterBackend {
    public:
      Result<std::vector<AdapterInfo>> enumerateAdapters() override { return std::vector<AdapterInfo>{}; }
      Result<void> openAdapter(std::string_view /*adapterId*/) override { return {}; }
      void closeAdapter(std::string_view /*adapterId*/) override {}
      Result<void> setPowered(std::string_view /*adapterId*/, bool /*powered*/) override { return {}; }
      Result<void> setDiscoverable(std::string_view /*adapterId*/, bool /*discoverable*/) override { return {}; }
      Result<void> setPairable(std::string_view /*adapterId*/, bool /*pairable*/) override { return {}; }
      Result<void> setLocalName(std::string_view /*adapterId*/, std::string_view /*alias*/) override { return {}; }
      Result<void> startDiscovery(std::string_view /*adapterId*/) override { return {}; }
      Result<void> stopDiscovery(std::string_view /*adapterId*/) override { return {}; }
      Result<void> connectDevice(std::string_view /*adapterId*/, const BdAddr& /*addr*/) override { return {}; }
      Result<void> disconnectDevice(std::string_view /*adapterId*/, std::uint16_t /*handle*/) override { return {}; }
      Result<void> pairDevice(std::string_view /*adapterId*/, const BdAddr& /*addr*/) override { return {}; }
      Result<void> cancelPairing(std::string_view /*adapterId*/, const BdAddr& /*addr*/) override { return {}; }
      Result<void> sendHciCommand(std::string_view /*adapterId*/, std::span<const std::uint8_t> /*pkt*/) override {
        return {};
      }
      std::vector<std::string> querySdpUuids(std::string_view /*adapterId*/, const BdAddr& /*addr*/) override {
        return {};
      }
      [[nodiscard]] std::vector<int> eventFileDescriptors() const override { return {}; }
      Result<void> processEvents(int /*fd*/) override { return {}; }
      void setEventCallback(HciEventCallback /*callback*/) override {}
    } minimalBackend;
    TEST_CHECK(!minimalBackend.queryAudioStatus("hci0").has_value());

    // 4. UUIDs emission on onConnectionCompleteLocked when SDP adds new UUIDs, and omitted when unchanged.
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto devAddr = *BdAddr::parse("6C:12:70:1E:F8:90");
    const std::string devPath = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90";
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
        }
    );
    DeviceState preDev{};
    preDev.adapterPath = "/org/bluez/hci0";
    preDev.path = devPath;
    preDev.address = devAddr;
    preDev.name = "AirPods";
    preDev.alias = "AirPods";
    TEST_CHECK(store.saveDevice(adAddr, preDev).has_value());

    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(100U).has_value());
    std::ignore = notifier.takeEvents();

    backend.m_sdpUuids = {
        "0000110b-0000-1000-8000-00805f9b34fb",
        "0000111e-0000-1000-8000-00805f9b34fb",
    };
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0101U,
            .address = devAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    auto evs = notifier.takeEvents();
    bool sawUuidsChanged = false;
    for (const auto& ev : evs) {
      if (ev.kind == ManagerEventKind::DevicePropertiesChanged
          && ev.objectPath == devPath
          && std::ranges::find(ev.changedProperties, "Connected") != ev.changedProperties.end()
          && std::ranges::find(ev.changedProperties, "ServicesResolved") != ev.changedProperties.end()
          && std::ranges::find(ev.changedProperties, "UUIDs") != ev.changedProperties.end()) {
        sawUuidsChanged = true;
      }
    }
    TEST_CHECK(sawUuidsChanged);

    // 5. Negotiated 44100 Hz SampleRate & ActiveCodec propagation via tick() / syncAdapters(), preserved across
    // inquiry.
    backend.m_audioStatus = AudioRuntimeStatus{
        .running = true,
        .addr = devAddr.toString(),
        .profile = AudioProfile::A2dpSink,
        .sampleRate = 44100U,
        .channels = 1U,
        .codec = AudioCodec::Sbc,
    };
    mgr.tick(200U);
    auto d = mgr.getDevice(devPath);
    TEST_CHECK(d.has_value());
    TEST_CHECK(d->audio.sampleRate == 44100U);
    TEST_CHECK(d->audio.activeCodec() == AudioCodec::Sbc);
    TEST_CHECK(d->audio.channels == 1U);
    evs = notifier.takeEvents();
    bool sawRateAndCodecChanged = false;
    for (const auto& ev : evs) {
      if (ev.kind == ManagerEventKind::AudioPropertiesChanged && ev.objectPath == devPath) {
        const bool hasRate = std::ranges::find(ev.changedProperties, "SampleRate") != ev.changedProperties.end();
        const bool hasCodec = std::ranges::find(ev.changedProperties, "ActiveCodec") != ev.changedProperties.end();
        if (hasRate
            && hasCodec
            && ev.device.has_value()
            && ev.device->audio.sampleRate == 44100U
            && ev.device->audio.activeCodec() == AudioCodec::Sbc) {
          sawRateAndCodecChanged = true;
        }
      }
    }
    TEST_CHECK(sawRateAndCodecChanged);

    // Inquiry event calling reconcileAudioStateLocked preserves 44100 Hz.
    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{.address = devAddr, .rssi = static_cast<std::int8_t>(-40)}}
        }
    );
    TEST_CHECK(mgr.getDevice(devPath)->audio.sampleRate == 44100U);

    // 6. Child crash (queryAudioStatus running=false) -> reverts Audio1 to Off and emits AudioPropertiesChanged.
    std::ignore = notifier.takeEvents();
    backend.m_audioStatus = AudioRuntimeStatus{.running = false};
    mgr.tick(300U);
    d = mgr.getDevice(devPath);
    TEST_CHECK(d.has_value());
    TEST_CHECK(d->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(d->audio.dspDevice.empty());
    TEST_CHECK(d->audio.sampleRate == 0U);
    TEST_CHECK(d->audio.channels == 0U);
    evs = notifier.takeEvents();
    bool sawCrashRevert = false;
    for (const auto& ev : evs) {
      if (ev.kind == ManagerEventKind::AudioPropertiesChanged
          && ev.objectPath == devPath
          && ev.device.has_value()
          && ev.device->audio.activeProfile == AudioProfile::Off
          && ev.device->audio.dspDevice.empty()) {
        sawCrashRevert = true;
      }
    }
    TEST_CHECK(sawCrashRevert);

    // Also test HFP negotiated codec update (msbc -> cvsd, 8000 Hz) and addr mismatch -> Off via syncAdapters().
    TEST_CHECK(mgr.setAudioProfile(devPath, "hfp_hf").has_value());
    backend.m_audioStatus = AudioRuntimeStatus{
        .running = true,
        .addr = devAddr.toString(),
        .profile = AudioProfile::HfpHf,
        .sampleRate = 8000U,
        .channels = 1U,
        .codec = AudioCodec::Cvsd,
    };
    TEST_CHECK(mgr.syncAdapters(400U).has_value());
    TEST_CHECK(mgr.getDevice(devPath)->audio.activeCodec() == AudioCodec::Cvsd);
    TEST_CHECK(mgr.getDevice(devPath)->audio.sampleRate == 8000U);

    backend.m_audioStatus = AudioRuntimeStatus{
        .running = true,
        .addr = "11:22:33:44:55:66",
        .profile = AudioProfile::A2dpSink,
        .sampleRate = 48000U,
        .channels = 2U,
        .codec = AudioCodec::Aac,
    };
    TEST_CHECK(mgr.syncAdapters(500U).has_value());
    TEST_CHECK(mgr.getDevice(devPath)->audio.activeProfile == AudioProfile::Off);

    // 7. setAudioSession failure rollback on handleHciEvent connect and syncAdapters connect.
    test::MockAdapterBackend failBackend;
    MemoryDeviceStore failStore;
    test::MockNotifier failNotifier;
    failBackend.m_sdpUuids = {"0000110b-0000-1000-8000-00805f9b34fb"};
    failBackend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
        }
    );
    BluetoothManager failMgr(failBackend, failStore, agents, agentClient, failNotifier);
    TEST_CHECK(failMgr.initialize(100U).has_value());
    std::ignore = failNotifier.takeEvents();

    failBackend.m_failAudioSession = true;
    failMgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0105U,
            .address = devAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    const auto rolledBack = failMgr.getDevice(devPath);
    TEST_CHECK(rolledBack.has_value());
    TEST_CHECK(rolledBack->connected);
    TEST_CHECK(rolledBack->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(rolledBack->audio.dspDevice.empty());
    TEST_CHECK(rolledBack->audio.sampleRate == 0U);
    TEST_CHECK(rolledBack->audio.channels == 0U);
    const auto failEvs = failNotifier.takeEvents();
    bool sawRollbackEvent = false;
    for (const auto& ev : failEvs) {
      if (ev.kind == ManagerEventKind::AudioPropertiesChanged
          && ev.objectPath == devPath
          && ev.device.has_value()
          && ev.device->audio.activeProfile == AudioProfile::Off
          && ev.device->audio.dspDevice.empty()) {
        sawRollbackEvent = true;
      }
    }
    TEST_CHECK(sawRollbackEvent);

    // syncAdapters rollback when pre-existing active connection fails setAudioSession.
    test::MockAdapterBackend syncFailBackend;
    MemoryDeviceStore syncFailStore;
    test::MockNotifier syncFailNotifier;
    syncFailBackend.m_sdpUuids = {"0000110b-0000-1000-8000-00805f9b34fb"};
    syncFailBackend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adAddr,
            .name = "flowx13",
            .powered = true,
            .activeConnections = {ActiveConnection{.address = devAddr, .handle = 0x0201U}},
        }
    );
    syncFailBackend.m_failAudioSession = true;
    BluetoothManager syncFailMgr(syncFailBackend, syncFailStore, agents, agentClient, syncFailNotifier);
    TEST_CHECK(syncFailMgr.initialize(100U).has_value());
    const auto syncRolled = syncFailMgr.getDevice(devPath);
    TEST_CHECK(syncRolled.has_value());
    TEST_CHECK(syncRolled->audio.activeProfile == AudioProfile::Off);
    TEST_CHECK(syncRolled->audio.dspDevice.empty());

#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
    // 8. FreeBSD child audio process lifecycle: O_CLOEXEC execv error pipe, state file unlink/parse,
    //    SIGCHLD prompt reaping, and kHelperOpQueryAudioStatus across sandboxed helper IPC.
    const std::string tmpDir = "/tmp/bsdbluezd-audio-test-" + std::to_string(static_cast<long>(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);
    const std::string stateFile = tmpDir + "/a2dp.state";
    const std::string badExec = tmpDir + "/bad-exec";
    {
      const int fd = ::open(badExec.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0755);
      TEST_CHECK(fd >= 0);
      const std::string_view shebang = "#!/nonexistent-bsdbluezd-interp\n";
      TEST_CHECK(::write(fd, shebang.data(), shebang.size()) == static_cast<ssize_t>(shebang.size()));
      (void)::close(fd);
    }

    MockBtSyscalls sys;
    const char* vgLauncher = std::getenv("VALGRIND_LAUNCHER");
    const char* ldPreload = std::getenv("LD_PRELOAD");
    const bool runningUnderValgrind =
        (vgLauncher != nullptr) || (ldPreload != nullptr && std::string_view(ldPreload).contains("vgpreload"));
    // 8a. execv failure returns BluezError::Failed (via O_CLOEXEC pipe) and unlinks stale state file.
    // Valgrind's sys_execve wrapper fatally aborts child processes when execve() fails ("EXEC FAILED"),
    // so skip this intentional execve-failure subtest when running under Valgrind.
    if (!runningUnderValgrind) {
      FreeBsdNetgraphBackend ngBad(sys, "ubt", false, false);
      ngBad.setA2dpStateFilePath(stateFile);
      ngBad.setAudioDaemonPathsForTest(badExec, "/usr/bin/false");
      TEST_CHECK(ngBad.prepareForSandbox().has_value());
      TEST_CHECK(ngBad.enumerateAdapters().has_value());
      TEST_CHECK(ngBad.openAdapter("hci0").has_value());
      {
        const int sfd = ::open(stateFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        TEST_CHECK(sfd >= 0);
        const std::string_view stale = "codec=aac\nsample_rate=48000\nchannels=2\n";
        (void)::write(sfd, stale.data(), stale.size());
        (void)::close(sfd);
      }
      const auto r = ngBad.setAudioSession(
          "hci0", devAddr,
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Aac,
              .quality = AudioQuality::High,
              .sampleRate = 48000U,
          }
      );
      TEST_CHECK(!r.has_value());
      TEST_CHECK(r.error().code == BluezError::Failed);
      TEST_CHECK(::access(stateFile.c_str(), F_OK) != 0);
    }

    // 8b. Live child via self-reexec: stale state unlinked before spawn, negotiated 44100/sbc read back
    //     via kHelperOpQueryAudioStatus, then stopAudioSession reaps child and unlinks stateFile.
    if (!selfExe.empty() && ::access(std::string(selfExe).c_str(), X_OK) == 0) {
      FreeBsdNetgraphBackend ngLive(sys, "ubt", false, false);
      ngLive.setA2dpStateFilePath(stateFile);
      ngLive.setAudioDaemonPathsForTest(std::string(selfExe), "/usr/bin/false");
      TEST_CHECK(ngLive.prepareForSandbox().has_value());
      TEST_CHECK(ngLive.enumerateAdapters().has_value());
      TEST_CHECK(ngLive.openAdapter("hci0").has_value());
      const auto r = ngLive.setAudioSession(
          "hci0", devAddr,
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Aac,
              .quality = AudioQuality::High,
              .sampleRate = 48000U,
          }
      );
      TEST_CHECK(r.has_value());
      std::optional<AudioRuntimeStatus> st;
      for (int i = 0; i < 40; ++i) {
        st = ngLive.queryAudioStatus("hci0");
        if (st.has_value() && st->running && st->sampleRate == 44100U) {
          break;
        }
        ::usleep(25000);
      }
      TEST_CHECK(st.has_value());
      TEST_CHECK(st->running);
      TEST_CHECK(st->addr == devAddr.toString());
      TEST_CHECK(st->profile == AudioProfile::A2dpSink);
      TEST_CHECK(st->codec == AudioCodec::Sbc);
      TEST_CHECK(st->sampleRate == 44100U);
      TEST_CHECK(st->channels == 2U);

      // Different adapter returns running=false.
      const auto otherSt = ngLive.queryAudioStatus("hci7");
      TEST_CHECK(otherSt.has_value() && !otherSt->running);

      ngLive.stopAudioSession("hci0", devAddr);
      const auto stoppedSt = ngLive.queryAudioStatus("hci0");
      TEST_CHECK(stoppedSt.has_value() && !stoppedSt->running);
      TEST_CHECK(::access(stateFile.c_str(), F_OK) != 0);
    }

    // 8c. Immediate-exit child (/usr/bin/false) is promptly reaped by helper SIGCHLD self-pipe.
    {
      FreeBsdNetgraphBackend ngCrash(sys, "ubt", false, false);
      ngCrash.setA2dpStateFilePath(stateFile);
      ngCrash.setAudioDaemonPathsForTest("/usr/bin/false", "/usr/bin/false");
      TEST_CHECK(ngCrash.prepareForSandbox().has_value());
      TEST_CHECK(ngCrash.enumerateAdapters().has_value());
      TEST_CHECK(ngCrash.openAdapter("hci0").has_value());
      const auto r = ngCrash.setAudioSession(
          "hci0", devAddr,
          AudioSessionRequest{
              .profile = AudioProfile::A2dpSink,
              .codec = AudioCodec::Aac,
              .quality = AudioQuality::High,
              .sampleRate = 48000U,
          }
      );
      TEST_CHECK(r.has_value());
      std::optional<AudioRuntimeStatus> st;
      for (int i = 0; i < 40; ++i) {
        st = ngCrash.queryAudioStatus("hci0");
        if (st.has_value() && !st->running) {
          break;
        }
        ::usleep(25000);
      }
      TEST_CHECK(st.has_value() && !st->running);
    }

    // 8d. Dual-profile concurrent children: A2dpSink <-> HfpHf keeps both PIDs alive,
    //     switchAudioCodec(A2dpSink) restarts only a2dpChild, switchAudioCodec(HfpHf) signals hfpChild,
    //     switching device stops old children, and Off stops both.
    if (!selfExe.empty() && ::access(std::string(selfExe).c_str(), X_OK) == 0) {
      const std::string pidDir = tmpDir + "/pids";
      std::filesystem::create_directories(pidDir, ec);
      ::setenv("BSDBLUEZD_TEST_PID_DIR", pidDir.c_str(), 1);

      FreeBsdNetgraphBackend ngDual(sys, "ubt", false, false);
      ngDual.setA2dpStateFilePath(stateFile);
      ngDual.setAudioDaemonPathsForTest(std::string(selfExe), std::string(selfExe));
      TEST_CHECK(ngDual.prepareForSandbox().has_value());
      TEST_CHECK(ngDual.enumerateAdapters().has_value());
      TEST_CHECK(ngDual.openAdapter("hci0").has_value());

      auto readPidFile = [](const std::string& p) -> std::int64_t {
        std::ifstream ifs(p);
        std::int64_t pid = -1;
        if (ifs >> pid) {
          return pid;
        }
        return -1;
      };
      auto waitForPid = [&](const std::string& p, std::int64_t prevPid) -> std::int64_t {
        for (int i = 0; i < 40; ++i) {
          const std::int64_t pid = readPidFile(p);
          if (pid > 0 && pid != prevPid && ::kill(static_cast<pid_t>(pid), 0) == 0) {
            return pid;
          }
          ::usleep(25000);
        }
        return -1;
      };

      const std::string a2dpPidFile = pidDir + "/a2dp.pid";
      const std::string a2dpCtrlFile = pidDir + "/a2dp.ctrl";
      const std::string hfpPidFile = pidDir + "/hfp.pid";
      const std::string hfpSigFile = pidDir + "/hfp.sig";
      auto waitForCtrlLine = [&](const std::string& needle) -> bool {
        for (int i = 0; i < 40; ++i) {
          std::ifstream cifs(a2dpCtrlFile);
          std::string content((std::istreambuf_iterator<char>(cifs)), std::istreambuf_iterator<char>());
          if (content.find(needle) != std::string::npos) {
            return true;
          }
          ::usleep(25000);
        }
        return false;
      };

      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Aac,
                             .quality = AudioQuality::High,
                             .sampleRate = 48000U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      const std::int64_t a2dpPid1 = waitForPid(a2dpPidFile, -1);
      const std::int64_t hfpPid1 = waitForPid(hfpPidFile, -1);
      TEST_CHECK(a2dpPid1 > 0);
      TEST_CHECK(hfpPid1 > 0);
      {
        const auto stA2dp = ngDual.queryAudioStatus("hci0");
        TEST_CHECK(stA2dp.has_value() && stA2dp->running && stA2dp->profile == AudioProfile::A2dpSink);
      }

      // Switch A2dpSink -> HfpHf on same device: NEITHER child may be killed, and a2dpChild receives SUSPEND!
      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::HfpHf,
                             .codec = AudioCodec::Msbc,
                             .quality = AudioQuality::High,
                             .sampleRate = 16000U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      TEST_CHECK(::kill(static_cast<pid_t>(a2dpPid1), 0) == 0);
      TEST_CHECK(::kill(static_cast<pid_t>(hfpPid1), 0) == 0);
      TEST_CHECK(readPidFile(a2dpPidFile) == a2dpPid1);
      TEST_CHECK(readPidFile(hfpPidFile) == hfpPid1);
      TEST_CHECK(waitForCtrlLine("SUSPEND"));
      {
        const auto stHfp = ngDual.queryAudioStatus("hci0");
        TEST_CHECK(stHfp.has_value() && stHfp->running && stHfp->profile == AudioProfile::HfpHf);
      }

      // switchAudioCodec(A2dpSink) live-switches a2dpChild via BTA2DPD_CTRL_FD without respawning it!
      TEST_CHECK(ngDual
                     .switchAudioCodec(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Sbc,
                             .quality = AudioQuality::Medium,
                             .sampleRate = 44100U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      TEST_CHECK(::kill(static_cast<pid_t>(a2dpPid1), 0) == 0);
      TEST_CHECK(readPidFile(a2dpPidFile) == a2dpPid1);
      TEST_CHECK(::kill(static_cast<pid_t>(hfpPid1), 0) == 0);
      TEST_CHECK(waitForCtrlLine("CODEC sbc medium 44100"));
      {
        const auto stSwitched = ngDual.queryAudioStatus("hci0");
        TEST_CHECK(stSwitched.has_value() && stSwitched->codec == AudioCodec::Sbc && stSwitched->sampleRate == 44100U);
      }

      // HfpHf -> A2dpSink sends RESUME without restarting either child.
      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::HfpHf,
                             .codec = AudioCodec::Msbc,
                             .quality = AudioQuality::High,
                             .sampleRate = 16000U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Sbc,
                             .quality = AudioQuality::Medium,
                             .sampleRate = 44100U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      TEST_CHECK(waitForCtrlLine("RESUME"));
      TEST_CHECK(readPidFile(a2dpPidFile) == a2dpPid1);
      TEST_CHECK(readPidFile(hfpPidFile) == hfpPid1);

      // switchAudioCodec(HfpHf, Cvsd) signals hfpChild (SIGUSR2); both children remain alive!
      TEST_CHECK(ngDual
                     .switchAudioCodec(
                         "hci0", devAddr,
                         AudioSessionRequest{
                             .profile = AudioProfile::HfpHf,
                             .codec = AudioCodec::Cvsd,
                             .quality = AudioQuality::Medium,
                             .sampleRate = 8000U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      int gotSig = 0;
      for (int i = 0; i < 40; ++i) {
        std::ifstream sifs(hfpSigFile);
        if (sifs >> gotSig && gotSig == SIGUSR2) {
          break;
        }
        ::usleep(25000);
      }
      TEST_CHECK(gotSig == SIGUSR2);
      TEST_CHECK(::kill(static_cast<pid_t>(a2dpPid1), 0) == 0);
      TEST_CHECK(::kill(static_cast<pid_t>(hfpPid1), 0) == 0);

      // Legacy bta2dpd fallback (no READY on ctrlFd): switchAudioCodec restarts a2dpChild cleanly.
      const std::string legacyFlag = pidDir + "/legacy";
      {
        std::ofstream lofs(legacyFlag);
        lofs << "1\n";
      }
      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", *BdAddr::parse("11:22:33:44:55:66"),
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Aac,
                             .quality = AudioQuality::High,
                             .sampleRate = 48000U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      const std::int64_t legacyPid1 = waitForPid(a2dpPidFile, a2dpPid1);
      TEST_CHECK(legacyPid1 > 0 && legacyPid1 != a2dpPid1);
      TEST_CHECK(ngDual
                     .switchAudioCodec(
                         "hci0", *BdAddr::parse("11:22:33:44:55:66"),
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Sbc,
                             .quality = AudioQuality::Low,
                             .sampleRate = 44100U,
                             .enableA2dp = true,
                             .enableHfp = true,
                         }
                     )
                     .has_value());
      const std::int64_t legacyPid2 = waitForPid(a2dpPidFile, legacyPid1);
      TEST_CHECK(legacyPid2 > 0 && legacyPid2 != legacyPid1);
      std::filesystem::remove(legacyFlag, ec);
      const std::int64_t a2dpPid2 = legacyPid2;

      // Switching to a different device stops old children and spawns new ones.
      const auto devAddr2 = *BdAddr::parse("22:33:44:55:66:77");
      TEST_CHECK(ngDual
                     .setAudioSession(
                         "hci0", devAddr2,
                         AudioSessionRequest{
                             .profile = AudioProfile::A2dpSink,
                             .codec = AudioCodec::Aac,
                             .quality = AudioQuality::High,
                             .sampleRate = 48000U,
                             .enableA2dp = true,
                             .enableHfp = false,
                         }
                     )
                     .has_value());
      const std::int64_t a2dpPid3 = waitForPid(a2dpPidFile, a2dpPid2);
      TEST_CHECK(a2dpPid3 > 0 && a2dpPid3 != a2dpPid2);
      TEST_CHECK(::kill(static_cast<pid_t>(hfpPid1), 0) != 0);

      // Off stops everything cleanly.
      TEST_CHECK(
          ngDual.setAudioSession("hci0", devAddr2, AudioSessionRequest{.profile = AudioProfile::Off}).has_value()
      );
      const auto offSt = ngDual.queryAudioStatus("hci0");
      TEST_CHECK(offSt.has_value() && !offSt->running);
      ::unsetenv("BSDBLUEZD_TEST_PID_DIR");
    }

    std::filesystem::remove_all(tmpDir, ec);
#endif
  }

  void testNetgraphBackendHidChannels() {
    struct ExtendedSys final : MockBtSyscalls {
      Result<int> openL2capChannel(
          const BdAddr& /*local*/, const BdAddr& /*remote*/, AddressType /*type*/, bool /*isBle*/,
          std::uint16_t /*psm*/, std::uint16_t /*cid*/
      ) override {
        return 210;
      }
      Result<int> openL2capPsmListener(std::uint16_t /*psm*/) override { return 211; }
      Result<int> acceptL2capClient(int /*listenFd*/, BdAddr& outRemote) override {
        outRemote = *BdAddr::parse("11:22:33:44:55:66");
        return 212;
      }
      Result<bool> checkL2capConnected(int /*fd*/) override { return true; }
      Result<std::vector<std::uint8_t>> recvL2capPacket(int /*fd*/) override {
        return std::vector<std::uint8_t>{0xA1U, 0x01U};
      }
      Result<void> sendL2capPacket(int /*fd*/, std::span<const std::uint8_t> data) override {
        m_sent.emplace_back(data.begin(), data.end());
        return {};
      }
      Result<int> openUinputDevice(const UinputDeviceConfig& /*cfg*/) override { return 310; }
      Result<void> writeUinputEvents(int /*fd*/, std::span<const hid::EvdevEvent> evs) override {
        m_uinputCount += evs.size();
        return {};
      }
      void closeUinputDevice(int fd) noexcept override { m_closedUinput = fd; }
      std::vector<std::vector<std::uint8_t>> m_sent;
      std::size_t m_uinputCount = 0;
      int m_closedUinput = -1;
    };

    ExtendedSys sys;
    FreeBsdNetgraphBackend ng(sys, "ubt", true, true);
    TEST_CHECK(ng.enumerateAdapters().has_value());
    TEST_CHECK(ng.openAdapter("hci0").has_value());
    const auto remote = *BdAddr::parse("11:22:33:44:55:66");
    auto ch = ng.openL2capChannel("hci0", remote, AddressType::Random, true, 0U, ble::kL2capCidAtt);
    TEST_CHECK(ch.has_value() && *ch == 210);
    ng.watchChannelFd(*ch, true);
    TEST_CHECK(ng.writeEventFileDescriptors() == std::vector<int>{210});
    int cbCount = 0;
    ng.setChannelEventCallback([&](int fd, bool r, bool w) {
      if (fd == 210 && (r || w)) {
        ++cbCount;
      }
    });
    TEST_CHECK(ng.processWriteEvents(210).has_value() && cbCount == 1);
    TEST_CHECK(ng.processEvents(210).has_value() && cbCount == 2);
    TEST_CHECK(!ng.processWriteEvents(999).has_value());
    TEST_CHECK(ng.checkL2capConnected(210).value_or(false));
    TEST_CHECK(ng.recvL2capPacket(210)->size() == 2U);
    TEST_CHECK(ng.sendL2capPacket(210, std::array<std::uint8_t, 2>{1, 2}).has_value());
    ng.closeChannelFd(210);
    ng.cancelConnect("hci0", remote);
    TEST_CHECK(ng.openL2capChannel("hci0", remote, AddressType::Random, true, 0U, ble::kL2capCidAtt).has_value());
    TEST_CHECK(ng.writeEventFileDescriptors().empty());

    auto lst = ng.openL2capPsmListener(0x0011U);
    TEST_CHECK(lst.has_value() && *lst == 211);
    BdAddr peer;
    TEST_CHECK(ng.acceptL2capClient(211, peer).value_or(-1) == 212);
    ng.closeChannelFd(211);
    ng.closeChannelFd(212);

    auto ufd = ng.openUinputDevice(UinputDeviceConfig{.name = "Test Mouse", .hasPointer = true});
    TEST_CHECK(ufd.has_value() && *ufd == 310);
    const std::array<hid::EvdevEvent, 2> evs = {
        hid::EvdevEvent{.type = hid::kEvKey, .code = hid::kBtnLeft, .value = 1},
        hid::EvdevEvent{.type = hid::kEvSyn, .code = hid::kSynReport, .value = 0},
    };
    TEST_CHECK(ng.writeUinputEvents(*ufd, evs).has_value() && sys.m_uinputCount == 2U);
    ng.closeUinputDevice(*ufd);
    TEST_CHECK(sys.m_closedUinput == 310);

    sys.m_rxQueue.push_back({
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        19,
        hci::kLeSubEvtConnectionComplete,
        0x00,
        0x41,
        0x00,
        0x00,
        0x01,
        0x5D,
        0x80,
        0x64,
        0xCD,
        0x5E,
        0xFB,
        0x06,
        0,
        0,
        0,
        0x2A,
        0,
        0,
    });
    sys.m_rxQueue.push_back({
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        13,
        hci::kLeSubEvtLongTermKeyRequest,
        0x41,
        0x00,
        1,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0x34,
        0x12,
    });
    TEST_CHECK(ng.processEvents(42).has_value());
    // Opening SMP (0x0006) on an already-connected LE peer must not re-arm pendingLeConnects.
    const auto leConnectedPeer = *BdAddr::parse("FB:5E:CD:64:80:5D");
    TEST_CHECK(
        ng.openL2capChannel("hci0", leConnectedPeer, AddressType::Random, true, 0U, ble::kL2capCidSmp).has_value()
    );
    const std::size_t txBeforeCancel = sys.m_written.size();
    ng.cancelConnect("hci0", leConnectedPeer);
    TEST_CHECK(sys.m_written.size() == txBeforeCancel);
    // Active LE scan is paused automatically on ATT channel open, then cleared.
    TEST_CHECK(ng.sendHciCommand("hci0", hci::buildLeSetScanEnableCmd(true, false)).has_value());
    const std::size_t txBeforeAtt = sys.m_written.size();
    TEST_CHECK(
        ng.openL2capChannel("hci0", leConnectedPeer, AddressType::Random, true, 0U, ble::kL2capCidAtt).has_value()
    );
    TEST_CHECK(sys.m_written.size() == txBeforeAtt + 1U);
    ng.closeAdapter("hci0");
  }

  void testHidAndBleWorkflows() {
    MemoryDeviceStore store;
    test::MockAdapterBackend backend;
    backend.m_enableListeners = true;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.20", "/org/noctalia/HidAgent", "DisplayYesNo").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adapterAddr,
            .name = "flowx13",
            .powered = true,
        }
    );

    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000).has_value());
    TEST_CHECK(backend.m_listenerFdByPsm.empty() || !backend.m_listenerPsmByFd.empty());
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.20").has_value());

    // 1. BLE Advertising: non-connectable empty beacon filtered; BLE mouse & bonded RPA resolved.
    const auto anonBeacon = *BdAddr::parse("AA:11:22:33:44:55");
    const auto bleMouseAddr = *BdAddr::parse("FB:5E:CD:64:80:5D");
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x03U,
                    .addressType = AddressType::Random,
                    .address = anonBeacon,
                    .data = {},
                    .rssi = -80
                },
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = bleMouseAddr,
                    .data =
                        {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18, 3, 0x19, 0xC2, 0x03, 7, 0x09, 'M', 'X', ' ', 'L', 'E',
                         '3'},
                    .rssi = -52,
                },
            },
        }
    );
    TEST_CHECK(!mgr.getDevice("/org/bluez/hci0/dev_AA_11_22_33_44_55").has_value());
    const auto bleMouse = mgr.getDevice("/org/bluez/hci0/dev_FB_5E_CD_64_80_5D");
    TEST_CHECK(bleMouse.has_value() && bleMouse->icon == "input-mouse" && bleMouse->transport == DeviceTransport::Le);

    // 2. Classic unnamed mouse inquiry -> Remote Name Request on EvtInquiryComplete -> Name/Icon updated.
    const auto clMouseAddr = *BdAddr::parse("22:33:44:55:66:77");
    mgr.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{.address = clMouseAddr, .deviceClass = 0x002580U, .rssi = -50}},
        }
    );
    mgr.handleHciEvent("hci0", hci::EvtInquiryComplete{});
    TEST_CHECK(!backend.m_sentCommands.empty());
    mgr.handleHciEvent("hci0", hci::EvtRemoteNameComplete{.status = 0U, .address = clMouseAddr, .name = "ThinkMouse"});
    const auto clDev = mgr.getDevice("/org/bluez/hci0/dev_22_33_44_55_66_77");
    TEST_CHECK(clDev.has_value() && clDev->name == "ThinkMouse" && clDev->icon == "input-mouse");

    // 3. Connect BLE Mouse -> ATT channel -> SMP channel -> GATT HOGP + NeedEncryption -> LESC LTK + uinput mouse
    // events!
    std::optional<Result<void>> bleConnRes;
    mgr.connectDeviceAsync("/org/bluez/hci0/dev_FB_5E_CD_64_80_5D", [&](Result<void> r) { bleConnRes = r; });
    mgr.handleHciEvent("hci0", hci::EvtInquiryComplete{});
    TEST_CHECK(backend.m_openedChannels.size() == 1U);
    const int attFd = backend.m_openedChannels[0].fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0051U,
            .peerAddressType = AddressType::Random,
            .address = bleMouseAddr,
        }
    );
    TEST_CHECK(backend.processWriteEvents(attFd).has_value());
    TEST_CHECK(backend.m_openedChannels.size() == 2U);
    const int smpFd = backend.m_openedChannels[1].fd;
    TEST_CHECK(backend.processWriteEvents(smpFd).has_value());
    // MTU 247, Service 0x1812 + Battery 0x180F, chars, Insufficient Auth, EncryptionChange, ReportMap, ReportRef, CCCD,
    // Input!
    auto feedAtt = [&](std::vector<std::uint8_t> pkt) {
      backend.m_inboundPackets[attFd].push_back(std::move(pkt));
      TEST_CHECK(backend.processEvents(attFd).has_value());
    };
    feedAtt({0x03, 247, 0});
    feedAtt({0x11, 6, 0x01, 0x00, 0x04, 0x00, 0x0F, 0x18, 0x10, 0x00, 0xFF, 0xFF, 0x12, 0x18});
    feedAtt({0x09, 7, 2, 0, 0x12, 3, 0, 0x19, 0x2A});
    feedAtt({0x01, 0x08, 3, 0, 0x0A});
    feedAtt({0x09, 7, 17, 0, 0x02, 18, 0, 0x4B, 0x2A, 19, 0, 0x10, 20, 0, 0x4D, 0x2A});
    feedAtt({0x01, 0x08, 20, 0, 0x0A});
    feedAtt({0x0B, 92}); // Battery = 92%
    // Trigger NeedEncryption on Report Map read, then simulate EncryptionChange
    feedAtt({0x01, 0x0A, 18, 0, 0x05});
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0051U, .enabled = 1U});
    // Boot Mouse descriptor bytes returned on retry
    const std::vector<std::uint8_t> bootMouseDesc = {
        0x0B, 0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15,
        0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x03, 0x05, 0x01, 0x09,
        0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06, 0xC0, 0xC0,
    };
    feedAtt(bootMouseDesc);
    feedAtt({0x01, 0x04, 4, 0, 0x0A}); // Battery FindInfo -> none
    feedAtt({0x05, 0x01, 21, 0, 0x08, 0x29, 22, 0, 0x02, 0x29});
    feedAtt({0x01, 0x04, 23, 0, 0x0A});
    feedAtt({0x0B, 0, 1}); // ReportRef ID=0 Input
    feedAtt({0x13});       // Write CCCD ack -> Ready!
    TEST_CHECK(bleConnRes.has_value() && bleConnRes->has_value());
    TEST_CHECK(mgr.getDevice("/org/bluez/hci0/dev_FB_5E_CD_64_80_5D")->battery.percentage == 92U);

    // Send live BLE Mouse notification: left click + dx=7, dy=-3
    feedAtt({0x1B, 20, 0, 0x01, 7, 0xFD, 0});
    TEST_CHECK(!backend.m_uinputEvents.empty());
    const auto& uevs = backend.m_uinputEvents.begin()->second;
    TEST_CHECK(uevs.size() == 4U && uevs[0].code == hid::kBtnLeft && uevs[1].value == 7 && uevs[2].value == -3);

    // Disconnect releases pressed button cleanly
    TEST_CHECK(mgr.disconnectDevice("/org/bluez/hci0/dev_FB_5E_CD_64_80_5D").has_value());
    TEST_CHECK(!backend.m_closedUinputs.empty());

    // 4. Classic HID SDP + Control/Interrupt + incoming wake-up reconnect
    const std::size_t prevChans = backend.m_openedChannels.size();
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0062U,
            .address = clMouseAddr,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == prevChans + 1U);
    const int sdpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(sdpFd).has_value());
    // Feed empty SDP 0x1124 then empty SDP 0x1200 -> falls back to Boot Mouse and opens Ctrl+Intr!
    backend.m_inboundPackets[sdpFd].push_back({0x07, 0x00, 0x01, 0x00, 0x05, 0x00, 0x02, 0x35, 0x00, 0x00});
    TEST_CHECK(backend.processEvents(sdpFd).has_value());
    backend.m_inboundPackets[sdpFd].push_back({0x07, 0x00, 0x02, 0x00, 0x05, 0x00, 0x02, 0x35, 0x00, 0x00});
    TEST_CHECK(backend.processEvents(sdpFd).has_value());
    TEST_CHECK(backend.m_openedChannels.size() == prevChans + 3U);
    const int clCtrlFd = backend.m_openedChannels[prevChans + 1U].fd;
    const int clIntrFd = backend.m_openedChannels[prevChans + 2U].fd;
    TEST_CHECK(backend.processWriteEvents(clCtrlFd).has_value());
    TEST_CHECK(backend.processWriteEvents(clIntrFd).has_value());
    backend.m_inboundPackets[clCtrlFd].push_back({0x70U}); // SET_PROTOCOL -> HANDSHAKE 0x00
    TEST_CHECK(backend.processEvents(clCtrlFd).has_value());
    TEST_CHECK(!backend.m_outboundPackets[clCtrlFd].empty() && backend.m_outboundPackets[clCtrlFd].back()[0] == 0x00U);
    backend.m_inboundPackets[clIntrFd].push_back({0xA1U, 0x00U, 5U, 0xFBU, 0x01U});
    TEST_CHECK(backend.processEvents(clIntrFd).has_value());
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0062U, .reason = 0x13U});

    // LTK request negative reply for unknown key
    mgr.handleHciEvent(
        "hci0", hci::EvtLeLongTermKeyRequest{.handle = 0x0051U, .randomNumber = 9U, .encryptedDiversifier = 1U}
    );
  }

  void testBleLtkAndAgentCoverage(
      test::MockAdapterBackend& backend, AgentRegistry& agents, BluetoothManager& mgr2, const BdAddr& adapterAddr,
      const std::string& smpPath, const BdAddr& smpPeer, const BdAddr& peerBle, const BdAddr& peerClassic,
      int ctrlListen, int intrListen
  ) {
    std::array<std::uint8_t, 32> entPeer{};
    entPeer.fill(0x55U);
    const auto peerEc = ble::generateP256KeyPair(entPeer);
    static constexpr std::array<std::uint8_t, 16> kZero16{};

    // 4. connectDeviceAsync error checks + saved-LTK auto-encryption + connect->pair fast-path + AskPasskey
    std::optional<Result<void>> missingRes;
    mgr2.connectDeviceAsync("/org/bluez/hci0/dev_00_00_00_00_00_99", [&](Result<void> r) { missingRes = r; });
    TEST_CHECK(missingRes.has_value() && !missingRes->has_value());

    // Reconnect bonded trusted LTK device (smpPeer) -> EvtLeConnectionComplete triggers buildLeEnableEncryptionCmd +
    // saved-LTK retry
    std::optional<Result<void>> savedLtkConnRes;
    mgr2.connectDeviceAsync(smpPath, [&](Result<void> r) { savedLtkConnRes = r; });
    const int ltkAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0074U,
            .peerAddressType = AddressType::Public,
            .address = smpPeer,
        }
    );
    TEST_CHECK(backend.processWriteEvents(ltkAttFd).has_value());
    const int ltkSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(ltkSmpFd).has_value());
    backend.m_inboundPackets[ltkAttFd].push_back({0x01U, 0x02U, 0U, 0U, 0x05U});
    TEST_CHECK(backend.processEvents(ltkAttFd).has_value());
    mgr2.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0074U, .enabled = 1U});
    backend.m_inboundPackets[ltkAttFd].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[ltkAttFd].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    TEST_CHECK(backend.processEvents(ltkAttFd).has_value());
    TEST_CHECK(savedLtkConnRes.has_value() && savedLtkConnRes->has_value());
    backend.closeChannelFd(ltkAttFd);
    TEST_CHECK(backend.processEvents(ltkAttFd).has_value());
    mgr2.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0074U, .reason = 0x13U});

    // Connect then Pair on ALREADY-connected ATT/SMP session (KeyboardOnly agent -> AskPasskey + reportId=1)
    TEST_CHECK(agents.registerAgent(":1.40", "/org/noctalia/KbAgent", "KeyboardOnly").has_value());
    TEST_CHECK(agents.requestDefaultAgent("/org/noctalia/KbAgent").has_value());
    const auto kbPeer = *BdAddr::parse("E1:E2:E3:E4:E5:E6");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = kbPeer,
                    .data = {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18, 4, 0x09, 'K', 'B', '1'},
                    .rssi = -41,
                },
            },
        }
    );
    const std::string kbPath = deviceObjectPath("/org/bluez/hci0", kbPeer);
    std::optional<Result<void>> kbConnRes;
    mgr2.connectDeviceAsync(kbPath, [&](Result<void> r) { kbConnRes = r; });
    const int kbAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0076U,
            .peerAddressType = AddressType::Public,
            .address = kbPeer,
        }
    );
    TEST_CHECK(backend.processWriteEvents(kbAttFd).has_value());
    const int kbSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(kbSmpFd).has_value());
    backend.m_inboundPackets[kbAttFd].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[kbAttFd].push_back({0x11U, 6U, 0x01U, 0x00U, 0x10U, 0x00U, 0x12U, 0x18U});
    backend.m_inboundPackets[kbAttFd].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[kbAttFd].push_back({0x09U, 7U, 0x04U, 0U, 0x10U, 0x05U, 0U, 0x4DU, 0x2AU});
    backend.m_inboundPackets[kbAttFd].push_back({0x01U, 0x08U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[kbAttFd].push_back({0x05U, 0x01U, 0x06U, 0U, 0x08U, 0x29U, 0x07U, 0U, 0x02U, 0x29U});
    backend.m_inboundPackets[kbAttFd].push_back({0x01U, 0x04U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[kbAttFd].push_back({0x0BU, 1U, 1U}); // reportId = 1, Input
    backend.m_inboundPackets[kbAttFd].push_back({0x13U});
    TEST_CHECK(backend.processEvents(kbAttFd).has_value());
    TEST_CHECK(kbConnRes.has_value() && kbConnRes->has_value());
    backend.m_inboundPackets[kbAttFd].push_back({0x1BU, 0x05U, 0U, 0x01U, 0x00U, 0x00U});
    TEST_CHECK(backend.processEvents(kbAttFd).has_value());
    // Clear aclHandle via EvtDisconnectionComplete? Or disconnect? Actually keep session & call pairDeviceAsync!
    // Since alreadyConnectedWithHandle would take buildAuthenticationRequestedCmd unless handle==0, let's test
    // pairDeviceAsync:
    std::optional<Result<void>> kbPairRes;
    mgr2.pairDeviceAsync(kbPath, ":1.40", [&](Result<void> r) { kbPairRes = r; });
    backend.closeChannelFd(kbAttFd);
    TEST_CHECK(backend.processEvents(kbAttFd).has_value());
    TEST_CHECK(kbPairRes.has_value() && !kbPairRes->has_value());

    TEST_CHECK(mgr2.setDeviceProperty(kbPath, "Blocked", PropertyValue::fromBool(true)).has_value());
    std::optional<Result<void>> blockedRes;
    mgr2.connectDeviceAsync(kbPath, [&](Result<void> r) { blockedRes = r; });
    TEST_CHECK(blockedRes.has_value() && !blockedRes->has_value());

    // 4a. Dual-transport Public device advertising HOGP 0x1812 (without 0x1124/audio) still routes to LE
    const auto dualBlePeer = *BdAddr::parse("D0:D1:D2:D3:D4:D5");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {
                hci::DiscoveryEntry{
                    .address = dualBlePeer,
                    .pageScanRepMode = 1U,
                    .deviceClass = 0x002580U,
                    .clockOffset = 0U,
                    .rssi = -52,
                    .eir = hci::EirData{.localName = "Dual"},
                },
            },
        }
    );
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = dualBlePeer,
                    .data = {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18},
                    .rssi = -48,
                },
            },
        }
    );
    const std::string dualBlePath = deviceObjectPath("/org/bluez/hci0", dualBlePeer);
    const std::size_t chBeforeDual = backend.m_openedChannels.size();
    std::optional<Result<void>> dualBleConnRes;
    mgr2.connectDeviceAsync(dualBlePath, [&](Result<void> r) { dualBleConnRes = r; });
    TEST_CHECK(backend.m_openedChannels.size() == chBeforeDual + 1U);
    backend.closeChannelFd(backend.m_openedChannels[chBeforeDual].fd);
    TEST_CHECK(backend.processEvents(backend.m_openedChannels[chBeforeDual].fd).has_value());
    TEST_CHECK(dualBleConnRes.has_value() && !dualBleConnRes->has_value());

    // 4b. Unpaired BLE connect WITHOUT calling pair -> connectDeviceAsync triggers startBleTransport while connected
    // next on a fresh device
    const auto fastPairPeer = *BdAddr::parse("F1:F2:F3:F4:F5:F6");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = fastPairPeer,
                    .data = {2, 0x01, 0x06, 4, 0x09, 'F', 'P', '1'},
                    .rssi = -40,
                },
            },
        }
    );
    const std::string fpPath = deviceObjectPath("/org/bluez/hci0", fastPairPeer);
    std::optional<Result<void>> fpConnRes;
    mgr2.connectDeviceAsync(fpPath, [&](Result<void> r) { fpConnRes = r; });
    const int fpAttFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(fpAttFd).has_value());
    const int fpSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(fpSmpFd).has_value());
    backend.m_inboundPackets[fpAttFd].push_back({0x01U, 0x02U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[fpAttFd].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    TEST_CHECK(backend.processEvents(fpAttFd).has_value()); // Ready -> aclHandle still 0!
    TEST_CHECK(fpConnRes.has_value() && fpConnRes->has_value());
    // Now aclHandle == 0 AND attConnected == true AND smpConnected == true -> pairDeviceAsync hits startBleTransport
    // fast-path + AskPasskey!
    std::optional<Result<void>> fpPairRes;
    mgr2.pairDeviceAsync(fpPath, ":1.40", [&](Result<void> r) { fpPairRes = r; });
    backend.m_inboundPackets[fpSmpFd].push_back({0x02U, 0x00U, 0U, 0x05U, 16U, 0U, 0U});
    TEST_CHECK(backend.processEvents(fpSmpFd).has_value());
    backend.closeChannelFd(fpAttFd);
    TEST_CHECK(backend.processEvents(fpAttFd).has_value());
    TEST_CHECK(fpPairRes.has_value() && !fpPairRes->has_value());

    // Blocked? Done. Now test connect -> NeedEncryption -> JustWorks SMP -> PairingSucceeded resuming wantConnect!
    const auto jwNeedEncPeer = *BdAddr::parse("C1:C2:C3:C4:C5:C6");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = jwNeedEncPeer,
                    .data = {2, 0x01, 0x06, 4, 0x09, 'J', 'W', '1'},
                    .rssi = -44,
                },
            },
        }
    );
    const std::string jwPath = deviceObjectPath("/org/bluez/hci0", jwNeedEncPeer);
    std::optional<Result<void>> jwConnRes;
    mgr2.connectDeviceAsync(jwPath, [&](Result<void> r) { jwConnRes = r; });
    const int jwAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0077U,
            .peerAddressType = AddressType::Public,
            .address = jwNeedEncPeer,
        }
    );
    TEST_CHECK(backend.processWriteEvents(jwAttFd).has_value());
    const int jwSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(jwSmpFd).has_value());
    // Insufficient Auth triggers GattActionNeedEncryption -> starts SMP with wantConnect=true -> JustWorks SMP
    // completes & resumes GATT!
    backend.m_inboundPackets[jwAttFd].push_back({0x01U, 0x02U, 0U, 0U, 0x05U});
    TEST_CHECK(backend.processEvents(jwAttFd).has_value());
    TEST_CHECK(!backend.m_outboundPackets[jwSmpFd].empty());
    const std::array<std::uint8_t, 7> jwPres = {0x02U, 0x03U, 0U, 0x09U, 16U, 0x00U, 0x00U};
    backend.m_inboundPackets[jwSmpFd].emplace_back(jwPres.begin(), jwPres.end());
    TEST_CHECK(backend.processEvents(jwSmpFd).has_value());
    const auto& jwInitPk = backend.m_outboundPackets[jwSmpFd].back();
    std::array<std::uint8_t, 32> jwInitX{};
    std::array<std::uint8_t, 32> jwInitY{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      jwInitX[i] = jwInitPk[32U - i];
      jwInitY[i] = jwInitPk[64U - i];
    }
    std::vector<std::uint8_t> jwPeerPk(65U);
    jwPeerPk[0] = 0x0CU;
    for (std::size_t i = 0U; i < 32U; ++i) {
      jwPeerPk[1U + i] = peerEc.publicX[31U - i];
      jwPeerPk[33U + i] = peerEc.publicY[31U - i];
    }
    backend.m_inboundPackets[jwSmpFd].push_back(std::move(jwPeerPk));
    TEST_CHECK(backend.processEvents(jwSmpFd).has_value());
    std::array<std::uint8_t, 16> jwNb{};
    jwNb.fill(0x31U);
    const auto jwCb = ble::smpF4(peerEc.publicX, jwInitX, jwNb, 0U);
    std::vector<std::uint8_t> jwCbPdu(17U);
    jwCbPdu[0] = 0x03U;
    std::ranges::reverse_copy(jwCb, jwCbPdu.begin() + 1);
    backend.m_inboundPackets[jwSmpFd].push_back(std::move(jwCbPdu));
    TEST_CHECK(backend.processEvents(jwSmpFd).has_value());
    const auto& jwNaPkt = backend.m_outboundPackets[jwSmpFd].back();
    std::array<std::uint8_t, 16> jwNa{};
    std::ranges::reverse_copy(std::span<const std::uint8_t>(jwNaPkt).subspan(1U, 16U), jwNa.begin());
    std::vector<std::uint8_t> jwNbPdu(17U);
    jwNbPdu[0] = 0x04U;
    std::ranges::reverse_copy(jwNb, jwNbPdu.begin() + 1);
    backend.m_inboundPackets[jwSmpFd].push_back(std::move(jwNbPdu));
    TEST_CHECK(backend.processEvents(jwSmpFd).has_value());
    const auto jwDh = *ble::computeP256DhKey(peerEc.privateKey, jwInitX, jwInitY);
    const auto jwF5 = ble::smpF5(jwDh, jwNa, jwNb, 0x00U, adapterAddr, 0x00U, jwNeedEncPeer);
    const std::array<std::uint8_t, 3> jwIoB = {jwPres[3], jwPres[2], jwPres[1]};
    const auto jwEb = ble::smpF6(jwF5.macKeyBe, jwNb, jwNa, kZero16, jwIoB, 0x00U, jwNeedEncPeer, 0x00U, adapterAddr);
    std::vector<std::uint8_t> jwEbPdu(17U);
    jwEbPdu[0] = 0x0DU;
    std::ranges::reverse_copy(jwEb, jwEbPdu.begin() + 1);
    backend.m_inboundPackets[jwSmpFd].push_back(std::move(jwEbPdu));
    TEST_CHECK(backend.processEvents(jwSmpFd).has_value());
    // EncryptionChange triggers distributeLocalKeysAndFinish -> SmpActionPairingSucceeded -> resumes wantConnect GATT!
    mgr2.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0077U, .enabled = 1U});
    backend.m_inboundPackets[jwAttFd].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[jwAttFd].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    TEST_CHECK(backend.processEvents(jwAttFd).has_value());
    TEST_CHECK(jwConnRes.has_value() && jwConnRes->has_value());
    backend.closeChannelFd(jwAttFd);
    TEST_CHECK(backend.processEvents(jwAttFd).has_value());

    // Classic Inquiry with Magic Mouse name updates icon without ClassOfDevice
    const auto magicMouseAddr = *BdAddr::parse("22:33:44:55:66:88");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtInquiryResult{
            .entries = {hci::DiscoveryEntry{.address = magicMouseAddr, .deviceClass = 0x002580U, .rssi = -55}},
        }
    );
    mgr2.handleHciEvent(
        "hci0", hci::EvtRemoteNameComplete{.status = 0U, .address = magicMouseAddr, .name = "Magic Mouse 2"}
    );
    TEST_CHECK(mgr2.getDevice(deviceObjectPath("/org/bluez/hci0", magicMouseAddr))->icon == "input-mouse");

    // Discovery filter rejection + unsolicited SMP Security Request 0x0B + DisplayOnly agent

    // 4. BLE discovery filter rejection + unsolicited SMP Security Request 0x0B + DisplayOnly agent
    DiscoveryFilter bredrFilter;
    bredrFilter.transport = "bredr";
    TEST_CHECK(mgr2.setDiscoveryFilter("/org/bluez/hci0", ":1.20", bredrFilter).has_value());
    TEST_CHECK(mgr2.startDiscovery("/org/bluez/hci0", ":1.20").has_value());
    const auto filteredBle = *BdAddr::parse("D1:D2:D3:D4:D5:D6");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = filteredBle,
                    .data = {2, 0x01, 0x06, 4, 0x09, 'F', 'l', 't'},
                    .rssi = -50,
                },
            },
        }
    );
    TEST_CHECK(!mgr2.getDevice(deviceObjectPath("/org/bluez/hci0", filteredBle)).has_value());
    TEST_CHECK(mgr2.stopDiscovery("/org/bluez/hci0", ":1.20").has_value());
    mgr2.handleHciEvent("hci0", hci::EvtInquiryComplete{});
    TEST_CHECK(mgr2.setDiscoveryFilter("/org/bluez/hci0", ":1.20", DiscoveryFilter{}).has_value());

    TEST_CHECK(agents.registerAgent(":1.30", "/org/noctalia/DispAgent", "DisplayOnly").has_value());
    const auto secReqBle = *BdAddr::parse("D7:D8:D9:DA:DB:DC");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = secReqBle,
                    .data = {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18, 4, 0x09, 'S', 'e', 'c'},
                    .rssi = -42,
                },
            },
        }
    );
    const std::string secPath = deviceObjectPath("/org/bluez/hci0", secReqBle);
    std::optional<Result<void>> secConnRes;
    mgr2.connectDeviceAsync(secPath, [&](Result<void> r) { secConnRes = r; });
    const int secAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0075U,
            .peerAddressType = AddressType::Public,
            .address = secReqBle,
        }
    );
    TEST_CHECK(backend.processWriteEvents(secAttFd).has_value());
    const int secSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(secSmpFd).has_value());
    // Unsolicited Security Request (0x0B) on secSmpFd emplaces SMP without pairDeviceAsync
    backend.m_inboundPackets[secSmpFd].push_back({0x0BU, 0x09U});
    backend.m_inboundPackets[secSmpFd].push_back({0x02U, 0x02U, 0x00U, 0x05U, 16U, 0x01U, 0x01U});
    TEST_CHECK(backend.processEvents(secSmpFd).has_value());
    backend.closeChannelFd(secAttFd);
    TEST_CHECK(backend.processEvents(secAttFd).has_value());
    TEST_CHECK(secConnRes.has_value() && !secConnRes->has_value());

    // 5. BLE discovery, TxPower/Name/Alias updates, unknown LE connection failure + socket EOF teardown
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = peerBle,
                    .data = {2, 0x01, 0x06, 2, 0x0A, 4, 3, 0x03, 0x12, 0x18, 5, 0x09, 'K', 'e', 'y', '1'},
                    .rssi = -45,
                },
            },
        }
    );
    const std::string blePath = deviceObjectPath("/org/bluez/hci0", peerBle);
    std::optional<Result<void>> pairRes;
    std::optional<Result<void>> connRes;
    mgr2.pairDeviceAsync(blePath, ":1.20", [&](Result<void> r) { pairRes = r; });
    mgr2.connectDeviceAsync(blePath, [&](Result<void> r) { connRes = r; });
    // Discover newly added attFd; smpFd opens after ATT finishes connecting
    TEST_CHECK(!backend.m_openedChannels.empty());
    const int bleAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0072U,
            .peerAddressType = AddressType::Random,
            .address = peerBle,
        }
    );
    TEST_CHECK(backend.processWriteEvents(bleAttFd).has_value());
    const int bleSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(bleSmpFd).has_value());
    // Re-calling connectDeviceAsync while ATT/SMP already connected hits fast-path
    std::optional<Result<void>> connFastRes;
    mgr2.connectDeviceAsync(blePath, [&](Result<void> r) { connFastRes = r; });
    TEST_CHECK(!connFastRes.has_value());
    // Inject unsolicited SMP Pairing Failed -> settles both Pair & Connect with AuthenticationFailed
    backend.m_inboundPackets[bleSmpFd].push_back({0x05U, 0x08U});
    TEST_CHECK(backend.processEvents(bleSmpFd).has_value());
    TEST_CHECK(pairRes.has_value() && !pairRes->has_value());
    TEST_CHECK(connRes.has_value() && !connRes->has_value());
    TEST_CHECK(connFastRes.has_value() && !connFastRes->has_value());

    // Socket disconnect EOF on attFd tears down BLE session cleanly
    backend.closeChannelFd(bleAttFd);
    TEST_CHECK(backend.processEvents(bleAttFd).has_value());

    // Non-zero LE connection complete status with active discovery restarts LE scan
    TEST_CHECK(mgr2.startDiscovery("/org/bluez/hci0", ":1.20").has_value());
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0x08U,
            .handle = 0U,
            .peerAddressType = AddressType::Random,
            .address = peerBle,
        }
    );

    // Unknown peer LE connection creates new DeviceState, and leaving an active Classic HID session
    // exercises ~BluetoothManager() teardown of open sockets and uinput devices.
    const auto strayBle = *BdAddr::parse("AB:CD:EF:12:34:56");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0073U,
            .peerAddressType = AddressType::Public,
            .address = strayBle,
        }
    );
    TEST_CHECK(mgr2.getDevice(deviceObjectPath("/org/bluez/hci0", strayBle)).has_value());
    backend.m_pendingAccepts[ctrlListen].push_back(peerClassic);
    backend.m_pendingAccepts[intrListen].push_back(peerClassic);
    TEST_CHECK(backend.processEvents(ctrlListen).has_value());
    TEST_CHECK(backend.processEvents(intrListen).has_value());
  }

  void testHidAndBleCoverageExtras() {
    test::MockAdapterBackend backend;
    backend.m_enableListeners = true;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.20", "/org/noctalia/HidAgent", "DisplayYesNo").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto peerBle = *BdAddr::parse("D4:3A:2C:1B:09:88");
    const auto peerClassic = *BdAddr::parse("12:34:56:78:9A:BC");
    const auto unknownClassic = *BdAddr::parse("FE:DC:BA:98:76:54");

    backend.m_adapters.push_back(
        AdapterInfo{
            .id = "hci0",
            .netgraphNode = "ubt0hci",
            .address = adapterAddr,
            .name = "flowx13",
            .powered = true,
        }
    );

    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000).has_value());
    TEST_CHECK(mgr.startDiscovery("/org/bluez/hci0", ":1.20").has_value());

    // 1. Incoming Classic HID PSM 0x0011 / 0x0013 wake-up connections (reject unknown, accept trusted+paired)
    DeviceState trustedHid{};
    trustedHid.adapterPath = "/org/bluez/hci0";
    trustedHid.address = peerClassic;
    trustedHid.path = deviceObjectPath("/org/bluez/hci0", peerClassic);
    trustedHid.name = "Keychron K3";
    trustedHid.alias = "Keychron K3";
    trustedHid.paired = true;
    trustedHid.trusted = true;
    trustedHid.uuids = {"00001124-0000-1000-8000-00805f9b34fb"};
    TEST_CHECK(store.saveDevice(adapterAddr, trustedHid).has_value());

    BluetoothManager mgr2(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr2.initialize(1000).has_value());
    int ctrlListen = -1;
    int intrListen = -1;
    for (const auto& [lfd, psm] : backend.m_listenerPsmByFd) {
      if (psm == 0x0011U) {
        ctrlListen = lfd;
      } else if (psm == 0x0013U) {
        intrListen = lfd;
      }
    }
    TEST_CHECK(ctrlListen >= 0 && intrListen >= 0);
    backend.m_pendingAccepts[ctrlListen].push_back(unknownClassic);
    backend.m_pendingAccepts[ctrlListen].push_back(peerClassic);
    backend.m_pendingAccepts[intrListen].push_back(peerClassic);
    TEST_CHECK(backend.processEvents(ctrlListen).has_value());
    TEST_CHECK(backend.processEvents(intrListen).has_value());
    const auto wakeDev = mgr2.getDevice(trustedHid.path);
    TEST_CHECK(wakeDev.has_value() && wakeDev->connected);
    TEST_CHECK(mgr2.disconnectDevice(trustedHid.path).has_value());

    // 2. Classic SDP continuation + HID record with Report Map + PnP record
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0U,
            .handle = 0x0071U,
            .address = peerClassic,
            .linkType = hci::kLinkTypeAcl,
            .encryptionEnabled = 1U,
        }
    );
    const int sdpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(sdpFd).has_value());
    const std::vector<std::uint8_t> hidRecAttrs = {
        0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x24, 0x09, 0x02, 0x06, 0x35, 0x09, 0x35,
        0x07, 0x08, 0x22, 0x25, 0x03, 0x05, 0x01, 0xC0, 0x09, 0x02, 0x0E, 0x28, 0x01,
    };
    std::vector<std::uint8_t> fullAttrList = {
        0x35,
        static_cast<std::uint8_t>(2U + hidRecAttrs.size()),
        0x35,
        static_cast<std::uint8_t>(hidRecAttrs.size()),
    };
    fullAttrList.insert(fullAttrList.end(), hidRecAttrs.begin(), hidRecAttrs.end());
    const std::size_t half = fullAttrList.size() / 2U;
    std::vector<std::uint8_t> sdpChunk1 = {
        0x07, 0x00, 0x01, 0x00, static_cast<std::uint8_t>(2U + half + 3U), 0x00, static_cast<std::uint8_t>(half),
    };
    sdpChunk1.insert(sdpChunk1.end(), fullAttrList.begin(), fullAttrList.begin() + static_cast<std::ptrdiff_t>(half));
    sdpChunk1.push_back(0x02U);
    sdpChunk1.push_back(0xAAU);
    sdpChunk1.push_back(0xBBU);
    backend.m_inboundPackets[sdpFd].push_back(sdpChunk1);
    TEST_CHECK(backend.processEvents(sdpFd).has_value());
    const std::size_t rem = fullAttrList.size() - half;
    std::vector<std::uint8_t> sdpChunk2 = {
        0x07, 0x00, 0x02, 0x00, static_cast<std::uint8_t>(2U + rem + 1U), 0x00, static_cast<std::uint8_t>(rem),
    };
    sdpChunk2.insert(sdpChunk2.end(), fullAttrList.begin() + static_cast<std::ptrdiff_t>(half), fullAttrList.end());
    sdpChunk2.push_back(0x00U);
    backend.m_inboundPackets[sdpFd].push_back(sdpChunk2);
    TEST_CHECK(backend.processEvents(sdpFd).has_value());
    const std::vector<std::uint8_t> pnpAttrs = {
        0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x12, 0x00, 0x09, 0x02, 0x01, 0x09, 0x04, 0x6D, 0x09, 0x02,
        0x02, 0x09, 0xB3, 0x19, 0x09, 0x02, 0x03, 0x09, 0x01, 0x02, 0x09, 0x02, 0x05, 0x09, 0x00, 0x02,
    };
    std::vector<std::uint8_t> sdpPnpRsp = {
        0x07,
        0x00,
        0x03,
        0x00,
        static_cast<std::uint8_t>(7U + pnpAttrs.size()),
        0x00,
        static_cast<std::uint8_t>(4U + pnpAttrs.size()),
        0x35,
        static_cast<std::uint8_t>(2U + pnpAttrs.size()),
        0x35,
        static_cast<std::uint8_t>(pnpAttrs.size()),
    };
    sdpPnpRsp.insert(sdpPnpRsp.end(), pnpAttrs.begin(), pnpAttrs.end());
    sdpPnpRsp.push_back(0x00U);
    backend.m_inboundPackets[sdpFd].push_back(sdpPnpRsp);
    TEST_CHECK(backend.processEvents(sdpFd).has_value());
    TEST_CHECK(mgr2.getDevice(trustedHid.path)->hidBootDevice);

    // 3. Full LESC DisplayYesNo SMP Pairing + RPA Auto-Reconnect
    const auto smpPeer = *BdAddr::parse("C8:3E:A7:01:02:03");
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Public,
                    .address = smpPeer,
                    .data = {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18, 6, 0x09, 'M', 'X', ' ', 'S', 'M'},
                    .rssi = -40,
                },
            },
        }
    );
    const std::string smpPath = deviceObjectPath("/org/bluez/hci0", smpPeer);
    TEST_CHECK(mgr2.setDeviceProperty(smpPath, "Trusted", PropertyValue::fromBool(true)).has_value());
    std::optional<Result<void>> smpPairRes;
    mgr2.pairDeviceAsync(smpPath, ":1.20", [&](Result<void> r) { smpPairRes = r; });
    const int smpAttFd = backend.m_openedChannels.back().fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0074U,
            .peerAddressType = AddressType::Public,
            .address = smpPeer,
        }
    );
    TEST_CHECK(backend.processWriteEvents(smpAttFd).has_value());
    const int smpSmpFd = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(smpSmpFd).has_value());
    TEST_CHECK(!backend.m_outboundPackets[smpSmpFd].empty());
    const auto& sentPreq = backend.m_outboundPackets[smpSmpFd].back();
    TEST_CHECK(sentPreq.size() == 7U && sentPreq[0] == 0x01U);

    std::array<std::uint8_t, 32> entPeer{};
    entPeer.fill(0x55U);
    const auto peerEc = ble::generateP256KeyPair(entPeer);
    std::array<std::uint8_t, 7> pres = {0x02U, 0x01U, 0x00U, 0x0DU, 16U, 0x02U, 0x02U};
    backend.m_inboundPackets[smpSmpFd].emplace_back(pres.begin(), pres.end());
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    const auto& sentInitPk = backend.m_outboundPackets[smpSmpFd].back();
    std::array<std::uint8_t, 32> initXBe{};
    std::array<std::uint8_t, 32> initYBe{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      initXBe[i] = sentInitPk[32U - i];
      initYBe[i] = sentInitPk[64U - i];
    }
    std::vector<std::uint8_t> peerPk(65U);
    peerPk[0] = 0x0CU;
    for (std::size_t i = 0U; i < 32U; ++i) {
      peerPk[1U + i] = peerEc.publicX[31U - i];
      peerPk[33U + i] = peerEc.publicY[31U - i];
    }
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(peerPk));
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    std::array<std::uint8_t, 16> nbBe{};
    nbBe.fill(0x66U);
    const auto cbBe = ble::smpF4(peerEc.publicX, initXBe, nbBe, 0U);
    std::vector<std::uint8_t> cbPdu(17U);
    cbPdu[0] = 0x03U;
    std::ranges::reverse_copy(cbBe, cbPdu.begin() + 1);
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(cbPdu));
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    const auto& sentNa = backend.m_outboundPackets[smpSmpFd].back();
    std::array<std::uint8_t, 16> naBe{};
    std::ranges::reverse_copy(std::span<const std::uint8_t>(sentNa).subspan(1U, 16U), naBe.begin());
    std::vector<std::uint8_t> nbPdu(17U);
    nbPdu[0] = 0x04U;
    std::ranges::reverse_copy(nbBe, nbPdu.begin() + 1);
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(nbPdu));
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    const auto dh = *ble::computeP256DhKey(peerEc.privateKey, initXBe, initYBe);
    const auto f5 = ble::smpF5(dh, naBe, nbBe, 0x00U, adapterAddr, 0x00U, smpPeer);
    static constexpr std::array<std::uint8_t, 16> kZero16{};
    const std::array<std::uint8_t, 3> ioB = {pres[3], pres[2], pres[1]};
    const auto ebBe = ble::smpF6(f5.macKeyBe, nbBe, naBe, kZero16, ioB, 0x00U, smpPeer, 0x00U, adapterAddr);
    std::vector<std::uint8_t> ebPdu(17U);
    ebPdu[0] = 0x0DU;
    std::ranges::reverse_copy(ebBe, ebPdu.begin() + 1);
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(ebPdu));
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    backend.m_outboundPackets[smpSmpFd].clear();
    mgr2.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0074U, .enabled = 1U});
    std::array<std::uint8_t, 16> peerIrkBe{};
    peerIrkBe.fill(0x2AU);
    std::vector<std::uint8_t> idInfo(17U);
    idInfo[0] = 0x08U;
    std::ranges::reverse_copy(peerIrkBe, idInfo.begin() + 1);
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(idInfo));
    std::vector<std::uint8_t> idAddr = {0x09U, 0x00U};
    const auto smpPeerLe = smpPeer.toLittleEndian();
    idAddr.insert(idAddr.end(), smpPeerLe.begin(), smpPeerLe.end());
    backend.m_inboundPackets[smpSmpFd].push_back(std::move(idAddr));
    TEST_CHECK(backend.processEvents(smpSmpFd).has_value());
    TEST_CHECK(smpPairRes.has_value() && smpPairRes->has_value());
    bool sentNonZeroLocalIrk = false;
    for (const auto& pkt : backend.m_outboundPackets[smpSmpFd]) {
      if (pkt.size() == 17U && pkt[0] == 0x08U) {
        for (std::size_t k = 1U; k < 17U; ++k) {
          if (pkt[k] != 0U) {
            sentNonZeroLocalIrk = true;
            break;
          }
        }
      }
    }
    TEST_CHECK(sentNonZeroLocalIrk);

    std::optional<Result<void>> smpConnRes;
    mgr2.connectDeviceAsync(smpPath, [&](Result<void> r) { smpConnRes = r; });
    backend.m_inboundPackets[smpAttFd].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[smpAttFd].push_back({0x11U, 6U, 0x01U, 0x00U, 0x10U, 0x00U, 0x12U, 0x18U});
    backend.m_inboundPackets[smpAttFd].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[smpAttFd].push_back(
        {0x09U, 7U, 0x02U, 0U, 0x02U, 0x03U, 0U, 0x00U, 0x2AU, 0x04U, 0U, 0x02U, 0x05U, 0U, 0x01U, 0x2AU}
    );
    backend.m_inboundPackets[smpAttFd].push_back(
        {0x09U, 7U, 0x06U, 0U, 0x02U, 0x07U, 0U, 0x50U, 0x2AU, 0x08U, 0U, 0x02U, 0x09U, 0U, 0x4BU, 0x2AU}
    );
    backend.m_inboundPackets[smpAttFd].push_back({0x01U, 0x08U, 0U, 0U, 0x0AU});
    backend.m_inboundPackets[smpAttFd].push_back({0x0BU, 'M', 'X', ' ', 'M', 'a', 's', 't', 'e', 'r', ' ', '3'});
    backend.m_inboundPackets[smpAttFd].push_back({0x0BU, 0xC2U, 0x03U});
    backend.m_inboundPackets[smpAttFd].push_back({0x0BU, 0x02U, 0x6DU, 0x04U, 0x23U, 0xB0U, 0x01U, 0x00U});
    backend.m_inboundPackets[smpAttFd].push_back({0x01U, 0x0AU, 0U, 0U, 0x0AU});
    TEST_CHECK(backend.processEvents(smpAttFd).has_value());
    TEST_CHECK(smpConnRes.has_value() && smpConnRes->has_value());
    backend.closeChannelFd(smpAttFd);
    TEST_CHECK(backend.processEvents(smpAttFd).has_value());
    mgr2.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0074U, .reason = 0x13U});

    const std::array<std::uint8_t, 3> prand = {0x60U, 0x11U, 0x22U};
    const auto ah = ble::smpAh(peerIrkBe, prand);
    const BdAddr smpRpa{.bytes = {prand[0], prand[1], prand[2], ah[0], ah[1], ah[2]}};
    const std::size_t chansBeforeRpa = backend.m_openedChannels.size();
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = smpRpa,
                    .data = {2, 0x01, 0x06},
                    .rssi = -38,
                },
            },
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == chansBeforeRpa + 1U);
    const int failAttFd = backend.m_openedChannels[chansBeforeRpa].fd;
    mgr2.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = smpRpa,
                    .data = {2, 0x01, 0x06},
                    .rssi = -39,
                },
            },
        }
    );
    backend.m_channelConnectErrors[failAttFd] = "conn refused";
    TEST_CHECK(backend.processWriteEvents(failAttFd).has_value());

    testBleLtkAndAgentCoverage(
        backend, agents, mgr2, adapterAddr, smpPath, smpPeer, peerBle, peerClassic, ctrlListen, intrListen
    );
  }

  void testBleSessionTimeoutCancelAndSecurityReq() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.90", "/org/test/Agent", "NoInputNoOutput").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    backend.m_adapters.push_back(
        AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = adapterAddr, .powered = true}
    );

    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000U).has_value());
    backend.m_sentCommands.clear();

    const auto randMouse = *BdAddr::parse("D4:36:14:C8:66:2B");
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = randMouse,
                    .data = {2, 0x01, 0x06, 3, 0x03, 0x12, 0x18, 9, 0x09, 'L', 'o', 'g', 'i', ' ', 'M', '6', '5'},
                    .rssi = -52,
                },
            },
        }
    );
    const std::string mousePath = deviceObjectPath("/org/bluez/hci0", randMouse);

    // 1. Pair timeout tears down unconnected BLE session and allows clean retry
    std::optional<Result<void>> pairTimeoutRes;
    mgr.setNowMs(2000U);
    mgr.pairDeviceAsync(mousePath, ":1.90", [&](Result<void> r) { pairTimeoutRes = r; });
    const std::size_t chCount1 = backend.m_openedChannels.size();
    TEST_CHECK(chCount1 == 1U);
    mgr.tick(2000U + 45000U);
    TEST_CHECK(pairTimeoutRes.has_value() && !pairTimeoutRes->has_value());
    TEST_CHECK(backend.m_canceledConnects.size() == 1U && backend.m_canceledConnects[0] == randMouse);

    // 2. Retrying opens fresh ATT->SMP channels, handles LE_Create_Connection CmdStatus failure & ATT peer req
    std::optional<Result<void>> retryPairRes;
    mgr.setNowMs(50000U);
    mgr.pairDeviceAsync(mousePath, ":1.90", [&](Result<void> r) { retryPairRes = r; });
    TEST_CHECK(backend.m_openedChannels.size() == 2U);
    mgr.handleHciEvent(
        "hci0", hci::EvtCommandStatus{.status = 0x0CU, .numCmdPackets = 1U, .opcode = hci::kOpLeCreateConnection}
    );
    mgr.tick(50200U);
    TEST_CHECK(backend.m_openedChannels.size() == 3U);
    const int attFd = backend.m_openedChannels[2].fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0081U,
            .peerAddressType = AddressType::Random,
            .address = randMouse,
        }
    );
    TEST_CHECK(backend.processWriteEvents(attFd).has_value());
    TEST_CHECK(backend.m_openedChannels.size() == 4U);
    const int smpFd = backend.m_openedChannels[3].fd;
    TEST_CHECK(backend.processWriteEvents(smpFd).has_value());
    backend.m_outboundPackets.clear();
    backend.m_inboundPackets[attFd].push_back({0x02U, 0x80U, 0x00U});
    TEST_CHECK(backend.processEvents(attFd).has_value());
    TEST_CHECK(
        backend.m_outboundPackets.contains(attFd)
        && backend.m_outboundPackets[attFd].back() == (std::vector<std::uint8_t>{0x03U, 0xF7U, 0x00U})
    );
    // BLE EvtEncryptionChange must not query Classic SDP, and spurious BR/EDR Connection_Complete error
    // during an active BLE session must not fail pending Pair().
    backend.m_sdpUuids = {"0000110b-0000-1000-8000-00805f9b34fb"};
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0081U, .enabled = 1U});
    const auto midBle = mgr.getDevice(mousePath);
    TEST_CHECK(midBle.has_value() && !midBle->servicesResolved && !midBle->audio.present());
    mgr.handleHciEvent(
        "hci0",
        hci::EvtConnectionComplete{
            .status = 0x04U,
            .handle = 0x0FFFU,
            .address = randMouse,
            .linkType = hci::kLinkTypeAcl,
        }
    );
    TEST_CHECK(!retryPairRes.has_value());
    backend.m_sdpUuids.clear();
    TEST_CHECK(mgr.cancelPairing(mousePath).has_value());
    TEST_CHECK(retryPairRes.has_value() && retryPairRes->error().code == BluezError::AuthenticationCanceled);
    TEST_CHECK(!backend.m_disconnectedHandles.empty() && backend.m_disconnectedHandles.back() == 0x0081U);

    // Also test SMP channel open failure when ATT completes while L2CAP open fails
    std::optional<Result<void>> smpOpenFailRes;
    mgr.setNowMs(52000U);
    mgr.pairDeviceAsync(mousePath, ":1.90", [&](Result<void> r) { smpOpenFailRes = r; });
    const int fAttFd = backend.m_openedChannels.back().fd;
    backend.m_failL2capChannel = true;
    TEST_CHECK(backend.processWriteEvents(fAttFd).has_value());
    backend.m_failL2capChannel = false;
    TEST_CHECK(smpOpenFailRes.has_value() && !smpOpenFailRes->has_value());

    // 3. Bonded BLE reconnect receiving Security Request (0x0B) encrypts with saved LTK + EncryptionChange error fails
    const auto bondedAddr = *BdAddr::parse("EE:33:44:55:66:77");
    DeviceState bonded{};
    bonded.adapterPath = "/org/bluez/hci0";
    bonded.address = bondedAddr;
    bonded.path = deviceObjectPath("/org/bluez/hci0", bondedAddr);
    bonded.addressType = AddressType::Random;
    bonded.transport = DeviceTransport::Le;
    bonded.uuids = {"00001812-0000-1000-8000-00805f9b34fb"};
    bonded.paired = true;
    bonded.bonded = true;
    bonded.hasLtk = true;
    bonded.ltk.fill(0x5AU);
    bonded.ltkEdiv = 0x1122U;
    bonded.ltkRand = 0x33445566778899AAULL;
    TEST_CHECK(store.saveDevice(adapterAddr, bonded).has_value());

    BluetoothManager mgrBonded(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgrBonded.initialize(51000U).has_value());

    std::optional<Result<void>> bondedConnRes;
    mgrBonded.connectDeviceAsync(bonded.path, [&](Result<void> r) { bondedConnRes = r; });
    const int bAttFd = backend.m_openedChannels.back().fd;
    mgrBonded.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0082U,
            .peerAddressType = AddressType::Random,
            .address = bondedAddr,
        }
    );
    TEST_CHECK(backend.processWriteEvents(bAttFd).has_value());
    const int bSmpFd = backend.m_openedChannels.back().fd;
    backend.m_inboundPackets[bSmpFd].push_back({0x0BU, 0x01U});
    TEST_CHECK(backend.processWriteEvents(bSmpFd).has_value());
    TEST_CHECK(backend.processEvents(bSmpFd).has_value());
    mgrBonded.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0x06U, .handle = 0x0082U, .enabled = 0U});
    TEST_CHECK(bondedConnRes.has_value() && !bondedConnRes->has_value());
    TEST_CHECK(!backend.m_disconnectedHandles.empty() && backend.m_disconnectedHandles.back() == 0x0082U);
  }

  void testBleConnectSerializationAndPostPairRetry() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    TEST_CHECK(agents.registerAgent(":1.91", "/org/test/Agent91", "NoInputNoOutput").has_value());
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    backend.m_adapters.push_back(
        AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = adapterAddr, .powered = true}
    );

    const auto addrBonded = *BdAddr::parse("D4:36:14:C8:66:01");
    DeviceState bonded{};
    bonded.adapterPath = "/org/bluez/hci0";
    bonded.address = addrBonded;
    bonded.path = deviceObjectPath("/org/bluez/hci0", addrBonded);
    bonded.addressType = AddressType::Random;
    bonded.transport = DeviceTransport::Le;
    bonded.uuids = {"00001812-0000-1000-8000-00805f9b34fb"};
    bonded.paired = true;
    bonded.bonded = true;
    bonded.trusted = true;
    bonded.hasLtk = true;
    bonded.ltk.fill(0x22U);
    bonded.ltkKeySize = 16U;
    TEST_CHECK(store.saveDevice(adapterAddr, bonded).has_value());

    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000U).has_value());
    mgr.setNowMs(1000U);

    const auto addrA = *BdAddr::parse("D4:36:14:C8:66:2B");
    const auto addrB = *BdAddr::parse("D4:36:14:C8:66:2C");
    const auto addrC = *BdAddr::parse("C8:D9:26:14:BD:E2");
    for (const auto& [addr, name] : std::vector<std::pair<BdAddr, std::string>>{
             {addrA, "A"},
             {addrB, "Logi M650"},
             {addrC, "Keychron K3 Max"},
         }) {
      std::vector<std::uint8_t> data = {2U, 0x01U, 0x06U, 3U, 0x03U, 0x12U, 0x18U};
      data.push_back(static_cast<std::uint8_t>(1U + name.size()));
      data.push_back(0x09U);
      data.insert(data.end(), name.begin(), name.end());
      mgr.handleHciEvent(
          "hci0",
          hci::EvtLeAdvertisingReport{
              .reports = {
                  hci::LeAdvertisingReportItem{
                      .eventType = 0x00U,
                      .addressType = AddressType::Random,
                      .address = addr,
                      .data = std::move(data),
                      .rssi = -50,
                  },
              },
          }
      );
    }
    const std::string pathA = deviceObjectPath("/org/bluez/hci0", addrA);
    const std::string pathB = deviceObjectPath("/org/bluez/hci0", addrB);
    const std::string pathC = deviceObjectPath("/org/bluez/hci0", addrC);

    // 1. Concurrent pre-ACL pairDeviceAsync(A) and pairDeviceAsync(B) serialize strictly one ATT open at a time.
    std::optional<Result<void>> pairResA;
    std::optional<Result<void>> pairResB;
    mgr.pairDeviceAsync(pathA, ":1.91", [&](Result<void> r) { pairResA = r; });
    TEST_CHECK(backend.m_openedChannels.size() == 1U);
    TEST_CHECK(backend.m_openedChannels[0].remoteAddr == addrA);

    mgr.pairDeviceAsync(pathB, ":1.91", [&](Result<void> r) { pairResB = r; });
    TEST_CHECK(backend.m_openedChannels.size() == 1U);

    // Canceling A sets leCancelPending until controller finishes cancel, then B launches automatically.
    TEST_CHECK(mgr.cancelPairing(pathA).has_value());
    TEST_CHECK(pairResA.has_value() && pairResA->error().code == BluezError::AuthenticationCanceled);
    TEST_CHECK(backend.m_openedChannels.size() == 1U);
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0x02U,
            .handle = 0U,
            .peerAddressType = AddressType::Random,
            .address = addrA,
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == 2U);
    TEST_CHECK(backend.m_openedChannels[1].remoteAddr == addrB);

    // 2. Canceling B while C is queued unblocks via EvtCommandComplete(0x200E, status=0x0C) if controller lost state.
    std::optional<Result<void>> pairResC;
    mgr.pairDeviceAsync(pathC, ":1.91", [&](Result<void> r) { pairResC = r; });
    TEST_CHECK(backend.m_openedChannels.size() == 2U);
    TEST_CHECK(mgr.cancelPairing(pathB).has_value());
    TEST_CHECK(pairResB.has_value() && pairResB->error().code == BluezError::AuthenticationCanceled);
    mgr.handleHciEvent(
        "hci0",
        hci::EvtCommandComplete{.numCmdPackets = 1U, .opcode = hci::kOpLeCreateConnectionCancel, .status = 0x0CU}
    );
    TEST_CHECK(backend.m_openedChannels.size() == 3U);
    TEST_CHECK(backend.m_openedChannels[2].remoteAddr == addrC);

    // Cancel C to leave pre-ACL queue clean
    TEST_CHECK(mgr.cancelPairing(pathC).has_value());
    TEST_CHECK(pairResC.has_value() && pairResC->error().code == BluezError::AuthenticationCanceled);
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0x02U,
            .handle = 0U,
            .peerAddressType = AddressType::Random,
            .address = addrC,
        }
    );

    // 3. Background bleAutoReconnect pre-ACL session is preempted when user initiates connect on B.
    mgr.setNowMs(2000U);
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x00U,
                    .addressType = AddressType::Random,
                    .address = addrBonded,
                    .data = {2U, 0x01U, 0x06U, 3U, 0x03U, 0x12U, 0x18U},
                    .rssi = -55,
                },
            },
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == 4U);
    TEST_CHECK(backend.m_openedChannels[3].remoteAddr == addrBonded);

    std::optional<Result<void>> preemptPairResB;
    mgr.pairDeviceAsync(pathB, ":1.91", [&](Result<void> r) { preemptPairResB = r; });
    TEST_CHECK(backend.m_canceledConnects.back() == addrBonded);
    TEST_CHECK(backend.m_openedChannels.size() == 4U); // waits for bonded cancel completion
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0x02U,
            .handle = 0U,
            .peerAddressType = AddressType::Random,
            .address = addrBonded,
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == 5U);
    TEST_CHECK(backend.m_openedChannels[4].remoteAddr == addrB);

    // 4. SMP pairing success starts GATT immediately, and post-pair disconnect retries Connect once transparently.
    const int attB = backend.m_openedChannels[4].fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0091U,
            .peerAddressType = AddressType::Random,
            .address = addrB,
        }
    );
    TEST_CHECK(backend.processWriteEvents(attB).has_value());
    TEST_CHECK(backend.m_openedChannels.size() == 6U);
    const int smpB = backend.m_openedChannels[5].fd;
    TEST_CHECK(backend.processWriteEvents(smpB).has_value());

    // Complete Legacy JustWorks SMP pairing
    TEST_CHECK(backend.m_outboundPackets.contains(smpB) && !backend.m_outboundPackets[smpB].empty());
    const auto preq = backend.m_outboundPackets[smpB].back();
    TEST_CHECK(preq.size() == 7U && preq[0] == 0x01U);
    const std::array<std::uint8_t, 7> pres = {0x02U, 0x03U, 0x00U, 0x01U, 16U, 0x01U, 0x00U};
    backend.m_inboundPackets[smpB].emplace_back(pres.begin(), pres.end());
    TEST_CHECK(backend.processEvents(smpB).has_value());
    const auto pcInit = backend.m_outboundPackets[smpB].back();
    TEST_CHECK(pcInit.size() == 17U && pcInit[0] == 0x03U);
    std::array<std::uint8_t, 16> zeroTk{};
    std::array<std::uint8_t, 16> nbBe{};
    nbBe.fill(0x33U);
    const auto cbBe = ble::smpC1(
        zeroTk, nbBe, std::span<const std::uint8_t, 7>(preq.data(), 7U), pres, 0x00U, adapterAddr, 0x01U, addrB
    );
    std::vector<std::uint8_t> cbPdu(17U);
    cbPdu[0] = 0x03U;
    std::ranges::reverse_copy(cbBe, cbPdu.begin() + 1);
    backend.m_inboundPackets[smpB].push_back(std::move(cbPdu));
    TEST_CHECK(backend.processEvents(smpB).has_value());
    std::vector<std::uint8_t> rbPdu(17U);
    rbPdu[0] = 0x04U;
    std::ranges::reverse_copy(nbBe, rbPdu.begin() + 1);
    backend.m_inboundPackets[smpB].push_back(std::move(rbPdu));
    TEST_CHECK(backend.processEvents(smpB).has_value());
    backend.m_outboundPackets[attB].clear();
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0091U, .enabled = 1U});
    TEST_CHECK(preemptPairResB.has_value() && preemptPairResB->has_value());
    // GATT MTU Exchange started immediately on attB upon SMP success without waiting for Connect()
    TEST_CHECK(
        backend.m_outboundPackets.contains(attB)
        && backend.m_outboundPackets[attB].front() == (std::vector<std::uint8_t>{0x02U, 0xF7U, 0x00U})
    );

    // Applet calls Connect() and peripheral drops pairing link (reason=0x13) before Connected=true -> 1-shot retry!
    std::optional<Result<void>> postPairConnRes;
    mgr.connectDeviceAsync(pathB, [&](Result<void> r) { postPairConnRes = r; });
    TEST_CHECK(!postPairConnRes.has_value());
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x0091U, .reason = 0x13U});
    TEST_CHECK(!postPairConnRes.has_value());
    mgr.tick(2250U);
    TEST_CHECK(backend.m_openedChannels.size() == 7U);
    const int attB2 = backend.m_openedChannels[6].fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x0092U,
            .peerAddressType = AddressType::Random,
            .address = addrB,
        }
    );
    TEST_CHECK(backend.processWriteEvents(attB2).has_value());
    mgr.handleHciEvent("hci0", hci::EvtEncryptionChange{.status = 0U, .handle = 0x0092U, .enabled = 1U});
    backend.m_inboundPackets[attB2].push_back({0x03U, 247U, 0U});
    backend.m_inboundPackets[attB2].push_back({0x01U, 0x10U, 0U, 0U, 0x0AU});
    TEST_CHECK(backend.processEvents(attB2).has_value());
    TEST_CHECK(postPairConnRes.has_value() && postPairConnRes->has_value());
  }

  void testBleQueueEdgeCases() {
    using namespace bsdbluezd;
    test::MockAdapterBackend backend;
    MemoryDeviceStore store;
    AgentRegistry agents;
    test::MockAgentClient agentClient;
    test::MockNotifier notifier;
    const auto adapterAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    backend.m_adapters.push_back(
        AdapterInfo{.id = "hci0", .netgraphNode = "ubt0hci", .address = adapterAddr, .name = "flowx13", .powered = true}
    );
    BluetoothManager mgr(backend, store, agents, agentClient, notifier);
    TEST_CHECK(mgr.initialize(1000U).has_value());

    const auto addr1 = *BdAddr::parse("E1:11:22:33:44:01");
    const auto addr2 = *BdAddr::parse("E1:11:22:33:44:02");
    const auto addrBonded = *BdAddr::parse("E1:11:22:33:44:03");

    DeviceState bonded{};
    bonded.adapterPath = "/org/bluez/hci0";
    bonded.address = addrBonded;
    bonded.path = deviceObjectPath("/org/bluez/hci0", addrBonded);
    bonded.addressType = AddressType::Random;
    bonded.transport = DeviceTransport::Le;
    bonded.uuids = {"00001812-0000-1000-8000-00805f9b34fb"};
    bonded.paired = true;
    bonded.trusted = true;
    bonded.hasLtk = true;
    bonded.ltk.fill(0x42U);
    TEST_CHECK(store.saveDevice(adapterAddr, bonded).has_value());
    TEST_CHECK(mgr.syncAdapters(1000U).has_value());

    for (const auto& [addr, name] : std::vector<std::pair<BdAddr, std::string>>{
             {addr1, "Edge Mouse 1"},
             {addr2, "Edge Mouse 2"},
         }) {
      std::vector<std::uint8_t> data = {2U, 0x01U, 0x06U, 3U, 0x03U, 0x12U, 0x18U};
      data.push_back(static_cast<std::uint8_t>(1U + name.size()));
      data.push_back(0x09U);
      data.insert(data.end(), name.begin(), name.end());
      mgr.handleHciEvent(
          "hci0",
          hci::EvtLeAdvertisingReport{
              .reports = {
                  hci::LeAdvertisingReportItem{
                      .eventType = 0x00U,
                      .addressType = AddressType::Random,
                      .address = addr,
                      .data = std::move(data),
                      .rssi = -45,
                  },
              },
          }
      );
    }
    const std::string path1 = deviceObjectPath("/org/bluez/hci0", addr1);
    const std::string path2 = deviceObjectPath("/org/bluez/hci0", addr2);

    // 1. Coalesce pairDeviceAsync onto queued connectDeviceAsync on deferred addr2, sync connectDevice behind
    // addr1, and tick() while addr1 is still pre-ACL (exercising collectReadyDeferredConnectsLocked bleCreateBusy).
    std::optional<Result<void>> pair1Res;
    std::optional<Result<void>> conn2Res;
    std::optional<Result<void>> pair2Res;
    mgr.setNowMs(1500U);
    mgr.pairDeviceAsync(path1, ":1.92", [&](Result<void> r) { pair1Res = r; });
    mgr.connectDeviceAsync(path2, [&](Result<void> r) { conn2Res = r; });
    mgr.pairDeviceAsync(path2, ":1.92", [&](Result<void> r) { pair2Res = r; });
    const std::size_t opened1 = backend.m_openedChannels.size();
    TEST_CHECK(opened1 == 1U);
    mgr.tick(1600U);
    TEST_CHECK(backend.m_openedChannels.size() == opened1);

    // Bonded HID advertisement is suppressed while addr1 has pending ops / pre-ACL session
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeAdvertisingReport{
            .reports = {
                hci::LeAdvertisingReportItem{
                    .eventType = 0x04U,
                    .addressType = AddressType::Random,
                    .address = addrBonded,
                    .data = {2U, 0x01U, 0x06U, 3U, 0x03U, 0x12U, 0x18U},
                    .rssi = -50,
                },
            },
        }
    );
    TEST_CHECK(backend.m_openedChannels.size() == opened1);

    // Sync connectDevice for addrBonded defers behind addr1
    const auto syncRes = mgr.connectDevice("/org/bluez/hci0", addrBonded, AddressType::Random);
    TEST_CHECK(syncRes.has_value() && *syncRes == bonded.path);
    TEST_CHECK(backend.m_openedChannels.size() == opened1);

    // Cancel addr1 -> leCancelPending deadline expires after +250ms in tick(), launching addr2 while addrBonded stays
    // queued!
    TEST_CHECK(mgr.cancelPairing(path1).has_value());
    TEST_CHECK(pair1Res.has_value() && pair1Res->error().code == BluezError::AuthenticationCanceled);
    mgr.tick(1900U);
    TEST_CHECK(backend.m_openedChannels.size() == opened1 + 1U);
    TEST_CHECK(backend.m_openedChannels.back().remoteAddr == addr2);

    // Simulate writable failure on addr2 with handle set -> disconnects half-open handle and settles both pair2 &
    // conn2!
    const int att2 = backend.m_openedChannels.back().fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x00A1U,
            .peerAddressType = AddressType::Random,
            .address = addr2,
        }
    );
    backend.m_channelConnectErrors[att2] = "mock connect failed";
    TEST_CHECK(backend.processWriteEvents(att2).has_value());
    TEST_CHECK(pair2Res.has_value() && !pair2Res->has_value());
    TEST_CHECK(conn2Res.has_value() && !conn2Res->has_value());
    TEST_CHECK(!backend.m_disconnectedHandles.empty() && backend.m_disconnectedHandles.back() == 0x00A1U);

    // Now addrBonded launched via writeReadyConnects when addr2 failed; simulate Security Request (0x0B) on SMP
    // channel!
    TEST_CHECK(backend.m_openedChannels.size() >= 3U);
    TEST_CHECK(backend.m_openedChannels.back().remoteAddr == addrBonded);
    const int attBonded = backend.m_openedChannels.back().fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x00A2U,
            .peerAddressType = AddressType::Random,
            .address = addrBonded,
        }
    );
    TEST_CHECK(backend.processWriteEvents(attBonded).has_value());
    const int smpBonded = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(smpBonded).has_value());
    backend.m_sentCommands.clear();
    backend.m_inboundPackets[smpBonded].push_back({0x0BU, 0x01U});
    TEST_CHECK(backend.processEvents(smpBonded).has_value());
    // EvtLeConnectionComplete already sent buildLeEnableEncryptionCmd (triedSavedLtk = true), or disconnect cleanly:
    mgr.handleHciEvent("hci0", hci::EvtDisconnectionComplete{.status = 0U, .handle = 0x00A2U, .reason = 0x13U});

    // Coalesce pairDeviceAsync onto an active ATT+SMP connectDeviceAsync + test openL2capChannel failure
    std::optional<Result<void>> conn1Res;
    std::optional<Result<void>> pairCoalesceRes;
    mgr.connectDeviceAsync(path1, [&](Result<void> r) { conn1Res = r; });
    const int att1Coalesce = backend.m_openedChannels.back().fd;
    mgr.handleHciEvent(
        "hci0",
        hci::EvtLeConnectionComplete{
            .status = 0U,
            .handle = 0x00A3U,
            .peerAddressType = AddressType::Random,
            .address = addr1,
        }
    );
    TEST_CHECK(backend.processWriteEvents(att1Coalesce).has_value());
    const int smp1Coalesce = backend.m_openedChannels.back().fd;
    TEST_CHECK(backend.processWriteEvents(smp1Coalesce).has_value());
    mgr.pairDeviceAsync(path1, ":1.92", [&](Result<void> r) { pairCoalesceRes = r; });
    backend.closeChannelFd(att1Coalesce);
    TEST_CHECK(backend.processEvents(att1Coalesce).has_value());
    TEST_CHECK(conn1Res.has_value() && !conn1Res->has_value());
    TEST_CHECK(pairCoalesceRes.has_value() && !pairCoalesceRes->has_value());

    backend.m_failL2capChannel = true;
    std::optional<Result<void>> failChanRes;
    mgr.connectDeviceAsync(path2, [&](Result<void> r) { failChanRes = r; });
    TEST_CHECK(failChanRes.has_value() && !failChanRes->has_value());
    backend.m_failL2capChannel = false;

    // Exercise audio profile / codec / connectProfileAsync validation & error paths
    std::optional<Result<void>> profErr;
    mgr.connectProfileAsync(
        "/org/bluez/hci0/dev_FF_FF_FF_FF_FF_FF", "0000110b-0000-1000-8000-00805f9b34fb",
        [&](Result<void> r) { profErr = r; }
    );
    TEST_CHECK(profErr.has_value() && !profErr->has_value());
    TEST_CHECK(!mgr.setAudioProfile("/org/bluez/hci0/dev_FF_FF_FF_FF_FF_FF", "off").has_value());
    TEST_CHECK(!mgr.setAudioProfile(path2, "a2dp_sink").has_value());
    TEST_CHECK(!mgr.setAudioCodec(path2, "bogus", "high").has_value());
    TEST_CHECK(!mgr.setAudioCodec("/org/bluez/hci0/dev_FF_FF_FF_FF_FF_FF", "aac", "high").has_value());
    TEST_CHECK(!mgr.disconnectProfile("/org/bluez/hci0/dev_FF_FF_FF_FF_FF_FF", "0000110b-0000-1000-8000-00805f9b34fb")
                    .has_value());
    TEST_CHECK(!mgr.disconnectProfile(path2, "0000110b-0000-1000-8000-00805f9b34fb").has_value());

    // disconnectDevice and cancelPairing both abort an in-flight paired connectDeviceAsync cleanly.
    std::optional<Result<void>> cancelViaDisconnectRes;
    mgr.connectDeviceAsync(path2, [&](Result<void> r) { cancelViaDisconnectRes = r; });
    TEST_CHECK(mgr.disconnectDevice(path2).has_value());
    TEST_CHECK(cancelViaDisconnectRes.has_value() && !cancelViaDisconnectRes->has_value());
    TEST_CHECK(cancelViaDisconnectRes->error().code == BluezError::AuthenticationCanceled);

    std::optional<Result<void>> cancelViaMethodRes;
    mgr.connectDeviceAsync(path2, [&](Result<void> r) { cancelViaMethodRes = r; });
    TEST_CHECK(mgr.cancelPairing(path2).has_value());
    TEST_CHECK(cancelViaMethodRes.has_value() && !cancelViaMethodRes->has_value());
    TEST_CHECK(cancelViaMethodRes->error().code == BluezError::AuthenticationCanceled);
  }

} // namespace

int main(int argc, char** argv) {
#if defined(__FreeBSD__) && defined(BSDBLUEZD_HAVE_FREEBSD_BT)
  if (argc > 1 && std::string_view(argv[1]) == "-f") {
    std::string statePath;
    bool isHfp = false;
    for (int i = 1; i < argc; ++i) {
      if (std::string_view(argv[i]) == "-s" && i + 1 < argc) {
        statePath = argv[i + 1];
      } else if (std::string_view(argv[i]) == "-b") {
        isHfp = true;
      }
    }
    if (!statePath.empty()) {
      const int fd = ::open(statePath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd >= 0) {
        const std::string_view body = "codec=sbc\nsample_rate=44100\nchannels=2\n";
        (void)::write(fd, body.data(), body.size());
        (void)::close(fd);
      }
    }
    sigset_t usrSet;
    sigemptyset(&usrSet);
    sigaddset(&usrSet, SIGUSR1);
    sigaddset(&usrSet, SIGUSR2);
    (void)::sigprocmask(SIG_BLOCK, &usrSet, nullptr);
    if (const char* pidDir = std::getenv("BSDBLUEZD_TEST_PID_DIR"); pidDir != nullptr && pidDir[0] != '\0') {
      const std::string pidFile = std::string(pidDir) + (isHfp ? "/hfp.pid" : "/a2dp.pid");
      const int pfd = ::open(pidFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (pfd >= 0) {
        const std::string line = std::to_string(static_cast<long>(::getpid())) + "\n";
        (void)::write(pfd, line.data(), line.size());
        (void)::close(pfd);
      }
    }
    int ctrlFd = -1;
    bool legacyMode = false;
    if (const char* pidDir = std::getenv("BSDBLUEZD_TEST_PID_DIR"); pidDir != nullptr && pidDir[0] != '\0') {
      const std::string legacyFlag = std::string(pidDir) + "/legacy";
      legacyMode = (::access(legacyFlag.c_str(), F_OK) == 0);
    }
    if (!isHfp && !legacyMode) {
      if (const char* cenv = std::getenv("BTA2DPD_CTRL_FD"); cenv != nullptr && cenv[0] != '\0') {
        ctrlFd = std::atoi(cenv);
      }
      if (ctrlFd >= 0) {
        const std::string_view ready = "READY\n";
        (void)::write(ctrlFd, ready.data(), ready.size());
      }
    }
    if (ctrlFd >= 0) {
      std::string buf;
      for (;;) {
        std::array<char, 256> tmp{};
        const ssize_t n = ::read(ctrlFd, tmp.data(), tmp.size());
        if (n <= 0) {
          if (n < 0 && errno == EINTR) {
            continue;
          }
          break;
        }
        buf.append(tmp.data(), static_cast<std::size_t>(n));
        while (true) {
          const auto nl = buf.find('\n');
          if (nl == std::string::npos) {
            break;
          }
          std::string line = buf.substr(0, nl);
          buf.erase(0, nl + 1U);
          if (const char* pidDir = std::getenv("BSDBLUEZD_TEST_PID_DIR"); pidDir != nullptr && pidDir[0] != '\0') {
            const std::string ctrlFile = std::string(pidDir) + "/a2dp.ctrl";
            const int cfd = ::open(ctrlFile.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (cfd >= 0) {
              const std::string rec = line + "\n";
              (void)::write(cfd, rec.data(), rec.size());
              (void)::close(cfd);
            }
          }
          std::string reply = "OK\n";
          if (line.starts_with("CODEC ")) {
            std::istringstream iss(line.substr(6U));
            std::string c, q, r;
            if (iss >> c >> q >> r) {
              if (!statePath.empty()) {
                const int sfd = ::open(statePath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (sfd >= 0) {
                  const std::string body = "codec=" + c + "\nsample_rate=" + r + "\nchannels=2\n";
                  (void)::write(sfd, body.data(), body.size());
                  (void)::close(sfd);
                }
              }
              reply = "OK codec=" + c + " rate=" + r + " ch=2\n";
            } else {
              reply = "ERR invalid\n";
            }
          }
          (void)::write(ctrlFd, reply.data(), reply.size());
        }
      }
    }
    for (;;) {
      int sig = 0;
      if (::sigwait(&usrSet, &sig) == 0) {
        if (const char* pidDir = std::getenv("BSDBLUEZD_TEST_PID_DIR"); pidDir != nullptr && pidDir[0] != '\0') {
          const std::string sigFile = std::string(pidDir) + "/hfp.sig";
          const int sfd = ::open(sigFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
          if (sfd >= 0) {
            const std::string line = std::to_string(sig) + "\n";
            (void)::write(sfd, line.data(), line.size());
            (void)::close(sfd);
          }
        }
      }
    }
  }
  std::string selfExe = (argc > 0 && argv[0] != nullptr) ? std::string(argv[0]) : std::string{};
  {
    std::array<int, 4> mib{CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    std::array<char, 1024> pathBuf{};
    std::size_t pathLen = pathBuf.size();
    if (::sysctl(mib.data(), 4U, pathBuf.data(), &pathLen, nullptr, 0) == 0 && pathLen > 1U) {
      selfExe.assign(pathBuf.data(), pathLen - 1U);
    }
  }
#else
  (void)argc;
  (void)argv;
  const std::string selfExe;
#endif
  using namespace bsdbluezd;
  testNetgraphBackend();
  testBackendSdpListener();
  testScoNetgraphHookSpec();
  testAudioProfileAndCodecSwitching();
  testMultiDeviceExclusiveAudio();
  testAudioArgsStateParsingAndReconciliation(selfExe);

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
  const auto adapter0 = mgr.getAdapter("/org/bluez/hci0");
  TEST_CHECK(adapter0.has_value());
  TEST_CHECK(adapter0->alias == "SavedAlias");
  TEST_CHECK(std::ranges::find(adapter0->uuids, "0000110a-0000-1000-8000-00805f9b34fb") != adapter0->uuids.end());
  TEST_CHECK(std::ranges::find(adapter0->uuids, "0000111f-0000-1000-8000-00805f9b34fb") != adapter0->uuids.end());
  TEST_CHECK(std::ranges::find(adapter0->uuids, "00001112-0000-1000-8000-00805f9b34fb") != adapter0->uuids.end());
  TEST_CHECK(std::ranges::find(adapter0->uuids, "00001200-0000-1000-8000-00805f9b34fb") != adapter0->uuids.end());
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
  testManagerNonDefaultAgentRouting();
  testManagerConnectCancelsDiscovery();
  testManagerConnectionReliability();
  testManagerDeadlinesAndErrorFallbacks();
  testManagerTeardownDispatchesEventsBeforeStopAudio();
  testNetgraphBackendHidChannels();
  testHidAndBleWorkflows();
  testHidAndBleCoverageExtras();
  testBleSessionTimeoutCancelAndSecurityReq();
  testBleConnectSerializationAndPostPairRetry();
  testBleQueueEdgeCases();
  return 0;
}

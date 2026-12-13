/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/ble_protocol.hpp"
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hcsecd_keys.hpp"
#include "bsdbluezd/hid_report.hpp"
#include "bsdbluezd/types.hpp"
#include "tests/test_check.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

  using namespace bsdbluezd;

  void testBdAddrAndUuids() {
    const auto addr = BdAddr::parse("6c:12:70:1e:f8:90");
    const auto addr2 = BdAddr::parse("6C-12-70-1E-F8-91");
    TEST_CHECK(addr.has_value());
    TEST_CHECK(addr2.has_value());
    TEST_CHECK(*addr < *addr2);
    TEST_CHECK(!addr->isZero());
    TEST_CHECK(addr->toString() == "6C:12:70:1E:F8:90");
    TEST_CHECK(addr->toPathComponent() == "dev_6C_12_70_1E_F8_90");
    const auto le = addr->toLittleEndian();
    TEST_CHECK(le[0] == 0x90U && le[5] == 0x6CU);
    TEST_CHECK(BdAddr::fromLittleEndian(le) == *addr);
    TEST_CHECK(!BdAddr::parse("").has_value());
    TEST_CHECK(!BdAddr::parse("invalid").has_value());
    TEST_CHECK(!BdAddr::parse("6c:12:70-1e:f8:90").has_value());
    TEST_CHECK(!BdAddr::parse("zz:12:70:1e:f8:90").has_value());
    TEST_CHECK(!BdAddr::parse("6c:1z:70:1e:f8:90").has_value());
    TEST_CHECK(BdAddr{}.isZero());

    TEST_CHECK(normalizeUuid("111e") == "0000111e-0000-1000-8000-00805f9b34fb");
    TEST_CHECK(normalizeUuid("0000110B") == "0000110b-0000-1000-8000-00805f9b34fb");
    TEST_CHECK(normalizeUuid("0000111E-0000-1000-8000-00805F9B34FB") == "0000111e-0000-1000-8000-00805f9b34fb");
    TEST_CHECK(!normalizeUuid("xyz").has_value());
    TEST_CHECK(!normalizeUuid("111z").has_value());
    TEST_CHECK(!normalizeUuid("1111222z").has_value());
    TEST_CHECK(!normalizeUuid("0000111e_0000-1000-8000-00805f9b34fb").has_value());
    TEST_CHECK(!normalizeUuid("0000111e-0000-1000-8000-00805f9b34fz").has_value());
    TEST_CHECK(!normalizeUuid("12345").has_value());
  }

  void testUtf8PathsAndEnums() {
    const auto addr = *BdAddr::parse("6c:12:70:1e:f8:90");
    TEST_CHECK(isValidUtf8Text("Vasyl \xC3\xA9 \xE2\x80\x94 \xF0\x9F\x8E\xA7", 64U));
    TEST_CHECK(!isValidUtf8Text("bad\nline", 64U));
    TEST_CHECK(!isValidUtf8Text(std::string(1U, '\x7F'), 64U));
    TEST_CHECK(!isValidUtf8Text("\xC0\xAF", 64U));
    TEST_CHECK(!isValidUtf8Text("\xC2\x41", 64U));
    TEST_CHECK(!isValidUtf8Text("\xC2", 64U));
    TEST_CHECK(!isValidUtf8Text("\xED\xA0\x80", 64U));
    TEST_CHECK(!isValidUtf8Text("\xE0\x80\xAF", 64U));
    TEST_CHECK(!isValidUtf8Text("\xF4\x90\x80\x80", 64U));
    TEST_CHECK(!isValidUtf8Text("\xF0\x80\x80\xAF", 64U));
    TEST_CHECK(!isValidUtf8Text("\xFF\xFE", 64U));
    TEST_CHECK(!isValidUtf8Text("overlong", 4U));
    TEST_CHECK(isValidObjectPath("/"));
    TEST_CHECK(isValidObjectPath("/org/bluez/hci0/dev_6C_12_70_1E_F8_90"));
    TEST_CHECK(!isValidObjectPath(""));
    TEST_CHECK(!isValidObjectPath("no_leading_slash"));
    TEST_CHECK(!isValidObjectPath("/org/bluez/"));
    TEST_CHECK(!isValidObjectPath("/org//bluez"));
    TEST_CHECK(!isValidObjectPath("/org/bad-dash"));

    for (int i = 0; i <= static_cast<int>(BluezError::NotAuthorized) + 1; ++i) {
      TEST_CHECK(bluezErrorName(static_cast<BluezError>(i)) != nullptr);
    }
    TEST_CHECK(std::string_view(authModeToString(AuthMode::Polkit)) == "polkit");
    TEST_CHECK(std::string_view(authModeToString(AuthMode::Wheel)) == "wheel");
    TEST_CHECK(std::string_view(authModeToString(AuthMode::Root)) == "root");
    TEST_CHECK(std::string_view(authModeToString(AuthMode::None)) == "none");
    TEST_CHECK(parseAuthMode("polkit") == AuthMode::Polkit);
    TEST_CHECK(parseAuthMode("wheel") == AuthMode::Wheel);
    TEST_CHECK(parseAuthMode("root") == AuthMode::Root);
    TEST_CHECK(parseAuthMode("none") == AuthMode::None);
    TEST_CHECK(!parseAuthMode("bogus").has_value());

    TEST_CHECK(std::string_view(powerStateToString(PowerState::On)) == "on");
    TEST_CHECK(std::string_view(powerStateToString(PowerState::Off)) == "off");
    TEST_CHECK(std::string_view(powerStateToString(PowerState::OffBlocked)) == "off-blocked");
    TEST_CHECK(std::string_view(powerStateToString(PowerState::OnEnabling)) == "on-enabling");
    TEST_CHECK(std::string_view(powerStateToString(PowerState::OffDisabling)) == "off-disabling");

    TEST_CHECK(parseAgentCapability("DisplayOnly") == AgentCapability::DisplayOnly);
    TEST_CHECK(parseAgentCapability("DisplayYesNo") == AgentCapability::DisplayYesNo);
    TEST_CHECK(parseAgentCapability("KeyboardOnly") == AgentCapability::KeyboardOnly);
    TEST_CHECK(parseAgentCapability("NoInputNoOutput") == AgentCapability::NoInputNoOutput);
    TEST_CHECK(parseAgentCapability("KeyboardDisplay") == AgentCapability::KeyboardDisplay);
    TEST_CHECK(parseAgentCapability("") == AgentCapability::Default);
    TEST_CHECK(!parseAgentCapability("BadCap").has_value());

    TEST_CHECK(std::string_view(addressTypeToString(AddressType::Public)) == "public");
    TEST_CHECK(std::string_view(addressTypeToString(AddressType::Random)) == "random");
    TEST_CHECK(adapterObjectPath(0U) == "/org/bluez/hci0");
    TEST_CHECK(deviceObjectPath("/org/bluez/hci0", addr) == "/org/bluez/hci0/dev_6C_12_70_1E_F8_90");

    TEST_CHECK(PropertyValue::fromBool(true).boolVal);
    TEST_CHECK(PropertyValue::fromUint8(42U).u8Val == 42U);
    TEST_CHECK(PropertyValue::fromInt16(-50).i16Val == -50);
    TEST_CHECK(PropertyValue::fromUint16(99U).u16Val == 99U);
    TEST_CHECK(PropertyValue::fromUint32(1234U).u32Val == 1234U);
    TEST_CHECK(PropertyValue::fromString("ok").strVal == "ok");
    TEST_CHECK(PropertyValue::fromObjectPath("/org/bluez").strVal == "/org/bluez");
    TEST_CHECK(PropertyValue::fromStringArray({"a"}).strArrayVal.size() == 1U);
  }

  void testHciBuildersAndEir() {
    const auto addr = *BdAddr::parse("6c:12:70:1e:f8:90");
    const std::array<std::uint8_t, 16> linkKey{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    TEST_CHECK(hci::buildInquiryCmd(8U, 0U).size() == 9U);
    TEST_CHECK(hci::buildSimpleCmd(hci::kOpInquiryCancel).size() == 4U);
    TEST_CHECK(hci::buildWriteScanEnableCmd(0x03U).back() == 0x03U);
    const auto pageTimeoutCmd = hci::buildWritePageTimeoutCmd(0x4000U);
    TEST_CHECK(pageTimeoutCmd == (std::vector<std::uint8_t>{0x01U, 0x18U, 0x0CU, 0x02U, 0x00U, 0x40U}));
    TEST_CHECK(
        hci::buildWritePageTimeoutCmd(0x2010U) == (std::vector<std::uint8_t>{0x01U, 0x18U, 0x0CU, 0x02U, 0x10U, 0x20U})
    );
    TEST_CHECK(hci::buildWriteLocalNameCmd("flowx13").size() == 252U);
    TEST_CHECK(hci::buildWriteUint8Cmd(hci::kOpWriteInquiryMode, 0x02U).size() == 5U);
    TEST_CHECK(hci::buildWriteClassOfDeviceCmd(0x0C010CU).size() == 7U);
    TEST_CHECK(hci::buildRemoteNameRequestCmd(addr, 0x01U).size() == 14U);
    TEST_CHECK(hci::buildCreateConnectionCmd(addr, 0x01U).size() == 17U);
    TEST_CHECK(hci::buildDisconnectCmd(0x000CU).size() == 7U);
    TEST_CHECK(hci::buildAuthenticationRequestedCmd(0x000CU).size() == 6U);
    TEST_CHECK(hci::buildSetConnectionEncryptionCmd(0x000CU, true).size() == 7U);
    TEST_CHECK(hci::buildReadRssiCmd(0x000CU).size() == 6U);
    TEST_CHECK(hci::buildIoCapReplyCmd(addr, 0x04U, 0x05U).size() == 13U);
    TEST_CHECK(hci::buildBdAddrOnlyCmd(hci::kOpUserConfirmationReply, addr).size() == 10U);
    TEST_CHECK(hci::buildUserPasskeyReplyCmd(addr, 654321U).size() == 14U);
    TEST_CHECK(hci::buildPinCodeReplyCmd(addr, "12345678901234567890").size() == 27U);
    TEST_CHECK(hci::buildLinkKeyReplyCmd(addr, linkKey).size() == 26U);

    const std::vector<std::uint8_t> validEir = {
        0x05, 0x03, 0x1E, 0x11, 0x0B, 0x11, 0x05, 0x05, 0x1E, 0x11, 0x00, 0x00, 17,   0x07, 0xFB, 0x34,
        0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0x0A, 0x11, 0x00, 0x00, 0x02, 0x0A,
        0xFC, 0x03, 0x19, 0xC1, 0x03, 0x08, 0x09, 'A',  'i',  'r',  'P',  'o',  'd',  's',  0x00,
    };
    const auto eir = hci::parseEirData(validEir);
    TEST_CHECK(eir.localName == "AirPods");
    TEST_CHECK(eir.txPower == -4);
    TEST_CHECK(eir.appearance == 0x03C1U);
    TEST_CHECK(eir.serviceUuids.size() == 3U);

    const std::vector<std::uint8_t> shortEir = {
        0x05, 0x08, 'M', 0x01, 'y', 'D', 0x04, 0xFF, 0x4C, 0x00, 0x01, 0x10, 0x09, 't', 'r', 'u', 'n',
    };
    TEST_CHECK(hci::parseEirData(shortEir).localName == "M?yD");
  }

  void testHciEventDecoders() {
    const auto addr = *BdAddr::parse("6c:12:70:1e:f8:90");
    const auto le = addr.toLittleEndian();
    const std::array<std::uint8_t, 16> linkKey{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 2>{0x02, 0x01}).has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{hci::kHciPacketEvent, 0x01, 10, 0, 0}).has_value());
    TEST_CHECK(
        hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtInquiryComplete, 1, 0})
            .has_value()
    );
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 3>{hci::kHciPacketEvent, hci::kEvtInquiryComplete, 0}).has_value()
    );

    {
      std::vector<std::uint8_t> p{hci::kHciPacketEvent, hci::kEvtInquiryResult, 15, 1};
      p.insert(p.end(), le.begin(), le.end());
      p.insert(p.end(), {1, 0, 0, 0x18, 0x04, 0x24, 0x10, 0x00});
      TEST_CHECK(std::holds_alternative<hci::EvtInquiryResult>(*hci::decodeHciEvent(p)));
      TEST_CHECK(
          !hci::decodeHciEvent(std::array<std::uint8_t, 3>{hci::kHciPacketEvent, hci::kEvtInquiryResult, 0}).has_value()
      );
      TEST_CHECK(
          !hci::decodeHciEvent(std::array<std::uint8_t, 5>{hci::kHciPacketEvent, hci::kEvtInquiryResult, 2, 1, 0})
               .has_value()
      );
    }
    {
      std::vector<std::uint8_t> p{hci::kHciPacketEvent, hci::kEvtInquiryResultWithRssi, 15, 1};
      p.insert(p.end(), le.begin(), le.end());
      p.insert(p.end(), {1, 0, 0x18, 0x04, 0x24, 0x10, 0x00, static_cast<std::uint8_t>(-48)});
      TEST_CHECK(std::get<hci::EvtInquiryResult>(*hci::decodeHciEvent(p)).entries[0].rssi == -48);
      TEST_CHECK(
          !hci::decodeHciEvent(std::array<std::uint8_t, 3>{hci::kHciPacketEvent, hci::kEvtInquiryResultWithRssi, 0})
               .has_value()
      );
      TEST_CHECK(!hci::decodeHciEvent(
                      std::array<std::uint8_t, 5>{hci::kHciPacketEvent, hci::kEvtInquiryResultWithRssi, 2, 1, 0}
      )
                      .has_value());
    }
    {
      const std::vector<std::uint8_t> eir{0x05, 0x09, 'T', 'e', 's', 't', 0x00};
      std::vector<std::uint8_t> p{
          hci::kHciPacketEvent, hci::kEvtExtendedInquiryResult, static_cast<std::uint8_t>(15U + eir.size()), 0x01
      };
      p.insert(p.end(), le.begin(), le.end());
      p.insert(p.end(), {0x01, 0x00, 0x14, 0x04, 0x24, 0x00, 0x00, static_cast<std::uint8_t>(-45)});
      p.insert(p.end(), eir.begin(), eir.end());
      TEST_CHECK(hci::decodeHciEvent(p).has_value());
      TEST_CHECK(
          !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtExtendedInquiryResult, 1, 0})
               .has_value()
      );
    }

    std::vector<std::uint8_t> connEvt{hci::kHciPacketEvent, hci::kEvtConnectionComplete, 11, 0x00, 0x0C, 0x00};
    connEvt.insert(connEvt.end(), le.begin(), le.end());
    connEvt.insert(connEvt.end(), {0x01, 0x01});
    TEST_CHECK(std::get<hci::EvtConnectionComplete>(*hci::decodeHciEvent(connEvt)).handle == 0x000CU);
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtConnectionComplete, 1, 0})
             .has_value()
    );
    TEST_CHECK(
        hci::decodeHciEvent(
            std::array<std::uint8_t, 7>{hci::kHciPacketEvent, hci::kEvtDisconnectionComplete, 4, 0, 0x0C, 0, 0x16}
        )
            .has_value()
    );
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtDisconnectionComplete, 1, 0})
             .has_value()
    );
    TEST_CHECK(
        hci::decodeHciEvent(
            std::array<std::uint8_t, 6>{hci::kHciPacketEvent, hci::kEvtAuthenticationComplete, 3, 0, 0x0C, 0}
        )
            .has_value()
    );
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtAuthenticationComplete, 1, 0})
             .has_value()
    );

    std::vector<std::uint8_t> rn{hci::kHciPacketEvent, hci::kEvtRemoteNameRequestComplete, 12, 0};
    rn.insert(rn.end(), le.begin(), le.end());
    rn.insert(rn.end(), {'B', 'o', 's', 'e', 0});
    TEST_CHECK(std::get<hci::EvtRemoteNameComplete>(*hci::decodeHciEvent(rn)).name == "Bose");
    TEST_CHECK(!hci::decodeHciEvent(
                    std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtRemoteNameRequestComplete, 1, 0}
    )
                    .has_value());
    TEST_CHECK(
        hci::decodeHciEvent(
            std::array<std::uint8_t, 7>{hci::kHciPacketEvent, hci::kEvtEncryptionChange, 4, 0, 0x0C, 0, 1}
        )
            .has_value()
    );
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtEncryptionChange, 1, 0})
                    .has_value());
    TEST_CHECK(
        hci::decodeHciEvent(
            std::array<std::uint8_t, 7>{hci::kHciPacketEvent, hci::kEvtCommandComplete, 4, 1, 0x1A, 0x0C, 0}
        )
            .has_value()
    );
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtCommandComplete, 1, 0})
                    .has_value());
    TEST_CHECK(
        hci::decodeHciEvent(
            std::array<std::uint8_t, 7>{hci::kHciPacketEvent, hci::kEvtCommandStatus, 4, 0, 1, 0x05, 0x04}
        )
            .has_value()
    );
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtCommandStatus, 1, 0})
                    .has_value());

    for (const std::uint8_t ev :
         {hci::kEvtPinCodeRequest, hci::kEvtLinkKeyRequest, hci::kEvtIoCapabilityRequest,
          hci::kEvtUserPasskeyRequest}) {
      std::vector<std::uint8_t> p{hci::kHciPacketEvent, ev, 6};
      p.insert(p.end(), le.begin(), le.end());
      TEST_CHECK(hci::decodeHciEvent(p).has_value());
      TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, ev, 1, 0}).has_value());
    }

    std::vector<std::uint8_t> linkEvt{hci::kHciPacketEvent, hci::kEvtLinkKeyNotification, 23};
    linkEvt.insert(linkEvt.end(), le.begin(), le.end());
    linkEvt.insert(linkEvt.end(), linkKey.begin(), linkKey.end());
    linkEvt.push_back(0x04);
    TEST_CHECK(std::get<hci::EvtLinkKeyNotification>(*hci::decodeHciEvent(linkEvt)).linkKey == linkKey);
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtLinkKeyNotification, 1, 0})
             .has_value()
    );

    std::vector<std::uint8_t> ioResp{hci::kHciPacketEvent, hci::kEvtIoCapabilityResponse, 9};
    ioResp.insert(ioResp.end(), le.begin(), le.end());
    ioResp.insert(ioResp.end(), {0x04, 0x00, 0x05});
    TEST_CHECK(hci::decodeHciEvent(ioResp).has_value());
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtIoCapabilityResponse, 1, 0})
             .has_value()
    );

    for (const std::uint8_t ev : {hci::kEvtUserConfirmationRequest, hci::kEvtUserPasskeyNotification}) {
      std::vector<std::uint8_t> p{hci::kHciPacketEvent, ev, 10};
      p.insert(p.end(), le.begin(), le.end());
      p.insert(p.end(), {0x39, 0x30, 0x00, 0x00});
      TEST_CHECK(hci::decodeHciEvent(p).has_value());
      TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, ev, 1, 0}).has_value());
    }

    std::vector<std::uint8_t> spComp{hci::kHciPacketEvent, hci::kEvtSimplePairingComplete, 7, 0};
    spComp.insert(spComp.end(), le.begin(), le.end());
    TEST_CHECK(hci::decodeHciEvent(spComp).has_value());
    TEST_CHECK(
        !hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, hci::kEvtSimplePairingComplete, 1, 0})
             .has_value()
    );
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 4>{hci::kHciPacketEvent, 0xFE, 1, 0}).has_value());
  }

  void testCodIoCapStatusAndHcsecd() {
    const auto addr = *BdAddr::parse("6c:12:70:1e:f8:90");
    TEST_CHECK(hci::iconForClassOfDevice(0x200404U) == "audio-headset");
    TEST_CHECK(hci::iconForClassOfDevice(0x200418U) == "audio-headphones");
    TEST_CHECK(hci::iconForClassOfDevice(0x200414U) == "audio-card");
    TEST_CHECK(hci::iconForClassOfDevice(0x200428U) == "video-display");
    TEST_CHECK(hci::iconForClassOfDevice(0x20043CU) == "audio-headphones");
    TEST_CHECK(hci::iconForClassOfDevice(0x002580U) == "input-mouse");
    TEST_CHECK(hci::iconForClassOfDevice(0x002540U) == "input-keyboard");
    TEST_CHECK(hci::iconForClassOfDevice(0x002504U) == "input-gaming");
    TEST_CHECK(hci::iconForClassOfDevice(0x002500U).empty());
    TEST_CHECK(hci::iconForClassOfDevice(0x000800U) == "input-gaming");
    TEST_CHECK(hci::iconForClassOfDevice(0x00010CU) == "computer");
    TEST_CHECK(hci::iconForClassOfDevice(0x00020CU) == "phone");
    TEST_CHECK(hci::iconForClassOfDevice(0x00FF00U).empty());

    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::Default) == 0x01U);
    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::DisplayOnly) == 0x00U);
    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::DisplayYesNo) == 0x01U);
    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::KeyboardOnly) == 0x02U);
    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::NoInputNoOutput) == 0x03U);
    TEST_CHECK(hci::capabilityToIoCap(AgentCapability::KeyboardDisplay) == 0x01U);

    TEST_CHECK(hci::mapHciStatusToBluezError(0x04U) == BluezError::ConnectionAttemptFailed);
    TEST_CHECK(hci::mapHciStatusToBluezError(0x05U) == BluezError::AuthenticationFailed);
    TEST_CHECK(hci::mapHciStatusToBluezError(0x0BU) == BluezError::AlreadyConnected);
    TEST_CHECK(hci::mapHciStatusToBluezError(0x0CU) == BluezError::NotReady);
    TEST_CHECK(hci::mapHciStatusToBluezError(0x13U) == BluezError::NotConnected);
    TEST_CHECK(hci::mapHciStatusToBluezError(0x22U) == BluezError::AuthenticationTimeout);
    TEST_CHECK(hci::mapHciStatusToBluezError(0xFFU) == BluezError::Failed);

    const auto keys = parseHcsecdKeysText(
        "# comment\n\ninvalid_short\nbdaddr invalid 0102030405060708090a0b0c0d0e0f10\n"
        "bdaddr 6c:12:70:1e:f8:90 0x0102030405060708090a0b0c0d0e0f10\n"
        "00:11:22:33:44:55 key badhex\n"
    );
    TEST_CHECK(keys.size() == 1U && keys[0].address == addr && keys[0].hasKey);
    TEST_CHECK(formatHcsecdKeysEntry(keys[0]).contains("6C:12:70:1E:F8:90"));
    TEST_CHECK(formatHcsecdKeysEntry(HcsecdKeyEntry{.address = addr, .hasKey = false}).contains("6C:12:70:1E:F8:90"));

    const auto confEntries = parseHcsecdConfigText(
        "# top comment\norphan_line;\ndevice {\n  bdaddr 6c:12:70:1e:f8:90;\n"
        "  name \"AirPods Pro\";\n  badlinewithoutspace;\n"
        "  key 0102030405060708090a0b0c0d0e0f10;\n  pin \"0000\";\n}\n"
        "device {\n  bdaddr 00:00:00:00:00:00;\n  key nokey;\n  pin nopin;\n}\n"
    );
    TEST_CHECK(confEntries.size() == 1U && confEntries[0].name == "AirPods Pro" && confEntries[0].hasKey);
    TEST_CHECK(confEntries[0].hasPin && confEntries[0].pin == "0000");
  }

  void testBleHciBuildersAndEvents() {
    const auto wrLe = hci::buildWriteLeHostSupportCmd(true, false);
    TEST_CHECK(wrLe.size() == 6U && wrLe[1] == 0x6DU && wrLe[2] == 0x0CU && wrLe[4] == 1U && wrLe[5] == 0U);
    const auto evMask = hci::buildLeSetEventMaskCmd();
    TEST_CHECK(evMask.size() == 12U && evMask[4] == 0x1FU && evMask[5] == 0U);
    const auto scParam = hci::buildLeSetScanParametersCmd(true, 0x0060U, 0x0030U);
    TEST_CHECK(scParam.size() == 11U && scParam[4] == 1U && scParam[5] == 0x60U && scParam[7] == 0x30U);
    const auto scEn = hci::buildLeSetScanEnableCmd(true, false);
    TEST_CHECK(scEn.size() == 6U && scEn[4] == 1U && scEn[5] == 0U);

    const std::array<std::uint8_t, 16> ltk = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto encCmd = hci::buildLeEnableEncryptionCmd(0x0040U, 0x1122334455667788ULL, 0xABCDU, ltk);
    TEST_CHECK(encCmd.size() == 32U && encCmd[4] == 0x40U && encCmd[14] == 0xCDU && encCmd[15] == 0xABU);
    const auto ltkRep = hci::buildLeLtkReplyCmd(0x0040U, ltk);
    TEST_CHECK(ltkRep.size() == 22U && ltkRep[6] == 1U && ltkRep[21] == 16U);
    const auto ltkNeg = hci::buildLeLtkNegReplyCmd(0x0040U);
    TEST_CHECK(ltkNeg.size() == 6U && ltkNeg[4] == 0x40U);

    // EIR Flags, 16-bit Service Data (0x1812), Appearance (Mouse 0x03C2), Manufacturer Data (0x004C)
    const std::vector<std::uint8_t> rawAd = {
        2,    0x01, 0x06, 5,    0x16, 0x12, 0x18, 0xAA, 0xBB, 3,   0x19, 0xC2, 0x03, 5,
        0xFF, 0x4C, 0x00, 0x10, 0x05, 7,    0x09, 'M',  'X',  ' ', 'M',  's',  'e',
    };
    const auto eir = hci::parseEirData(rawAd);
    TEST_CHECK(eir.flags.has_value() && *eir.flags == 0x06U);
    TEST_CHECK(eir.appearance.has_value() && *eir.appearance == 0x03C2U);
    TEST_CHECK(eir.manufacturerId.has_value() && *eir.manufacturerId == 0x004CU);
    TEST_CHECK(eir.manufacturerData == (std::vector<std::uint8_t>{0x10U, 0x05U}));
    TEST_CHECK(eir.serviceUuids.size() == 1U && eir.serviceUuids[0] == "00001812-0000-1000-8000-00805f9b34fb");

    TEST_CHECK(hci::iconForAppearance(0x03C1U) == "input-keyboard");
    TEST_CHECK(hci::iconForAppearance(0x03C2U) == "input-mouse");
    TEST_CHECK(hci::iconForAppearance(0x03C4U) == "input-gaming");
    TEST_CHECK(hci::iconForAppearance(0x03C9U) == "input-tablet");
    const std::vector<std::string> hidUuidList = {"00001812-0000-1000-8000-00805f9b34fb"};
    TEST_CHECK(hci::inferDeviceIcon(0U, 0U, hidUuidList, "Logitech MX Mouse") == "input-mouse");
    TEST_CHECK(hci::inferDeviceIcon(0U, 0U, hidUuidList, "Keychron K3") == "input-keyboard");
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::DisplayOnly) == 0x00U);
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::KeyboardDisplay) == 0x04U);

    // LE Connection Complete (0x01)
    const std::vector<std::uint8_t> leConnPkt = {
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        19,
        hci::kLeSubEvtConnectionComplete,
        0x00,
        0x41,
        0x00,
        0x00,
        0x01, // status=0, handle=0x41, central, Random
        0x5D,
        0x80,
        0x64,
        0xCD,
        0x5E,
        0xFB,
        0x06,
        0x00,
        0x00,
        0x00,
        0x2A,
        0x00,
        0x00,
    };
    const auto evConn = hci::decodeHciEvent(leConnPkt);
    TEST_CHECK(evConn.has_value());
    const auto* leCc = std::get_if<hci::EvtLeConnectionComplete>(&*evConn);
    TEST_CHECK(leCc != nullptr && leCc->handle == 0x0041U && leCc->peerAddressType == AddressType::Random);
    TEST_CHECK(leCc->address.toString() == "FB:5E:CD:64:80:5D");

    // LE Advertising Report (0x02) + RSSI
    const std::vector<std::uint8_t> leAdvPkt = {
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        15,
        hci::kLeSubEvtAdvertisingReport,
        1,
        0x00,
        0x01,
        0x11,
        0x22,
        0x33,
        0x44,
        0x55,
        0x66,
        3,
        2,
        0x01,
        0x06,
        static_cast<std::uint8_t>(-58),
    };
    const auto evAdv = hci::decodeHciEvent(leAdvPkt);
    TEST_CHECK(evAdv.has_value());
    const auto* leAdv = std::get_if<hci::EvtLeAdvertisingReport>(&*evAdv);
    TEST_CHECK(leAdv != nullptr && leAdv->reports.size() == 1U);
    TEST_CHECK(leAdv->reports[0].address.toString() == "66:55:44:33:22:11");
    TEST_CHECK(leAdv->reports[0].rssi.has_value() && *leAdv->reports[0].rssi == -58);

    // LE Extended Advertising Report (0x0D)
    const std::vector<std::uint8_t> extAdvPkt = {
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        29,
        hci::kLeSubEvtExtendedAdvertisingReport,
        1,
        0x13,
        0x00,
        0x01,
        0x01,
        0x02,
        0x03,
        0x04,
        0x05,
        0x06,
        0x01,
        0x00,
        0xFF,
        0x7F,
        static_cast<std::uint8_t>(-60),
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        3,
        2,
        0x01,
        0x06,
    };
    const auto evExt = hci::decodeHciEvent(extAdvPkt);
    TEST_CHECK(evExt.has_value());
    const auto* leExt = std::get_if<hci::EvtLeAdvertisingReport>(&*evExt);
    TEST_CHECK(leExt != nullptr && leExt->reports.size() == 1U && leExt->reports[0].eventType == 0x00U);
    TEST_CHECK(leExt->reports[0].rssi.has_value() && *leExt->reports[0].rssi == -60);

    // LE LTK Request (0x05)
    const std::vector<std::uint8_t> ltkReqPkt = {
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
    };
    const auto evLtk = hci::decodeHciEvent(ltkReqPkt);
    TEST_CHECK(evLtk.has_value());
    const auto* lr = std::get_if<hci::EvtLeLongTermKeyRequest>(&*evLtk);
    TEST_CHECK(
        lr != nullptr && lr->handle == 0x0041U && lr->randomNumber == 1ULL && lr->encryptedDiversifier == 0x1234U
    );
  }

  void testHidDescriptorAndSdp() {
    // Boot Mouse & Keyboard maps
    const auto bootMouse = hid::createBootMouseReportMap();
    TEST_CHECK(bootMouse.capabilities.hasPointer && !bootMouse.capabilities.hasKeyboard);
    hid::HidReportSession mouseSess(bootMouse);
    // Left button pressed, X = +10, Y = -5 (0xFB), Wheel = -1 (0xFF)
    const auto ev1 = mouseSess.decodeInputReport(std::array<std::uint8_t, 4>{0x01U, 10U, 0xFBU, 0xFFU}, false);
    TEST_CHECK(ev1.size() == 5U); // BTN_LEFT=1, REL_X=10, REL_Y=-5, REL_WHEEL=-1, SYN
    TEST_CHECK(ev1[0] == (hid::EvdevEvent{.type = hid::kEvKey, .code = hid::kBtnLeft, .value = 1}));
    TEST_CHECK(ev1[1] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelX, .value = 10}));
    TEST_CHECK(ev1[2] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelY, .value = -5}));
    TEST_CHECK(ev1[3] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelWheel, .value = -1}));
    const auto evRel = mouseSess.releaseAllPressedKeys();
    TEST_CHECK(evRel.size() == 2U && evRel[0].code == hid::kBtnLeft && evRel[0].value == 0);

    // Boot Keyboard + ErrorRollOver preservation
    const auto bootKbd = hid::createBootKeyboardReportMap();
    TEST_CHECK(bootKbd.capabilities.hasKeyboard);
    hid::HidReportSession kbdSess(bootKbd);
    // LeftShift (0x02) + 'a' (0x04)
    const auto kev1 = kbdSess.decodeInputReport(std::array<std::uint8_t, 8>{0x02U, 0U, 0x04U, 0, 0, 0, 0, 0}, false);
    TEST_CHECK(kev1.size() == 3U); // LeftShift=1, KEY_A=1, SYN
    // Phantom ErrorRollOver frame (0x01) must keep KEY_A pressed until released cleanly!
    const auto kevRoll =
        kbdSess.decodeInputReport(std::array<std::uint8_t, 8>{0x02U, 0U, 0x01U, 0x01U, 0, 0, 0, 0}, false);
    TEST_CHECK(kevRoll.empty());
    // Release both
    const auto kev2 = kbdSess.decodeInputReport(std::array<std::uint8_t, 8>{0, 0, 0, 0, 0, 0, 0, 0}, false);
    TEST_CHECK(kev2.size() == 3U && kev2[0].value == 0 && kev2[1].value == 0);

    // Composite descriptor with Report ID 1 (Mouse + AC Pan) and Report ID 2 (Consumer Mute + VolumeUp)
    const std::vector<std::uint8_t> comboDesc = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x02, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03, 0x05, 0x01,
        0x09, 0x30, 0x09, 0x31, 0x16, 0x00, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
        0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xC0,
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x02, 0x09, 0xE2, 0x09, 0xE9, 0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03, 0xC0,
    };
    const auto comboMap = hid::parseHidReportDescriptor(comboDesc);
    TEST_CHECK(comboMap.usesReportIds && comboMap.capabilities.hasPointer && comboMap.capabilities.hasConsumer);
    hid::HidReportSession comboSess(comboMap);
    // Report ID 1: X = -256 (0x00, 0xFF), Y = +512 (0x00, 0x02), AC Pan = +2
    const auto mev = comboSess.decodeInputReport(std::array<std::uint8_t, 7>{1, 0, 0x00, 0xFF, 0x00, 0x02, 2}, true);
    TEST_CHECK(mev.size() == 4U);
    TEST_CHECK(mev[0] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelX, .value = -256}));
    TEST_CHECK(mev[1] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelY, .value = 512}));
    TEST_CHECK(mev[2] == (hid::EvdevEvent{.type = hid::kEvRel, .code = hid::kRelHWheel, .value = 2}));
    // Report ID 2: VolumeUp pressed (bit 1)
    const auto cev = comboSess.decodeInputReport(std::array<std::uint8_t, 2>{2, 0x02}, true);
    TEST_CHECK(cev.size() == 2U && cev[0].code == 115U && cev[0].value == 1);

    // SDP client request builder + HID & PnP response parser
    const auto sdpReq = hid::buildSdpServiceSearchAttrRequest(0x0001U, 0x1124U);
    TEST_CHECK(sdpReq.size() == 20U && sdpReq[0] == 0x06U);
    // Construct synthetic ServiceSearchAttributeResponse with HID Descriptor (0x0206) and Additional PSM 0x0013
    // (0x000D)
    const std::vector<std::uint8_t> hidAttrList = {
        0x35, 29,   0x09, 0x00, 0x01, 0x35, 3,    0x19, 0x11, 0x24, 0x09, 0x00, 0x04, 0x35, 8,
        0x35, 6,    0x19, 0x01, 0x00, 0x09, 0x00, 0x11, 0x09, 0x00, 0x0D, 0x35, 10,   0x35, 8,
        0x35, 6,    0x19, 0x01, 0x00, 0x09, 0x00, 0x13, 0x09, 0x02, 0x06, 0x35, 9,    0x35, 7,
        0x08, 0x22, 0x25, 3,    0x05, 0x01, 0xC0, 0x09, 0x02, 0x0E, 0x28, 0x01,
    };
    // Fix outer sequence length properly
    std::vector<std::uint8_t> recBody(hidAttrList.begin() + 2, hidAttrList.end());
    std::vector<std::uint8_t> outerSeq = {
        0x35, static_cast<std::uint8_t>(2U + recBody.size()), 0x35, static_cast<std::uint8_t>(recBody.size())
    };
    outerSeq.insert(outerSeq.end(), recBody.begin(), recBody.end());
    std::vector<std::uint8_t> sdpResp = {
        0x07,
        0x00,
        0x01,
        0x00,
        static_cast<std::uint8_t>(3U + outerSeq.size()),
        0x00,
        static_cast<std::uint8_t>(outerSeq.size())
    };
    sdpResp.insert(sdpResp.end(), outerSeq.begin(), outerSeq.end());
    sdpResp.push_back(0x00U); // continuation len = 0
    const auto parsedResp = hid::parseSdpServiceSearchAttrResponse(sdpResp, 0x0001U);
    TEST_CHECK(parsedResp.has_value() && parsedResp->complete);
    hid::SdpHidInfo sdpInfo;
    hid::parseSdpHidAttributeList(parsedResp->attributeListsPayload, sdpInfo);
    TEST_CHECK(sdpInfo.hasHidRecord && sdpInfo.controlPsm == 0x0011U && sdpInfo.interruptPsm == 0x0013U);
    TEST_CHECK(sdpInfo.bootDevice && sdpInfo.reportDescriptor == (std::vector<std::uint8_t>{0x05, 0x01, 0xC0}));
  }

  void testGattBlobErrorFlush() {
    // Exact (MTU - 1) Report Map chunk followed by ATT_READ_BLOB_REQ Error Response flushes m_readAccum.
    ble::GattHogpClient gattBlobErr;
    gattBlobErr.start();
    (void)gattBlobErr.takeActions();
    gattBlobErr.onPdu(std::array<std::uint8_t, 3>{0x03U, 23U, 0U});
    (void)gattBlobErr.takeActions();
    gattBlobErr.onPdu(std::vector<std::uint8_t>{0x11U, 6U, 0x01U, 0x00U, 0x10U, 0x00U, 0x12U, 0x18U});
    (void)gattBlobErr.takeActions();
    gattBlobErr.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x10U, 0x11U, 0x00U, 0x0AU});
    (void)gattBlobErr.takeActions();
    gattBlobErr.onPdu(std::vector<std::uint8_t>{0x09U, 7U, 0x02U, 0U, 0x02U, 0x03U, 0U, 0x4BU, 0x2AU});
    (void)gattBlobErr.takeActions();
    gattBlobErr.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x08U, 0x04U, 0U, 0x0AU});
    (void)gattBlobErr.takeActions();
    std::vector<std::uint8_t> exactChunk(23U, 0x05U);
    exactChunk[0] = 0x0BU;
    gattBlobErr.onPdu(exactChunk);
    auto blobReqActs = gattBlobErr.takeActions();
    TEST_CHECK(blobReqActs.size() == 1U && std::get<ble::GattActionSendAtt>(blobReqActs[0]).pdu[0] == 0x0CU);
    gattBlobErr.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x0CU, 0x03U, 0x00U, 0x07U}); // Invalid Offset
    const auto blobErrActs = gattBlobErr.takeActions();
    bool sawMap = false;
    for (const auto& act : blobErrActs) {
      if (const auto* rm = std::get_if<ble::GattActionReportMapReady>(&act);
          rm != nullptr && rm->reportMap.size() == 22U) {
        sawMap = true;
      }
    }
    TEST_CHECK(sawMap);
  }

  void testBleCryptoSmpAndGatt() {
    // NIST AES-128 & RFC 4493 AES-CMAC vectors
    static constexpr std::array<std::uint8_t, 16> kKey = {
        0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
    };
    static constexpr std::array<std::uint8_t, 16> kPt = {
        0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
    };
    static constexpr std::array<std::uint8_t, 16> kCt = {
        0x3a, 0xd7, 0x7b, 0xb4, 0x0d, 0x7a, 0x36, 0x60, 0xa8, 0x9e, 0xca, 0xf3, 0x24, 0x66, 0xef, 0x97,
    };
    TEST_CHECK(ble::aes128EncryptBlock(kKey, kPt) == kCt);

    static constexpr std::array<std::uint8_t, 16> kCmac0 = {
        0xbb, 0x1d, 0x69, 0x29, 0xe9, 0x59, 0x37, 0x28, 0x7f, 0xa3, 0x7d, 0x12, 0x9b, 0x75, 0x67, 0x46,
    };
    static constexpr std::array<std::uint8_t, 16> kCmac16 = {
        0x07, 0x0a, 0x16, 0xb4, 0x6b, 0x4d, 0x41, 0x44, 0xf7, 0x9b, 0xdd, 0x9d, 0xd0, 0x4a, 0x28, 0x7c,
    };
    TEST_CHECK(ble::aesCmac(kKey, {}) == kCmac0);
    TEST_CHECK(ble::aesCmac(kKey, kPt) == kCmac16);

    // Core Spec D.7 ah + resolveRpa
    std::array<std::uint8_t, 16> irkBe{};
    irkBe[0] = 0x11;
    irkBe[15] = 0x99;
    std::array<std::uint8_t, 16> irkLe{};
    std::ranges::reverse_copy(irkBe, irkLe.begin());
    const std::array<std::uint8_t, 3> prand = {0x70, 0x81, 0x94};
    const auto ah = ble::smpAh(irkBe, prand);
    const BdAddr rpa{.bytes = {prand[0], prand[1], prand[2], ah[0], ah[1], ah[2]}};
    TEST_CHECK(ble::resolveRpa(rpa, irkLe));
    const BdAddr nonRpa{.bytes = {0xC0, prand[1], prand[2], ah[0], ah[1], ah[2]}};
    TEST_CHECK(!ble::resolveRpa(nonRpa, irkLe));

    // P-256 base point check & ECDH shared secret symmetry
    std::array<std::uint8_t, 32> kPrivOne{};
    kPrivOne[31] = 1U;
    const auto gPair = ble::deriveP256PublicKey(kPrivOne);
    TEST_CHECK(gPair.has_value());
    TEST_CHECK(gPair->publicX[0] == 0x6BU && gPair->publicX[31] == 0x96U);
    TEST_CHECK(ble::isValidP256PublicKey(gPair->publicX, gPair->publicY));
    auto badY = gPair->publicY;
    badY[31] ^= 0x01U;
    TEST_CHECK(!ble::isValidP256PublicKey(gPair->publicX, badY));

    std::array<std::uint8_t, 32> entA{};
    entA.fill(0x3AU);
    std::array<std::uint8_t, 32> entB{};
    entB.fill(0x5CU);
    const auto kpA = ble::generateP256KeyPair(entA);
    const auto kpB = ble::generateP256KeyPair(entB);
    const auto dhAB = ble::computeP256DhKey(kpA.privateKey, kpB.publicX, kpB.publicY);
    const auto dhBA = ble::computeP256DhKey(kpB.privateKey, kpA.publicX, kpA.publicY);
    TEST_CHECK(dhAB.has_value() && dhBA.has_value() && *dhAB == *dhBA);

    // Full LESC JustWorks SmpInitiatorSession flow against simulated peer responder
    const auto localAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto peerAddr = *BdAddr::parse("04:68:74:9D:F5:04");
    ble::SmpConfig cfg{
        .localAddress = localAddr,
        .localAddressType = AddressType::Public,
        .peerAddress = peerAddr,
        .peerAddressType = AddressType::Random,
        .ioCapability = 0x04U,
        .mitm = false,
        .secureConnections = true,
        .entropy = entA,
    };
    cfg.localIrk[0] = 0xAAU;
    ble::SmpInitiatorSession smp(cfg);
    smp.startPairing();
    auto acts1 = smp.takeActions();
    TEST_CHECK(acts1.size() == 1U);
    const auto* preqAction = std::get_if<ble::SmpActionSendPdu>(acts1.data());
    TEST_CHECK(preqAction != nullptr && preqAction->pdu.size() == 7U && preqAction->pdu[0] == 0x01U);

    // Responder sends Pairing Response (LESC, NoInputNoOutput -> Just Works)
    const std::array<std::uint8_t, 7> presPdu = {0x02, 0x03, 0x00, 0x09, 16, 0x02, 0x02};
    smp.onPdu(presPdu);
    auto acts2 = smp.takeActions();
    TEST_CHECK(acts2.size() == 1U);
    const auto* pkInitAction = std::get_if<ble::SmpActionSendPdu>(acts2.data());
    TEST_CHECK(pkInitAction != nullptr && pkInitAction->pdu.size() == 65U && pkInitAction->pdu[0] == 0x0CU);

    // Extract initiator PK (wire LE -> BE)
    std::array<std::uint8_t, 32> initPkXBe{};
    std::array<std::uint8_t, 32> initPkYBe{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      initPkXBe[i] = pkInitAction->pdu[32U - i];
      initPkYBe[i] = pkInitAction->pdu[64U - i];
    }

    // Send Responder Public Key
    std::vector<std::uint8_t> peerPkPdu(65U);
    peerPkPdu[0] = 0x0CU;
    for (std::size_t i = 0U; i < 32U; ++i) {
      peerPkPdu[1U + i] = kpB.publicX[31U - i];
      peerPkPdu[33U + i] = kpB.publicY[31U - i];
    }
    smp.onPdu(peerPkPdu);
    TEST_CHECK(smp.takeActions().empty()); // JustWorks waits for Responder Confirm Cb

    std::array<std::uint8_t, 16> nbBe{};
    nbBe.fill(0x77U);
    const auto cbBe = ble::smpF4(kpB.publicX, initPkXBe, nbBe, 0U);
    std::vector<std::uint8_t> cbPdu(17U);
    cbPdu[0] = 0x03U;
    std::ranges::reverse_copy(cbBe, cbPdu.begin() + 1);
    smp.onPdu(cbPdu);
    auto acts3 = smp.takeActions();
    TEST_CHECK(acts3.size() == 1U);
    const auto* naAction = std::get_if<ble::SmpActionSendPdu>(acts3.data());
    TEST_CHECK(naAction != nullptr && naAction->pdu[0] == 0x04U);
    std::array<std::uint8_t, 16> naBe{};
    std::reverse_copy(naAction->pdu.data() + 1U, naAction->pdu.data() + 17U, naBe.begin());

    std::vector<std::uint8_t> nbPdu(17U);
    nbPdu[0] = 0x04U;
    std::ranges::reverse_copy(nbBe, nbPdu.begin() + 1);
    smp.onPdu(nbPdu);
    auto acts4 = smp.takeActions();
    TEST_CHECK(acts4.size() == 1U);
    TEST_CHECK(std::get<ble::SmpActionSendPdu>(acts4[0]).pdu[0] == 0x0DU);

    // Responder computes f5 + Eb and sends 0x0D
    const auto dh = *ble::computeP256DhKey(kpB.privateKey, initPkXBe, initPkYBe);
    const auto f5 = ble::smpF5(dh, naBe, nbBe, 0x00U, localAddr, 0x01U, peerAddr);
    static constexpr std::array<std::uint8_t, 16> kZero16{};
    const std::array<std::uint8_t, 3> ioB = {presPdu[3], presPdu[2], presPdu[1]};
    const auto ebBe = ble::smpF6(f5.macKeyBe, nbBe, naBe, kZero16, ioB, 0x01U, peerAddr, 0x00U, localAddr);
    std::vector<std::uint8_t> ebPdu(17U);
    ebPdu[0] = 0x0DU;
    std::ranges::reverse_copy(ebBe, ebPdu.begin() + 1);
    smp.onPdu(ebPdu);
    auto acts5 = smp.takeActions();
    TEST_CHECK(acts5.size() == 1U);
    TEST_CHECK(std::holds_alternative<ble::SmpActionEnableEncryption>(acts5[0]));

    smp.onEncryptionEnabled();
    // Responder sends Identity Info (IRK) + Identity Address
    std::vector<std::uint8_t> idInfo(17U, 0x42U);
    idInfo[0] = 0x08U;
    smp.onPdu(idInfo);
    std::vector<std::uint8_t> idAddr = {0x09, 0x00, 0x04, 0xF5, 0x9D, 0x74, 0x68, 0x04};
    smp.onPdu(idAddr);
    TEST_CHECK(smp.isFinished());
    auto acts6 = smp.takeActions();
    TEST_CHECK(acts6.size() == 3U); // local ID info + ID addr + PairingSucceeded
    const auto* succ = std::get_if<ble::SmpActionPairingSucceeded>(&acts6[2]);
    TEST_CHECK(succ != nullptr && succ->keys.lesc && succ->keys.hasIrk && succ->keys.irk[0] == 0x42U);

    // GATT HOGP client state machine including Insufficient Auth retry and Input Report notification
    ble::GattHogpClient gatt;
    gatt.start();
    auto g1 = gatt.takeActions();
    TEST_CHECK(g1.size() == 1U && std::get<ble::GattActionSendAtt>(g1[0]).pdu[0] == 0x02U);
    gatt.onPdu(std::array<std::uint8_t, 3>{0x03, 247, 0}); // MTU 247
    auto g2 = gatt.takeActions();
    TEST_CHECK(g2.size() == 1U && std::get<ble::GattActionSendAtt>(g2[0]).pdu[0] == 0x10U);
    // Primary Service: HOGP 0x1812 handles 0x0010..0x001F, then Attribute Not Found
    gatt.onPdu(std::vector<std::uint8_t>{0x11, 6, 0x10, 0x00, 0x1F, 0x00, 0x12, 0x18});
    (void)gatt.takeActions();
    gatt.onPdu(std::array<std::uint8_t, 5>{0x01, 0x10, 0x20, 0x00, 0x0A});
    (void)gatt.takeActions();
    gatt.onPdu(
        std::vector<std::uint8_t>{
            0x09, 7, 0x11, 0x00, 0x10, 0x12, 0x00, 0x4B, 0x2A, 0x13, 0x00, 0x12, 0x14, 0x00, 0x4D, 0x2A
        }
    );
    (void)gatt.takeActions();
    gatt.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 0x14, 0x00, 0x0A});
    auto g3 = gatt.takeActions();
    TEST_CHECK(!g3.empty() && std::holds_alternative<ble::GattActionMetadataUpdated>(g3[0]));
    // Simulate Insufficient Authentication on Read Report Map
    gatt.onPdu(std::array<std::uint8_t, 5>{0x01, 0x0A, 0x12, 0x00, 0x05});
    auto gAuth = gatt.takeActions();
    TEST_CHECK(gAuth.size() == 1U && std::holds_alternative<ble::GattActionNeedEncryption>(gAuth[0]));
    gatt.onEncryptionEnabled();
    auto gRetry = gatt.takeActions();
    TEST_CHECK(gRetry.size() == 1U && std::get<ble::GattActionSendAtt>(gRetry[0]).pdu[0] == 0x0AU);
    // Return Report Map, FindInfo -> ReportRef + CCCD, Read ReportRef -> Ready
    gatt.onPdu(std::vector<std::uint8_t>{0x0B, 0x05, 0x01, 0x09, 0x02});
    auto gRm = gatt.takeActions();
    TEST_CHECK(gRm.size() >= 2U && std::holds_alternative<ble::GattActionReportMapReady>(gRm[0]));
    gatt.onPdu(std::vector<std::uint8_t>{0x05, 0x01, 0x15, 0x00, 0x08, 0x29, 0x16, 0x00, 0x02, 0x29});
    (void)gatt.takeActions();
    gatt.onPdu(std::array<std::uint8_t, 5>{0x01, 0x04, 0x17, 0x00, 0x0A});
    (void)gatt.takeActions();
    gatt.onPdu(std::array<std::uint8_t, 3>{0x0B, 1, 1}); // Report ID=1, Input=1
    (void)gatt.takeActions();
    gatt.onPdu(std::array<std::uint8_t, 1>{0x13}); // Write CCCD Resp
    auto gReady = gatt.takeActions();
    TEST_CHECK(gReady.size() == 1U && std::holds_alternative<ble::GattActionReady>(gReady[0]) && gatt.isReady());

    // Receive Input Notification & Battery Notification
    gatt.onPdu(std::vector<std::uint8_t>{0x1B, 0x14, 0x00, 0x01, 0x05, 0xFE, 0x00});
    auto gIn = gatt.takeActions();
    TEST_CHECK(gIn.size() == 1U && std::get<ble::GattActionInputReport>(gIn[0]).reportId == 1U);

    // Second GATT HOGP pass: GAP + DIS + Battery + Protocol Mode + ReadBlob + Indication + Boot Input Report
    ble::GattHogpClient gattFull;
    gattFull.start();
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 3>{0x03, 25, 0}); // MTU=25 (max val 24 -> triggers ReadBlob!)
    (void)gattFull.takeActions();
    // Primary services: 0x1800 GAP (1..7), 0x180A DIS (8..11), 0x180F Battery (12..15), 0x1812 HOGP (16..0xFFFF)
    gattFull.onPdu(
        std::vector<std::uint8_t>{
            0x11, 6,    0x01, 0x00, 0x07, 0x00, 0x00, 0x18, 0x08, 0x00, 0x0B, 0x00, 0x0A,
            0x18, 0x0C, 0x00, 0x0F, 0x00, 0x0F, 0x18, 0x10, 0x00, 0xFF, 0xFF, 0x12, 0x18,
        }
    );
    (void)gattFull.takeActions();
    // GAP chars: Name (0x2A00 val 3) + Appearance (0x2A01 val 5)
    gattFull.onPdu(std::vector<std::uint8_t>{0x09, 7, 2, 0, 0x02, 3, 0, 0x00, 0x2A, 4, 0, 0x02, 5, 0, 0x01, 0x2A});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 0x05, 0x00, 0x0A});
    (void)gattFull.takeActions();
    // DIS chars: PnP ID (0x2A50 val 9)
    gattFull.onPdu(std::vector<std::uint8_t>{0x09, 7, 8, 0, 0x02, 9, 0, 0x50, 0x2A});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 0x09, 0x00, 0x0A});
    (void)gattFull.takeActions();
    // Battery chars: Battery Level (0x2A19 val 13, props notify+read 0x12)
    gattFull.onPdu(std::vector<std::uint8_t>{0x09, 7, 12, 0, 0x12, 13, 0, 0x19, 0x2A});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 0x0D, 0x00, 0x0A});
    (void)gattFull.takeActions();
    // HOGP chars: Protocol Mode (0x2A4E val 17), Report Map (0x2A4B val 19), Boot Mouse (0x2A33 val 21 props=0x20
    // Indicate)
    gattFull.onPdu(
        std::vector<std::uint8_t>{
            0x09, 7, 17, 0, 0x04, 18, 0, 0x4E, 0x2A, 19, 0, 0x02, 20, 0, 0x4B, 0x2A, 21, 0, 0x20, 22, 0, 0x33, 0x2A,
        }
    );
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 22, 0, 0x0A});
    (void)gattFull.takeActions();
    // Read responses: Name, Appearance, PnP, Battery, Report Map chunk 1 (24 bytes == MTU-1) + ReadBlob chunk 2
    gattFull.onPdu(std::vector<std::uint8_t>{0x0B, 'K', 'B', 'D'});
    auto mName = gattFull.takeActions();
    TEST_CHECK(!mName.empty() && *std::get<ble::GattActionMetadataUpdated>(mName[0]).name == "KBD");
    gattFull.onPdu(std::vector<std::uint8_t>{0x0B, 0xC2, 0x03});
    auto mApp = gattFull.takeActions();
    TEST_CHECK(!mApp.empty() && *std::get<ble::GattActionMetadataUpdated>(mApp[0]).appearance == 0x03C2U);
    gattFull.onPdu(std::vector<std::uint8_t>{0x0B, 0x02, 0x6D, 0x04, 0x34, 0x12, 0x01, 0x01});
    auto mPnp = gattFull.takeActions();
    TEST_CHECK(!mPnp.empty() && *std::get<ble::GattActionMetadataUpdated>(mPnp[0]).vendorId == 0x046DU);
    gattFull.onPdu(std::vector<std::uint8_t>{0x0B, 87});
    auto mBat = gattFull.takeActions();
    TEST_CHECK(!mBat.empty() && std::get<ble::GattActionBatteryLevel>(mBat[0]).level == 87U);

    std::vector<std::uint8_t> rmPart1(25U, 0x05U);
    rmPart1[0] = 0x0BU;
    gattFull.onPdu(rmPart1); // triggers ReadBlob (0x0C)
    auto mBlob = gattFull.takeActions();
    TEST_CHECK(mBlob.size() == 1U && std::get<ble::GattActionSendAtt>(mBlob[0]).pdu[0] == 0x0CU);
    gattFull.onPdu(std::vector<std::uint8_t>{0x0D, 0x01, 0xC0});
    auto mRmDone = gattFull.takeActions();
    TEST_CHECK(!mRmDone.empty() && std::get<ble::GattActionReportMapReady>(mRmDone[0]).reportMap.size() == 26U);
    // Battery CCCD FindInfo (no CCCD -> 0x0A), BootMouse CCCD FindInfo (23 -> 0x2902)
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x04, 14, 0, 0x0A});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::vector<std::uint8_t>{0x05, 0x01, 23, 0, 0x02, 0x29});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x01, 0x04, 24, 0, 0x0A});
    (void)gattFull.takeActions();
    gattFull.onPdu(std::array<std::uint8_t, 1>{0x13});
    TEST_CHECK(gattFull.isReady());
    (void)gattFull.takeActions();
    // Battery notification + Boot Mouse Indication
    gattFull.onPdu(std::array<std::uint8_t, 4>{0x1B, 13, 0, 55});
    auto mBatN = gattFull.takeActions();
    TEST_CHECK(mBatN.size() == 1U && std::get<ble::GattActionBatteryLevel>(mBatN[0]).level == 55U);
    gattFull.onPdu(std::array<std::uint8_t, 5>{0x1D, 22, 0, 0x01, 0x04});
    auto mInd = gattFull.takeActions();
    TEST_CHECK(mInd.size() == 2U && std::get<ble::GattActionSendAtt>(mInd[0]).pdu[0] == 0x1EU);

    // Dual Boot Mouse (0x2A33 val 21) + Report Mode Input (0x2A4D val 25) with Protocol Mode (0x2A4E val 17):
    // when Report Mode is active, only 0x2A4D Input Report CCCD (27) should be written, skipping 0x2A33 CCCD (23).
    ble::GattHogpClient gattPreferReport;
    gattPreferReport.start();
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::vector<std::uint8_t>{0x03U, 247U, 0U});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::vector<std::uint8_t>{0x11U, 6U, 0x10U, 0x00U, 0x30U, 0x00U, 0x12U, 0x18U});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x10U, 0x31U, 0x00U, 0x0AU});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(
        std::vector<std::uint8_t>{
            0x09U, 7U, 17U,   0U,    0x04U, 18U, 0U,    0x4EU, 0x2AU, 20U,   0U,    0x12U,
            21U,   0U, 0x33U, 0x2AU, 24U,   0U,  0x12U, 25U,   0U,    0x4DU, 0x2AU,
        }
    );
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x08U, 25U, 0U, 0x0AU});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::vector<std::uint8_t>{0x05U, 0x01U, 23U, 0U, 0x02U, 0x29U});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::vector<std::uint8_t>{0x05U, 0x01U, 27U, 0U, 0x02U, 0x29U});
    (void)gattPreferReport.takeActions();
    gattPreferReport.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x04U, 28U, 0U, 0x0AU});
    auto cccdActs = gattPreferReport.takeActions();
    TEST_CHECK(cccdActs.size() == 2U); // ATT WriteCmd ProtocolMode(0x01) + ATT WriteReq CCCD(27) only!
    const auto& cccdPdu = std::get<ble::GattActionSendAtt>(cccdActs[1]).pdu;
    TEST_CHECK(cccdPdu.size() >= 3U && cccdPdu[0] == 0x12U && cccdPdu[1] == 27U && cccdPdu[2] == 0U);
    gattPreferReport.onPdu(std::array<std::uint8_t, 1>{0x13U});
    TEST_CHECK(gattPreferReport.isReady());
    (void)gattPreferReport.takeActions();

    // ATT server reply helper + incoming peer ATT requests inside GattHogpClient
    {
      const auto mtuRsp = ble::buildAttServerReply(std::array<std::uint8_t, 3>{0x02U, 0x80U, 0x00U});
      TEST_CHECK(mtuRsp.has_value() && *mtuRsp == (std::vector<std::uint8_t>{0x03U, 0xF7U, 0x00U}));
      const auto rbtErr =
          ble::buildAttServerReply(std::array<std::uint8_t, 7>{0x08U, 0x01U, 0x00U, 0xFFU, 0xFFU, 0xA6U, 0x2AU});
      TEST_CHECK(rbtErr.has_value() && *rbtErr == (std::vector<std::uint8_t>{0x01U, 0x08U, 0x01U, 0x00U, 0x0AU}));
      const auto wrErr = ble::buildAttServerReply(std::array<std::uint8_t, 4>{0x12U, 0x05U, 0x00U, 0x01U});
      TEST_CHECK(wrErr.has_value() && *wrErr == (std::vector<std::uint8_t>{0x01U, 0x12U, 0x05U, 0x00U, 0x06U}));
      TEST_CHECK(!ble::buildAttServerReply(std::vector<std::uint8_t>{}).has_value());
      TEST_CHECK(!ble::buildAttServerReply(std::array<std::uint8_t, 1>{0xFFU}).has_value());
      gattPreferReport.onPdu(std::array<std::uint8_t, 3>{0x02U, 0x40U, 0x00U});
      const auto srvActs = gattPreferReport.takeActions();
      TEST_CHECK(srvActs.size() == 1U && std::get<ble::GattActionSendAtt>(srvActs[0]).pdu[0] == 0x03U);
    }

    // Legacy SMP + Security Request + Pairing Failed + Numeric Comparison tests
    ble::SmpConfig legCfg = cfg;
    legCfg.secureConnections = false;
    legCfg.mitm = false;
    ble::SmpInitiatorSession smpLeg(legCfg);
    smpLeg.onPdu(std::array<std::uint8_t, 2>{0x0B, 0x01}); // Peer Security Request starts pairing
    auto lPre = smpLeg.takeActions();
    TEST_CHECK(lPre.size() == 1U && std::get<ble::SmpActionSendPdu>(lPre[0]).pdu[0] == 0x01U);
    const std::array<std::uint8_t, 7> lPres = {0x02, 0x03, 0x00, 0x01, 16, 0x00, 0x03};
    smpLeg.onPdu(lPres);
    auto lConfirmA = smpLeg.takeActions();
    TEST_CHECK(lConfirmA.size() == 1U && std::get<ble::SmpActionSendPdu>(lConfirmA[0]).pdu[0] == 0x03U);
    std::array<std::uint8_t, 16> lTkZero{};
    std::array<std::uint8_t, 16> lNbBe{};
    lNbBe.fill(0x22U);
    std::array<std::uint8_t, 7> lPreq{};
    std::copy_n(std::get<ble::SmpActionSendPdu>(lPre[0]).pdu.begin(), 7U, lPreq.begin());
    const auto lCbBe = ble::smpC1(lTkZero, lNbBe, lPreq, lPres, 0x00U, localAddr, 0x01U, peerAddr);
    std::vector<std::uint8_t> lCbPdu(17U);
    lCbPdu[0] = 0x03U;
    std::ranges::reverse_copy(lCbBe, lCbPdu.begin() + 1);
    smpLeg.onPdu(lCbPdu);
    (void)smpLeg.takeActions();
    std::vector<std::uint8_t> lNbPdu(17U);
    lNbPdu[0] = 0x04U;
    std::ranges::reverse_copy(lNbBe, lNbPdu.begin() + 1);
    smpLeg.onPdu(lNbPdu);
    auto lEnc = smpLeg.takeActions();
    TEST_CHECK(lEnc.size() == 1U && std::holds_alternative<ble::SmpActionEnableEncryption>(lEnc[0]));
    smpLeg.onEncryptionEnabled();
    std::vector<std::uint8_t> encInfo(17U, 0x99U);
    encInfo[0] = 0x06U;
    smpLeg.onPdu(encInfo);
    std::vector<std::uint8_t> centId = {0x07, 0x34, 0x12, 1, 2, 3, 4, 5, 6, 7, 8};
    smpLeg.onPdu(centId);
    smpLeg.onPdu(idInfo);
    smpLeg.onPdu(idAddr);
    TEST_CHECK(smpLeg.isFinished());
    auto lFin = smpLeg.takeActions();
    TEST_CHECK(lFin.size() == 1U && std::get<ble::SmpActionPairingSucceeded>(lFin[0]).keys.hasLtk);
    TEST_CHECK(std::get<ble::SmpActionPairingSucceeded>(lFin[0]).keys.ediv == 0x1234U);

    // Legacy SMP key size < 16 masks MSB octets of STK and distributed LTK
    {
      ble::SmpInitiatorSession smpMask(legCfg);
      smpMask.startPairing();
      const auto mPre = smpMask.takeActions();
      const std::array<std::uint8_t, 7> mPres = {0x02, 0x03, 0x00, 0x01, 7U, 0x00, 0x01};
      smpMask.onPdu(mPres);
      (void)smpMask.takeActions();
      std::array<std::uint8_t, 7> mPreq{};
      std::copy_n(std::get<ble::SmpActionSendPdu>(mPre[0]).pdu.begin(), 7U, mPreq.begin());
      const auto mCbBe = ble::smpC1(lTkZero, lNbBe, mPreq, mPres, 0x00U, localAddr, 0x01U, peerAddr);
      std::vector<std::uint8_t> mCbPdu(17U);
      mCbPdu[0] = 0x03U;
      std::ranges::reverse_copy(mCbBe, mCbPdu.begin() + 1);
      smpMask.onPdu(mCbPdu);
      (void)smpMask.takeActions();
      smpMask.onPdu(lNbPdu);
      const auto mEnc = smpMask.takeActions();
      TEST_CHECK(mEnc.size() == 1U);
      const auto& stk = std::get<ble::SmpActionEnableEncryption>(mEnc[0]).key;
      for (std::size_t idx = 7U; idx < 16U; ++idx) {
        TEST_CHECK(stk[idx] == 0U);
      }
      smpMask.onEncryptionEnabled();
      std::vector<std::uint8_t> mEncInfo(17U, 0xAAU);
      mEncInfo[0] = 0x06U;
      smpMask.onPdu(mEncInfo);
      smpMask.onPdu(centId);
      TEST_CHECK(smpMask.isFinished());
      const auto mFin = smpMask.takeActions();
      const auto& maskedLtk = std::get<ble::SmpActionPairingSucceeded>(mFin[0]).keys.ltk;
      for (std::size_t idx = 7U; idx < 16U; ++idx) {
        TEST_CHECK(maskedLtk[idx] == 0U);
      }
    }

    // Numeric Comparison ask & reject
    ble::SmpConfig ncCfg = cfg;
    ncCfg.mitm = true;
    ncCfg.ioCapability = 0x01U; // DisplayYesNo
    ble::SmpInitiatorSession smpNc(ncCfg);
    smpNc.startPairing();
    (void)smpNc.takeActions();
    smpNc.onPdu(std::array<std::uint8_t, 7>{0x02, 0x01, 0x00, 0x0D, 16, 0x02, 0x02});
    auto ncInitPk = smpNc.takeActions();
    const auto& ncPkBytes = std::get<ble::SmpActionSendPdu>(ncInitPk[0]).pdu;
    std::array<std::uint8_t, 32> ncPkXBe{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      ncPkXBe[i] = ncPkBytes[32U - i];
    }
    smpNc.onPdu(peerPkPdu);
    const auto ncCb = ble::smpF4(kpB.publicX, ncPkXBe, nbBe, 0U);
    std::vector<std::uint8_t> ncCbPdu(17U);
    ncCbPdu[0] = 0x03U;
    std::ranges::reverse_copy(ncCb, ncCbPdu.begin() + 1);
    smpNc.onPdu(ncCbPdu);
    (void)smpNc.takeActions();
    smpNc.onPdu(nbPdu);
    auto askNc = smpNc.takeActions();
    TEST_CHECK(askNc.size() == 1U && std::holds_alternative<ble::SmpActionAskConfirmation>(askNc[0]));
    TEST_CHECK(smpNc.isWaitingForUser());
    smpNc.provideConfirmation(false);
    TEST_CHECK(smpNc.isFinished());
    auto rejNc = smpNc.takeActions();
    TEST_CHECK(rejNc.size() == 2U && std::get<ble::SmpActionPairingFailed>(rejNc[1]).reason == 0x0CU);

    // HID Push/Pop, Long Item, System Power/Sleep/Wake, SDP PnP & Continuation
    const std::vector<std::uint8_t> pushPopDesc = {
        0xFE, 0x02, 0x01, 0xAA, 0xBB, // Long item skipped
        0x05, 0x01, 0x09, 0x80, 0xA1, 0x01,
        0xA4, // Push Global
        0x09, 0x81, 0x09, 0x82, 0x09, 0x83, 0x15, 0x00, 0x25, 0x01, 0x75,
        0x01, 0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x03,
        0xB4, // Pop Global
        0xC0,
    };
    const auto sysMap = hid::parseHidReportDescriptor(pushPopDesc);
    hid::HidReportSession sysSess(sysMap);
    const auto sysEv = sysSess.decodeInputReport(std::array<std::uint8_t, 1>{0x07U}, false);
    TEST_CHECK(sysEv.size() == 4U && sysEv[0].code == 116U && sysEv[1].code == 142U && sysEv[2].code == 143U);

    // SDP PnP record parsing + continuation frame
    const std::vector<std::uint8_t> pnpAttrs = {
        0x09, 0x00, 0x01, 0x35, 3,    0x19, 0x12, 0x00, 0x09, 0x02, 0x01, 0x09, 0x04, 0x6D, 0x09, 0x02,
        0x02, 0x09, 0xB3, 0x19, 0x09, 0x02, 0x03, 0x09, 0x01, 0x02, 0x09, 0x02, 0x05, 0x09, 0x00, 0x02,
    };
    std::vector<std::uint8_t> pnpOuter = {
        0x35, static_cast<std::uint8_t>(2U + pnpAttrs.size()), 0x35, static_cast<std::uint8_t>(pnpAttrs.size())
    };
    pnpOuter.insert(pnpOuter.end(), pnpAttrs.begin(), pnpAttrs.end());
    hid::SdpHidInfo pnpOut;
    hid::parseSdpHidAttributeList(pnpOuter, pnpOut);
    TEST_CHECK(pnpOut.hasPnpRecord && pnpOut.vendorId == 0x046DU && pnpOut.productId == 0xB319U);
    TEST_CHECK(pnpOut.productVersion == 0x0102U && pnpOut.vendorIdSource == 2U);
  }

  void testWireCoverageExtras() {
    using namespace bsdbluezd;

    // 1. HCI Enhanced Connection Complete + iconForAppearance + capabilityToSmpIoCap
    const std::array<std::uint8_t, 34> enhLe = {
        hci::kHciPacketEvent,
        hci::kEvtLeMeta,
        31U,
        hci::kLeSubEvtEnhancedConnectionComplete,
        0x00U,
        0x52U,
        0x00U,
        0x01U,
        0x02U, // Random Identity Address
        0x01U,
        0x02U,
        0x03U,
        0x04U,
        0x05U,
        0x06U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0U,
        0x18U,
        0x00U,
        0x01U,
        0x00U,
        0x64U,
        0x00U,
        0x00U,
    };
    const auto enhEv = hci::decodeHciEvent(enhLe);
    TEST_CHECK(enhEv.has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::span<const std::uint8_t>(enhLe).first(10U)).has_value());

    TEST_CHECK(hci::iconForAppearance(0x03C0U) == "input-keyboard");
    TEST_CHECK(hci::iconForAppearance(0x03C3U) == "input-gaming");
    TEST_CHECK(hci::iconForAppearance(0x03C9U) == "input-tablet");
    TEST_CHECK(hci::iconForAppearance(0x0040U) == "phone");
    TEST_CHECK(hci::iconForAppearance(0x0080U) == "computer");
    TEST_CHECK(hci::iconForAppearance(0x0100U) == "video-display");
    TEST_CHECK(hci::iconForAppearance(0x0400U) == "input-gaming");
    TEST_CHECK(hci::iconForAppearance(0x0840U) == "audio-headset");
    TEST_CHECK(hci::iconForAppearance(0x0C00U).empty());
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::DisplayOnly) == 0x00U);
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::DisplayYesNo) == 0x01U);
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::KeyboardOnly) == 0x02U);
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::NoInputNoOutput) == 0x03U);
    TEST_CHECK(hci::capabilityToSmpIoCap(AgentCapability::KeyboardDisplay) == 0x04U);

    // 2. HID Consumer Control + Z-wheel + SDP Data Element variants
    const std::vector<std::uint8_t> consumerDesc = {
        0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, // Consumer Control
        0x15, 0x01, 0x26, 0x38, 0x02,       // Logical Min 1 .. 0x0238
        0x0A, 0x6F, 0x00, 0x0A, 0x70, 0x00, 0x0A, 0xB5, 0x00, 0x0A, 0xB6, 0x00, 0x0A, 0xB7, 0x00, 0x0A,
        0xCD, 0x00, 0x0A, 0xE2, 0x00, 0x0A, 0xE9, 0x00, 0x0A, 0xEA, 0x00, 0x0A, 0x83, 0x01, 0x0A, 0x8A,
        0x01, 0x0A, 0x92, 0x01, 0x0A, 0x21, 0x02, 0x0A, 0x23, 0x02, 0x0A, 0x24, 0x02, 0x0A, 0x25, 0x02,
        0x0A, 0x26, 0x02, 0x0A, 0x27, 0x02, 0x0A, 0x38, 0x02, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00, // 16-bit Array
        0xC0, 0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x32, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95,
        0x01, 0x81, 0x06, 0xC0,
    };
    const auto cMap = hid::parseHidReportDescriptor(consumerDesc);
    TEST_CHECK(!cMap.inputReports.empty());
    hid::HidReportSession cSess(cMap);
    for (std::uint16_t uIdx = 1U; uIdx <= 19U; ++uIdx) {
      const std::array<std::uint8_t, 3> pkt = {
          static_cast<std::uint8_t>(uIdx), 0x00U, static_cast<std::uint8_t>(uIdx == 19U ? 1 : 0)
      };
      const auto evs = cSess.decodeInputReport(pkt, false);
      TEST_CHECK(!evs.empty());
    }
    TEST_CHECK(cSess.decodeInputReport(std::array<std::uint8_t, 3>{0U, 0U, 0U}, false).empty());

    // SDP sizeIdx 0..7 + ReconnectInitiate/NormallyConnectable + Continuation + Error paths
    const std::vector<std::uint8_t> complexSdpAttrs = {
        0x09, 0x02, 0x06, 0x28, 0x01,                            // HIDReconnectInitiate = true (bool)
        0x09, 0x02, 0x0D, 0x28, 0x00,                            // HIDNormallyConnectable = false (bool)
        0x09, 0x09, 0x01, 0x00,                                  // Nil element skipped
        0x09, 0x09, 0x02, 0x0A, 0,    0, 0, 1,                   // uint32 (sizeIdx=2)
        0x09, 0x09, 0x03, 0x0B, 0,    0, 0, 0, 0,    0,    0, 1, // uint64 (sizeIdx=3)
        0x09, 0x02, 0x06, 0x37, 0,    0, 0, 2, 0x28, 0x01,       // Seq with sizeIdx=7 (uint32 len=2)
    };
    std::vector<std::uint8_t> sdpOuter = {
        0x36,
        static_cast<std::uint8_t>(((complexSdpAttrs.size() + 3U) >> 8U) & 0xFFU),
        static_cast<std::uint8_t>((complexSdpAttrs.size() + 3U) & 0xFFU),
        0x36,
        static_cast<std::uint8_t>((complexSdpAttrs.size() >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(complexSdpAttrs.size() & 0xFFU),
    };
    sdpOuter.insert(sdpOuter.end(), complexSdpAttrs.begin(), complexSdpAttrs.end());
    hid::SdpHidInfo complexOut;
    hid::parseSdpHidAttributeList(sdpOuter, complexOut);
    TEST_CHECK(complexOut.reconnectInitiate && !complexOut.normallyConnectable);

    // SDP response with continuation state + bad TID + truncated frames
    const std::vector<std::uint8_t> contPdu = {0x07, 0x00, 0x05, 0x00, 0x07, 0x00, 0x02, 0xAA, 0xBB, 0x02, 0x11, 0x22};
    const auto contRep = hid::parseSdpServiceSearchAttrResponse(contPdu, 5U);
    TEST_CHECK(contRep.has_value() && !contRep->complete && contRep->continuationState.size() == 2U);
    TEST_CHECK(!hid::parseSdpServiceSearchAttrResponse(contPdu, 99U).has_value());
    TEST_CHECK(!hid::parseSdpServiceSearchAttrResponse(std::array<std::uint8_t, 3>{0x07, 0, 5}, 5U).has_value());
    const std::vector<std::uint8_t> truncSdp = {0x35, 0xFF, 0x09};
    hid::parseSdpHidAttributeList(truncSdp, complexOut);

    // 3. GATT 128-bit UUIDs + ATT Error retries + Indication + Boot Mouse reports
    ble::GattHogpClient gattErr;
    gattErr.start();
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x02, 0, 0, 0x06}); // WaitMtu error -> PrimaryServices
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x10, 0, 0, 0x0A}); // WaitPrimaryServices error
    (void)gattErr.takeActions();
    gattErr.start();
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 3>{0x03, 0xF7, 0x00});
    // 128-bit Primary Service (Bluetooth Base 0x1812) in ReadByGroupTypeRsp (len = 22 bytes)
    std::vector<std::uint8_t> svc128 = {0x11, 20, 0x01, 0x00, 0x20, 0x00};
    const std::array<std::uint8_t, 16> base1812 = {
        0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0x12, 0x18, 0x00, 0x00,
    };
    svc128.insert(svc128.end(), base1812.begin(), base1812.end());
    gattErr.onPdu(svc128);
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x10, 0, 0, 0x0A}); // End of services -> SecondaryChars
    (void)gattErr.takeActions();
    // 128-bit Char declaration + Report 0x2A4D
    std::vector<std::uint8_t> char128 = {0x09, 21, 0x02, 0x00, 0x10, 0x03, 0x00};
    char128.insert(char128.end(), base1812.begin(), base1812.end());
    gattErr.onPdu(char128);
    gattErr.onPdu(
        std::array<std::uint8_t, 16>{
            0x09, 7, 0x04, 0x00, 0x02, 0x05, 0x00, 0x00, 0x2A, 0x06, 0x00, 0x10, 0x07, 0x00, 0x4D, 0x2A
        }
    );
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x08, 0, 0, 0x0A}); // End chars -> Read Name (0x05)
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x0A, 0x05, 0, 0x0A}); // Read Error -> FindDesc
    (void)gattErr.takeActions();
    // Find Info Response fmt=0x02 (128-bit UUID) -> CCCD 0x2902
    std::vector<std::uint8_t> find128 = {0x05, 0x02, 0x08, 0x00};
    std::array<std::uint8_t, 16> cccd128 = base1812;
    cccd128[12] = 0x02U;
    cccd128[13] = 0x29U;
    find128.insert(find128.end(), cccd128.begin(), cccd128.end());
    gattErr.onPdu(find128);
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x04, 0x09, 0, 0x0A}); // WaitFindDesc error -> WriteCccd
    (void)gattErr.takeActions();
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x01, 0x12, 0x08, 0, 0x0E}); // WaitWriteCccd error -> Ready
    (void)gattErr.takeActions();
    // Handle Value Indication (0x1D) emits 0x1E confirm + GattActionInputReport
    gattErr.onPdu(std::array<std::uint8_t, 5>{0x1D, 0x07, 0x00, 0x01, 0x02});
    const auto indActs = gattErr.takeActions();
    TEST_CHECK(indActs.size() == 2U);

    // 4. SMP PasskeyDisplay, LESC PasskeyInput (20 rounds), Security Request, and Error branches
    const auto localAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto peerAddr = *BdAddr::parse("04:68:74:9D:F5:04");
    std::array<std::uint8_t, 32> entA{};
    entA.fill(0x21U);
    std::array<std::uint8_t, 32> entB{};
    entB.fill(0x43U);
    const auto kpB = ble::generateP256KeyPair(entB);

    ble::SmpConfig dispCfg{
        .localAddress = localAddr,
        .localAddressType = AddressType::Public,
        .peerAddress = peerAddr,
        .peerAddressType = AddressType::Random,
        .ioCapability = 0x00U, // DisplayOnly
        .mitm = true,
        .secureConnections = false,
        .entropy = entA,
    };
    ble::SmpInitiatorSession smpSecReq(dispCfg);
    smpSecReq.onPdu(std::array<std::uint8_t, 2>{0x0B, 0x09}); // Security Request triggers startPairing
    TEST_CHECK(smpSecReq.takeActions().size() == 1U);
    // Responder KeyboardOnly (0x02) -> Legacy PasskeyDisplay
    smpSecReq.onPdu(std::array<std::uint8_t, 7>{0x02, 0x02, 0x00, 0x05, 16, 0x01, 0x01});
    const auto dispActs = smpSecReq.takeActions();
    TEST_CHECK(dispActs.size() == 2U && std::holds_alternative<ble::SmpActionDisplayPasskey>(dispActs[0]));
    // Peer rejects Pairing Failed
    smpSecReq.onPdu(std::array<std::uint8_t, 2>{0x05, 0x08});
    TEST_CHECK(smpSecReq.isFinished());

    // LESC PasskeyInput (Initiator KeyboardOnly 0x02, Responder DisplayOnly 0x00 -> 20 rounds)
    ble::SmpConfig pkInCfg = dispCfg;
    pkInCfg.ioCapability = 0x02U;
    pkInCfg.secureConnections = true;
    ble::SmpInitiatorSession smpPk(pkInCfg);
    smpPk.startPairing();
    const auto pkStart = smpPk.takeActions();
    const auto& pkPreq = std::get<ble::SmpActionSendPdu>(pkStart[0]).pdu;
    smpPk.onPdu(std::array<std::uint8_t, 7>{0x02, 0x00, 0x00, 0x0D, 16, 0x00, 0x00});
    const auto pkInit = smpPk.takeActions();
    const auto& pkInitPdu = std::get<ble::SmpActionSendPdu>(pkInit[0]).pdu;
    std::array<std::uint8_t, 32> initXBe{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      initXBe[i] = pkInitPdu[32U - i];
    }
    std::vector<std::uint8_t> peerPkPdu(65U);
    peerPkPdu[0] = 0x0CU;
    for (std::size_t i = 0U; i < 32U; ++i) {
      peerPkPdu[1U + i] = kpB.publicX[31U - i];
      peerPkPdu[33U + i] = kpB.publicY[31U - i];
    }
    smpPk.onPdu(peerPkPdu);
    TEST_CHECK(smpPk.isWaitingForUser());
    smpPk.providePasskey(654321U);
    for (std::uint32_t round = 0U; round < 20U; ++round) {
      auto rActs = smpPk.takeActions();
      TEST_CHECK(!rActs.empty());
      const auto zBit = static_cast<std::uint8_t>(0x80U | ((654321U >> round) & 1U));
      std::array<std::uint8_t, 16> rNbBe{};
      rNbBe.fill(static_cast<std::uint8_t>(0x10U + round));
      const auto rCbBe = ble::smpF4(kpB.publicX, initXBe, rNbBe, zBit);
      std::vector<std::uint8_t> rCbPdu(17U);
      rCbPdu[0] = 0x03U;
      std::ranges::reverse_copy(rCbBe, rCbPdu.begin() + 1);
      smpPk.onPdu(rCbPdu);
      (void)smpPk.takeActions();
      std::vector<std::uint8_t> rNbPdu(17U);
      rNbPdu[0] = 0x04U;
      std::ranges::reverse_copy(rNbBe, rNbPdu.begin() + 1);
      smpPk.onPdu(rNbPdu);
    }
    const auto pkDhCheck = smpPk.takeActions();
    TEST_CHECK(pkDhCheck.size() == 1U && std::get<ble::SmpActionSendPdu>(pkDhCheck[0]).pdu[0] == 0x0DU);
    (void)pkPreq;

    // Invalid public key / bad DHKey failure branches
    ble::SmpInitiatorSession smpBadPk(pkInCfg);
    smpBadPk.startPairing();
    (void)smpBadPk.takeActions();
    smpBadPk.onPdu(std::array<std::uint8_t, 7>{0x02, 0x03, 0x00, 0x09, 16, 0x00, 0x00});
    (void)smpBadPk.takeActions();
    std::vector<std::uint8_t> badPk(65U, 0x00U);
    badPk[0] = 0x0CU;
    smpBadPk.onPdu(badPk);
    TEST_CHECK(smpBadPk.isFinished());
  }

  void testWireEdgeFailureCoverage() {
    using namespace bsdbluezd;

    const auto localAddr = *BdAddr::parse("B0:60:88:AE:1B:C1");
    const auto peerAddr = *BdAddr::parse("04:68:74:9D:F5:04");
    std::array<std::uint8_t, 32> entA{};
    entA.fill(0x21U);
    std::array<std::uint8_t, 32> entB{};
    entB.fill(0x43U);
    const auto kpB = ble::generateP256KeyPair(entB);
    std::vector<std::uint8_t> peerPkPdu(65U);
    peerPkPdu[0] = 0x0CU;
    for (std::size_t i = 0U; i < 32U; ++i) {
      peerPkPdu[1U + i] = kpB.publicX[31U - i];
      peerPkPdu[33U + i] = kpB.publicY[31U - i];
    }
    ble::SmpConfig dispCfg{
        .localAddress = localAddr,
        .localAddressType = AddressType::Public,
        .peerAddress = peerAddr,
        .peerAddressType = AddressType::Random,
        .ioCapability = 0x00U,
        .mitm = true,
        .secureConnections = false,
        .entropy = entA,
    };
    ble::SmpConfig pkInCfg = dispCfg;
    pkInCfg.ioCapability = 0x02U;
    pkInCfg.secureConnections = true;

    // 5. Additional edge paths: ATT Read Blob, ReportRef error, SMP unexpected PDUs / key-size / passkey /
    // releaseAllPressedKeys
    hid::HidReportSession heldKbdSess(hid::createBootKeyboardReportMap());
    (void)heldKbdSess.decodeInputReport(std::array<std::uint8_t, 8>{0x01U, 0x00U, 0x04U, 0U, 0U, 0U, 0U, 0U}, false);
    const auto relHeld = heldKbdSess.releaseAllPressedKeys();
    TEST_CHECK(relHeld.size() == 3U);

    // SDP UUID128 (sizeIdx=4) + truncated sizeIdx=5/6/7 + invalid sizeIdx
    const std::vector<std::uint8_t> sdpSize4 = {
        0x35, 24,   0x35, 22,   0x09, 0x00, 0x01, 0x35, 17,   0x1C, 0x00, 0x00, 0x11,
        0x24, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB,
    };
    hid::SdpHidInfo s4Info;
    hid::parseSdpHidAttributeList(sdpSize4, s4Info);
    hid::parseSdpHidAttributeList(std::array<std::uint8_t, 2>{0x35U, 0x01U}, s4Info);
    hid::parseSdpHidAttributeList(std::array<std::uint8_t, 2>{0x36U, 0x00U}, s4Info);
    hid::parseSdpHidAttributeList(std::array<std::uint8_t, 3>{0x37U, 0x00U, 0x01U}, s4Info);
    // mapHidUsageToEvdevCode unknown/default branches
    TEST_CHECK(!hid::mapHidUsageToEvdevCode(0xFF00U, 0x01U).has_value());
    TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageGenericDesktop, 0x99U).has_value());
    TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageKeyboard, 0x00U).has_value());
    TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageKeyboard, 0xFFFFU).has_value());
    TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageConsumer, 0xFFFFU).has_value());
    // HID Report 32-bit signed field + non-existent reportId decode
    const std::vector<std::uint8_t> field32Desc = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x30, 0x15, 0x80,
        0x25, 0x7F, 0x75, 0x20, 0x95, 0x01, 0x81, 0x06, 0xC0,
    };
    const auto f32Map = hid::parseHidReportDescriptor(field32Desc);
    hid::HidReportSession f32Sess(f32Map);
    TEST_CHECK(f32Sess.decodeInputReport(std::array<std::uint8_t, 4>{5U, 0U, 0U, 0U}, false).size() == 2U);
    TEST_CHECK(f32Sess.decodeInputReport(std::array<std::uint8_t, 5>{0U, 5U, 0U, 0U, 0U}, true).size() == 2U);
    TEST_CHECK(f32Sess.decodeInputReport(std::array<std::uint8_t, 0>{}, true).empty());
    // inferDeviceIcon gamepad branch
    const std::vector<std::string> hidUuids = {"00001812-0000-1000-8000-00805f9b34fb"};
    TEST_CHECK(hci::inferDeviceIcon(0U, 0U, hidUuids, "Xbox Gamepad") == "input-gaming");
    TEST_CHECK(hci::inferDeviceIcon(0U, 0U, hidUuids, "Keychron") == "input-keyboard");
    TEST_CHECK(hci::inferDeviceIcon(0U, 0U, hidUuids, "Trackball") == "input-mouse");

    // Mouse buttons without explicit usages (auto BTN_LEFT..BTN_8 caps) + Z-wheel
    const std::vector<std::uint8_t> implicitBtnMouse = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x05, 0x09, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02, 0xC0,
    };
    TEST_CHECK(hid::parseHidReportDescriptor(implicitBtnMouse).capabilities.hasPointer);

    // GATT ATT Read Blob (ReadRsp size == MTU triggers 0x0C Read Blob Request) + WaitReadReportRef error
    ble::GattHogpClient blobGatt;
    blobGatt.start();
    (void)blobGatt.takeActions();
    blobGatt.onPdu(std::array<std::uint8_t, 3>{0x03U, 23U, 0U}); // MTU = 23
    blobGatt.onPdu(std::array<std::uint8_t, 8>{0x11U, 6U, 0x01U, 0x00U, 0x10U, 0x00U, 0x12U, 0x18U});
    blobGatt.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x10U, 0U, 0U, 0x0AU});
    blobGatt.onPdu(
        std::array<std::uint8_t, 16>{
            0x09U, 7U, 0x02U, 0U, 0x02U, 0x03U, 0U, 0x4BU, 0x2AU, 0x04U, 0U, 0x10U, 0x05U, 0U, 0x4DU, 0x2AU
        }
    );
    blobGatt.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x08U, 0U, 0U, 0x0AU});
    (void)blobGatt.takeActions();
    std::vector<std::uint8_t> fullMtuReadRsp(23U, 0x05U);
    fullMtuReadRsp[0] = 0x0BU;
    blobGatt.onPdu(fullMtuReadRsp);
    const auto blobActs = blobGatt.takeActions();
    TEST_CHECK(blobActs.size() == 1U && std::get<ble::GattActionSendAtt>(blobActs[0]).pdu[0] == 0x0CU);
    std::vector<std::uint8_t> fullBlobCont(23U, 0x01U);
    fullBlobCont[0] = 0x0DU;
    blobGatt.onPdu(fullBlobCont);
    const auto blobContActs = blobGatt.takeActions();
    TEST_CHECK(blobContActs.size() == 1U && std::get<ble::GattActionSendAtt>(blobContActs[0]).pdu[0] == 0x0CU);
    blobGatt.onPdu(std::array<std::uint8_t, 3>{0x0DU, 0x01U, 0xC0U}); // Final short Read Blob Response
    blobGatt.onPdu(std::array<std::uint8_t, 6>{0x05U, 0x01U, 0x06U, 0x00U, 0x08U, 0x29U});
    blobGatt.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x0AU, 0x06U, 0U, 0x0AU}); // WaitReadReportRef error
    TEST_CHECK(!blobGatt.takeActions().empty());

    // SMP failure modes: maxKey < 7, providePasskey(nullopt), unexpected state opcodes, zero dist mask
    ble::SmpInitiatorSession smpErrs(pkInCfg);
    smpErrs.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x03U, 0U, 0U, 16U, 0U, 0U}); // WaitPairingRsp mismatch in Idle
    TEST_CHECK(smpErrs.isFinished());

    ble::SmpInitiatorSession smpShortKey(pkInCfg);
    smpShortKey.startPairing();
    (void)smpShortKey.takeActions();
    smpShortKey.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x03U, 0U, 0U, 5U, 0U, 0U}); // keySize 5 < 7
    TEST_CHECK(smpShortKey.isFinished());

    ble::SmpInitiatorSession smpPkNull(pkInCfg);
    smpPkNull.startPairing();
    (void)smpPkNull.takeActions();
    smpPkNull.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x00U, 0x00, 0x0D, 16U, 0x00U, 0x00U});
    (void)smpPkNull.takeActions();
    smpPkNull.onPdu(peerPkPdu);
    smpPkNull.providePasskey(std::nullopt);
    TEST_CHECK(smpPkNull.isFinished());

    ble::SmpInitiatorSession smpZeroDist(dispCfg);
    smpZeroDist.startPairing();
    (void)smpZeroDist.takeActions();
    smpZeroDist.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x03U, 0U, 0x01U, 16U, 0U, 0U});
    (void)smpZeroDist.takeActions();
    const std::array<std::uint8_t, 7> zPreq = {0x01U, 0x00U, 0x00U, 0x05U, 16U, 0x02U, 0x03U};
    const std::array<std::uint8_t, 7> zPres = {0x02U, 0x03U, 0x00U, 0x01U, 16U, 0x00U, 0x00U};
    std::array<std::uint8_t, 16> zTk{};
    std::array<std::uint8_t, 16> zNb{};
    zNb.fill(0x33U);
    const auto zCb = ble::smpC1(zTk, zNb, zPreq, zPres, 0x00U, localAddr, 0x01U, peerAddr);
    std::vector<std::uint8_t> zCbPdu(17U);
    zCbPdu[0] = 0x03U;
    std::ranges::reverse_copy(zCb, zCbPdu.begin() + 1);
    smpZeroDist.onPdu(zCbPdu);
    (void)smpZeroDist.takeActions();
    std::vector<std::uint8_t> zNbPdu(17U);
    zNbPdu[0] = 0x04U;
    std::ranges::reverse_copy(zNb, zNbPdu.begin() + 1);
    smpZeroDist.onPdu(zNbPdu);
    (void)smpZeroDist.takeActions();
    smpZeroDist.onEncryptionEnabled();
    TEST_CHECK(smpZeroDist.isFinished());

    // 6. Final wire/HID/SMP edge coverage: wrong-state PDUs, bad Confirm/DHKey, iconForAppearance 0x03C5, SDP/HID
    // truncated
    TEST_CHECK(hci::iconForAppearance(0x03C5U) == "input-tablet");
    TEST_CHECK(hci::iconForAppearance(0x03C6U) == "input-tablet");
    TEST_CHECK(hci::iconForAppearance(0x03C7U) == "input-tablet");
    TEST_CHECK(hci::iconForAppearance(0x03C8U) == "input-tablet");
    // Truncated LE subevents -> nullopt
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{0x04U, 0x3EU, 2U, 0x01U, 0U}).has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{0x04U, 0x3EU, 2U, 0x05U, 0U}).has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{0x04U, 0x3EU, 2U, 0x02U, 1U}).has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{0x04U, 0x3EU, 2U, 0x0DU, 1U}).has_value());
    TEST_CHECK(!hci::decodeHciEvent(std::array<std::uint8_t, 5>{0x04U, 0x3EU, 2U, 0x7FU, 0U}).has_value());

    // SDP malformed & truncated frames
    TEST_CHECK(
        !hid::parseSdpServiceSearchAttrResponse(std::array<std::uint8_t, 8>{0x06U, 0, 5, 0, 3, 0, 0, 0}, 5U).has_value()
    );
    TEST_CHECK(
        !hid::parseSdpServiceSearchAttrResponse(std::array<std::uint8_t, 8>{0x07U, 0, 5, 0, 2, 0, 0, 0}, 5U).has_value()
    );
    TEST_CHECK(
        !hid::parseSdpServiceSearchAttrResponse(std::array<std::uint8_t, 8>{0x07U, 0, 5, 0, 3, 0xFF, 0xFF, 0}, 5U)
             .has_value()
    );
    TEST_CHECK(!hid::parseSdpServiceSearchAttrResponse(std::array<std::uint8_t, 9>{0x07U, 0, 5, 0, 4, 0, 0, 17, 0}, 5U)
                    .has_value());

    // Wrong-state SMP PDUs & bad confirm / bad Eb checks + LESC PasskeyDisplay (rIo=0x02) + Legacy PasskeyInput
    for (const std::uint8_t opcode :
         std::array<std::uint8_t, 8>{0x0CU, 0x03U, 0x04U, 0x0DU, 0x06U, 0x07U, 0x08U, 0x09U}) {
      ble::SmpInitiatorSession wrongState(pkInCfg);
      wrongState.startPairing();
      (void)wrongState.takeActions();
      std::vector<std::uint8_t> pkt(65U, 0U);
      pkt[0] = opcode;
      wrongState.onPdu(pkt);
      if (opcode == 0x0CU || opcode == 0x03U || opcode == 0x04U || opcode == 0x0DU) {
        TEST_CHECK(wrongState.isFinished());
      }
    }

    // LESC PasskeyDisplay + wrong Eb check (0x0B fail)
    ble::SmpConfig pdCfg = pkInCfg;
    pdCfg.ioCapability = 0x04U; // KeyboardDisplay vs Responder KeyboardOnly (0x02) -> PasskeyDisplay
    ble::SmpInitiatorSession smpPd(pdCfg);
    smpPd.startPairing();
    (void)smpPd.takeActions();
    smpPd.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x02U, 0U, 0x0DU, 16U, 0U, 0U});
    (void)smpPd.takeActions();
    smpPd.onPdu(peerPkPdu);
    const auto pdDispActs = smpPd.takeActions();
    TEST_CHECK(!pdDispActs.empty());

    // Wrong confirm (0x04 fail) on LESC JustWorks
    ble::SmpConfig jwCfg = pkInCfg;
    jwCfg.mitm = false;
    jwCfg.ioCapability = 0x03U;
    ble::SmpInitiatorSession smpBadConfirm(jwCfg);
    smpBadConfirm.startPairing();
    (void)smpBadConfirm.takeActions();
    smpBadConfirm.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x03U, 0U, 0x09U, 16U, 0U, 0U});
    (void)smpBadConfirm.takeActions();
    smpBadConfirm.onPdu(peerPkPdu);
    std::vector<std::uint8_t> zeros17(17U, 0U);
    zeros17[0] = 0x03U;
    smpBadConfirm.onPdu(zeros17);
    std::vector<std::uint8_t> nbOnes17(17U, 0xFFU);
    nbOnes17[0] = 0x04U;
    smpBadConfirm.onPdu(nbOnes17);
    TEST_CHECK(smpBadConfirm.isFinished());

    // P-256 invalid keys (>= p) cover feCmp(a > b) + zero entropy fallback + edge GATT/SMP guards
    std::array<std::uint8_t, 32> ff32{};
    ff32.fill(0xFFU);
    TEST_CHECK(!ble::isValidP256PublicKey(ff32, ff32));
    std::array<std::uint8_t, 32> zero32{};
    TEST_CHECK(!ble::isValidP256PublicKey(zero32, zero32));
    TEST_CHECK(!ble::deriveP256PublicKey(zero32).has_value());
    TEST_CHECK(!ble::computeP256DhKey(zero32, ff32, ff32).has_value());
    const auto fallbackKp = ble::generateP256KeyPair(zero32);
    TEST_CHECK(ble::isValidP256PublicKey(fallbackKp.publicX, fallbackKp.publicY));
    TEST_CHECK(!ble::computeP256DhKey(zero32, fallbackKp.publicX, fallbackKp.publicY).has_value());

    // GATT skipping uninteresting service (0x1801), empty/short/unknown ATT PDUs
    ble::GattHogpClient gattEdge;
    gattEdge.onPdu(std::span<const std::uint8_t>{});
    gattEdge.onEncryptionEnabled();
    gattEdge.start();
    (void)gattEdge.takeActions();
    gattEdge.onPdu(std::array<std::uint8_t, 3>{0x03U, 23U, 0U});
    gattEdge.onPdu(std::array<std::uint8_t, 8>{0x11U, 6U, 0x01U, 0x00U, 0x02U, 0x00U, 0x01U, 0x18U});
    gattEdge.onPdu(std::array<std::uint8_t, 5>{0x01U, 0x10U, 0U, 0U, 0x0AU});
    gattEdge.onPdu(std::array<std::uint8_t, 2>{0x1BU, 0x00U}); // short notification ignored
    gattEdge.onPdu(std::array<std::uint8_t, 2>{0xFFU, 0x00U}); // unknown ATT opcode ignored
    TEST_CHECK(gattEdge.isReady());

    // SMP duplicate startPairing, Legacy bad confirm (0x04), LESC bad Eb (0x0B)
    ble::SmpInitiatorSession smpDupStart(jwCfg);
    smpDupStart.startPairing();
    smpDupStart.startPairing();
    (void)smpDupStart.takeActions();
    ble::SmpConfig legJwCfg = jwCfg;
    legJwCfg.secureConnections = false;
    ble::SmpInitiatorSession smpLegBad(legJwCfg);
    smpLegBad.startPairing();
    (void)smpLegBad.takeActions();
    smpLegBad.onPdu(std::array<std::uint8_t, 7>{0x02U, 0x03U, 0U, 0x01U, 16U, 0U, 0U});
    (void)smpLegBad.takeActions();
    smpLegBad.onPdu(zeros17);
    smpLegBad.onPdu(nbOnes17);
    TEST_CHECK(smpLegBad.isFinished());

    ble::SmpInitiatorSession smpBadEb(jwCfg);
    smpBadEb.startPairing();
    (void)smpBadEb.takeActions();
    const std::array<std::uint8_t, 7> jwPres = {0x02U, 0x03U, 0U, 0x09U, 16U, 0U, 0U};
    smpBadEb.onPdu(jwPres);
    const auto initPkA = smpBadEb.takeActions();
    const auto& initPkPdu = std::get<ble::SmpActionSendPdu>(initPkA[0]).pdu;
    std::array<std::uint8_t, 32> initPkX{};
    for (std::size_t i = 0U; i < 32U; ++i) {
      initPkX[i] = initPkPdu[32U - i];
    }
    smpBadEb.onPdu(peerPkPdu);
    std::array<std::uint8_t, 16> ebNb{};
    ebNb.fill(0x55U);
    const auto ebCb = ble::smpF4(kpB.publicX, initPkX, ebNb, 0U);
    std::vector<std::uint8_t> ebCbPdu(17U);
    ebCbPdu[0] = 0x03U;
    std::ranges::reverse_copy(ebCb, ebCbPdu.begin() + 1);
    smpBadEb.onPdu(ebCbPdu);
    (void)smpBadEb.takeActions();
    std::vector<std::uint8_t> ebNbPdu(17U);
    ebNbPdu[0] = 0x04U;
    std::ranges::reverse_copy(ebNb, ebNbPdu.begin() + 1);
    smpBadEb.onPdu(ebNbPdu);
    (void)smpBadEb.takeActions();
    std::vector<std::uint8_t> badEb(17U, 0xAAU);
    badEb[0] = 0x0DU;
    smpBadEb.onPdu(badEb);
    TEST_CHECK(smpBadEb.isFinished());

    // Boot mouse, boot keyboard (including modifier/rollover/release), empty, and unknown reportId edge cases.
    {
      const auto bootMouseMap = hid::createBootMouseReportMap();
      hid::HidReportSession mouseSess(bootMouseMap);
      TEST_CHECK(mouseSess.decodeInputReport({}, false).empty());
      const std::array<std::uint8_t, 4> mousePkt = {0x01U, 0x05U, 0xFFU, 0x01U};
      const auto mouseEvs = mouseSess.decodeInputReport(mousePkt, false);
      TEST_CHECK(!mouseEvs.empty());
      const auto mouseRel = mouseSess.releaseAllPressedKeys();
      TEST_CHECK(mouseRel.size() == 2U);
      TEST_CHECK(mouseSess.releaseAllPressedKeys().empty());

      const auto bootKbdMap = hid::createBootKeyboardReportMap();
      hid::HidReportSession kbdSess(bootKbdMap);
      const std::array<std::uint8_t, 8> rollPkt = {0x02U, 0x00U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U, 0x01U};
      const auto rollEvs = kbdSess.decodeInputReport(rollPkt, false);
      TEST_CHECK(!rollEvs.empty());
      const std::array<std::uint8_t, 8> keyPkt = {0x02U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
      const auto keyEvs = kbdSess.decodeInputReport(keyPkt, false);
      TEST_CHECK(!keyEvs.empty());
      const std::array<std::uint8_t, 8> relPkt = {0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
      const auto relEvs = kbdSess.decodeInputReport(relPkt, false);
      TEST_CHECK(relEvs.size() >= 3U);
      (void)kbdSess.decodeInputReport(keyPkt, false);
      TEST_CHECK(kbdSess.releaseAllPressedKeys().size() >= 3U);

      std::uint16_t evT = 0U;
      TEST_CHECK(!hid::mapHidUsageToEvdevCode(0xFFFFU, 1U, &evT).has_value());
      TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageGenericDesktop, 0x99U, &evT).has_value());
      TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageButton, 0U, &evT).has_value());
      TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageKeyboard, 0xFFFFU, &evT).has_value());
      TEST_CHECK(!hid::mapHidUsageToEvdevCode(hid::kUsagePageConsumer, 0x9999U, &evT).has_value());

      // Complete HID SDP record with ProtocolDescriptorList (0x0004), AdditionalProtocol (0x000D),
      // HIDDescriptorList (0x0206), and HIDBootDevice (0x020E), plus continuation request.
      const auto reqCont =
          hid::buildSdpServiceSearchAttrRequest(7U, 0x1124U, std::array<std::uint8_t, 2>{0xAAU, 0xBBU});
      TEST_CHECK(reqCont.size() > 16U);
      const std::vector<std::uint8_t> recBuf = {
          // 0x0004: seq(12){ uint8(0), seq(8){ uuid32(0x00000100), uint16(0x0011) } }
          0x09U,
          0x00U,
          0x04U,
          0x35U,
          0x0CU,
          0x08U,
          0x00U,
          0x35U,
          0x08U,
          0x1AU,
          0x00U,
          0x00U,
          0x01U,
          0x00U,
          0x09U,
          0x00U,
          0x11U,
          // 0x000D: seq(10){ seq(8){ seq(6){ uuid16(0x0100), uint16(0x0013) } } }
          0x09U,
          0x00U,
          0x0DU,
          0x35U,
          0x0AU,
          0x35U,
          0x08U,
          0x35U,
          0x06U,
          0x19U,
          0x01U,
          0x00U,
          0x09U,
          0x00U,
          0x13U,
          // 0x0201 with non-uint type (UUID16 -> readSdpUint default)
          0x09U,
          0x02U,
          0x01U,
          0x19U,
          0x12U,
          0x00U,
          // 0x0205: HIDReconnectInitiate bool(true)
          0x09U,
          0x02U,
          0x05U,
          0x28U,
          0x01U,
          // 0x0206: seq(10){ seq(8){ uint8(0x22), str(4){05,01,09,02} } }
          0x09U,
          0x02U,
          0x06U,
          0x35U,
          0x0AU,
          0x35U,
          0x08U,
          0x08U,
          0x22U,
          0x25U,
          0x04U,
          0x05U,
          0x01U,
          0x09U,
          0x02U,
          // 0x020E: bool(true)
          0x09U,
          0x02U,
          0x0EU,
          0x28U,
          0x01U,
      };
      std::vector<std::uint8_t> hidOuter = {
          0x35U,
          static_cast<std::uint8_t>(2U + recBuf.size()),
          0x35U,
          static_cast<std::uint8_t>(recBuf.size()),
      };
      hidOuter.insert(hidOuter.end(), recBuf.begin(), recBuf.end());
      hid::SdpHidInfo hidParsed;
      hid::parseSdpHidAttributeList(hidOuter, hidParsed);
      TEST_CHECK(hidParsed.hasHidRecord && hidParsed.controlPsm == 0x0011U && hidParsed.interruptPsm == 0x0013U);
      TEST_CHECK(hidParsed.reconnectInitiate && hidParsed.bootDevice && hidParsed.reportDescriptor.size() == 4U);

      // Truncated SDP containers and HID descriptors + fallback decode paths.
      hid::SdpHidInfo truncHidParsed;
      hid::parseSdpHidAttributeList(std::array<std::uint8_t, 5>{0x35U, 0x03U, 0x35U, 0x05U, 0x08U}, truncHidParsed);
      TEST_CHECK(hid::parseHidReportDescriptor(std::array<std::uint8_t, 2>{0xFEU, 0x02U}).inputReports.empty());
      TEST_CHECK(hid::parseHidReportDescriptor(std::array<std::uint8_t, 1>{0x05U}).inputReports.empty());
      TEST_CHECK(hid::parseHidReportDescriptor(std::array<std::uint8_t, 2>{0x34U, 0x38U}).inputReports.empty());

      const auto noUsageAndUnmappedMap = hid::parseHidReportDescriptor(
          std::array<std::uint8_t, 16>{
              0x75U,
              0x08U,
              0x95U,
              0x01U,
              0x81U,
              0x02U, // Variable input without Usage -> usages.empty()
              0x05U,
              0x01U,
              0x09U,
              0x99U,
              0x75U,
              0x08U,
              0x95U,
              0x01U,
              0x81U,
              0x02U, // Unmapped usage
          }
      );
      hid::HidReportSession noUsageSess(noUsageAndUnmappedMap);
      TEST_CHECK(noUsageSess.decodeInputReport(std::array<std::uint8_t, 3>{0x05U, 0x01U, 0x02U}, true).empty());
      hid::HidReportSession emptySess(hid::HidReportMap{});
      TEST_CHECK(emptySess.decodeInputReport(std::array<std::uint8_t, 2>{0x01U, 0x02U}, false).empty());

      hid::HidReportMap repIdMap;
      repIdMap.usesReportIds = true;
      hid::HidInputReportLayout repLayout;
      repLayout.reportId = 2U;
      repIdMap.inputReports.push_back(std::move(repLayout));
      hid::HidReportSession repIdSess(std::move(repIdMap));
      const std::array<std::uint8_t, 2> unknownIdPkt = {0x7FU, 0x00U};
      TEST_CHECK(repIdSess.decodeInputReport(unknownIdPkt, true).empty());
    }
  }

} // namespace

int main() {
  testBdAddrAndUuids();
  testUtf8PathsAndEnums();
  testHciBuildersAndEir();
  testHciEventDecoders();
  testCodIoCapStatusAndHcsecd();
  testBleHciBuildersAndEvents();
  testHidDescriptorAndSdp();
  testBleCryptoSmpAndGatt();
  testGattBlobErrorFlush();
  testWireCoverageExtras();
  testWireEdgeFailureCoverage();
  return 0;
}

/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/hcsecd_keys.hpp"
#include "bsdbluezd/types.hpp"
#include "tests/test_check.hpp"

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

} // namespace

int main() {
  testBdAddrAndUuids();
  testUtf8PathsAndEnums();
  testHciBuildersAndEir();
  testHciEventDecoders();
  testCodIoCapStatusAndHcsecd();
  return 0;
}

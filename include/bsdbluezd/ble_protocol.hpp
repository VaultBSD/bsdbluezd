/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace bsdbluezd::ble {

  inline constexpr std::uint16_t kL2capCidAtt = 0x0004U;
  inline constexpr std::uint16_t kL2capCidSmp = 0x0006U;

  // Deterministic AES-128 block cipher & CMAC (MSB-first 16-byte arrays per FIPS-197 / RFC 4493).
  [[nodiscard]] std::array<std::uint8_t, 16>
  aes128EncryptBlock(std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t, 16> block) noexcept;

  [[nodiscard]] std::array<std::uint8_t, 16>
  aesCmac(std::span<const std::uint8_t, 16> key, std::span<const std::uint8_t> message) noexcept;

  // Bluetooth SMP legacy crypto primitives (MSB-first canonical byte order).
  [[nodiscard]] std::array<std::uint8_t, 3>
  smpAh(std::span<const std::uint8_t, 16> irkBe, std::span<const std::uint8_t, 3> prandBe) noexcept;

  // Resolves an RPA (BdAddr MSB-first) against an IRK in HCI/SMP wire byte order (LSB-first).
  [[nodiscard]] bool resolveRpa(const BdAddr& rpa, std::span<const std::uint8_t, 16> irkLe) noexcept;

  [[nodiscard]] std::array<std::uint8_t, 16> smpC1(
      std::span<const std::uint8_t, 16> tkBe, std::span<const std::uint8_t, 16> randBe,
      std::span<const std::uint8_t, 7> preqWire, std::span<const std::uint8_t, 7> presWire, std::uint8_t iat,
      const BdAddr& ia, std::uint8_t rat, const BdAddr& ra
  ) noexcept;

  [[nodiscard]] std::array<std::uint8_t, 16> smpS1(
      std::span<const std::uint8_t, 16> tkBe, std::span<const std::uint8_t, 16> r1Be,
      std::span<const std::uint8_t, 16> r2Be
  ) noexcept;

  // LESC NIST P-256 ECDH & toolbox functions (MSB-first coordinates and keys).
  struct P256KeyPair {
    std::array<std::uint8_t, 32> privateKey{};
    std::array<std::uint8_t, 32> publicX{};
    std::array<std::uint8_t, 32> publicY{};
  };

  [[nodiscard]] std::optional<P256KeyPair> deriveP256PublicKey(std::span<const std::uint8_t, 32> privateKeyBe) noexcept;

  [[nodiscard]] P256KeyPair generateP256KeyPair(std::span<const std::uint8_t, 32> entropy);

  [[nodiscard]] bool isValidP256PublicKey(
      std::span<const std::uint8_t, 32> publicXBe, std::span<const std::uint8_t, 32> publicYBe
  ) noexcept;

  [[nodiscard]] std::optional<std::array<std::uint8_t, 32>> computeP256DhKey(
      std::span<const std::uint8_t, 32> privateKeyBe, std::span<const std::uint8_t, 32> peerPublicXBe,
      std::span<const std::uint8_t, 32> peerPublicYBe
  ) noexcept;

  [[nodiscard]] std::array<std::uint8_t, 16> smpF4(
      std::span<const std::uint8_t, 32> uBe, std::span<const std::uint8_t, 32> vBe,
      std::span<const std::uint8_t, 16> xBe, std::uint8_t z
  ) noexcept;

  struct F5Result {
    std::array<std::uint8_t, 16> macKeyBe{};
    std::array<std::uint8_t, 16> ltkBe{};
  };

  [[nodiscard]] F5Result smpF5(
      std::span<const std::uint8_t, 32> wBe, std::span<const std::uint8_t, 16> n1Be,
      std::span<const std::uint8_t, 16> n2Be, std::uint8_t a1Type, const BdAddr& a1, std::uint8_t a2Type,
      const BdAddr& a2
  ) noexcept;

  [[nodiscard]] std::array<std::uint8_t, 16> smpF6(
      std::span<const std::uint8_t, 16> wBe, std::span<const std::uint8_t, 16> n1Be,
      std::span<const std::uint8_t, 16> n2Be, std::span<const std::uint8_t, 16> rBe,
      std::span<const std::uint8_t, 3> ioCapBe, std::uint8_t a1Type, const BdAddr& a1, std::uint8_t a2Type,
      const BdAddr& a2
  ) noexcept;

  [[nodiscard]] std::uint32_t smpG2(
      std::span<const std::uint8_t, 32> uBe, std::span<const std::uint8_t, 32> vBe,
      std::span<const std::uint8_t, 16> xBe, std::span<const std::uint8_t, 16> yBe
  ) noexcept;

  struct BondingKeys {
    bool lesc = false;
    bool authenticated = false;
    bool hasLtk = false;
    std::uint8_t keySize = 16;
    std::array<std::uint8_t, 16> ltk{}; // HCI/SMP wire byte order (LSB first)
    std::uint16_t ediv = 0;
    std::uint64_t rand = 0;
    bool hasIrk = false;
    std::array<std::uint8_t, 16> irk{}; // HCI/SMP wire byte order (LSB first)
    BdAddr identityAddress{};
    AddressType identityAddressType = AddressType::Public;
  };

  struct SmpConfig {
    BdAddr localAddress{};
    AddressType localAddressType = AddressType::Public;
    BdAddr peerAddress{};
    AddressType peerAddressType = AddressType::Public;
    std::uint8_t ioCapability = 0x04U; // SMP KeyboardDisplay default
    bool mitm = false;
    bool secureConnections = true;
    std::array<std::uint8_t, 32> entropy{};
    std::array<std::uint8_t, 16> localIrk{}; // wire order
  };

  struct SmpActionSendPdu {
    std::vector<std::uint8_t> pdu;
  };
  struct SmpActionEnableEncryption {
    std::array<std::uint8_t, 16> key{}; // wire order (STK or LTK)
    std::uint64_t randomNumber = 0;
    std::uint16_t ediv = 0;
  };
  struct SmpActionAskConfirmation {
    std::uint32_t passkey = 0;
  };
  struct SmpActionAskPasskey {};
  struct SmpActionDisplayPasskey {
    std::uint32_t passkey = 0;
  };
  struct SmpActionPairingSucceeded {
    BondingKeys keys;
  };
  struct SmpActionPairingFailed {
    std::uint8_t reason = 0;
  };

  using SmpAction = std::variant<
      SmpActionSendPdu, SmpActionEnableEncryption, SmpActionAskConfirmation, SmpActionAskPasskey,
      SmpActionDisplayPasskey, SmpActionPairingSucceeded, SmpActionPairingFailed>;

  class SmpInitiatorSession {
  public:
    explicit SmpInitiatorSession(SmpConfig config);

    void startPairing();
    void onPdu(std::span<const std::uint8_t> pdu);
    void onEncryptionEnabled();
    void provideConfirmation(bool accepted);
    void providePasskey(std::optional<std::uint32_t> passkey);

    [[nodiscard]] bool isFinished() const noexcept { return m_finished; }
    [[nodiscard]] bool isWaitingForUser() const noexcept;
    [[nodiscard]] std::vector<SmpAction> takeActions();

  private:
    enum class State {
      Idle,
      WaitPairingRsp,
      WaitPublicKey,
      WaitUserInputForPhase2,
      WaitPeerConfirm,
      WaitPeerRandom,
      WaitUserNumericConfirm,
      WaitPeerDhKeyCheck,
      WaitEncryption,
      WaitKeyDist,
      Finished,
    };

    enum class Method {
      JustWorks,
      NumericComparison,
      PasskeyDisplay,
      PasskeyInput,
    };

    SmpConfig m_config;
    State m_state = State::Idle;
    Method m_method = Method::JustWorks;
    bool m_lesc = false;
    bool m_authenticated = false;
    bool m_finished = false;
    bool m_haveUserInput = false;
    std::uint8_t m_keySize = 16;
    std::uint8_t m_peerKeyDist = 0;
    std::uint8_t m_initKeyDist = 0;
    std::uint8_t m_expectedDistMask = 0;

    std::array<std::uint8_t, 7> m_preq{};
    std::array<std::uint8_t, 7> m_pres{};
    std::array<std::uint8_t, 16> m_tkBe{};
    std::array<std::uint8_t, 16> m_naBe{};
    std::array<std::uint8_t, 16> m_nbBe{};
    std::array<std::uint8_t, 16> m_peerConfirmBe{};
    std::uint8_t m_passkeyRound = 0;
    std::uint32_t m_passkey = 0;

    P256KeyPair m_localEc{};
    std::array<std::uint8_t, 32> m_peerPkXBe{};
    std::array<std::uint8_t, 32> m_peerPkYBe{};
    std::array<std::uint8_t, 32> m_dhKeyBe{};
    std::array<std::uint8_t, 16> m_macKeyBe{};
    std::array<std::uint8_t, 16> m_eaBe{};
    std::array<std::uint8_t, 16> m_ebBe{};
    BondingKeys m_keys{};

    std::vector<SmpAction> m_actions;

    void failWith(std::uint8_t reason, bool sendPdu = true);
    void emitPdu(std::vector<std::uint8_t> pdu);
    void sendPairingConfirmForRound();
    void startPhase2AfterIo();
    void finishLescCheck();
    void distributeLocalKeysAndFinish();
    [[nodiscard]] std::uint8_t currentPasskeyBitR() const noexcept;
  };

  struct GattActionSendAtt {
    std::vector<std::uint8_t> pdu;
  };
  struct GattActionNeedEncryption {};
  struct GattActionMetadataUpdated {
    std::optional<std::string> name;
    std::optional<std::uint16_t> appearance;
    std::vector<std::string> serviceUuids;
    std::optional<std::uint16_t> vendorIdSource;
    std::optional<std::uint16_t> vendorId;
    std::optional<std::uint16_t> productId;
    std::optional<std::uint16_t> productVersion;
  };
  struct GattActionReportMapReady {
    std::vector<std::uint8_t> reportMap;
  };
  struct GattActionInputReport {
    std::uint8_t reportId = 0;
    std::vector<std::uint8_t> payload;
  };
  struct GattActionBatteryLevel {
    std::uint8_t level = 0;
  };
  struct GattActionReady {};
  struct GattActionFailed {
    std::string message;
  };

  using GattAction = std::variant<
      GattActionSendAtt, GattActionNeedEncryption, GattActionMetadataUpdated, GattActionReportMapReady,
      GattActionInputReport, GattActionBatteryLevel, GattActionReady, GattActionFailed>;

  /// @brief Builds a minimal ATT server response for incoming peer-initiated ATT requests on CID 0x0004.
  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  buildAttServerReply(std::span<const std::uint8_t> pdu, std::uint16_t localMtu = 247U);

  class GattHogpClient {
  public:
    GattHogpClient() = default;

    void start();
    void onPdu(std::span<const std::uint8_t> pdu);
    void onEncryptionEnabled();

    [[nodiscard]] bool isReady() const noexcept { return m_state == State::Ready; }
    [[nodiscard]] std::vector<GattAction> takeActions();

  private:
    enum class State {
      Idle,
      WaitMtu,
      WaitPrimaryServices,
      WaitSecondaryChars,
      WaitReadValue,
      WaitFindDesc,
      WaitReadReportRef,
      WaitWriteProtocolMode,
      WaitWriteCccd,
      WaitEncryption,
      Ready,
      Failed,
    };

    struct ServiceRange {
      std::uint16_t uuid16 = 0;
      std::string uuidStr;
      std::uint16_t startHandle = 0;
      std::uint16_t endHandle = 0;
    };

    struct CharInfo {
      std::uint16_t declHandle = 0;
      std::uint16_t valueHandle = 0;
      std::uint16_t endHandle = 0;
      std::uint8_t properties = 0;
      std::uint16_t uuid16 = 0;
      std::uint16_t cccdHandle = 0;
      std::uint16_t reportRefHandle = 0;
      std::uint8_t reportId = 0;
      std::uint8_t reportType = 0;
    };

    State m_state = State::Idle;
    std::uint16_t m_mtu = 23U;
    std::uint16_t m_nextStartHandle = 0x0001U;
    std::uint16_t m_currentEndHandle = 0xFFFFU;
    std::vector<ServiceRange> m_services;
    std::vector<CharInfo> m_chars;
    std::size_t m_serviceDiscoverIdx = 0;
    std::size_t m_charOpIdx = 0;
    std::vector<std::uint16_t> m_readQueue;
    std::size_t m_readQueuePos = 0;
    std::uint16_t m_activeReadHandle = 0;
    std::vector<std::uint8_t> m_readAccum;
    std::vector<std::size_t> m_reportCharIndices;
    std::vector<std::uint16_t> m_cccdQueue;
    std::size_t m_cccdQueuePos = 0;

    std::uint16_t m_nameHandle = 0;
    std::uint16_t m_appearanceHandle = 0;
    std::uint16_t m_pnpIdHandle = 0;
    std::uint16_t m_batteryHandle = 0;
    std::uint16_t m_reportMapHandle = 0;
    std::uint16_t m_protocolModeHandle = 0;

    std::vector<std::uint8_t> m_lastSentAtt;
    State m_stateBeforeEncryption = State::Idle;
    std::vector<GattAction> m_actions;

    void sendAtt(std::vector<std::uint8_t> pdu);
    void advanceAfterServices();
    void discoverNextServiceChars();
    void advanceAfterChars();
    void queueNextRead();
    void processCompletedReadValue();
    void startNextFindDesc();
    void startNextReadReportRef();
    void startNextWriteCccd();
    void finishDiscovery();
    void handleErrorResponse(std::span<const std::uint8_t> pdu);
  };

} // namespace bsdbluezd::ble

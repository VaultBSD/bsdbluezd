/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include "bsdbluezd/hci_protocol.hpp"
#include "bsdbluezd/interfaces.hpp"
#include "bsdbluezd/types.hpp"
#include "platform/freebsd_netgraph_backend.hpp"

#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bsdbluezd::test {

  class MockNotifier final : public IEventNotifier {
  public:
    void notify(const ManagerEvent& event) override {
      const std::scoped_lock lock(m_mutex);
      m_events.push_back(event);
    }

    [[nodiscard]] std::vector<ManagerEvent> takeEvents() {
      const std::scoped_lock lock(m_mutex);
      auto out = std::move(m_events);
      m_events.clear();
      return out;
    }

    [[nodiscard]] std::size_t count() const {
      const std::scoped_lock lock(m_mutex);
      return m_events.size();
    }

  private:
    mutable std::mutex m_mutex;
    std::vector<ManagerEvent> m_events;
  };

  class MockAuthPolicy final : public IAuthPolicy {
  public:
    Result<void> authorize(std::string_view sender, std::string_view actionId) override {
      const std::scoped_lock lock(m_mutex);
      m_calls.emplace_back(std::string(sender), std::string(actionId));
      if (!m_allow) {
        return makeError(BluezError::NotAuthorized, "mock auth denied");
      }
      return {};
    }

    void setAllow(bool allow) {
      const std::scoped_lock lock(m_mutex);
      m_allow = allow;
    }

  private:
    mutable std::mutex m_mutex;
    bool m_allow = true;
    std::vector<std::pair<std::string, std::string>> m_calls;
  };

  class MockAgentClient final : public IAgentClient {
  public:
    void request(const AgentRegistration& agent, const PairingRequest& req, ReplyCallback cb) override {
      {
        const std::scoped_lock lock(m_mutex);
        m_requests.push_back(req);
        m_lastAgent = agent;
      }
      if (m_autoReply && cb) {
        cb(m_nextReply);
      } else {
        const std::scoped_lock lock(m_mutex);
        m_pendingCallback = std::move(cb);
      }
    }

    void cancel(const AgentRegistration& agent) override {
      const std::scoped_lock lock(m_mutex);
      m_canceled.push_back(agent.objectPath);
    }

    void release(const AgentRegistration& agent) override {
      const std::scoped_lock lock(m_mutex);
      m_released.push_back(agent.objectPath);
    }

    void setAutoReply(bool autoReply, PairingReply reply) {
      const std::scoped_lock lock(m_mutex);
      m_autoReply = autoReply;
      m_nextReply = std::move(reply);
    }

    void deliverPendingReply(const PairingReply& reply) {
      ReplyCallback cb;
      {
        const std::scoped_lock lock(m_mutex);
        cb = std::move(m_pendingCallback);
      }
      if (cb) {
        cb(reply);
      }
    }

    [[nodiscard]] std::size_t requestCount() const {
      const std::scoped_lock lock(m_mutex);
      return m_requests.size();
    }

    [[nodiscard]] AgentRegistration lastAgent() const {
      const std::scoped_lock lock(m_mutex);
      return m_lastAgent;
    }

    [[nodiscard]] std::vector<std::string> canceledAgents() const {
      const std::scoped_lock lock(m_mutex);
      return m_canceled;
    }

  private:
    mutable std::mutex m_mutex;
    bool m_autoReply = true;
    PairingReply m_nextReply{.accepted = true, .pinCode = "0000", .passkey = 123456};
    AgentRegistration m_lastAgent;
    std::vector<PairingRequest> m_requests;
    std::vector<std::string> m_canceled;
    std::vector<std::string> m_released;
    ReplyCallback m_pendingCallback;
  };

  class MockAdapterBackend final : public IAdapterBackend {
  public:
    Result<std::vector<AdapterInfo>> enumerateAdapters() override {
      const std::scoped_lock lock(m_mutex);
      if (m_failEnumerate) {
        return makeError(BluezError::Failed, "enumerate failed");
      }
      return m_adapters;
    }

    Result<void> openAdapter(std::string_view adapterId) override {
      const std::scoped_lock lock(m_mutex);
      m_openIds.emplace_back(adapterId);
      return {};
    }

    void closeAdapter(std::string_view adapterId) override {
      const std::scoped_lock lock(m_mutex);
      m_closedIds.emplace_back(adapterId);
    }

    Result<void> setPowered(std::string_view /*adapterId*/, bool powered) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "setPowered error");
      }
      m_poweredCalls.push_back(powered);
      return {};
    }

    Result<void> setDiscoverable(std::string_view /*adapterId*/, bool discoverable) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "setDiscoverable error");
      }
      m_discoverableCalls.push_back(discoverable);
      return {};
    }

    Result<void> setPairable(std::string_view /*adapterId*/, bool pairable) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "setPairable error");
      }
      m_pairableCalls.push_back(pairable);
      return {};
    }

    Result<void> setLocalName(std::string_view /*adapterId*/, std::string_view alias) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "setLocalName error");
      }
      m_namesSet.emplace_back(alias);
      return {};
    }

    Result<void> startDiscovery(std::string_view /*adapterId*/) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "startDiscovery error");
      }
      ++m_startDiscoveryCount;
      return {};
    }

    Result<void> stopDiscovery(std::string_view /*adapterId*/) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "stopDiscovery error");
      }
      ++m_stopDiscoveryCount;
      m_callSequence.emplace_back("stopDiscovery");
      return {};
    }

    Result<void> connectDevice(std::string_view /*adapterId*/, const BdAddr& addr) override {
      const std::scoped_lock lock(m_mutex);
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::ConnectionAttemptFailed, "connect failed");
      }
      m_connectedAddrs.push_back(addr);
      m_callSequence.emplace_back("connectDevice");
      return {};
    }

    void cancelConnect(std::string_view /*adapterId*/, const BdAddr& addr) override {
      const std::scoped_lock lock(m_mutex);
      m_canceledConnects.push_back(addr);
      m_l2capHolds.erase(addr.toString());
    }

    Result<void> disconnectDevice(std::string_view /*adapterId*/, std::uint16_t handle) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "disconnect failed");
      }
      m_disconnectedHandles.push_back(handle);
      m_callSequence.emplace_back("disconnect");
      return {};
    }

    Result<void> pairDevice(std::string_view /*adapterId*/, const BdAddr& addr) override {
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::AuthenticationFailed, "pair failed");
      }
      m_pairedAddrs.push_back(addr);
      m_callSequence.emplace_back("pairDevice");
      return {};
    }

    Result<void> cancelPairing(std::string_view /*adapterId*/, const BdAddr& addr) override {
      m_canceledPairing.push_back(addr);
      return {};
    }

    Result<void> sendHciCommand(std::string_view /*adapterId*/, std::span<const std::uint8_t> pkt) override {
      const std::scoped_lock lock(m_mutex);
      m_sentCommands.emplace_back(pkt.begin(), pkt.end());
      return {};
    }

    std::vector<std::string> querySdpUuids(std::string_view /*adapterId*/, const BdAddr& /*addr*/) override {
      return m_sdpUuids;
    }

    Result<void>
    setAudioSession(std::string_view /*adapterId*/, const BdAddr& addr, const AudioSessionRequest& request) override {
      const std::scoped_lock lock(m_mutex);
      if (m_failAudioSession || m_failNextOp) {
        m_failAudioSession = false;
        m_failNextOp = false;
        return makeError(BluezError::Failed, "setAudioSession failed");
      }
      m_audioStarts.emplace_back(addr, request);
      m_callSequence.emplace_back("setAudioSession");
      return {};
    }

    Result<void>
    switchAudioCodec(std::string_view /*adapterId*/, const BdAddr& addr, const AudioSessionRequest& request) override {
      const std::scoped_lock lock(m_mutex);
      if (m_failNextOp) {
        m_failNextOp = false;
        return makeError(BluezError::Failed, "switchAudioCodec failed");
      }
      m_codecSwitches.emplace_back(addr, request);
      m_callSequence.emplace_back("switchAudioCodec");
      return {};
    }

    void stopAudioSession(std::string_view /*adapterId*/, const BdAddr& addr) override {
      const std::scoped_lock lock(m_mutex);
      m_audioStops.push_back(addr);
      m_callSequence.emplace_back("stopAudio");
    }

    std::optional<AudioRuntimeStatus> queryAudioStatus(std::string_view adapterId) override {
      const std::scoped_lock lock(m_mutex);
      if (const auto it = m_audioStatusByAdapter.find(std::string(adapterId)); it != m_audioStatusByAdapter.end()) {
        return it->second;
      }
      return m_audioStatus;
    }

    bool hasL2capHold(std::string_view /*adapterId*/, const BdAddr& addr) const noexcept override {
      const std::scoped_lock lock(m_mutex);
      return m_l2capHolds.contains(addr.toString());
    }

    std::vector<int> eventFileDescriptors() const override { return {}; }
    Result<void> processEvents(int /*fd*/) override { return {}; }
    void setEventCallback(HciEventCallback callback) override { m_callback = std::move(callback); }

    mutable std::mutex m_mutex;
    std::vector<AdapterInfo> m_adapters;
    bool m_failEnumerate = false;
    bool m_failNextOp = false;
    bool m_failAudioSession = false;
    std::vector<std::string> m_openIds;
    std::vector<std::string> m_closedIds;
    std::vector<bool> m_poweredCalls;
    std::vector<bool> m_discoverableCalls;
    std::vector<bool> m_pairableCalls;
    std::vector<std::string> m_namesSet;
    int m_startDiscoveryCount = 0;
    int m_stopDiscoveryCount = 0;
    std::vector<BdAddr> m_connectedAddrs;
    std::vector<BdAddr> m_canceledConnects;
    std::vector<std::uint16_t> m_disconnectedHandles;
    std::vector<BdAddr> m_pairedAddrs;
    std::vector<BdAddr> m_canceledPairing;
    std::vector<std::vector<std::uint8_t>> m_sentCommands;
    std::vector<std::string> m_sdpUuids;
    std::vector<std::pair<BdAddr, AudioSessionRequest>> m_audioStarts;
    std::vector<std::pair<BdAddr, AudioSessionRequest>> m_codecSwitches;
    std::vector<BdAddr> m_audioStops;
    std::optional<AudioRuntimeStatus> m_audioStatus;
    std::map<std::string, AudioRuntimeStatus> m_audioStatusByAdapter;
    std::map<std::string, bool> m_l2capHolds;
    std::vector<std::string> m_callSequence;
    HciEventCallback m_callback;
  };

} // namespace bsdbluezd::test

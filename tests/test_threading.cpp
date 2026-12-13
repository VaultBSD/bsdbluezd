/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "tests/mock_backend.hpp"
#include "tests/test_check.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <tuple>
#include <vector>

int main() {
  using namespace bsdbluezd;

  test::MockAdapterBackend backend;
  MemoryDeviceStore store;
  AgentRegistry agents;
  test::MockAgentClient agentClient;
  test::MockNotifier notifier;

  backend.m_adapters.push_back(
      AdapterInfo{
          .id = "hci0",
          .netgraphNode = "ubt0hci",
          .address = *BdAddr::parse("B0:60:88:AE:1B:C1"),
          .name = "tsan-adapter",
          .powered = true,
      }
  );

  BluetoothManager mgr(backend, store, agents, agentClient, notifier);
  TEST_CHECK(mgr.initialize(0U).has_value());

  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  threads.reserve(6U);

  // Snapshot reader threads
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      while (!stop.load(std::memory_order_relaxed)) {
        const auto s = mgr.snapshot();
        TEST_CHECK(s.adapters.size() == 1U);
        std::this_thread::yield();
      }
    });
  }

  // Inquiry & name updater threads
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        BdAddr addr{};
        addr.bytes = {0xAA,
                      0xBB,
                      0xCC,
                      static_cast<std::uint8_t>(t),
                      static_cast<std::uint8_t>(static_cast<unsigned int>(i) & 0x0FU),
                      0x01};
        mgr.handleHciEvent(
            "hci0",
            hci::EvtInquiryResult{
                .entries = {hci::DiscoveryEntry{
                    .address = addr,
                    .deviceClass = 0x200404U,
                    .rssi = static_cast<std::int8_t>(-40 - (i % 30)),
                }}
            }
        );
      }
    });
  }

  // Agent registry mutator thread
  threads.emplace_back([&] {
    for (int i = 0; i < 100; ++i) {
      const std::string sender = ":1." + std::to_string(i);
      const std::string path = "/org/test/Agent" + std::to_string(i);
      std::ignore = agents.registerAgent(sender, path, "DisplayYesNo");
      std::ignore = agents.selectAgent(sender);
      agents.onBusOwnerVanished(sender);
    }
  });

  // Timer tick thread
  threads.emplace_back([&] {
    for (std::uint64_t ms = 1000U; ms < 50000U; ms += 500U) {
      mgr.tick(ms);
    }
  });

  for (std::size_t idx = 2U; idx < threads.size(); ++idx) {
    threads[idx].join();
  }
  stop.store(true, std::memory_order_relaxed);
  threads[0].join();
  threads[1].join();

  return 0;
}

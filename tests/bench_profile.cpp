/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/hci_protocol.hpp"
#include "core/agent_registry.hpp"
#include "core/bluetooth_manager.hpp"
#include "core/device_store.hpp"
#include "tests/mock_backend.hpp"
#include "tests/test_check.hpp"

#include <CLI/CLI.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <vector>

int main(int argc, char** argv) {
  using namespace bsdbluezd;

  bool quick = false;
  int iterations = 50000;
  CLI::App app("bsdbluezd daemon benchmark suite", "bench_profile");
  app.add_flag("--quick", quick, "Run reduced iteration count (5000 iterations)");
  app.add_option("--iterations", iterations, "Override benchmark iteration count")->check(CLI::PositiveNumber);
  try {
    app.parse(argc, argv);
  } catch (const CLI::ParseError& ex) {
    return app.exit(ex);
  }
  const int kIterations = quick ? 5000 : iterations;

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
          .name = "bench-hci0",
          .powered = true,
      }
  );

  BluetoothManager mgr(backend, store, agents, agentClient, notifier);
  TEST_CHECK(mgr.initialize(0U).has_value());

  const std::vector<std::uint8_t> eirPkt = {
      0x04, 0x2F, 29,   0x01, 0x90, 0xF8, 0x1E, 0x70, 0x12,
      0x6C, 0x01, 0x00, 0x14, 0x04, 0x24, 0x00, 0x00, static_cast<std::uint8_t>(-42),
      0x08, 0x09, 'A',  'i',  'r',  'P',  'o',  'd',  's',
      0x03, 0x03, 0x1E, 0x11, 0x00,
  };

  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kIterations; ++i) {
    const auto decoded = hci::decodeHciEvent(eirPkt);
    TEST_CHECK(decoded.has_value());
    mgr.handleHciEvent("hci0", *decoded);
    if ((static_cast<unsigned>(i) & 0xFFU) == 0U) {
      const auto snap = mgr.snapshot();
      TEST_CHECK(!snap.adapters.empty());
      std::ignore = notifier.takeEvents();
    }
  }
  const auto end = std::chrono::steady_clock::now();
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
  const double nsPerIter = (static_cast<double>(us) * 1000.0) / static_cast<double>(kIterations);

  std::printf(
      "bench_profile: %d iterations in %.2f ms (%.1f ns/iter)\n", kIterations, static_cast<double>(us) / 1000.0,
      nsPerIter
  );
  return 0;
}

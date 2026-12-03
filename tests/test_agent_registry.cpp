/* SPDX-License-Identifier: BSD-3-Clause */
#include "core/agent_registry.hpp"
#include "tests/test_check.hpp"

int main() {
  using namespace bsdbluezd;

  AgentRegistry reg;

  // Invalid inputs
  TEST_CHECK(!reg.registerAgent("", "/org/a", "DisplayYesNo").has_value());
  TEST_CHECK(!reg.registerAgent(":1.1", "invalid", "DisplayYesNo").has_value());
  TEST_CHECK(!reg.registerAgent(":1.1", "/org/a", "BadCap").has_value());
  TEST_CHECK(reg.unregisterAgent(":1.1", "invalid").error().code == BluezError::InvalidArguments);
  TEST_CHECK(reg.unregisterAgent(":1.1", "/missing").error().code == BluezError::DoesNotExist);
  TEST_CHECK(reg.requestDefaultAgent("invalid").error().code == BluezError::InvalidArguments);
  TEST_CHECK(reg.unregisterProfile(":1.1", "invalid").error().code == BluezError::InvalidArguments);

  // Register first -> automatically default
  TEST_CHECK(reg.registerAgent(":1.1", "/org/noctalia/BluetoothAgent", "KeyboardDisplay").has_value());
  TEST_CHECK(
      reg.registerAgent(":1.1", "/org/noctalia/BluetoothAgent", "KeyboardDisplay").error().code
      == BluezError::AlreadyExists
  );

  // Register second & promote to default & test unregister fallback to remaining agent
  TEST_CHECK(reg.registerAgent(":1.2", "/org/other/Agent", "DisplayOnly").has_value());
  TEST_CHECK(reg.selectAgent()->objectPath == "/org/noctalia/BluetoothAgent");
  TEST_CHECK(reg.requestDefaultAgent("/org/other/Agent").has_value());
  TEST_CHECK(reg.selectAgent()->objectPath == "/org/other/Agent");
  TEST_CHECK(reg.requestDefaultAgent("/missing").error().code == BluezError::DoesNotExist);

  // Hint selection & ownership checks
  TEST_CHECK(reg.selectAgent(":1.1")->objectPath == "/org/noctalia/BluetoothAgent");
  TEST_CHECK(reg.selectAgent(":1.99")->objectPath == "/org/other/Agent");
  TEST_CHECK(reg.unregisterAgent(":1.99", "/org/other/Agent").error().code == BluezError::NotAuthorized);
  TEST_CHECK(reg.unregisterAgent(":1.2", "/org/other/Agent").has_value());
  TEST_CHECK(reg.selectAgent()->objectPath == "/org/noctalia/BluetoothAgent");
  TEST_CHECK(reg.listAgents().size() == 1U);

  // Profile registration validation & unregister & cleanup on bus owner disconnect
  ProfileRegistration prof{};
  TEST_CHECK(!reg.registerProfile(prof).has_value()); // empty owner
  prof.ownerBusName = ":1.1";
  prof.objectPath = "bad";
  TEST_CHECK(!reg.registerProfile(prof).has_value()); // invalid object path
  prof.objectPath = "/org/noctalia/HfpProfile";
  prof.uuid = "not-a-uuid";
  TEST_CHECK(!reg.registerProfile(prof).has_value()); // invalid UUID

  prof.uuid = "111e";
  prof.name = "HFP AG";
  TEST_CHECK(reg.registerProfile(prof).has_value());
  TEST_CHECK(reg.registerProfile(prof).error().code == BluezError::AlreadyExists);
  TEST_CHECK(reg.listProfiles().size() == 1U);
  TEST_CHECK(reg.listProfiles().front().uuid == "0000111e-0000-1000-8000-00805f9b34fb");

  TEST_CHECK(reg.unregisterProfile(":1.1", "/missing").error().code == BluezError::DoesNotExist);
  TEST_CHECK(reg.unregisterProfile(":1.99", "/org/noctalia/HfpProfile").error().code == BluezError::NotAuthorized);
  TEST_CHECK(reg.unregisterProfile(":1.1", "/org/noctalia/HfpProfile").has_value());
  TEST_CHECK(reg.registerProfile(prof).has_value());

  reg.onBusOwnerVanished("");
  TEST_CHECK(reg.listAgents().size() == 1U);
  // Register a non-default second agent, then vanish the default owner so second is promoted to default
  TEST_CHECK(reg.registerAgent(":1.3", "/org/promoted/Agent", "NoInputNoOutput").has_value());
  reg.onBusOwnerVanished(":1.1");
  TEST_CHECK(reg.listAgents().size() == 1U);
  TEST_CHECK(reg.selectAgent()->objectPath == "/org/promoted/Agent");
  TEST_CHECK(reg.listProfiles().empty());
  reg.onBusOwnerVanished(":1.3");
  TEST_CHECK(reg.listAgents().empty());
  TEST_CHECK(!reg.selectAgent().has_value());

  return 0;
}

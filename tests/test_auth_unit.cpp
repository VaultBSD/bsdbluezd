/* SPDX-License-Identifier: BSD-3-Clause */
#include "bsdbluezd/types.hpp"
#include "dbus/dbus_auth.hpp"
#include "tests/test_check.hpp"

#include <optional>
#include <tuple>
#include <unistd.h>

int main() {
  using namespace bsdbluezd;

  TEST_CHECK(checkUidAuth(AuthMode::None, std::nullopt));
  TEST_CHECK(checkUidAuth(AuthMode::Root, 0U));
  TEST_CHECK(!checkUidAuth(AuthMode::Root, 1000U));
  TEST_CHECK(!checkUidAuth(AuthMode::Root, std::nullopt));
  TEST_CHECK(checkUidAuth(AuthMode::Wheel, 0U));
  TEST_CHECK(!checkUidAuth(AuthMode::Polkit, 1000U));
  TEST_CHECK(uidInPrivilegedGroups(0U));
  TEST_CHECK(!uidInPrivilegedGroups(0xFFFFFFFEU));
  std::ignore = uidInPrivilegedGroups(::geteuid());
  TEST_CHECK(!querySenderUid(nullptr, "").has_value());

  DbusAuthPolicy nonePolicy(nullptr, AuthMode::None);
  TEST_CHECK(nonePolicy.authorize(":1.1", kActionAdapterControl).has_value());

  DbusAuthPolicy rootPolicy(nullptr, AuthMode::Root);
  TEST_CHECK(!rootPolicy.authorize(":1.1", kActionAdapterControl).has_value());
  TEST_CHECK(!rootPolicy.authorize("", kActionAdapterControl).has_value());

  return 0;
}

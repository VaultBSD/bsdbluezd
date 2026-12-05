/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace bsdbluezd::dbus {

  [[nodiscard]] std::string rootIntrospectionXml();
  [[nodiscard]] std::string bluezRootIntrospectionXml(const std::vector<std::string>& adapterNames);
  [[nodiscard]] std::string adapterIntrospectionXml(const std::vector<std::string>& deviceComponents);
  [[nodiscard]] std::string deviceIntrospectionXml(bool withBattery, bool withAudio = false);

} // namespace bsdbluezd::dbus

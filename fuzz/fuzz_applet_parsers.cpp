/* SPDX-License-Identifier: BSD-3-Clause */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

import bsdbluez.applet.types;
import bsdbluez.applet.model;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using namespace bsdbluez::applet;
  if (size == 0U) {
    return 0;
  }

  const std::string_view sv(reinterpret_cast<const char*>(data), size);
  std::ignore = isValidObjectPath(sv);
  const auto maxLen = static_cast<std::size_t>(data[0] % 129U);
  const std::string sanitized = sanitizeDisplayText(sv, maxLen);
  const std::string sanitizedFull = sanitizeDisplayText(sv, 128U);
  const std::uint32_t devClass = size >= 4U ? (static_cast<std::uint32_t>(data[1])
                                               | (static_cast<std::uint32_t>(data[2]) << 8U)
                                               | (static_cast<std::uint32_t>(data[3]) << 16U))
                                            : 0U;
  DeviceSnapshot dev{
      .path = (data[0] & 16U) != 0U ? std::string("/org/bluez/hci0/dev_11_22_33_44_55_66") : sanitizedFull,
      .adapterPath = "/org/bluez/hci0",
      .address = "11:22:33:44:55:66",
      .name = sanitized,
      .alias = (data[0] & 32U) != 0U ? std::string(sv.substr(0U, size / 2U)) : std::string(),
      .icon = (data[0] & 64U) != 0U ? sanitizedFull : std::string(),
      .deviceClass = devClass,
      .paired = (data[0] & 1U) != 0U,
      .connected = (data[0] & 2U) != 0U,
      .rssi = static_cast<std::int16_t>(static_cast<std::int8_t>(data[0])),
      .batteryPct = data[0],
  };
  std::ignore = displayNameForDevice(dev);
  std::ignore = formatRssiLabel(dev.rssi);
  std::ignore = formatBatteryLabel(dev.batteryPct);
  std::ignore = iconNameForDevice(dev.icon, dev.deviceClass);

  // Fuzz CLI parser with NUL-delimited argument list bounded to 16 args.
  std::vector<std::string> argBufs;
  argBufs.emplace_back("bsdbluez-applet");
  std::size_t start = 0U;
  while (start < size && argBufs.size() < 16U) {
    const std::size_t nul = sv.find('\0', start);
    const std::size_t end = nul == std::string_view::npos ? size : nul;
    argBufs.emplace_back(sv.substr(start, end - start));
    start = (nul == std::string_view::npos) ? size : (nul + 1U);
  }
  std::vector<const char*> ptrs;
  ptrs.reserve(argBufs.size());
  for (const auto& s : argBufs) {
    ptrs.push_back(s.c_str());
  }
  std::ignore = parseAppletArgs(ptrs);

  // Fuzz AppletStateModel transitions driven by fuzz stream.
  AppletStateModel model;
  model.setDaemonAvailable(true);
  model.setAdapters({
      AdapterSnapshot{
          .path = "/org/bluez/hci0",
          .address = "AA:BB:CC:DD:EE:FF",
          .name = sanitizedFull,
          .alias = sanitizedFull,
          .powered = (data[0] & 4U) != 0U,
          .discovering = (data[0] & 8U) != 0U,
      },
      AdapterSnapshot{
          .path = "/org/bluez/hci1",
          .address = "00:11:22:33:44:55",
          .powered = (data[0] & 128U) != 0U,
      },
  });
  model.selectAdapter((data[0] & 128U) != 0U ? "/org/bluez/hci1" : "/org/bluez/hci0");
  model.setDevices({dev});
  model.upsertDevice(dev);
  model.setStatusBanner(sanitizedFull, (data[0] & 1U) != 0U);
  std::ignore = filterDevices(model.allDevices(), sanitized, (data[0] & 4U) != 0U);
  std::ignore = model.tooltipTitle();
  std::ignore = model.tooltipBody();
  std::ignore = model.resolveMenuAction(static_cast<std::int32_t>(data[0]));
  model.removeDevice(dev.path);
  model.removeAdapter("/org/bluez/hci1");
  model.setDaemonAvailable(false);
  return 0;
}

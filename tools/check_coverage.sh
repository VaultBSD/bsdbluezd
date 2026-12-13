#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-cov}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
PROFRAW_DIR="${BUILD_DIR}/profraw"
MIN_LINE_PCT="${MIN_LINE_PCT:-95.0}"

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${PROFRAW_DIR}"

CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dcoverage=true -Doptimization=0 -Ddebug=true
ninja -C "${BUILD_DIR}"
LLVM_PROFILE_FILE="${PROFRAW_DIR}/%p-%m.profraw" meson test -C "${BUILD_DIR}" --print-errorlogs

PROFDATA="${BUILD_DIR}/coverage.profdata"
llvm-profdata merge -sparse "${PROFRAW_DIR}"/*.profraw -o "${PROFDATA}"

FIRST_OBJ="${BUILD_DIR}/tests/test_dbus_integration"
OBJECTS=(
  "-object=${BUILD_DIR}/tests/test_msan_wire"
  "-object=${BUILD_DIR}/tests/test_config"
  "-object=${BUILD_DIR}/tests/test_device_store"
  "-object=${BUILD_DIR}/tests/test_agent_registry"
  "-object=${BUILD_DIR}/tests/test_sdp_server"
  "-object=${BUILD_DIR}/tests/test_manager"
  "-object=${BUILD_DIR}/tests/test_threading"
  "-object=${BUILD_DIR}/tests/test_devd_sandbox"
  "-object=${BUILD_DIR}/tests/test_auth_unit"
  "-object=${BUILD_DIR}/tests/bench_profile"
)

SOURCES=(
  "${ROOT_DIR}/src/core/types.cpp"
  "${ROOT_DIR}/src/core/hci_protocol.cpp"
  "${ROOT_DIR}/src/core/hcsecd_keys.cpp"
  "${ROOT_DIR}/src/core/hid_report.cpp"
  "${ROOT_DIR}/src/core/ble_protocol.cpp"
  "${ROOT_DIR}/src/core/config.cpp"
  "${ROOT_DIR}/src/core/device_store.cpp"
  "${ROOT_DIR}/src/core/agent_registry.cpp"
  "${ROOT_DIR}/src/core/sdp_server.cpp"
  "${ROOT_DIR}/src/core/bluetooth_manager.cpp"
  "${ROOT_DIR}/src/dbus/dbus_auth.cpp"
  "${ROOT_DIR}/src/dbus/dbus_codec.cpp"
  "${ROOT_DIR}/src/dbus/introspect.cpp"
  "${ROOT_DIR}/src/dbus/dbus_agent_client.cpp"
  "${ROOT_DIR}/src/dbus/dbus_service.cpp"
  "${ROOT_DIR}/src/platform/devd_monitor.cpp"
  "${ROOT_DIR}/src/platform/sandbox.cpp"
  "${ROOT_DIR}/src/platform/freebsd_netgraph_backend.cpp"
)

REPORT=$(llvm-cov report \
  -instr-profile="${PROFDATA}" \
  "${FIRST_OBJ}" \
  "${OBJECTS[@]}" \
  "${SOURCES[@]}")

printf '%s\n' "${REPORT}" | tee "${BUILD_DIR}/coverage-report.txt"

SUMMARY_JSON="${BUILD_DIR}/coverage-summary.json"
llvm-cov export \
  --summary-only \
  -instr-profile="${PROFDATA}" \
  "${FIRST_OBJ}" \
  "${OBJECTS[@]}" \
  "${SOURCES[@]}" > "${SUMMARY_JSON}"

python3 - "${SUMMARY_JSON}" "${MIN_LINE_PCT}" <<'PYEOF'
import json
import sys

summary_path = sys.argv[1]
min_pct = float(sys.argv[2])
data = json.load(open(summary_path, encoding="utf-8"))
totals = data["data"][0]["totals"]
lines_pct = float(totals["lines"]["percent"])
funcs_pct = float(totals["functions"]["percent"])
regions_pct = float(totals["regions"]["percent"])
print(
    f"Coverage summary -> lines: {lines_pct:.2f}% "
    f"({totals['lines']['covered']}/{totals['lines']['count']}), "
    f"functions: {funcs_pct:.2f}%, regions: {regions_pct:.2f}% "
    f"(required lines >= {min_pct:.2f}%)"
)
if lines_pct < min_pct:
    sys.exit(1)
PYEOF

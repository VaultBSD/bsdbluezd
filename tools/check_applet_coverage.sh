#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-cov-applet}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
PROFRAW_DIR="${BUILD_DIR}/profraw"
MIN_LINE_PCT="${MIN_LINE_PCT:-95.1}"

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${PROFRAW_DIR}"

CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dapplet=true -Dcoverage=true -Dtests=true -Doptimization=0 -Ddebug=true
ninja -C "${BUILD_DIR}"
QT_QPA_PLATFORM=offscreen LLVM_PROFILE_FILE="${PROFRAW_DIR}/%p-%m.profraw" \
  meson test -C "${BUILD_DIR}" --no-suite bench --print-errorlogs

PROFDATA="${BUILD_DIR}/applet-coverage.profdata"
llvm-profdata merge -sparse "${PROFRAW_DIR}"/*.profraw -o "${PROFDATA}"

FIRST_OBJ="${BUILD_DIR}/applet/tests/test_applet_ui"
OBJECTS=(
  "-object=${BUILD_DIR}/applet/tests/test_applet_model"
  "-object=${BUILD_DIR}/applet/tests/test_applet_dbus"
  "-object=${BUILD_DIR}/applet/bsdbluez-applet"
)

mapfile -t SOURCES < <(find "${ROOT_DIR}/applet/src" -type f \( -name '*.cpp' -o -name '*.cppm' \) | sort)

REPORT=$(llvm-cov report \
  -instr-profile="${PROFDATA}" \
  "${FIRST_OBJ}" \
  "${OBJECTS[@]}" \
  "${SOURCES[@]}")

printf '%s\n' "${REPORT}" | tee "${BUILD_DIR}/applet-coverage-report.txt"

SUMMARY_JSON="${BUILD_DIR}/applet-coverage-summary.json"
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
    f"Applet coverage summary -> lines: {lines_pct:.2f}% "
    f"({totals['lines']['covered']}/{totals['lines']['count']}), "
    f"functions: {funcs_pct:.2f}%, regions: {regions_pct:.2f}% "
    f"(required lines >= {min_pct:.2f}%)"
)
if lines_pct < min_pct:
    sys.exit(1)
PYEOF

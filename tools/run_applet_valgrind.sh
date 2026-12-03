#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-applet-vg}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
OUT_DIR="${BUILD_DIR}/valgrind-reports"

CUR_NOFILE=$(ulimit -n 2>/dev/null || echo "")
if [[ "${CUR_NOFILE}" =~ ^[0-9]+$ ]] && [[ "${CUR_NOFILE}" -gt 65536 ]]; then
  ulimit -n 65536
fi

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${OUT_DIR}"

CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dapplet=true -Dtests=true -Doptimization=2 -Ddebug=true
ninja -C "${BUILD_DIR}"

echo "=== Valgrind Memcheck: test_applet_model ==="
if ! valgrind \
  --tool=memcheck \
  --leak-check=full \
  --show-leak-kinds=definite,indirect,possible \
  --errors-for-leak-kinds=definite,indirect \
  --track-origins=yes \
  --error-exitcode=1 \
  "${BUILD_DIR}/applet/tests/test_applet_model" > "${OUT_DIR}/test_applet_model.memcheck.log" 2>&1; then
  cat "${OUT_DIR}/test_applet_model.memcheck.log" >&2
  exit 1
fi
tail -n 12 "${OUT_DIR}/test_applet_model.memcheck.log"

echo "=== Valgrind Callgrind CPU profiling: bench_applet --quick ==="
QT_QPA_PLATFORM=offscreen valgrind \
  --tool=callgrind \
  --callgrind-out-file="${OUT_DIR}/applet.callgrind.out" \
  "${BUILD_DIR}/applet/tests/bench_applet" --quick
callgrind_annotate --auto=no "${OUT_DIR}/applet.callgrind.out" > "${OUT_DIR}/applet.callgrind.full.txt"
head -n 45 "${OUT_DIR}/applet.callgrind.full.txt" | tee "${OUT_DIR}/applet.callgrind.txt"

echo "=== Valgrind Massif heap profiling: bench_applet --quick ==="
QT_QPA_PLATFORM=offscreen valgrind \
  --tool=massif \
  --massif-out-file="${OUT_DIR}/applet.massif.out" \
  "${BUILD_DIR}/applet/tests/bench_applet" --quick
ms_print "${OUT_DIR}/applet.massif.out" > "${OUT_DIR}/applet.massif.full.txt"
head -n 45 "${OUT_DIR}/applet.massif.full.txt" | tee "${OUT_DIR}/applet.massif.txt"

echo "Applet Valgrind Memcheck, Callgrind, and Massif profiling completed cleanly!"

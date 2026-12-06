#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-valgrind}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
OUT_DIR="${BUILD_DIR}/valgrind-reports"

# Containers with huge NOFILE soft limits make Valgrind's fd table allocation slow/huge.
CUR_NOFILE=$(ulimit -n 2>/dev/null || echo "")
if [[ "${CUR_NOFILE}" =~ ^[0-9]+$ ]] && [[ "${CUR_NOFILE}" -gt 65536 ]]; then
  ulimit -n 65536
fi

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${OUT_DIR}"

CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" -Doptimization=2 -Ddebug=true
ninja -C "${BUILD_DIR}"

MEMCHECK_BINS=(
  "${BUILD_DIR}/tests/test_msan_wire"
  "${BUILD_DIR}/tests/test_config"
  "${BUILD_DIR}/tests/test_device_store"
  "${BUILD_DIR}/tests/test_agent_registry"
  "${BUILD_DIR}/tests/test_sdp_server"
  "${BUILD_DIR}/tests/test_manager"
  "${BUILD_DIR}/tests/test_threading"
  "${BUILD_DIR}/tests/test_devd_sandbox"
  "${BUILD_DIR}/tests/test_auth_unit"
  "${BUILD_DIR}/tests/test_dbus_integration"
)

for bin in "${MEMCHECK_BINS[@]}"; do
  name=$(basename "${bin}")
  echo "=== Valgrind Memcheck: ${name} ==="
  if ! valgrind \
    --tool=memcheck \
    --leak-check=full \
    --show-leak-kinds=definite,indirect,possible \
    --errors-for-leak-kinds=definite,indirect \
    --track-origins=yes \
    --suppressions="${ROOT_DIR}/tools/freebsd_casper.supp" \
    --error-exitcode=1 \
    "${bin}" > "${OUT_DIR}/${name}.memcheck.log" 2>&1; then
    cat "${OUT_DIR}/${name}.memcheck.log" >&2
    exit 1
  fi
  tail -n 12 "${OUT_DIR}/${name}.memcheck.log"
done

echo "=== Valgrind Callgrind profiling: bench_profile ==="
valgrind \
  --tool=callgrind \
  --callgrind-out-file="${OUT_DIR}/callgrind.out" \
  "${BUILD_DIR}/tests/bench_profile"
callgrind_annotate --auto=no "${OUT_DIR}/callgrind.out" > "${OUT_DIR}/callgrind.full.txt"
head -n 45 "${OUT_DIR}/callgrind.full.txt" | tee "${OUT_DIR}/callgrind.txt"

echo "=== Valgrind Massif heap profiling: bench_profile ==="
valgrind \
  --tool=massif \
  --massif-out-file="${OUT_DIR}/massif.out" \
  "${BUILD_DIR}/tests/bench_profile"
ms_print "${OUT_DIR}/massif.out" > "${OUT_DIR}/massif.full.txt"
head -n 45 "${OUT_DIR}/massif.full.txt" | tee "${OUT_DIR}/massif.txt"

echo "Valgrind Memcheck, Callgrind, and Massif profiling completed cleanly!"

#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-fuzz}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
FUZZ_SECONDS="${FUZZ_SECONDS:-15}"

rm -rf -- "${BUILD_DIR}"
CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dfuzz=true -Dapplet=true -Dtests=false -Db_sanitize=address,undefined -Doptimization=1 -Ddebug=true
ninja -C "${BUILD_DIR}"

CORPUS_ROOT=$(mktemp -d)
cleanup() {
  rm -rf -- "${CORPUS_ROOT}"
}
trap cleanup EXIT

seed_eir="${CORPUS_ROOT}/eir"
mkdir -p "${seed_eir}"
printf '\x04\x2f\x19\x01\x66\x55\x44\x33\x22\x11\x01\x00\x14\x04\x24\x00\x00\xd0\x04\x09Foo\x00' > "${seed_eir}/valid_eir"

seed_hc="${CORPUS_ROOT}/hcsecd"
mkdir -p "${seed_hc}"
printf 'device {\n  bdaddr 6C:12:70:1E:F8:90;\n  name "AirPods Pro 2";\n  key 0x00112233445566778899aabbccddeeff;\n}\n' > "${seed_hc}/valid_hcsecd"

seed_app="${CORPUS_ROOT}/applet"
mkdir -p "${seed_app}"
printf -- '--bus=session\0--window\0AirPods\xE2\x80\xAE Pro 2' > "${seed_app}/valid_cli"

echo "=== Fuzzing HCI / EIR / BD_ADDR parser (${FUZZ_SECONDS}s) ==="
"${BUILD_DIR}/fuzz/fuzz_hci_eir" "${seed_eir}" \
  -max_total_time="${FUZZ_SECONDS}" -rss_limit_mb=2048 -print_final_stats=1

echo "=== Fuzzing hcsecd.conf / hcsecd.keys parser (${FUZZ_SECONDS}s) ==="
"${BUILD_DIR}/fuzz/fuzz_hcsecd_config" "${seed_hc}" \
  -max_total_time="${FUZZ_SECONDS}" -rss_limit_mb=2048 -print_final_stats=1

echo "=== Fuzzing applet parsers & AppletStateModel (${FUZZ_SECONDS}s) ==="
"${BUILD_DIR}/fuzz/fuzz_applet_parsers" "${seed_app}" \
  -max_total_time="${FUZZ_SECONDS}" -rss_limit_mb=2048 -print_final_stats=1

echo "All libFuzzer harnesses passed cleanly with zero crashes/leaks/UB!"

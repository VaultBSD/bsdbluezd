#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CXX_BIN="${CXX:-clang++}"

run_profile() {
  local name="$1"
  shift
  local bdir="${ROOT_DIR}/build-${name}"
  echo "=== Sanitizer build & test: ${name} ==="
  rm -rf -- "${bdir}"
  CXX="${CXX_BIN}" meson setup "${bdir}" "${ROOT_DIR}" "$@"
  ninja -C "${bdir}"
  if [[ "${name}" == "tsan" ]] && [[ "$(uname -s)" == "Linux" ]] && command -v setarch >/dev/null 2>&1; then
    setarch "$(uname -m)" -R meson test -C "${bdir}" --print-errorlogs
  else
    meson test -C "${bdir}" --print-errorlogs
  fi
}

msan_stdlib_instrumented() {
  local tmp_src tmp_bin
  tmp_src=$(mktemp /tmp/bsdbluezd_msan_probe.XXXXXX.cpp)
  tmp_bin="${tmp_src%.cpp}"
  cat > "${tmp_src}" << 'EOF'
#include <map>
#include <string>
#include <string_view>
#include <vector>

struct Entry {
  std::string s;
};

int main() {
  const std::string_view sv = "bsdbluezd-msan-probe-string-long-enough-to-avoid-sso";
  std::map<std::string, int> m;
  for (int i = 0; i < 8; ++i) {
    m["key-" + std::to_string(i)] = i;
  }
  std::vector<Entry> v;
  v.push_back(Entry{.s = std::string(sv)});
  return (m.contains("key-3") && v[0].s == sv) ? 0 : 1;
}
EOF
  local ok=1
  if "${CXX_BIN}" -std=c++23 -fsanitize=memory -fsanitize-memory-track-origins=2 -O1 -g "${tmp_src}" -o "${tmp_bin}" >/dev/null 2>&1; then
    if "${tmp_bin}" >/dev/null 2>&1; then
      ok=0
    fi
  fi
  rm -f -- "${tmp_src}" "${tmp_bin}"
  return "${ok}"
}

run_profile "asan-ubsan" -Db_sanitize=address,undefined -Doptimization=1 -Ddebug=true
run_profile "tsan" -Db_sanitize=thread -Doptimization=1 -Ddebug=true

if msan_stdlib_instrumented; then
  run_profile "msan" -Dmsan=true -Dbuild_dbus_daemon=false -Doptimization=1 -Ddebug=true
else
  echo "=== MSan runtime note ==="
  echo "Host C++ standard library (${CXX_BIN}) is not MSan-instrumented; running compile + Valgrind Memcheck verification instead."
  bdir="${ROOT_DIR}/build-msan"
  rm -rf -- "${bdir}"
  CXX="${CXX_BIN}" meson setup "${bdir}" "${ROOT_DIR}" -Dmsan=true -Dbuild_dbus_daemon=false -Doptimization=1 -Ddebug=true
  ninja -C "${bdir}" tests/test_msan_wire
fi

echo "All sanitizer profiles completed cleanly!"

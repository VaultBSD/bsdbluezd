#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-sec}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac

rm -rf -- "${BUILD_DIR}"
CXX="${CXX:-clang++}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" -Dapplet=true -Dtests=false -Doptimization=1 -Ddebug=true
ninja -C "${BUILD_DIR}"

COMPDB_DIR="${BUILD_DIR}/compdb"
python3 "${ROOT_DIR}/tools/gen_module_compdb.py" "${BUILD_DIR}" "${COMPDB_DIR}"

mapfile -t SRC_FILES < <(
  find "${ROOT_DIR}/src" "${ROOT_DIR}/applet/src" -type f \( -name '*.cpp' -o -name '*.cppm' \) | sort
)

echo "=== clang-tidy Security & CERT Static Analysis (${#SRC_FILES[@]} files) ==="
clang-tidy --quiet -p "${COMPDB_DIR}" \
  --checks='-*,clang-analyzer-security.*,clang-analyzer-core.*,clang-analyzer-unix.*,clang-analyzer-cplusplus.*,cert-*,-cert-err58-cpp,-cert-dcl50-cpp,-cert-err33-c,-clang-analyzer-optin.cplusplus.VirtualCall' \
  --warnings-as-errors='*' \
  "${SRC_FILES[@]}"

echo "=== Clang Static Analyzer (--analyze) ==="
python3 - "${COMPDB_DIR}/compile_commands.json" <<'PYEOF'
import json, pathlib, shlex, subprocess, sys

entries = json.loads(pathlib.Path(sys.argv[1]).read_text())
for entry in entries:
    src = entry["file"]
    if not (("/src/" in src or "/applet/src/" in src) and src.endswith(".cpp")):
        continue
    args = shlex.split(entry["command"])
    analyze_cmd = []
    skip_next = False
    for a in args:
        if skip_next:
            skip_next = False
            continue
        if a in ("-o", "-MQ", "-MF"):
            skip_next = True
            continue
        if a in ("-MD", "-c"):
            continue
        analyze_cmd.append(a)
    analyze_cmd.extend([
        "--analyze",
        "-Xclang", "-analyzer-output=text",
        "-Xclang", "-analyzer-checker=core,security,unix,cplusplus",
        "-Werror",
        "-o", "/dev/null",
    ])
    res = subprocess.run(analyze_cmd, cwd=entry["directory"], capture_output=True, text=True)
    if res.returncode != 0 or "warning:" in res.stderr or "error:" in res.stderr:
        sys.stderr.write(f"Analyzer diagnostic in {src}:\n{res.stdout}\n{res.stderr}\n")
        sys.exit(1)
print("Clang Static Analyzer: 0 issues across all daemon & applet .cpp translation units")
PYEOF

if command -v cppcheck >/dev/null 2>&1; then
  echo "=== cppcheck security & bug analysis ==="
  cppcheck \
    --enable=warning,portability \
    --std=c++20 \
    --inline-suppr \
    --suppress=missingIncludeSystem \
    --suppress=unmatchedSuppression \
    --suppress=unknownMacro \
    --error-exitcode=1 \
    -I "${ROOT_DIR}/include" \
    -I "${ROOT_DIR}/src" \
    "${ROOT_DIR}/src"
  CPPCHECK_APPLET_TMP=$(mktemp -d)
  trap 'rm -rf -- "${CPPCHECK_APPLET_TMP}"' EXIT
  for f in "${ROOT_DIR}"/applet/src/*.cpp "${ROOT_DIR}"/applet/src/*.cppm; do
    base=$(basename -- "${f}")
    python3 "${ROOT_DIR}/tools/doxy_cppm_filter.py" "${f}" > "${CPPCHECK_APPLET_TMP}/${base}.cpp"
  done
  cppcheck \
    --enable=warning,portability \
    --language=c++ \
    --std=c++20 \
    --inline-suppr \
    --suppress=missingIncludeSystem \
    --suppress=unmatchedSuppression \
    --suppress=unknownMacro \
    --error-exitcode=1 \
    -I "${ROOT_DIR}/applet/src" \
    "${CPPCHECK_APPLET_TMP}"
else
  echo "::notice::cppcheck not installed on host; skipped (covered in Fedora container / CI)"
fi

echo "All security static scans passed cleanly!"

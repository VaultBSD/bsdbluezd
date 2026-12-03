#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
BUILD_DIR="${1:-${ROOT_DIR}/build}"

FORMAT_DIRS=("${ROOT_DIR}/include" "${ROOT_DIR}/src" "${ROOT_DIR}/tests")
if [ -d "${ROOT_DIR}/applet/src" ]; then
  FORMAT_DIRS+=("${ROOT_DIR}/applet/src")
fi
if [ -d "${ROOT_DIR}/applet/tests" ]; then
  FORMAT_DIRS+=("${ROOT_DIR}/applet/tests")
fi
if [ -d "${ROOT_DIR}/fuzz" ]; then
  FORMAT_DIRS+=("${ROOT_DIR}/fuzz")
fi

mapfile -t CPP_FILES < <(
  find "${FORMAT_DIRS[@]}" \
    -type f \( -name '*.h' -o -name '*.hpp' -o -name '*.cpp' -o -name '*.cppm' \) | sort
)

echo "=== clang-format check ==="
clang-format --dry-run --Werror "${CPP_FILES[@]}"

COMPDB_DIR="${BUILD_DIR}"
TIDY_DIRS=("${ROOT_DIR}/src")
TIDY_ARGS=(-type f -name '*.cpp')

if [ -d "${BUILD_DIR}/applet/modmeta" ]; then
  COMPDB_DIR="${BUILD_DIR}/compdb"
  python3 "${ROOT_DIR}/tools/gen_module_compdb.py" "${BUILD_DIR}" "${COMPDB_DIR}"
fi

has_compdb_dir() {
  python3 - "${COMPDB_DIR}/compile_commands.json" "$1" <<'PY'
import json, pathlib, sys
entries = json.loads(pathlib.Path(sys.argv[1]).read_text())
needle = sys.argv[2]
sys.exit(0 if any(needle in e.get("file", "") for e in entries) else 1)
PY
}

if has_compdb_dir "/tests/" && [ -d "${ROOT_DIR}/tests" ]; then
  TIDY_DIRS+=("${ROOT_DIR}/tests")
fi

if [ -d "${BUILD_DIR}/applet/modmeta" ]; then
  TIDY_DIRS+=("${ROOT_DIR}/applet/src")
  if has_compdb_dir "/applet/tests/" && [ -d "${ROOT_DIR}/applet/tests" ] && find "${ROOT_DIR}/applet/tests" -type f -name '*.cpp' -print -quit | grep -q .; then
    TIDY_DIRS+=("${ROOT_DIR}/applet/tests")
  fi
  if has_compdb_dir "/fuzz/" && [ -d "${ROOT_DIR}/fuzz" ] && find "${ROOT_DIR}/fuzz" -type f -name '*.cpp' -print -quit | grep -q .; then
    TIDY_DIRS+=("${ROOT_DIR}/fuzz")
  fi
  TIDY_ARGS=(-type f \( -name '*.cpp' -o -name '*.cppm' \))
fi

mapfile -t TIDY_FILES < <(
  find "${TIDY_DIRS[@]}" "${TIDY_ARGS[@]}" | sort
)

echo "=== clang-tidy check (${#TIDY_FILES[@]} files) ==="
clang-tidy --quiet -p "${COMPDB_DIR}" "${TIDY_FILES[@]}"

if command -v clangd >/dev/null 2>&1; then
  echo "=== clangd check ==="
  for f in "${TIDY_FILES[@]}"; do
    out=$(clangd --tweaks="" --compile-commands-dir="${COMPDB_DIR}" --check="${f}" 2>&1 || true)
    filtered=$(printf '%s\n' "${out}" | grep -v 'Failed to convert location: Could not resolve path for file' || true)
    if ! printf '%s\n' "${filtered}" | grep -q 'All checks completed, 0 errors'; then
      printf '%s\n' "${out}"
      echo "clangd reported errors in ${f}" >&2
      exit 1
    fi
    if printf '%s\n' "${filtered}" | grep -qE '^E\[|^[IW]\[.*warning:'; then
      printf '%s\n' "${out}"
      echo "clangd emitted diagnostics in ${f}" >&2
      exit 1
    fi
  done
  echo "clangd: 0 errors, 0 warnings across ${#TIDY_FILES[@]} files"
fi

echo "All format, tidy, and clangd checks passed cleanly!"

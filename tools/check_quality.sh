#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
BUILD_DIR="${1:-${ROOT_DIR}/build}"

mapfile -t CPP_FILES < <(
  find "${ROOT_DIR}/include" "${ROOT_DIR}/src" "${ROOT_DIR}/tests" \
    -type f \( -name '*.h' -o -name '*.hpp' -o -name '*.cpp' \) | sort
)

echo "=== clang-format check ==="
clang-format --dry-run --Werror "${CPP_FILES[@]}"

echo "=== clang-tidy check ==="
mapfile -t TIDY_FILES < <(
  find "${ROOT_DIR}/src" "${ROOT_DIR}/tests" \
    -type f -name '*.cpp' | sort
)
clang-tidy --quiet -p "${BUILD_DIR}" "${TIDY_FILES[@]}"

if command -v clangd >/dev/null 2>&1; then
  echo "=== clangd check ==="
  for f in "${TIDY_FILES[@]}"; do
    out=$(clangd --tweaks="" --compile-commands-dir="${BUILD_DIR}" --check="${f}" 2>&1 || true)
    if ! printf '%s\n' "${out}" | grep -q 'All checks completed, 0 errors'; then
      printf '%s\n' "${out}"
      echo "clangd reported errors in ${f}" >&2
      exit 1
    fi
    if printf '%s\n' "${out}" | grep -qE '^E\[|^[IW]\[.*warning:'; then
      printf '%s\n' "${out}"
      echo "clangd emitted diagnostics in ${f}" >&2
      exit 1
    fi
  done
  echo "clangd: 0 errors, 0 warnings across ${#TIDY_FILES[@]} files"
fi

echo "All format, tidy, and clangd checks passed cleanly!"

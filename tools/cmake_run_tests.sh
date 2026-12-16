#!/bin/bash
# Incremental build and headless unit-test runner for VChar64 pre-commit hooks.
#
# Resolves the active CMake build directory (via VCHAR64_BUILD_DIR or by
# selecting the most recently modified configured build directory containing
# CMakeCache.txt and CTestTestfile.cmake), performs a parallel incremental
# build so stale binaries are never executed, and runs the full CTest suite
# headlessly.

set -euo pipefail

readonly BUILD_DIRS=(
  "build"
  "build_test"
  "build_cmake"
  "build_ci"
  "cmake-build-debug"
)

file_mtime_epoch() {
  local path="$1"
  local os_name
  os_name="$(uname -s)"

  if [[ "${os_name}" == "Darwin" ]]; then
    stat -f "%m" "${path}" 2>/dev/null || echo 0
  else
    stat -c "%Y" "${path}" 2>/dev/null || echo 0
  fi
}

resolve_build_dir() {
  local active_build_dir="${VCHAR64_BUILD_DIR:-}"
  if [[ -n "${active_build_dir}" ]]; then
    echo "${active_build_dir}"
    return 0
  fi

  local latest_mtime=0
  local dir
  local mtime
  for dir in "${BUILD_DIRS[@]}"; do
    if [[ ! -f "${dir}/CMakeCache.txt" ]] || [[ ! -f "${dir}/CTestTestfile.cmake" ]]; then
      continue
    fi
    mtime="$(file_mtime_epoch "${dir}/CMakeCache.txt")"
    if (( mtime >= latest_mtime )); then
      latest_mtime="${mtime}"
      active_build_dir="${dir}"
    fi
  done

  echo "${active_build_dir}"
}

main() {
  local active_build_dir
  active_build_dir="$(resolve_build_dir)"

  if [[ -z "${active_build_dir}" ]]; then
    echo "Error: No configured CMake build directory found (checked: ${BUILD_DIRS[*]})." >&2
    echo "Run 'cmake -B build' first." >&2
    return 1
  fi

  echo "Building in: ${active_build_dir}"
  cmake --build "${active_build_dir}" --parallel

  echo "Running CTest suite in: ${active_build_dir}"
  QT_QPA_PLATFORM=offscreen ctest --test-dir "${active_build_dir}" --output-on-failure
}

main "$@"

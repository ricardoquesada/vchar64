#!/bin/bash
# Configures, builds, and launches VChar64 using CMake.

set -euo pipefail

readonly BUILD_DIR="build_cmake"
readonly INSTALL_DIR="bin"

main() {
  mkdir -p "${BUILD_DIR}"

  echo "Configuring project..."
  cmake -S . -B "${BUILD_DIR}" -DCMAKE_INSTALL_PREFIX="${INSTALL_DIR}"

  echo "Building project..."
  cmake --build "${BUILD_DIR}" --parallel

  echo "Build successful."

  local os_name
  os_name="$(uname)"

  local executable
  if [[ "${os_name}" == "Darwin" ]]; then
    executable="${BUILD_DIR}/src/vchar64.app/Contents/MacOS/vchar64"
  else
    executable="${BUILD_DIR}/src/vchar64"
  fi

  echo "Executable should be in ${executable}"

  if [[ -f "${executable}" ]]; then
    echo "Running vchar64..."
    "${executable}" &
  else
    echo "Could not find application bundle to run." >&2
    return 1
  fi
}

main "$@"

#!/usr/bin/env bash
set -euo pipefail

CONFIG="Release"
PRESET=""
DEPS_DIR=""
BUILD_DIR=""
CONFIGURE_ONLY=0
DO_BUILD=0
DO_TEST=0
ENABLE_SANITIZERS=0

usage() {
  cat <<'EOF'
Usage: scripts/build.sh [options]
  --config <Release|Debug>   Build type (default: Release)
  --preset <name>            Explicit CMake preset override
  --deps-dir <path>          Verified dependencies directory (default: third_party/deps)
  --build-dir <path>         Isolated build directory override
  --sanitizers               Enable ASan + UBSan (GCC/Clang)
  --configure-only           Configure only without building
  --build                    Build targets after configuring
  --test                     Run ctest --output-on-failure after building
  -h, --help                 Show this help message
EOF
}

require_value() {
  if [[ "$1" -lt 2 ]]; then
    echo "Missing value for option: $2" >&2
    exit 2
  fi
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --config)
      require_value $# "$1"
      CONFIG="$2"
      shift 2
      ;;
    --preset)
      require_value $# "$1"
      PRESET="$2"
      shift 2
      ;;
    --deps-dir)
      require_value $# "$1"
      DEPS_DIR="$2"
      shift 2
      ;;
    --build-dir)
      require_value $# "$1"
      BUILD_DIR="$2"
      shift 2
      ;;
    --configure-only)
      CONFIGURE_ONLY=1
      shift
      ;;
    --sanitizers)
      ENABLE_SANITIZERS=1
      shift
      ;;
    --build)
      DO_BUILD=1
      shift
      ;;
    --test)
      DO_TEST=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [[ "$CONFIG" != "Release" && "$CONFIG" != "Debug" ]]; then
  echo "Invalid --config: $CONFIG (expected Release or Debug)" >&2
  exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

if [[ -z "$DEPS_DIR" ]]; then
  DEPS_DIR="${REPO_ROOT}/third_party/deps"
elif [[ "$DEPS_DIR" != /* ]]; then
  DEPS_DIR="${PWD}/${DEPS_DIR}"
fi

UNAME_S="$(uname -s)"
if [[ -z "$PRESET" ]]; then
  LOWER_CFG="$(echo "$CONFIG" | tr '[:upper:]' '[:lower:]')"
  if [[ "$UNAME_S" == "Darwin" ]]; then
    PRESET="macos-ninja-${LOWER_CFG}"
  else
    PRESET="linux-ninja-${LOWER_CFG}"
  fi
fi

if [[ -z "$BUILD_DIR" ]]; then
  if [[ "$ENABLE_SANITIZERS" -eq 1 ]]; then
    BUILD_DIR="${REPO_ROOT}/build/${PRESET}-san"
  else
    BUILD_DIR="${REPO_ROOT}/build/${PRESET}"
  fi
elif [[ "$BUILD_DIR" != /* ]]; then
  BUILD_DIR="${PWD}/${BUILD_DIR}"
fi

cd "$REPO_ROOT"

SAN_FLAG="OFF"
if [[ "$ENABLE_SANITIZERS" -eq 1 ]]; then
  SAN_FLAG="ON"
fi
CMAKE_ARGS=(--preset "$PRESET" "-DREPLAYDELTA_DEPS_DIR=${DEPS_DIR}" "-DREPLAYDELTA_ENABLE_SANITIZERS=${SAN_FLAG}" -B "$BUILD_DIR")
cmake "${CMAKE_ARGS[@]}"

if [[ "$CONFIGURE_ONLY" -eq 1 && "$DO_BUILD" -eq 0 ]]; then
  exit 0
fi

if [[ "$DO_BUILD" -eq 1 || "$CONFIGURE_ONLY" -eq 0 ]]; then
  cmake --build "$BUILD_DIR"
fi

if [[ "$DO_TEST" -eq 1 ]]; then
  ctest --test-dir "$BUILD_DIR" --output-on-failure
fi

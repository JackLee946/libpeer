#!/usr/bin/env bash
#
# Build libpeer on Linux/macOS.
#
#   build/   CMake build tree (generated files, object files)
#   out/     deliverables: library, headers, examples and test binaries
#
# Both directories are created if missing. out/ is recreated on every run so it
# never contains stale artifacts from a previous configuration.
#
# Usage:
#   ./scripts/build.sh                  # Release, all targets
#   ./scripts/build.sh --debug          # Debug
#   ./scripts/build.sh --no-tests       # skip tests
#   ./scripts/build.sh --no-examples    # skip the generic example
#   ./scripts/build.sh --no-signaling   # peer-to-peer only, no MQTT/HTTP
#   ./scripts/build.sh --jobs 8         # parallel build level
#   ./scripts/build.sh --clean          # drop build/ and out/ first
#
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BUILD_DIR="$ROOT_DIR/build"
OUT_DIR="$ROOT_DIR/out"

BUILD_TYPE=Release
ENABLE_TESTS=ON
ENABLE_EXAMPLES=ON
ENABLE_SIGNALING=ON
JOBS=""
CLEAN=0
EXTRA_ARGS=()

usage() {
  sed -n '3,19p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}
while [ $# -gt 0 ]; do
  case "$1" in
    --debug)        BUILD_TYPE=Debug ;;
    --release)      BUILD_TYPE=Release ;;
    --no-tests)     ENABLE_TESTS=OFF ;;
    --no-examples)  ENABLE_EXAMPLES=OFF ;;
    --no-signaling) ENABLE_SIGNALING=OFF ;;
    --clean)        CLEAN=1 ;;
    --jobs)         shift; JOBS="${1:-}" ;;
    --jobs=*)       JOBS="${1#*=}" ;;
    -h|--help)      usage 0 ;;
    # Anything unrecognised is forwarded to CMake, e.g. -DBUILD_SHARED_LIBS=OFF
    -D*)            EXTRA_ARGS+=("$1") ;;
    *)              echo "unknown option: $1" >&2; usage 1 ;;
  esac
  shift
done

if [ -z "$JOBS" ]; then
  if command -v nproc >/dev/null 2>&1; then
    JOBS=$(nproc)
  elif command -v sysctl >/dev/null 2>&1; then
    JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
  else
    JOBS=4
  fi
fi

if [ "$CLEAN" -eq 1 ]; then
  echo ">>> removing $BUILD_DIR and $OUT_DIR"
  rm -rf "$BUILD_DIR" "$OUT_DIR"
fi

# The dependencies are vendored in third_party, so nothing needs fetching. Fail
# early with a clear message if the tree is incomplete (e.g. a partial copy).
for dep in mbedtls libsrtp usrsctp cJSON coreHTTP coreMQTT; do
  if [ ! -d "$ROOT_DIR/third_party/$dep" ]; then
    echo "ERROR: third_party/$dep is missing." >&2
    echo "       The dependencies are tracked in this repository; re-checkout or" >&2
    echo "       copy the tree again." >&2
    exit 1
  fi
done

# mbedtls 4.x generates a few sources at build time (error.c,
# psa_crypto_driver_wrappers.h, ...) and its generator scripts need the Python
# packages jsonschema and Jinja2.
#
# Use the system interpreter when it already has them, which is the common case.
# Only when it does not is a virtual environment created inside the repository
# and the packages installed there, so the build stays self-contained without
# touching the system Python.
resolve_python() {
  if [ -n "${PYTHON_EXE:-}" ]; then
    return 0   # explicitly requested by the caller
  fi

  local base=""
  for candidate in python3 python; do
    if command -v "$candidate" >/dev/null 2>&1; then
      base=$(command -v "$candidate")
      break
    fi
  done

  if [ -z "$base" ]; then
    echo "ERROR: mbedtls needs Python 3 to generate sources, but none was found." >&2
    echo "       Install python3, or set PYTHON_EXE=<path>." >&2
    exit 1
  fi

  # The interpreter is already usable as-is.
  if "$base" -c "import jsonschema, jinja2" >/dev/null 2>&1; then
    PYTHON_EXE="$base"
    echo ">>> using system Python: $PYTHON_EXE"
    return 0
  fi

  # Windows and POSIX virtualenv layouts differ, so keep them apart in case a
  # repository is shared between platforms.
  local venv_dir="$ROOT_DIR/.venv-linux"
  local venv_py="$venv_dir/bin/python"

  # An existing venv is only reused if it has pip and the packages: on a system
  # without python3-venv, "python -m venv" can leave behind a directory with a
  # python link but no pip at all.
  if [ -x "$venv_py" ] && "$venv_py" -c "import jsonschema, jinja2" >/dev/null 2>&1; then
    PYTHON_EXE="$venv_py"
    echo ">>> using virtual environment: $PYTHON_EXE"
    return 0
  fi

  echo ">>> system Python lacks jsonschema/Jinja2; preparing $venv_dir"
  rm -rf "$venv_dir"

  if ! "$base" -m venv "$venv_dir" >/dev/null 2>&1 \
     || ! "$venv_py" -m pip --version >/dev/null 2>&1; then
    # Debian/Ubuntu ship venv without ensurepip unless python3-venv is installed.
    rm -rf "$venv_dir"
    echo "ERROR: cannot create a virtual environment (missing python3-venv?)." >&2
    echo "       Either install python3-venv and python3-pip," >&2
    echo "       or install the packages into the system Python:" >&2
    echo "         $base -m pip install 'jsonschema>=3.2.0' 'Jinja2>=2.10.3'" >&2
    echo "       or point PYTHON_EXE at an interpreter that already has them." >&2
    exit 1
  fi

  echo ">>> installing mbedtls code generation dependencies"
  if ! "$venv_py" -m pip install --quiet --disable-pip-version-check \
         "jsonschema>=3.2.0" "Jinja2>=2.10.3"; then
    echo "ERROR: failed to install jsonschema/Jinja2 into $venv_dir." >&2
    echo "       mbedtls cannot generate sources without them." >&2
    exit 1
  fi

  PYTHON_EXE="$venv_py"
  echo ">>> using virtual environment: $PYTHON_EXE"
}

resolve_python

PYTHON_ARG=()
if [ -n "${PYTHON_EXE:-}" ]; then
  # Resolve to an absolute path: it is forwarded to the dependency sub-builds,
  # which configure in their own directories where a relative path would not
  # resolve.
  case "$PYTHON_EXE" in
    /*) : ;;
    *) PYTHON_EXE=$(command -v "$PYTHON_EXE" 2>/dev/null || echo "$PYTHON_EXE") ;;
  esac
  echo ">>> using Python: $PYTHON_EXE"
  PYTHON_ARG=(-DLIBPEER_PYTHON_EXECUTABLE="$PYTHON_EXE")
fi

mkdir -p "$BUILD_DIR"
# Recreate out/ so a previous configuration's files do not linger.
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

echo ">>> configuring ($BUILD_TYPE)"
# A build tree configured with a different generator or build type can make CMake
# fail when it is reused (multi-config vs single-config layouts differ). Detect
# the common case and start over rather than aborting.
if [ -f "$BUILD_DIR/CMakeCache.txt" ]; then
  CACHED_TYPE=$(sed -n 's/^CMAKE_BUILD_TYPE:[A-Z]*=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)
  if [ -n "$CACHED_TYPE" ] && [ "$CACHED_TYPE" != "$BUILD_TYPE" ]; then
    echo ">>> build tree was configured for $CACHED_TYPE; reconfiguring for $BUILD_TYPE"
    rm -rf "$BUILD_DIR"
    mkdir -p "$BUILD_DIR"
  fi
fi

configure() {
  cmake -S "$ROOT_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_INSTALL_PREFIX="$OUT_DIR" \
    -DENABLE_TESTS="$ENABLE_TESTS" \
    -DLIBPEER_BUILD_EXAMPLES="$ENABLE_EXAMPLES" \
    -DLIBPEER_ENABLE_SIGNALING="$ENABLE_SIGNALING" \
    "${PYTHON_ARG[@]+"${PYTHON_ARG[@]}"}" \
    "${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"}"
}

# A build tree left behind by an interrupted run (or a dependency sub-build in a
# half-configured state) fails in ways that look like code errors, e.g.
# "Cannot find source file: .../CheckIncludeFile.c" from a dependency's
# try_compile. Retrying once from a clean tree distinguishes the two.
if ! configure; then
  echo ">>> configure failed; retrying once from a clean build tree"
  rm -rf "$BUILD_DIR"
  mkdir -p "$BUILD_DIR"
  configure
fi

echo ">>> building with $JOBS jobs"
if ! cmake --build "$BUILD_DIR" --parallel "$JOBS"; then
  echo ">>> build failed; retrying once from a clean build tree"
  rm -rf "$BUILD_DIR"
  mkdir -p "$BUILD_DIR"
  configure
  cmake --build "$BUILD_DIR" --parallel "$JOBS"
fi

echo ">>> installing to $OUT_DIR"
cmake --install "$BUILD_DIR"

# cmake --install only covers install() rules, which currently means the library
# and public headers. Collect the example and test binaries as well so out/ is a
# complete set of deliverables.
#
# Only regular executable files are copied: a name glob alone also matches
# object files, both "test_x.c.o" and CMake's directory-of-objects layout.
collect_binaries() {
  local dir="$1" pattern="$2"
  [ -d "$dir" ] || return 0
  find "$dir" -maxdepth 3 -type f -perm -u+x -name "$pattern" -exec cp -f {} "$OUT_DIR/bin/" \;
}

mkdir -p "$OUT_DIR/bin"
collect_binaries "$BUILD_DIR/examples" "sample*"
collect_binaries "$BUILD_DIR/tests" "test_*"

echo
echo ">>> done: $OUT_DIR"
if [ -d "$OUT_DIR/bin" ]; then
  ( cd "$OUT_DIR" && find bin lib include -maxdepth 2 -type f 2>/dev/null | sort | sed 's/^/    /' )
fi

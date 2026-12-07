#!/usr/bin/env bash
# Builds rePOP.nro for the Nintendo Switch with devkitPro (/opt/devkitpro).
#
#   port/switch/build.sh                       # xbox-retail -> build-switch/rePOP.nro
#   TARGET=xbox-demo port/switch/build.sh
#   NINJA_TARGET=resot_host_check port/switch/build.sh   # runtime + host only
#
# ccache is always on and the job count defaults to 2 (JOBS=n to change it):
# the lifted translation units are large and GCC needs about 1-2 GB for each,
# which must fit beside macOS on an 8 GB machine.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export PATH="$DEVKITPRO/tools/bin:$DEVKITPRO/devkitA64/bin:$PATH"
JOBS="${JOBS:-2}"
TARGET="${TARGET:-xbox-retail}"
BUILD="${BUILD_DIR:-$ROOT/build-switch}"
THIRD="${RESOT_SWITCH_THIRD_PARTY:-$(cd "$ROOT/.." && pwd)/switch-reference/third_party}"

command -v ccache >/dev/null || { echo "ccache is required (brew install ccache)"; exit 1; }
export CCACHE_DIR="${CCACHE_DIR:-$HOME/.ccache}"
ccache --max-size=20G >/dev/null

GENERATOR=()
if command -v ninja >/dev/null; then GENERATOR=(-G Ninja); fi

# 1. A host glslangValidator with the HLSL front end, for the build-time
#    SPIR-V of the renderer's fixed shaders (Windows builds use DXC).
TOOLS="$ROOT/build-switch-tools"
VALIDATOR="$TOOLS/glslang/StandAlone/glslang"
if [ ! -x "$VALIDATOR" ]; then
    env -u DEVKITPRO cmake -S "$THIRD/glslang" -B "$TOOLS/glslang" "${GENERATOR[@]}" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DENABLE_HLSL=ON -DENABLE_OPT=OFF -DENABLE_GLSLANG_BINARIES=ON -DGLSLANG_TESTS=OFF \
        -DENABLE_SPVREMAPPER=OFF -DBUILD_EXTERNAL=OFF -DGLSLANG_ENABLE_INSTALL=OFF
    cmake --build "$TOOLS/glslang" --target glslang-standalone -j"$JOBS"
fi

# 2. The NRO.
cmake -S "$HERE" -B "$BUILD" "${GENERATOR[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DRESOT_TARGET="$TARGET" \
    -DRESOT_SWITCH_THIRD_PARTY="$THIRD" \
    -DRESOT_GLSLANG_VALIDATOR="$VALIDATOR"
cmake --build "$BUILD" --target "${NINJA_TARGET:-rePOP_nro}" -j"$JOBS"
if [ -f "$BUILD/rePOP.nro" ]; then
    echo "Built $BUILD/rePOP.nro"
fi

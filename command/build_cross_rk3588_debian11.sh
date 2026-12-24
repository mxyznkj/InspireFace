#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

if [ -n "${VERSION:-}" ]; then
    TAG="-${VERSION}"
else
    TAG=""
fi

BUILD_FOLDER_PATH="${SCRIPT_DIR}/build/inspireface-linux-aarch64-rk3588-debian11-compatible${TAG}"
INSTALL_PREFIX="${BUILD_FOLDER_PATH}/install"
BUILD_THREADS="${BUILD_THREADS:-4}"

TOOLCHAIN_ARGS=()
if [ -n "${CMAKE_TOOLCHAIN_FILE:-}" ] && [ -f "${CMAKE_TOOLCHAIN_FILE}" ]; then
    TOOLCHAIN_ARGS+=("-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
else
    if [ -z "${ARM_CROSS_COMPILE_TOOLCHAIN:-}" ]; then
        echo "Either CMAKE_TOOLCHAIN_FILE or ARM_CROSS_COMPILE_TOOLCHAIN is required." >&2
        exit 1
    fi
    TOOLCHAIN_ARGS+=(
        "-DCMAKE_SYSTEM_NAME=Linux"
        "-DCMAKE_SYSTEM_VERSION=1"
        "-DCMAKE_SYSTEM_PROCESSOR=aarch64"
        "-DCMAKE_C_COMPILER=${ARM_CROSS_COMPILE_TOOLCHAIN}/bin/aarch64-linux-gnu-gcc"
        "-DCMAKE_CXX_COMPILER=${ARM_CROSS_COMPILE_TOOLCHAIN}/bin/aarch64-linux-gnu-g++"
    )
fi

cmake -S "${SCRIPT_DIR}" -B "${BUILD_FOLDER_PATH}" \
  "${TOOLCHAIN_ARGS[@]}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DCMAKE_C_FLAGS="${CMAKE_C_FLAGS:-} -march=armv8.2-a -mtune=cortex-a76.cortex-a55" \
  -DCMAKE_CXX_FLAGS="${CMAKE_CXX_FLAGS:-} -march=armv8.2-a -mtune=cortex-a76.cortex-a55 -flax-vector-conversions" \
  -DTARGET_PLATFORM=armlinux \
  -DISF_BUILD_LINUX_AARCH64=ON \
  -DISF_BUILD_LINUX_ARM7=OFF \
  -DMNN_SEP_BUILD=off \
  -DISF_ENABLE_RKNN=ON \
  -DISF_RK_DEVICE_TYPE=RK3588 \
  -DISF_RKNPU_MAJOR=rknpu2 \
  -DISF_RK_COMPILER_TYPE=aarch64 \
  -DISF_ENABLE_RGA=ON \
  -DISF_ENABLE_COST_TIME=OFF \
  -DISF_BUILD_WITH_SAMPLE=OFF \
  -DISF_BUILD_WITH_TEST="${ISF_BUILD_WITH_TEST:-OFF}" \
  -DISF_ENABLE_BENCHMARK=OFF \
  -DISF_ENABLE_USE_LFW_DATA=OFF \
  -DISF_ENABLE_TEST_EVALUATION=OFF \
  -DISF_BUILD_SHARED_LIBS=ON \
  -DCMAKE_INSTALL_PREFIX="${INSTALL_PREFIX}" \
  -Wno-dev

cmake --build "${BUILD_FOLDER_PATH}" --parallel "${BUILD_THREADS}"
cmake --install "${BUILD_FOLDER_PATH}"

LIB_PATH="${INSTALL_PREFIX}/InspireFace/lib/libInspireFace.so"
if command -v aarch64-linux-gnu-readelf >/dev/null 2>&1 && [ -f "${LIB_PATH}" ]; then
    aarch64-linux-gnu-readelf -h "${LIB_PATH}" | awk '/Class:|Machine:|Type:/{print}'
    aarch64-linux-gnu-readelf -V "${LIB_PATH}" | awk '/GLIBC_|GLIBCXX_/{print}' | sort -u | tail -20
fi

echo "Installed RK3588 Debian 11 compatible SDK to ${INSTALL_PREFIX}"

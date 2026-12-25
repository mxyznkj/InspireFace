#!/usr/bin/env bash
#
# build_cross_rk3588.sh - RK3588 Linux SDK 交叉编译（Debian 11 基线，Debian 12 可选）
#
# 用法:
#   command/build_cross_rk3588.sh [--baseline debian11|debian12] [--in-container]
#
# 基线（--baseline，默认 debian11，也可用环境变量 BASELINE）:
#   debian11  默认。经 registry.mindseey.cn/rk3588-cross:linaro-debian11
#             （GCC 10.2.1 / glibc 2.31）构建，产物同时兼容 Debian 11 与 Debian 12
#             目标机（glibc 前向兼容）。
#   debian12  经 registry.mindseey.cn/rk3588-cross:bookworm
#             （GCC 12.2.0 / glibc 2.36）构建，产物仅可运行于 Debian 12+。
#
# 工具链选择（优先级从高到低）:
#   1. 显式设置 CMAKE_TOOLCHAIN_FILE 或 ARM_CROSS_COMPILE_TOOLCHAIN 环境变量
#      （本机已有的交叉工具链 + sysroot，行为与旧脚本一致，不进容器）。
#   2. 默认: 在对应基线的 docker 交叉镜像内构建（镜像内工具链位于
#      /usr/bin/aarch64-linux-gnu-*，通过 ARM_CROSS_COMPILE_TOOLCHAIN=/usr 复用
#      同一套 cmake 参数）。镜像可用 RK3588_CROSS_IMAGE 覆盖。
#
# 产物:
#   build/inspireface-linux-aarch64-rk3588-debian11-compatible/install/InspireFace
#   build/inspireface-linux-aarch64-rk3588-debian12-compatible/install/InspireFace
#
# 其他环境变量:
#   VERSION       构建目录附加后缀（-VERSION）
#   BUILD_THREADS 并行编译线程数（默认 4）
#
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

IN_CONTAINER=false
BASELINE="${BASELINE:-debian11}"

while [ $# -gt 0 ]; do
    case "$1" in
        --baseline)
            BASELINE="$2"; shift 2 ;;
        --in-container)
            IN_CONTAINER=true; shift ;;
        -h|--help)
            sed -n '2,31p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 1 ;;
    esac
done

case "$BASELINE" in
    debian11) BASELINE_IMAGE_TAG="linaro-debian11" ;;
    debian12) BASELINE_IMAGE_TAG="bookworm" ;;
    *) echo "unknown baseline: $BASELINE (debian11|debian12)" >&2; exit 1 ;;
esac

CROSS_IMAGE="${RK3588_CROSS_IMAGE:-registry.mindseey.cn/rk3588-cross:${BASELINE_IMAGE_TAG}}"

# Debian 11 交叉镜像自带 cmake 3.18，低于项目要求的 3.20；按需引导官方
# 二进制包到 /opt（按容器架构选包，arm64 QEMU 容器同样适用）。
ensure_cmake() {
    if command -v cmake >/dev/null 2>&1 \
       && cmake --version | head -1 | grep -qE 'cmake version (3\.[2-9][0-9]|[4-9]|[1-9][0-9]+)\.'; then
        return 0
    fi
    local ver="3.28.3"
    local pkg="cmake-${ver}-linux-$(uname -m)"
    if [ ! -x "/opt/${pkg}/bin/cmake" ]; then
        echo "[rk3588] Bootstrapping CMake ${ver} into /opt/${pkg} ..."
        local fetch
        if command -v curl >/dev/null 2>&1; then fetch="curl -fsSL"; else fetch="wget -qO-"; fi
        $fetch "https://github.com/Kitware/CMake/releases/download/v${ver}/${pkg}.tar.gz" \
            | tar xz -C /opt
    fi
    export PATH="/opt/${pkg}/bin:$PATH"
}

if [ "$IN_CONTAINER" = false ] \
   && [ -z "${CMAKE_TOOLCHAIN_FILE:-}" ] \
   && [ -z "${ARM_CROSS_COMPILE_TOOLCHAIN:-}" ]; then
    # 默认路径：进 docker 交叉镜像构建。
    if ! command -v docker >/dev/null 2>&1; then
        echo "docker not found. Install docker, or provide CMAKE_TOOLCHAIN_FILE /" \
             "ARM_CROSS_COMPILE_TOOLCHAIN for a native cross build." >&2
        exit 1
    fi
    if ! docker image inspect "$CROSS_IMAGE" >/dev/null 2>&1; then
        echo "[rk3588] Pulling cross image: $CROSS_IMAGE"
        docker pull "$CROSS_IMAGE"
    fi
    echo "[rk3588] Cross building in Docker: $CROSS_IMAGE (baseline=${BASELINE})"
    exec docker run --rm \
        -v "${SCRIPT_DIR}:${SCRIPT_DIR}" \
        -w "${SCRIPT_DIR}" \
        -e BASELINE="$BASELINE" \
        -e VERSION="${VERSION:-}" \
        -e BUILD_THREADS="${BUILD_THREADS:-4}" \
        -e ARM_CROSS_COMPILE_TOOLCHAIN=/usr \
        -e HOST_UID="$(id -u)" \
        -e HOST_GID="$(id -g)" \
        "$CROSS_IMAGE" \
        bash "${BASH_SOURCE[0]}" --in-container --baseline "$BASELINE"
fi

if [ "$IN_CONTAINER" = true ]; then
    ensure_cmake
fi

if [ -n "${VERSION:-}" ]; then
    TAG="-${VERSION}"
else
    TAG=""
fi

BUILD_FOLDER_PATH="${SCRIPT_DIR}/build/inspireface-linux-aarch64-rk3588-${BASELINE}-compatible${TAG}"
INSTALL_PREFIX="${BUILD_FOLDER_PATH}/install"
BUILD_THREADS="${BUILD_THREADS:-4}"

# 容器构建总是从干净的构建目录开始：宿主侧手工 sysroot/工具链构建留下的
# CMakeCache（编译器、汇编器绝对路径）在容器内会污染本次配置（曾实测复用
# 旧目录时 as 误选宿主 x86 汇编器报 '-EL' 错）。
if [ "$IN_CONTAINER" = true ]; then
    rm -rf "${BUILD_FOLDER_PATH}"
fi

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

# 容器内构建产物属主为 root，交还宿主用户。
if [ -n "${HOST_UID:-}" ] && [ -n "${HOST_GID:-}" ]; then
    chown -R "${HOST_UID}:${HOST_GID}" "${BUILD_FOLDER_PATH}" 2>/dev/null || true
fi

LIB_PATH="${INSTALL_PREFIX}/InspireFace/lib/libInspireFace.so"
READELF="$(command -v aarch64-linux-gnu-readelf || command -v readelf)"
if [ -x "$READELF" ] && [ -f "${LIB_PATH}" ]; then
    "${READELF}" -h "${LIB_PATH}" | awk '/Class:|Machine:|Type:/{print}'
    "${READELF}" -V "${LIB_PATH}" | awk '/GLIBC_|GLIBCXX_/{print}' | sort -u | tail -20
fi

echo "Installed RK3588 ${BASELINE} baseline SDK to ${INSTALL_PREFIX}"

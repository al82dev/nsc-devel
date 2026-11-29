#!/usr/bin/env bash
# Reproducible build of the Linux compiler.
#
# 1. Builds a static ld.lld from the LLD libraries of the toolchain (Linux/tools/lld). The first link uses a
#    bootstrap ELF linker; the tool is then linked twice with itself, and the last two links must be identical.
# 2. Configures and builds nsc and the link probe of the runtime tests, compiled by the Clang of the toolchain and
#    linked statically by that ld.lld.
# 3. Checks that both executables are static and that nsc names the toolchain Clang and LLD in .comment.
#
# Environment (defaults in parentheses):
#   NSC_TOOLCHAIN       LLVM/Clang/LLD toolchain                 (/opt/clang-llvm)
#   NSC_LLD_BUILD       build folder of ld.lld                   (/root/nsc-build-linux-lld)
#   NSC_BUILD           build folder of nsc                      (/root/nsc-build-linux-compiler)
#   NSC_BOOTSTRAP_LLD   ELF linker for the first link of ld.lld  (/usr/bin/ld.lld)
#   NSC_ZLIB_ARCHIVE    static zlib                              (/usr/lib/x86_64-linux-gnu/libz.a)
#   NSC_ZSTD_ARCHIVE    static zstd                              (/usr/lib/x86_64-linux-gnu/libzstd.a)
#   NSC_NSLINK          NSLink for NativeSharp products, kept for when a Linux NSLink exists (empty)
#   NSC_CLEAN=1         delete both build folders first
set -euo pipefail

SOURCE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLCHAIN="${NSC_TOOLCHAIN:-/opt/clang-llvm}"
LLD_BUILD="${NSC_LLD_BUILD:-/root/nsc-build-linux-lld}"
NSC_BUILD_DIR="${NSC_BUILD:-/root/nsc-build-linux-compiler}"
BOOTSTRAP_LLD="${NSC_BOOTSTRAP_LLD:-/usr/bin/ld.lld}"
ZLIB_ARCHIVE="${NSC_ZLIB_ARCHIVE:-/usr/lib/x86_64-linux-gnu/libz.a}"
ZSTD_ARCHIVE="${NSC_ZSTD_ARCHIVE:-/usr/lib/x86_64-linux-gnu/libzstd.a}"
CC="${TOOLCHAIN}/bin/clang"
CXX="${TOOLCHAIN}/bin/clang++"

fail()
{
    echo "build-linux: $*" >&2
    exit 1
}

check_static()
{
    local executable="$1"
    if ! file "${executable}" | grep -q "statically linked"
    then
        fail "${executable} is not statically linked"
    fi
    if readelf -d "${executable}" 2>/dev/null | grep -q "(NEEDED)"
    then
        fail "${executable} has NEEDED entries"
    fi
}

check_comment()
{
    local executable="$1"
    local expected="$2"
    if ! readelf -p .comment "${executable}" | grep -qF "${expected}"
    then
        fail "${executable}: .comment does not contain '${expected}'"
    fi
}

link_lld_with()
{
    local linker="$1"
    cmake "${LLD_BUILD}" "-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld --ld-path=${linker}" > /dev/null
    rm -f "${LLD_BUILD}/bin/ld.lld"
    ninja -C "${LLD_BUILD}" ld.lld
}

for required in "${CC}" "${CXX}" "${BOOTSTRAP_LLD}" "${ZLIB_ARCHIVE}" "${ZSTD_ARCHIVE}"
do
    if [ ! -e "${required}" ]
    then
        fail "missing ${required}"
    fi
done
LLVM_VERSION="$("${TOOLCHAIN}/bin/llvm-config" --version)"

if [ "${NSC_CLEAN:-0}" = "1" ]
then
    rm -rf "${LLD_BUILD}" "${NSC_BUILD_DIR}"
fi

echo "== ld.lld (LLD ${LLVM_VERSION}, static)"
cmake -S "${SOURCE_ROOT}/tools/lld" -B "${LLD_BUILD}" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_C_COMPILER=${CC}" \
    "-DCMAKE_CXX_COMPILER=${CXX}" \
    "-DLLVM_DIR=${TOOLCHAIN}/lib/cmake/llvm" \
    "-DLLD_DIR=${TOOLCHAIN}/lib/cmake/lld" \
    "-DNSC_LLD_ZLIB_LIBRARY=${ZLIB_ARCHIVE}" \
    "-DNSC_LLD_ZSTD_LIBRARY=${ZSTD_ARCHIVE}"
mkdir -p "${LLD_BUILD}/stage1" "${LLD_BUILD}/stage2"
link_lld_with "${BOOTSTRAP_LLD}"
cp "${LLD_BUILD}/bin/ld.lld" "${LLD_BUILD}/stage1/ld.lld"
link_lld_with "${LLD_BUILD}/stage1/ld.lld"
cp "${LLD_BUILD}/bin/ld.lld" "${LLD_BUILD}/stage2/ld.lld"
link_lld_with "${LLD_BUILD}/stage2/ld.lld"
if ! cmp -s "${LLD_BUILD}/bin/ld.lld" "${LLD_BUILD}/stage2/ld.lld"
then
    fail "ld.lld linked by itself is not reproducible"
fi
LLD="${LLD_BUILD}/bin/ld.lld"
check_static "${LLD}"
if ! "${LLD}" --version | grep -qF "LLD ${LLVM_VERSION}"
then
    fail "${LLD} --version does not report LLD ${LLVM_VERSION}"
fi
check_comment "${LLD}" "Linker: LLD ${LLVM_VERSION}"

echo "== nsc"
cmake -S "${SOURCE_ROOT}" -B "${NSC_BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_C_COMPILER=${CC}" \
    "-DCMAKE_CXX_COMPILER=${CXX}" \
    "-DLLVM_DIR=${TOOLCHAIN}/lib/cmake/llvm" \
    "-DClang_DIR=${TOOLCHAIN}/lib/cmake/clang" \
    "-DLLD_DIR=${TOOLCHAIN}/lib/cmake/lld" \
    "-DCMAKE_EXE_LINKER_FLAGS=-static -fuse-ld=lld --ld-path=${LLD}" \
    -DNSC_DEFAULT_TARGET=linux-x64 \
    -DNSC_ENABLE_CPP_INTEROP=ON \
    "-DNSC_NSLINK_EXECUTABLE=${NSC_NSLINK:-}" \
    "-DNSC_LLVM_LINK_EXECUTABLE=${TOOLCHAIN}/bin/llvm-link" \
    "-DZLIB_LIBRARY=${ZLIB_ARCHIVE}" \
    "-DZLIB_LIBRARY_RELEASE=${ZLIB_ARCHIVE}" \
    "-Dzstd_LIBRARY=${ZSTD_ARCHIVE}"
ninja -C "${NSC_BUILD_DIR}" nsc nsc_linux_link_probe
NSC="${NSC_BUILD_DIR}/bin/nsc"
check_static "${NSC}"
check_comment "${NSC}" "Linker: LLD ${LLVM_VERSION}"
check_comment "${NSC}" "clang version ${LLVM_VERSION}"
echo "build-linux: ${NSC} (static, Clang and LLD ${LLVM_VERSION})"

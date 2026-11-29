# Static ld.lld (ELF only) built from the LLD libraries of the configured LLVM toolchain.
#
# The ld.lld shipped with the toolchain is a shared executable that may need libraries the host does not have;
# this one links the LLD, LLVM, zlib and zstd archives statically and is used to link nsc.
#
# cmake -S Linux/tools/lld -B <build> -G Ninja -DLLVM_DIR=<llvm>/lib/cmake/llvm -DLLD_DIR=<llvm>/lib/cmake/lld
cmake_minimum_required(VERSION 3.20)
project(NativeSharpStaticLld LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(NSC_LLD_ZLIB_LIBRARY "/usr/lib/x86_64-linux-gnu/libz.a" CACHE FILEPATH "Static zlib archive")
set(NSC_LLD_ZSTD_LIBRARY "/usr/lib/x86_64-linux-gnu/libzstd.a" CACHE FILEPATH "Static zstd archive")
set(ZLIB_LIBRARY "${NSC_LLD_ZLIB_LIBRARY}" CACHE FILEPATH "zlib used by LLVM" FORCE)
set(ZLIB_LIBRARY_RELEASE "${NSC_LLD_ZLIB_LIBRARY}" CACHE FILEPATH "zlib used by LLVM" FORCE)
set(zstd_LIBRARY "${NSC_LLD_ZSTD_LIBRARY}" CACHE FILEPATH "zstd used by LLVM" FORCE)
set(zstd_STATIC_LIBRARY "${NSC_LLD_ZSTD_LIBRARY}" CACHE FILEPATH "zstd used by LLVM" FORCE)

find_package(LLVM CONFIG REQUIRED)
find_package(LLD CONFIG REQUIRED)
message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}, LLD from ${LLD_DIR}")

add_executable(ld.lld main.cpp)
target_include_directories(ld.lld SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${LLD_INCLUDE_DIRS})
target_compile_definitions(ld.lld PRIVATE ${LLVM_DEFINITIONS})
if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(ld.lld PRIVATE -fno-rtti)
endif()
target_link_libraries(ld.lld PRIVATE lldELF lldCommon)
target_link_options(ld.lld PRIVATE -static)
set_target_properties(ld.lld PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

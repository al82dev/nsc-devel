# Static linking of linux-x64 executables with LLD inside nsc (nsc_linux_backend).
#
# The default directories of the C library startup files and archives, of the compiler runtime and of
# the unwinder are taken from the configured Clang; NSC_LINUX_LIBC_DIRECTORY,
# NSC_LINUX_COMPILER_RT_DIRECTORY and NSC_LINUX_UNWIND_DIRECTORY override them at configure time (cache)
# and at run time (environment).
find_package(LLD CONFIG REQUIRED HINTS "${LLVM_DIR}/../lld" NO_DEFAULT_PATH)

function(nsc_linux_toolchain_directory variable)
    execute_process(
        COMMAND "${CMAKE_C_COMPILER}" ${ARGN}
        OUTPUT_VARIABLE NSC_LINUX_TOOLCHAIN_FILE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE NSC_LINUX_TOOLCHAIN_RESULT)
    if(NOT NSC_LINUX_TOOLCHAIN_RESULT EQUAL 0 OR NOT EXISTS "${NSC_LINUX_TOOLCHAIN_FILE}")
        message(FATAL_ERROR "The C compiler could not locate a linux-x64 link input (${ARGN}); set ${variable}")
    endif()
    get_filename_component(NSC_LINUX_TOOLCHAIN_DIRECTORY "${NSC_LINUX_TOOLCHAIN_FILE}" DIRECTORY)
    get_filename_component(NSC_LINUX_TOOLCHAIN_DIRECTORY "${NSC_LINUX_TOOLCHAIN_DIRECTORY}" REALPATH)
    set(${variable} "${NSC_LINUX_TOOLCHAIN_DIRECTORY}" PARENT_SCOPE)
endfunction()

if(NOT NSC_LINUX_LIBC_DIRECTORY)
    nsc_linux_toolchain_directory(NSC_LINUX_LIBC_DIRECTORY_DETECTED -print-file-name=crt1.o)
    set(NSC_LINUX_LIBC_DIRECTORY "${NSC_LINUX_LIBC_DIRECTORY_DETECTED}" CACHE PATH
        "Directory of crt1.o, crti.o, crtn.o, libc.a and libm.a for linux-x64 executables")
endif()
if(NOT NSC_LINUX_COMPILER_RT_DIRECTORY)
    nsc_linux_toolchain_directory(NSC_LINUX_COMPILER_RT_DIRECTORY_DETECTED
        --rtlib=compiler-rt -print-libgcc-file-name)
    set(NSC_LINUX_COMPILER_RT_DIRECTORY "${NSC_LINUX_COMPILER_RT_DIRECTORY_DETECTED}" CACHE PATH
        "Directory of clang_rt.crtbegin.o, clang_rt.crtend.o and libclang_rt.builtins.a for linux-x64 executables")
endif()
if(NOT NSC_LINUX_UNWIND_DIRECTORY)
    nsc_linux_toolchain_directory(NSC_LINUX_UNWIND_DIRECTORY_DETECTED
        --unwindlib=libunwind -print-file-name=libunwind.a)
    set(NSC_LINUX_UNWIND_DIRECTORY "${NSC_LINUX_UNWIND_DIRECTORY_DETECTED}" CACHE PATH
        "Directory of libunwind.a for linux-x64 executables")
endif()
message(STATUS "linux-x64 link: C library ${NSC_LINUX_LIBC_DIRECTORY}, compiler runtime "
    "${NSC_LINUX_COMPILER_RT_DIRECTORY}, unwinder ${NSC_LINUX_UNWIND_DIRECTORY}")

add_library(nsc_linux_backend STATIC
    src/Linker/ElfArchiveVerifier.cpp
    src/Linker/ElfExecutableLinker.cpp
    src/Linker/ElfExecutableVerifier.cpp
    src/Linker/Internal/ElfArchiveWriter.cpp
    src/Linker/LinuxExecutableBuilder.cpp
    src/Linker/LinuxLibraryBuilder.cpp
    src/Linker/LinuxStaticToolchain.cpp)
target_include_directories(nsc_linux_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Linker)
target_include_directories(nsc_linux_backend SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${LLD_INCLUDE_DIRS})
target_compile_definitions(nsc_linux_backend PRIVATE
    NSC_LINUX_LIBC_DIRECTORY_DEFAULT="${NSC_LINUX_LIBC_DIRECTORY}"
    NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT="${NSC_LINUX_COMPILER_RT_DIRECTORY}"
    NSC_LINUX_UNWIND_DIRECTORY_DEFAULT="${NSC_LINUX_UNWIND_DIRECTORY}")
# ElfExecutableLinker.cpp and ElfArchiveWriter.cpp use the C++ API of LLD and LLVM; they are compiled
# without RTTI like those libraries.
if(NOT LLVM_ENABLE_RTTI)
    set_source_files_properties(src/Linker/ElfExecutableLinker.cpp src/Linker/Internal/ElfArchiveWriter.cpp
        PROPERTIES COMPILE_OPTIONS -fno-rtti)
endif()
target_link_libraries(nsc_linux_backend PUBLIC nsc_linker nsc_runtime nsc_llvm PRIVATE lldELF)
target_compile_features(nsc_linux_backend PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_linux_backend)

# Links an executable from ELF objects with LinuxExecutableBuilder (tests/linux-runtime).
add_executable(nsc_linux_link_probe EXCLUDE_FROM_ALL tests/linux-runtime/LinuxLinkProbe.cpp)
target_link_libraries(nsc_linux_link_probe PRIVATE nsc_linux_backend)
target_compile_features(nsc_linux_link_probe PRIVATE cxx_std_20)

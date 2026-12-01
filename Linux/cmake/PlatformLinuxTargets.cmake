# EN: Targets of the Linux box: the runtime of linux-x64 programs embedded as LLVM IR, and the static ELF
#     linker (nsc_linux_backend) that the driver of the box uses.
# ES: Targets de la caja Linux: el runtime de los programas linux-x64 embebido como IR de LLVM, y el enlazador ELF
#     estatico (nsc_linux_backend) que usa el driver de la caja.
# Runtime of linux-x64 programs.
#
# The runtime support functions are C sources (src/Platform/Linux/Runtime/C). They are compiled to LLVM bitcode with
# the configured Clang, linked into one LLVM assembly file and embedded in nsc, where
# LinuxRuntimeBuilder parses them. The C compiler must be the Clang of the LLVM that nsc links, so the
# assembly is readable by that LLVM.
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "The linux-x64 runtime is compiled to LLVM IR and needs Clang as the C compiler")
endif()
string(REGEX MATCH "^[0-9]+" NSC_LINUX_RUNTIME_CLANG_MAJOR "${CMAKE_C_COMPILER_VERSION}")
if(NOT NSC_LINUX_RUNTIME_CLANG_MAJOR STREQUAL LLVM_VERSION_MAJOR)
    message(FATAL_ERROR
        "The C compiler (Clang ${CMAKE_C_COMPILER_VERSION}) must have the major version of LLVM "
        "${LLVM_VERSION_MAJOR} to compile the linux-x64 runtime")
endif()
find_program(NSC_LLVM_LINK_EXECUTABLE NAMES llvm-link HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
if(NOT NSC_LLVM_LINK_EXECUTABLE)
    message(FATAL_ERROR "llvm-link was not found in ${LLVM_TOOLS_BINARY_DIR}")
endif()

set(NSC_LINUX_RUNTIME_SOURCES
    src/Platform/Linux/Runtime/C/LinuxRuntimeEnvironment.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeExceptions.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeFilesystem.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeFoundation.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeLibraries.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeProcess.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeSignals.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeSynchronization.c
    src/Platform/Linux/Runtime/C/LinuxRuntimeThreading.c)
set(NSC_LINUX_RUNTIME_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/Linux/Runtime/C/LinuxRuntime.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/Linux/Runtime/C/LinuxRuntimeContract.h")
set(NSC_LINUX_RUNTIME_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/linux-runtime")
# Paths are given relative to the source tree so the module identifiers in the IR do not depend on
# where the build directory is.
set(NSC_LINUX_RUNTIME_FLAGS
    --target=x86_64-unknown-linux-gnu -std=c17 -O2 -fPIC -Wall -Wextra)
set(NSC_LINUX_RUNTIME_BITCODE)
foreach(NSC_LINUX_RUNTIME_SOURCE IN LISTS NSC_LINUX_RUNTIME_SOURCES)
    get_filename_component(NSC_LINUX_RUNTIME_NAME "${NSC_LINUX_RUNTIME_SOURCE}" NAME_WE)
    set(NSC_LINUX_RUNTIME_OUTPUT "${NSC_LINUX_RUNTIME_DIRECTORY}/${NSC_LINUX_RUNTIME_NAME}.bc")
    add_custom_command(
        OUTPUT "${NSC_LINUX_RUNTIME_OUTPUT}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${NSC_LINUX_RUNTIME_DIRECTORY}"
        COMMAND "${CMAKE_C_COMPILER}" ${NSC_LINUX_RUNTIME_FLAGS} -emit-llvm -c "${NSC_LINUX_RUNTIME_SOURCE}"
            -o "${NSC_LINUX_RUNTIME_OUTPUT}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${NSC_LINUX_RUNTIME_SOURCE}" ${NSC_LINUX_RUNTIME_HEADERS}
        COMMENT "Compiling the linux-x64 runtime source ${NSC_LINUX_RUNTIME_NAME}.c to LLVM bitcode"
        VERBATIM)
    list(APPEND NSC_LINUX_RUNTIME_BITCODE "${NSC_LINUX_RUNTIME_OUTPUT}")
endforeach()
set(NSC_LINUX_RUNTIME_IR "${NSC_LINUX_RUNTIME_DIRECTORY}/LinuxRuntimeSupport.ll")
add_custom_command(
    OUTPUT "${NSC_LINUX_RUNTIME_IR}"
    COMMAND "${NSC_LLVM_LINK_EXECUTABLE}" -S -o "${NSC_LINUX_RUNTIME_IR}" ${NSC_LINUX_RUNTIME_BITCODE}
    DEPENDS ${NSC_LINUX_RUNTIME_BITCODE}
    COMMENT "Linking the linux-x64 runtime LLVM IR"
    VERBATIM)
set(NSC_LINUX_RUNTIME_IR_SOURCE "${NSC_LINUX_RUNTIME_DIRECTORY}/LinuxRuntimeSupportIr.cpp")
add_custom_command(
    OUTPUT "${NSC_LINUX_RUNTIME_IR_SOURCE}"
    COMMAND "${CMAKE_COMMAND}" -DINPUT=${NSC_LINUX_RUNTIME_IR} -DOUTPUT=${NSC_LINUX_RUNTIME_IR_SOURCE}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedLinuxRuntimeIr.cmake"
    DEPENDS "${NSC_LINUX_RUNTIME_IR}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedLinuxRuntimeIr.cmake"
    COMMENT "Embedding the linux-x64 runtime LLVM IR"
    VERBATIM)
# The generated source holds the IR in one string literal, longer than the length the standard
# requires compilers to accept; Clang accepts it.
set_source_files_properties("${NSC_LINUX_RUNTIME_IR_SOURCE}" PROPERTIES COMPILE_OPTIONS -Wno-overlength-strings)
target_sources(nsc_runtime PRIVATE
    src/Platform/Linux/Runtime/LinuxRuntimeBuilder.cpp
    "${NSC_LINUX_RUNTIME_IR_SOURCE}")

# Linking of linux-x64 products with LLD inside nsc (nsc_linux_backend): PIE executables by default, static
# executables on request.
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
if(NOT NSC_LINUX_GCC_DIRECTORY)
    nsc_linux_toolchain_directory(NSC_LINUX_GCC_DIRECTORY_DETECTED -print-file-name=crtbeginS.o)
    set(NSC_LINUX_GCC_DIRECTORY "${NSC_LINUX_GCC_DIRECTORY_DETECTED}" CACHE PATH
        "Directory of crtbeginS.o, crtendS.o, libgcc.a and libgcc_s.so for dynamic linux-x64 products")
endif()
message(STATUS "linux-x64 link: C library ${NSC_LINUX_LIBC_DIRECTORY}, compiler runtime "
    "${NSC_LINUX_COMPILER_RT_DIRECTORY}, unwinder ${NSC_LINUX_UNWIND_DIRECTORY}, "
    "compiler support library ${NSC_LINUX_GCC_DIRECTORY}")

add_library(nsc_linux_backend STATIC
    src/Platform/Linux/Linker/ElfExecutableLinker.cpp
    src/Platform/Linux/Linker/ElfExecutableVerifier.cpp
    src/Platform/Linux/Linker/Internal/ElfArchiveWriter.cpp
    src/Platform/Linux/Linker/LinuxExecutableBuilder.cpp
    src/Platform/Linux/Linker/LinuxLibraryBuilder.cpp
    src/Platform/Linux/Linker/LinuxSharedLibraryBuilder.cpp
    src/Platform/Linux/Linker/LinuxRuntimeLibrary.cpp
    src/Platform/Linux/Linker/LinuxToolchain.cpp
    src/Platform/Linux/Linker/TargetArchiveWriter.cpp)
target_include_directories(nsc_linux_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/Linux/Linker)
target_include_directories(nsc_linux_backend SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${LLD_INCLUDE_DIRS})
target_compile_definitions(nsc_linux_backend PRIVATE
    NSC_LINUX_LIBC_DIRECTORY_DEFAULT="${NSC_LINUX_LIBC_DIRECTORY}"
    NSC_LINUX_COMPILER_RT_DIRECTORY_DEFAULT="${NSC_LINUX_COMPILER_RT_DIRECTORY}"
    NSC_LINUX_UNWIND_DIRECTORY_DEFAULT="${NSC_LINUX_UNWIND_DIRECTORY}"
    NSC_LINUX_GCC_DIRECTORY_DEFAULT="${NSC_LINUX_GCC_DIRECTORY}")
# ElfExecutableLinker.cpp and ElfArchiveWriter.cpp use the C++ API of LLD and LLVM; they are compiled
# without RTTI like those libraries.
if(NOT LLVM_ENABLE_RTTI)
    set_source_files_properties(src/Platform/Linux/Linker/ElfExecutableLinker.cpp
        src/Platform/Linux/Linker/Internal/ElfArchiveWriter.cpp
        PROPERTIES COMPILE_OPTIONS -fno-rtti)
endif()
target_link_libraries(nsc_linux_backend PUBLIC nsc_linker nsc_runtime nsc_llvm PRIVATE lldELF)
target_compile_features(nsc_linux_backend PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_linux_backend)

# Links an executable from ELF objects with LinuxExecutableBuilder (tests/linux-runtime).
add_executable(nsc_linux_link_probe EXCLUDE_FROM_ALL tests/linux-runtime/LinuxLinkProbe.cpp)
target_link_libraries(nsc_linux_link_probe PRIVATE nsc_linux_backend)
target_compile_features(nsc_linux_link_probe PRIVATE cxx_std_20)

# EN: The product generation of the box links with the ELF backend.
# ES: La generacion de productos de la caja enlaza con el backend ELF.
target_link_libraries(nsc_driver PRIVATE nsc_linux_backend)

# Runtime of linux-x64 programs.
#
# The runtime support functions are C sources (src/Runtime/Linux). They are compiled to LLVM bitcode with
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
    src/Runtime/Linux/LinuxRuntimeEnvironment.c
    src/Runtime/Linux/LinuxRuntimeExceptions.c
    src/Runtime/Linux/LinuxRuntimeFilesystem.c
    src/Runtime/Linux/LinuxRuntimeFoundation.c
    src/Runtime/Linux/LinuxRuntimeProcess.c
    src/Runtime/Linux/LinuxRuntimeSynchronization.c
    src/Runtime/Linux/LinuxRuntimeThreading.c)
set(NSC_LINUX_RUNTIME_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Runtime/Linux/LinuxRuntime.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Runtime/Linux/LinuxRuntimeContract.h")
set(NSC_LINUX_RUNTIME_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/linux-runtime")
# Paths are given relative to the source tree so the module identifiers in the IR do not depend on
# where the build directory is.
set(NSC_LINUX_RUNTIME_FLAGS
    --target=x86_64-unknown-linux-gnu -std=c17 -O2 -fno-pic -Wall -Wextra)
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
    src/Runtime/LinuxRuntimeBuilder.cpp
    "${NSC_LINUX_RUNTIME_IR_SOURCE}")

# The ELF options of the LLVM target machine are set through LLVM's C++ API; the source is compiled
# without RTTI like the LLVM libraries.
target_sources(nsc_llvm PRIVATE src/LLVM/Internal/ElfTargetMachineOptions.cpp)
set_source_files_properties(src/LLVM/Internal/ElfTargetMachineOptions.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")

include(cmake/TargetLinuxX64Link.cmake)

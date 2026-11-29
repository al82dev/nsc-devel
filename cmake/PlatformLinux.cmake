# EN: Sources of the Linux box, added to the common libraries when NSC_DEFAULT_TARGET is linux-x64. The runtime,
#     the ELF linker and the archive writer are configured in cmake/PlatformLinuxTargets.cmake.
# ES: Fuentes de la caja Linux, agregadas a las bibliotecas comunes cuando NSC_DEFAULT_TARGET es linux-x64. El
#     runtime, el enlazador ELF y el escritor de archivos se configuran en cmake/PlatformLinuxTargets.cmake.
set(NSC_PLATFORM_TARGET_SOURCES
    src/Platform/Linux/Target/DefaultTarget.cpp)
set(NSC_PLATFORM_LLVM_SOURCES
    src/Platform/Linux/LLVM/ElfObjectVerifier.cpp
    src/Platform/Linux/LLVM/TargetObjectVerifier.cpp
    src/Platform/Linux/LLVM/TargetCodeGeneration.cpp
    src/Platform/Linux/LLVM/Internal/ElfExceptionLowering.cpp
    src/Platform/Linux/LLVM/Internal/ElfTargetMachineOptions.cpp
    src/Platform/Linux/LLVM/Internal/ThinLtoTargetFormat.cpp)
# EN: These sources use the C++ API of LLVM and are compiled without RTTI, like the LLVM libraries.
# ES: Estas fuentes usan la API C++ de LLVM y se compilan sin RTTI, como las bibliotecas de LLVM.
set_source_files_properties(
    src/Platform/Linux/LLVM/Internal/ElfExceptionLowering.cpp
    src/Platform/Linux/LLVM/Internal/ElfTargetMachineOptions.cpp
    src/Platform/Linux/LLVM/Internal/ThinLtoTargetFormat.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-rtti")
set(NSC_PLATFORM_LINKER_SOURCES
    src/Platform/Linux/Linker/ElfArchiveVerifier.cpp
    src/Platform/Linux/Linker/TargetArchiveVerifier.cpp)
set(NSC_PLATFORM_DRIVER_SOURCES
    src/Platform/Linux/Driver/LinuxProductGeneration.cpp)

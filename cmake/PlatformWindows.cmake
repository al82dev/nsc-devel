# EN: Sources of the Windows box, added to the common libraries when NSC_DEFAULT_TARGET is win64.
# ES: Fuentes de la caja Windows, agregadas a las bibliotecas comunes cuando NSC_DEFAULT_TARGET es win64.
set(NSC_PLATFORM_TARGET_SOURCES
    src/Platform/Windows/Target/DefaultTarget.cpp)
set(NSC_PLATFORM_LLVM_SOURCES
    src/Platform/Windows/LLVM/CoffObjectVerifier.cpp
    src/Platform/Windows/LLVM/TargetObjectVerifier.cpp
    src/Platform/Windows/LLVM/TargetCodeGeneration.cpp
    src/Platform/Windows/LLVM/Internal/CodeViewProcedureRanges.cpp
    src/Platform/Windows/LLVM/Internal/CoffObjectFile.cpp)
set(NSC_PLATFORM_LINKER_SOURCES
    src/Platform/Windows/Linker/CoffArchiveVerifier.cpp
    src/Platform/Windows/Linker/TargetArchiveVerifier.cpp)
set(NSC_PLATFORM_DRIVER_SOURCES
    src/Platform/Windows/Driver/WindowsProductGeneration.cpp)

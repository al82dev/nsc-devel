# EN: Sources of the Windows box, added to the common libraries when NSC_DEFAULT_TARGET is win64.
# ES: Fuentes de la caja Windows, agregadas a las bibliotecas comunes cuando NSC_DEFAULT_TARGET es win64.
set(NSC_PLATFORM_TARGET_SOURCES
    src/Platform/Windows/Target/DefaultTarget.cpp)
set(NSC_PLATFORM_LLVM_SOURCES
    src/Platform/Windows/LLVM/TargetObjectVerifier.cpp
    src/Platform/Windows/LLVM/TargetCodeGeneration.cpp
    src/Platform/Windows/LLVM/Internal/CodeViewProcedureRanges.cpp
    src/Platform/Windows/LLVM/Internal/CoffObjectFile.cpp
    src/Platform/Windows/LLVM/Internal/ThinLtoTargetFormat.cpp)
# EN: Uses the C++ API of LLVM like ThinLtoBackend.cpp, so it is compiled without RTTI.
# ES: Usa la API C++ de LLVM como ThinLtoBackend.cpp, asi que se compila sin RTTI.
if(MSVC)
    set_source_files_properties(src/Platform/Windows/LLVM/Internal/ThinLtoTargetFormat.cpp
        PROPERTIES COMPILE_OPTIONS "/GR-")
else()
    set_source_files_properties(src/Platform/Windows/LLVM/Internal/ThinLtoTargetFormat.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()
set(NSC_PLATFORM_LINKER_SOURCES
    src/Platform/Windows/Linker/TargetArchiveVerifier.cpp
    src/Platform/Windows/Linker/TargetArchiveWriter.cpp)
set(NSC_PLATFORM_DRIVER_SOURCES
    src/Platform/Windows/Driver/WindowsProductGeneration.cpp)

# NativeSharp platform architecture: common part, Windows box, Linux box

Branch `linux-clean` (from `cb67d3bf8`). Replaces the strategy of `nativesharp-linux`, where Linux code was
placed next to Windows code behind `#if defined(NSC_DEFAULT_TARGET_LINUX_X64)`. That branch is kept only as a
reference of code that already works on Linux.

## 1. Rule

- Common code (language, lexer, parser, semantics, HIR/MIR, lowering to LLVM, driver logic, project loading) has
  no new platform `#if`. When it needs something of the platform, it calls an interface declared in the common
  part.
- Each box implements those interfaces in its own folder. The build system chooses one box:
  - compiler: CMake, from `NSC_DEFAULT_TARGET` (`win64` or `linux-x64`);
  - libraries: the `.nsproj` of each library, with one `.nsproj` per library.
- Pre-existing `#if _WIN32` in code that already was Windows-only is not changed unless that code moves into the
  Windows box.
- Host and target are different things: the host is where `nsc` runs (Windows or Linux), the target is what it
  produces (win64 or linux-x64). The win64 box must keep building on a Linux host, so that the Windows output
  can be compared byte by byte from Linux.

## 2. Layout of the compiler

| Part | Folder | Content |
| --- | --- | --- |
| Common | `src/*`, `include/nativesharp/*` (except the folders below) | language, frontend, HIR/MIR, LLVM lowering, driver, interfaces in `include/nativesharp/Platform/` |
| Windows box | `src/Platform/Windows/` | COFF, PE, PDB, archives, NSLink/lld-link, Win32 runtime, funclet exceptions |
| Linux box | `src/Platform/Linux/`, `include/nativesharp/Platform/Linux/` | ELF, GNU archives, lld ELF, Linux runtime (`Runtime/C/*.c` embedded as LLVM IR), landing pads, static toolchain |

Public headers of the Windows box (`CoffObjectVerifier.h`, `LldLinker.h`, ...) keep their paths under
`include/nativesharp/`, because tests include them (decision D4); only box sources and box tests may include
them. The sources of each box are listed in `cmake/Platform<Box>.cmake`.

The move into the folders is incremental: each step moves one group of files and keeps the win64 output byte
identical (section 5). Until a group is moved, it stays at its current path and is listed in section 6.

## 3. Interfaces (declared in the common part)

| Interface | Purpose | Status |
| --- | --- | --- |
| Default target | `TargetInfo::DefaultX64`, `TargetDataLayout::DefaultX64` (box: `Target/DefaultTarget.cpp`); `LlvmTargetMachine::createDefaultX64` (common) | done |
| Object verifier | `LLVM/TargetObjectVerifier.h`: verify, error, format and machine names, machine, sections (box: `LLVM/TargetObjectVerifier.cpp`) | done |
| Archive verifier | `Linker/TargetArchiveVerifier.h`: members, symbols, error, format name (box: `Linker/TargetArchiveVerifier.cpp`) | done |
| Native runtime identity | DLL names of C/C++ import libraries (`readImportDllNames` in `LibraryReferenceValidation`) | planned |
| Product generation | `Driver::runProjectOopExecutableGeneration`, `...StaticLibraryGeneration`, `...DynamicLibraryGeneration` declared in `Driver.h`, defined by the box (`Driver/WindowsProductGeneration.cpp`); common steps in `src/Driver/Internal/ProductGeneration.h` | done (Windows) |
| Runtime | builds or locates the runtime the target links | planned |
| Code generation steps | `src/LLVM/Internal/TargetCodeGeneration.h`: `configureMachine`, `prepareModule`, `prepareEmission` (Windows: catchswitch legalization; Linux: landing pads), `finishObject` (Windows: CodeView ranges) | done (Windows) |
| ThinLTO | `src/LLVM/Internal/ThinLtoTargetFormat.h` (cache objects, sidecar objects, LTO options) and `Linker/TargetArchiveWriter.h` (archives of consumed libraries) | done |
| Host services | `Basic/HostSystem.h`: process id of temporary names, project path text; chosen by the host (`src/Basic/Host/Windows` or `Posix`), not by the box | done |

## 4. How the build chooses the box

- CMake: `NSC_DEFAULT_TARGET` (`win64` or `linux-x64`) sets `NSC_PLATFORM_BOX` (`Windows` or `Linux`) and
  includes `cmake/Platform<Box>.cmake`, whose lists
  (`NSC_PLATFORM_TARGET_SOURCES`, `NSC_PLATFORM_LLVM_SOURCES`, ...) are added to the common libraries. There is
  no compile definition: the common sources cannot test the target with the preprocessor. `src/Platform/*` is
  part of the code generation identity, so a change in a box invalidates the artifact cache.
  `cmake/Platform<Box>Targets.cmake` is included after the common libraries and holds the targets of the box
  (Linux: the runtime compiled to LLVM IR and embedded in `nsc_runtime`, and `nsc_linux_backend` with LLD ELF
  linked into `nsc_driver`). The NSLink requirement applies only to the Windows box.
- Libraries: each `.nsproj` lists its common sources and its per-platform sources; the project loader of the
  compiler keeps the items of the platform being compiled.

## 5. Verification of the Windows box

`/root/nsc-build-linux-base-win64` holds `nsc` built from `cb67d3bf8` without source changes (only CMake cache
values: static `libz`/`libzstd`, `NSC_NSLINK_EXECUTABLE=/opt/clang-llvm/bin/lld-link`, its own install prefix).
`/root/nsc-build-linux-clean-win64` builds `linux-clean` with the same options. `tools-clean/coffcmp.sh` emits
the COFF object of every tutorial at O0-O3 with both compilers, against the same win64 NativeSharp.Core, and
compares them byte by byte.

## 6. Files still to move into the Windows box

Transitional: `src/Platform/Windows/LLVM/CoffObjectVerifier.cpp` and `src/Platform/Windows/Linker/
CoffArchiveVerifier.cpp` are compiled in both builds (main `CMakeLists.txt`) while the common files below still
use them; this ends when those users move into the box. Common code that still names Windows types:
`Driver.h` (`WindowsExecutableSubsystem` parameter), `Driver.cpp` (`printLinker`, Windows runtime),
`DriverLibraryCommands.cpp` (PE/PDB of library artifacts), `LibraryReferenceValidation.cpp` (PE runtimes, DLL
names of import libraries), `RuntimeClosurePackaging.cpp`, `PrecompiledModuleConfiguration.cpp`,
`CompilerActionDispatcher.cpp`, `CompilerInvocation.cpp`, `ThinLtoLibraryLinking.cpp` (`LldLinker`), and the
`WindowsRuntimeBuilder` symbol names used by the frontend and the LLVM lowering. The POST_BUILD step of `nsc`
still writes the Windows runtime library in both builds.

COFF: `Linker/CoffArchiveVerifier` (only `readImportDllNames`, still called by `LibraryReferenceValidation`). PE/PDB:
`Linker/PeExecutableVerifier`, `Linker/PdbVerifier`, `Linker/PeImportedSymbol`, `Linker/PeExecutableInfo`.
Linking (now called only from `src/Platform/Windows/Driver/`, still compiled from `src/Linker/`): `Linker/LldLinker`,
`Linker/WindowsExecutableBuilder`, `Linker/WindowsLibraryBuilder`,
`Linker/WindowsExecutableSubsystem`. Runtime: `Runtime/WindowsRuntimeBuilder`, `Linker/WindowsRuntimeLibrary`,
`Linker/WindowsRuntimeImports`, `Linker/GenerateWindowsRuntimeImports`.

## 7. Host checks inside the Windows box

Code moved into the Windows box keeps its pre-existing `#if defined(_WIN32)`: they test the host (C/C++
interoperability and receiver contracts exist only on Windows hosts), not the target, and the Windows box also
builds on Linux hosts.

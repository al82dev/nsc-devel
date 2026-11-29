# NativeSharp Linux, branch linux-clean: decisions

Format: date, context, choice, reason, how to revert. "Provisional" marks a choice the owner may change.

## D1 (2026-11-29) Strategy: common part plus Windows and Linux boxes

Owner decision. Code of each platform lives in its own folder and the build system chooses it; the common part
has no new platform `#if`. Branches `nativesharp-linux` and `linux` are reference only. See
`NATIVESHARP-LINUX-ARCHITECTURE.md`.

## D2 (2026-11-29, provisional) Reference compiler of the Windows box

Context: `cb67d3bf8` does not configure on Linux by default (CMake requires an existing NSLink executable) and
its static link takes the shared `libz.so`.
Choice: the reference is `cb67d3bf8` without source changes, configured with cache values only:
`NSC_NSLINK_EXECUTABLE=/opt/clang-llvm/bin/lld-link` (exists and is a name the linker check accepts),
`ZLIB_LIBRARY[_RELEASE]=libz.a`, `zstd_LIBRARY=libzstd.a`, `CMAKE_INSTALL_PREFIX` pointing to a folder holding
the generated `NativeSharp.Runtime.Win32.lib`. The tutorial COFF objects it emits are deterministic (two runs,
80 objects, identical).
Revert: rebuild the reference from a different commit; nothing in the repository depends on it.

## D3 (2026-11-29) Libraries of the branch linux

The work of the branch `linux` of the libraries (Memory, Jobs, Logging with `#if LINUX`, and the uncommitted
System files) is not committed there. A copy of the uncommitted files is kept in
`/root/nsc-linux-work/wip-linux-branch/` as reference for the per-platform files of `linux-clean`.

## D4 (2026-11-29, provisional) Public headers of the Windows box stay where they are

Context: `include/nativesharp/LLVM/CoffObjectVerifier.h` and the other Windows headers are included by many
tests (43 for `CoffObjectVerifier.h`); moving them would mean editing tests.
Choice: only the sources move to `src/Platform/Windows/`; the public headers keep their paths. Common code
reaches the box through common interfaces (`TargetObjectVerifier.h`, ...) and stops including Windows headers;
the G7 script checks it.
Revert: move the headers to `include/nativesharp/Platform/Windows/` and update the includes of tests.

## D5 (2026-11-29) Evidence for code of the Windows box that cannot run on Linux

Context: on this host the external `lld-link` does not start (`libicui18n.so.70` is missing), and the Win32
import libraries are generated only on Windows hosts, so neither the base nor `linux-clean` can link PE
executables or DLLs here.
Choice: code that only links PE products is moved verbatim, and a script checks that the moved blocks are
identical to the base; everything that can run here (objects, COFF static libraries, driver messages,
`--verify-library-artifacts`) is compared byte by byte with the base. Executables and DLLs have to be checked
on Windows before merging.

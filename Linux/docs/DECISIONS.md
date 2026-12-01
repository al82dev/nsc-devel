# Linux compiler: decisions

## L1 (2026-11-29) Two separate compilers

`Win64/` and `Linux/` are separate trees of the same language. The Linux compiler starts as a copy of the
Windows sources and is adapted in place; no file outside `Linux/` changes for Linux, apart from the root
`CMakeLists.txt` that selects the tree of the host.

## L3 (2026-11-29) No Windows test suite in the Linux build

The tests of `Win64/` are not copied into `Linux/`, so `Linux/CMakeLists.txt` no longer registers them. The Linux
compiler is validated with the runtime probe (`Linux/tests/linux-runtime`) and the scripts in
`/root/nsc-linux-work/tools-compiler`, which read the examples and fixtures of `Win64/` without changing them.

## L4 (2026-11-29) Link identity of Linux products

The bundle identity names LLD inside nsc (covered by the compiler identity) and, for executables, the files of
LinuxStaticToolchain. ThinLTO keeps every definition (`preservedSymbols` returns none) because the Linux runtime is
built with the program after ThinLTO; that was already the effective behavior, since the Windows runtime library
path it read does not exist on Linux.

## L5 (2026-11-29) LLD until NSLink and NSAsm exist for Linux

nsc does not use NSLink or NSAsm; they are NativeSharp tools for later. Until they are built for Linux, LLD is the
linker: `ld.lld` links nsc (`-fuse-ld=lld`) and the LLD inside nsc links its products. `lld-link` is the Windows (PE/
COFF) mode of LLD and is not used on Linux. The NSLink and NSAsm settings and the `nslink` discovery stay so the
Linux versions can be plugged in.

## L2 (2026-11-29) Libraries source root

`NSC_LIBRARIES_SOURCE_ROOT` defaults to `../../nativesharp-libraries` from `Linux/`, the checkout next to the
repository.

## L6 (2026-11-29) Static ld.lld built from the toolchain libraries

The `ld.lld` of `/opt/clang-llvm` is a shared executable that needs ICU 70, missing on the host. `Linux/tools/lld`
builds a static ELF-only `ld.lld` from the LLD 23 archives of the toolchain; it links nsc. The distribution
`ld.lld` (LLD 21) is used only for the first link of that tool, which is then relinked by itself until the
result is identical. The tool always runs the ELF driver, whatever its file name.
Provisional: `NSC_NSLINK_EXECUTABLE` is left empty in the reproducible build (earlier builds pointed it at the
toolchain `lld-link`, the PE/COFF driver, which Linux does not use).

## L7 (2026-11-29) Libraries for Linux: copies under `nativesharp-libraries/Linux`

Decided by the owner (2026-12-01): every Linux package is a complete copy in `nativesharp-libraries/Linux/`; it
reuses no file from outside `Linux/`, to avoid collisions with the Windows tree.

Same model as the compiler: the files of the libraries repository are the Windows libraries and do not change.
`Linux/` there holds a copy of the sources of each package that needs Linux code (same relative path, its own
`.nsproj`, its Linux files in place of the Windows ones) and Linux copies of the build scripts, which read the root
manifest and build a package from `Linux/` when its project exists there. Only `src/` is copied: tests stay in the
shared tree and link the Linux build through their library references.
Provisional: the copy duplicates the shared sources of each package; a later decision may reduce it to the
platform files.

## L8 (2026-11-29) TLS and certificates on Linux

Decided by the owner (2026-12-01): in dynamic mode TLS uses the TLS provider of the system as a shared library; in
static mode TLS returns a clear error while the static archives it needs are not installed. The text below is the
earlier provisional state, replaced by this decision in the library phase.

There is no TLS provider or certificate store on Linux without an external library, and writing TLS 1.2/1.3 and
X.509 validation inside the libraries is out of reach for now. The Linux `Secur32`, `Crypt32` (Net) and the
certificate functions of `TransferCrypt32` keep their members and fail (`SEC_E_UNSUPPORTED_FUNCTION`,
`CRYPT_E_NOT_FOUND`), so TLS streams and certificate checks report an error; plain TCP, UDP, DNS and HTTP work.
SHA-256 for SPKI pins comes from NativeSharp.Hashing.

## L9 (2026-11-29, provisional) No shared libraries at run time

Revoked (owner decision, 2026-11-30): Linux products include shared libraries (`.so`), programs link against them
and load them with `dlopen`. See L13.

nsc links Linux executables statically, so `LoadLibraryExW` of NativeSharp.System fails with
`ERROR_MOD_NOT_FOUND` and symbolization through a debugging library is unavailable (Diagnostics reports it).

## L10 (2026-11-29) System V records by value at `extern C` boundaries (G6)

Inside the image NativeSharp keeps its own convention (records of 1, 2, 4 or 8 bytes by value, any other record by
the address of a copy and through a hidden result pointer), the one the Win64 interop rules of the tree are built
on; that rule is not changed. Each `extern C` boundary gets an adapter between it and the System V AMD64 ABI
(`src/LLVM/Lowering/OopLlvmSysVAbi.cpp`):
- an imported C function is declared with its System V signature and called through a private adapter;
- an `export extern C` function keeps its exception boundary under a private name, and its C name is a System V
  adapter;
- the callback thunk of an `extern C delegate` is wrapped by a System V adapter, whose address C receives;
- a call through a C function pointer goes through a private adapter that takes the pointer last.
Classification: a record over 16 bytes or with a field off its natural alignment is MEMORY (`byval`, `sret`);
otherwise each eightbyte is INTEGER or SSE and travels coerced (`iN`, `float`, `<2 x float>`, `double`); a record
whose eightbytes do not fit in the registers left goes to memory whole. Integers narrower than 32 bits get
`signext`/`zeroext`. Verified by `/root/nsc-linux-work/sysv` at O0-O3 against Clang 23 in both directions.
Fixed-size arrays inside records (`float[4] v;`) are classified element by element, as System V classifies an
array (2026-11-29): `float[2]` is one SSE eightbyte, `float[4]` two, and an eightbyte with an integer is INTEGER.
SIMD carriers of NativeSharp.Core.Numerics are the C vector of their width: a 128-bit one travels in one XMM
register; a 256-bit one in one YMM register when the project CpuLevel has AVX (x86-64-v3, v4) and in memory
otherwise, and a 512-bit one likewise with AVX-512; as results they always come back directly, as Clang returns them
(without AVX a 256-bit result comes back in two XMM registers). `_Float16` (the Half carrier) travels in XMM, alone
and as an SSE field of a record. Records with `__int128` fields are two INTEGER eightbytes (or memory). Verified by
`Linux/tests/sysv-simd` (base and x86-64-v3) and `Linux/tests/sysv-wide` at O0-O3 against Clang 23.
A SIMD carrier that finds no vector register left stays a vector, as Clang passes it (2026-11-30): the backend puts it
on the stack at its own alignment (16, 32 or 64 bytes) and realigns the frame. Before, it went `byval` with 8-byte
alignment, which moved it and every later stack argument; `sysv-simd` now has a signature with a `__m128` and a
`__m256` after the registers run out, with gaps on the stack, in the four directions.
512-bit carriers (`__m512`, `__m512d`, `__m512i`, CpuLevel x86-64-v4) are compared in the assembly and not run: the
host has no AVX-512. `Linux/tests/sysv-zmm` (CTest `linux.sysv-zmm-asm`) builds and links the program at O0-O3 and
compares, for every boundary, the argument registers, the stack bytes and the result register of nsc with those of
Clang 23 with `-mavx512f`: imports, exports, a callback, a call through a C pointer, nine vectors (the ninth on the
stack) and a vector after a stack integer. Same registers and stack at every level.
Left out (provisional, unchanged behavior):
- `__int128` alone and `long double`: see L11.
- 512-bit carriers are verified in the assembly only; no program with them has run on Linux.
- variadic C functions, C++ imports with a Clang plan, and `vectorcall`, `regcall`, `sysv_abi` and `preserve_*`
  conventions keep their existing lowering.

## L11 (2026-11-29) `__int128` at C boundaries on Linux; `long double` stays rejected

Owner decision. `i128` and `u128` cross `extern C` in the Linux compiler only (`isStage47CAbiType` of the Linux
copy): arguments, results, `export extern C`, `extern C delegate` callbacks and calls through C pointers. They
travel as Clang passes `__int128`: `i128` in two general registers, in memory as a whole when only one is left,
returned in RAX:RDX; where the NativeSharp shape of a callback or C pointer uses the Win64 form (the address of a
copy, a `<2 x i64>` result) the System V adapters convert it. The Windows tree keeps rejecting them, as MSVC has no
such type. Verified by `Linux/tests/sysv-wide` at O0-O3 against Clang 23.
`long double` stays rejected (owner decision): NativeSharp has no 80-bit type, and few C APIs use one at their
boundaries. The Linux diagnostic (NS3049) says it is not supported on Linux, that the C type there is the 80-bit
x87 format, and to use `double` or a pointer. The type lookahead of statements accepts `long double` too
(2026-11-30), so a local, a cast, a pointer or an array of it reports NS3049 instead of plain syntax errors; verified
by `Linux/tests/diagnostics/long-double` (CTest `linux.diagnostic.long-double`).

## L12 (2026-11-30) Linux/ is a Linux compiler for Linux programs

Owner decision, above every other one. `Linux/` shares only the language with `Win64/`: a program is written the
same way. Everything below it (product formats, ABI, linking, shared libraries, runtime, failure handling, C and C++
interop) is done as Linux does it. No Windows mechanism is reproduced (DLLs, import libraries, the MSVC ABI, SEH,
PE/COFF, Win32 APIs); what came from Windows and has no meaning on Linux is replaced by its Linux equivalent or
removed. The audit in PROGRESS ("Windows mechanisms in Linux/") lists each one with its replacement.

## L13 (2026-11-30) Dynamic executables by default

Owner decision. Executables produced by nsc are dynamic by default: position-independent (PIE), with the program
interpreter and the C library of the system (`DT_NEEDED`), started by the system C runtime objects. Static
executables stay as an option. nsc itself is always static.
Implementation (2026-11-30): every object is position-independent (PIC), so one precompiled library links into a
PIE, a static executable or a shared library. A PIE links `Scrt1.o`, `crti.o`, `crtbeginS.o`, `crtendS.o`,
`crtn.o`, the C library of the system and its compiler support library (`libgcc`, `libgcc_s` as needed), as the
system C compiler driver does; the exception unwinder of a PIE is the one of that support library. `.nsproj`
`OutputType` `StaticExecutable`, or `-static`, gives a static executable.
2026-12-01: the provisional link of the configured Clang's unwinder archive into a PIE (for the `unw_*` calls of
the Linux NativeSharp.Diagnostics) is gone; Diagnostics walks the stack with `_Unwind_Backtrace` (L14), so a PIE
gets every `_Unwind_*` function from the shared support library of the system only.

## L14 (2026-11-30) NativeSharp exceptions on Linux

Owner decision. NativeSharp exceptions use a personality of their own, written in C in the runtime over the
`_Unwind_*` interface (`__nsrt_personality_v0`, `LinuxRuntimeExceptions.c`), with their own exception classes (a
NativeSharp exception and a panic). An exception of another class (foreign: a C++ exception, for example) runs the
cleanups and `finally` blocks of NativeSharp frames but is never caught by a NativeSharp `catch`. There is one
unwinder per process in each link mode: in a dynamic program or shared library, the shared support library of the
system C compiler (`libgcc_s.so.1`), the one the system C++ standard library uses; in a static program, the
unwinder of the configured Clang (`libunwind.a`).
Implementation (2026-11-30): the lowering emits Itanium landing pads directly (no Windows funclets at any stage).
A call into C code made inside a protected region, through an import or a C function pointer, is an invoke, so a
foreign exception leaving it reaches the landing pads of the frame; the dispatch of a `try` passes an exception
its filter does not take to the enclosing cleanups and `finally` blocks. Checked by `linux.shared.foreign-exception`
(a C++ exception thrown through a NativeSharp shared library at O0-O3).
Stack walking (2026-12-01): the Linux NativeSharp.Diagnostics walks the stack with `_Unwind_Backtrace` of the same
unwinder, so dynamic programs and shared libraries link no unwinder archive (`libunwind.a` is linked only in
static mode) and the unwinder symbols of a dynamic program are undefined, resolved from `libgcc_s.so.1`. Checked by
`linux.library-test.NativeSharp.Diagnostics.<level>` (dynamic) and `.Diagnostics.Static.<level>` (static).

## L15 (2026-11-30, corrected by the owner) NativeSharp libraries on Linux

Owner decision; it replaces the provisional L15 of the same day (a `.so` with only its C interface and a runtime
of its own). A NativeSharp library project produces a static archive (`lib<name>.a`) or a shared library
(`lib<name>.so`), each with its metadata (`lib<name>.nsmeta`). Another NativeSharp project references either one
and uses its types, methods, generics and exceptions as its own; a C program uses only its `export extern C`
functions. There is one runtime per process: in dynamic mode it is the shared library `libnativesharp.so.1`, needed
by every dynamic executable and every NativeSharp shared library of the process; in a static executable it is
inside the executable. A NativeSharp shared library exports, through a version script, only the public NativeSharp
surface of its root project and its `export extern C` functions; its soname carries the major number of the
project `Version` (major.minor.patch, 1.0.0 by default).
Implementation (2026-11-30): `LinuxRuntimeLibrary` builds the runtime library from the runtime support module at O2
and writes it next to each dynamic product (replaced only when its bytes change), found through `$ORIGIN`. A dynamic
executable links only its entry module and the runtime library. For `-o lib<name>.so` the file is
`lib<name>.so.M.m.p`, its soname `lib<name>.so.M`, and `lib<name>.so.M`, `lib<name>.so` are symbolic links. A
library reference to a `.so` is validated against the symbols the shared library exports, as a `.a` against its
archive index. Checked by `linux.nslibrary.shared` and `linux.nslibrary.static`.

## L16 (2026-11-30, provisional) No separate check of C imports against system libraries

`--validate-system-imports` searched the Windows system directories for the DLL of each `extern C from` import.
On Linux the link already does that check: an executable is linked without undefined symbols and a shared library
with `-z defs`, so an import that no linked library defines is an error of the link, and an import bound at run
time (`dlopen`/`dlsym`) fails at its first call. The option and its validator are removed. Most common choice on
Linux (the system C compiler driver has no such option); taken under "if a phase needs a decision, take the most
common Linux option".

## L17 (2026-11-30, provisional) C headers on Linux

A `CppLibraryReference` with `Language="C"` names headers (`Header` attribute or `<Header Path>` elements) and the
libraries to link (`Library` attribute or `<Library Path>` elements, a `.so` or a `.a`; there is no separate import
library). What the headers declare is used by its C name from any namespace of the project. Choices taken as the
most common on Linux:
- The Clang of the references is the configured toolchain when `--cpp-clang-root` is not given, and its driver adds
  the include directories of the system (multiarch folder, `/usr/include`), as the system C compiler does.
- A public object-like macro of a system header (no leading underscore: `EDOM`, `EOF`) is imported like a macro
  of the referenced header; reserved names are not.
- A string literal converts to a `const void*` parameter as to a `const char*` one; a cast of a string literal to a
  pointer is rejected, because it would reinterpret the string object.
- A static executable links the static archive next to each shared library it references (`libz.so` ->
  `libz.a`), as `-static` does; the dependencies of a static archive are listed as further `<Library>` elements.

## L18 (2026-11-30, provisional) C++ libraries on Linux

A `CppLibraryReference` with `Language="C++"` is compiled for the Itanium C++ ABI against the system C++ standard
library: Clang gives the mangled names, record layouts and virtual tables, `const T&` parameters are `in T`
arguments, and every program links the system C++ standard library as needed (its archive in a static executable).
A C++ exception that reaches NativeSharp frames runs their cleanups and `finally` blocks only when a C++ handler
waits above them, is never caught by NativeSharp (L14), and otherwise ends the process as an uncaught C++ exception
does. A NativeSharp exception thrown by a callback that C code called (`extern C` boundary) ends the process at the
callback boundary (exit code 128 + 13). Changed by the owner (2026-12-01): a NativeSharp exception thrown by a
callback that C++ code called unwinds the C++ frames, running their destructors (a C++ `catch(...)` can see it), and
reaches the NativeSharp `catch` that waits for it. Corrected by the owner (2026-12-01): the rule depends on where
the type comes from, not on how the callback is passed. If the function pointer type, or the abstract interface a
NativeSharp class implements, comes from a C++ header, a NativeSharp exception crosses the C++ frames; if it comes
from a C header, it ends the process. This covers callbacks stored in variables or fields and methods that implement
an abstract C++ interface. Members of internal types of the C++ standard library
that NativeSharp cannot represent (128-bit integers) are left out of the member model instead of failing the build.
Implementation of the correction (2026-12-01): a C function pointer type is identified by its structure, so a type
of a C++ header and the same type of a C header are one NativeSharp type and stay assignable to each other (the
type identity does not change). The compiler records, per program, the function pointer types that the declarations
of each language use: imported functions by the language of the reference whose session declares them (an
`extern "C"` function of a C++ header is a C++ declaration), and fields and methods of imported records by the
language of the session that observed the record; parameter and result types of those function types count too.
A conversion to a type that a C++ header declares and no C header does (into a local, a field, a record field, an
argument or a result) gets the boundary `<target>__cpp__c_boundary`, which lets the exception through; any other
extern C function pointer type, including the `extern C delegate` types that NativeSharp declares, keeps the
terminating boundary. Choices taken here: an `extern "C"` declaration inside a C++ header is C++ (the rule follows
the header, not the linkage); a type that both a C and a C++ header of the same program declare keeps the
terminating boundary (it is also a C type, and terminating is the safe choice; owner may decide otherwise); a type
known only from a precompiled C catalog is C. A method that implements an abstract C++ interface (always from a C++
header) is called by the Clang adapter through `<method>__cpp__c_boundary`. Checked by `linux.cppheaders.cppcallback`
(direct, local, static field, C++ record field, returned), `linux.cppheaders.cboundary` (`extern "C"` functions of a
C++ header, direct and kept by C++), `linux.cppheaders.cppinterface` and `linux.cheaders.cboundary` (C type kept by
C and called later: exit 128 + 13), at O0-O3, dynamic and static.

## L19 (2026-12-01, owner decision) NativeError and the System platform layer on Linux

`NativeError.Code` is the `errno` value on Linux. `Capture()` reads `errno`; `ToErrorCode()` translates `errno`
values to the same Foundation categories as on Windows; the public API keeps its names. The Linux layer of
NativeSharp.System is written over POSIX with Linux names: `Kernel32`, `NtDll` and `BCrypt` leave the Linux copy, and
random numbers come from `getrandom`. The packages that carry `NativeError` follow it.

## L20 (2026-12-01, provisional) Linux behavior of the project commands and paths

Taken as the most common Linux choice while removing Windows leftovers (owner order of 2026-12-01):
- Paths and file names are case-sensitive: path keys, glob patterns (`Compile Include`), reserved folders and
  extensions compare exactly; a backslash is part of a name.
- `nsc restore` without a source reads `$XDG_DATA_HOME/NativeSharp/packages` (`~/.local/share/NativeSharp/packages`
  when unset); a convention package is one library (`lib<name>.a` or `lib<name>.so`; `.lib` is still read) and
  one `.nsmeta`; an installed standard package lives in `packages/<package>/<version>/linux-x64/<level>`.
- `nsc new sharedlib` creates a `SharedLibrary` project; `nsc run` starts the program in its folder and reports
  128 + the signal number when a signal ends it, as a shell does.
- Generated C headers accept only x86-64 Linux and export with `__attribute__((visibility("default")))`.

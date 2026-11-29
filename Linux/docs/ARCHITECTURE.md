# Linux compiler: layout

The repository holds two independent compilers of the same language:

| Tree | Host | Status |
|---|---|---|
| `Win64/` | Windows | The Windows compiler. Linux work never changes it. |
| `Linux/` | Linux | The Linux compiler. Windows work never changes it. |

Neither tree reads files of the other one. The root `CMakeLists.txt` only selects the tree of the host
(`Win64/` when `WIN32`, `Linux/` otherwise); each tree can also be configured directly with `-S Win64` or
`-S Linux`.

## Origin of `Linux/`

1. Exact copy of the build inputs of `Win64/` at `9ccc3d35c` (`CMakeLists.txt`, `cmake`, `include`, `src`,
   `third_party`, `lib`, `sdk`, `selfhost`, `tools`).
2. The Linux work of the `linux-clean` branch applied on top of that copy (diff `cb67d3bf8..linux-clean`):
   platform box selected by `NSC_DEFAULT_TARGET` (`linux-x64` here), ELF objects, GNU archives, LLD inside nsc,
   C runtime embedded as IR, exception lowering to landing pads, panics, ThinLTO with GNU archives, host services
   (`HostSystem`), per-platform `Compile` items in `.nsproj` files.

The front end (lexer, parser, semantics, HIR/MIR, lowering) is the same language as in `Win64/`, but it is a copy:
any Linux change goes into `Linux/` only. Sharing a common tree between both compilers is a later decision.

## Build

```
cmake -S /root/nsc-devel/Linux -B /root/nsc-build-linux-compiler -G Ninja -DNSC_DEFAULT_TARGET=linux-x64 ...
ninja -C /root/nsc-build-linux-compiler nsc
```

`NSC_LIBRARIES_SOURCE_ROOT` defaults to the `nativesharp-libraries` checkout next to the repository.

## Linker

LLD (`ld.lld`, ELF) links nsc and, from inside nsc, the products it generates. NSLink and NSAsm are NativeSharp
tools for later; nsc does not depend on them, and their Linux versions will plug into the existing settings
(`NSC_NSLINK_EXECUTABLE`, `NSC_NSASM_EXECUTABLE`, `NSC_LINKER`).

## State of the copy

`Linux/` builds only the Linux platform box and its default target is always `linux-x64`. The Windows code that
remains is listed in PROGRESS.md ("Windows code still in `Linux/`").

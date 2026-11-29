# Linux compiler: decisions

## L1 (2026-11-29) Two separate compilers

`Win64/` and `Linux/` are separate trees of the same language. The Linux compiler starts as a copy of the
Windows sources and is adapted in place; no file outside `Linux/` changes for Linux, apart from the root
`CMakeLists.txt` that selects the tree of the host.

## L2 (2026-11-29) Libraries source root

`NSC_LIBRARIES_SOURCE_ROOT` defaults to `../../nativesharp-libraries` from `Linux/`, the checkout next to the
repository.

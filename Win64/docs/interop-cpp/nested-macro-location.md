# Nested macro location sensitivity

## Problem

A macro can refer indirectly to a location-dependent macro through another definition. Inspecting only its own tokens can import a constant with the synthetic translation unit's location, or reuse a function-macro expansion for different call sites.

## Change

The Clang session follows active macro definitions recursively while tracking visited definitions. It excludes parameters from this lookup. Object macros depending on a source location are not imported as fixed constants. Function macro calls that depend on the file or line use the existing per-call-site expansion; expansions depending on an enclosing C function name remain unsupported.

This analysis is conservative: an identifier suppressed by preprocessing operators can still make the expansion location-sensitive. It does not provide general support for every location-dependent predefined macro or for object macros evaluated at the NativeSharp use site.

## Verification

Source inspection only. The compiler was not built, installed or tested; nested and recursive definitions, precompiled modules, and generated call-site locations remain to be verified.

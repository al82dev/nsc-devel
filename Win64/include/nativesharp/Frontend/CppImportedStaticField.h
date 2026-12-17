#pragma once

#include "nativesharp/Frontend/ClassMemberAccessibility.h"

#include <cstddef>
#include <string>

namespace nativesharp::frontend
{
// Experimental declaration of external C++ storage; not an initialized NativeSharp field.
struct CppImportedStaticField final
{
    std::size_t projectOrdinal;
    std::string ownerIdentityKey;
    std::string name;
    std::string externalSymbol;
    std::string typeKey;
    bool isConst;
    bool isVolatile;
    bool dllImport = false;
    bool pointeeReadonly = false;
    // C++ access of the field; NativeSharp checks it at each use.
    ClassMemberAccessibility accessibility = ClassMemberAccessibility::Public;
    // T19-036: constant-initialized C++ thread_local storage, accessed as Windows TLS.
    bool threadLocal = false;
    // T19-036: thread_local reached through the CRT's on-demand TLS initialization (no constinit).
    bool tlsOnDemand = false;
    // T19-005: a C++ reference static member; the symbol holds the referent's address. / Guarda la direccion.
    bool referenceStorage = false;
    // EN: T19-036. The same C++ storage reached through the record of a precompiled producer and through the
    //     consumer's own record, both with the owner's Clang USR. / ES: El mismo almacenamiento C++ por el record de
    //     un productor precompilado y por el del consumidor, ambos con el USR de Clang del propietario.
    bool sharedExternalSymbolVerified = false;
    // L-095: compile-time scalar constant value of a C++ `static constexpr` / `static const` member.
    bool hasConstantValue = false;
    std::uint8_t constantKind = 0; // 0=Integer, 1=Floating, 2=Boolean (mirrors CppConstantValue::Kind)
    std::uint64_t constantIntegerBits = 0;
    double constantFloating = 0.0;
    bool constantBoolean = false;
};
} // namespace nativesharp::frontend

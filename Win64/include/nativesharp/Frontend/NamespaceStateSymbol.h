#pragma once

#include "nativesharp/Frontend/NamespaceFunctionPart.h"
#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/PrecompiledNamespaceFunctionIdentity.h"
#include "nativesharp/Frontend/NamespaceStateInitializerKind.h"

#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nativesharp::diagnostics
{
class DiagnosticEngine;
}

namespace nativesharp::frontend
{
class ProjectGenericModel;

struct NamespaceStateSymbol final
{
    NamespaceFunctionAccessibility accessibility = NamespaceFunctionAccessibility::Internal;
    std::size_t projectOrdinal = 0;
    std::size_t sourceOrdinal = 0;
    FileId fileId;
    SourceRange range;
    std::string sourcePath;
    std::string moduleName;
    std::string namespaceName;
    std::string name;
    const ast::TypeSyntax* declaredTypeSyntax = nullptr;
    std::string declaredTypeKey;
    std::string identityKey;
    std::string storageName;
    const ast::AstNode* declarationSyntax = nullptr;
    const ast::AstNode* initializerSyntax = nullptr;
    NamespaceStateInitializerKind initializerKind = NamespaceStateInitializerKind::Zero;
    std::uint64_t integerValue = 0;
    double floatingValue = 0.0;
    bool booleanValue = false;
    std::string stringValue;
    // L-039: the element values of a fixed array state with a brace initializer (`const float[4] LTC1 = {...}`):
    //     integer bit patterns of the element type, or floating values; missing elements are zero.
    //     / Los valores de los elementos de un estado arreglo fijo con inicializador entre llaves.
    bool hasArrayInitializer = false;
    std::vector<std::uint64_t> arrayIntegerValues;
    std::vector<double> arrayFloatingValues;
    bool isConst = false;
    bool isPrecompiled = false;
    bool isCppExternal = false;
    // A C enumerator is a value, not an externally linked variable.
    bool isCppEnumConstant = false;
    bool cppDllImport = false;
    bool isVolatile = false;
    bool isCppReadonly = false;
    bool cppPointerPointeeReadonly = false;
    // Nonempty when a C/C++ declaration cannot yet be represented. Report only
    // if semantic lookup selects it; locals and members may shadow the name.
    std::string cppImportError;
    bool cppPointerPointeeVolatile = false;
    // Only populated for a C/C++ global; absence means the option is unknown.
    std::optional<bool> cppMicrosoftVolatileSemantics;
    std::optional<std::uint64_t> cppStorageSizeBits;
    std::optional<std::uint64_t> cppDeclarationAlignmentBits;
    std::optional<std::string> cppClangUsr;
    // True only when every reconciled global declaration was parsed as C.
    bool cppCGlobal = false;
    // C linkage and canonical type are retained to reconcile the same external
    // declaration imported by independent projects without merging C statics.
    bool cppCInternalLinkage = false;
    std::string cppCanonicalCType;
    // Authenticated DLL identity for a TLS global when its runtime is known.
    std::string cppTlsRuntimeIdentity;
    // Counterpart established through a reconciled enum, not by the value name alone.
    std::optional<std::string> cppReconciledStateKey;
    bool cppThreadLocal = false;
    // EN: T19-036. A C++ thread_local whose access Clang guards with the CRT's on-demand TLS initialization.
    // ES: T19-036. Un thread_local C++ cuyo acceso Clang protege con la inicializacion TLS bajo demanda del CRT.
    bool cppTlsOnDemand = false;
    // EN: T19-005. C++ reference storage: the symbol holds the address of the referent, loaded at each access.
    // ES: T19-005. Almacenamiento referencia C++: el simbolo guarda la direccion del referente, cargada en cada acceso.
    bool cppReferenceStorage = false;
    bool cppAtomicStorage = false;
    // EN: T19-038. The global is a C `_Atomic T*`: its value points to atomic data. / ES: T19-038. La global es un
    //     `_Atomic T*` de C: su valor apunta a dato atomico.
    bool cppPointerPointeeAtomic = false;
    // EN: T19-041. A C object-like macro that is not a constant: its address is the result of the C accessor
    //     function whose symbol is `storageName`. / ES: T19-041. Una macro de objeto C no constante: su direccion es
    //     el resultado de la funcion accesora C cuyo simbolo es `storageName`.
    bool cppMacroAccessor = false;
    // T19-041: the expansion is a value, not an lvalue. / La expansion es un valor, no un lvalue.
    bool cppMacroValue = false;
    // Rebuilt from a precompiled library's C dependency catalogue instead of a header parsed here.
    // Reconstruida desde el catálogo de dependencias C de una biblioteca precompilada, no de un encabezado.
    bool cppFromPrecompiledCatalog = false;
    std::uint8_t cppPointerLevelQualifiers =
        0; // C1-02: intermediate pointer level qualifiers (Language/PointerLevelQualifiers.h).
};
} // namespace nativesharp::frontend

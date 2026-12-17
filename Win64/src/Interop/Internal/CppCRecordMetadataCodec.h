#pragma once

#include "nativesharp/Interop/CppContract.h"
#include "nativesharp/Interop/CppSemanticRecord.h"
#include "nativesharp/Interop/CppSemanticInventory.h"
#include "nativesharp/Interop/CppTypeAliasDeclaration.h"

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::frontend
{
struct PrecompiledSyntaxModule;
}

namespace nativesharp::interop::metadata_detail
{
// Private building block for future C dependency snapshots, not an NSMETA format.
// A failed operation leaves its output unchanged.
bool encodeCDependencyType(const CppType& type, std::vector<std::uint8_t>& output, std::string& error);
bool decodeCDependencyType(std::span<const std::uint8_t> bytes, CppType& output, std::string& error);

// A function snapshot retains the producer's reference identity and the actual
// symbol chosen for its linkage. Source locations are diagnostic-only and are
// deliberately not transported. This is not yet an NSMETA section.
struct CDependencyFunctionSnapshot
{
    std::string moduleName;
    std::string referenceIdentity;
    std::string linkSymbol;
    CppFunctionDeclaration declaration;
    // Clang's plan for the fixed prefix and no optional arguments. It anchors
    // later reconstructions but does not classify any aggregate by itself.
    std::shared_ptr<const abi_plan::VariadicCallPlan> variadicBasePlan;
    // EN: T08-D13b. Volatile mode of the producer's reference; it orders accesses through a returned
    //     `volatile T*` in the consumer.
    // ES: T08-D13b. Modo volatile de la referencia del productor; ordena en el consumidor los accesos por un
    //     `volatile T*` devuelto.
    std::optional<bool> microsoftVolatileSemantics{};
};

bool encodeCDependencyFunction(const CDependencyFunctionSnapshot& value, std::vector<std::uint8_t>& output,
                               std::string& error);
bool decodeCDependencyFunction(std::span<const std::uint8_t> bytes, CDependencyFunctionSnapshot& output,
                               std::string& error);
// Captures one explicitly bound function from its exact project/reference; it
// does not treat speculative name-lookup candidates as selected declarations.
bool captureCDependencyFunction(std::span<const CppSemanticInventoryEntry> inventory,
                                const frontend::NamespaceFunctionSymbol& selected, std::size_t referenceIndex,
                                std::string_view referenceIdentity, CDependencyFunctionSnapshot& output,
                                std::string& error);

struct CDependencyGlobalSnapshot
{
    std::string moduleName;
    std::string referenceIdentity;
    std::string linkSymbol;
    std::optional<bool> microsoftVolatileSemantics{};
    // Includes a DLL TLS origin supplied by the project reference, even when
    // the C declaration itself has no dllimport attribute.
    bool effectiveDllImport = false;
    CppGlobalDeclaration declaration;
    // EN: T19-036. A C++ global (namespace, record and enum types of C++); absent from the encoding of a C one.
    // ES: T19-036. Una global C++ (namespace, tipos record y enum de C++); no aparece en la codificacion de una C.
    bool cppLanguage = false;
};

bool encodeCDependencyGlobal(const CDependencyGlobalSnapshot& value, std::vector<std::uint8_t>& output,
                             std::string& error);
bool decodeCDependencyGlobal(std::span<const std::uint8_t> bytes, CDependencyGlobalSnapshot& output,
                             std::string& error);
bool captureCDependencyGlobal(std::span<const CppSemanticGlobalEntry> inventory,
                              const frontend::NamespaceStateSymbol& selected, std::size_t referenceIndex,
                              std::string_view referenceIdentity, CDependencyGlobalSnapshot& output,
                              std::string& error);

struct CDependencyAliasSnapshot
{
    std::string moduleName;
    std::string referenceIdentity;
    CppTypeAliasDeclaration declaration;
};

bool encodeCDependencyAlias(const CDependencyAliasSnapshot& value, std::vector<std::uint8_t>& output,
                            std::string& error);
bool decodeCDependencyAlias(std::span<const std::uint8_t> bytes, CDependencyAliasSnapshot& output, std::string& error);
bool captureCDependencyAlias(std::span<const CppSemanticTypeAliasEntry> inventory,
                             const frontend::CppImportedTypeAlias& selected, std::string_view moduleName,
                             std::string_view referenceIdentity, CDependencyAliasSnapshot& output, std::string& error);
inline constexpr const char* cppSourceSessionMarker = "__nsc_source_session";

struct CDependencyCatalog
{
    struct StaticMethod
    {
        std::string ownerIdentityKey;
        std::string ownerClangUsr;
        CDependencyFunctionSnapshot function;
    };

    struct InstanceMethod
    {
        StaticMethod method;
        bool receiverConst = false;
    };

    struct Enumerator
    {
        std::string moduleName;
        std::string referenceIdentity;
        std::string name;
        std::string clangUsr{};
        std::string typeKey;
        std::uint64_t bits = 0;
        // EN: T19-005. The NativeSharp namespace (`T.U`) of an enumerator of an unnamed C++ enum; empty for C.
        // ES: T19-005. El namespace NativeSharp (`T.U`) de un enumerador de un enum C++ sin nombre; vacio en C.
        std::string cppNamespace{};
    };

    std::vector<CDependencyFunctionSnapshot> functions;
    std::vector<CDependencyGlobalSnapshot> globals;
    std::vector<CDependencyAliasSnapshot> aliases;
    std::vector<Enumerator> enumerators;

    // EN: T19-036. A C++ static data member that a published template names; its owner is a C++ record of the
    //     type catalogue. / ES: Un campo estatico C++ que nombra una plantilla publicada; su propietario es un
    //     record C++ del catalogo de tipos.
    struct StaticField
    {
        std::string moduleName;
        std::string referenceIdentity;
        std::string ownerIdentityKey;
        std::string ownerClangUsr;
        std::string ownerName;
        std::vector<std::string> ownerNamespaces;
        std::vector<std::string> ownerContainingRecords;
        CppStaticField field;
    };

    std::vector<StaticMethod> staticMethods;
    std::vector<InstanceMethod> instanceMethods;
    std::vector<StaticField> staticFields;

    // EN: T19-003. The C/C++ source of a producer's reference preprocessed by Clang with its macro definitions
    //     (`-E -dD`), for the function-like macros its published templates call: the consumer expands each call
    //     with the argument types of the instantiation, with or without the header.
    // ES: T19-003. La fuente C/C++ de una referencia del productor preprocesada por Clang con sus definiciones de
    //     macros (`-E -dD`), para las macros de funcion que llaman sus plantillas publicadas: el consumidor expande
    //     cada llamada con los tipos de los argumentos de la instanciacion, con o sin el encabezado.
    // EN: NSMeta X4-06. In `MacroSource::macros`, this name marks the source as a full source session: the consumer
    //     imports the reference's declarations from it, not only its macros. Older readers see one more macro name.
    // ES: NSMeta X4-06. En `MacroSource::macros`, este nombre marca la fuente como sesion de fuente completa: el
    //     consumidor importa de ella las declaraciones de la referencia, no solo sus macros.
    struct MacroSource
    {
        std::string moduleName;
        std::string referenceIdentity;
        std::string languageStandard;
        std::uint8_t volatileMode = 0;
        std::vector<std::string> macros;
        std::string source;
    };

    std::vector<MacroSource> macroSources;

    // EN: R1-05. A boundary contract (`<Contract>`) of a producer's reference for one of its functions, so a
    //     precompiled consumer checks the calls a published template makes as the producer's own project does.
    // ES: R1-05. Un contrato de frontera (`<Contract>`) de una referencia del productor para una de sus funciones,
    //     para que un consumidor precompilado compruebe las llamadas de una plantilla publicada como el proyecto
    //     productor.
    struct Contract
    {
        std::string moduleName;
        std::string referenceIdentity;
        CppContract contract;
    };

    std::vector<Contract> contracts;
};

// Prepared version 7 envelope; publication and version dispatch remain separate.
bool encodeCTypeCatalogWithEnumProvenance(std::span<const CppCRecordSnapshot> records,
                                          std::span<const CppCEnumSnapshot> enums,
                                          const CDependencyCatalog& dependencies, std::vector<std::uint8_t>& output,
                                          std::string& error);
bool decodeCTypeCatalogWithEnumProvenance(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                          std::vector<CppCEnumSnapshot>& enums, CDependencyCatalog& dependencies,
                                          std::string& error);
// Version 6 envelope: base catalogue plus explicit anonymous C carrier indices.
// These helpers are not connected to NSMETA publication or dispatch yet.
bool encodeCTypeCatalogWithAnonymousCarriers(std::span<const CppCRecordSnapshot> records,
                                             std::span<const CppCEnumSnapshot> enums,
                                             const CDependencyCatalog& dependencies, std::vector<std::uint8_t>& output,
                                             std::string& error);
bool decodeCTypeCatalogWithAnonymousCarriers(std::span<const std::uint8_t> bytes,
                                             std::vector<CppCRecordSnapshot>& records,
                                             std::vector<CppCEnumSnapshot>& enums, CDependencyCatalog& dependencies,
                                             std::string& error);
// Canonical independent snapshot; not yet embedded in a published library.
bool encodeCDependencyCatalog(const CDependencyCatalog& catalog, std::vector<std::uint8_t>& output, std::string& error);
bool decodeCDependencyCatalog(std::span<const std::uint8_t> bytes, CDependencyCatalog& output, std::string& error);
// Prepared envelope only. Callers must select it using an explicit metadata
// version and verify target, ownership, binding and ABI projection before use.
bool encodeCTypeCatalogWithDependencies(std::span<const CppCRecordSnapshot> records,
                                        std::span<const CppCEnumSnapshot> enums, const CDependencyCatalog& dependencies,
                                        std::vector<std::uint8_t>& output, std::string& error);
bool decodeCTypeCatalogWithDependencies(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                        std::vector<CppCEnumSnapshot>& enums, CDependencyCatalog& dependencies,
                                        std::string& error);
// Explicit-version dispatch, prepared for a future metadata revision. Existing
// readers remain unchanged until verification and ABI projection are connected.
bool decodeCTypeCatalogAndDependencies(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                       std::vector<CppCEnumSnapshot>& enums, CDependencyCatalog& dependencies,
                                       std::string& error);
// Internal catalogue codec. It does not by itself publish an NSMETA section.
// Both functions leave their output unchanged on failure.
bool encodeCRecordCatalog(std::span<const CppCRecordSnapshot> records, std::vector<std::uint8_t>& output,
                          std::string& error);
bool decodeCRecordCatalog(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& output,
                          std::string& error);
// Matching serialized contracts are not proof of common declaration provenance.
enum class CRecordContractComparison
{
    Different,
    Insufficient,
    Matching
};
bool compareCRecordContracts(const CppCRecordSnapshot& left, const CppCRecordSnapshot& right,
                             CRecordContractComparison& result, std::string& error);
// Evidence concerns the root declaration only, not its transitive type closure.
bool compareCRecordSourceEvidence(const CppCRecordSnapshot& left, const CppCRecordSnapshot& right,
                                  CRecordContractComparison& result, std::string& error);
bool compareCEnumSourceEvidence(const CppCEnumSnapshot& left, const CppCEnumSnapshot& right,
                                CRecordContractComparison& result, std::string& error,
                                bool allowEquivalentDistinctSources = false, bool allowBothSourcesMissing = false);
bool compareCRecordClosureEvidence(std::span<const CppCRecordSnapshot> leftRecords,
                                   std::span<const CppCEnumSnapshot> leftEnums, std::string_view leftRoot,
                                   std::span<const CppCRecordSnapshot> rightRecords,
                                   std::span<const CppCEnumSnapshot> rightEnums, std::string_view rightRoot,
                                   CRecordContractComparison& result, std::string& error,
                                   bool allowBothSourcesMissing = false, bool contractsOnly = false);
bool encodeCTypeCatalog(std::span<const CppCRecordSnapshot> records, std::span<const CppCEnumSnapshot> enums,
                        std::vector<std::uint8_t>& output, std::string& error);
bool decodeCTypeCatalog(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                        std::vector<CppCEnumSnapshot>& enums, std::string& error);
// Prepared versioned envelope; not used by NSMETA 1.42.
bool encodeCTypeCatalogWithProvenance(std::span<const CppCRecordSnapshot> records,
                                      std::span<const CppCEnumSnapshot> enums, std::vector<std::uint8_t>& output,
                                      std::string& error);
bool decodeCTypeCatalogWithProvenance(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                      std::vector<CppCEnumSnapshot>& enums, std::string& error);
bool isCTypeCatalogWithProvenance(std::span<const std::uint8_t> bytes) noexcept;
// EN: Decodes any C type catalogue by its envelope tag. / ES: Decodifica cualquier catalogo de tipos C por la
//     etiqueta de su sobre.
bool decodeCTypeCatalogByContent(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                 std::vector<CppCEnumSnapshot>& enums, std::string& error);
// When the enclosing metadata is unavailable, validate the complete input and
// refuse ambiguous interpretations instead of guessing from the first byte.
bool decodeVersionedCTypeCatalog(std::span<const std::uint8_t> bytes, std::vector<CppCRecordSnapshot>& records,
                                 std::vector<CppCEnumSnapshot>& enums, std::string& error);
// Reconstructs declarations for a single producer module; fields and constants
// are installed separately. Output remains unchanged on failure.
bool reconstructCImportedTypes(std::span<const CppCRecordSnapshot> records, std::span<const CppCEnumSnapshot> enums,
                               std::size_t projectOrdinal, std::string_view moduleName, std::string_view targetTriple,
                               std::string_view sourcePath, std::vector<frontend::CppImportedTypeDeclaration>& output,
                               std::string& error);
bool reconstructPrecompiledCImportedTypes(std::span<const frontend::PrecompiledSyntaxModule> modules,
                                          const compilation::ProjectGraph& graph, std::string_view targetTriple,
                                          std::vector<frontend::CppImportedTypeDeclaration>& output,
                                          std::string& error);
// EN: T08-D26. Maps each C record or enum of a precompiled producer to the equivalent declaration of the first
//     producer (by project order) that publishes it: same identity (tag, scope, kind, target and USR) and the same
//     declaration contract over its whole type closure. Canonical declarations are not keys of the map.
// ES: T08-D26. Asocia cada record o enum C de un productor precompilado con la declaracion equivalente del primer
//     productor (en el orden de proyectos) que la publica: misma identidad (etiqueta, ambito, clase, destino y USR)
//     y el mismo contrato de declaracion en toda su clausura de tipos. Las canonicas no son claves del mapa.
bool reconcilePrecompiledCTypes(std::span<const frontend::PrecompiledSyntaxModule> modules,
                                const compilation::ProjectGraph& graph, std::map<std::string, std::string>& output,
                                std::string& error);
} // namespace nativesharp::interop::metadata_detail

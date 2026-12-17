#pragma once

#include "nativesharp/Frontend/CppImportedTypeAlias.h"

#include "nativesharp/Frontend/NamedTypeDeclarationKind.h"
#include "nativesharp/Frontend/NamedTypeAccessibility.h"
#include "nativesharp/Frontend/NamedTypeDeclarationPart.h"
#include "nativesharp/Frontend/NamedTypeDeclaration.h"
#include "nativesharp/Frontend/NamespaceFunctionAccessibility.h"
#include "nativesharp/Frontend/NamespaceFunctionDeclaration.h"
#include "nativesharp/Frontend/NamespaceStateDeclaration.h"
#include "nativesharp/Frontend/PendingReexport.h"
#include "nativesharp/Frontend/TypeNameBindingKind.h"
#include "nativesharp/Frontend/TypeNameBinding.h"
#include "nativesharp/Frontend/PrecompiledSnapshotUnit.h"
#include "nativesharp/Frontend/ExpressionTypeNameBinding.h"
#include "nativesharp/Frontend/ModuleDeclarationSpace.h"
#include "nativesharp/AST/TypeSyntax.h"
#include "nativesharp/Basic/FileId.h"
#include "nativesharp/Basic/SourceRange.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Frontend/NamespaceSymbol.h"
#include "nativesharp/Frontend/ProjectSyntaxUnit.h"
#include "nativesharp/Frontend/ProjectCompilationIndexes.h"
#include "nativesharp/Frontend/QualifiedNameTier.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nativesharp::diagnostics
{
class DiagnosticEngine;
}

namespace nativesharp::interop
{
struct CppRecordValueTraits;
struct CppRecordValueOperations;
} // namespace nativesharp::interop

namespace nativesharp::compilation
{
class PartialTypeAggregator;
}

namespace nativesharp::driver
{
class CompilationWorkerPool;
}

namespace nativesharp::frontend
{
class ProjectGenericModel;
struct ProjectOopHirModelTestAccess;

// NSC-LIMIT-009. `Private` y `Protected` existen para los tipos ANIDADOS: un tipo de namespace
// solo puede ser internal o public, y sigue siendo asi. El orden NO es una escala de mas a menos
// visible y no debe usarse como tal; las comparaciones del fichero son todas `== Public`, que es
// la unica pregunta que el cruce de modulos hace.
//
// `Protected` esta implementado, y su comprobacion vive en OTRA fase: responder «este consumidor
// deriva del contenedor» necesita el modelo de herencia, que se construye DESPUES de resolver
// nombres. Aqui el nombre se acepta y el binding guarda la cadena de tipos del sitio de uso;
// ProjectInheritanceModel::checkProtectedNestedTypeUses decide con la herencia ya construida.

struct CppImportedObjectLayout final
{
    std::uint64_t sizeBytes;
    std::uint64_t alignmentBytes;
};

struct CppImportedEnumBase final
{
    lexer::TokenKind token;
    std::string name;
};

struct CppImportedEnumMember final
{
    std::string name;
    std::uint64_t bits;
    std::optional<std::string> clangUsr{};
};

enum class CppImportedTypeOrigin
{
    Unknown,
    CStruct,
    CUnion,
    CEnum,
    CppRecord,
    CppEnum
};

// T12-003: an unambiguous public non-virtual base of a C++ record, by Clang identity, at Clang's offset.
// T12-003: una base publica no virtual no ambigua de un record C++, por identidad de Clang, en su offset.
struct CppImportedPointerUpcast final
{
    std::string baseClangUsr;
    std::uint64_t offsetBytes = 0;
};

struct CppImportedTypeDeclaration final
{
    compilation::TypeIdentity identity;
    NamedTypeDeclarationKind kind;
    NamedTypeAccessibility accessibility;
    std::size_t projectOrdinal;
    std::string sourcePath;
    // Physical dimensions only: this does not define fields, object lifetime, or call ABI.
    std::optional<CppImportedObjectLayout> objectLayout = std::nullopt;
    // Bounds for accessing verified fields by pointer; never authorizes value storage or lifetime.
    std::optional<CppImportedObjectLayout> memberAccessLayout = std::nullopt;
    // Present only for a complete imported enum with a verified integer representation.
    std::optional<CppImportedEnumBase> enumBase = std::nullopt;
    // A conflicting external declaration is diagnosed only when its type is used.
    std::string deferredImportError{};
    // True only when Clang supplied declarations but no complete definition.
    bool isIncomplete = false;
    // Declaration identity from Clang; not proof of layout or ABI compatibility.
    std::optional<std::string> clangUsr = std::nullopt;
    // Unknown means the observations did not establish a single origin.
    CppImportedTypeOrigin origin = CppImportedTypeOrigin::Unknown;
    std::optional<std::string> targetTriple = std::nullopt;
    // Producer identity matched by the C provenance and closure reconciliation.
    std::optional<std::string> reconciledIdentityKey = std::nullopt;
    // C flexible members make the Win64 aggregate ABI indirect even for small records.
    bool hasCFlexibleArrayMember = false;
    // T08-D26: restored from the C catalogue of a precompiled producer, not observed by a live Clang session.
    bool fromPrecompiledCatalog = false;
    // Live observations only. Neither field authorizes copying or an ABI call;
    // absent for precompiled types until the current contract transports them.
    std::shared_ptr<const interop::CppRecordValueTraits> cppValueTraits{};
    std::shared_ptr<const interop::CppRecordValueOperations> cppValueOperations{};
    // Known for C++ enums observed by Clang or restored from the current catalog.
    std::optional<bool> cppEnumScoped{};
    std::vector<CppImportedEnumMember> scopedEnumMembers{};

    // EN: T19-005. The enumerators of the unnamed enums of a C++ record (`struct R { enum { K = 3 }; };`), constants
    //     of the record with the enum's integer type and the enum's access.
    // ES: T19-005. Los enumeradores de los enums sin nombre de un record C++, constantes del record con el tipo
    //     entero del enum y el acceso del enum.
    struct UnnamedEnumConstant final
    {
        std::string name;
        std::string typeKey;
        std::uint64_t bits = 0;
        NamedTypeAccessibility accessibility = NamedTypeAccessibility::Public;
    };

    std::vector<UnnamedEnumConstant> cppUnnamedEnumConstants{};
    // T12-003: live observations of a complete C++ record only.
    std::vector<CppImportedPointerUpcast> cppPointerUpcasts{};
    // T12-001: Clang returns this record from a free C++ function through memory, whatever its size.
    bool cppIndirectReturn = false;
    // T6: the C++ record declares a constructor template; its constructions ask Clang to deduce one. / Declara una
    //     plantilla de constructor.
    bool cppHasConstructorTemplates = false;
    // EN: X3-04. A C++ interface NativeSharp can implement: a complete polymorphic record whose object is only its
    //     vtable pointer, without virtual bases, whose virtual methods (its own and its bases') have distinct names
    //     (a virtual destructor is allowed); these are their names, in declaration order.
    // ES: X3-04. Una interfaz C++ abstracta que NativeSharp puede implementar: un record polimorfico cuyo objeto es
    //     solo su puntero de vtable, sin bases virtuales ni destructor virtual, cuyos metodos virtuales (propios y de
    //     sus bases) son todos puros y de nombres distintos; estos son sus nombres, en orden de declaracion.
    std::vector<std::string> cppInterfaceMethods{};
    // X3-04: those of cppInterfaceMethods that are pure, which a class must implement; the others keep the C++ body
    //     unless the class overrides them. / Los puros, que una clase debe implementar; los demas conservan el cuerpo
    //     C++.
    std::vector<std::string> cppInterfacePureMethods{};
    // X3-04: the pure overloads by name and C++ parameter spellings (`f(int,double)`), for overloaded virtual methods.
    //     / Las sobrecargas puras por nombre y escrituras C++ de sus parametros.
    std::vector<std::string> cppInterfacePureOverloads{};
    // X3-01: the record has a non-trivial destructor, which runs when the NativeSharp object is destroyed. / El record
    //     tiene un destructor no trivial, que se ejecuta cuando se destruye el objeto NativeSharp.
    bool cppInterfaceDestructor = false;
    // X3-01: the record can be constructed by default (a public, not deleted default constructor, also implicit);
    //     otherwise every constructor of a derived NativeSharp class calls `base(args)`. / El record se construye por
    //     defecto; si no, cada constructor de una clase derivada llama a `base(args)`.
    bool cppInterfaceDefaultConstructible = false;
};

class ProjectNameLookup final
{
public:
    ProjectNameLookup();
    explicit ProjectNameLookup(ProjectCompilationIndexes& indexes) noexcept;
    bool setImportedNamespaces(std::vector<std::pair<std::size_t, std::string>> namespaces);
    bool setCppImportedTypes(std::vector<CppImportedTypeDeclaration> types);
    bool appendDeducedCppTypes(std::span<const CppImportedTypeDeclaration> types, bool& added);
    bool setCppImportedTypeAliases(std::vector<CppImportedTypeAlias> aliases);
    void setGenericModel(const ProjectGenericModel* genericModel) noexcept;

    bool build(const compilation::ProjectGraph& graph, std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
               diagnostics::DiagnosticEngine& diagnostics, std::size_t workerCount = 1);
    bool build(const compilation::ProjectGraph& graph, std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
               diagnostics::DiagnosticEngine& diagnostics, std::size_t workerCount,
               driver::CompilationWorkerPool* workerPool);

    std::span<const std::unique_ptr<ModuleDeclarationSpace>> modules() const noexcept;
    std::span<const NamedTypeDeclaration> namedTypes() const noexcept;
    std::span<const NamespaceFunctionDeclaration> namespaceFunctions() const noexcept;
    std::span<const NamespaceStateDeclaration> namespaceStates() const noexcept;
    std::span<const TypeNameBinding> bindings() const noexcept;
    const NamedTypeDeclaration* typeForOrdinal(std::size_t ordinal) const noexcept;
    std::optional<std::size_t> typeOrdinalForIdentity(std::string_view identity) const;
    std::size_t canonicalCppTypeOrdinal(std::size_t ordinal) const noexcept;
    bool isReconciledCppTypeIdentity(std::string_view identity) const;
    bool isReconciledCppTypeVisibleToProject(std::size_t canonicalOrdinal, std::size_t projectOrdinal) const noexcept;
    // EN: T08-D26. (`type:` local key, `type:` canonical key) of every reconciled C type, longest local key first.
    // ES: T08-D26. (clave `type:` local, clave `type:` canonica) de cada tipo C conciliado, la local mas larga antes.
    std::vector<std::pair<std::string, std::string>> reconciledCppTypeKeys() const;
    std::optional<std::size_t> cppImportedTypeIndex(std::size_t typeOrdinal) const noexcept;
    const CppImportedTypeDeclaration* cppImportedType(std::size_t typeOrdinal) const noexcept;

    std::span<const CppImportedTypeDeclaration> cppImportedTypes() const noexcept
    {
        return cppImportedTypes_;
    }

    std::span<const std::pair<std::size_t, std::string>> importedNamespaces() const noexcept
    {
        return importedNamespaces_;
    }

    // This conservative live observation does not provide an NSMeta contract.
    bool cppTrivialValueEligible(std::size_t typeOrdinal) const noexcept;
    // Item 10.1: a value NativeSharp may pass, return and copy (its default constructor may be non-trivial).
    // Item 10.1: un valor que NativeSharp puede pasar, devolver y copiar (su constructor por defecto puede no ser
    // trivial).
    bool cppTransportValueEligible(std::size_t typeOrdinal) const noexcept;
    // T13. A lookup built before the value traits of live C++ records are observed (the record observation pass)
    //     answers false for every eligibility query above; checks that reject a declaration because a record is not a
    //     value defer to the lookup that has the traits.
    void setCppValueTraitsPending(bool pending) noexcept;
    bool cppValueTraitsPending() const noexcept;
    // EN: T13-007. The NativeSharp structs a C++ session mirrors for a template argument, by identity key.
    // ES: T13-007. Los structs NativeSharp que una sesion C++ refleja para un argumento de plantilla, por clave.
    void setCppNativeMirrorTypes(std::set<std::string, std::less<>> identityKeys);
    bool isCppNativeMirrorType(std::string_view identityKey) const;
    std::span<const std::size_t> typeOrdinalsForName(std::string_view name) const;
    bool hasTypeIndex() const noexcept;
    // NS304-T08-F05: trait-impl parts whose target is an external type (the module owns the trait,
    // not the type). The member model registers their methods on the external target.
    std::span<const NamedTypeDeclarationPart> externalTraitImplParts() const noexcept;

    const NamedTypeDeclaration* resolvedDeclaration(const ast::TypeSyntax* syntax) const noexcept;
    std::optional<std::size_t> resolvedTypeOrdinal(const ast::TypeSyntax* syntax) const noexcept;
    const ExpressionTypeNameBinding* expressionTypeBinding(const ast::AstNode* expression) const noexcept;
    std::span<const ExpressionTypeNameBinding> expressionTypeBindings() const noexcept;
    bool typeIsVisibleFromProject(std::size_t accessingProjectOrdinal, std::size_t typeOrdinal) const;
    bool nestedTypeIsVisibleFrom(std::size_t typeOrdinal,
                                 std::span<const std::size_t> enclosingTypeOrdinals) const noexcept;
    bool isBuilt() const noexcept;

    // EN: Plan item 3.1. Accepted snapshots of restored public API units, set before build(). The
    //     type-name and expression bindings of such a unit are installed from its `names` section
    //     instead of resolving the unit; any missing section or unresolved identity makes that unit
    //     resolve as today.
    // ES: Punto 3.1 del plan. Snapshots aceptados de unidades de API pública restauradas, asignados
    //     antes de build(). Los bindings de nombres de tipo y de expresiones de esa unidad se
    //     instalan desde su sección `names` en lugar de resolver la unidad; una sección ausente o
    //     una identidad sin resolver hace que esa unidad se resuelva como hoy.
    void setPrecompiledSnapshots(std::span<const PrecompiledSnapshotUnit> snapshots) noexcept;
    std::size_t installedSnapshotUnitCount() const noexcept;
    std::size_t installedDeclarationUnitCount() const noexcept;
    // EN: Producer side. The reference compilation names its captured API unit before build(); the
    //     declaration index computed for that unit is kept and written by
    //     writePrecompiledSnapshotDeclarations as the `name-declarations` section.
    // ES: Lado productor. La compilación de referencia nombra su unidad de API capturada antes de
    //     build(); el índice de declaraciones calculado para esa unidad se conserva y lo escribe
    //     writePrecompiledSnapshotDeclarations como la sección `name-declarations`.
    void setPrecompiledSnapshotCaptureUnit(std::size_t unitOrdinal) noexcept;
    bool writePrecompiledSnapshotDeclarations(const PrecompiledSyntaxNodeIndex& index, const ProjectSyntaxUnit& unit,
                                              std::string& payload, std::string& error) const;

private:
    std::set<std::string, std::less<>> cppNativeMirrorTypes_;
    friend struct ProjectOopHirModelTestAccess;

    enum class Stage : std::uint8_t;
    struct Frame;
    struct LookupEnvironment;

    struct PendingTypeDeclaration final
    {
        compilation::TypeIdentity identity;
        NamedTypeDeclarationPart part;
    };

    struct UnitDeclarationIndex final
    {
        std::vector<std::vector<std::string>> namespaces;
        std::vector<PendingTypeDeclaration> pendingTypes;
        std::vector<NamespaceFunctionDeclaration> namespaceFunctions;
        std::vector<NamespaceStateDeclaration> namespaceStates;
    };

    struct UnitBindingIndex final
    {
        std::vector<TypeNameBinding> bindings;
        std::unordered_map<const ast::TypeSyntax*, std::size_t> bindingBySyntax;
        std::vector<ExpressionTypeNameBinding> expressionTypeBindings;
        std::unordered_map<const ast::AstNode*, std::size_t> expressionTypeBindingBySyntax;
        // IB1: {type, base} for each base of a type declaration resolved by the generic-argument prepass.
        std::vector<std::pair<std::size_t, std::size_t>> declaredBases;
    };

    void initializeModules(const compilation::ProjectGraph& graph);
    void collectDeclarationIndexes(const compilation::ProjectGraph& graph,
                                   std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                   driver::CompilationWorkerPool& workers);
    static bool namespaceFunctionLess(const NamespaceFunctionDeclaration& left,
                                      const NamespaceFunctionDeclaration& right);
    static bool namespaceStateLess(const NamespaceStateDeclaration& left, const NamespaceStateDeclaration& right);
    void finalizeNamespaceDeclarations();
    void mergeBindingIndexes(std::vector<UnitBindingIndex>& bindingIndexes);
    const PrecompiledSnapshotUnit* snapshotForUnit(std::size_t unitOrdinal) const noexcept;
    bool installUnitBindings(const ProjectSyntaxUnit& unit, const PrecompiledSnapshotUnit& snapshot,
                             UnitBindingIndex& index) const;
    bool installUnitDeclarations(const ProjectSyntaxUnit& unit, const std::string& sourcePath,
                                 const PrecompiledSnapshotUnit& snapshot, UnitDeclarationIndex& index) const;
    void collectBindingIndexes(std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                               diagnostics::DiagnosticEngine& diagnostics, driver::CompilationWorkerPool& workers);
    void buildVisibility(const compilation::ProjectGraph& graph);
    void indexUnitDeclarations(const ProjectSyntaxUnit& unit, const std::string& sourcePath,
                               UnitDeclarationIndex& index) const;
    void predeclareNode(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                        const std::vector<std::string>& namespaceSegments,
                        const std::vector<compilation::TypeNameSegment>& containingTypes, const std::string& sourcePath,
                        UnitDeclarationIndex& index) const;
    void predeclareNamespace(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                             const std::vector<std::string>& namespaceSegments,
                             const std::vector<compilation::TypeNameSegment>& containingTypes,
                             const std::string& sourcePath, UnitDeclarationIndex& index) const;
    static void predeclareNamespaceFunction(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                            const std::vector<std::string>& namespaceSegments,
                                            const std::string& sourcePath, UnitDeclarationIndex& index);
    static void predeclareNamespaceState(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                         const std::vector<std::string>& namespaceSegments,
                                         const std::string& sourcePath, UnitDeclarationIndex& index);
    void predeclareExtension(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                             const std::vector<std::string>& namespaceSegments,
                             const std::vector<compilation::TypeNameSegment>& containingTypes,
                             const std::string& sourcePath, UnitDeclarationIndex& index) const;
    static NamedTypeAccessibility predeclaredTypeAccessibility(const ast::AstNode* node, bool isNested);
    static NamedTypeDeclarationPart predeclaredTypePart(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                        const std::string& sourcePath, bool isNested,
                                                        NamedTypeAccessibility accessibility);
    void predeclareNestedTypes(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                               const std::vector<std::string>& namespaceSegments,
                               const std::vector<compilation::TypeNameSegment>& containingTypes,
                               const std::string& sourcePath, UnitDeclarationIndex& index) const;
    void predeclareNamedType(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                             const std::vector<std::string>& namespaceSegments,
                             const std::vector<compilation::TypeNameSegment>& containingTypes,
                             const std::string& sourcePath, UnitDeclarationIndex& index) const;
    void predeclareCompilationUnit(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                   const std::vector<std::string>& namespaceSegments,
                                   const std::vector<compilation::TypeNameSegment>& containingTypes,
                                   const std::string& sourcePath, UnitDeclarationIndex& index) const;
    static bool pendingTypeLess(const PendingTypeDeclaration& left, const PendingTypeDeclaration& right);
    std::size_t pendingTypeGroupEnd(std::size_t groupBegin) const;
    bool collectPendingTypeGroup(std::size_t groupBegin, std::size_t groupEnd,
                                 compilation::PartialTypeAggregator& aggregator, std::string& aggregationError,
                                 std::optional<std::size_t>& primaryIndex) const;
    bool moduleOwnsTraitImplementation(std::size_t groupBegin, std::size_t groupEnd) const;
    void finalizeOrphanTraitImplementationGroup(std::size_t groupBegin, std::size_t groupEnd,
                                                diagnostics::DiagnosticEngine& diagnostics);
    // EN: Freeze C-05 (found): declarations the 1.x grammar still parses but no 3.x model
    //     registers -- an `extern C` import outside a class, a variable outside any namespace.
    //     They used to vanish silently; a later use then failed as an unknown identifier.
    // ES: Congelamiento C-05 (hallazgo): declaraciones que la gramatica 1.x aun analiza pero
    //     que ningun modelo 3.x registra -- un import `extern C` fuera de una clase, una variable
    //     fuera de todo namespace. Desaparecian en silencio; un uso posterior fallaba como
    //     identificador desconocido.
    void reportUnsupportedGlobalDeclarations(std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                             diagnostics::DiagnosticEngine& diagnostics) const;
    void validateTraitImplementationTarget(std::size_t groupBegin, std::size_t groupEnd,
                                           const PendingTypeDeclaration& primary,
                                           diagnostics::DiagnosticEngine& diagnostics) const;
    void reportTypeAggregationFailure(std::size_t groupBegin, std::size_t groupEnd, std::size_t primaryIndex,
                                      const std::string& aggregationError,
                                      diagnostics::DiagnosticEngine& diagnostics) const;
    NamedTypeAccessibility aggregatedTypeAccessibility(std::size_t groupBegin, std::size_t groupEnd,
                                                       const PendingTypeDeclaration& primary,
                                                       const compilation::PartialTypeAggregator& aggregator,
                                                       diagnostics::DiagnosticEngine& diagnostics) const;
    void applyAggregatedTypeProperties(std::size_t groupBegin, std::size_t groupEnd,
                                       const PendingTypeDeclaration& primary,
                                       const compilation::PartialTypeAggregator& aggregator,
                                       diagnostics::DiagnosticEngine& diagnostics,
                                       NamedTypeAccessibility& accessibility, bool& isPartial, bool& isAbstract,
                                       bool& isSealed, bool& isStatic) const;
    std::vector<NamedTypeDeclarationPart> pendingDeclarationParts(std::size_t groupBegin, std::size_t groupEnd,
                                                                  const PendingTypeDeclaration& primary,
                                                                  bool aggregated) const;
    std::size_t appendNamedType(const PendingTypeDeclaration& primary, NamedTypeAccessibility accessibility,
                                bool isPartial, bool isAbstract, bool isSealed, bool isStatic,
                                std::vector<NamedTypeDeclarationPart> declarationParts);
    void registerNestedSourceName(const PendingTypeDeclaration& primary, std::size_t typeOrdinal);
    void registerTypeDeclarationIndexes(const PendingTypeDeclaration& primary, std::size_t typeOrdinal);
    void finalizePredeclarationGroup(std::size_t groupBegin, std::size_t groupEnd,
                                     diagnostics::DiagnosticEngine& diagnostics);
    void finalizeContainingTypeOrdinals();
    void finalizePredeclarations(diagnostics::DiagnosticEngine& diagnostics);
    void finalizeReexports(std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                           diagnostics::DiagnosticEngine& diagnostics);
    void collectReexports(const ProjectSyntaxUnit& unit, const ast::AstNode* node, const std::string& namespaceName,
                          std::vector<PendingReexport>& pending) const;
    void appendReexportCandidate(std::vector<std::size_t>& candidates, std::size_t moduleOrdinal,
                                 const std::string& targetName) const;
    bool isReexportPubliclyExportable(std::size_t target) const;
    void finalizeReexport(const PendingReexport& item, diagnostics::DiagnosticEngine& diagnostics);
    static bool pendingReexportLess(const PendingReexport& left, const PendingReexport& right);
    void bindUnit(const ProjectSyntaxUnit& unit, diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    void bindScope(const ProjectSyntaxUnit& unit, const ast::AstNode* scopeNode,
                   const std::vector<std::string>& namespaceSegments, const LookupEnvironment& inheritedEnvironment,
                   diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    void bindUsingDirectives(const ProjectSyntaxUnit& unit, const ast::AstNode* scopeNode,
                             const std::vector<std::string>& namespaceSegments, LookupEnvironment& environment,
                             diagnostics::DiagnosticEngine& diagnostics);
    void bindUsingNamespaceDirective(const ProjectSyntaxUnit& unit, const ast::AstNode* directive,
                                     const std::vector<std::string>& namespaceSegments, LookupEnvironment& environment,
                                     diagnostics::DiagnosticEngine& diagnostics);
    void bindUsingAliasDirective(const ProjectSyntaxUnit& unit, const ast::AstNode* directive,
                                 const std::vector<std::string>& namespaceSegments, LookupEnvironment& environment,
                                 std::unordered_set<std::string>& localAliases,
                                 diagnostics::DiagnosticEngine& diagnostics);
    void bindNode(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                  const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                  diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    bool bindGenericTemplateConstraints(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                        const std::vector<std::string>& namespaceSegments,
                                        const LookupEnvironment& environment,
                                        diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    void bindSpecialNodeTypeReferences(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                       const std::vector<std::string>& namespaceSegments,
                                       const LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics,
                                       UnitBindingIndex& index);
    void bindConstraintTypeReferences(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                      const std::vector<std::string>& namespaceSegments,
                                      const LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics,
                                      UnitBindingIndex& index);
    bool bindNamespaceDeclaration(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                  const std::vector<std::string>& namespaceSegments,
                                  const LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics,
                                  UnitBindingIndex& index);
    std::optional<std::size_t> enclosingTypeOrdinal(const ast::AstNode* node) const;
    void bindTypeSyntax(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                        const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                        diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    static void copyFunctionTypeAlias(ast::TypeSyntax& destination, const ast::TypeSyntax& source);
    static void expandTypeAlias(const ast::TypeSyntax* syntax, const LookupEnvironment& environment,
                                diagnostics::DiagnosticEngine& diagnostics);
    bool expandCppTypeAlias(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                            const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                            diagnostics::DiagnosticEngine& diagnostics,
                            const CppImportedTypeAlias*& expandedAlias) const;
    void bindChildTypeSyntaxes(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                               const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                               diagnostics::DiagnosticEngine& diagnostics, UnitBindingIndex& index);
    static std::vector<std::string> effectiveTypeNamespace(const ast::TypeSyntax* syntax,
                                                           const std::vector<std::string>& namespaceSegments);
    static bool isBuiltinTypeSurface(const ast::TypeSyntax* syntax, bool portableSimd);
    static void validatePortableSimdType(const ast::TypeSyntax* syntax, diagnostics::DiagnosticEngine& diagnostics);
    static void validateBuiltinTypeBinding(const ast::TypeSyntax* syntax, bool portableSimd, TypeNameBinding& binding,
                                           diagnostics::DiagnosticEngine& diagnostics);
    void appendObjectTypeRoot(TypeNameBinding& binding, const ast::TypeSyntax* syntax) const;
    void findReferencedInaccessibleType(std::size_t projectOrdinal, const std::string& wanted,
                                        std::string& internalMatch,
                                        std::optional<std::size_t>& inaccessibleOrdinal) const;
    void reportInaccessibleNestedType(const ast::TypeSyntax* syntax, std::size_t inaccessibleOrdinal,
                                      diagnostics::DiagnosticEngine& diagnostics) const;
    void reportInaccessibleReferencedType(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                                          const std::string& internalMatch,
                                          std::optional<std::size_t> inaccessibleOrdinal,
                                          diagnostics::DiagnosticEngine& diagnostics) const;
    void reportUnresolvedType(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                              const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                              std::size_t projectOrdinal, diagnostics::DiagnosticEngine& diagnostics) const;
    void resolveTypeNameBinding(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                                const std::vector<std::string>& namespaceSegments, const LookupEnvironment& environment,
                                TypeNameBinding& binding, diagnostics::DiagnosticEngine& diagnostics) const;
    void bindExpressionTypeReceiver(const ProjectSyntaxUnit& unit, const ast::AstNode* expression,
                                    const std::vector<std::string>& namespaceSegments,
                                    const LookupEnvironment& environment, UnitBindingIndex& index);

    std::vector<std::string> enclosingTypeSpellings(const LookupEnvironment& environment) const;
    std::vector<std::size_t> resolveTypeCandidates(std::size_t projectOrdinal,
                                                   const std::vector<std::string>& namespaceSegments,
                                                   const LookupEnvironment& environment,
                                                   const std::string& writtenName) const;
    std::vector<std::size_t> resolveModuleQualifiedTypeCandidates(std::size_t projectOrdinal,
                                                                  const std::string& writtenName,
                                                                  std::size_t moduleSeparator) const;
    void appendImportedNamespaceTypeCandidates(std::vector<std::size_t>& found, std::size_t projectOrdinal,
                                               const LookupEnvironment& environment, const std::string& candidate,
                                               bool simpleName) const;
    void appendReferencedModuleTypeCandidates(std::vector<std::size_t>& found, std::size_t projectOrdinal,
                                              const std::string& candidate, bool simpleName) const;
    void appendQualifiedTypeCandidate(std::vector<std::size_t>& found, std::size_t projectOrdinal,
                                      const LookupEnvironment& environment, const std::string& candidate,
                                      QualifiedNameTier tier, bool simpleName) const;
    std::vector<std::size_t> resolveExpressionTypeCandidates(std::size_t projectOrdinal,
                                                             const std::vector<std::string>& namespaceSegments,
                                                             const LookupEnvironment& environment,
                                                             const std::string& writtenName) const;
    std::vector<std::size_t> findExactTypeCandidates(std::size_t projectOrdinal, const std::string& fullyQualifiedName,
                                                     bool currentModuleFirst) const;
    // NSC-LIMIT-009. El nombre FUENTE de un tipo, con punto, en un modulo concreto:
    // `ns.Outer.Item`. Consulta primero el mapa canonico --donde la clave lleva `+`-- y despues
    // el indice de nombres fuente. Los dos mapas existen a proposito: el canonico es la
    // identidad, y sustituirlo por la forma con puntos volveria a hacer indistinguibles
    // `ns.Outer.Item` anidado y `ns.Outer.Item` de namespace.
    std::optional<std::size_t> findTypeInModule(std::size_t moduleOrdinal, const std::string& dottedName) const;
    // NSC-LIMIT-009. Un tipo cruza a otro modulo solo si el y TODOS sus contenedores son public.
    bool typeIsVisibleTo(std::size_t accessingProjectOrdinal, std::size_t typeOrdinal) const;
    // NSC-LIMIT-009. El anidado que un nombre habria nombrado si la accesibilidad lo permitiera.
    // Existe solo para el diagnostico: decir «no existe» de un tipo que esta escrito tres lineas
    // mas arriba manda al lector a buscar una errata que no hay.
    std::optional<std::size_t> findInaccessibleNestedType(std::size_t projectOrdinal,
                                                          const std::vector<std::string>& namespaceSegments,
                                                          const std::string& writtenName) const;
    // NSC-LIMIT-009. Un anidado `private` solo se ve desde su contenedor o desde otro tipo
    // anidado en el. Un anidado `public`/`internal` sigue la regla de modulo de siempre.
    bool nestedTypeIsVisible(std::size_t typeOrdinal, const LookupEnvironment& environment) const;
    // NSC-LIMIT-009. Los anidados directos de los contenedores lexicos, de dentro hacia fuera.
    // Es el PRIMER escalon de la busqueda dentro de un tipo, antes del namespace.
    bool namespaceExistsVisible(std::size_t projectOrdinal, const std::string& namespaceName) const;
    bool installImportedNamespaces(diagnostics::DiagnosticEngine& diagnostics);
    std::optional<std::string> resolveNamespaceTarget(std::size_t projectOrdinal,
                                                      const std::vector<std::string>& namespaceSegments,
                                                      const std::string& target) const;

    bool isProjectVisible(std::size_t ownerProjectOrdinal, std::size_t targetProjectOrdinal) const noexcept
    {
        return ownerProjectOrdinal < visibleProjectsByOwner_.size() &&
               targetProjectOrdinal < visibleProjectsByOwner_[ownerProjectOrdinal].size() &&
               visibleProjectsByOwner_[ownerProjectOrdinal][targetProjectOrdinal] != 0;
    }

    std::vector<std::unique_ptr<ModuleDeclarationSpace>> modules_;
    std::vector<std::vector<std::uint8_t>> visibleProjectsByOwner_;
    std::vector<std::pair<std::size_t, std::string>> importedNamespaces_;
    std::vector<CppImportedTypeDeclaration> cppImportedTypes_;
    std::unique_ptr<ast::AstArena> cppImportedSyntax_;
    std::vector<const ast::AstNode*> cppImportedSyntheticSyntax_;
    std::vector<CppImportedTypeAlias> cppImportedTypeAliases_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppAliasesByDottedName_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppAliasesByUsr_;
    std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> cppAliasFirstSegments_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppImportedTypesByIdentityKey_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppImportedTypesByReconciledKey_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppImportedTypesByUsr_;
    std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
        cppImportedTypesByFqn_;
    std::unordered_map<std::size_t, std::size_t> cppImportedTypeIndices_;
    std::unordered_map<std::size_t, std::size_t> reconciledCppTypeOrdinals_;
    std::unordered_map<std::size_t, std::unordered_set<std::size_t>> reconciledCppTypeProjectsByCanonical_;
    std::vector<PendingTypeDeclaration> pendingTypes_;
    std::vector<NamedTypeDeclaration> namedTypes_;
    std::vector<NamedTypeDeclarationPart> externalTraitImplParts_;
    std::vector<NamespaceFunctionDeclaration> namespaceFunctions_;
    std::vector<NamespaceStateDeclaration> namespaceStates_;
    std::vector<TypeNameBinding> bindings_;
    std::vector<std::unordered_map<std::string, std::size_t>> typesByModule_;
    // NSC-LIMIT-009. `ns.Outer.Item` -> ordinal. Solo tipos anidados; nunca sustituye a
    // typesByModule_, que sigue siendo la clave canonica con `+`.
    std::vector<std::unordered_map<std::string, std::size_t>> nestedSourceNamesByModule_;
    std::vector<std::unordered_map<std::string, std::size_t>> reexportedTypesByModule_;
    // NSC-LIMIT-009. El nodo de sintaxis de cada parte -> su ordinal de tipo. Es lo que permite a
    // `bindNode` saber en que tipo esta entrando sin reconstruir la identidad a mano.
    std::unordered_map<const ast::AstNode*, std::size_t> typeOrdinalBySyntax_;
    std::vector<std::string> packageByProject_;
    std::vector<std::vector<std::string>> friendsByProject_;
    // packageByProject_ lower-cased once in initializeModules, for typeIsVisibleTo.
    std::vector<std::string> foldedPackageByProject_;
    // Each project's module name and its friend modules, lower-cased once in initializeModules.
    std::vector<std::string> foldedModuleByProject_;
    std::vector<std::unordered_set<std::string>> foldedFriendsByProject_;
    std::unordered_map<const ast::TypeSyntax*, std::size_t> bindingBySyntax_;
    const ProjectGenericModel* genericModel_ = nullptr;
    bool genericArgumentPrepass_ = false;
    bool cppValueTraitsPending_ = false;
    std::unordered_map<const ast::TypeSyntax*, TypeNameBinding> authoredGenericArgumentBindings_;
    // EN: IB1. The NativeSharp bases each type declares, from the prepass. A nested type of a base is found by its
    //     simple name inside a derived type (C#: the nested types of the base are members of the derived type).
    // ES: IB1. Las bases NativeSharp que declara cada tipo, del prepaso. Un tipo anidado de una base se encuentra
    //     por su nombre simple dentro de un tipo derivado.
    std::unordered_map<std::size_t, std::vector<std::size_t>> declaredBaseOrdinals_;
    std::vector<ExpressionTypeNameBinding> expressionTypeBindings_;
    std::unordered_map<const ast::AstNode*, std::size_t> expressionTypeBindingBySyntax_;
    std::unique_ptr<ProjectCompilationIndexes> ownedIndexes_;
    ProjectCompilationIndexes* indexes_ = nullptr;
    std::span<const PrecompiledSnapshotUnit> precompiledSnapshots_;
    std::size_t installedSnapshotUnits_ = 0;
    std::size_t installedDeclarationUnits_ = 0;
    std::optional<std::size_t> snapshotCaptureUnit_;
    std::optional<UnitDeclarationIndex> capturedDeclarations_;
    bool built_ = false;
};

const char* namedTypeDeclarationKindName(NamedTypeDeclarationKind kind) noexcept;
const char* namedTypeAccessibilityName(NamedTypeAccessibility accessibility) noexcept;
const char* typeNameBindingKindName(TypeNameBindingKind kind) noexcept;
} // namespace nativesharp::frontend

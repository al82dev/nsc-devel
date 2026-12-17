#pragma once

#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Frontend/NamespaceFunctionPart.h"
#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/PrecompiledNamespaceFunctionIdentity.h"
#include "nativesharp/Frontend/NamespaceStateInitializerKind.h"
#include "nativesharp/Frontend/NamespaceStateSymbol.h"
#include "nativesharp/Frontend/NamespaceFunctionReferenceBinding.h"
#include "nativesharp/Frontend/NamespaceStateReferenceBinding.h"
#include "nativesharp/Frontend/NamespaceCompletionScope.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Interop/CppDeferredFunctionCandidate.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::diagnostics
{
class DiagnosticEngine;
}

namespace nativesharp::frontend
{
class ProjectGenericModel;

namespace internal
{
struct FunctionLookupEnvironment;
struct WalkWork;
} // namespace internal

// A syntactic lookup request, not a resolved function or proof that the expression is callable.
struct CppFunctionDemand
{
    std::size_t projectOrdinal = 0;
    FileId fileId;
    const ast::AstNode* syntax = nullptr;
    std::string writtenName;
    std::string lexicalNamespace;
    std::vector<std::string> importedNamespaces;
    std::unordered_map<std::string, std::string> aliases;
    bool directCall = false;
    std::string lookupName;
    std::vector<std::string> lookupNamespaces;
    std::vector<std::size_t> visibleProjects;
};

// EN: T13-005. A call whose name lookup reaches a C++ function template of a visible project: the qualified
//     C++ names it may name. The first analysis of the bodies records the types of its arguments, so Clang can
//     deduce the template arguments before the bodies are analyzed again.
// ES: T13-005. Una llamada cuya busqueda de nombre alcanza una plantilla de funcion C++ de un proyecto visible:
//     los nombres C++ calificados que puede nombrar. El primer analisis de los cuerpos registra los tipos de sus
//     argumentos, para que Clang deduzca los argumentos de plantilla antes de analizar otra vez los cuerpos.
struct CppTemplateCallSite
{
    std::size_t projectOrdinal = 0;
    std::vector<std::string> qualifiedNames;
    // T14-003: a call to a C/C++ macro NativeSharp does not import, and why. / Una llamada a una macro no importada.
    std::string macroReason;
    // T19-003: a call to a C function-like macro, expanded by Clang. / Una llamada a una macro de funcion C.
    bool functionMacro = false;
    // T19-040: the arguments the macro takes as tokens. / Los argumentos que la macro toma como tokens.
    std::vector<unsigned> tokenParameters{};
};

// EN: T19-040. The wrapper Clang made for one call to a C macro that stringifies or pastes, and the arguments of
//     that call it takes as tokens (not analyzed nor passed).
// ES: T19-040. El envoltorio que hizo Clang para una llamada a una macro C que convierte en cadena o pega, y los
//     argumentos de esa llamada que toma como tokens (ni se analizan ni se pasan).
struct CppMacroCallWrapper
{
    std::string wrapper;
    std::vector<std::size_t> tokenArguments;
};

struct CppTemplateDeductionRequest
{
    const ast::AstNode* syntax = nullptr;
    // X2: explicit template type arguments (`m.add<int>(40)`). / Argumentos de tipo de plantilla explicitos.
    std::vector<std::string> explicitTemplateTypeKeys{};
    std::size_t projectOrdinal = 0;
    std::vector<std::string> qualifiedNames;
    std::vector<std::string> argumentTypeKeys;
    SourceRange range;
    // T19-003: the call names a C function-like macro. / La llamada nombra una macro de funcion C.
    bool functionMacro = false;
    // AB0 S3c (T089): the syntax of the callable (method, function, accessor or field initializer) whose body
    //     contains this call; null when it was not recorded from a body.
    const ast::AstNode* callableSyntax = nullptr;
};

class ProjectNamespaceFunctionModel final
{
public:
    // Supplies already-projected symbols before build; no ABI or C++ overload resolution is implied.
    bool setCppImportedFunctions(std::vector<NamespaceFunctionSymbol> functions, std::string& error);
    bool setCppImportedStates(std::vector<NamespaceStateSymbol> states, std::string& error);
    // EN: AB0 S3b (T215/T216). Adds deduced C/C++ specializations to a model that is already built, without
    //     building it again. Invariants it keeps: the ordinal of every existing function is unchanged (the new
    //     ones go after the last one); the identity checks of setCppImportedFunctions hold over the old and the
    //     new imported functions together; the name, namespace, namespace-prefix and extension indexes are what
    //     build() would have filled for a list with the new functions at its end; nothing else changes (states,
    //     diagnostics). What it does not do: bind the call references again. A call whose deduction produced a
    //     new function is bound by build() (bindNamespaceReferencesInUnit); a model completed with this method
    //     still has that call's old binding. Hence ProjectCompilation uses it only to verify, with
    //     NSC_CPP_INCREMENTAL_DEDUCTION, that the rebuilt model equals the old one plus the new functions.
    // ES: AB0 S3b (T215/T216). Agrega especializaciones deducidas a un modelo ya construido sin reconstruirlo;
    //     no vuelve a enlazar las referencias de llamada.
    bool appendCppImportedFunctions(std::vector<NamespaceFunctionSymbol> functions, const ProjectNameLookup& nameLookup,
                                    std::string& error);
    bool setCppDeferredFunctions(std::vector<interop::CppDeferredFunctionCandidate> functions, std::string& error);
    std::span<const interop::CppDeferredFunctionCandidate> cppDeferredFunctions() const noexcept;
    // PF2: the deferred candidates of one call syntax, in their original order.
    std::span<const interop::CppDeferredFunctionCandidate>
    cppDeferredFunctionsFor(const ast::AstNode* syntax) const noexcept;
    // Deferred unprojected C++ operator candidates deduplicated per (consumerProject, operatorName).
    std::span<const interop::CppDeferredFunctionCandidate>
    cppDeferredOperatorsFor(std::size_t consumerProject, std::string_view operatorName) const noexcept;
    bool setCaptureCppFunctionDemands(bool enabled) noexcept;
    std::span<const CppFunctionDemand> cppFunctionDemands() const noexcept;
    // T13-005: the call sites of C++ function templates, and the deductions the body analysis requests.
    // T13-005: las llamadas a plantillas de funcion C++ y las deducciones que pide el analisis de cuerpos.
    void setCppTemplateCallSites(std::unordered_map<const ast::AstNode*, CppTemplateCallSite> sites);

    // X2: the member function template specialization (by Clang USR) a call with explicit template arguments
    //     names, by its member expression. / La especializacion que nombra una llamada con argumentos explicitos.
    void setCppMemberTemplateSelections(std::unordered_map<const ast::AstNode*, std::string> selections)
    {
        cppMemberTemplateSelections_ = std::move(selections);
    }

    const std::string* cppMemberTemplateSelection(const ast::AstNode* member) const
    {
        const auto found = cppMemberTemplateSelections_.find(member);
        return found == cppMemberTemplateSelections_.end() ? nullptr : &found->second;
    }

    const CppTemplateCallSite* cppTemplateCallSite(const ast::AstNode* syntax) const;
    // T19-040. / T19-040.
    void setCppMacroCallWrappers(std::unordered_map<const ast::AstNode*, CppMacroCallWrapper> wrappers);
    const CppMacroCallWrapper* cppMacroCallWrapper(const ast::AstNode* syntax) const;
    void recordCppTemplateDeduction(CppTemplateDeductionRequest request) const;
    std::vector<CppTemplateDeductionRequest> cppTemplateDeductions() const;
    bool build(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
               std::span<const std::unique_ptr<ProjectSyntaxUnit>> units, diagnostics::DiagnosticEngine& diagnostics,
               const ProjectGenericModel* genericModel = nullptr);
    bool bindPrecompiledEscapeSummaries(std::span<const PrecompiledNamespaceFunctionIdentity> identities,
                                        std::string& error);

    std::span<const NamespaceFunctionSymbol> functions() const noexcept;
    std::span<const NamespaceStateSymbol> states() const noexcept;
    const NamespaceStateSymbol* findState(std::size_t projectOrdinal, std::string_view namespaceName,
                                          std::string_view name) const noexcept;
    std::span<const std::size_t> findFunctions(std::size_t projectOrdinal, std::string_view namespaceName,
                                               std::string_view name) const noexcept;
    std::span<const std::size_t> extensionFunctionsNamed(std::string_view name) const noexcept;
    bool hasExtensionFunctionIndex() const noexcept;
    const NamespaceFunctionReferenceBinding* referenceBinding(const ast::AstNode* callSyntax) const noexcept;
    const NamespaceFunctionReferenceBinding* extensionBinding(const ast::AstNode* memberSyntax) const noexcept;
    std::span<const NamespaceFunctionReferenceBinding> referenceBindings() const noexcept;
    const NamespaceStateReferenceBinding* stateReferenceBinding(const ast::AstNode* expressionSyntax) const noexcept;
    std::span<const NamespaceStateReferenceBinding> stateReferenceBindings() const noexcept;
    std::span<const NamespaceCompletionScope> completionScopes() const noexcept;
    bool isBuilt() const noexcept;

    // EN: Plan item 3.4. Accepted snapshots of restored public API units, set before build(). A
    //     namespace function or state whose declaration node has an entry in the `namespace-members`
    //     section takes its symbol from it; the declaration-copied fields, merging, duplicate checks
    //     and every index are still computed exactly as for a computed symbol.
    // ES: Punto 3.4 del plan. Snapshots aceptados de unidades de API pública restauradas, asignados
    //     antes de build(). Una función o un estado de namespace cuyo nodo de declaración tiene
    //     entrada en la sección `namespace-members` toma de ella su símbolo; los campos copiados de
    //     la declaración, la fusión, las comprobaciones de duplicados y todos los índices se siguen
    //     calculando igual que para un símbolo calculado.
    void setPrecompiledSnapshots(std::span<const PrecompiledSnapshotUnit> snapshots);
    std::size_t installedSnapshotFunctionCount() const noexcept;
    std::size_t installedSnapshotStateCount() const noexcept;
    // EN: Producer side. The reference compilation names the FileId of its captured API unit before
    //     build(); every function and state symbol computed from a declaration of that file is kept
    //     and written by writePrecompiledSnapshotNamespaceMembers.
    // ES: Lado productor. La compilación de referencia nombra el FileId de su unidad de API capturada
    //     antes de build(); cada símbolo de función y de estado calculado desde una declaración de
    //     ese archivo se conserva y lo escribe writePrecompiledSnapshotNamespaceMembers.
    void setPrecompiledSnapshotCaptureFile(FileId fileId) noexcept;
    bool writePrecompiledSnapshotNamespaceMembers(const PrecompiledSyntaxNodeIndex& index, std::string& payload,
                                                  std::string& error) const;

private:
    // EN: namespace -> name -> ordinals of every project, filled next to functionsByName_ and
    //     stateByName_. A reference resolves with one lookup instead of one per visible project.
    // ES: namespace -> nombre -> ordinales de todos los proyectos, llenado junto a
    //     functionsByName_ y stateByName_. Una referencia se resuelve con una búsqueda en lugar de
    //     una por proyecto visible.
    using OrdinalsByName =
        std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>;
    using OrdinalsByNamespaceName =
        std::unordered_map<std::string, OrdinalsByName, basic::TransparentStringHash, std::equal_to<>>;

    static std::span<const std::size_t> ordinalsInNamespace(const OrdinalsByNamespaceName& index,
                                                            std::string_view namespaceName,
                                                            std::string_view name) noexcept;
    static bool symbolVisibleFrom(std::size_t symbolProject, NamespaceFunctionAccessibility accessibility,
                                  std::size_t projectOrdinal, std::span<const std::size_t> visible) noexcept;
    void resetBuildState();
    void buildExtensionFunctionIndex();
    // AB0 S3b (T216): the index entries of the imported function at `ordinal` (shared by build and append).
    void indexImportedFunction(std::size_t ordinal);
    void collectNamespaceFunctions(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                   diagnostics::DiagnosticEngine& diagnostics, const ProjectGenericModel* genericModel,
                                   std::unordered_map<std::string, std::size_t>& symbolByIdentity,
                                   std::unordered_map<std::string, std::size_t>& exportedCByName);
    void collectNamespaceFunction(const NamespaceFunctionDeclaration& declaration, const ProjectNameLookup& nameLookup,
                                  const ProjectMemberModel& memberModel, diagnostics::DiagnosticEngine& diagnostics,
                                  const ProjectGenericModel* genericModel,
                                  std::unordered_map<std::string, std::size_t>& symbolByIdentity,
                                  std::unordered_map<std::string, std::size_t>& exportedCByName);
    void initializeNamespaceFunction(NamespaceFunctionSymbol& candidate,
                                     const NamespaceFunctionDeclaration& declaration,
                                     const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                     diagnostics::DiagnosticEngine& diagnostics) const;
    void configureNamespaceFunctionOperator(NamespaceFunctionSymbol& candidate) const;
    void collectNamespaceFunctionParameters(NamespaceFunctionSymbol& candidate,
                                            const NamespaceFunctionDeclaration& declaration, const ast::AstNode& syntax,
                                            const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                            diagnostics::DiagnosticEngine& diagnostics,
                                            const ProjectGenericModel* genericModel) const;
    MethodParameterSymbol initializeNamespaceFunctionParameter(const ast::AstNode& parameterNode,
                                                               const NamespaceFunctionDeclaration& declaration,
                                                               const ProjectNameLookup& nameLookup,
                                                               const ProjectMemberModel& memberModel) const;
    void validateNamespaceFunctionParameterPack(MethodParameterSymbol& parameter, bool& sawParameterPack,
                                                const ProjectNameLookup& nameLookup,
                                                const ProjectMemberModel& memberModel,
                                                diagnostics::DiagnosticEngine& diagnostics,
                                                const ProjectGenericModel* genericModel) const;
    void bindNamespaceFunctionParameterLifetime(MethodParameterSymbol& parameter, const ast::AstNode& syntax,
                                                std::size_t parameterIndex,
                                                diagnostics::DiagnosticEngine& diagnostics) const;
    void recordNamespaceFunctionParameter(NamespaceFunctionSymbol& candidate, MethodParameterSymbol parameter,
                                          const NamespaceFunctionDeclaration& declaration,
                                          std::unordered_map<std::string, const ast::AstNode*>& parameterNames,
                                          diagnostics::DiagnosticEngine& diagnostics) const;
    void validateNamespaceFunctionLifetimes(NamespaceFunctionSymbol& candidate, const ast::AstNode& syntax,
                                            diagnostics::DiagnosticEngine& diagnostics) const;
    void validateNamespaceFunctionReturnLifetimeSource(const NamespaceFunctionSymbol& candidate,
                                                       diagnostics::DiagnosticEngine& diagnostics) const;
    void finalizeNamespaceFunctionIdentity(NamespaceFunctionSymbol& candidate,
                                           diagnostics::DiagnosticEngine& diagnostics) const;
    void mergeNamespaceFunction(NamespaceFunctionSymbol candidate, const NamespaceFunctionDeclaration& declaration,
                                diagnostics::DiagnosticEngine& diagnostics,
                                std::unordered_map<std::string, std::size_t>& symbolByIdentity,
                                std::unordered_map<std::string, std::size_t>& exportedCByName);
    bool installSnapshotFunction(const NamespaceFunctionDeclaration& declaration, NamespaceFunctionSymbol& candidate);
    void captureSnapshotFunction(const NamespaceFunctionDeclaration& declaration,
                                 const NamespaceFunctionSymbol& candidate);
    bool installSnapshotState(const NamespaceStateDeclaration& declaration, NamespaceStateSymbol& state);
    void captureSnapshotState(const NamespaceStateDeclaration& declaration, const NamespaceStateSymbol& state);
    void initializeNamespaceState(NamespaceStateSymbol& state, const NamespaceStateDeclaration& declaration,
                                  const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel) const;
    void collectNamespaceStates(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                diagnostics::DiagnosticEngine& diagnostics);
    void collectNamespaceState(const NamespaceStateDeclaration& declaration, const ProjectNameLookup& nameLookup,
                               const ProjectMemberModel& memberModel, diagnostics::DiagnosticEngine& diagnostics);
    std::span<const std::size_t> visibleProjects(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal) const;
    bool namespaceExists(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                         std::string_view namespaceName) const;
    std::optional<std::string> resolveNamespace(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                std::string_view lexicalNamespace,
                                                const internal::FunctionLookupEnvironment& environment,
                                                std::string written) const;
    void appendFunctionCandidates(std::vector<std::size_t>& candidates, std::size_t projectOrdinal,
                                  std::size_t visibleProject, std::string_view namespaceName,
                                  std::string_view functionName) const;
    std::vector<std::size_t> candidatesInNamespace(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                   std::string_view namespaceName, std::string_view functionName) const;
    std::vector<std::size_t> extensionCandidatesInNamespace(const ProjectNameLookup& nameLookup,
                                                            std::size_t projectOrdinal, std::string_view namespaceName,
                                                            std::string_view functionName) const;
    void appendStateCandidate(std::vector<std::size_t>& candidates, std::size_t projectOrdinal,
                              std::size_t visibleProject, std::string_view namespaceName,
                              std::string_view stateName) const;
    std::vector<std::size_t> stateCandidatesInNamespace(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                        std::string_view namespaceName,
                                                        std::string_view stateName) const;
    void bindNamespaceReferences(const ProjectNameLookup& nameLookup,
                                 std::span<const std::unique_ptr<ProjectSyntaxUnit>> units);
    void bindNamespaceReferencesInUnit(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit);
    void walkNamespaceScope(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                            const ast::AstNode* scopeNode, std::size_t namespaceIndex,
                            std::size_t inheritedEnvironmentIndex, std::vector<std::string>& lexicalNamespaces,
                            std::vector<internal::FunctionLookupEnvironment>& environments,
                            std::vector<internal::WalkWork>& work);
    void walkNamespaceNode(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                           std::size_t namespaceIndex, std::size_t environmentIndex,
                           std::vector<std::string>& lexicalNamespaces,
                           std::vector<internal::FunctionLookupEnvironment>& environments,
                           std::vector<internal::WalkWork>& work, std::unordered_set<const ast::AstNode*>& visited,
                           std::unordered_set<const ast::AstNode*>& directCallCallees);
    bool scheduleNamespaceNodeScope(const ast::AstNode* node, std::size_t namespaceIndex, std::size_t environmentIndex,
                                    std::vector<std::string>& lexicalNamespaces,
                                    std::vector<internal::WalkWork>& work) const;
    void bindExtensionReference(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                                const ast::AstNode* node, std::string_view lexicalNamespace,
                                const internal::FunctionLookupEnvironment& environment);
    void captureCppFunctionDemand(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                                  const ast::AstNode* syntax, std::string_view lexicalNamespace,
                                  const internal::FunctionLookupEnvironment& environment, std::string_view written,
                                  bool directCall);
    void bindCallReference(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                           std::string_view lexicalNamespace, const internal::FunctionLookupEnvironment& environment,
                           std::unordered_set<const ast::AstNode*>& directCallCallees);
    void bindValueReferences(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                             const ast::AstNode* node, std::string_view lexicalNamespace,
                             const internal::FunctionLookupEnvironment& environment,
                             const std::unordered_set<const ast::AstNode*>& directCallCallees);
    void bindFunctionValueReference(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                                    const ast::AstNode* node, std::string_view lexicalNamespace,
                                    const internal::FunctionLookupEnvironment& environment, std::string_view written,
                                    const std::unordered_set<const ast::AstNode*>& directCallCallees);
    void bindStateReference(const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit,
                            const ast::AstNode* node, std::string_view lexicalNamespace,
                            const internal::FunctionLookupEnvironment& environment, std::string_view written);
    std::vector<std::size_t> resolveFunctionCandidates(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                       std::string_view lexicalNamespace,
                                                       const internal::FunctionLookupEnvironment& environment,
                                                       std::string_view written) const;
    std::vector<std::size_t> resolveStateCandidates(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                    std::string_view lexicalNamespace,
                                                    const internal::FunctionLookupEnvironment& environment,
                                                    std::string_view written) const;
    void scheduleNamespaceNodeChildren(const ast::AstNode* node, std::size_t namespaceIndex,
                                       std::size_t environmentIndex, std::vector<internal::WalkWork>& work) const;

    std::vector<NamespaceFunctionSymbol> functions_;
    std::vector<NamespaceFunctionSymbol> cppImportedFunctions_;
    std::vector<NamespaceStateSymbol> cppImportedStates_;
    std::vector<interop::CppDeferredFunctionCandidate> cppDeferredFunctions_;
    std::map<std::pair<std::size_t, std::string>, std::vector<interop::CppDeferredFunctionCandidate>, std::less<>>
        cppDeferredOperatorsByProjectAndName_;
    std::vector<CppFunctionDemand> cppFunctionDemands_;
    bool captureCppFunctionDemands_ = false;
    // T19-040: per-call macro wrappers. / Envoltorios de macro por llamada.
    std::unordered_map<const ast::AstNode*, CppMacroCallWrapper> cppMacroCallWrappers_;
    std::unordered_map<const ast::AstNode*, CppTemplateCallSite> cppTemplateCallSites_;
    std::unordered_map<const ast::AstNode*, std::string> cppMemberTemplateSelections_;

    struct CppTemplateDeductionSink
    {
        std::mutex mutex;
        std::vector<CppTemplateDeductionRequest> requests;
    };

    // Shared so the model stays copyable; the body analysis writes it from its workers.
    // Compartido para que el modelo siga siendo copiable; el analisis de cuerpos lo escribe desde sus hilos.
    std::shared_ptr<CppTemplateDeductionSink> cppTemplateDeductions_ = std::make_shared<CppTemplateDeductionSink>();
    std::vector<NamespaceStateSymbol> states_;
    // L-023: states whose initializer is not constant, and the statements synthesized to run them at the start of
    //     Main. / Estados con inicializador no constante y las sentencias sintetizadas que los ejecutan.
    std::vector<std::size_t> dynamicStateOrdinals_;
    // L-058: states whose initializer names other constants, retried once all are collected. / Reintentados.
    std::vector<std::pair<std::size_t, const NamespaceStateDeclaration*>> pendingConstantStates_;
    void resolvePendingNamespaceConstants(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                          diagnostics::DiagnosticEngine& diagnostics);
    void injectDynamicNamespaceInitializers(const ProjectNameLookup& nameLookup,
                                            std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                            diagnostics::DiagnosticEngine& diagnostics);
    std::unordered_map<std::string, std::size_t> stateByName_;
    std::unordered_map<std::string, std::vector<std::size_t>> functionsByName_;
    OrdinalsByNamespaceName functionsByNamespaceName_;
    std::unordered_map<std::string, std::vector<std::size_t>> cppFunctionsByNamespacePrefix_;
    OrdinalsByNamespaceName statesByNamespaceName_;
    std::map<std::string, std::vector<std::size_t>, std::less<>> extensionFunctionsByName_;
    OrdinalsByName cppExtensionFunctionsByName_;
    bool extensionFunctionIndexBuilt_ = false;
    std::vector<NamespaceFunctionReferenceBinding> referenceBindings_;
    std::unordered_map<const ast::AstNode*, std::size_t> referenceBindingBySyntax_;
    std::vector<NamespaceFunctionReferenceBinding> extensionBindings_;
    // NS304-T08-F06: indexed by source identity (file + begin offset), not by AST node pointer, so
    // the incremental binding survives re-parses that replace the node allocation.
    std::unordered_map<std::uint64_t, std::size_t> extensionBindingBySyntax_;
    std::vector<NamespaceStateReferenceBinding> stateReferenceBindings_;
    std::unordered_map<const ast::AstNode*, std::size_t> stateReferenceBindingBySyntax_;
    std::vector<NamespaceCompletionScope> completionScopes_;
    std::unordered_map<const ast::AstNode*, NamespaceFunctionSymbol> snapshotFunctions_;
    std::unordered_map<const ast::AstNode*, NamespaceStateSymbol> snapshotStates_;
    std::size_t installedSnapshotFunctions_ = 0;
    std::size_t installedSnapshotStates_ = 0;
    std::optional<FileId> snapshotCaptureFile_;
    std::vector<std::pair<const ast::AstNode*, NamespaceFunctionSymbol>> capturedFunctions_;
    std::vector<std::pair<const ast::AstNode*, NamespaceStateSymbol>> capturedStates_;
    bool built_ = false;
};
} // namespace nativesharp::frontend

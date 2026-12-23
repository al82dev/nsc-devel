#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include "MethodBodyInternals.h"
#include "ProjectBodyReplay.h"

#include "nativesharp/Basic/ScopedSubPhaseTimer.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/ProjectCallableWaveReducer.h"
#include "nativesharp/Frontend/ProjectCallableWaveScheduler.h"
#include "nativesharp/Frontend/ProjectConstructionModel.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Language/TraitSemantics.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
using method_body_detail::pointerContract;
using method_body_detail::resetMethodBodyTrace;
using method_body_detail::writeMethodBodyTrace;

void ProjectMethodBodyModel::initializeNamespaceCallableAdapters(
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectNamespaceFunctionModel& namespaceFunctionModel)
{
    nameLookup_ = &nameLookup;
    memberModel_ = &memberModel;
    namespaceFunctionModel_ = &namespaceFunctionModel;
    expressionTypeBindingIndex_.clear();
    callBindingIndex_.clear();
    nameBindingIndex_.clear();
    constructionSites_.clear();
    constructionSiteIndex_.clear();
    nextConstructionSequenceByCallable_.clear();
    namespaceCallableBase_ = memberModel.members().size();
    namespaceCallableAdapters_.clear();
    namespaceCallableAdapters_.reserve(namespaceFunctionModel.functions().size());
    for (std::size_t functionOrdinal = 0; functionOrdinal < namespaceFunctionModel.functions().size();
         ++functionOrdinal)
    {
        const NamespaceFunctionSymbol& function = namespaceFunctionModel.functions()[functionOrdinal];
        ClassMemberSymbol adapter;
        adapter.kind = ClassMemberKind::Method;
        adapter.accessibility = function.accessibility == NamespaceFunctionAccessibility::Public
                                    ? ClassMemberAccessibility::Public
                                    : ClassMemberAccessibility::Internal;
        adapter.declaringTypeOrdinal = nameLookup.namedTypes().size();
        adapter.sourceOrdinal = function.sourceOrdinal;
        adapter.declarationOrdinal = functionOrdinal;
        adapter.fileId = function.fileId;
        adapter.range = function.range;
        adapter.syntax = function.definitionSyntax;
        for (const NamespaceFunctionPart& part : function.parts)
        {
            if (!part.hasBody)
            {
                continue;
            }
            adapter.sourceOrdinal = part.sourceOrdinal;
            adapter.fileId = part.fileId;
            adapter.range = part.range;
            break;
        }
        adapter.name = function.name;
        adapter.declaredTypeSyntax = function.declaredTypeSyntax;
        adapter.declaredTypeKey = function.declaredTypeKey;
        adapter.declaredPointerPointeeReadonly =
            (function.declaredTypeSyntax && function.declaredTypeSyntax->isPointeeConst()) ||
            (function.cppReturnType && interop::cppPointeeReadonlyForNativeSharp(*function.cppReturnType));
        adapter.declaredPointerPointeeVolatile =
            (function.declaredTypeSyntax && function.declaredTypeSyntax->isPointeeVolatile()) ||
            // C1-01: the volatile base of a pointer to pointer. / El volatile base de un puntero a puntero.
            (function.cppReturnType && interop::cppPointeeVolatileForNativeSharp(*function.cppReturnType));
        // C1-02: the intermediate levels of the result. / Los niveles intermedios del resultado.
        adapter.declaredPointerLevelQualifiers =
            function.declaredTypeSyntax ? function.declaredTypeSyntax->pointerLevelQualifiers()
            : function.cppReturnType    ? interop::cppPointerLevelQualifiers(*function.cppReturnType)
                                        : 0U;
        // T19-002: a C `_Atomic T*` result points to atomic storage. / Un resultado C `_Atomic T*` apunta a
        //     almacenamiento atomico.
        adapter.cppDeclaredPointerPointeeAtomic =
            function.cppReturnType && function.cppReturnType->kind == interop::CppTypeKind::Pointer &&
            function.cppReturnType->element && function.cppReturnType->element->kind == interop::CppTypeKind::Atomic;
        adapter.declaredErrorTypeSyntax = function.declaredErrorTypeSyntax;
        adapter.declaredErrorTypeKey = function.declaredErrorTypeKey;
        adapter.effects = function.effects;
        adapter.declaredOwnership = function.declaredOwnership;
        adapter.parameters = function.parameters;
        adapter.signatureKey = function.signatureKey;
        adapter.hasImplicitThis = false;
        adapter.isStatic = true;
        adapter.isReferenceReturn = function.isReferenceReturn;
        // T19-007: a C++ `const T&` result is read-only. / Un resultado C++ `const T&` es de solo lectura.
        //     A `T&&` result (an xvalue) too: it is read or passed on, not assigned. / Un resultado `T&&` tambien.
        adapter.cppReadonlyReferenceReturn =
            function.isReferenceReturn && function.cppReturnType &&
            ((function.cppReturnType->kind == interop::CppTypeKind::LValueReference &&
              function.cppReturnType->element && function.cppReturnType->element->isConst) ||
             function.cppReturnType->kind == interop::CppTypeKind::RValueReference);
        adapter.returnLifetimeName = function.returnLifetimeName;
        adapter.lifetimeParameters = function.lifetimeParameters;
        adapter.lifetimeOutlivesConstraints = function.lifetimeOutlivesConstraints;
        adapter.parameterEscapeSummary = function.parameterEscapeSummary;
        adapter.isVariadic = function.isVariadic;
        adapter.inliningPolicy = function.inliningPolicy;
        // NS304-T08-F04: an extension operator adapter is a user operator with its trait key. The
        // operator is detected by its operator method name (op_Addition), not the operatorToken.
        const language::OperatorTraitContract* contract =
            language::operatorTraitContractForMethod(function.name, function.parameters.size());
        adapter.isUserOperator = contract != nullptr;
        if (adapter.isUserOperator)
        {
            adapter.operatorTraitKey = std::string(contract->langItem);
        }
        namespaceCallableAdapters_.push_back(std::move(adapter));
    }
    namespaceCallableAdaptersView_ = namespaceCallableAdapters_;
}

void ProjectMethodBodyModel::validateDeclaredErrorTypes(const ProjectNameLookup& nameLookup,
                                                        const ProjectMemberModel& memberModel,
                                                        diagnostics::DiagnosticEngine& diagnostics) const
{
    // T07-F02 validates every declared error in the completed type graph. Name binding has
    // already canonicalized the syntax; inheritance now proves that the contract is a native
    // Exception reference rather than an arbitrary payload type.
    const std::optional<std::size_t> exceptionRoot = exceptionRootTypeOrdinal();
    const std::size_t callableCount = memberModel.members().size() + namespaceCallableAdapters().size();
    for (std::size_t ordinal = 0; ordinal < callableCount; ++ordinal)
    {
        const ClassMemberSymbol* callable = methodSymbol(ordinal);
        if (callable == nullptr || callable->declaredErrorTypeKey.empty())
        {
            continue;
        }
        const std::optional<std::size_t> errorOrdinal =
            inheritanceModel_->typeOrdinalForTypeKey(callable->declaredErrorTypeKey);
        if (!exceptionRoot.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               callable->range,
                               "NativeSharp.Core.Exception must be declared before throws contracts can be used");
        }
        else if (!errorOrdinal.has_value() || !isExceptionTypeOrdinal(*errorOrdinal))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               callable->range,
                               "throws type '" + callable->declaredErrorTypeKey +
                                   "' must be NativeSharp.Core.Exception or derive from it");
        }
    }
    for (const NamedTypeDeclaration& type : nameLookup.namedTypes())
    {
        if (type.kind != NamedTypeDeclarationKind::Delegate || type.syntax == nullptr ||
            type.syntax->throwsTypeSyntax() == nullptr)
        {
            continue;
        }
        const std::string errorTypeKey = memberModel.canonicalTypeKey(type.syntax->throwsTypeSyntax(), nameLookup);
        const std::optional<std::size_t> errorOrdinal = inheritanceModel_->typeOrdinalForTypeKey(errorTypeKey);
        if (exceptionRoot.has_value() && errorOrdinal.has_value() && isExceptionTypeOrdinal(*errorOrdinal))
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, type.range,
                           "delegate throws type '" + errorTypeKey +
                               "' must be NativeSharp.Core.Exception or derive from it");
    }
}

std::optional<std::size_t>
ProjectMethodBodyModel::resolveKnownCoreTypeOrdinal(std::string_view fullyQualifiedName,
                                                    NamedTypeDeclarationKind kind) const noexcept
{
    if (nameLookup_ == nullptr)
    {
        return std::nullopt;
    }
    for (const std::size_t ordinal : nameLookup_->typeOrdinalsForName(fullyQualifiedName))
    {
        if (ordinal >= nameLookup_->namedTypes().size())
        {
            continue;
        }
        const NamedTypeDeclaration& type = nameLookup_->namedTypes()[ordinal];
        if (type.kind == kind && type.identity.fullyQualifiedNameView() == fullyQualifiedName)
        {
            return ordinal;
        }
    }
    return std::nullopt;
}

void ProjectMethodBodyModel::initializeKnownCoreTypes()
{
    coreExceptionTypeOrdinal_ =
        resolveKnownCoreTypeOrdinal("NativeSharp.Core.Exception", NamedTypeDeclarationKind::Class);
    coreDisposableTypeOrdinal_ =
        resolveKnownCoreTypeOrdinal("NativeSharp.Core.IDisposable", NamedTypeDeclarationKind::Interface);
    coreStringTypeOrdinal_ = resolveKnownCoreTypeOrdinal("NativeSharp.Core.String", NamedTypeDeclarationKind::Class);

    const auto typeKey = [this](std::string_view name, NamedTypeDeclarationKind kind)
    {
        const std::optional<std::size_t> ordinal = resolveKnownCoreTypeOrdinal(name, kind);
        return ordinal.has_value() ? "type:" + nameLookup_->namedTypes()[*ordinal].identity.key() : std::string{};
    };
    coreStringViewTypeKey_ = typeKey("NativeSharp.Core.StringView", NamedTypeDeclarationKind::Struct);
    coreThreadStartTypeKey_ = typeKey("NativeSharp.Core.Threading.ThreadStart", NamedTypeDeclarationKind::Delegate);
    coreMemoryOrderTypeKey_ = typeKey("NativeSharp.Core.Threading.MemoryOrder", NamedTypeDeclarationKind::Enum);
    coreReadOnlyByteSpanTypeKey_ = genericModel_ != nullptr
                                       ? genericModel_->closedTypeKeyForTemplate("ReadOnlySpan", "builtin:byte")
                                       : std::string{};
}

void ProjectMethodBodyModel::initializeParameterEscapeSummaries(const ProjectMemberModel& memberModel)
{
    parameterEscapeSummaries_.clear();
    pointerOutputObjectOrigins_.clear();
    prototypeViewOutputEdges_.clear();
    prototypeDirectViewProducerCandidates_.clear();
    parameterEscapeSummaries_.resize(memberModel.members().size() + namespaceCallableAdapters().size());
    directArrayReferenceWrites_.clear();
    directArrayReferenceWrites_.resize(parameterEscapeSummaries_.size());
    directArrayReferenceWritesUnknown_.assign(parameterEscapeSummaries_.size(), false);
    for (std::size_t callableOrdinal = 0; callableOrdinal < parameterEscapeSummaries_.size(); ++callableOrdinal)
    {
        const ClassMemberSymbol* callable = methodSymbol(callableOrdinal);
        if (callable == nullptr)
        {
            continue;
        }
        std::vector<language::EscapeClass>& summary = parameterEscapeSummaries_[callableOrdinal];
        if (callable->parameterEscapeSummary.size() == callable->parameters.size())
        {
            summary = callable->parameterEscapeSummary;
            continue;
        }
        const bool hasBody = callable->syntax != nullptr && callable->syntax->first() != nullptr;
        const bool conservative = callable->isPrecompiled || callable->isImportedC || callable->isExternC || !hasBody ||
                                  callable->genericTemplateOrdinal.has_value() || !callable->genericTemplateKey.empty();
        // EN: An imported C function (`extern C from`, or a bodiless non-exported `extern`) starts as
        //     ForeignImport: call sites already trust it, and a wrapper that only forwards to it now
        //     publishes that same trust instead of Unknown (docs/fixes/contrato-escape-importacion-c.md).
        // ES: Una funcion C importada (`extern C from`, o un `extern` sin cuerpo no exportado) empieza como
        //     ForeignImport: los sitios de llamada ya confian en ella, y un envoltorio que solo le reenvia
        //     publica ahora esa misma confianza en lugar de Unknown.
        const bool foreignImport = callable->isImportedC || (callable->isExternC && !hasBody && !callable->isExported);
        summary.assign(callable->parameters.size(), foreignImport  ? language::EscapeClass::ForeignImport
                                                    : conservative ? language::EscapeClass::Unknown
                                                                   : language::EscapeClass::NoEscape);
        // An explicitly declared interface contract is checked against every
        // implementation after body summaries have reached their fixed point.
        if (!callable->isPrecompiled && interfaceModel_ != nullptr &&
            interfaceModel_->isInterface(callable->declaringTypeOrdinal))
        {
            for (std::size_t parameter = 0; parameter < callable->parameters.size(); ++parameter)
            {
                const auto& item = callable->parameters[parameter];
                if (item.passKind == ParameterPassKind::Out && item.syntax != nullptr &&
                    item.syntax->auxiliaryText().find("|escape:noescape") != std::string::npos)
                {
                    summary[parameter] = language::EscapeClass::NoEscape;
                }
            }
        }
    }
}

bool ProjectMethodBodyModel::isDeferredGenericMethod(std::size_t ordinal, const ProjectMemberModel& memberModel,
                                                     const ProjectNameLookup& nameLookup) const
{
    if (ordinal >= memberModel.members().size())
    {
        return false;
    }
    const ClassMemberSymbol& candidate = memberModel.members()[ordinal];
    const bool deferredMethod = candidate.kind == ClassMemberKind::Method && !candidate.isVirtual &&
                                !candidate.isOverride && !candidate.isAbstract && !candidate.isUserConversion;
    // EN: Freeze (item 130a): an instance constructor of a closed generic type is demand-driven too.
    // ES: Congelamiento (elemento 130a): un constructor de instancia de un tipo generico cerrado
    //     tambien es bajo demanda.
    const bool deferredConstructor = candidate.kind == ClassMemberKind::Constructor && !candidate.isStatic;
    if (!deferredMethod && !deferredConstructor)
    {
        return false;
    }
    constexpr std::string_view prefix = "stage44-specialization:";
    if (candidate.syntax != nullptr && candidate.syntax->auxiliaryText().starts_with(prefix))
    {
        return true;
    }
    return candidate.declaringTypeOrdinal < nameLookup.namedTypes().size() &&
           nameLookup.namedTypes()[candidate.declaringTypeOrdinal].syntax != nullptr &&
           nameLookup.namedTypes()[candidate.declaringTypeOrdinal].syntax->auxiliaryText().starts_with(prefix);
}

bool ProjectMethodBodyModel::declaringTypeIsPubliclyReachable(
    std::size_t typeOrdinal, const ProjectNameLookup& nameLookup,
    std::optional<std::size_t> publicSurfaceProjectOrdinal) const
{
    if (!publicSurfaceProjectOrdinal.has_value())
    {
        return false;
    }
    while (typeOrdinal < nameLookup.namedTypes().size())
    {
        const NamedTypeDeclaration& type = nameLookup.namedTypes()[typeOrdinal];
        if (type.projectOrdinal != *publicSurfaceProjectOrdinal || type.accessibility != NamedTypeAccessibility::Public)
        {
            return false;
        }
        if (!type.containingTypeOrdinal.has_value())
        {
            return true;
        }
        typeOrdinal = *type.containingTypeOrdinal;
    }
    return false;
}

void ProjectMethodBodyModel::seedDemandedGenericMethods(const ProjectNameLookup& nameLookup,
                                                        const ProjectMemberModel& memberModel,
                                                        const ProjectInterfaceModel& interfaceModel,
                                                        std::optional<std::size_t> publicSurfaceProjectOrdinal,
                                                        std::unordered_set<std::size_t>& demandedGenericMethods) const
{
    // A library publishes the complete callable surface of every public closed generic type it
    // owns. Demand those bodies even when the producer never calls them itself: a consumer can.
    // Executables pass no public-surface ordinal and retain the ordinary reachability-only policy.
    // Private/internal helpers are discovered transitively from these roots by the call/delegate
    // closure below, exactly as they are for roots demanded by source code.
    if (publicSurfaceProjectOrdinal.has_value())
    {
        for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
        {
            const ClassMemberSymbol& member = memberModel.members()[memberOrdinal];
            const bool callableAccessibility = member.accessibility == ClassMemberAccessibility::Public ||
                                               member.accessibility == ClassMemberAccessibility::Protected;
            // EN: Freeze (item 130a): constructors are not seeded; a consumer demands the one it
            //     selects.
            // ES: Congelamiento (elemento 130a): los constructores no se siembran; un consumidor
            //     demanda el que elige.
            // EN: Freeze (item 139): except the public and protected instance constructors of a closed
            //     specialization this library publishes. NSMETA promises them with a physical identity, so
            //     the producer owns them; a private one is reached through the chains of the seeded ones.
            // ES: Congelamiento (elemento 139): salvo los constructores de instancia publicos y
            //     protegidos de una especializacion cerrada que esta biblioteca publica. NSMETA los promete
            //     con identidad fisica, asi que son del productor; uno privado se alcanza por las cadenas de
            //     los sembrados.
            const bool seededKind =
                member.kind == ClassMemberKind::Method || member.kind == ClassMemberKind::Constructor;
            if (callableAccessibility && seededKind &&
                isDeferredGenericMethod(memberOrdinal, memberModel, nameLookup) &&
                declaringTypeIsPubliclyReachable(member.declaringTypeOrdinal, nameLookup, publicSurfaceProjectOrdinal))
            {
                demandedGenericMethods.insert(memberOrdinal);
            }
        }
    }
    // A concrete interface table is an executable reference just like a direct call or delegate
    // conversion. A method cloned from `Box<T>` is otherwise deferred, and an invocation through
    // `IValue` selects the interface contract member rather than the concrete `Box<int>.Get`
    // member. Waiting for the call/delegate closure below therefore leaves the implementation
    // without bindings: Stage 36 can see the semantic slot but HIR has no function to put in it.
    // Seed every concrete implementation selected by ProjectInterfaceModel before analyzing the
    // transitive call graph. Constraint-invalid specializations remain protected by the normal
    // specializationSatisfiesConstraints guard inside the loop.
    for (const ClassInterfaceTablePlan& plan : interfaceModel.tablePlans())
    {
        for (const std::optional<std::size_t> implementation : plan.implementationMemberOrdinals)
        {
            if (implementation.has_value() && isDeferredGenericMethod(*implementation, memberModel, nameLookup))
            {
                demandedGenericMethods.insert(*implementation);
            }
        }
    }
}

// EN: Freeze (item 130a). A class without explicit constructors gets an implicit default that chains
//     to the nearest base constructor callable without arguments; when that constructor belongs to a
//     closed generic type it is demanded up front, because the implicit default is bound for every
//     class whether or not it is constructed.
// ES: Congelamiento (elemento 130a). Una clase sin constructores explicitos recibe un default
//     implicito que encadena al constructor base mas cercano invocable sin argumentos; si ese
//     constructor es de un tipo generico cerrado se demanda de entrada, porque el default implicito se
//     enlaza para toda clase, se construya o no.
void ProjectMethodBodyModel::seedImplicitChainConstructors(
    const ProjectConstructionModel* resolver, const ProjectNameLookup& nameLookup,
    const ProjectMemberModel& memberModel, std::unordered_set<std::size_t>& demandedGenericMethods) const
{
    if (resolver == nullptr)
    {
        return;
    }
    for (std::size_t typeOrdinal = 0; typeOrdinal < nameLookup.namedTypes().size(); ++typeOrdinal)
    {
        if (nameLookup.namedTypes()[typeOrdinal].kind != NamedTypeDeclarationKind::Class ||
            !memberModel.constructorsOfType(typeOrdinal).empty())
        {
            continue;
        }
        const std::optional<std::size_t> target = resolver->previewImplicitChainConstructor(typeOrdinal);
        if (target.has_value() && isDeferredGenericMethod(*target, memberModel, nameLookup))
        {
            demandedGenericMethods.insert(*target);
        }
    }
}

// EN: Freeze (item 130a). The constructors selected by the construction sites of the callables just
//     analyzed (or of every site, after the field initializers) and by the this(...)/base(...)
//     initializer of each constructor just analyzed. A closed generic constructor not demanded yet is
//     queued, so the chain is followed constructor by constructor.
// ES: Congelamiento (elemento 130a). Los constructores que eligen los sitios de construccion de los
//     callables recien analizados (o todos los sitios, despues de los inicializadores de campo) y el
//     inicializador this(...)/base(...) de cada constructor recien analizado. Un constructor generico
//     cerrado aun no demandado se encola, asi la cadena se sigue constructor por constructor.
void ProjectMethodBodyModel::collectConstructorDemands(const ProjectConstructionModel* resolver,
                                                       std::span<const std::size_t> analyzedCallables, bool everySite,
                                                       const ProjectNameLookup& nameLookup,
                                                       const ProjectMemberModel& memberModel,
                                                       std::unordered_set<std::size_t>& demandedGenericMethods,
                                                       std::vector<std::size_t>& newlyDemanded) const
{
    if (resolver == nullptr)
    {
        return;
    }
    const std::unordered_set<std::size_t> analyzed(analyzedCallables.begin(), analyzedCallables.end());
    std::vector<std::optional<std::size_t>> targets;
    const std::size_t startIndex = std::min(lastScannedConstructionSiteIndex_, constructionSites_.size());
    for (std::size_t idx = startIndex; idx < constructionSites_.size(); ++idx)
    {
        const ProjectConstructionSite& site = constructionSites_[idx];
        if (everySite || analyzed.contains(site.callableOrdinal))
        {
            targets.push_back(resolver->previewConstructionConstructor(site));
        }
    }
    lastScannedConstructionSiteIndex_ = constructionSites_.size();
    for (const std::size_t callable : analyzedCallables)
    {
        if (callable < memberModel.members().size() &&
            memberModel.members()[callable].kind == ClassMemberKind::Constructor &&
            !memberModel.members()[callable].isStatic)
        {
            targets.push_back(resolver->previewInitializerConstructor(callable));
        }
    }
    for (const std::optional<std::size_t>& target : targets)
    {
        if (target.has_value() && isDeferredGenericMethod(*target, memberModel, nameLookup) &&
            demandedGenericMethods.insert(*target).second)
        {
            newlyDemanded.push_back(*target);
        }
    }
}

bool ProjectMethodBodyModel::constructorBodyDeferred(std::size_t memberOrdinal) const
{
    if (memberModel_ == nullptr || nameLookup_ == nullptr || memberOrdinal >= memberModel_->members().size())
    {
        return false;
    }
    const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
    return member.kind == ClassMemberKind::Constructor && !member.isPrecompiled &&
           isDeferredGenericMethod(memberOrdinal, *memberModel_, *nameLookup_) &&
           !analyzedCallableMembers_.contains(memberOrdinal);
}

std::vector<std::size_t>
ProjectMethodBodyModel::createCallableWorklist(const ProjectNameLookup& nameLookup,
                                               const ProjectMemberModel& memberModel,
                                               const std::unordered_set<std::size_t>& demandedGenericMethods) const
{
    std::vector<std::size_t> callableWorklist;
    callableWorklist.reserve(memberModel.members().size());
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& member = memberModel.members()[memberOrdinal];
        if (member.isPrecompiled ||
            ((member.kind != ClassMemberKind::Method && member.kind != ClassMemberKind::Constructor &&
              member.kind != ClassMemberKind::Destructor) ||
             member.syntax == nullptr || member.syntax->first() == nullptr) ||
            (isDeferredGenericMethod(memberOrdinal, memberModel, nameLookup) &&
             !demandedGenericMethods.contains(memberOrdinal)))
        {
            continue;
        }
        callableWorklist.push_back(memberOrdinal);
    }
    for (std::size_t functionOrdinal = 0; functionOrdinal < namespaceCallableAdapters().size(); ++functionOrdinal)
    {
        const ClassMemberSymbol& callable = namespaceCallableAdapters()[functionOrdinal];
        if (callable.syntax != nullptr && callable.syntax->first() != nullptr)
        {
            callableWorklist.push_back(namespaceCallableBase_ + functionOrdinal);
        }
    }
    return callableWorklist;
}

std::vector<std::size_t> ProjectMethodBodyModel::collectEligibleCallables(
    const std::vector<std::size_t>& callableWorklist, std::size_t& workCursor, std::size_t waveOrdinal,
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectNamespaceFunctionModel& namespaceFunctionModel, const ProjectInheritanceModel& inheritanceModel,
    const ProjectInterfaceModel& interfaceModel, const ProjectGenericModel* genericModel,
    const ProjectGenericConstraintModel* genericConstraintModel)
{
    const std::size_t waveEnd = callableWorklist.size();
    std::vector<std::size_t> eligibleCallables;
    eligibleCallables.reserve(waveEnd - workCursor);
    for (; workCursor < waveEnd; ++workCursor)
    {
        const ProjectCallableAnalysisContext context(callableWorklist[workCursor], waveOrdinal, nameLookup, memberModel,
                                                     namespaceFunctionModel, inheritanceModel, interfaceModel,
                                                     genericModel, genericConstraintModel);
        if (!callableCanBeAnalyzed(context))
        {
            ++callableAnalysisStatistics_.callablesSkipped;
            continue;
        }
        eligibleCallables.push_back(context.callableOrdinal());
    }
    return eligibleCallables;
}

void ProjectMethodBodyModel::mergeCallableWave(std::vector<ProjectCallableAnalysisResult> waveResults,
                                               std::size_t waveOrdinal, std::span<const std::size_t> analyzedCallables,
                                               const ProjectNameLookup& nameLookup,
                                               const ProjectMemberModel& memberModel,
                                               const ProjectMethodBodyBuildOptions& options,
                                               std::unordered_set<std::size_t>& demandedGenericMethods,
                                               std::vector<std::size_t>& callableWorklist,
                                               diagnostics::DiagnosticEngine& diagnostics)
{
    callableAnalysisStatistics_.shardsCreated += waveResults.size();
    const auto mergeStarted =
        options.phaseTimingSink ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const std::vector<std::size_t> discoveries =
        ProjectCallableWaveReducer::reduce(*this, std::move(waveResults), diagnostics);
    if (options.phaseTimingSink)
    {
        const std::string phase = "method-bodies-wave-" + std::to_string(waveOrdinal) + "-merge";
        options.phaseTimingSink(phase, std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - mergeStarted));
    }
    std::vector<std::size_t> newlyDemanded;
    for (const std::size_t target : discoveries)
    {
        if (isDeferredGenericMethod(target, memberModel, nameLookup) && demandedGenericMethods.insert(target).second)
        {
            newlyDemanded.push_back(target);
        }
    }
    collectConstructorDemands(options.constructorDemandResolver, analyzedCallables, false, nameLookup, memberModel,
                              demandedGenericMethods, newlyDemanded);
    callableWorklist.insert(callableWorklist.end(), newlyDemanded.begin(), newlyDemanded.end());
    callableAnalysisStatistics_.callablesQueued += newlyDemanded.size();
    writeMethodBodyTrace("WAVE-END", "wave=" + std::to_string(waveOrdinal) +
                                         "|analyzed=" + std::to_string(analyzedCallables.size()) +
                                         "|discovered=" + std::to_string(newlyDemanded.size()));
}

bool ProjectMethodBodyModel::analyzeCallableWaves(
    ProjectBodyReplay* replay, const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectNamespaceFunctionModel& namespaceFunctionModel, const ProjectInheritanceModel& inheritanceModel,
    const ProjectInterfaceModel& interfaceModel, const ProjectGenericModel* genericModel,
    const ProjectGenericConstraintModel* genericConstraintModel, const ProjectMethodBodyBuildOptions& options,
    std::unordered_set<std::size_t>& demandedGenericMethods, std::vector<std::size_t>& callableWorklist,
    diagnostics::DiagnosticEngine& diagnostics)
{
    std::size_t workCursor = 0;
    std::size_t waveOrdinal = 0;
    ProjectCallableWaveScheduler waveScheduler(options.workerCount, options.workerPool);
    callableAnalysisStatistics_.requestedWorkers = waveScheduler.requestedWorkerCount();
    callableAnalysisStatistics_.effectiveWorkers = waveScheduler.effectiveWorkerCount();
    while (workCursor < callableWorklist.size())
    {
        std::vector<std::size_t> eligibleCallables = collectEligibleCallables(
            callableWorklist, workCursor, waveOrdinal, nameLookup, memberModel, namespaceFunctionModel,
            inheritanceModel, interfaceModel, genericModel, genericConstraintModel);
        callableAnalysisStatistics_.maximumWaveWidth =
            std::max(callableAnalysisStatistics_.maximumWaveWidth, eligibleCallables.size());
        if (waveScheduler.usesParallelWave(eligibleCallables.size()))
        {
            ++callableAnalysisStatistics_.parallelWaves;
        }
        else
        {
            ++callableAnalysisStatistics_.synchronousWaves;
        }
        std::vector<ProjectCallableAnalysisResult> waveResults;
        std::string waveError;
        writeMethodBodyTrace("WAVE-BEGIN", "wave=" + std::to_string(waveOrdinal) +
                                               "|callables=" + std::to_string(eligibleCallables.size()));
        const bool waveComplete = waveScheduler.run(
            eligibleCallables, waveOrdinal,
            [&](std::size_t callableOrdinal, std::size_t scheduledWave)
            {
                const ProjectCallableAnalysisContext context(callableOrdinal, scheduledWave, nameLookup, memberModel,
                                                             namespaceFunctionModel, inheritanceModel, interfaceModel,
                                                             genericModel, genericConstraintModel);
                if (replay && replay->hit(callableOrdinal))
                {
                    return replay->restore(*this, context);
                }
                return analyzeCallableIsolated(context);
            },
            options.cancellationCheck, waveResults, waveError, options.phaseTimingSink);
        if (!waveComplete)
        {
            if (options.executionError != nullptr)
            {
                *options.executionError = std::move(waveError);
            }
            return false;
        }
        for (const auto& result : waveResults)
        {
            if (replay && replay->hit(result.callableOrdinal()))
            {
                ++callableAnalysisStatistics_.callablesReused;
            }
            else
            {
                ++callableAnalysisStatistics_.callablesAnalyzed;
            }
            if (replay)
            {
                replay->capture(result);
            }
        }
        mergeCallableWave(std::move(waveResults), waveOrdinal, eligibleCallables, nameLookup, memberModel, options,
                          demandedGenericMethods, callableWorklist, diagnostics);
        ++waveOrdinal;
    }
    return true;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::bindFieldInitializerExpression(std::size_t memberOrdinal, const ClassMemberSymbol& field,
                                                       std::size_t rootScopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics)
{
    if (field.syntax->first()->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        // C7 "aggregate initializer": a field is filled against its declared type exactly the
        // way a local is. Same binder, so `V field = {1, 2};` and `V local = {1, 2};` cannot
        // disagree about arity, element types or partial fills.
        // LT1: with the field's declared pointee qualifier. / Con el calificador declarado del campo.
        const bool previousPointeeReadonly = aggregateArrayPointeeReadonly_;
        aggregateArrayPointeeReadonly_ = field.declaredPointerPointeeReadonly;
        ExpressionResult aggregate = bindAggregateInitializer(field.syntax->first(), field.declaredTypeKey,
                                                              memberOrdinal, rootScopeOrdinal, diagnostics);
        aggregateArrayPointeeReadonly_ = previousPointeeReadonly;
        return aggregate;
    }
    if (field.syntax->first()->kind() == ast::AstNodeKind::LambdaExpression && isDelegateTypeKey(field.declaredTypeKey))
    {
        return bindLambdaToDelegate(field.syntax->first(), field.declaredTypeKey, memberOrdinal, rootScopeOrdinal,
                                    diagnostics);
    }
    // EN: HN3. `T* field = new T(...);` of a C++ record creates the object on the heap, as a pointer initializer of
    //     a local does (HN1); a static field holds a non-trivially-destructible C++ object only by pointer.
    // ES: HN3. `T* campo = new T(...);` de un record C++ crea el objeto en el heap, como el inicializador puntero de
    //     un local (HN1); un campo estatico guarda un objeto C++ no trivialmente destructible solo por puntero.
    const std::string previousTarget = activeTargetTypeKey_;
    const ast::AstNode* const previousSource = targetTypedSource_;
    const bool heapInitializer = field.syntax->first()->kind() == ast::AstNodeKind::ObjectCreationExpression &&
                                 field.declaredTypeKey.ends_with('*');
    if (heapInitializer)
    {
        activeTargetTypeKey_ = field.declaredTypeKey;
        targetTypedSource_ = field.syntax->first();
    }
    ExpressionResult initializer = analyzeExpression(field.syntax->first(), memberOrdinal, rootScopeOrdinal,
                                                     diagnostics, isDelegateTypeKey(field.declaredTypeKey));
    if (heapInitializer)
    {
        activeTargetTypeKey_ = previousTarget;
        targetTypedSource_ = previousSource;
    }
    if (initializer.methodGroup && isDelegateTypeKey(field.declaredTypeKey))
    {
        initializer = bindMethodGroupToDelegate(field.syntax->first(), initializer, field.declaredTypeKey,
                                                memberOrdinal, rootScopeOrdinal, diagnostics);
    }
    return initializer;
}

bool ProjectMethodBodyModel::validateFieldInitializerConversion(const ClassMemberSymbol& field,
                                                                const ExpressionResult& initializer,
                                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    if (ProjectTypeConversion::isPointer(field.declaredTypeKey) && initializer.pointerPointeeVolatile &&
        !field.declaredPointerPointeeVolatile)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->first()->range(),
                           "field initializer would discard pointer pointee volatile qualification");
        return false;
    }
    if (method_body_detail::addsNestedPointeeConst(initializer.typeKey, initializer.pointerPointeeReadonly,
                                                   field.declaredTypeKey, field.declaredPointerPointeeReadonly))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->first()->range(),
                           std::string("field initializer: ") + method_body_detail::kNestedPointeeConstMessage);
        return false;
    }
    if (const char* error = method_body_detail::nestedPointerQualificationError(
            initializer.typeKey, initializer.pointerLevelQualifiers, initializer.pointerPointeeReadonly,
            initializer.pointerPointeeVolatile, field.declaredTypeKey, field.declaredPointerLevelQualifiers,
            field.declaredPointerPointeeReadonly, field.declaredPointerPointeeVolatile))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->first()->range(), std::string("field initializer: ") + error);
        return false;
    }
    if (ProjectTypeConversion::isPointer(field.declaredTypeKey) &&
        !language::pointerContractImplicitlyAssignable(
            pointerContract(initializer.pointerNullable, initializer.pointerPointeeReadonly,
                            initializer.pointerHasProvenance, initializer.pointerKnownAlignment,
                            initializer.pointerAddressSpace),
            pointerContract(field.declaredPointerNullable, field.declaredPointerPointeeReadonly,
                            field.declaredPointerHasProvenance, field.declaredPointerKnownAlignment,
                            field.declaredPointerAddressSpace)))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->first()->range(),
                           "field initializer does not satisfy the destination pointer nullability, mutability, "
                           "provenance, alignment, or address-space contract");
        return false;
    }
    const ProjectImplicitConversion conversion = classifyImportedFlexibleConversion(initializer, field.declaredTypeKey);
    if (!conversion.exists())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidConversion, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->first()->range(),
                           "cannot implicitly convert field initializer from '" + initializer.typeKey + "' to '" +
                               field.declaredTypeKey + "'");
    }
    return true;
}

void ProjectMethodBodyModel::analyzeFieldInitializer(std::size_t memberOrdinal, const ClassMemberSymbol& field,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    currentCallableLocalBase_ = locals_.size();
    currentCallableParameterCount_ = 0;
    currentCallableSyntax_ = field.syntax; // AB0 S3c (T089)
    noteCppReanalysisSubset();             // AB0 S3c (T219)
    const std::size_t rootScopeOrdinal = createScope(MethodScopeKind::FieldInitializer, memberOrdinal, std::nullopt);
    const ExpressionResult initializer =
        bindFieldInitializerExpression(memberOrdinal, field, rootScopeOrdinal, diagnostics);
    if (!initializer.valid || initializer.methodGroup)
    {
        return;
    }
    if (!validateFieldInitializerConversion(field, initializer, diagnostics))
    {
        return;
    }
    // EN: Freeze C-01 (plan item 115b): an instance field that is not `owned` does not destroy what it
    //     holds, so `new T()` as its initializer reaches no owner.
    // ES: Congelamiento C-01 (elemento 115b del plan): un campo de instancia que no es `owned` no destruye lo
    //     que guarda, así que `new T()` como su inicializador no llega a ningún dueño.
    if (!field.isStatic && field.declaredOwnership != sema::OwnershipKind::Owned &&
        isFreshObjectCreation(field.syntax->first(), initializer))
    {
        reportLostOwnership(field.syntax->first(), "the field '" + field.name + "', which is not owned", diagnostics);
    }
    if (field.isConst && !ProjectTypeConversion::isIntegral(field.declaredTypeKey) &&
        field.declaredTypeKey != "builtin:bool" && field.declaredTypeKey != "builtin:float" &&
        field.declaredTypeKey != "builtin:double" && field.declaredTypeKey != "builtin:string" &&
        field.declaredTypeKey != "builtin:decimal")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           field.syntax->range(),
                           "const fields are limited to integral, bool, float, double, and string types");
    }
}

void ProjectMethodBodyModel::analyzeFieldInitializers(const ProjectMemberModel& memberModel,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    // Stage 37: field initializers are semantic executable contexts too.  They deliberately have
    // no implicit-this context: an initializer may use literals, locals do not exist, and static
    // members may be referenced, but partially-constructed instance state is not addressable.
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& field = memberModel.members()[memberOrdinal];
        if (field.kind != ClassMemberKind::Field || field.syntax == nullptr || field.syntax->first() == nullptr)
        {
            continue;
        }
        // Stage 51.x: an enum constant's value was already validated and computed by
        // ProjectMemberModel::collectEnumMembers (plain integer literal or auto-increment,
        // range-checked against NativeSharp int) -- this generic field-initializer typechecking
        // loop does not apply: its declared type is deliberately the enum's own type, not an
        // integral/bool/float/double builtin, so the checks below would reject it by construction.
        if (field.isEnumConstant)
        {
            continue;
        }
        analyzeFieldInitializer(memberOrdinal, field, diagnostics);
    }
}

void ProjectMethodBodyModel::validateConstantFieldInitializers(const ProjectMemberModel& memberModel,
                                                               diagnostics::DiagnosticEngine& diagnostics) const
{
    // NSC-LIMIT-019. Validate after every initializer has been analyzed. ProjectMemberModel orders
    // types by stable identity rather than source order, so a transitive evaluator needs all name
    // and expression bindings to exist before it follows qualified dependencies.
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& field = memberModel.members()[memberOrdinal];
        if (field.kind != ClassMemberKind::Field || !field.isConst || field.isEnumConstant || field.syntax == nullptr ||
            field.syntax->first() == nullptr)
        {
            continue;
        }
        if (!isCompileTimeConstantExpression(field.syntax->first(), memberOrdinal))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               field.syntax->first()->range(),
                               "const field initializer must be a compile-time constant expression");
        }
    }
}

void ProjectMethodBodyModel::validateRequiredInliningCycles(const ProjectMemberModel& memberModel,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    // A required inlining contract cannot be honored by an all-required recursive cycle.  LLVM
    // deliberately refuses to expand recursive alwaysinline call sites, so diagnose the source
    // contract here instead of silently leaving a call behind.  Edges through an automatic or
    // preferred method are not rejected: after expanding the required callee, that ordinary call
    // remains a valid recursion boundary.
    std::vector<std::vector<std::size_t>> requiredCallGraph(memberModel.members().size());
    for (const MethodCallBinding& call : calls_)
    {
        if (call.resolution != MethodCallResolutionKind::Resolved || !call.selectedMemberOrdinal.has_value() ||
            call.callerMethodMemberOrdinal >= memberModel.members().size() ||
            *call.selectedMemberOrdinal >= memberModel.members().size())
        {
            continue;
        }
        const ClassMemberSymbol& caller = memberModel.members()[call.callerMethodMemberOrdinal];
        const ClassMemberSymbol& callee = memberModel.members()[*call.selectedMemberOrdinal];
        if (caller.inliningPolicy == InliningPolicy::Required && callee.inliningPolicy == InliningPolicy::Required)
        {
            requiredCallGraph[call.callerMethodMemberOrdinal].push_back(*call.selectedMemberOrdinal);
        }
    }
    std::vector<std::uint32_t> visitStamp(memberModel.members().size(), 0);
    std::uint32_t currentStamp = 0;
    std::vector<std::size_t> pending;
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& member = memberModel.members()[memberOrdinal];
        if (member.inliningPolicy != InliningPolicy::Required || member.syntax == nullptr)
        {
            continue;
        }
        if (requiredCallGraph[memberOrdinal].empty())
        {
            continue;
        }
        ++currentStamp;
        if (currentStamp == 0)
        {
            std::fill(visitStamp.begin(), visitStamp.end(), 0);
            currentStamp = 1;
        }
        pending.assign(requiredCallGraph[memberOrdinal].begin(), requiredCallGraph[memberOrdinal].end());
        bool recursive = false;
        while (!pending.empty() && !recursive)
        {
            const std::size_t candidate = pending.back();
            pending.pop_back();
            if (candidate == memberOrdinal)
            {
                recursive = true;
                break;
            }
            if (candidate >= visitStamp.size() || visitStamp[candidate] == currentStamp)
            {
                continue;
            }
            visitStamp[candidate] = currentStamp;
            pending.insert(pending.end(), requiredCallGraph[candidate].begin(), requiredCallGraph[candidate].end());
        }
        if (recursive)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                               member.syntax->range(),
                               "forceinline method '" + member.name +
                                   "' participates in a recursive forceinline call cycle and cannot be "
                                   "expanded at every call site");
        }
    }
}

bool ProjectMethodBodyModel::build(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                   const ProjectNamespaceFunctionModel& namespaceFunctionModel,
                                   const ProjectInheritanceModel& inheritanceModel,
                                   const ProjectInterfaceModel& interfaceModel, const ProjectGenericModel* genericModel,
                                   diagnostics::DiagnosticEngine& diagnostics,
                                   const ProjectGenericConstraintModel* genericConstraintModel,
                                   std::optional<std::size_t> publicSurfaceProjectOrdinal,
                                   const ProjectMethodBodyBuildOptions& options)
{
    return buildWithReuse(nullptr, nameLookup, memberModel, namespaceFunctionModel, inheritanceModel, interfaceModel,
                          genericModel, diagnostics, genericConstraintModel, publicSurfaceProjectOrdinal, options);
}

bool ProjectMethodBodyModel::buildWithReuse(
    ProjectBodyReuse* reuse, const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectNamespaceFunctionModel& namespaceFunctionModel, const ProjectInheritanceModel& inheritanceModel,
    const ProjectInterfaceModel& interfaceModel, const ProjectGenericModel* genericModel,
    diagnostics::DiagnosticEngine& diagnostics, const ProjectGenericConstraintModel* genericConstraintModel,
    std::optional<std::size_t> publicSurfaceProjectOrdinal, const ProjectMethodBodyBuildOptions& options)
{
    genericConstraintModel_ = genericConstraintModel;
    genericModel_ = genericModel;
    if (built_)
    {
        return !diagnostics.hasErrors();
    }
    cppReanalysisSubset_ = options.cppReanalysisSubset; // AB0 S3c (T219)
    resetMethodBodyTrace();
    writeMethodBodyTrace("BUILD-BEGIN",
                         "members=" + std::to_string(memberModel.members().size()) +
                             "|namespace-functions=" + std::to_string(namespaceFunctionModel.functions().size()) +
                             "|workers=" + std::to_string(options.workerCount));
    ownershipFlowStatistics_ = {};
    escapePropagationStatistics_ = {};
    callableAnalysisStatistics_ = {};
    valueTypeNoAddressCache_.clear();
    lastScannedConstructionSiteIndex_ = 0;
    arrayReferenceTypeInitStopsCache_.clear();
    if (!nameLookup.isBuilt() || !memberModel.isBuilt() || !inheritanceModel.isBuilt() || !interfaceModel.isBuilt())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidCall, diagnostics::DiagnosticSeverity::Error,
                           SourceRange(),
                           "project method-body binding requires completed name, member and inheritance models");
        built_ = true;
        return false;
    }

    struct ActiveTimingSinkGuard final
    {
        const std::function<void(std::string_view, std::chrono::nanoseconds)>*& slot;
        const std::function<void(std::string_view, std::chrono::nanoseconds)>* previous;

        ~ActiveTimingSinkGuard()
        {
            slot = previous;
        }
    };

    const ActiveTimingSinkGuard timingSinkGuard{activePhaseTimingSink_, activePhaseTimingSink_};
    activePhaseTimingSink_ = options.phaseTimingSink ? &options.phaseTimingSink : nullptr;

    std::unordered_set<std::size_t> demandedGenericMethods;
    std::vector<std::size_t> callableWorklist;
    {
        const basic::ScopedSubPhaseTimer setupTimer(activePhaseTimingSink_, "method-bodies.setup");
        initializeNamespaceCallableAdapters(nameLookup, memberModel, namespaceFunctionModel);
        inheritanceModel_ = &inheritanceModel;
        interfaceModel_ = &interfaceModel;
        initializeKnownCoreTypes();
        validateDeclaredErrorTypes(nameLookup, memberModel, diagnostics);
        initializeParameterEscapeSummaries(memberModel);

        // NSC-LIMIT-018. A closed generic type materializes all of its member SIGNATURES so normal
        // lookup and overload resolution can see the complete API. Its ordinary method BODIES remain
        // deferred for executables until a real call selects them. A library has external callers,
        // however, so its public/protected closed surface is seeded explicitly below. Destructors are
        // lifetime machinery and virtual methods can be referenced by a vtable without a syntactic call,
        // so those remain eager for every product.
        // EN: Freeze (item 130a): instance constructors of a closed generic type are deferred too; a
        //     construction, this(...) or base(...) that selects one demands it (collectConstructorDemands).
        // ES: Congelamiento (elemento 130a): los constructores de instancia de un tipo generico cerrado
        //     tambien se difieren; una construccion, this(...) o base(...) que elige uno lo demanda
        //     (collectConstructorDemands).
        seedDemandedGenericMethods(nameLookup, memberModel, interfaceModel, publicSurfaceProjectOrdinal,
                                   demandedGenericMethods);
        seedImplicitChainConstructors(options.constructorDemandResolver, nameLookup, memberModel,
                                      demandedGenericMethods);
        callableWorklist = createCallableWorklist(nameLookup, memberModel, demandedGenericMethods);
        callableAnalysisStatistics_.callablesQueued = callableWorklist.size();
    }
    ProjectBodyReplay replay;
    if (reuse && !diagnostics.hasErrors())
    {
        replay.prepare(*reuse, *this);
    }
    writeMethodBodyTrace("WORKLIST-READY", "callables=" + std::to_string(callableWorklist.size()));
    {
        const basic::ScopedSubPhaseTimer wavesTimer(activePhaseTimingSink_, "method-bodies.waves-total");
        if (!analyzeCallableWaves(reuse ? &replay : nullptr, nameLookup, memberModel, namespaceFunctionModel,
                                  inheritanceModel, interfaceModel, genericModel, genericConstraintModel, options,
                                  demandedGenericMethods, callableWorklist, diagnostics))
        {
            return false;
        }
    }

    writeMethodBodyTrace("FIELD-INITIALIZERS-BEGIN");
    {
        const basic::ScopedSubPhaseTimer fieldInitTimer(activePhaseTimingSink_, "method-bodies.field-initializers");
        const auto firstFieldCall = calls_.size();
        const auto firstFieldDelegate = delegateBindings_.size();
        analyzeFieldInitializers(memberModel, diagnostics);
        // EN: Freeze (item 130a): a field initializer can construct a closed generic type too; its
        //     constructor, and whatever that one demands, is analyzed in further waves.
        // ES: Congelamiento (elemento 130a): un inicializador de campo tambien puede construir un tipo
        //     generico cerrado; su constructor, y lo que ese demande, se analiza en olas adicionales.
        std::vector<std::size_t> fieldInitializerDemands;
        // Initializers bind directly on the model, outside the callable wave reducer.
        // Schedule only targets selected by the newly appended bindings.
        const auto demandTarget = [&](const std::optional<std::size_t>& target)
        {
            if (target.has_value() && isDeferredGenericMethod(*target, memberModel, nameLookup) &&
                demandedGenericMethods.insert(*target).second)
            {
                fieldInitializerDemands.push_back(*target);
            }
        };
        for (std::size_t i = firstFieldCall; i < calls_.size(); ++i)
        {
            demandTarget(calls_[i].selectedMemberOrdinal);
        }
        for (std::size_t i = firstFieldDelegate; i < delegateBindings_.size(); ++i)
        {
            demandTarget(delegateBindings_[i].selectedMemberOrdinal);
        }
        collectConstructorDemands(options.constructorDemandResolver, {}, true, nameLookup, memberModel,
                                  demandedGenericMethods, fieldInitializerDemands);
        if (!fieldInitializerDemands.empty() &&
            !analyzeCallableWaves(reuse ? &replay : nullptr, nameLookup, memberModel, namespaceFunctionModel,
                                  inheritanceModel, interfaceModel, genericModel, genericConstraintModel, options,
                                  demandedGenericMethods, fieldInitializerDemands, diagnostics))
        {
            return false;
        }
    }
    writeMethodBodyTrace("FIELD-INITIALIZERS-END");
    {
        const basic::ScopedSubPhaseTimer postChecksTimer(activePhaseTimingSink_, "method-bodies.post-checks");
        validateConstantFieldInitializers(memberModel, diagnostics);
        writeMethodBodyTrace("POST-ANALYSIS-BEGIN");
        verifyOutParameterAssignments(diagnostics);
        verifyIncompleteCValueSignatures(diagnostics);
        verifyRequiredFieldAssignments(diagnostics);
        verifySynchronousAwaits(diagnostics);
        validateRequiredInliningCycles(memberModel, diagnostics);
        finalizeStorageViewCalls(options.constructorDemandResolver, diagnostics);
    }
    writeMethodBodyTrace("ESCAPE-SUMMARIES-BEGIN");
    {
        const basic::ScopedSubPhaseTimer escapeTimer(activePhaseTimingSink_, "method-bodies.escape-summaries");
        finalizeEscapeSummaries(diagnostics);
    }
    {
        const basic::ScopedSubPhaseTimer receiverTimer(activePhaseTimingSink_, "method-bodies.class-receiver-effects");
        std::unordered_map<std::size_t, std::vector<std::size_t>> implicitClassLocals;
        std::unordered_map<std::size_t, std::vector<std::size_t>> localsByCallable;
        for (std::size_t i = 0; i < locals_.size(); ++i)
        {
            const MethodLocalSymbol& local = locals_[i];
            if (local.isScope && local.syntax != nullptr && local.syntax->first() == nullptr &&
                constructionSiteIndex_.latest(local.syntax, local.methodMemberOrdinal).has_value())
            {
                implicitClassLocals[local.methodMemberOrdinal].push_back(i);
            }
        }
        if (!implicitClassLocals.empty())
        {
            for (std::size_t i = 0; i < locals_.size(); ++i)
            {
                if (implicitClassLocals.contains(locals_[i].methodMemberOrdinal))
                {
                    localsByCallable[locals_[i].methodMemberOrdinal].push_back(i);
                }
            }
            if (classReceiverEffectSummaries_.empty())
            {
                classReceiverEffectSummaries_.resize(parameterEscapeSummaries_.size());
            }
            finalizeClassReceiverEffects();
            for (const auto& [callable, ordinals] : implicitClassLocals)
            {
                (void)callable;
                const std::vector<bool> safe =
                    classLocalUsesAreProvenSafe(ordinals, nullptr, true, nullptr, &localsByCallable);
                for (std::size_t i = 0; i < ordinals.size(); ++i)
                {
                    if (!safe[i])
                    {
                        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand,
                                           diagnostics::DiagnosticSeverity::Error, locals_[ordinals[i]].range,
                                           "local class object has an unproven use or receiver effect");
                    }
                }
            }
        }
    }
    if (!diagnostics.hasErrors() &&
        (options.experimentalArrayReferenceReplay || options.checkArrayReferenceDeadReceivers))
    {
        const basic::ScopedSubPhaseTimer arrayRefTimer(activePhaseTimingSink_, "method-bodies.array-ref-replay");
        replayArrayReferenceFlow(!options.experimentalArrayReferenceReplay, options.workerPool, options.workerCount);
        if (options.checkArrayReferenceDeadReceivers)
        {
            diagnoseDeadArrayReferenceReceivers(diagnostics);
        }
    }
    writeMethodBodyTrace("ESCAPE-SUMMARIES-END");
    built_ = true;
    if (reuse)
    {
        replay.finish(*reuse, *this);
    }
    writeMethodBodyTrace("BUILD-END");
    return !diagnostics.hasErrors();
}

} // namespace nativesharp::frontend

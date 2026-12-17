#include "nativesharp/Interop/CppProjectSessions.h"
#include "nativesharp/Interop/CppSessionOptions.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Interop/CppVariadicAbiReconciliation.h"
#include "nativesharp/Interop/CppCRecordAbiReplay.h"
#include "nativesharp/Interop/CppVariadicAbiCodec.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppSysVRecordAbiValidation.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/Interop/CppSemanticEnumType.h"
#include "nativesharp/Frontend/PrecompiledSyntaxModule.h"
#include "../Internal/CppCRecordMetadataCodec.h"
#include "nativesharp/Compilation/Project.h"
#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/CppImportedEnumNumeric.h"

#include <clang/Basic/LangStandard.h>

#include <algorithm>
#include <functional>
#include <unordered_map>
#include <utility>

namespace nativesharp::interop
{

namespace
{
// Replay snapshots stay immutable for the lifetime of these views. Preserve
// the first match used by Clang lookups, including forward declarations.
template <class Items, class Key> auto replayLookup(const Items& items, Key key)
{
    std::unordered_map<std::string_view, typename Items::const_iterator> index;
    index.reserve(items.size());
    for (auto it = items.begin(); it != items.end(); ++it)
    {
        index.try_emplace(key(*it), it);
    }
    return [index = std::move(index), end = items.end()](std::string_view name)
    {
        const auto found = index.find(name);
        return found == index.end() ? end : found->second;
    };
}

// A duplicate catalogue identity invalidates that lookup only.
auto uniqueReplayRecords(const std::vector<CppCRecordSnapshot>& records)
{
    std::unordered_map<std::string_view, const CppCRecordSnapshot*> index;
    index.reserve(records.size());
    for (const auto& record : records)
    {
        const auto [it, inserted] = index.try_emplace(record.identityKey, &record);
        if (!inserted)
        {
            it->second = nullptr;
        }
    }
    return [index = std::move(index)](std::string_view identity) -> const CppCRecordSnapshot*
    {
        const auto found = index.find(identity);
        return found == index.end() ? nullptr : found->second;
    };
}

std::optional<CppProjectSessionFailure>
validateCppLibraryReferences(std::span<const compilation::CppLibraryReference> references,
                             const CppCancellationToken& cancellation)
{
    if (!references.empty() && cancellation.cancelled())
    {
        return CppProjectSessionFailure{0, {"cancel", "C/C++ session opening was cancelled", {}}};
    }
    for (std::size_t index = 0; index < references.size(); ++index)
    {
        const auto& reference = references[index];
        if ((reference.language != CppLanguageMode::C && reference.language != CppLanguageMode::Cpp) ||
            reference.languageStandard.empty())
        {
            return CppProjectSessionFailure{index, {"options", "invalid C/C++ language or empty standard", {}}};
        }
        if (reference.volatileMode != CppVolatileMode::Default &&
            reference.volatileMode != CppVolatileMode::Microsoft && reference.volatileMode != CppVolatileMode::Iso)
        {
            return CppProjectSessionFailure{index, {"options", "invalid C/C++ volatile mode", {}}};
        }
        const auto* standard = clang::LangStandard::getLangStandardForName(reference.languageStandard);
        if (!standard || (reference.language == CppLanguageMode::C && standard->getLanguage() != clang::Language::C) ||
            (reference.language == CppLanguageMode::Cpp && standard->getLanguage() != clang::Language::CXX))
        {
            return CppProjectSessionFailure{
                index, {"options", "C/C++ standard is unknown or does not match the language", {}}};
        }
        if (reference.headerPath.empty())
        {
            return CppProjectSessionFailure{index, {"input", "input file path is empty", {}}};
        }
        for (const auto& include : reference.includePaths)
        {
            if (include.path.empty() ||
                (include.kind != CppIncludeKind::User && include.kind != CppIncludeKind::System))
            {
                return CppProjectSessionFailure{index, {"options", "invalid C/C++ include path", {}}};
            }
        }
        for (const auto& macro : reference.macros)
        {
            if (macro.text.empty() ||
                (macro.action != CppMacroAction::Define && macro.action != CppMacroAction::Undefine))
            {
                return CppProjectSessionFailure{index, {"options", "invalid C/C++ macro option", {}}};
            }
        }
    }
    return std::nullopt;
}

CppSessionOptions buildCppSessionOptions(const compilation::CppLibraryReference& reference,
                                         const CppProjectSessionEnvironment& environment)
{
    return buildCppLibraryReferenceOptions(reference, environment);
}
} // namespace

CppSessionOptions buildCppLibraryReferenceOptions(const compilation::CppLibraryReference& reference,
                                                  const CppProjectSessionEnvironment& environment)
{
    CppSessionOptions options;
    options.language = reference.language;
    options.languageStandard = reference.languageStandard;
    options.volatileMode = reference.volatileMode;
    options.rtti = reference.rtti;
    options.exceptions = reference.exceptions;
    options.targetTriple = environment.targetTriple;
    options.targetCpu = environment.targetCpu;
    options.driverReferencePath = environment.driverReferencePath;
    options.resourceDirectory = environment.resourceDirectory;
    options.workingDirectory = environment.workingDirectory;
    options.includePaths = reference.includePaths;
    for (const auto& path : environment.systemIncludePaths)
    {
        options.includePaths.push_back({path, CppIncludeKind::System});
    }
    options.macros = reference.macros;
    options.capturePreprocessingFingerprint = environment.capturePreprocessingFingerprint;
    options.input = cppLibraryReferenceInput(reference); // H1
    return options;
}

namespace
{
std::vector<CppSessionOpenResult> openUniqueSessions(std::vector<CppSessionOptions>& uniqueOptions,
                                                     CppInteropSessionFactory& factory,
                                                     CppCancellationToken cancellation,
                                                     driver::CompilationWorkerPool* workerPool)
{
    std::vector<CppSessionOpenResult> results(uniqueOptions.size());
    if (uniqueOptions.empty())
    {
        return results;
    }
    if (workerPool != nullptr && workerPool->workerCount() > 1U && uniqueOptions.size() > 1U)
    {
        for (std::size_t u = 0; u < uniqueOptions.size(); ++u)
        {
            workerPool->submit(
                [&, u](std::size_t)
                {
                    results[u] = factory.open(std::move(uniqueOptions[u]), cancellation);
                });
        }
        workerPool->wait();
    }
    else
    {
        for (std::size_t u = 0; u < uniqueOptions.size(); ++u)
        {
            results[u] = factory.open(std::move(uniqueOptions[u]), cancellation);
            if (std::holds_alternative<CppSessionOpenFailure>(results[u]))
            {
                break;
            }
        }
    }
    return results;
}
} // namespace

CppProjectSessionsResult openCppProjectSessions(std::span<const compilation::CppLibraryReference> references,
                                                const CppProjectSessionEnvironment& environment,
                                                CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                                driver::CompilationWorkerPool* workerPool)
{
    if (auto failure = validateCppLibraryReferences(references, cancellation))
    {
        return std::move(*failure);
    }
    std::vector<CppSessionOptions> uniqueOptions;
    std::unordered_map<std::string, std::size_t> identityToUnique;
    std::vector<std::size_t> refToUnique;
    refToUnique.reserve(references.size());
    for (const auto& reference : references)
    {
        auto options = buildCppSessionOptions(reference, environment);
        const std::string identity = cppSessionConfigurationIdentity(options);
        const auto [it, inserted] = identityToUnique.emplace(identity, uniqueOptions.size());
        if (inserted)
        {
            uniqueOptions.push_back(std::move(options));
        }
        refToUnique.push_back(it->second);
    }
    auto opened = openUniqueSessions(uniqueOptions, factory, cancellation, workerPool);
    std::vector<std::shared_ptr<CppInteropSession>> sharedSessions(uniqueOptions.size());
    CppProjectSessions result;
    result.sessions.reserve(references.size());
    for (std::size_t index = 0; index < references.size(); ++index)
    {
        const std::size_t u = refToUnique[index];
        if (!sharedSessions[u])
        {
            if (auto* failure = std::get_if<CppSessionOpenFailure>(&opened[u]))
            {
                return CppProjectSessionFailure{index, *failure};
            }
            auto session = std::move(std::get<std::unique_ptr<CppInteropSession>>(opened[u]));
            if (!session || session->state() != CppSessionState::Ready)
            {
                return CppProjectSessionFailure{index, {"factory", "factory returned a session that is not ready", {}}};
            }
            sharedSessions[u] = std::shared_ptr<CppInteropSession>(std::move(session));
        }
        result.sessions.push_back(sharedSessions[u]);
    }
    return result;
}

CppProjectSessionsResult openCppProjectSessions(const compilation::Project& project,
                                                const CppProjectSessionEnvironment& environment,
                                                CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                                driver::CompilationWorkerPool* workerPool)
{
    auto result =
        openCppProjectSessions(project.cppLibraryReferences(), environment, factory, cancellation, workerPool);
    if (auto* sessions = std::get_if<CppProjectSessions>(&result))
    {
        sessions->projectFile = project.projectFile();
    }
    return result;
}

CppGraphSessionsResult openCppGraphSessions(const compilation::ProjectGraph& graph,
                                            const CppProjectSessionEnvironment& environment,
                                            CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                            driver::CompilationWorkerPool* workerPool)
{
    struct ProjectPlan
    {
        std::filesystem::path projectFile;
        std::vector<std::size_t> refToUnique;
    };

    std::vector<ProjectPlan> plans;
    std::vector<CppSessionOptions> uniqueOptions;
    std::unordered_map<std::string, std::size_t> identityToUnique;
    for (const auto& project : graph.projects())
    {
        const auto references = project.cppLibraryReferences();
        if (references.empty())
        {
            continue;
        }
        if (auto failure = validateCppLibraryReferences(references, cancellation))
        {
            return CppGraphSessionFailure{project.projectFile(), std::move(*failure)};
        }
        ProjectPlan plan;
        plan.projectFile = project.projectFile();
        plan.refToUnique.reserve(references.size());
        for (const auto& reference : references)
        {
            auto options = buildCppSessionOptions(reference, environment);
            const std::string identity = cppSessionConfigurationIdentity(options);
            const auto [it, inserted] = identityToUnique.emplace(identity, uniqueOptions.size());
            if (inserted)
            {
                uniqueOptions.push_back(std::move(options));
            }
            plan.refToUnique.push_back(it->second);
        }
        plans.push_back(std::move(plan));
    }
    auto opened = openUniqueSessions(uniqueOptions, factory, cancellation, workerPool);
    std::vector<std::shared_ptr<CppInteropSession>> sharedSessions(uniqueOptions.size());
    CppGraphSessions result;
    result.projects.reserve(plans.size());
    for (auto& plan : plans)
    {
        CppProjectSessions group;
        group.projectFile = std::move(plan.projectFile);
        group.sessions.reserve(plan.refToUnique.size());
        for (std::size_t index = 0; index < plan.refToUnique.size(); ++index)
        {
            const std::size_t u = plan.refToUnique[index];
            if (!sharedSessions[u])
            {
                if (auto* failure = std::get_if<CppSessionOpenFailure>(&opened[u]))
                {
                    return CppGraphSessionFailure{group.projectFile, CppProjectSessionFailure{index, *failure}};
                }
                auto session = std::move(std::get<std::unique_ptr<CppInteropSession>>(opened[u]));
                if (!session || session->state() != CppSessionState::Ready)
                {
                    return CppGraphSessionFailure{
                        group.projectFile, CppProjectSessionFailure{
                                               index, {"factory", "factory returned a session that is not ready", {}}}};
                }
                sharedSessions[u] = std::shared_ptr<CppInteropSession>(std::move(session));
            }
            group.sessions.push_back(sharedSessions[u]);
        }
        result.projects.push_back(std::move(group));
    }
    return result;
}

namespace
{
std::optional<CppType> simpleVariadicType(std::string_view key, unsigned depth = 0)
{
    if (depth > 16)
    {
        return std::nullopt;
    }
    if (key.ends_with('*'))
    {
        auto element = simpleVariadicType(key.substr(0, key.size() - 1), depth + 1);
        if (!element)
        {
            return std::nullopt;
        }
        CppType pointer;
        pointer.kind = CppTypeKind::Pointer;
        pointer.canonicalSpelling = element->canonicalSpelling + " *";
        pointer.sizeBits = pointer.alignmentBits = 64;
        pointer.element = std::make_shared<const CppType>(std::move(*element));
        return pointer;
    }
    CppType type;
    if (key == "builtin:void")
    {
        type.kind = CppTypeKind::Void;
        type.canonicalSpelling = "void";
    }
    else if (key == "builtin:sbyte")
    {
        type.kind = CppTypeKind::SignedInteger;
        type.canonicalSpelling = "signed char";
        type.sizeBits = type.alignmentBits = 8;
    }
    else if (key == "builtin:byte")
    {
        type.kind = CppTypeKind::UnsignedInteger;
        type.canonicalSpelling = "unsigned char";
        type.sizeBits = type.alignmentBits = 8;
    }
    else if (key == "builtin:short")
    {
        type.kind = CppTypeKind::SignedInteger;
        type.canonicalSpelling = "short";
        type.sizeBits = type.alignmentBits = 16;
    }
    else if (key == "builtin:ushort")
    {
        type.kind = CppTypeKind::UnsignedInteger;
        type.canonicalSpelling = "unsigned short";
        type.sizeBits = type.alignmentBits = 16;
    }
    else if (key == "builtin:int")
    {
        type.kind = CppTypeKind::SignedInteger;
        type.canonicalSpelling = "int";
        type.sizeBits = type.alignmentBits = 32;
    }
    else if (key == "builtin:uint")
    {
        type.kind = CppTypeKind::UnsignedInteger;
        type.canonicalSpelling = "unsigned int";
        type.sizeBits = type.alignmentBits = 32;
    }
    else if (key == "builtin:long")
    {
        type.kind = CppTypeKind::SignedInteger;
        type.canonicalSpelling = "long long";
        type.sizeBits = type.alignmentBits = 64;
    }
    else if (key == "builtin:ulong")
    {
        type.kind = CppTypeKind::UnsignedInteger;
        type.canonicalSpelling = "unsigned long long";
        type.sizeBits = type.alignmentBits = 64;
    }
    else if (key == "builtin:float")
    {
        type.kind = CppTypeKind::Floating;
        type.canonicalSpelling = "float";
        type.sizeBits = type.alignmentBits = 32;
    }
    else if (key == "builtin:double")
    {
        type.kind = CppTypeKind::Floating;
        type.canonicalSpelling = "double";
        type.sizeBits = type.alignmentBits = 64;
    }
    else
    {
        return std::nullopt;
    }
    if (depth == 0 &&
        (type.kind == CppTypeKind::Void || type.canonicalSpelling == "float" || (type.sizeBits && *type.sizeBits < 32)))
    {
        return std::nullopt;
    }
    return type;
}

bool scopedEnumRepresentationMatches(const CppEnumDeclaration& value,
                                     const frontend::CppImportedTypeDeclaration& imported)
{
    if (!value.isCxx || !value.complete || !value.scoped || !value.underlyingType || !value.sizeBits ||
        !value.alignmentBits || *value.sizeBits == 0 || *value.alignmentBits == 0 || *value.sizeBits % 8 ||
        *value.alignmentBits % 8 || !imported.objectLayout || !imported.enumBase ||
        value.clangUsr != imported.clangUsr || *value.sizeBits / 8 != imported.objectLayout->sizeBytes ||
        *value.alignmentBits / 8 != imported.objectLayout->alignmentBytes)
    {
        return false;
    }
    const auto base = frontend::cppAliasBuiltinType(*value.underlyingType);
    return base && base->pointerDepth == 0 && base->token == imported.enumBase->token &&
           (value.underlyingType->kind == CppTypeKind::SignedInteger ||
            value.underlyingType->kind == CppTypeKind::UnsignedInteger);
}

bool equivalentScopedEnums(const CppEnumDeclaration& left, const CppEnumDeclaration& right)
{
    if (left.clangUsr != right.clangUsr || left.name != right.name || left.qualifiedName != right.qualifiedName ||
        left.isCxx != right.isCxx || left.complete != right.complete || left.scoped != right.scoped ||
        left.sizeBits != right.sizeBits || left.alignmentBits != right.alignmentBits || !left.underlyingType ||
        !right.underlyingType || left.underlyingType->kind != right.underlyingType->kind ||
        left.underlyingType->canonicalSpelling != right.underlyingType->canonicalSpelling ||
        left.enumerators.size() != right.enumerators.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < left.enumerators.size(); ++i)
    {
        const auto& a = left.enumerators[i];
        const auto& b = right.enumerators[i];
        if (a.name != b.name || a.decimalValue != b.decimalValue || a.valueBits != b.valueBits ||
            a.valueIsUnsigned != b.valueIsUnsigned || a.clangUsr != b.clangUsr ||
            a.valueType.kind != b.valueType.kind || a.valueType.canonicalSpelling != b.valueType.canonicalSpelling ||
            a.valueType.sizeBits != b.valueType.sizeBits || a.valueType.alignmentBits != b.valueType.alignmentBits)
        {
            return false;
        }
    }
    return true;
}

// allowEnum: T09-003, a non-variadic C pointer also matches named enums with the same Clang identity and base.
bool sameVariadicType(const CppType& left, const CppType& right, unsigned depth = 0, bool allowEnum = false)
{
    if (depth > 16 || left.kind != right.kind || left.canonicalSpelling != right.canonicalSpelling ||
        left.sizeBits != right.sizeBits || left.alignmentBits != right.alignmentBits || left.isConst != right.isConst ||
        left.isVolatile != right.isVolatile || left.isRestrict != right.isRestrict)
    {
        return false;
    }
    if (left.kind == CppTypeKind::Pointer)
    {
        return left.element && right.element && sameVariadicType(*left.element, *right.element, depth + 1, allowEnum);
    }
    if (left.kind == CppTypeKind::Enumeration)
    {
        return allowEnum && left.enumIdentity && right.enumIdentity && left.enumIdentity->clangUsr &&
               !left.enumIdentity->clangUsr->empty() && left.enumIdentity->clangUsr == right.enumIdentity->clangUsr &&
               !left.enumIdentity->name.empty() && left.enumIdentity->name == right.enumIdentity->name &&
               left.enumIdentity->qualifiedName == right.enumIdentity->qualifiedName &&
               !left.enumIdentity->anonymousContext && !right.enumIdentity->anonymousContext && left.enumUnderlying &&
               right.enumUnderlying &&
               (left.enumUnderlying->kind == CppTypeKind::SignedInteger ||
                left.enumUnderlying->kind == CppTypeKind::UnsignedInteger) &&
               sameVariadicType(*left.enumUnderlying, *right.enumUnderlying, depth + 1);
    }
    if (left.kind == CppTypeKind::Record)
    {
        return depth > 0 && left.recordIdentity && right.recordIdentity && left.recordIdentity->clangUsr &&
               !left.recordIdentity->clangUsr->empty() &&
               left.recordIdentity->clangUsr == right.recordIdentity->clangUsr &&
               left.recordIdentity->name == right.recordIdentity->name &&
               left.recordIdentity->namespaceSegments == right.recordIdentity->namespaceSegments &&
               left.recordIdentity->containingRecords == right.recordIdentity->containingRecords &&
               left.recordIdentity->anonymousContext == right.recordIdentity->anonymousContext &&
               left.recordIdentity->specializationContext == right.recordIdentity->specializationContext;
    }
    return left.kind == CppTypeKind::Void || left.kind == CppTypeKind::Boolean ||
           left.kind == CppTypeKind::SignedInteger || left.kind == CppTypeKind::UnsignedInteger ||
           left.kind == CppTypeKind::Floating;
}

bool variadicRecordOriginMatches(const CppInteropSession& target, const CppInteropSession* origin, const CppType& type,
                                 unsigned depth, bool allowCpp = false)
{
    if (depth > 16)
    {
        return false;
    }
    if (type.kind == CppTypeKind::Pointer)
    {
        return type.element && variadicRecordOriginMatches(target, origin, *type.element, depth + 1, allowCpp);
    }
    if (type.kind != CppTypeKind::Record)
    {
        return true;
    }
    if (!origin || origin->state() != CppSessionState::Ready || !type.recordIdentity ||
        !type.recordIdentity->clangUsr || !type.sizeBits || !type.alignmentBits || type.recordIdentity->name.empty() ||
        type.recordIdentity->anonymousContext || type.recordIdentity->specializationContext ||
        (!allowCpp && !type.recordIdentity->namespaceSegments.empty()) ||
        !type.recordIdentity->containingRecords.empty())
    {
        return false;
    }
    std::string qualifiedName;
    for (const auto& segment : type.recordIdentity->namespaceSegments)
    {
        if (segment.empty())
        {
            return false;
        }
        qualifiedName += segment + "::";
    }
    qualifiedName += type.recordIdentity->name;
    auto records = origin->recordsSnapshotShared();
    if (!records)
    {
        return false;
    }
    unsigned matches = 0;
    for (const auto& record : *records)
    {
        if (record.complete && record.clangUsr == type.recordIdentity->clangUsr &&
            record.qualifiedName == qualifiedName &&
            record.namespaceSegments == type.recordIdentity->namespaceSegments && record.sizeBits == type.sizeBits &&
            record.alignmentBits == type.alignmentBits &&
            (!record.isCxx ||
             (allowCpp && target.optionsSnapshot().language == CppLanguageMode::Cpp &&
              record.kind == CppRecordKind::Struct && record.valueTraits && record.valueTraits->triviallyCopyable &&
              record.valueTraits->standardLayout && record.valueTraits->trivialDestructor &&
              !record.valueTraits->hasNonLiteralOrVolatileFieldsOrBases)))
        {
            ++matches;
        }
    }
    if (matches != 1)
    {
        return false;
    }
    if (origin == &target)
    {
        return true;
    }
    // AB0 T194: the index of either side first, the comparison that materializes Clang last.
    const auto equivalent = structurallyEquivalentRecordIndexFirst(target, *origin, qualifiedName);
    return equivalent && *equivalent;
}
} // namespace

std::optional<abi_plan::Plan> reconcileCppFunctionPointerAbiPlan(const CppInteropSession& aliasSession,
                                                                 std::string_view name, const CppType& expectedPointer,
                                                                 const CppVariadicArgumentOrigin& result,
                                                                 std::span<const CppVariadicArgumentOrigin> parameters)
{
    if (aliasSession.state() != CppSessionState::Ready || name.empty() ||
        expectedPointer.kind != CppTypeKind::Pointer || expectedPointer.canonicalSpelling.empty() ||
        expectedPointer.isConst || expectedPointer.isVolatile || expectedPointer.isRestrict ||
        !expectedPointer.element || expectedPointer.element->kind != CppTypeKind::Function ||
        !expectedPointer.element->function)
    {
        return std::nullopt;
    }
    const auto aliases = aliasSession.typeAliasesSnapshotShared();
    if (!aliases)
    {
        return std::nullopt;
    }
    const CppType* observed = nullptr;
    for (const auto& alias : *aliases)
    {
        if (alias.name == name && alias.qualifiedName == name &&
            alias.underlyingType.canonicalSpelling == expectedPointer.canonicalSpelling)
        {
            if (observed)
            {
                return std::nullopt;
            }
            observed = &alias.underlyingType;
        }
    }
    if (!observed || observed->kind != CppTypeKind::Pointer || !observed->element ||
        observed->element->kind != CppTypeKind::Function || !observed->element->function ||
        observed->sizeBits != expectedPointer.sizeBits || observed->alignmentBits != expectedPointer.alignmentBits ||
        observed->isConst != expectedPointer.isConst || observed->isVolatile != expectedPointer.isVolatile ||
        observed->isRestrict != expectedPointer.isRestrict ||
        observed->element->canonicalSpelling != expectedPointer.element->canonicalSpelling ||
        observed->element->isConst != expectedPointer.element->isConst ||
        observed->element->isVolatile != expectedPointer.element->isVolatile ||
        observed->element->isRestrict != expectedPointer.element->isRestrict)
    {
        return std::nullopt;
    }
    const auto& signature = *observed->element->function;
    const auto& expectedSignature = *expectedPointer.element->function;
    const bool regCall = signature.callingConvention == "regcall";
    const bool preserveNone = signature.callingConvention == "preserve_none";
    if ((signature.callingConvention != "sysv_abi" && !regCall && !preserveNone) || !signature.hasPrototype ||
        signature.variadic || expectedSignature.callingConvention != signature.callingConvention ||
        expectedSignature.hasPrototype != signature.hasPrototype || expectedSignature.variadic != signature.variadic ||
        signature.parameterTypes.size() != parameters.size() ||
        expectedSignature.parameterTypes.size() != parameters.size() ||
        !sameVariadicType(signature.returnType, expectedSignature.returnType, 1, true) ||
        !sameVariadicType(signature.returnType, result.type, 1, true) ||
        !variadicRecordOriginMatches(aliasSession, result.origin, result.type, 0))
    {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (!sameVariadicType(signature.parameterTypes[index], expectedSignature.parameterTypes[index], 1, true) ||
            !sameVariadicType(signature.parameterTypes[index], parameters[index].type, 1, true) ||
            !variadicRecordOriginMatches(aliasSession, parameters[index].origin, parameters[index].type, 0))
        {
            return std::nullopt;
        }
    }
    auto plan = aliasSession.cFunctionPointerAbiPlan(name, expectedPointer.canonicalSpelling);
    const std::string_view expectedSymbol = regCall ? "__regcall3____nsc_pointer_abi_probe" : "__nsc_pointer_abi_probe";
    const unsigned expectedConvention = regCall ? 92U : preserveNone ? 21U : 78U;
    if (!plan || plan->symbol != expectedSymbol || plan->callingConvention != expectedConvention || plan->variadic ||
        !plan->targetTriple.starts_with("x86_64-pc-windows-msvc") || !plan->dataLayout.starts_with("e-") ||
        plan->logicalParameters.size() != parameters.size())
    {
        return std::nullopt;
    }
    // A C preserve_none pointer is admitted only through the shared preserve_none validators.
    if (preserveNone && !abi_plan::isPreserveNoneCppScalarPlan(*plan, signature, expectedSymbol) &&
        !abi_plan::isPreserveNoneCppRecordPointerRoundTrip(*plan, signature) &&
        !abi_plan::isPreserveNoneCppScalarWithRecord(*plan, signature, expectedSymbol))
    {
        return std::nullopt;
    }
    return plan;
}

std::shared_ptr<const abi_plan::Plan> planCppFunctionPointerForAlias(const compilation::ProjectGraph& graph,
                                                                     std::span<const CppProjectSessions> projects,
                                                                     const frontend::ProjectNameLookup& lookup,
                                                                     const frontend::CppImportedTypeAlias& alias,
                                                                     std::string_view resolvedTypeKey)
{
    if (!alias.fromPrecompiledCatalog && alias.projectOrdinal < graph.projects().size() &&
        alias.projectFile == graph.projects()[alias.projectOrdinal].projectFile() &&
        alias.targetTriple == "x86_64-pc-windows-msvc" && alias.declaration.clangUsr &&
        !alias.declaration.clangUsr->empty())
    {
        const CppInteropSession* cppSession = nullptr;
        for (const auto& group : projects)
        {
            if (group.projectFile != alias.projectFile)
            {
                continue;
            }
            if (cppSession || alias.referenceIndex >= group.sessions.size() || !group.sessions[alias.referenceIndex])
            {
                return {};
            }
            cppSession = group.sessions[alias.referenceIndex].get();
        }
        if (cppSession && cppSession->state() == CppSessionState::Ready &&
            cppSession->optionsSnapshot().language == CppLanguageMode::Cpp &&
            cppSession->optionsSnapshot().targetTriple == alias.targetTriple)
        {
            const auto mapped =
                projectCppStoredFunctionPointer(alias.declaration.underlyingType, alias.projectOrdinal,
                                                graph.projects()[alias.projectOrdinal].moduleName(), &lookup, true);
            if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
            {
                return {};
            }
            const auto& pointer = alias.declaration.underlyingType;
            if (pointer.kind != CppTypeKind::Pointer || !pointer.element || !pointer.element->function)
            {
                return {};
            }
            const auto& signature = *pointer.element->function;
            if (signature.callingConvention == "preserve_none")
            {
                const auto& result = signature.returnType;
                {
                    const auto records = cppSession->recordsSnapshotShared();
                    const auto pointerRecordMatches = [&](const CppType& type)
                    {
                        const auto* pointed =
                            type.kind == CppTypeKind::Record ? &type : abi_plan::sysVCppPointedRecord(type);
                        if (!pointed)
                        {
                            return true;
                        }
                        const auto id =
                            projectCppRecordTypeIdentity(*pointed, graph.projects()[alias.projectOrdinal].moduleName());
                        const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                        return ordinal && lookup.cppTrivialValueEligible(*ordinal) && imported &&
                               !imported->fromPrecompiledCatalog && imported->projectOrdinal == alias.projectOrdinal &&
                               imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                               !imported->isIncomplete && imported->deferredImportError.empty() &&
                               imported->objectLayout && pointed->recordIdentity && pointed->sizeBits &&
                               pointed->alignmentBits && *pointed->sizeBits % 8 == 0 &&
                               *pointed->alignmentBits % 8 == 0 &&
                               imported->objectLayout->sizeBytes == *pointed->sizeBits / 8 &&
                               imported->objectLayout->alignmentBytes == *pointed->alignmentBits / 8 &&
                               imported->clangUsr == pointed->recordIdentity->clangUsr && records &&
                               std::count_if(records->begin(), records->end(),
                                             [&](const auto& record)
                                             {
                                                 return record.complete && record.isCxx &&
                                                        record.clangUsr == imported->clangUsr &&
                                                        record.sizeBits == pointed->sizeBits &&
                                                        record.alignmentBits == pointed->alignmentBits;
                                             }) == 1;
                    };
                    if (!pointerRecordMatches(result) ||
                        !std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(),
                                     pointerRecordMatches))
                    {
                        return {};
                    }
                    auto plan = cppSession->cppFunctionPointerAbiPlan(
                        alias.declaration.qualifiedName, *alias.declaration.clangUsr, pointer.canonicalSpelling);
                    if (plan &&
                        (abi_plan::isPreserveNoneCppScalarPlan(*plan, signature, "__nsc_pointer_abi_probe") ||
                         abi_plan::isPreserveNoneCppScalarWithRecord(*plan, signature, "__nsc_pointer_abi_probe")))
                    {
                        return std::make_shared<const abi_plan::Plan>(std::move(*plan));
                    }
                    if (result.kind != CppTypeKind::Record)
                    {
                        return {};
                    }
                }
                const auto id =
                    projectCppRecordTypeIdentity(result, graph.projects()[alias.projectOrdinal].moduleName());
                const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                const auto records = cppSession->recordsSnapshotShared();
                if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !imported ||
                    imported->fromPrecompiledCatalog || imported->projectOrdinal != alias.projectOrdinal ||
                    imported->origin != frontend::CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
                    !imported->deferredImportError.empty() || !imported->objectLayout || !result.recordIdentity ||
                    !result.sizeBits || *result.sizeBits % 8 || !result.alignmentBits || *result.alignmentBits % 8 ||
                    imported->objectLayout->sizeBytes != *result.sizeBits / 8 ||
                    imported->objectLayout->alignmentBytes != *result.alignmentBits / 8 ||
                    imported->clangUsr != result.recordIdentity->clangUsr || !records ||
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                             record.sizeBits == result.sizeBits &&
                                             record.alignmentBits == result.alignmentBits;
                                  }) != 1)
                {
                    return {};
                }
                auto plan = cppSession->cppFunctionPointerAbiPlan(
                    alias.declaration.qualifiedName, *alias.declaration.clangUsr, pointer.canonicalSpelling);
                if (!plan || !abi_plan::isPreserveNoneCppRecordPointerRoundTrip(*plan, signature))
                {
                    return {};
                }
                return std::make_shared<const abi_plan::Plan>(std::move(*plan));
            }
            if (signature.callingConvention == "sysv_abi")
            {
                const auto& result = signature.returnType;
                const auto records = cppSession->recordsSnapshotShared();
                if (!records)
                {
                    return {};
                }
                const auto pointerRecordMatches = [&](const CppType& type)
                {
                    const auto* pointed = abi_plan::sysVCppPointedRecord(type);
                    if (!pointed)
                    {
                        return true;
                    }
                    const auto& record = *pointed;
                    const auto id =
                        projectCppRecordTypeIdentity(record, graph.projects()[alias.projectOrdinal].moduleName());
                    const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                    const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                    return ordinal && lookup.cppTrivialValueEligible(*ordinal) && imported &&
                           !imported->fromPrecompiledCatalog && imported->projectOrdinal == alias.projectOrdinal &&
                           imported->origin == frontend::CppImportedTypeOrigin::CppRecord && !imported->isIncomplete &&
                           imported->deferredImportError.empty() && imported->objectLayout && record.recordIdentity &&
                           record.sizeBits && record.alignmentBits && *record.sizeBits % 8 == 0 &&
                           *record.alignmentBits % 8 == 0 &&
                           imported->objectLayout->sizeBytes == *record.sizeBits / 8 &&
                           imported->objectLayout->alignmentBytes == *record.alignmentBits / 8 &&
                           imported->clangUsr == record.recordIdentity->clangUsr &&
                           std::count_if(records->begin(), records->end(),
                                         [&](const auto& observed)
                                         {
                                             return observed.complete && observed.isCxx &&
                                                    observed.clangUsr == imported->clangUsr &&
                                                    observed.sizeBits == record.sizeBits &&
                                                    observed.alignmentBits == record.alignmentBits;
                                         }) == 1;
                };
                if (!pointerRecordMatches(result) || !std::all_of(signature.parameterTypes.begin(),
                                                                  signature.parameterTypes.end(), pointerRecordMatches))
                {
                    return {};
                }
                if (result.kind != CppTypeKind::Record)
                {
                    auto plan = cppSession->cppFunctionPointerAbiPlan(
                        alias.declaration.qualifiedName, *alias.declaration.clangUsr, pointer.canonicalSpelling);
                    if (!records || !plan || !abi_plan::isSysVCppRecordPointerScalarReturn(*plan, signature))
                    {
                        return {};
                    }
                    for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
                    {
                        const auto& parameter = signature.parameterTypes[i];
                        if (parameter.kind != CppTypeKind::Record)
                        {
                            continue;
                        }
                        const auto id = projectCppRecordTypeIdentity(
                            parameter, graph.projects()[alias.projectOrdinal].moduleName());
                        const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                        if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !imported ||
                            imported->fromPrecompiledCatalog || imported->projectOrdinal != alias.projectOrdinal ||
                            imported->origin != frontend::CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
                            !imported->deferredImportError.empty() || !imported->objectLayout || !parameter.sizeBits ||
                            !parameter.alignmentBits || !parameter.recordIdentity ||
                            imported->objectLayout->sizeBytes != *parameter.sizeBits / 8 ||
                            imported->objectLayout->alignmentBytes != *parameter.alignmentBits / 8 ||
                            imported->clangUsr != parameter.recordIdentity->clangUsr ||
                            std::count_if(
                                records->begin(), records->end(),
                                [&](const auto& record)
                                {
                                    const auto& logical = plan->logicalParameters[i];
                                    const bool floatingDirect = abi_plan::isSysVCppDirectFloatingRecordArgument(
                                        *plan, i, *parameter.sizeBits, *parameter.alignmentBits);
                                    const bool fieldsMatch =
                                        logical.passing == abi_plan::Passing::Indirect
                                            ? abi_plan::sysVFloatingRecordFieldsMatch(
                                                  record.fields,
                                                  *plan->physicalParameters[logical.firstPhysical].pointee)
                                            : !floatingDirect ||
                                                  abi_plan::sysVDirectFloatingFieldsMatch(
                                                      record.fields,
                                                      logical.physicalCount == 2
                                                          ? *logical.coercion
                                                          : plan->physicalParameters[logical.firstPhysical].type);
                                    return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                           record.sizeBits == parameter.sizeBits &&
                                           record.alignmentBits == parameter.alignmentBits && fieldsMatch;
                                }) != 1)
                        {
                            return {};
                        }
                    }
                    return std::make_shared<const abi_plan::Plan>(std::move(*plan));
                }
                if (!signature.hasPrototype || signature.variadic || result.kind != CppTypeKind::Record ||
                    !result.recordIdentity || !result.recordIdentity->clangUsr ||
                    result.recordIdentity->clangUsr->empty() || !result.sizeBits || !result.alignmentBits ||
                    !((*result.alignmentBits == 32 &&
                       (*result.sizeBits == 64 || *result.sizeBits == 96 || *result.sizeBits == 128 ||
                        (*result.sizeBits >= 160 && *result.sizeBits % 32 == 0))) ||
                      (*result.alignmentBits == 64 && *result.sizeBits >= 128 && *result.sizeBits % 64 == 0)))
                {
                    return {};
                }
                const auto identity =
                    projectCppRecordTypeIdentity(result, graph.projects()[alias.projectOrdinal].moduleName());
                const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
                const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !imported ||
                    imported->fromPrecompiledCatalog || imported->projectOrdinal != alias.projectOrdinal ||
                    imported->origin != frontend::CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
                    !imported->deferredImportError.empty() || !imported->objectLayout ||
                    imported->objectLayout->sizeBytes != *result.sizeBits / 8 ||
                    imported->objectLayout->alignmentBytes != *result.alignmentBits / 8 ||
                    imported->clangUsr != result.recordIdentity->clangUsr || !records ||
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                             record.sizeBits == result.sizeBits &&
                                             record.alignmentBits == result.alignmentBits;
                                  }) != 1)
                {
                    return {};
                }
                auto plan = cppSession->cppFunctionPointerAbiPlan(
                    alias.declaration.qualifiedName, *alias.declaration.clangUsr, pointer.canonicalSpelling);
                if (!plan || !abi_plan::isSysVCppRecordPointerRoundTrip(*plan, signature))
                {
                    return {};
                }
                if (plan->logicalReturn.passing == abi_plan::Passing::Indirect &&
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                             abi_plan::sysVFloatingRecordFieldsMatch(
                                                 record.fields, *plan->physicalParameters[0].pointee);
                                  }) != 1)
                {
                    return {};
                }
                if (abi_plan::isSysVCppFloatingPairRoundTrip(*plan, *result.sizeBits, *result.alignmentBits) &&
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                             record.sizeBits == result.sizeBits &&
                                             record.alignmentBits == result.alignmentBits &&
                                             abi_plan::sysVDirectFloatingFieldsMatch(record.fields,
                                                                                     plan->physicalReturn);
                                  }) != 1)
                {
                    return {};
                }
                for (std::size_t parameterIndex = 0; parameterIndex < signature.parameterTypes.size(); ++parameterIndex)
                {
                    const auto& parameter = signature.parameterTypes[parameterIndex];
                    if (parameter.kind != CppTypeKind::Record)
                    {
                        continue;
                    }
                    const auto parameterIdentity =
                        projectCppRecordTypeIdentity(parameter, graph.projects()[alias.projectOrdinal].moduleName());
                    const auto parameterOrdinal =
                        parameterIdentity ? lookup.typeOrdinalForIdentity(parameterIdentity->key()) : std::nullopt;
                    const auto* parameterImported =
                        parameterOrdinal ? lookup.cppImportedType(*parameterOrdinal) : nullptr;
                    if (!parameterOrdinal || !lookup.cppTrivialValueEligible(*parameterOrdinal) || !parameterImported ||
                        parameterImported->fromPrecompiledCatalog ||
                        parameterImported->projectOrdinal != alias.projectOrdinal ||
                        parameterImported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                        parameterImported->isIncomplete || !parameterImported->deferredImportError.empty() ||
                        !parameterImported->objectLayout || !parameter.sizeBits || !parameter.alignmentBits ||
                        !parameter.recordIdentity ||
                        parameterImported->objectLayout->sizeBytes != *parameter.sizeBits / 8 ||
                        parameterImported->objectLayout->alignmentBytes != *parameter.alignmentBits / 8 ||
                        parameterImported->clangUsr != parameter.recordIdentity->clangUsr ||
                        std::count_if(
                            records->begin(), records->end(),
                            [&](const auto& record)
                            {
                                const auto& logical = plan->logicalParameters[parameterIndex];
                                std::uint64_t naturalSize = 0, naturalAlignment = 0;
                                const bool enumIdentitiesMatch = std::all_of(
                                    record.fields.begin(), record.fields.end(),
                                    [&](const auto& field)
                                    {
                                        if (field.type.kind != CppTypeKind::Enumeration)
                                        {
                                            return true;
                                        }
                                        const auto& identity = field.type.enumIdentity;
                                        if (!identity || !identity->clangUsr || identity->clangUsr->empty())
                                        {
                                            return false;
                                        }
                                        const auto enumIdentity = projectCppEnumTypeIdentity(
                                            field.type, graph.projects()[alias.projectOrdinal].moduleName());
                                        const auto ordinal = enumIdentity
                                                                 ? lookup.typeOrdinalForIdentity(enumIdentity->key())
                                                                 : std::nullopt;
                                        const auto* importedEnum = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                                        return importedEnum &&
                                               importedEnum->origin == frontend::CppImportedTypeOrigin::CppEnum &&
                                               importedEnum->projectOrdinal == alias.projectOrdinal &&
                                               !importedEnum->fromPrecompiledCatalog &&
                                               importedEnum->clangUsr == identity->clangUsr &&
                                               importedEnum->objectLayout &&
                                               importedEnum->objectLayout->sizeBytes * 8 == field.type.sizeBits &&
                                               importedEnum->objectLayout->alignmentBytes * 8 ==
                                                   field.type.alignmentBits &&
                                               importedEnum->enumBase && field.type.enumUnderlying &&
                                               importedEnum->enumBase->name ==
                                                   (field.type.enumUnderlying->canonicalSpelling == "short" ? "short"
                                                    : field.type.enumUnderlying->canonicalSpelling == "unsigned short"
                                                        ? "ushort"
                                                    : field.type.enumUnderlying->canonicalSpelling == "wchar_t"
                                                        ? "ushort"
                                                    : field.type.enumUnderlying->canonicalSpelling == "char8_t" ? "byte"
                                                    : field.type.enumUnderlying->canonicalSpelling == "char16_t"
                                                        ? "ushort"
                                                    : field.type.enumUnderlying->canonicalSpelling == "char32_t"
                                                        ? "uint"
                                                    : field.type.enumUnderlying->canonicalSpelling == "long long"
                                                        ? "long"
                                                    : field.type.enumUnderlying->canonicalSpelling ==
                                                            "unsigned long long"
                                                        ? "ulong"
                                                    : field.type.enumUnderlying->canonicalSpelling == "signed char"
                                                        ? "sbyte"
                                                    : field.type.enumUnderlying->canonicalSpelling == "char" ? "sbyte"
                                                    : field.type.enumUnderlying->canonicalSpelling == "unsigned char"
                                                        ? "byte"
                                                    : field.type.enumUnderlying->kind == CppTypeKind::SignedInteger
                                                        ? "int"
                                                        : "uint") &&
                                               importedEnum->deferredImportError.empty();
                                    });
                                bool nestedIdentitiesMatch =
                                    logical.passing == abi_plan::Passing::Indirect &&
                                    logical.firstPhysical < plan->physicalParameters.size() &&
                                    plan->physicalParameters[logical.firstPhysical].pointee &&
                                    record.fields.size() ==
                                        plan->physicalParameters[logical.firstPhysical].pointee->elements.size();
                                if (nestedIdentitiesMatch)
                                {
                                    const auto& physical = *plan->physicalParameters[logical.firstPhysical].pointee;
                                    for (std::size_t i = 0; i < record.fields.size(); ++i)
                                    {
                                        const auto& field = record.fields[i];
                                        if (field.type.kind != CppTypeKind::Record)
                                        {
                                            continue;
                                        }
                                        const auto id = projectCppRecordTypeIdentity(
                                            field.type, graph.projects()[alias.projectOrdinal].moduleName());
                                        const auto ordinal =
                                            id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                                        const auto* nested = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                                        if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !nested ||
                                            nested->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                                            nested->fromPrecompiledCatalog ||
                                            nested->projectOrdinal != alias.projectOrdinal || nested->isIncomplete ||
                                            !nested->deferredImportError.empty() || !nested->objectLayout ||
                                            !field.type.recordIdentity ||
                                            nested->clangUsr != field.type.recordIdentity->clangUsr ||
                                            nested->objectLayout->sizeBytes * 8 != field.type.sizeBits ||
                                            nested->objectLayout->alignmentBytes * 8 != field.type.alignmentBits ||
                                            std::count_if(records->begin(), records->end(),
                                                          [&](const auto& inner)
                                                          {
                                                              std::uint64_t size = 0, alignment = 0;
                                                              return inner.complete && inner.isCxx &&
                                                                     inner.clangUsr == nested->clangUsr &&
                                                                     inner.sizeBits == field.type.sizeBits &&
                                                                     inner.alignmentBits == field.type.alignmentBits &&
                                                                     !inner.fields.empty() &&
                                                                     abi_plan::sysVNaturalScalarRecordLayout(
                                                                         physical.elements[i], size, alignment,
                                                                         inner.fields, false, false, true, false) &&
                                                                     size == field.type.sizeBits &&
                                                                     alignment == field.type.alignmentBits;
                                                          }) != 1)
                                        {
                                            nestedIdentitiesMatch = false;
                                            break;
                                        }
                                    }
                                }
                                const bool fieldsMatch =
                                    logical.passing == abi_plan::Passing::Indirect
                                        ? (abi_plan::isSysVCppNaturalIndirectRecordArgument(
                                               *plan, parameterIndex, *parameter.sizeBits, *parameter.alignmentBits) &&
                                                   !abi_plan::isSysVScalarIndirectRecordArgument(
                                                       *plan, parameterIndex, *parameter.sizeBits,
                                                       *parameter.alignmentBits)
                                               ? (!record.fields.empty() &&
                                                  abi_plan::sysVNaturalScalarRecordLayout(
                                                      *plan->physicalParameters[logical.firstPhysical].pointee,
                                                      naturalSize, naturalAlignment, record.fields, enumIdentitiesMatch,
                                                      nestedIdentitiesMatch) &&
                                                  naturalSize == *parameter.sizeBits &&
                                                  naturalAlignment == *parameter.alignmentBits)
                                               : abi_plan::sysVFloatingRecordFieldsMatch(
                                                     record.fields,
                                                     *plan->physicalParameters[logical.firstPhysical].pointee))
                                        : !abi_plan::isSysVCppDirectFloatingRecordArgument(
                                              *plan, parameterIndex, *parameter.sizeBits, *parameter.alignmentBits) ||
                                              abi_plan::sysVDirectFloatingFieldsMatch(record.fields, *logical.coercion);
                                return record.complete && record.isCxx &&
                                       record.clangUsr == parameterImported->clangUsr &&
                                       record.sizeBits == parameter.sizeBits &&
                                       record.alignmentBits == parameter.alignmentBits && fieldsMatch;
                            }) != 1)
                    {
                        return {};
                    }
                }
                return std::make_shared<const abi_plan::Plan>(std::move(*plan));
            }
            std::size_t expandedRecords = 0;
            bool tailSupported = true;
            for (const auto& type : signature.parameterTypes)
            {
                if (type.kind == CppTypeKind::Record)
                {
                    ++expandedRecords;
                }
                else if (!abi_plan::regCallFloatRecordScalarSupported(type))
                {
                    tailSupported = false;
                }
            }
            const bool recordReturn = signature.returnType.kind == CppTypeKind::Record;
            // T09-003: Clang returns an enum as its underlying integer; the integer gates read that integer and
            // the validators below still check the enum itself against the plan.
            const auto& integerReturn = abi_plan::sysVCppEnumAsInteger(signature.returnType);
            const bool intReturn = (integerReturn.kind == CppTypeKind::SignedInteger ||
                                    integerReturn.kind == CppTypeKind::UnsignedInteger) &&
                                   integerReturn.sizeBits == 32 &&
                                   abi_plan::regCallFloatRecordScalarSupported(integerReturn);
            const bool boolReturn = signature.returnType.kind == CppTypeKind::Boolean &&
                                    abi_plan::regCallFloatRecordScalarSupported(signature.returnType);
            const bool narrowReturn = (integerReturn.kind == CppTypeKind::SignedInteger ||
                                       integerReturn.kind == CppTypeKind::UnsignedInteger) &&
                                      (integerReturn.sizeBits == 8 || integerReturn.sizeBits == 16) &&
                                      abi_plan::regCallFloatRecordScalarSupported(integerReturn);
            const bool int64Return =
                (integerReturn.kind == CppTypeKind::SignedInteger && integerReturn.canonicalSpelling == "long long") ||
                (integerReturn.kind == CppTypeKind::UnsignedInteger &&
                 integerReturn.canonicalSpelling == "unsigned long long");
            const bool pointerReturn = abi_plan::regCallFloatRecordScalarPointerReturnSupported(signature.returnType);
            const bool doubleReturn = signature.returnType.kind == CppTypeKind::Floating &&
                                      signature.returnType.canonicalSpelling == "double";
            const bool floatReturn =
                signature.returnType.kind == CppTypeKind::Floating && signature.returnType.canonicalSpelling == "float";
            const bool voidReturn = signature.returnType.kind == CppTypeKind::Void &&
                                    signature.returnType.canonicalSpelling == "void" && !signature.returnType.isConst &&
                                    !signature.returnType.isVolatile && !signature.returnType.isRestrict;
            if (!signature.hasPrototype || signature.variadic || signature.callingConvention != "regcall" ||
                (!recordReturn && !intReturn && !boolReturn && !narrowReturn && !int64Return && !pointerReturn &&
                 !doubleReturn && !floatReturn && !voidReturn) ||
                (!recordReturn && !expandedRecords) || !tailSupported ||
                (!voidReturn && (!signature.returnType.sizeBits || *signature.returnType.sizeBits % 8 ||
                                 !signature.returnType.alignmentBits || *signature.returnType.alignmentBits % 8 ||
                                 (!recordReturn && signature.returnType.alignmentBits !=
                                                       ((narrowReturn || boolReturn) ? *signature.returnType.sizeBits
                                                        : (doubleReturn || int64Return || pointerReturn) ? 64
                                                                                                         : 32)))))
            {
                return {};
            }
            const auto records = cppSession->recordsSnapshotShared();
            if (!records)
            {
                return {};
            }
            if (recordReturn)
            {
                if (!signature.returnType.recordIdentity || !signature.returnType.recordIdentity->clangUsr)
                {
                    return {};
                }
                const auto identity = projectCppRecordTypeIdentity(signature.returnType,
                                                                   graph.projects()[alias.projectOrdinal].moduleName());
                const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
                const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !imported ||
                    imported->fromPrecompiledCatalog || imported->projectOrdinal != alias.projectOrdinal ||
                    imported->origin != frontend::CppImportedTypeOrigin::CppRecord || imported->isIncomplete ||
                    !imported->deferredImportError.empty() || !imported->objectLayout ||
                    imported->objectLayout->sizeBytes != *signature.returnType.sizeBits / 8 ||
                    imported->objectLayout->alignmentBytes != *signature.returnType.alignmentBits / 8 ||
                    imported->clangUsr != signature.returnType.recordIdentity->clangUsr ||
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx && record.clangUsr == imported->clangUsr &&
                                             record.sizeBits == signature.returnType.sizeBits &&
                                             record.alignmentBits == signature.returnType.alignmentBits;
                                  }) != 1)
                {
                    return {};
                }
            }
            for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
            {
                const auto& parameter = signature.parameterTypes[i];
                if (parameter.kind != CppTypeKind::Record)
                {
                    continue;
                }
                if (!parameter.recordIdentity || !parameter.recordIdentity->clangUsr ||
                    parameter.recordIdentity->clangUsr->empty())
                {
                    return {};
                }
                const auto parameterIdentity =
                    projectCppRecordTypeIdentity(parameter, graph.projects()[alias.projectOrdinal].moduleName());
                const auto parameterOrdinal =
                    parameterIdentity ? lookup.typeOrdinalForIdentity(parameterIdentity->key()) : std::nullopt;
                const auto* importedParameter = parameterOrdinal ? lookup.cppImportedType(*parameterOrdinal) : nullptr;
                if (!parameterOrdinal || !lookup.cppTrivialValueEligible(*parameterOrdinal) || !importedParameter ||
                    importedParameter->fromPrecompiledCatalog ||
                    importedParameter->projectOrdinal != alias.projectOrdinal ||
                    importedParameter->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                    importedParameter->isIncomplete || !importedParameter->deferredImportError.empty() ||
                    !importedParameter->objectLayout || !parameter.sizeBits || *parameter.sizeBits % 8 ||
                    !parameter.alignmentBits || *parameter.alignmentBits % 8 ||
                    importedParameter->objectLayout->sizeBytes != *parameter.sizeBits / 8 ||
                    importedParameter->objectLayout->alignmentBytes != *parameter.alignmentBits / 8 ||
                    importedParameter->clangUsr != parameter.recordIdentity->clangUsr ||
                    std::count_if(records->begin(), records->end(),
                                  [&](const auto& record)
                                  {
                                      return record.complete && record.isCxx &&
                                             record.clangUsr == importedParameter->clangUsr &&
                                             record.sizeBits == parameter.sizeBits &&
                                             record.alignmentBits == parameter.alignmentBits;
                                  }) != 1)
                {
                    return {};
                }
            }
            auto plan = cppSession->cppFunctionPointerAbiPlan(alias.declaration.qualifiedName,
                                                              *alias.declaration.clangUsr, pointer.canonicalSpelling);
            // T09-003: records passed or returned directly as one integer or indirectly, with no expanded record.
            if (!plan ||
                (!abi_plan::isRegCallWin64NonExpandedRecordsPlan(*plan, signature,
                                                                 "__regcall3____nsc_pointer_abi_probe") &&
                 (!(recordReturn
                        ? (abi_plan::isRegCallWin64FloatRecordInterleaved(*plan, "__regcall3____nsc_pointer_abi_probe",
                                                                          *signature.returnType.sizeBits / 8,
                                                                          *signature.returnType.alignmentBits / 8) ||
                           (abi_plan::isRegCallWin64DoubleRecordInterleaved(
                                *plan, "__regcall3____nsc_pointer_abi_probe", *signature.returnType.sizeBits / 8,
                                *signature.returnType.alignmentBits / 8) ||
                            abi_plan::isRegCallWin64HomogeneousRecordReturn(
                                *plan, "__regcall3____nsc_pointer_abi_probe", *signature.returnType.sizeBits / 8,
                                *signature.returnType.alignmentBits / 8)) ||
                           abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                               *plan, "__regcall3____nsc_pointer_abi_probe", *signature.returnType.sizeBits / 8,
                               *signature.returnType.alignmentBits / 8) ||
                           abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                               *plan, "__regcall3____nsc_pointer_abi_probe", *signature.returnType.sizeBits / 8,
                               *signature.returnType.alignmentBits / 8))
                        : (voidReturn ? (abi_plan::isRegCallWin64FloatRecordsReturningVoid(
                                             *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                         abi_plan::isRegCallWin64IndirectRecordsReturningVoid(
                                             *plan, "__regcall3____nsc_pointer_abi_probe"))
                                      : ((abi_plan::isRegCallWin64FloatRecordsReturningInt(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64IndirectRecordsReturningInt(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningDouble(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64IndirectRecordsReturningDouble(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningFloat(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningInt64(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningBool(
                                              *plan, "__regcall3____nsc_pointer_abi_probe") ||
                                          abi_plan::isRegCallWin64FloatRecordsReturningPointer(
                                              *plan, "__regcall3____nsc_pointer_abi_probe")) &&
                                         abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn,
                                                                                   signature.returnType)))) ||
                  !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes,
                                                              true, true))))
            {
                return {};
            }
            return std::make_shared<const abi_plan::Plan>(std::move(*plan));
        }
    }
    if (alias.fromPrecompiledCatalog || alias.projectOrdinal >= graph.projects().size() ||
        alias.projectFile != graph.projects()[alias.projectOrdinal].projectFile() ||
        alias.targetTriple != "x86_64-pc-windows-msvc" || !alias.declaration.clangUsr ||
        alias.declaration.clangUsr->empty() || alias.declaration.name.empty() ||
        alias.declaration.qualifiedName != alias.declaration.name)
    {
        return {};
    }
    const auto mapped = projectCppStoredFunctionPointer(alias.declaration.underlyingType, alias.projectOrdinal,
                                                        graph.projects()[alias.projectOrdinal].moduleName(), &lookup);
    if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
    {
        return {};
    }
    const CppInteropSession* aliasSession = nullptr;
    for (const auto& group : projects)
    {
        if (group.projectFile != alias.projectFile)
        {
            continue;
        }
        if (aliasSession || alias.referenceIndex >= group.sessions.size() || !group.sessions[alias.referenceIndex])
        {
            return {};
        }
        aliasSession = group.sessions[alias.referenceIndex].get();
    }
    if (!aliasSession || aliasSession->state() != CppSessionState::Ready ||
        aliasSession->optionsSnapshot().language != CppLanguageMode::C ||
        aliasSession->optionsSnapshot().targetTriple != alias.targetTriple)
    {
        return {};
    }
    const auto aliases = aliasSession->typeAliasesSnapshotShared();
    if (!aliases)
    {
        return {};
    }
    unsigned aliasMatches = 0;
    for (const auto& observed : *aliases)
    {
        if (observed.name == alias.declaration.name && observed.qualifiedName == alias.declaration.qualifiedName &&
            observed.clangUsr == alias.declaration.clangUsr &&
            observed.underlyingType.canonicalSpelling == alias.declaration.underlyingType.canonicalSpelling)
        {
            ++aliasMatches;
        }
    }
    if (aliasMatches != 1)
    {
        return {};
    }
    const auto& pointer = alias.declaration.underlyingType;
    if (!pointer.element || !pointer.element->function)
    {
        return {};
    }
    const auto& signature = *pointer.element->function;
    const auto originFor = [&](const CppType& type) -> std::optional<CppVariadicArgumentOrigin>
    {
        const CppType* record = &type;
        unsigned depth = 0;
        while (record->kind == CppTypeKind::Pointer)
        {
            if (++depth > 16 || !record->element)
            {
                return std::nullopt;
            }
            record = record->element.get();
        }
        if (record->kind != CppTypeKind::Record)
        {
            return CppVariadicArgumentOrigin{type, nullptr};
        }
        const auto identity =
            projectCppRecordTypeIdentity(*record, graph.projects()[alias.projectOrdinal].moduleName());
        const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || imported->fromPrecompiledCatalog || imported->isIncomplete ||
            !imported->deferredImportError.empty() || !imported->clangUsr || !imported->objectLayout ||
            imported->projectOrdinal >= graph.projects().size() || !record->sizeBits || !record->alignmentBits ||
            imported->objectLayout->sizeBytes > UINT64_MAX / 8 ||
            imported->objectLayout->alignmentBytes > UINT64_MAX / 8 ||
            *record->sizeBits != imported->objectLayout->sizeBytes * 8 ||
            *record->alignmentBits != imported->objectLayout->alignmentBytes * 8 || !record->recordIdentity ||
            record->recordIdentity->clangUsr != imported->clangUsr ||
            (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
             imported->origin != frontend::CppImportedTypeOrigin::CUnion))
        {
            return std::nullopt;
        }
        const auto& originFile = graph.projects()[imported->projectOrdinal].projectFile();
        const CppInteropSession* origin = nullptr;
        for (const auto& group : projects)
        {
            if (group.projectFile != originFile)
            {
                continue;
            }
            for (const auto& candidate : group.sessions)
            {
                if (!candidate || candidate->state() != CppSessionState::Ready)
                {
                    return std::nullopt;
                }
                if (candidate->optionsSnapshot().language != CppLanguageMode::C)
                {
                    continue;
                }
                const auto records = candidate->recordsSnapshotShared();
                if (!records)
                {
                    return std::nullopt;
                }
                for (const auto& item : *records)
                {
                    if (!item.complete || item.clangUsr != imported->clangUsr || item.name != imported->identity.name())
                    {
                        continue;
                    }
                    const auto kind = imported->origin == frontend::CppImportedTypeOrigin::CStruct
                                          ? CppRecordKind::Struct
                                          : CppRecordKind::Union;
                    if (item.isCxx || item.kind != kind || item.sizeBits != record->sizeBits ||
                        item.alignmentBits != record->alignmentBits)
                    {
                        return std::nullopt;
                    }
                    if (origin &&
                        (origin == candidate.get() ||
                         // AB0 T195: the index of either side first, the comparison that materializes Clang last.
                         structurallyEquivalentRecordIndexFirst(*origin, *candidate, item.qualifiedName) != true))
                    {
                        return std::nullopt;
                    }
                    origin = candidate.get();
                }
            }
        }
        if (!origin)
        {
            return std::nullopt;
        }
        return CppVariadicArgumentOrigin{type, origin};
    };
    const auto result = originFor(signature.returnType);
    if (!result)
    {
        return {};
    }
    std::vector<CppVariadicArgumentOrigin> parameters;
    for (const auto& type : signature.parameterTypes)
    {
        auto origin = originFor(type);
        if (!origin)
        {
            return {};
        }
        parameters.push_back(std::move(*origin));
    }
    auto plan = reconcileCppFunctionPointerAbiPlan(*aliasSession, alias.declaration.name, pointer, *result, parameters);
    if (plan && signature.callingConvention == "regcall" && signature.returnType.kind == CppTypeKind::Void &&
        std::any_of(plan->logicalParameters.begin(), plan->logicalParameters.end(),
                    [](const auto& logical)
                    {
                        return logical.passing == abi_plan::Passing::Expand;
                    }))
    {
        if (signature.returnType.canonicalSpelling != "void" ||
            !abi_plan::isRegCallWin64FloatRecordsReturningVoid(*plan, plan->symbol) ||
            !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes, true,
                                                        true))
        {
            return {};
        }
    }
    if (plan && signature.callingConvention == "regcall" &&
        (signature.returnType.kind == CppTypeKind::SignedInteger ||
         signature.returnType.kind == CppTypeKind::UnsignedInteger ||
         signature.returnType.kind == CppTypeKind::Boolean || signature.returnType.kind == CppTypeKind::Floating ||
         signature.returnType.kind == CppTypeKind::Pointer) &&
        std::any_of(plan->logicalParameters.begin(), plan->logicalParameters.end(),
                    [](const auto& logical)
                    {
                        return logical.passing == abi_plan::Passing::Expand;
                    }))
    {
        if (!(abi_plan::isRegCallWin64FloatRecordsReturningInt(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningDouble(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningFloat(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningInt64(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningBool(*plan, plan->symbol) ||
              abi_plan::isRegCallWin64FloatRecordsReturningPointer(*plan, plan->symbol)) ||
            (signature.returnType.kind == CppTypeKind::Pointer &&
             !abi_plan::regCallFloatRecordScalarPointerReturnSupported(signature.returnType)) ||
            !abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType) ||
            !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes, true,
                                                        true))
        {
            return {};
        }
    }
    if (plan && signature.callingConvention == "regcall" && signature.returnType.kind == CppTypeKind::Record &&
        std::any_of(plan->logicalParameters.begin(), plan->logicalParameters.end(),
                    [](const auto& logical)
                    {
                        return logical.passing == abi_plan::Passing::Expand;
                    }))
    {
        if (!signature.returnType.sizeBits || !signature.returnType.alignmentBits ||
            *signature.returnType.sizeBits % 8 || *signature.returnType.alignmentBits % 8 ||
            !signature.returnType.recordIdentity || !signature.returnType.recordIdentity->clangUsr)
        {
            return {};
        }
        if (!(abi_plan::isRegCallWin64FloatRecordInterleaved(*plan, plan->symbol, *signature.returnType.sizeBits / 8,
                                                             *signature.returnType.alignmentBits / 8) ||
              (abi_plan::isRegCallWin64DoubleRecordInterleaved(*plan, plan->symbol, *signature.returnType.sizeBits / 8,
                                                               *signature.returnType.alignmentBits / 8) ||
               abi_plan::isRegCallWin64HomogeneousRecordReturn(*plan, plan->symbol, *signature.returnType.sizeBits / 8,
                                                               *signature.returnType.alignmentBits / 8)) ||
              abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                  *plan, plan->symbol, *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8) ||
              abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                  *plan, plan->symbol, *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8)) ||
            !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes, true,
                                                        true))
        {
            return {};
        }
    }
    if (plan && signature.callingConvention == "regcall" && signature.returnType.kind == CppTypeKind::Record &&
        signature.returnType.sizeBits && signature.returnType.alignmentBits &&
        *signature.returnType.sizeBits % 8 == 0 && *signature.returnType.alignmentBits % 8 == 0 &&
        abi_plan::isRegCallWin64FloatRecordRoundTrip(
            *plan, plan->symbol, *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8,
            signature.parameterTypes.empty() ? 0 : signature.parameterTypes.size() - 1, true) &&
        !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes, true,
                                                    true) &&
        !abi_plan::regCallFloatRecordTailMatches(*plan, signature.parameterTypes))
    {
        return {};
    }
    return plan ? std::make_shared<const abi_plan::Plan>(std::move(*plan)) : nullptr;
}

// A precompiled C alias of a preserve_none function pointer with C records by value. The plan is the
// one Clang produced for the alias in the producer; it is accepted only when every record (by value or
// pointed to) matches a single complete C record of the catalog and the imported type with the same
// identity, USR and layout, and a shared preserve_none validator accepts the signature.
// EN: T09-003. With scalarOnly, the same catalog plan serves a C alias without records by value (scalars,
//     pointers and C enums); then only the shared scalar validator may accept it.
// ES: T09-003. Con scalarOnly, el mismo plan del catalogo sirve a un alias C sin records por valor (escalares,
//     punteros y enums C); entonces solo puede aceptarlo el validador escalar compartido.
static std::shared_ptr<const abi_plan::Plan>
planPrecompiledCPreserveNonePointer(std::span<const frontend::PrecompiledSyntaxModule> modules,
                                    const frontend::ProjectNameLookup& lookup,
                                    const frontend::CppImportedTypeAlias& alias, std::string_view moduleName,
                                    std::string_view resolvedTypeKey, bool scalarOnly = false)
{
    const auto& pointer = alias.declaration.underlyingType;
    if (pointer.kind != CppTypeKind::Pointer || pointer.isConst || pointer.isVolatile || pointer.isRestrict ||
        pointer.sizeBits != 64 || pointer.alignmentBits != 64 || !pointer.element ||
        pointer.element->kind != CppTypeKind::Function || !pointer.element->function)
    {
        return {};
    }
    const auto& signature = *pointer.element->function;
    if (signature.callingConvention != "preserve_none" || !signature.hasPrototype || signature.variadic ||
        signature.parameterTypes.size() > 32)
    {
        return {};
    }
    const auto mapped = projectCppStoredFunctionPointer(pointer, alias.projectOrdinal, moduleName, &lookup);
    if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
    {
        return {};
    }
    std::vector<CppCRecordSnapshot> catalogRecords;
    std::optional<metadata_detail::CDependencyAliasSnapshot> selected;
    std::vector<std::uint8_t> aliasType;
    std::string error;
    if (!metadata_detail::encodeCDependencyType(pointer, aliasType, error))
    {
        return {};
    }
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return {};
        }
        for (const auto& candidate : dependencies.aliases)
        {
            const auto& declaration = candidate.declaration;
            if (candidate.moduleName != moduleName || declaration.name != alias.declaration.name ||
                declaration.qualifiedName != alias.declaration.qualifiedName ||
                declaration.clangUsr != alias.declaration.clangUsr)
            {
                continue;
            }
            std::vector<std::uint8_t> encoded;
            if (selected || candidate.referenceIdentity.empty() ||
                !metadata_detail::encodeCDependencyType(declaration.underlyingType, encoded, error) ||
                encoded != aliasType)
            {
                return {};
            }
            selected = candidate;
        }
        for (auto& record : records)
        {
            catalogRecords.push_back(std::move(record));
        }
    }
    if (!selected || !selected->declaration.abiPlan)
    {
        return {};
    }
    unsigned valueRecords = 0;
    const auto recordMatches = [&](const CppType& type)
    {
        const CppType* record = &type;
        unsigned depth = 0;
        while (record->kind == CppTypeKind::Pointer)
        {
            if (++depth > 16 || !record->element)
            {
                return false;
            }
            record = record->element.get();
        }
        if (record->kind != CppTypeKind::Record)
        {
            return true;
        }
        if (!depth)
        {
            ++valueRecords;
        }
        if (!record->recordIdentity || !record->recordIdentity->clangUsr || record->recordIdentity->clangUsr->empty() ||
            record->recordIdentity->anonymousContext || record->recordIdentity->specializationContext ||
            !record->sizeBits || !record->alignmentBits || *record->sizeBits % 8 || *record->alignmentBits % 8)
        {
            return false;
        }
        const auto identity = projectCppRecordTypeIdentity(*record, moduleName);
        const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete ||
            !imported->deferredImportError.empty() || !imported->objectLayout ||
            imported->clangUsr != record->recordIdentity->clangUsr ||
            imported->objectLayout->sizeBytes != *record->sizeBits / 8 ||
            imported->objectLayout->alignmentBytes != *record->alignmentBits / 8 ||
            // T09-003: C unions are admitted by value as well as pointed to.
            (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
             imported->origin != frontend::CppImportedTypeOrigin::CUnion))
        {
            return false;
        }
        const auto kind =
            imported->origin == frontend::CppImportedTypeOrigin::CStruct ? CppRecordKind::Struct : CppRecordKind::Union;
        return std::count_if(catalogRecords.begin(), catalogRecords.end(),
                             [&](const auto& snapshot)
                             {
                                 return snapshot.identityKey == identity->key() && snapshot.moduleName == moduleName &&
                                        snapshot.clangUsr == imported->clangUsr && !snapshot.cppValueObservation &&
                                        snapshot.complete && snapshot.valueLayoutUsable && snapshot.kind == kind &&
                                        snapshot.sizeBits == record->sizeBits &&
                                        snapshot.alignmentBits == record->alignmentBits;
                             }) == 1;
    };
    if (!recordMatches(signature.returnType) ||
        !std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(), recordMatches) ||
        (scalarOnly ? valueRecords != 0 : !valueRecords))
    {
        return {};
    }
    const auto& plan = *selected->declaration.abiPlan;
    if (scalarOnly)
    {
        const auto enumMatches = [&](const CppType& type)
        {
            if (type.kind != CppTypeKind::Enumeration)
            {
                return true;
            }
            const auto identity = projectCppEnumTypeIdentity(type, moduleName);
            const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            return imported && type.enumIdentity && imported->clangUsr == type.enumIdentity->clangUsr &&
                   frontend::cppEnumAbiScalarKey(&lookup, "type:" + identity->key());
        };
        if (!enumMatches(signature.returnType) ||
            !std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(), enumMatches) ||
            !abi_plan::isPreserveNoneCppScalarPlan(plan, signature, "__nsc_pointer_abi_probe"))
        {
            return {};
        }
        return selected->declaration.abiPlan;
    }
    if (!(abi_plan::isPreserveNoneCppRecordPointerRoundTrip(plan, signature) ||
          abi_plan::isPreserveNoneCppScalarWithRecord(plan, signature, "__nsc_pointer_abi_probe")))
    {
        return {};
    }
    return selected->declaration.abiPlan;
}

std::shared_ptr<const abi_plan::Plan> planPrecompiledCppFunctionPointerForAlias(
    const compilation::ProjectGraph& graph, std::span<const frontend::PrecompiledSyntaxModule> modules,
    const frontend::ProjectNameLookup& lookup, const frontend::CppImportedTypeAlias& alias,
    std::string_view resolvedTypeKey, const CppProjectSessionEnvironment& environment,
    CppInteropSessionFactory& factory)
{
    if (!alias.fromPrecompiledCatalog || alias.projectOrdinal >= graph.projects().size() ||
        alias.targetTriple != "x86_64-pc-windows-msvc" || environment.targetTriple != alias.targetTriple ||
        alias.projectFile != graph.projects()[alias.projectOrdinal].projectFile() || !alias.declaration.clangUsr ||
        alias.declaration.clangUsr->empty())
    {
        return {};
    }
    const auto& moduleName = graph.projects()[alias.projectOrdinal].moduleName();
    const auto& cppPointer = alias.declaration.underlyingType;
    if (cppPointer.kind == CppTypeKind::Pointer && cppPointer.element && cppPointer.element->function &&
        cppPointer.element->function->callingConvention == "preserve_none")
    {
        // C records by value use the alias plan from the C catalog; C++ records keep the path below.
        const auto& signature = *cppPointer.element->function;
        const auto cRecordValue = [&](const CppType& type)
        {
            if (type.kind != CppTypeKind::Record)
            {
                return false;
            }
            const auto id = projectCppRecordTypeIdentity(type, moduleName);
            const auto n = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
            const auto* imported = n ? lookup.cppImportedType(*n) : nullptr;
            return imported && (imported->origin == frontend::CppImportedTypeOrigin::CStruct ||
                                imported->origin == frontend::CppImportedTypeOrigin::CUnion);
        };
        if (cRecordValue(signature.returnType) ||
            std::any_of(signature.parameterTypes.begin(), signature.parameterTypes.end(), cRecordValue))
        {
            return planPrecompiledCPreserveNonePointer(modules, lookup, alias, moduleName, resolvedTypeKey);
        }
        // T09-003: a C alias with C enums and no records by value; other aliases keep the paths below.
        const auto cEnumValue = [](const CppType& type)
        {
            return type.kind == CppTypeKind::Enumeration;
        };
        if (cEnumValue(signature.returnType) ||
            std::any_of(signature.parameterTypes.begin(), signature.parameterTypes.end(), cEnumValue))
        {
            if (auto plan =
                    planPrecompiledCPreserveNonePointer(modules, lookup, alias, moduleName, resolvedTypeKey, true))
            {
                return plan;
            }
        }
    }
    if (cppPointer.kind == CppTypeKind::Pointer && cppPointer.element && cppPointer.element->function)
    {
        const auto& signature = *cppPointer.element->function;
        const auto identity = projectCppRecordTypeIdentity(signature.returnType, moduleName);
        const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        // EN: T09-003. A sysv_abi, preserve_none or regcall C++ pointer returning an enum by value returns its
        //     underlying integer; the plan validators below still check the enum against Clang's plan.
        // ES: T09-003. Un puntero C++ sysv_abi, preserve_none o regcall que devuelve un enum por valor devuelve su
        //     entero subyacente; los validadores del plan siguen comprobando el enum contra el plan de Clang.
        const auto& scalarResult = signature.callingConvention == "sysv_abi" ||
                                           signature.callingConvention == "preserve_none" ||
                                           signature.callingConvention == "regcall"
                                       ? abi_plan::sysVCppEnumAsInteger(signature.returnType)
                                       : signature.returnType;
        const bool intReturn =
            (scalarResult.kind == CppTypeKind::SignedInteger || scalarResult.kind == CppTypeKind::UnsignedInteger) &&
            scalarResult.sizeBits == 32 && abi_plan::regCallFloatRecordScalarSupported(scalarResult);
        const bool boolReturn =
            scalarResult.kind == CppTypeKind::Boolean && abi_plan::regCallFloatRecordScalarSupported(scalarResult);
        const bool narrowReturn =
            (scalarResult.kind == CppTypeKind::SignedInteger || scalarResult.kind == CppTypeKind::UnsignedInteger) &&
            (scalarResult.sizeBits == 8 || scalarResult.sizeBits == 16) &&
            abi_plan::regCallFloatRecordScalarSupported(scalarResult);
        const bool int64Return =
            (scalarResult.kind == CppTypeKind::SignedInteger && scalarResult.canonicalSpelling == "long long") ||
            (scalarResult.kind == CppTypeKind::UnsignedInteger &&
             scalarResult.canonicalSpelling == "unsigned long long");
        const bool pointerReturn =
            abi_plan::regCallFloatRecordScalarPointerReturnSupported(scalarResult) ||
            ((signature.callingConvention == "sysv_abi" || signature.callingConvention == "preserve_none") &&
             abi_plan::isSysVCppKnownRecordPointer(signature.returnType, signature));
        const bool doubleReturn =
            scalarResult.kind == CppTypeKind::Floating && scalarResult.canonicalSpelling == "double";
        const bool floatReturn =
            scalarResult.kind == CppTypeKind::Floating && scalarResult.canonicalSpelling == "float";
        const bool voidReturn = scalarResult.kind == CppTypeKind::Void && scalarResult.canonicalSpelling == "void" &&
                                !scalarResult.isConst && !scalarResult.isVolatile && !scalarResult.isRestrict;
        const bool scalarReturn = intReturn || boolReturn || narrowReturn || int64Return || pointerReturn ||
                                  doubleReturn || floatReturn || voidReturn;
        const bool cppRecordArgument =
            scalarReturn && std::any_of(signature.parameterTypes.begin(), signature.parameterTypes.end(),
                                        [&](const auto& parameter)
                                        {
                                            const auto id = projectCppRecordTypeIdentity(parameter, moduleName);
                                            const auto n = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                                            const auto* type = n ? lookup.cppImportedType(*n) : nullptr;
                                            return type && type->origin == frontend::CppImportedTypeOrigin::CppRecord;
                                        });
        if ((imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord) || cppRecordArgument ||
            (scalarReturn && signature.callingConvention == "preserve_none"))
        {
            const auto mappedCpp =
                projectCppStoredFunctionPointer(cppPointer, alias.projectOrdinal, moduleName, &lookup, true);
            if (!mappedCpp || mappedCpp->nativeSharpTypeKey != resolvedTypeKey)
            {
                return {};
            }
            if (!scalarReturn && (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !imported ||
                                  !imported->fromPrecompiledCatalog || imported->isIncomplete ||
                                  !imported->deferredImportError.empty() || !imported->objectLayout ||
                                  !signature.returnType.sizeBits || *signature.returnType.sizeBits % 8 ||
                                  !signature.returnType.alignmentBits || *signature.returnType.alignmentBits % 8 ||
                                  imported->objectLayout->sizeBytes != *signature.returnType.sizeBits / 8 ||
                                  imported->objectLayout->alignmentBytes != *signature.returnType.alignmentBits / 8 ||
                                  !signature.returnType.recordIdentity ||
                                  signature.returnType.recordIdentity->clangUsr != imported->clangUsr))
            {
                return {};
            }
            std::vector<std::uint8_t> aliasType;
            std::string error;
            if (!metadata_detail::encodeCDependencyType(cppPointer, aliasType, error))
            {
                return {};
            }
            std::optional<metadata_detail::CDependencyAliasSnapshot> selected;
            unsigned matchingRecords = 0;
            for (const auto& module : modules)
            {
                if (module.cppCTypeCatalog.empty())
                {
                    continue;
                }
                std::vector<CppCRecordSnapshot> records;
                std::vector<CppCEnumSnapshot> enums;
                metadata_detail::CDependencyCatalog dependencies;
                if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                        dependencies, error))
                {
                    return {};
                }
                for (const auto& candidate : dependencies.aliases)
                {
                    const auto& declaration = candidate.declaration;
                    if (candidate.moduleName != moduleName || declaration.name != alias.declaration.name ||
                        declaration.qualifiedName != alias.declaration.qualifiedName ||
                        declaration.clangUsr != alias.declaration.clangUsr)
                    {
                        continue;
                    }
                    std::vector<std::uint8_t> encoded;
                    if (selected || candidate.referenceIdentity.empty() ||
                        !metadata_detail::encodeCDependencyType(declaration.underlyingType, encoded, error) ||
                        encoded != aliasType)
                    {
                        return {};
                    }
                    selected = candidate;
                }
                for (const auto& record : records)
                {
                    if (imported && identity && record.identityKey == identity->key() &&
                        record.moduleName == moduleName && record.clangUsr == imported->clangUsr &&
                        record.cppValueObservation && record.complete && record.valueLayoutUsable &&
                        record.sizeBits == signature.returnType.sizeBits &&
                        record.alignmentBits == signature.returnType.alignmentBits)
                    {
                        ++matchingRecords;
                    }
                }
            }
            if (!selected || (!scalarReturn && matchingRecords != 1) || !selected->declaration.abiPlan)
            {
                return {};
            }
            if (signature.callingConvention == "preserve_none")
            {
                const auto catalogPointerRecordMatches = [&](const CppType& type)
                {
                    const auto* record =
                        type.kind == CppTypeKind::Record ? &type : abi_plan::sysVCppPointedRecord(type);
                    if (!record)
                    {
                        return true;
                    }
                    const auto& pointed = *record;
                    const auto id = projectCppRecordTypeIdentity(pointed, moduleName);
                    const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                    const auto* importedPointer = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                    if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !importedPointer ||
                        importedPointer->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                        !importedPointer->fromPrecompiledCatalog || importedPointer->isIncomplete ||
                        !importedPointer->deferredImportError.empty() || !importedPointer->objectLayout ||
                        !pointed.sizeBits || !pointed.alignmentBits || *pointed.sizeBits % 8 != 0 ||
                        *pointed.alignmentBits % 8 != 0 || !pointed.recordIdentity ||
                        importedPointer->objectLayout->sizeBytes != *pointed.sizeBits / 8 ||
                        importedPointer->objectLayout->alignmentBytes != *pointed.alignmentBits / 8 ||
                        importedPointer->clangUsr != pointed.recordIdentity->clangUsr)
                    {
                        return false;
                    }
                    unsigned matches = 0;
                    for (const auto& module : modules)
                    {
                        if (module.cppCTypeCatalog.empty())
                        {
                            continue;
                        }
                        std::vector<CppCRecordSnapshot> records;
                        std::vector<CppCEnumSnapshot> enums;
                        metadata_detail::CDependencyCatalog dependencies;
                        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                                dependencies, error))
                        {
                            return false;
                        }
                        for (const auto& record : records)
                        {
                            if (record.identityKey == id->key() && record.moduleName == moduleName &&
                                record.clangUsr == importedPointer->clangUsr && record.cppValueObservation &&
                                record.complete && record.valueLayoutUsable && record.sizeBits == pointed.sizeBits &&
                                record.alignmentBits == pointed.alignmentBits)
                            {
                                ++matches;
                            }
                        }
                    }
                    return matches == 1;
                };
                if (!catalogPointerRecordMatches(signature.returnType) ||
                    !std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(),
                                 catalogPointerRecordMatches))
                {
                    return {};
                }
                if (!(abi_plan::isPreserveNoneCppRecordPointerRoundTrip(*selected->declaration.abiPlan, signature) ||
                      abi_plan::isPreserveNoneCppScalarPlan(*selected->declaration.abiPlan, signature,
                                                            "__nsc_pointer_abi_probe") ||
                      abi_plan::isPreserveNoneCppScalarWithRecord(*selected->declaration.abiPlan, signature,
                                                                  "__nsc_pointer_abi_probe")))
                {
                    return {};
                }
                return selected->declaration.abiPlan;
            }
            if (signature.callingConvention == "sysv_abi")
            {
                if (scalarReturn
                        ? !abi_plan::isSysVCppRecordPointerScalarReturn(*selected->declaration.abiPlan, signature)
                        : !abi_plan::isSysVCppRecordPointerRoundTrip(*selected->declaration.abiPlan, signature))
                {
                    return {};
                }
                const auto& plan = *selected->declaration.abiPlan;
                const auto catalogPointerRecordMatches = [&](const CppType& type)
                {
                    const auto* record = abi_plan::sysVCppPointedRecord(type);
                    if (!record)
                    {
                        return true;
                    }
                    const auto& pointed = *record;
                    const auto id = projectCppRecordTypeIdentity(pointed, moduleName);
                    const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                    const auto* importedPointer = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                    if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !importedPointer ||
                        importedPointer->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                        !importedPointer->fromPrecompiledCatalog || importedPointer->isIncomplete ||
                        !importedPointer->deferredImportError.empty() || !importedPointer->objectLayout ||
                        !pointed.sizeBits || !pointed.alignmentBits || *pointed.sizeBits % 8 != 0 ||
                        *pointed.alignmentBits % 8 != 0 || !pointed.recordIdentity ||
                        importedPointer->objectLayout->sizeBytes != *pointed.sizeBits / 8 ||
                        importedPointer->objectLayout->alignmentBytes != *pointed.alignmentBits / 8 ||
                        importedPointer->clangUsr != pointed.recordIdentity->clangUsr)
                    {
                        return false;
                    }
                    unsigned matches = 0;
                    for (const auto& module : modules)
                    {
                        if (module.cppCTypeCatalog.empty())
                        {
                            continue;
                        }
                        std::vector<CppCRecordSnapshot> records;
                        std::vector<CppCEnumSnapshot> enums;
                        metadata_detail::CDependencyCatalog dependencies;
                        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                                dependencies, error))
                        {
                            return false;
                        }
                        for (const auto& record : records)
                        {
                            if (record.identityKey == id->key() && record.moduleName == moduleName &&
                                record.clangUsr == importedPointer->clangUsr && record.cppValueObservation &&
                                record.complete && record.valueLayoutUsable && record.sizeBits == pointed.sizeBits &&
                                record.alignmentBits == pointed.alignmentBits)
                            {
                                ++matches;
                            }
                        }
                    }
                    return matches == 1;
                };
                if (!catalogPointerRecordMatches(signature.returnType) ||
                    !std::all_of(signature.parameterTypes.begin(), signature.parameterTypes.end(),
                                 catalogPointerRecordMatches))
                {
                    return {};
                }
                const auto catalogFieldsMatch = [&](const auto& recordIdentity, const auto& usr,
                                                    const abi_plan::Type& pointee, bool directFloating = false)
                {
                    unsigned matches = 0;
                    for (const auto& module : modules)
                    {
                        if (module.cppCTypeCatalog.empty())
                        {
                            continue;
                        }
                        std::vector<CppCRecordSnapshot> records;
                        std::vector<CppCEnumSnapshot> enums;
                        metadata_detail::CDependencyCatalog dependencies;
                        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                                dependencies, error))
                        {
                            return false;
                        }
                        for (const auto& record : records)
                        {
                            std::uint64_t naturalSize = 0, naturalAlignment = 0;
                            const bool enumIdentitiesMatch = std::all_of(
                                record.fields.begin(), record.fields.end(),
                                [&](const auto& field)
                                {
                                    if (field.type.kind != CppTypeKind::Enumeration)
                                    {
                                        return true;
                                    }
                                    const auto& observed = field.type.enumIdentity;
                                    if (!observed || !observed->clangUsr || observed->clangUsr->empty())
                                    {
                                        return false;
                                    }
                                    const auto enumIdentity = projectCppEnumTypeIdentity(field.type, moduleName);
                                    const auto ordinal = enumIdentity
                                                             ? lookup.typeOrdinalForIdentity(enumIdentity->key())
                                                             : std::nullopt;
                                    const auto* importedEnum = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                                    if (!importedEnum ||
                                        importedEnum->origin != frontend::CppImportedTypeOrigin::CppEnum ||
                                        importedEnum->clangUsr != observed->clangUsr || !importedEnum->objectLayout ||
                                        importedEnum->objectLayout->sizeBytes * 8 != field.type.sizeBits ||
                                        importedEnum->objectLayout->alignmentBytes * 8 != field.type.alignmentBits ||
                                        !importedEnum->enumBase || !field.type.enumUnderlying ||
                                        importedEnum->enumBase->name !=
                                            (field.type.enumUnderlying->canonicalSpelling == "short" ? "short"
                                             : field.type.enumUnderlying->canonicalSpelling == "unsigned short"
                                                 ? "ushort"
                                             : field.type.enumUnderlying->canonicalSpelling == "wchar_t"   ? "ushort"
                                             : field.type.enumUnderlying->canonicalSpelling == "char8_t"   ? "byte"
                                             : field.type.enumUnderlying->canonicalSpelling == "char16_t"  ? "ushort"
                                             : field.type.enumUnderlying->canonicalSpelling == "char32_t"  ? "uint"
                                             : field.type.enumUnderlying->canonicalSpelling == "long long" ? "long"
                                             : field.type.enumUnderlying->canonicalSpelling == "unsigned long long"
                                                 ? "ulong"
                                             : field.type.enumUnderlying->canonicalSpelling == "signed char"   ? "sbyte"
                                             : field.type.enumUnderlying->canonicalSpelling == "char"          ? "sbyte"
                                             : field.type.enumUnderlying->canonicalSpelling == "unsigned char" ? "byte"
                                             : field.type.enumUnderlying->kind == CppTypeKind::SignedInteger
                                                 ? "int"
                                                 : "uint") ||
                                        !importedEnum->deferredImportError.empty())
                                    {
                                        return false;
                                    }
                                    return std::count_if(
                                               enums.begin(), enums.end(),
                                               [&](const auto& item)
                                               {
                                                   return enumIdentity && item.identityKey == enumIdentity->key() &&
                                                          item.targetTriple == record.targetTriple &&
                                                          item.declaration.isCxx &&
                                                          item.declaration.clangUsr == observed->clangUsr &&
                                                          item.declaration.sizeBits == field.type.sizeBits &&
                                                          item.declaration.alignmentBits == field.type.alignmentBits &&
                                                          item.declaration.underlyingType &&
                                                          field.type.enumUnderlying &&
                                                          item.declaration.underlyingType->kind ==
                                                              field.type.enumUnderlying->kind &&
                                                          item.declaration.underlyingType->canonicalSpelling ==
                                                              field.type.enumUnderlying->canonicalSpelling;
                                               }) == 1;
                                });
                            bool nestedIdentitiesMatch =
                                !directFloating && record.fields.size() == pointee.elements.size();
                            if (nestedIdentitiesMatch)
                            {
                                for (std::size_t i = 0; i < record.fields.size(); ++i)
                                {
                                    const auto& field = record.fields[i];
                                    if (field.type.kind != CppTypeKind::Record)
                                    {
                                        continue;
                                    }
                                    const auto id = projectCppRecordTypeIdentity(field.type, moduleName);
                                    const auto ordinal = id ? lookup.typeOrdinalForIdentity(id->key()) : std::nullopt;
                                    const auto* nested = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                                    if (!ordinal || !lookup.cppTrivialValueEligible(*ordinal) || !nested ||
                                        nested->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                                        !nested->fromPrecompiledCatalog || nested->isIncomplete ||
                                        !nested->deferredImportError.empty() || !nested->objectLayout ||
                                        !field.type.recordIdentity ||
                                        nested->clangUsr != field.type.recordIdentity->clangUsr ||
                                        nested->objectLayout->sizeBytes * 8 != field.type.sizeBits ||
                                        nested->objectLayout->alignmentBytes * 8 != field.type.alignmentBits ||
                                        std::count_if(records.begin(), records.end(),
                                                      [&](const auto& inner)
                                                      {
                                                          std::uint64_t size = 0, alignment = 0;
                                                          return inner.identityKey == id->key() &&
                                                                 inner.moduleName == moduleName &&
                                                                 inner.targetTriple == record.targetTriple &&
                                                                 inner.clangUsr == nested->clangUsr &&
                                                                 inner.cppValueObservation && inner.complete &&
                                                                 inner.valueLayoutUsable &&
                                                                 inner.sizeBits == field.type.sizeBits &&
                                                                 inner.alignmentBits == field.type.alignmentBits &&
                                                                 !inner.fields.empty() &&
                                                                 abi_plan::sysVNaturalScalarRecordLayout(
                                                                     pointee.elements[i], size, alignment, inner.fields,
                                                                     false, false, true, false) &&
                                                                 size == field.type.sizeBits &&
                                                                 alignment == field.type.alignmentBits;
                                                      }) != 1)
                                    {
                                        nestedIdentitiesMatch = false;
                                        break;
                                    }
                                }
                            }
                            const bool natural = !directFloating && abi_plan::sysVNaturalScalarRecordLayout(
                                                                        pointee, naturalSize, naturalAlignment);
                            const bool fieldsMatch =
                                directFloating
                                    ? abi_plan::sysVDirectFloatingFieldsMatch(record.fields, pointee)
                                    : (natural && !abi_plan::isSysVScalarRecordPointee(pointee, naturalSize,
                                                                                       naturalAlignment)
                                           ? (!record.fields.empty() &&
                                              abi_plan::sysVNaturalScalarRecordLayout(
                                                  pointee, naturalSize, naturalAlignment, record.fields,
                                                  enumIdentitiesMatch, nestedIdentitiesMatch) &&
                                              record.sizeBits == naturalSize &&
                                              record.alignmentBits == naturalAlignment)
                                           : abi_plan::sysVFloatingRecordFieldsMatch(record.fields, pointee));
                            if (record.identityKey == recordIdentity && record.moduleName == moduleName &&
                                record.clangUsr == usr && record.cppValueObservation && record.complete &&
                                record.valueLayoutUsable && fieldsMatch)
                            {
                                ++matches;
                            }
                        }
                    }
                    return matches == 1;
                };
                if (plan.logicalReturn.passing == abi_plan::Passing::Indirect &&
                    !catalogFieldsMatch(identity->key(), imported->clangUsr, *plan.physicalParameters[0].pointee))
                {
                    return {};
                }
                if (!scalarReturn &&
                    abi_plan::isSysVCppFloatingPairRoundTrip(plan, *signature.returnType.sizeBits,
                                                             *signature.returnType.alignmentBits) &&
                    !catalogFieldsMatch(identity->key(), imported->clangUsr, plan.physicalReturn, true))
                {
                    return {};
                }
                for (std::size_t parameterIndex = 0; parameterIndex < signature.parameterTypes.size(); ++parameterIndex)
                {
                    const auto& parameter = signature.parameterTypes[parameterIndex];
                    if (parameter.kind != CppTypeKind::Record)
                    {
                        continue;
                    }
                    const auto parameterIdentity = projectCppRecordTypeIdentity(parameter, moduleName);
                    const auto parameterOrdinal =
                        parameterIdentity ? lookup.typeOrdinalForIdentity(parameterIdentity->key()) : std::nullopt;
                    const auto* parameterImported =
                        parameterOrdinal ? lookup.cppImportedType(*parameterOrdinal) : nullptr;
                    if (!parameterOrdinal || !lookup.cppTrivialValueEligible(*parameterOrdinal) || !parameterImported ||
                        parameterImported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                        !parameterImported->fromPrecompiledCatalog || parameterImported->isIncomplete ||
                        !parameterImported->deferredImportError.empty() || !parameterImported->objectLayout ||
                        !parameter.sizeBits || !parameter.alignmentBits || !parameter.recordIdentity ||
                        parameterImported->objectLayout->sizeBytes != *parameter.sizeBits / 8 ||
                        parameterImported->objectLayout->alignmentBytes != *parameter.alignmentBits / 8 ||
                        parameterImported->clangUsr != parameter.recordIdentity->clangUsr)
                    {
                        return {};
                    }
                    unsigned matches = 0;
                    for (const auto& module : modules)
                    {
                        if (module.cppCTypeCatalog.empty())
                        {
                            continue;
                        }
                        std::vector<CppCRecordSnapshot> records;
                        std::vector<CppCEnumSnapshot> enums;
                        metadata_detail::CDependencyCatalog dependencies;
                        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                                dependencies, error))
                        {
                            return {};
                        }
                        for (const auto& record : records)
                        {
                            if (record.identityKey == parameterIdentity->key() && record.moduleName == moduleName &&
                                record.clangUsr == parameterImported->clangUsr && record.cppValueObservation &&
                                record.complete && record.valueLayoutUsable && record.sizeBits == parameter.sizeBits &&
                                record.alignmentBits == parameter.alignmentBits)
                            {
                                ++matches;
                            }
                        }
                    }
                    if (matches != 1)
                    {
                        return {};
                    }
                    const auto& logical = plan.logicalParameters[parameterIndex];
                    if (logical.passing == abi_plan::Passing::Indirect &&
                        !catalogFieldsMatch(parameterIdentity->key(), parameterImported->clangUsr,
                                            *plan.physicalParameters[logical.firstPhysical].pointee))
                    {
                        return {};
                    }
                    if (abi_plan::isSysVCppDirectFloatingRecordArgument(plan, parameterIndex, *parameter.sizeBits,
                                                                        *parameter.alignmentBits) &&
                        !catalogFieldsMatch(parameterIdentity->key(), parameterImported->clangUsr,
                                            logical.physicalCount == 2
                                                ? *logical.coercion
                                                : plan.physicalParameters[logical.firstPhysical].type,
                                            true))
                    {
                        return {};
                    }
                }
                return selected->declaration.abiPlan;
            }
            const bool validResult =
                voidReturn
                    ? (abi_plan::isRegCallWin64FloatRecordsReturningVoid(*selected->declaration.abiPlan,
                                                                         "__regcall3____nsc_pointer_abi_probe") ||
                       abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*selected->declaration.abiPlan,
                                                                            "__regcall3____nsc_pointer_abi_probe"))
                : scalarReturn
                    ? ((abi_plan::isRegCallWin64FloatRecordsReturningInt(*selected->declaration.abiPlan,
                                                                         "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64IndirectRecordsReturningInt(*selected->declaration.abiPlan,
                                                                            "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningDouble(*selected->declaration.abiPlan,
                                                                            "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*selected->declaration.abiPlan,
                                                                               "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningFloat(*selected->declaration.abiPlan,
                                                                           "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningInt64(*selected->declaration.abiPlan,
                                                                           "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(
                            *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningBool(*selected->declaration.abiPlan,
                                                                          "__regcall3____nsc_pointer_abi_probe") ||
                        abi_plan::isRegCallWin64FloatRecordsReturningPointer(*selected->declaration.abiPlan,
                                                                             "__regcall3____nsc_pointer_abi_probe")) &&
                       abi_plan::regCallFloatRecordScalarMatches(selected->declaration.abiPlan->physicalReturn,
                                                                 signature.returnType))
                    : (abi_plan::isRegCallWin64FloatRecordInterleaved(
                           *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe",
                           *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8) ||
                       (abi_plan::isRegCallWin64DoubleRecordInterleaved(
                            *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe",
                            *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8) ||
                        abi_plan::isRegCallWin64HomogeneousRecordReturn(
                            *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe",
                            *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8)) ||
                       abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                           *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe",
                           *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8) ||
                       abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                           *selected->declaration.abiPlan, "__regcall3____nsc_pointer_abi_probe",
                           *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8));
            // T09-003: records passed or returned directly as one integer or indirectly, with no expanded record.
            if ((!validResult ||
                 !abi_plan::regCallFloatRecordArgumentsMatch(*selected->declaration.abiPlan, signature.returnType,
                                                             signature.parameterTypes, true, true)) &&
                !abi_plan::isRegCallWin64NonExpandedRecordsPlan(*selected->declaration.abiPlan, signature,
                                                                "__regcall3____nsc_pointer_abi_probe"))
            {
                return {};
            }
            for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
            {
                const auto& parameter = signature.parameterTypes[i];
                if (parameter.kind != CppTypeKind::Record)
                {
                    continue;
                }
                const auto& logical = selected->declaration.abiPlan->logicalParameters[i];
                if (logical.passing == abi_plan::Passing::Expand)
                {
                    if (!abi_plan::regCallRecordMatchesExpansion(signature.returnType, parameter, logical) &&
                        !abi_plan::regCallRecordMatchesDoubleExpansion(*selected->declaration.abiPlan,
                                                                       signature.returnType, parameter, logical))
                    {
                        return {};
                    }
                }
                else if (logical.firstPhysical >= selected->declaration.abiPlan->physicalParameters.size() ||
                         !(abi_plan::regCallDirectIntegerRecordMatches(
                               parameter, logical,
                               selected->declaration.abiPlan->physicalParameters[logical.firstPhysical]) ||
                           abi_plan::regCallIndirectRecordMatches(
                               parameter, logical,
                               selected->declaration.abiPlan->physicalParameters[logical.firstPhysical])))
                {
                    return {};
                }
                const auto parameterIdentity = projectCppRecordTypeIdentity(parameter, moduleName);
                const auto parameterOrdinal =
                    parameterIdentity ? lookup.typeOrdinalForIdentity(parameterIdentity->key()) : std::nullopt;
                const auto* parameterImported = parameterOrdinal ? lookup.cppImportedType(*parameterOrdinal) : nullptr;
                if (!parameterOrdinal || !lookup.cppTrivialValueEligible(*parameterOrdinal) || !parameterImported ||
                    parameterImported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                    !parameterImported->fromPrecompiledCatalog || parameterImported->isIncomplete ||
                    !parameterImported->deferredImportError.empty() || !parameterImported->objectLayout ||
                    parameterImported->objectLayout->sizeBytes != *parameter.sizeBits / 8 || !parameter.alignmentBits ||
                    *parameter.alignmentBits % 8 ||
                    parameterImported->objectLayout->alignmentBytes != *parameter.alignmentBits / 8 ||
                    parameterImported->clangUsr != parameter.recordIdentity->clangUsr)
                {
                    return {};
                }
                unsigned matches = 0;
                for (const auto& module : modules)
                {
                    if (module.cppCTypeCatalog.empty())
                    {
                        continue;
                    }
                    std::vector<CppCRecordSnapshot> records;
                    std::vector<CppCEnumSnapshot> enums;
                    metadata_detail::CDependencyCatalog dependencies;
                    if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums,
                                                                            dependencies, error))
                    {
                        return {};
                    }
                    for (const auto& record : records)
                    {
                        if (record.identityKey == parameterIdentity->key() && record.moduleName == moduleName &&
                            record.clangUsr == parameterImported->clangUsr && record.cppValueObservation &&
                            record.complete && record.valueLayoutUsable && record.sizeBits == parameter.sizeBits &&
                            record.alignmentBits == parameter.alignmentBits)
                        {
                            ++matches;
                        }
                    }
                }
                if (matches != 1)
                {
                    return {};
                }
            }
            return selected->declaration.abiPlan;
        }
    }
    const auto mapped =
        projectCppStoredFunctionPointer(alias.declaration.underlyingType, alias.projectOrdinal, moduleName, &lookup);
    if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
    {
        return {};
    }
    const auto& pointer = alias.declaration.underlyingType;
    if (pointer.kind != CppTypeKind::Pointer || pointer.isConst || pointer.isVolatile || pointer.isRestrict ||
        pointer.sizeBits != 64 || pointer.alignmentBits != 64 || !pointer.element ||
        pointer.element->kind != CppTypeKind::Function || !pointer.element->function)
    {
        return {};
    }
    const auto& signature = *pointer.element->function;
    // EN: T09-003. A C enum of the catalogue whose identity and layout match the imported enum is replayed
    //     as its underlying integer, which Clang classifies identically; the plan is still checked
    //     against the enum type of the alias.
    // ES: T09-003. Un enum C del catalogo cuya identidad y layout coinciden con el enum importado se
    //     reproduce como su entero subyacente, que Clang clasifica igual; el plan se sigue comprobando
    //     contra el tipo enum del alias.
    const auto catalogCEnum = [&](const CppType& type)
    {
        if (type.kind != CppTypeKind::Enumeration || type.isConst || type.isVolatile || type.isRestrict ||
            !type.enumIdentity || !type.enumIdentity->clangUsr || type.enumIdentity->clangUsr->empty() ||
            !type.enumUnderlying ||
            (type.enumUnderlying->kind != CppTypeKind::SignedInteger &&
             type.enumUnderlying->kind != CppTypeKind::UnsignedInteger) ||
            !type.sizeBits || type.sizeBits != type.enumUnderlying->sizeBits)
        {
            return false;
        }
        const auto identity = projectCppEnumTypeIdentity(type, moduleName);
        const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        return imported && imported->clangUsr == type.enumIdentity->clangUsr &&
               frontend::cppEnumAbiScalarKey(&lookup, "type:" + identity->key()) &&
               imported->objectLayout->sizeBytes * 8 == *type.sizeBits;
    };
    const auto& returnScalar =
        catalogCEnum(signature.returnType) ? *signature.returnType.enumUnderlying : signature.returnType;
    const bool returnInteger =
        (returnScalar.kind == CppTypeKind::SignedInteger || returnScalar.kind == CppTypeKind::UnsignedInteger) &&
        returnScalar.sizeBits == 32 && abi_plan::regCallFloatRecordScalarSupported(returnScalar);
    const bool returnBool = signature.returnType.kind == CppTypeKind::Boolean &&
                            abi_plan::regCallFloatRecordScalarSupported(signature.returnType);
    const bool returnNarrow =
        (returnScalar.kind == CppTypeKind::SignedInteger || returnScalar.kind == CppTypeKind::UnsignedInteger) &&
        (returnScalar.sizeBits == 8 || returnScalar.sizeBits == 16) &&
        abi_plan::regCallFloatRecordScalarSupported(returnScalar);
    const bool returnInt64 =
        (returnScalar.kind == CppTypeKind::SignedInteger && returnScalar.canonicalSpelling == "long long") ||
        (returnScalar.kind == CppTypeKind::UnsignedInteger && returnScalar.canonicalSpelling == "unsigned long long");
    const bool returnPointer = abi_plan::regCallFloatRecordScalarPointerReturnSupported(signature.returnType);
    const bool returnDouble =
        signature.returnType.kind == CppTypeKind::Floating && signature.returnType.canonicalSpelling == "double";
    const bool returnFloat =
        signature.returnType.kind == CppTypeKind::Floating && signature.returnType.canonicalSpelling == "float";
    const bool returnVoid = signature.returnType.kind == CppTypeKind::Void &&
                            signature.returnType.canonicalSpelling == "void" && !signature.returnType.isConst &&
                            !signature.returnType.isVolatile && !signature.returnType.isRestrict;
    const bool returnRecord = signature.returnType.kind == CppTypeKind::Record;
    const bool regCall = signature.callingConvention == "regcall";
    // EN: T09-003. sysv_abi and regcall replay the same C scalar and record forms; the emitter then
    //     reconciles the replayed plan with each imported layout.
    if (!signature.hasPrototype || signature.variadic || (signature.callingConvention != "sysv_abi" && !regCall) ||
        (!returnInteger && !returnRecord && !returnBool && !returnNarrow && !returnPointer && !returnInt64 &&
         !returnDouble && !returnFloat && !returnVoid) ||
        (signature.parameterTypes.empty() && !returnRecord) || signature.parameterTypes.size() > 1024)
    {
        return {};
    }
    std::size_t regCallRecords = 0;
    if (regCall)
    {
        for (const auto& type : signature.parameterTypes)
        {
            if (type.kind == CppTypeKind::Record)
            {
                ++regCallRecords;
            }
            else if (!abi_plan::regCallFloatRecordScalarSupported(type))
            {
                return {};
            }
        }
        if ((!returnRecord && !returnInteger && !returnBool && !returnNarrow && !returnPointer && !returnInt64 &&
             !returnDouble && !returnFloat && !returnVoid) ||
            (!returnRecord && !regCallRecords))
        {
            return {};
        }
    }

    struct ReplayRecord
    {
        CppType type;
        std::vector<std::uint8_t> encoded;
        std::string identity;
        std::optional<CppCRecordSnapshot> snapshot;
    };

    std::vector<ReplayRecord> selectedRecords;
    std::unordered_map<std::string, std::size_t> recordOrdinals;
    std::vector<std::pair<std::string, CppType>> pointedRecords;
    std::string parameterSource;
    std::string error;
    for (std::size_t argumentIndex = 0; argumentIndex < signature.parameterTypes.size() + (returnRecord ? 1U : 0U);
         ++argumentIndex)
    {
        const bool isReturn = argumentIndex == signature.parameterTypes.size();
        const auto& argument = isReturn ? signature.returnType : signature.parameterTypes[argumentIndex];
        if (!isReturn && !parameterSource.empty())
        {
            parameterSource += ", ";
        }
        if (argument.kind == CppTypeKind::Record)
        {
            const auto& type = argument;
            if (type.isConst || type.isVolatile || type.isRestrict || !type.recordIdentity ||
                !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty() ||
                type.recordIdentity->anonymousContext || type.recordIdentity->specializationContext ||
                !type.recordIdentity->namespaceSegments.empty() || !type.recordIdentity->containingRecords.empty() ||
                (type.canonicalSpelling != "struct " + type.recordIdentity->name &&
                 type.canonicalSpelling != "union " + type.recordIdentity->name) ||
                !(type.sizeBits && *type.sizeBits && *type.sizeBits % 8 == 0 && type.alignmentBits &&
                  *type.alignmentBits && *type.alignmentBits % 8 == 0))
            {
                return {};
            }
            // T09-003: a C union by value is replayed like a struct, with its own kind.
            const bool unionValue = type.canonicalSpelling.starts_with("union ");
            const auto identity = projectCppRecordTypeIdentity(type, moduleName);
            if (!identity)
            {
                return {};
            }
            const auto ordinal = lookup.typeOrdinalForIdentity(identity->key());
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete ||
                !imported->deferredImportError.empty() || !imported->objectLayout ||
                imported->clangUsr != type.recordIdentity->clangUsr ||
                imported->objectLayout->sizeBytes != *type.sizeBits / 8 ||
                imported->objectLayout->alignmentBytes != *type.alignmentBits / 8 ||
                imported->origin !=
                    (unionValue ? frontend::CppImportedTypeOrigin::CUnion : frontend::CppImportedTypeOrigin::CStruct))
            {
                return {};
            }
            std::vector<std::uint8_t> encoded;
            if (!metadata_detail::encodeCDependencyType(type, encoded, error))
            {
                return {};
            }
            const auto [position, inserted] = recordOrdinals.try_emplace(identity->key(), selectedRecords.size());
            const auto index = position->second;
            if (inserted)
            {
                selectedRecords.push_back({type, std::move(encoded), identity->key(), std::nullopt});
            }
            else if (selectedRecords[index].encoded != encoded)
            {
                return {};
            }
            if (!isReturn)
            {
                parameterSource += std::string(unionValue ? "union " : "struct ") +
                                   (index == 0 ? "__nsc_abi_record" : "__nsc_abi_record_" + std::to_string(index));
            }
        }
        else
        {
            if (!abi_plan::regCallFloatRecordScalarSupported(argument))
            {
                return {};
            }
            const CppType* pointee = &argument;
            while (pointee->kind == CppTypeKind::Pointer && pointee->element)
            {
                pointee = pointee->element.get();
            }
            if (pointee->kind == CppTypeKind::Record)
            {
                const auto identity = projectCppRecordTypeIdentity(*pointee, moduleName);
                const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
                const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                if (!identity || !pointee->recordIdentity || !pointee->recordIdentity->clangUsr ||
                    pointee->recordIdentity->anonymousContext || pointee->recordIdentity->specializationContext ||
                    !pointee->recordIdentity->namespaceSegments.empty() ||
                    !pointee->recordIdentity->containingRecords.empty() || !pointee->sizeBits ||
                    !pointee->alignmentBits || *pointee->sizeBits % 8 || *pointee->alignmentBits % 8 || !imported ||
                    !imported->fromPrecompiledCatalog || imported->isIncomplete ||
                    !imported->deferredImportError.empty() || !imported->objectLayout ||
                    imported->clangUsr != pointee->recordIdentity->clangUsr ||
                    imported->objectLayout->sizeBytes != *pointee->sizeBits / 8 ||
                    imported->objectLayout->alignmentBytes != *pointee->alignmentBits / 8 ||
                    (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                     imported->origin != frontend::CppImportedTypeOrigin::CUnion))
                {
                    return {};
                }
                const auto kind = imported->origin == frontend::CppImportedTypeOrigin::CStruct ? "struct " : "union ";
                if (pointee->canonicalSpelling != std::string(kind) + pointee->recordIdentity->name)
                {
                    return {};
                }
                if (std::none_of(pointedRecords.begin(), pointedRecords.end(),
                                 [&](const auto& item)
                                 {
                                     return item.first == identity->key();
                                 }))
                {
                    pointedRecords.emplace_back(identity->key(), *pointee);
                }
            }
            if (argument.kind == CppTypeKind::Enumeration && !catalogCEnum(argument))
            {
                return {};
            }
            parameterSource += argument.kind == CppTypeKind::Enumeration ? argument.enumUnderlying->canonicalSpelling
                                                                         : argument.canonicalSpelling;
        }
    }
    if (selectedRecords.empty())
    {
        return {};
    }
    if (signature.parameterTypes.empty())
    {
        parameterSource = "void";
    }
    std::string returnTypeSource = returnVoid      ? "void"
                                   : returnPointer ? signature.returnType.canonicalSpelling
                                   : returnFloat   ? "float"
                                   : returnDouble  ? "double"
                                   : (returnBool || returnInteger || returnInt64 || returnNarrow)
                                       ? returnScalar.canonicalSpelling
                                       : "int";
    if (returnRecord)
    {
        std::vector<std::uint8_t> encodedReturn;
        if (!metadata_detail::encodeCDependencyType(signature.returnType, encodedReturn, error))
        {
            return {};
        }
        const auto match = std::find_if(selectedRecords.begin(), selectedRecords.end(),
                                        [&](const auto& record)
                                        {
                                            return record.encoded == encodedReturn;
                                        });
        if (match == selectedRecords.end())
        {
            return {};
        }
        const auto index = static_cast<std::size_t>(match - selectedRecords.begin());
        returnTypeSource =
            std::string(signature.returnType.canonicalSpelling.starts_with("union ") ? "union " : "struct ") +
            (index == 0 ? "__nsc_abi_record" : "__nsc_abi_record_" + std::to_string(index));
    }
    std::vector<std::uint8_t> aliasType;
    if (!metadata_detail::encodeCDependencyType(pointer, aliasType, error))
    {
        return {};
    }
    std::optional<metadata_detail::CDependencyAliasSnapshot> selectedAlias;
    std::vector<CppCRecordSnapshot> catalogRecords;
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return {};
        }
        for (const auto& candidate : dependencies.aliases)
        {
            const auto& declaration = candidate.declaration;
            if (candidate.moduleName != moduleName || declaration.name != alias.declaration.name ||
                declaration.qualifiedName != alias.declaration.qualifiedName ||
                declaration.clangUsr != alias.declaration.clangUsr)
            {
                continue;
            }
            std::vector<std::uint8_t> encoded;
            if (selectedAlias || candidate.referenceIdentity.empty() ||
                !metadata_detail::encodeCDependencyType(declaration.underlyingType, encoded, error) ||
                encoded != aliasType)
            {
                return {};
            }
            selectedAlias = candidate;
        }
        for (auto& record : records)
        {
            catalogRecords.push_back(std::move(record));
        }
    }
    if (!selectedAlias)
    {
        return {};
    }
    const auto uniqueRecord = uniqueReplayRecords(catalogRecords);
    std::string recordSource;
    for (const auto& [identity, type] : pointedRecords)
    {
        const auto* match = uniqueRecord(identity);
        if (!match || !match->complete || match->moduleName != moduleName ||
            match->targetTriple != environment.targetTriple || match->clangUsr != type.recordIdentity->clangUsr ||
            match->name != type.recordIdentity->name || match->sizeBits != type.sizeBits ||
            match->alignmentBits != type.alignmentBits ||
            type.canonicalSpelling !=
                std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name ||
            (match->kind != CppRecordKind::Struct && match->kind != CppRecordKind::Union))
        {
            return {};
        }
        recordSource += type.canonicalSpelling + ";\n";
    }
    for (std::size_t index = 0; index < selectedRecords.size(); ++index)
    {
        auto& selected = selectedRecords[index];
        const auto& type = selected.type;
        const auto* snapshot = uniqueRecord(selected.identity);
        if (!snapshot)
        {
            return {};
        }
        selected.snapshot = *snapshot;
        const auto& record = *selected.snapshot;
        // T09-003: a packed C record is rebuilt with its packed attribute; the replay layout is still compared field by
        // field.
        if ((!record.plainReplaySyntax && !record.packedReplaySyntax) || record.moduleName != moduleName ||
            !record.namespaceSegments.empty() || !record.containingRecords.empty() ||
            record.clangUsr != type.recordIdentity->clangUsr || record.name != type.recordIdentity->name ||
            record.kind !=
                (type.canonicalSpelling.starts_with("union ") ? CppRecordKind::Union : CppRecordKind::Struct) ||
            record.sizeBits != type.sizeBits || record.alignmentBits != type.alignmentBits)
        {
            return {};
        }
    }
    const auto findDependency = [&](const CppType& type) -> std::optional<std::size_t>
    {
        const auto identity = projectCppRecordTypeIdentity(type, moduleName);
        if (!identity || !type.recordIdentity || !type.recordIdentity->clangUsr)
        {
            return std::nullopt;
        }
        const auto found = recordOrdinals.find(identity->key());
        if (found == recordOrdinals.end())
        {
            return std::nullopt;
        }
        const auto i = found->second;
        if (!selectedRecords[i].snapshot)
        {
            return std::nullopt;
        }
        const auto& record = *selectedRecords[i].snapshot;
        if (record.clangUsr != type.recordIdentity->clangUsr || record.name != type.recordIdentity->name ||
            record.sizeBits != type.sizeBits || record.alignmentBits != type.alignmentBits ||
            cppReplayUnqualifiedSpelling(type) !=
                std::string(record.kind == CppRecordKind::Struct ? "struct " : "union ") + record.name)
        {
            return std::nullopt;
        }
        return i;
    };
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto parent = *selectedRecords[i].snapshot;
        const auto collect = [&](const auto& self, const CppType& type, unsigned depth) -> bool
        {
            if (depth > 16)
            {
                return false;
            }
            if (type.kind == CppTypeKind::Array)
            {
                return type.element && self(self, *type.element, depth + 1);
            }
            if (type.kind != CppTypeKind::Record)
            {
                return true;
            }
            if (findDependency(type))
            {
                return true;
            }
            const auto identity = projectCppRecordTypeIdentity(type, parent.moduleName);
            if (!identity || !type.recordIdentity || !type.recordIdentity->clangUsr)
            {
                return false;
            }
            const auto* match = uniqueRecord(identity->key());
            const auto ordinal = lookup.typeOrdinalForIdentity(identity->key());
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (!match || (!match->plainReplaySyntax && !match->packedReplaySyntax) ||
                match->moduleName != moduleName || match->clangUsr != type.recordIdentity->clangUsr ||
                match->name != type.recordIdentity->name || match->sizeBits != type.sizeBits ||
                match->alignmentBits != type.alignmentBits || !match->sizeBits || !match->alignmentBits ||
                cppReplayUnqualifiedSpelling(type) !=
                    std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name ||
                !imported || !imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
                !imported->deferredImportError.empty() ||
                imported->origin != (match->kind == CppRecordKind::Struct ? frontend::CppImportedTypeOrigin::CStruct
                                                                          : frontend::CppImportedTypeOrigin::CUnion) ||
                imported->clangUsr != match->clangUsr || imported->objectLayout->sizeBytes != *match->sizeBits / 8 ||
                imported->objectLayout->alignmentBytes != *match->alignmentBits / 8 ||
                !makeSimpleCRecordAbiReplay(*match) || selectedRecords.size() >= 1024)
            {
                return false;
            }
            std::vector<std::uint8_t> encoded;
            if (!metadata_detail::encodeCDependencyType(type, encoded, error))
            {
                return false;
            }
            recordOrdinals.try_emplace(identity->key(), selectedRecords.size());
            selectedRecords.push_back({type, std::move(encoded), identity->key(), *match});
            return true;
        };
        for (const auto& field : parent.fields)
        {
            if (!collect(collect, field.type, 0))
            {
                return {};
            }
        }
    }
    const auto resolverFor = [&](std::size_t) -> CppReplayRecordResolver
    {
        return [&](const CppType& type) -> std::optional<std::string>
        {
            const auto index = findDependency(type);
            if (!index)
            {
                return std::nullopt;
            }
            const auto& record = *selectedRecords[*index].snapshot;
            const auto tag =
                *index == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(*index);
            return std::string(record.kind == CppRecordKind::Struct ? "struct " : "union ") + tag;
        };
    };
    std::vector<unsigned char> visiting(selectedRecords.size());
    std::function<bool(std::size_t, unsigned)> emitRecord = [&](std::size_t index, unsigned depth)
    {
        if (depth > 64)
        {
            return false;
        }
        if (visiting[index] == 2)
        {
            return true;
        }
        if (visiting[index] != 0)
        {
            return false;
        }
        visiting[index] = 1;
        const auto visit = [&](const auto& self, const CppType& type, unsigned nesting) -> bool
        {
            if (nesting > 16)
            {
                return false;
            }
            if (type.kind == CppTypeKind::Array)
            {
                return type.element && self(self, *type.element, nesting + 1);
            }
            if (type.kind != CppTypeKind::Record)
            {
                return true;
            }
            const auto dependency = findDependency(type);
            return dependency && emitRecord(*dependency, depth + 1);
        };
        for (const auto& field : selectedRecords[index].snapshot->fields)
        {
            if (!visit(visit, field.type, 0))
            {
                return false;
            }
        }
        const auto declaration =
            makeSimpleCRecordAbiReplay(*selectedRecords[index].snapshot, index, resolverFor(index));
        if (!declaration)
        {
            return false;
        }
        recordSource += *declaration;
        visiting[index] = 2;
        return true;
    };
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        if (!emitRecord(i, 0))
        {
            return {};
        }
    }
    CppSessionOptions options;
    options.language = CppLanguageMode::C;
    options.languageStandard = "c11";
    options.targetTriple = environment.targetTriple;
    options.targetCpu = environment.targetCpu;
    options.driverReferencePath = environment.driverReferencePath;
    options.resourceDirectory = environment.resourceDirectory;
    options.workingDirectory = environment.workingDirectory;
    options.input =
        CppBufferInput{"nsc-pointer-replay.c", recordSource + "typedef " + returnTypeSource + " (__attribute__((" +
                                                   std::string(regCall ? "regcall" : "sysv_abi") +
                                                   ")) *__nsc_replay_pointer)(" + parameterSource + ");\n"};
    auto opened = factory.open(std::move(options), {});
    auto* holder = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!holder || !*holder)
    {
        return {};
    }
    auto& session = **holder;
    const auto records = session.recordsSnapshotShared();
    const auto aliases = session.typeAliasesSnapshotShared();
    if (!records || !aliases)
    {
        return {};
    }
    const auto findRecord = replayLookup(*records,
                                         [](const auto& item) -> std::string_view
                                         {
                                             return item.name;
                                         });
    for (std::size_t index = 0; index < selectedRecords.size(); ++index)
    {
        const auto tag = index == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(index);
        const auto replayRecord = findRecord(tag);
        if (replayRecord == records->end() ||
            !matchesSimpleCRecordAbiReplay(*selectedRecords[index].snapshot, *replayRecord, index, resolverFor(index)))
        {
            return {};
        }
    }
    const auto replayAlias = std::find_if(aliases->begin(), aliases->end(),
                                          [](const auto& value)
                                          {
                                              return value.name == "__nsc_replay_pointer";
                                          });
    if (replayAlias == aliases->end())
    {
        return {};
    }
    auto plan = session.cFunctionPointerAbiPlan(replayAlias->name, replayAlias->underlyingType.canonicalSpelling);
    const std::string_view expectedSymbol = regCall ? "__regcall3____nsc_pointer_abi_probe" : "__nsc_pointer_abi_probe";
    if (!plan || plan->symbol != expectedSymbol || plan->callingConvention != (regCall ? 92U : 78U) || plan->variadic ||
        !plan->targetTriple.starts_with("x86_64-pc-windows-msvc") || !plan->dataLayout.starts_with("e-") ||
        plan->logicalParameters.size() != signature.parameterTypes.size())
    {
        return {};
    }
    // Records passed only directly as integers or indirectly, without expansion.
    const bool regCallPlainRecords =
        regCall && abi_plan::isRegCallWin64NonExpandedRecordsPlan(*plan, signature, expectedSymbol);
    if (regCall && !regCallPlainRecords &&
        (!((returnRecord && signature.returnType.sizeBits && signature.returnType.alignmentBits &&
            (abi_plan::isRegCallWin64RecordRoundTrip(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                     *signature.returnType.alignmentBits / 8) ||
             abi_plan::isRegCallWin64FloatRecordInterleaved(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                            *signature.returnType.alignmentBits / 8) ||
             (abi_plan::isRegCallWin64DoubleRecordInterleaved(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                              *signature.returnType.alignmentBits / 8) ||
              abi_plan::isRegCallWin64HomogeneousRecordReturn(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                              *signature.returnType.alignmentBits / 8)) ||
             abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                 *plan, expectedSymbol, *signature.returnType.sizeBits / 8, *signature.returnType.alignmentBits / 8) ||
             abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(*plan, expectedSymbol,
                                                                         *signature.returnType.sizeBits / 8,
                                                                         *signature.returnType.alignmentBits / 8))) ||
           (returnInteger &&
            (abi_plan::isRegCallWin64FloatRecordsReturningInt(*plan, expectedSymbol) ||
             abi_plan::isRegCallWin64IndirectRecordsReturningInt(*plan, expectedSymbol)) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnNarrow && abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*plan, expectedSymbol) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnBool && abi_plan::isRegCallWin64FloatRecordsReturningBool(*plan, expectedSymbol) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnInt64 && abi_plan::isRegCallWin64FloatRecordsReturningInt64(*plan, expectedSymbol) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnPointer && abi_plan::isRegCallWin64FloatRecordsReturningPointer(*plan, expectedSymbol) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnDouble &&
            (abi_plan::isRegCallWin64FloatRecordsReturningDouble(*plan, expectedSymbol) ||
             abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*plan, expectedSymbol)) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnFloat && abi_plan::isRegCallWin64FloatRecordsReturningFloat(*plan, expectedSymbol) &&
            abi_plan::regCallFloatRecordScalarMatches(plan->physicalReturn, signature.returnType)) ||
           (returnVoid && (abi_plan::isRegCallWin64FloatRecordsReturningVoid(*plan, expectedSymbol) ||
                           abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*plan, expectedSymbol)))) ||
         ((abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64IndirectRecordsReturningInt(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64FloatRecordsReturningFloat(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64FloatRecordsReturningInt64(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64FloatRecordsReturningBool(*plan, expectedSymbol) ||
           abi_plan::isRegCallWin64FloatRecordsReturningPointer(*plan, expectedSymbol) ||
           (returnRecord && signature.returnType.sizeBits && signature.returnType.alignmentBits &&
            (abi_plan::isRegCallWin64DoubleRecordInterleaved(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                             *signature.returnType.alignmentBits / 8) ||
             abi_plan::isRegCallWin64HomogeneousRecordReturn(*plan, expectedSymbol, *signature.returnType.sizeBits / 8,
                                                             *signature.returnType.alignmentBits / 8))) ||
           std::any_of(plan->logicalParameters.begin(), plan->logicalParameters.end(),
                       [](const auto& logical)
                       {
                           return logical.passing == abi_plan::Passing::Expand;
                       })) &&
          !abi_plan::regCallFloatRecordArgumentsMatch(*plan, signature.returnType, signature.parameterTypes, true,
                                                      true))))
    {
        return {};
    }
    return std::make_shared<const abi_plan::Plan>(std::move(*plan));
}

std::shared_ptr<const abi_plan::VariadicCallPlan> planPrecompiledCppVariadicFunctionPointerForAlias(
    const compilation::ProjectGraph& graph, std::span<const frontend::PrecompiledSyntaxModule> modules,
    const frontend::ProjectNameLookup& lookup, const frontend::CppImportedTypeAlias& alias,
    std::string_view resolvedTypeKey, std::span<const std::string> optionalTypeKeys,
    const CppProjectSessionEnvironment& environment, CppInteropSessionFactory& factory)
{
    if (!alias.fromPrecompiledCatalog || alias.projectOrdinal >= graph.projects().size() ||
        alias.targetTriple != "x86_64-pc-windows-msvc" || environment.targetTriple != alias.targetTriple ||
        alias.projectFile != graph.projects()[alias.projectOrdinal].projectFile() || !alias.declaration.clangUsr ||
        alias.declaration.clangUsr->empty() || optionalTypeKeys.empty() || optionalTypeKeys.size() > 1024)
    {
        return {};
    }
    const auto& moduleName = graph.projects()[alias.projectOrdinal].moduleName();
    const auto mapped =
        projectCppStoredFunctionPointer(alias.declaration.underlyingType, alias.projectOrdinal, moduleName, &lookup);
    if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
    {
        return {};
    }
    const auto& pointer = alias.declaration.underlyingType;
    if (pointer.kind != CppTypeKind::Pointer || pointer.isConst || pointer.isVolatile || pointer.isRestrict ||
        pointer.sizeBits != 64 || pointer.alignmentBits != 64 || !pointer.element ||
        pointer.element->kind != CppTypeKind::Function || !pointer.element->function)
    {
        return {};
    }
    const auto& signature = *pointer.element->function;
    const auto isInt = [](const CppType& type)
    {
        return type.kind == CppTypeKind::SignedInteger && type.canonicalSpelling == "int" && !type.isConst &&
               !type.isVolatile && !type.isRestrict;
    };
    const bool returnDouble = signature.returnType.kind == CppTypeKind::Floating &&
                              signature.returnType.canonicalSpelling == "double" && !signature.returnType.isConst &&
                              !signature.returnType.isVolatile && !signature.returnType.isRestrict;
    const bool returnFloat = signature.returnType.kind == CppTypeKind::Floating &&
                             signature.returnType.canonicalSpelling == "float" && signature.returnType.sizeBits == 32 &&
                             signature.returnType.alignmentBits == 32 && !signature.returnType.isConst &&
                             !signature.returnType.isVolatile && !signature.returnType.isRestrict;
    const bool returnLong = signature.returnType.kind == CppTypeKind::SignedInteger &&
                            signature.returnType.canonicalSpelling == "long long" &&
                            signature.returnType.sizeBits == 64 && signature.returnType.alignmentBits == 64 &&
                            !signature.returnType.isConst && !signature.returnType.isVolatile &&
                            !signature.returnType.isRestrict;
    const bool returnSbyte = signature.returnType.kind == CppTypeKind::SignedInteger &&
                             signature.returnType.canonicalSpelling == "signed char" &&
                             signature.returnType.sizeBits == 8 && signature.returnType.alignmentBits == 8 &&
                             !signature.returnType.isConst && !signature.returnType.isVolatile &&
                             !signature.returnType.isRestrict;
    const bool returnShort = signature.returnType.kind == CppTypeKind::SignedInteger &&
                             signature.returnType.canonicalSpelling == "short" && signature.returnType.sizeBits == 16 &&
                             signature.returnType.alignmentBits == 16 && !signature.returnType.isConst &&
                             !signature.returnType.isVolatile && !signature.returnType.isRestrict;
    const bool returnByte = signature.returnType.kind == CppTypeKind::UnsignedInteger &&
                            signature.returnType.canonicalSpelling == "unsigned char" &&
                            signature.returnType.sizeBits == 8 && signature.returnType.alignmentBits == 8 &&
                            !signature.returnType.isConst && !signature.returnType.isVolatile &&
                            !signature.returnType.isRestrict;
    const bool returnUshort = signature.returnType.kind == CppTypeKind::UnsignedInteger &&
                              signature.returnType.canonicalSpelling == "unsigned short" &&
                              signature.returnType.sizeBits == 16 && signature.returnType.alignmentBits == 16 &&
                              !signature.returnType.isConst && !signature.returnType.isVolatile &&
                              !signature.returnType.isRestrict;
    const bool returnUint = signature.returnType.kind == CppTypeKind::UnsignedInteger &&
                            signature.returnType.canonicalSpelling == "unsigned int" &&
                            signature.returnType.sizeBits == 32 && signature.returnType.alignmentBits == 32 &&
                            !signature.returnType.isConst && !signature.returnType.isVolatile &&
                            !signature.returnType.isRestrict;
    const bool returnUlong = signature.returnType.kind == CppTypeKind::UnsignedInteger &&
                             signature.returnType.canonicalSpelling == "unsigned long long" &&
                             signature.returnType.sizeBits == 64 && signature.returnType.alignmentBits == 64 &&
                             !signature.returnType.isConst && !signature.returnType.isVolatile &&
                             !signature.returnType.isRestrict;
    const bool returnVoid = signature.returnType.kind == CppTypeKind::Void &&
                            signature.returnType.canonicalSpelling == "void" && !signature.returnType.isConst &&
                            !signature.returnType.isVolatile && !signature.returnType.isRestrict;
    const bool returnPointer =
        signature.returnType.kind == CppTypeKind::Pointer && signature.returnType.canonicalSpelling == "int *" &&
        signature.returnType.sizeBits == 64 && signature.returnType.alignmentBits == 64 &&
        !signature.returnType.isConst && !signature.returnType.isVolatile && !signature.returnType.isRestrict &&
        signature.returnType.element && isInt(*signature.returnType.element);
    if (!signature.hasPrototype || !signature.variadic || signature.callingConvention != "sysv_abi" ||
        (!isInt(signature.returnType) && !returnDouble && !returnFloat && !returnLong && !returnSbyte && !returnShort &&
         !returnByte && !returnUshort && !returnVoid && !returnPointer && !returnUint && !returnUlong) ||
        signature.parameterTypes.empty() || signature.parameterTypes.size() > 1024)
    {
        return {};
    }

    struct ReplayRecord
    {
        std::string identity;
        const frontend::CppImportedTypeDeclaration* imported;
        std::optional<CppCRecordSnapshot> snapshot;
    };

    struct ReplayEnum
    {
        std::string identity;
        const frontend::CppImportedTypeDeclaration* imported;
        std::optional<CppCEnumSnapshot> snapshot;
    };

    std::vector<ReplayRecord> selectedRecords;
    std::unordered_map<std::string, std::size_t> recordOrdinals;
    std::vector<ReplayEnum> selectedEnums;
    std::unordered_map<std::string, std::size_t> enumOrdinals;
    bool replayCpp = false;
    std::vector<std::optional<std::size_t>> recordForArgument;
    std::vector<std::optional<std::size_t>> enumForArgument;
    for (const auto& key : optionalTypeKeys)
    {
        if (key == "builtin:int" || key == "builtin:double" || key == "builtin:int*" || key == "builtin:long" ||
            key == "builtin:uint" || key == "builtin:ulong")
        {
            recordForArgument.push_back(std::nullopt);
            enumForArgument.push_back(std::nullopt);
            continue;
        }
        if (!key.starts_with("type:") || key.ends_with('*'))
        {
            return {};
        }
        const auto identity = std::string_view(key).substr(5);
        const auto ordinal = lookup.typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppEnum)
        {
            if (!imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->deferredImportError.empty() ||
                !imported->objectLayout || !imported->clangUsr || !imported->enumBase ||
                !imported->cppEnumScoped.value_or(false) || !imported->identity.containingTypes().empty())
            {
                return {};
            }
            replayCpp = true;
            const auto [position, inserted] = enumOrdinals.try_emplace(std::string(identity), selectedEnums.size());
            if (inserted)
            {
                selectedEnums.push_back({std::string(identity), imported, std::nullopt});
            }
            enumForArgument.push_back(position->second);
            recordForArgument.push_back(std::nullopt);
            continue;
        }
        enumForArgument.push_back(std::nullopt);
        if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete ||
            !imported->deferredImportError.empty() || !imported->objectLayout || !imported->clangUsr ||
            (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
             imported->origin != frontend::CppImportedTypeOrigin::CppRecord) ||
            (imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
             (!imported->cppValueTraits || !imported->cppValueOperations ||
              !cppRecordValueOperationsEligible(*imported->cppValueTraits, *imported->cppValueOperations))) ||
            (imported->origin == frontend::CppImportedTypeOrigin::CStruct &&
             !((imported->objectLayout->sizeBytes == 8 &&
                (imported->objectLayout->alignmentBytes == 4 || imported->objectLayout->alignmentBytes == 8)) ||
               (imported->objectLayout->sizeBytes == 12 && imported->objectLayout->alignmentBytes == 4) ||
               (imported->objectLayout->sizeBytes == 16 && imported->objectLayout->alignmentBytes == 8) ||
               (imported->objectLayout->sizeBytes == 20 && imported->objectLayout->alignmentBytes == 4))))
        {
            return {};
        }
        if (imported->origin == frontend::CppImportedTypeOrigin::CppRecord)
        {
            replayCpp = true;
        }
        const auto [position, inserted] = recordOrdinals.try_emplace(std::string(identity), selectedRecords.size());
        if (inserted)
        {
            selectedRecords.push_back({std::string(identity), imported, std::nullopt});
        }
        recordForArgument.push_back(position->second);
    }
    if (selectedRecords.empty() && selectedEnums.empty())
    {
        return {};
    }
    if (replayCpp && std::any_of(selectedRecords.begin(), selectedRecords.end(),
                                 [](const auto& item)
                                 {
                                     return item.imported->origin != frontend::CppImportedTypeOrigin::CppRecord;
                                 }))
    {
        return {};
    }
    for (const auto& type : signature.parameterTypes)
    {
        if (type.kind != CppTypeKind::Record)
        {
            continue;
        }
        if (type.isConst || type.isVolatile || type.isRestrict || !type.sizeBits || !type.alignmentBits ||
            !type.recordIdentity || !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty() ||
            type.recordIdentity->anonymousContext || type.recordIdentity->specializationContext ||
            !type.recordIdentity->namespaceSegments.empty() || !type.recordIdentity->containingRecords.empty() ||
            type.canonicalSpelling != "struct " + type.recordIdentity->name)
        {
            return {};
        }
        const auto identity = projectCppRecordTypeIdentity(type, moduleName);
        if (!identity)
        {
            return {};
        }
        if (!recordOrdinals.try_emplace(identity->key(), selectedRecords.size()).second)
        {
            continue;
        }
        const auto ordinal = lookup.typeOrdinalForIdentity(identity->key());
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete ||
            !imported->deferredImportError.empty() || !imported->objectLayout ||
            imported->origin != frontend::CppImportedTypeOrigin::CStruct ||
            imported->clangUsr != type.recordIdentity->clangUsr ||
            imported->objectLayout->sizeBytes != *type.sizeBits / 8 ||
            imported->objectLayout->alignmentBytes != *type.alignmentBits / 8)
        {
            return {};
        }
        selectedRecords.push_back({identity->key(), imported, std::nullopt});
    }
    std::string fixedSource;
    for (const auto& type : signature.parameterTypes)
    {
        if (!fixedSource.empty())
        {
            fixedSource += ", ";
        }
        if (type.kind == CppTypeKind::Record)
        {
            if (type.isConst || type.isVolatile || type.isRestrict || !type.sizeBits || !type.alignmentBits ||
                !type.recordIdentity || !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty() ||
                type.recordIdentity->anonymousContext || type.recordIdentity->specializationContext ||
                !type.recordIdentity->namespaceSegments.empty() || !type.recordIdentity->containingRecords.empty() ||
                type.canonicalSpelling != "struct " + type.recordIdentity->name)
            {
                return {};
            }
            const auto identity = projectCppRecordTypeIdentity(type, moduleName);
            if (!identity)
            {
                return {};
            }
            const auto found = recordOrdinals.find(identity->key());
            if (found == recordOrdinals.end())
            {
                return {};
            }
            const auto index = found->second;
            const auto* imported = selectedRecords[index].imported;
            if (imported->clangUsr != type.recordIdentity->clangUsr ||
                imported->objectLayout->sizeBytes != *type.sizeBits / 8 ||
                imported->objectLayout->alignmentBytes != *type.alignmentBits / 8)
            {
                return {};
            }
            fixedSource += index == 0 ? "struct __nsc_abi_record" : "struct __nsc_abi_record_" + std::to_string(index);
            continue;
        }
        const bool fixedDouble = type.kind == CppTypeKind::Floating && type.canonicalSpelling == "double" &&
                                 !type.isConst && !type.isVolatile && !type.isRestrict;
        const bool fixedLong = type.kind == CppTypeKind::SignedInteger && type.canonicalSpelling == "long long" &&
                               type.sizeBits == 64 && type.alignmentBits == 64 && !type.isConst && !type.isVolatile &&
                               !type.isRestrict;
        const bool fixedUint = type.kind == CppTypeKind::UnsignedInteger && type.canonicalSpelling == "unsigned int" &&
                               type.sizeBits == 32 && type.alignmentBits == 32 && !type.isConst && !type.isVolatile &&
                               !type.isRestrict;
        const bool fixedUlong = type.kind == CppTypeKind::UnsignedInteger &&
                                type.canonicalSpelling == "unsigned long long" && type.sizeBits == 64 &&
                                type.alignmentBits == 64 && !type.isConst && !type.isVolatile && !type.isRestrict;
        const bool fixedPointer = type.kind == CppTypeKind::Pointer && type.canonicalSpelling == "int *" &&
                                  type.sizeBits == 64 && type.alignmentBits == 64 && !type.isConst &&
                                  !type.isVolatile && !type.isRestrict && type.element && isInt(*type.element);
        if (!isInt(type) && !fixedDouble && !fixedPointer && !fixedLong && !fixedUint && !fixedUlong)
        {
            return {};
        }
        fixedSource += fixedDouble    ? "double"
                       : fixedPointer ? "int *"
                       : fixedLong    ? "long long"
                       : fixedUint    ? "unsigned int"
                       : fixedUlong   ? "unsigned long long"
                                      : "int";
    }
    std::string error;
    std::vector<std::uint8_t> aliasType;
    if (!metadata_detail::encodeCDependencyType(pointer, aliasType, error))
    {
        return {};
    }
    std::optional<metadata_detail::CDependencyAliasSnapshot> selectedAlias;
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return {};
        }
        for (const auto& candidate : dependencies.aliases)
        {
            const auto& declaration = candidate.declaration;
            if (candidate.moduleName != moduleName || declaration.name != alias.declaration.name ||
                declaration.qualifiedName != alias.declaration.qualifiedName ||
                declaration.clangUsr != alias.declaration.clangUsr)
            {
                continue;
            }
            std::vector<std::uint8_t> encoded;
            if ((selectedAlias && selectedEnums.empty()) || candidate.referenceIdentity.empty() ||
                !metadata_detail::encodeCDependencyType(declaration.underlyingType, encoded, error) ||
                encoded != aliasType)
            {
                return {};
            }
            if (!selectedAlias)
            {
                selectedAlias = candidate;
            }
        }
        for (const auto& record : records)
        {
            const auto found = recordOrdinals.find(record.identityKey);
            if (found == recordOrdinals.end())
            {
                continue;
            }
            auto& selected = selectedRecords[found->second];
            if (selected.snapshot)
            {
                return {};
            }
            selected.snapshot = record;
        }
        for (const auto& enumeration : enums)
        {
            const auto found = enumOrdinals.find(enumeration.identityKey);
            if (found == enumOrdinals.end())
            {
                continue;
            }
            auto& selected = selectedEnums[found->second];
            if (selected.snapshot && (selected.snapshot->targetTriple != enumeration.targetTriple ||
                                      !equivalentScopedEnums(selected.snapshot->declaration, enumeration.declaration)))
            {
                return {};
            }
            if (!selected.snapshot)
            {
                selected.snapshot = enumeration;
            }
        }
    }
    if (!selectedAlias)
    {
        return {};
    }
    std::string recordSource;
    const auto identifier = [](std::string_view value)
    {
        const auto letter = [](char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        };
        return !value.empty() && letter(value.front()) &&
               std::all_of(value.begin(), value.end(),
                           [&](char c)
                           {
                               return letter(c) || (c >= '0' && c <= '9');
                           });
    };
    for (std::size_t index = 0; index < selectedEnums.size(); ++index)
    {
        const auto& selected = selectedEnums[index];
        if (!selected.snapshot)
        {
            return {};
        }
        const auto& snapshot = *selected.snapshot;
        const auto& item = snapshot.declaration;
        const auto* imported = selected.imported;
        if (snapshot.targetTriple != environment.targetTriple || !scopedEnumRepresentationMatches(item, *imported) ||
            item.name != imported->identity.name() || !identifier(item.name))
        {
            return {};
        }
        const auto& base = item.underlyingType->canonicalSpelling;
        if ((item.underlyingType->kind != CppTypeKind::SignedInteger &&
             item.underlyingType->kind != CppTypeKind::UnsignedInteger) ||
            (base != "signed char" && base != "unsigned char" && base != "short" && base != "unsigned short" &&
             base != "int" && base != "unsigned int" && base != "long" && base != "unsigned long" &&
             base != "long long" && base != "unsigned long long"))
        {
            return {};
        }
        std::string qualified, open, close;
        for (const auto& segment : imported->identity.namespaceSegments())
        {
            if (!identifier(segment))
            {
                return {};
            }
            qualified += segment + "::";
            open += "namespace " + segment + " { ";
            close += " }";
        }
        qualified += item.name;
        if (qualified != item.qualifiedName)
        {
            return {};
        }
        recordSource += open + "enum class " + item.name + " : " + base + " {};" + close + "\n";
        recordSource += "void __nsc_replay_enum_" + std::to_string(index) + "(" + qualified + ");\n";
    }
    for (std::size_t index = 0; index < selectedRecords.size(); ++index)
    {
        const auto& selected = selectedRecords[index];
        if (!selected.snapshot)
        {
            return {};
        }
        const auto& record = *selected.snapshot;
        const auto* imported = selected.imported;
        if (!record.plainReplaySyntax || record.moduleName != moduleName ||
            record.namespaceSegments != imported->identity.namespaceSegments() || !record.containingRecords.empty() ||
            record.clangUsr != imported->clangUsr || record.name != imported->identity.name() ||
            record.kind != CppRecordKind::Struct || !record.sizeBits || !record.alignmentBits ||
            *record.sizeBits != imported->objectLayout->sizeBytes * 8 ||
            *record.alignmentBits != imported->objectLayout->alignmentBytes * 8)
        {
            return {};
        }
        if (replayCpp)
        {
            if (!record.cppValueObservation || !imported->cppValueTraits || !imported->cppValueOperations ||
                record.cppValueObservation->traits != *imported->cppValueTraits ||
                record.cppValueObservation->operations.clangUsr != imported->clangUsr ||
                !cppRecordValueOperationsEligible(*imported->cppValueTraits, *imported->cppValueOperations))
            {
                return {};
            }
        }
        else if (record.sizeBits == 64 && record.alignmentBits == 64 && record.fields.size() == 1)
        {
            const auto& field = record.fields[0];
            if (field.bitWidth || field.type.kind != CppTypeKind::Floating ||
                field.type.canonicalSpelling != "double" || field.offsetBits != 0)
            {
                return {};
            }
        }
        else if (record.sizeBits == 128 && record.alignmentBits == 64 && record.fields.size() == 2)
        {
            const auto& first = record.fields[0];
            const auto& second = record.fields[1];
            if (first.bitWidth || first.type.kind != CppTypeKind::Floating ||
                first.type.canonicalSpelling != "double" || first.offsetBits != 0 || second.bitWidth ||
                !isInt(second.type) || second.offsetBits != 64)
            {
                return {};
            }
        }
        else if (record.alignmentBits == 32 && ((record.sizeBits == 64 && record.fields.size() == 2) ||
                                                (record.sizeBits == 96 && record.fields.size() == 3) ||
                                                (record.sizeBits == 160 && record.fields.size() == 5)))
        {
            for (std::size_t i = 0; i < record.fields.size(); ++i)
            {
                if (record.fields[i].bitWidth || !isInt(record.fields[i].type) || record.fields[i].offsetBits != i * 32)
                {
                    return {};
                }
            }
        }
        else
        {
            return {};
        }
        const auto declaration = makeSimpleCRecordAbiReplay(record, index);
        if (!declaration)
        {
            return {};
        }
        recordSource += *declaration;
        const auto tag = index == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(index);
        recordSource += "void __nsc_replay_type_" + std::to_string(index) + "(struct " + tag + ");\n";
    }
    CppSessionOptions options;
    options.language = replayCpp ? CppLanguageMode::Cpp : CppLanguageMode::C;
    options.languageStandard = replayCpp ? "c++20" : "c11";
    options.targetTriple = environment.targetTriple;
    options.targetCpu = environment.targetCpu;
    options.driverReferencePath = environment.driverReferencePath;
    options.resourceDirectory = environment.resourceDirectory;
    options.workingDirectory = environment.workingDirectory;
    options.input =
        CppBufferInput{replayCpp ? "nsc-variadic-pointer-replay.cpp" : "nsc-variadic-pointer-replay.c",
                       recordSource +
                           "void __nsc_replay_int(int);\n"
                           "void __nsc_replay_uint(unsigned int);\n"
                           "void __nsc_replay_long(long long);\n"
                           "void __nsc_replay_ulong(unsigned long long);\n"
                           "void __nsc_replay_double(double);\n"
                           "void __nsc_replay_int_pointer(int *);\n"
                           "typedef " +
                           std::string(returnDouble    ? "double"
                                       : returnFloat   ? "float"
                                       : returnLong    ? "long long"
                                       : returnSbyte   ? "signed char"
                                       : returnShort   ? "short"
                                       : returnByte    ? "unsigned char"
                                       : returnUshort  ? "unsigned short"
                                       : returnVoid    ? "void"
                                       : returnPointer ? "int *"
                                       : returnUint    ? "unsigned int"
                                       : returnUlong   ? "unsigned long long"
                                                       : "int") +
                           " (__attribute__((sysv_abi)) *__nsc_replay_pointer)(" + fixedSource + ", ...);\n"};
    auto opened = factory.open(std::move(options), {});
    auto* holder = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!holder || !*holder)
    {
        return {};
    }
    auto& session = **holder;
    const auto records = session.recordsSnapshotShared();
    const auto enums = session.enumsSnapshotShared();
    const auto functions = session.freeFunctionsSnapshotShared();
    const auto aliases = session.typeAliasesSnapshotShared();
    if (!records || !enums || !functions || !aliases)
    {
        return {};
    }
    const auto findRecord = replayLookup(*records,
                                         [](const auto& item) -> std::string_view
                                         {
                                             return item.name;
                                         });
    const auto findEnum = replayLookup(*enums,
                                       [](const auto& item) -> std::string_view
                                       {
                                           return item.qualifiedName;
                                       });
    const auto findFunction = replayLookup(*functions,
                                           [](const auto& item) -> std::string_view
                                           {
                                               return item.name;
                                           });
    std::vector<CppType> replayEnums;
    for (std::size_t index = 0; index < selectedEnums.size(); ++index)
    {
        const auto& original = selectedEnums[index].snapshot->declaration;
        const auto observed = findEnum(original.qualifiedName);
        const auto helper = findFunction("__nsc_replay_enum_" + std::to_string(index));
        if (observed == enums->end() || !observed->scoped || observed->clangUsr != original.clangUsr ||
            observed->sizeBits != original.sizeBits || observed->alignmentBits != original.alignmentBits ||
            !observed->underlyingType ||
            observed->underlyingType->canonicalSpelling != original.underlyingType->canonicalSpelling ||
            helper == functions->end() || helper->parameters.size() != 1)
        {
            return {};
        }
        replayEnums.push_back(helper->parameters[0].type);
    }
    const auto replayAlias = std::find_if(aliases->begin(), aliases->end(),
                                          [](const auto& value)
                                          {
                                              return value.name == "__nsc_replay_pointer";
                                          });
    if (replayAlias == aliases->end())
    {
        return {};
    }
    std::vector<CppType> replayTypes;
    for (std::size_t index = 0; index < selectedRecords.size(); ++index)
    {
        const auto tag = index == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(index);
        const auto replayRecord = findRecord(tag);
        const auto helper = findFunction("__nsc_replay_type_" + std::to_string(index));
        if (replayRecord == records->end() ||
            !matchesSimpleCRecordAbiReplay(*selectedRecords[index].snapshot, *replayRecord, index, {}, replayCpp) ||
            helper == functions->end() || helper->parameters.size() != 1)
        {
            return {};
        }
        replayTypes.push_back(helper->parameters[0].type);
    }
    std::vector<CppType> arguments;
    if (!replayAlias->underlyingType.element || !replayAlias->underlyingType.element->function ||
        replayAlias->underlyingType.element->function->parameterTypes.size() != signature.parameterTypes.size())
    {
        return {};
    }
    const auto doubleHelper = findFunction("__nsc_replay_double");
    if (doubleHelper == functions->end() || doubleHelper->parameters.size() != 1 ||
        doubleHelper->parameters[0].type.kind != CppTypeKind::Floating ||
        doubleHelper->parameters[0].type.canonicalSpelling != "double")
    {
        return {};
    }
    const auto intHelper = findFunction("__nsc_replay_int");
    if (intHelper == functions->end() || intHelper->parameters.size() != 1 || !isInt(intHelper->parameters[0].type))
    {
        return {};
    }
    const auto uintHelper = findFunction("__nsc_replay_uint");
    if (uintHelper == functions->end() || uintHelper->parameters.size() != 1 ||
        uintHelper->parameters[0].type.kind != CppTypeKind::UnsignedInteger ||
        uintHelper->parameters[0].type.canonicalSpelling != "unsigned int")
    {
        return {};
    }
    const auto longHelper = findFunction("__nsc_replay_long");
    if (longHelper == functions->end() || longHelper->parameters.size() != 1 ||
        longHelper->parameters[0].type.kind != CppTypeKind::SignedInteger ||
        longHelper->parameters[0].type.canonicalSpelling != "long long")
    {
        return {};
    }
    const auto ulongHelper = findFunction("__nsc_replay_ulong");
    if (ulongHelper == functions->end() || ulongHelper->parameters.size() != 1 ||
        ulongHelper->parameters[0].type.kind != CppTypeKind::UnsignedInteger ||
        ulongHelper->parameters[0].type.canonicalSpelling != "unsigned long long")
    {
        return {};
    }
    const auto pointerHelper = findFunction("__nsc_replay_int_pointer");
    if (pointerHelper == functions->end() || pointerHelper->parameters.size() != 1 ||
        pointerHelper->parameters[0].type.kind != CppTypeKind::Pointer ||
        pointerHelper->parameters[0].type.canonicalSpelling != "int *")
    {
        return {};
    }
    for (std::size_t i = 0; i < recordForArgument.size(); ++i)
    {
        arguments.push_back(recordForArgument[i]                      ? replayTypes[*recordForArgument[i]]
                            : enumForArgument[i]                      ? replayEnums[*enumForArgument[i]]
                            : optionalTypeKeys[i] == "builtin:int"    ? intHelper->parameters[0].type
                            : optionalTypeKeys[i] == "builtin:uint"   ? uintHelper->parameters[0].type
                            : optionalTypeKeys[i] == "builtin:long"   ? longHelper->parameters[0].type
                            : optionalTypeKeys[i] == "builtin:ulong"  ? ulongHelper->parameters[0].type
                            : optionalTypeKeys[i] == "builtin:double" ? doubleHelper->parameters[0].type
                                                                      : pointerHelper->parameters[0].type);
    }
    auto plan = session.cVariadicFunctionPointerCallAbiPlan(replayAlias->name,
                                                            replayAlias->underlyingType.canonicalSpelling, arguments);
    if (!plan ||
        !validateCppVariadicSysVCallPlan(*plan, "__nsc_variadic_pointer_abi_probe", signature.parameterTypes.size()))
    {
        return {};
    }
    return std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*plan));
}

std::optional<abi_plan::VariadicCallPlan>
reconcileCppVariadicCallAbiPlan(const CppInteropSession& functionSession, std::string_view name,
                                std::string_view canonicalType, std::span<const CppVariadicArgumentOrigin> arguments)
{
    if (functionSession.state() != CppSessionState::Ready)
    {
        return std::nullopt;
    }
    std::vector<CppType> types;
    types.reserve(arguments.size());
    for (const auto& argument : arguments)
    {
        if (!variadicRecordOriginMatches(functionSession, argument.origin, argument.type, 0, true))
        {
            return std::nullopt;
        }
        types.push_back(argument.type);
    }
    auto plan = functionSession.cVariadicCallAbiPlan(name, canonicalType, types);
    if (!plan)
    {
        return std::nullopt;
    }
    const auto functions = functionSession.freeFunctionsSnapshotShared();
    if (!functions)
    {
        return std::nullopt;
    }
    const CppFunctionDeclaration* match = nullptr;
    for (const auto& function : *functions)
    {
        if (function.name == name && function.canonicalFunctionType == canonicalType && function.variadic &&
            function.externalSymbol && *function.externalSymbol == plan->symbol)
        {
            if (match)
            {
                return std::nullopt;
            }
            match = &function;
        }
    }
    if (!match || !validateCppVariadicSysVCallPlan(*plan, *match->externalSymbol, match->parameters.size()))
    {
        return std::nullopt;
    }
    return plan;
}

std::optional<abi_plan::VariadicCallPlan>
reconcileCppVariadicFunctionPointerCallAbiPlan(const CppInteropSession& aliasSession, std::string_view name,
                                               const CppType& expectedPointer,
                                               std::span<const CppVariadicArgumentOrigin> arguments)
{
    if (aliasSession.state() != CppSessionState::Ready ||
        aliasSession.optionsSnapshot().targetTriple != "x86_64-pc-windows-msvc" || name.empty() ||
        expectedPointer.kind != CppTypeKind::Pointer || expectedPointer.canonicalSpelling.empty() ||
        expectedPointer.isConst || expectedPointer.isVolatile || expectedPointer.isRestrict ||
        !expectedPointer.element || expectedPointer.element->kind != CppTypeKind::Function ||
        !expectedPointer.element->function || arguments.size() > 1024)
    {
        return std::nullopt;
    }
    const auto aliases = aliasSession.typeAliasesSnapshotShared();
    if (!aliases)
    {
        return std::nullopt;
    }
    const CppType* observed = nullptr;
    for (const auto& alias : *aliases)
    {
        if (alias.qualifiedName == name && alias.underlyingType.canonicalSpelling == expectedPointer.canonicalSpelling)
        {
            if (observed)
            {
                return std::nullopt;
            }
            observed = &alias.underlyingType;
        }
    }
    if (!observed || observed->kind != CppTypeKind::Pointer || !observed->element ||
        observed->element->kind != CppTypeKind::Function || !observed->element->function ||
        observed->sizeBits != expectedPointer.sizeBits || observed->alignmentBits != expectedPointer.alignmentBits ||
        observed->isConst != expectedPointer.isConst || observed->isVolatile != expectedPointer.isVolatile ||
        observed->isRestrict != expectedPointer.isRestrict ||
        observed->element->canonicalSpelling != expectedPointer.element->canonicalSpelling ||
        observed->element->isConst != expectedPointer.element->isConst ||
        observed->element->isVolatile != expectedPointer.element->isVolatile ||
        observed->element->isRestrict != expectedPointer.element->isRestrict)
    {
        return std::nullopt;
    }
    const auto& signature = *observed->element->function;
    const auto& expectedSignature = *expectedPointer.element->function;
    if (signature.callingConvention != "sysv_abi" || !signature.hasPrototype || !signature.variadic ||
        expectedSignature.callingConvention != signature.callingConvention ||
        expectedSignature.hasPrototype != signature.hasPrototype || expectedSignature.variadic != signature.variadic ||
        expectedSignature.parameterTypes.size() != signature.parameterTypes.size() ||
        !sameVariadicType(signature.returnType, expectedSignature.returnType, 1) ||
        !variadicRecordOriginMatches(aliasSession, &aliasSession, signature.returnType, 0, true))
    {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < signature.parameterTypes.size(); ++i)
    {
        if (!sameVariadicType(signature.parameterTypes[i], expectedSignature.parameterTypes[i], 1) ||
            !variadicRecordOriginMatches(aliasSession, &aliasSession, signature.parameterTypes[i], 0, true))
        {
            return std::nullopt;
        }
    }
    std::vector<CppType> types;
    types.reserve(arguments.size());
    for (const auto& argument : arguments)
    {
        if (!variadicRecordOriginMatches(aliasSession, argument.origin, argument.type, 0, true))
        {
            return std::nullopt;
        }
        types.push_back(argument.type);
    }
    auto plan = aliasSession.cVariadicFunctionPointerCallAbiPlan(name, expectedPointer.canonicalSpelling, types);
    if (!plan ||
        !validateCppVariadicSysVCallPlan(*plan, "__nsc_variadic_pointer_abi_probe", signature.parameterTypes.size()))
    {
        return std::nullopt;
    }
    return plan;
}

namespace
{
std::optional<std::vector<CppVariadicArgumentOrigin>>
resolveVariadicArgumentOrigins(const compilation::ProjectGraph& graph, std::span<const CppProjectSessions> projects,
                               const frontend::ProjectNameLookup& lookup, std::span<const std::string> optionalTypeKeys)
{
    std::vector<CppVariadicArgumentOrigin> arguments;
    arguments.reserve(optionalTypeKeys.size());
    for (const auto& key : optionalTypeKeys)
    {
        CppType type;
        if (auto simple = simpleVariadicType(key))
        {
            type = std::move(*simple);
        }
        else if (key.starts_with("type:"))
        {
            const bool pointer = key.ends_with('*');
            const auto identity = std::string_view(key).substr(5, key.size() - 5 - (pointer ? 1 : 0));
            if (identity.empty() || identity.ends_with('*'))
            {
                return {};
            }
            const auto ordinal = lookup.typeOrdinalForIdentity(identity);
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppEnum)
            {
                if (pointer || imported->fromPrecompiledCatalog || imported->isIncomplete ||
                    !imported->deferredImportError.empty() || !imported->clangUsr || !imported->objectLayout ||
                    !imported->enumBase || !imported->cppEnumScoped.value_or(false) ||
                    imported->projectOrdinal >= graph.projects().size() ||
                    !imported->identity.containingTypes().empty())
                {
                    return {};
                }
                std::string qualified;
                for (const auto& segment : imported->identity.namespaceSegments())
                {
                    qualified += segment + "::";
                }
                qualified += imported->identity.name();
                const auto& originFile = graph.projects()[imported->projectOrdinal].projectFile();
                const CppInteropSession* origin = nullptr;
                std::optional<CppEnumDeclaration> observed;
                for (const auto& group : projects)
                {
                    if (group.projectFile != originFile)
                    {
                        continue;
                    }
                    for (const auto& candidate : group.sessions)
                    {
                        if (!candidate || candidate->state() != CppSessionState::Ready ||
                            candidate->optionsSnapshot().language != CppLanguageMode::Cpp)
                        {
                            continue;
                        }
                        const auto enums = candidate->enumsSnapshotShared();
                        if (!enums)
                        {
                            return {};
                        }
                        for (const auto& enumeration : *enums)
                        {
                            if (enumeration.clangUsr != imported->clangUsr || enumeration.qualifiedName != qualified)
                            {
                                continue;
                            }
                            if (!scopedEnumRepresentationMatches(enumeration, *imported) ||
                                (observed && !equivalentScopedEnums(*observed, enumeration)))
                            {
                                return {};
                            }
                            if (!origin)
                            {
                                origin = candidate.get();
                                observed = enumeration;
                            }
                        }
                    }
                }
                if (!origin || !observed)
                {
                    return {};
                }
                type.kind = CppTypeKind::Enumeration;
                type.canonicalSpelling = "enum " + qualified;
                type.sizeBits = observed->sizeBits;
                type.alignmentBits = observed->alignmentBits;
                type.enumIdentity =
                    CppEnumTypeIdentity{observed->name, observed->qualifiedName, false, observed->clangUsr};
                type.enumUnderlying = std::make_shared<const CppType>(*observed->underlyingType);
                arguments.push_back({std::move(type), origin});
                continue;
            }
            if (!imported || imported->fromPrecompiledCatalog || imported->isIncomplete ||
                !imported->deferredImportError.empty() || !imported->clangUsr || !imported->objectLayout ||
                imported->projectOrdinal >= graph.projects().size() ||
                (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                 imported->origin != frontend::CppImportedTypeOrigin::CUnion &&
                 imported->origin != frontend::CppImportedTypeOrigin::CppRecord) ||
                (imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                 (!imported->cppValueTraits || !imported->cppValueTraits->triviallyCopyable ||
                  !imported->cppValueTraits->standardLayout || !imported->cppValueTraits->trivialDestructor ||
                  imported->cppValueTraits->hasNonLiteralOrVolatileFieldsOrBases)) ||
                (imported->origin != frontend::CppImportedTypeOrigin::CppRecord &&
                 !imported->identity.namespaceSegments().empty()) ||
                !imported->identity.containingTypes().empty() || imported->objectLayout->sizeBytes > UINT64_MAX / 8 ||
                imported->objectLayout->alignmentBytes > UINT64_MAX / 8)
            {
                return {};
            }
            const auto& originFile = graph.projects()[imported->projectOrdinal].projectFile();
            const CppInteropSession* origin = nullptr;
            std::optional<CppRecordDeclaration> observed;
            for (const auto& group : projects)
            {
                if (group.projectFile != originFile)
                {
                    continue;
                }
                for (const auto& candidate : group.sessions)
                {
                    if (!candidate || candidate->state() != CppSessionState::Ready)
                    {
                        return {};
                    }
                    if (candidate->optionsSnapshot().language !=
                        (imported->origin == frontend::CppImportedTypeOrigin::CppRecord ? CppLanguageMode::Cpp
                                                                                        : CppLanguageMode::C))
                    {
                        continue;
                    }
                    const auto records = candidate->recordsSnapshotShared();
                    if (!records)
                    {
                        return {};
                    }
                    for (const auto& record : *records)
                    {
                        if (record.clangUsr != imported->clangUsr || record.name != imported->identity.name())
                        {
                            continue;
                        }
                        if (!record.complete)
                        {
                            continue;
                        }
                        const auto expectedKind = imported->origin != frontend::CppImportedTypeOrigin::CUnion
                                                      ? CppRecordKind::Struct
                                                      : CppRecordKind::Union;
                        if (record.isCxx != (imported->origin == frontend::CppImportedTypeOrigin::CppRecord) ||
                            record.kind != expectedKind || record.anonymousContext ||
                            record.namespaceSegments != imported->identity.namespaceSegments() ||
                            !record.containingRecords.empty() ||
                            record.sizeBits != std::optional<std::uint64_t>(imported->objectLayout->sizeBytes * 8) ||
                            record.alignmentBits !=
                                std::optional<std::uint64_t>(imported->objectLayout->alignmentBytes * 8))
                        {
                            return {};
                        }
                        if (origin && origin != candidate.get())
                        {
                            // AB0 T196: the index of either side first, the comparison that materializes Clang last.
                            const auto equivalent =
                                structurallyEquivalentRecordIndexFirst(*origin, *candidate, record.qualifiedName);
                            if (!equivalent || !*equivalent)
                            {
                                return {};
                            }
                        }
                        else if (origin)
                        {
                            return {};
                        }
                        origin = candidate.get();
                        observed = record;
                    }
                }
            }
            if (!origin || !observed)
            {
                return {};
            }
            type.kind = CppTypeKind::Record;
            type.canonicalSpelling =
                (observed->kind == CppRecordKind::Struct ? "struct " : "union ") + observed->qualifiedName;
            type.sizeBits = observed->sizeBits;
            type.alignmentBits = observed->alignmentBits;
            type.recordIdentity.emplace();
            type.recordIdentity->name = observed->name;
            type.recordIdentity->namespaceSegments = observed->namespaceSegments;
            type.recordIdentity->clangUsr = observed->clangUsr;
            if (pointer)
            {
                CppType wrapped;
                wrapped.kind = CppTypeKind::Pointer;
                wrapped.canonicalSpelling = type.canonicalSpelling + " *";
                wrapped.sizeBits = wrapped.alignmentBits = 64;
                wrapped.element = std::make_shared<const CppType>(std::move(type));
                type = std::move(wrapped);
            }
            arguments.push_back({std::move(type), origin});
            continue;
        }
        else
        {
            return {};
        }
        arguments.push_back({std::move(type), nullptr});
    }
    return arguments;
}
} // namespace

std::shared_ptr<const abi_plan::VariadicCallPlan> planCppVariadicCall(const compilation::ProjectGraph& graph,
                                                                      std::span<const CppProjectSessions> projects,
                                                                      const frontend::ProjectNameLookup& lookup,
                                                                      const frontend::NamespaceFunctionSymbol& function,
                                                                      std::span<const std::string> optionalTypeKeys)
{
    if (!function.isVariadic || function.cppCallingConvention != "sysv_abi" || !function.cppClangUsr ||
        function.cppClangUsr->empty() || !function.cppReturnType ||
        function.cppParameterTypes.size() != function.parameters.size() ||
        function.projectOrdinal >= graph.projects().size())
    {
        return {};
    }
    const auto arguments = resolveVariadicArgumentOrigins(graph, projects, lookup, optionalTypeKeys);
    if (!arguments)
    {
        return {};
    }
    const bool hasScopedEnum = std::any_of(arguments->begin(), arguments->end(),
                                           [](const auto& argument)
                                           {
                                               return argument.type.kind == CppTypeKind::Enumeration;
                                           });
    const auto& projectFile = graph.projects()[function.projectOrdinal].projectFile();
    const CppInteropSession* selected = nullptr;
    std::string selectedName, selectedCanonical, selectedQualified;
    for (const auto& group : projects)
    {
        if (group.projectFile != projectFile)
        {
            continue;
        }
        for (const auto& candidate : group.sessions)
        {
            if (!candidate || candidate->state() != CppSessionState::Ready)
            {
                continue;
            }
            const auto declarations = candidate->freeFunctionsSnapshotShared();
            if (!declarations)
            {
                continue;
            }
            for (const auto& declaration : *declarations)
            {
                if (!declaration.variadic || declaration.callingConvention != "sysv_abi" ||
                    declaration.externalSymbol != std::optional<std::string>(function.mangledName) ||
                    declaration.clangUsr != function.cppClangUsr ||
                    declaration.parameters.size() != function.parameters.size() ||
                    !sameVariadicType(declaration.returnType, *function.cppReturnType, 1))
                {
                    continue;
                }
                bool fixedMatch = true;
                for (std::size_t i = 0; i < declaration.parameters.size(); ++i)
                {
                    if (!sameVariadicType(declaration.parameters[i].type, function.cppParameterTypes[i], 1))
                    {
                        fixedMatch = false;
                        break;
                    }
                }
                if (!fixedMatch)
                {
                    continue;
                }
                if (selected && (!hasScopedEnum || candidate->optionsSnapshot().language != CppLanguageMode::Cpp ||
                                 selected->optionsSnapshot().language != CppLanguageMode::Cpp ||
                                 selectedQualified != declaration.qualifiedName ||
                                 selectedCanonical != declaration.canonicalFunctionType))
                {
                    return {};
                }
                if (!selected)
                {
                    selected = candidate.get();
                    selectedName = declaration.name;
                    selectedQualified = declaration.qualifiedName;
                    selectedCanonical = declaration.canonicalFunctionType;
                }
            }
        }
    }
    if (!selected)
    {
        return {};
    }
    auto plan = reconcileCppVariadicCallAbiPlan(*selected, selectedName, selectedCanonical, *arguments);
    if (!plan || plan->symbol != function.mangledName || plan->requiredArguments != function.parameters.size())
    {
        return {};
    }
    return std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*plan));
}

std::shared_ptr<const abi_plan::VariadicCallPlan> planCppVariadicFunctionPointerForAlias(
    const compilation::ProjectGraph& graph, std::span<const CppProjectSessions> projects,
    const frontend::ProjectNameLookup& lookup, const frontend::CppImportedTypeAlias& alias,
    std::string_view resolvedTypeKey, std::span<const std::string> optionalTypeKeys)
{
    if (alias.fromPrecompiledCatalog || alias.projectOrdinal >= graph.projects().size() ||
        alias.projectFile != graph.projects()[alias.projectOrdinal].projectFile() ||
        alias.targetTriple != "x86_64-pc-windows-msvc" || !alias.declaration.clangUsr ||
        alias.declaration.clangUsr->empty() || alias.declaration.name.empty() ||
        alias.declaration.qualifiedName.empty())
    {
        return {};
    }
    const auto mapped = projectCppStoredFunctionPointer(alias.declaration.underlyingType, alias.projectOrdinal,
                                                        graph.projects()[alias.projectOrdinal].moduleName(), &lookup);
    if (!mapped || mapped->nativeSharpTypeKey != resolvedTypeKey)
    {
        return {};
    }
    const CppInteropSession* aliasSession = nullptr;
    for (const auto& group : projects)
    {
        if (group.projectFile != alias.projectFile)
        {
            continue;
        }
        if (aliasSession || alias.referenceIndex >= group.sessions.size() || !group.sessions[alias.referenceIndex])
        {
            return {};
        }
        aliasSession = group.sessions[alias.referenceIndex].get();
    }
    if (!aliasSession || aliasSession->state() != CppSessionState::Ready ||
        aliasSession->optionsSnapshot().targetTriple != alias.targetTriple)
    {
        return {};
    }
    const auto aliases = aliasSession->typeAliasesSnapshotShared();
    if (!aliases)
    {
        return {};
    }
    unsigned aliasMatches = 0;
    for (const auto& observed : *aliases)
    {
        if (observed.name == alias.declaration.name && observed.qualifiedName == alias.declaration.qualifiedName &&
            observed.clangUsr == alias.declaration.clangUsr &&
            observed.underlyingType.canonicalSpelling == alias.declaration.underlyingType.canonicalSpelling)
        {
            ++aliasMatches;
        }
    }
    if (aliasMatches != 1)
    {
        return {};
    }
    const auto arguments = resolveVariadicArgumentOrigins(graph, projects, lookup, optionalTypeKeys);
    if (!arguments)
    {
        return {};
    }
    auto plan = reconcileCppVariadicFunctionPointerCallAbiPlan(*aliasSession, alias.declaration.qualifiedName,
                                                               alias.declaration.underlyingType, *arguments);
    return plan ? std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*plan)) : nullptr;
}

// Re-observe an eligible C++ variadic call from the current catalog. No header is required.
static std::shared_ptr<const abi_plan::VariadicCallPlan> replayPrecompiledCppVariadicCall(
    std::span<const frontend::PrecompiledSyntaxModule> modules, const frontend::ProjectNameLookup& lookup,
    const frontend::NamespaceFunctionSymbol& function, std::span<const std::string> optionalTypeKeys,
    const CppProjectSessionEnvironment& environment, CppInteropSessionFactory& factory)
{
    const bool hasScopedEnum =
        std::any_of(optionalTypeKeys.begin(), optionalTypeKeys.end(),
                    [&](const auto& key)
                    {
                        if (!key.starts_with("type:") || key.ends_with('*'))
                        {
                            return false;
                        }
                        const auto ordinal = lookup.typeOrdinalForIdentity(std::string_view(key).substr(5));
                        const auto* type = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                        return type && type->origin == frontend::CppImportedTypeOrigin::CppEnum &&
                               type->cppEnumScoped.value_or(false);
                    });
    std::optional<metadata_detail::CDependencyFunctionSnapshot> selected;
    std::vector<CppCRecordSnapshot> records;
    std::vector<CppCEnumSnapshot> enumCatalog;
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> found;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        std::string error;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, found, enums, dependencies,
                                                                error))
        {
            return {};
        }
        for (const auto& candidate : dependencies.functions)
        {
            const auto& d = candidate.declaration;
            if (candidate.moduleName != function.moduleName || candidate.linkSymbol != function.mangledName ||
                d.name != function.name || d.clangUsr != function.cppClangUsr || !candidate.variadicBasePlan ||
                d.languageLinkage != CppLanguageLinkage::Cpp)
            {
                continue;
            }
            if (selected)
            {
                if (!hasScopedEnum)
                {
                    return {};
                }
                auto previous = *selected;
                auto current = candidate;
                previous.referenceIdentity = current.referenceIdentity = "reconciled";
                std::vector<std::uint8_t> a, b;
                if (!metadata_detail::encodeCDependencyFunction(previous, a, error) ||
                    !metadata_detail::encodeCDependencyFunction(current, b, error) || a != b ||
                    abi_plan::encodeVariadicCallPlanForCache(*selected->variadicBasePlan) !=
                        abi_plan::encodeVariadicCallPlanForCache(*candidate.variadicBasePlan))
                {
                    return {};
                }
            }
            else
            {
                selected = candidate;
            }
        }
        records.insert(records.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        enumCatalog.insert(enumCatalog.end(), std::make_move_iterator(enums.begin()),
                           std::make_move_iterator(enums.end()));
    }
    if (!selected || !function.cppReturnType || selected->declaration.parameters.size() != function.parameters.size() ||
        !sameVariadicType(selected->declaration.returnType, *function.cppReturnType, 1))
    {
        return {};
    }
    const auto identifier = [](std::string_view value)
    {
        const auto letter = [](char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        };
        return !value.empty() && letter(value.front()) &&
               std::all_of(value.begin(), value.end(),
                           [&](char c)
                           {
                               return letter(c) || (c >= '0' && c <= '9');
                           });
    };
    const auto& declaration = selected->declaration;
    const auto& name = declaration.name;
    if (!identifier(name) || declaration.qualifiedName.size() < name.size() ||
        !declaration.qualifiedName.ends_with(name))
    {
        return {};
    }
    std::string namespacePrefix = declaration.qualifiedName.substr(0, declaration.qualifiedName.size() - name.size());
    std::string namespaceOpen, namespaceClose;
    while (!namespacePrefix.empty())
    {
        const auto separator = namespacePrefix.find("::");
        if (separator == std::string::npos || !identifier(std::string_view(namespacePrefix).substr(0, separator)))
        {
            return {};
        }
        namespaceOpen += "namespace " + namespacePrefix.substr(0, separator) + " { ";
        namespaceClose += " }";
        namespacePrefix.erase(0, separator + 2);
    }
    const auto builtin = [](const auto& self, const CppType& type, unsigned depth = 0) -> std::optional<std::string>
    {
        if (depth > 16 || type.isConst || type.isVolatile || type.isRestrict)
        {
            return {};
        }
        const auto& n = type.canonicalSpelling;
        if (type.kind == CppTypeKind::Pointer)
        {
            if (!type.element || type.sizeBits != 64 || type.alignmentBits != 64)
            {
                return {};
            }
            const auto element = self(self, *type.element, depth + 1);
            if (!element || n != type.element->canonicalSpelling + " *")
            {
                return {};
            }
            return *element + " *";
        }
        // The shared type catalog uses Clang's C spelling even for C++ bool.
        // Reconstruct the C++ spelling so Clang observes the original overload.
        if (type.kind == CppTypeKind::Boolean && (n == "bool" || n == "_Bool"))
        {
            return "bool";
        }
        if ((type.kind == CppTypeKind::Void && n == "void") ||
            (type.kind == CppTypeKind::SignedInteger &&
             (n == "signed char" || n == "short" || n == "int" || n == "long" || n == "long long")) ||
            (type.kind == CppTypeKind::UnsignedInteger &&
             (n == "unsigned char" || n == "unsigned short" || n == "unsigned int" || n == "unsigned long" ||
              n == "unsigned long long")) ||
            (type.kind == CppTypeKind::Floating && (n == "float" || n == "double")))
        {
            return n;
        }
        return {};
    };
    std::vector<CppCRecordSnapshot> fixedRecords;
    const auto uniqueRecord = uniqueReplayRecords(records);
    const auto fixedRecordSpelling = [&](const CppType& type, const std::string& key) -> std::optional<std::string>
    {
        if (!key.starts_with("type:") || key.ends_with('*') || !type.recordIdentity || !type.recordIdentity->clangUsr ||
            type.recordIdentity->clangUsr->empty())
        {
            return {};
        }
        const auto identity = std::string_view(key).substr(5);
        const auto ordinal = lookup.typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
            !imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
            !imported->clangUsr || !imported->deferredImportError.empty() || !imported->cppValueTraits ||
            !imported->cppValueOperations ||
            !cppRecordValueOperationsEligible(*imported->cppValueTraits, *imported->cppValueOperations))
        {
            return {};
        }
        const auto* match = uniqueRecord(identity);
        if (!match || !match->cppValueObservation || match->cppValueObservation->traits != *imported->cppValueTraits ||
            match->cppValueObservation->operations.clangUsr != imported->clangUsr || !match->plainReplaySyntax ||
            match->packedReplaySyntax || match->moduleName != function.moduleName ||
            match->targetTriple != environment.targetTriple || match->kind != CppRecordKind::Struct ||
            match->clangUsr != imported->clangUsr || match->clangUsr != type.recordIdentity->clangUsr ||
            match->name != imported->identity.name() ||
            match->namespaceSegments != imported->identity.namespaceSegments() || !match->containingRecords.empty() ||
            !match->sizeBits || !match->alignmentBits || *match->sizeBits % 8 || *match->alignmentBits % 8 ||
            *match->sizeBits / 8 != imported->objectLayout->sizeBytes ||
            *match->alignmentBits / 8 != imported->objectLayout->alignmentBytes || !identifier(match->name) ||
            match->name.starts_with("__nsc_") || !makeSimpleCRecordAbiReplay(*match))
        {
            return {};
        }
        std::string qualified;
        for (const auto& segment : match->namespaceSegments)
        {
            if (!identifier(segment))
            {
                return {};
            }
            qualified += segment + "::";
        }
        qualified += match->name;
        const auto spelling = "struct " + qualified;
        if (type.canonicalSpelling != spelling)
        {
            return {};
        }
        if (std::none_of(fixedRecords.begin(), fixedRecords.end(),
                         [&](const auto& record)
                         {
                             return record.identityKey == match->identityKey;
                         }))
        {
            fixedRecords.push_back(*match);
        }
        return spelling;
    };
    const auto resultType = declaration.returnType.kind == CppTypeKind::Record
                                ? fixedRecordSpelling(declaration.returnType, function.declaredTypeKey)
                                : builtin(builtin, declaration.returnType);
    if (!resultType || declaration.parameters.empty())
    {
        return {};
    }
    std::string parameters;
    for (std::size_t i = 0; i < declaration.parameters.size(); ++i)
    {
        const auto& type = declaration.parameters[i].type;
        auto adjusted = type;
        if (declaration.parameters[i].objectSizeMode && adjusted.kind == CppTypeKind::Pointer)
        {
            adjusted.isConst = adjusted.isVolatile = adjusted.isRestrict = false;
            adjusted.canonicalSpelling = adjusted.unqualifiedCanonicalSpelling;
        }
        auto spelling = builtin(builtin, adjusted);
        if (type.kind == CppTypeKind::Record)
        {
            spelling = fixedRecordSpelling(type, function.parameters[i].typeKey);
        }
        if (!spelling || *spelling == "void" || !sameVariadicType(type, function.cppParameterTypes[i], 1))
        {
            return {};
        }
        if (i)
        {
            parameters += ", ";
        }
        parameters += *spelling;
        if (declaration.parameters[i].objectSizeMode)
        {
            if (type.isConst)
            {
                parameters += " const";
            }
            if (type.isVolatile)
            {
                parameters += " volatile";
            }
            if (type.isRestrict)
            {
                parameters += " __restrict";
            }
            parameters += " __attribute__((" +
                          std::string(declaration.parameters[i].objectSizeDynamic ? "pass_dynamic_object_size("
                                                                                  : "pass_object_size(") +
                          std::to_string(*declaration.parameters[i].objectSizeMode) + ")))";
        }
    }
    std::vector<CppCRecordSnapshot> selectedRecords;
    std::unordered_map<std::string, std::size_t> recordOrdinals;
    std::vector<CppCEnumSnapshot> selectedEnums;
    std::unordered_map<std::string, std::size_t> enumOrdinals;
    std::vector<std::optional<std::size_t>> recordForArgument;
    std::vector<std::optional<std::size_t>> enumForArgument;
    for (const auto& key : optionalTypeKeys)
    {
        if (!key.starts_with("type:"))
        {
            recordForArgument.push_back(std::nullopt);
            enumForArgument.push_back(std::nullopt);
            continue;
        }
        if (key.ends_with('*'))
        {
            return {};
        }
        const auto identity = std::string_view(key).substr(5);
        const auto ordinal = lookup.typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppEnum)
        {
            if (!imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
                !imported->enumBase || !imported->cppEnumScoped.value_or(false) || !imported->clangUsr ||
                !imported->deferredImportError.empty() || !imported->identity.containingTypes().empty())
            {
                return {};
            }
            const CppCEnumSnapshot* match = nullptr;
            for (const auto& item : enumCatalog)
            {
                if (item.identityKey == identity)
                {
                    if (match && (match->targetTriple != item.targetTriple ||
                                  !equivalentScopedEnums(match->declaration, item.declaration)))
                    {
                        return {};
                    }
                    if (!match)
                    {
                        match = &item;
                    }
                }
            }
            if (!match || match->targetTriple != environment.targetTriple ||
                !scopedEnumRepresentationMatches(match->declaration, *imported) ||
                match->declaration.name != imported->identity.name() ||
                !builtin(builtin, *match->declaration.underlyingType))
            {
                return {};
            }
            std::string qualified;
            for (const auto& segment : imported->identity.namespaceSegments())
            {
                if (!identifier(segment))
                {
                    return {};
                }
                qualified += segment + "::";
            }
            qualified += imported->identity.name();
            if (!identifier(imported->identity.name()) || qualified != match->declaration.qualifiedName)
            {
                return {};
            }
            const auto [position, inserted] = enumOrdinals.try_emplace(match->identityKey, selectedEnums.size());
            if (inserted)
            {
                selectedEnums.push_back(*match);
            }
            enumForArgument.push_back(position->second);
            recordForArgument.push_back(std::nullopt);
            continue;
        }
        enumForArgument.push_back(std::nullopt);
        if (!imported || imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
            !imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
            !imported->clangUsr || !imported->deferredImportError.empty() || !imported->cppValueTraits ||
            !imported->cppValueOperations ||
            !cppRecordValueOperationsEligible(*imported->cppValueTraits, *imported->cppValueOperations))
        {
            return {};
        }
        const auto* match = uniqueRecord(identity);
        if (!match || !match->cppValueObservation || match->cppValueObservation->traits != *imported->cppValueTraits ||
            match->cppValueObservation->operations.clangUsr != imported->clangUsr || !match->plainReplaySyntax ||
            match->packedReplaySyntax || match->moduleName != function.moduleName ||
            match->targetTriple != environment.targetTriple || match->kind != CppRecordKind::Struct ||
            match->clangUsr != imported->clangUsr || match->name != imported->identity.name() ||
            match->namespaceSegments != imported->identity.namespaceSegments() || !match->containingRecords.empty() ||
            !match->sizeBits || !match->alignmentBits || *match->sizeBits % 8 || *match->alignmentBits % 8 ||
            *match->sizeBits / 8 != imported->objectLayout->sizeBytes ||
            *match->alignmentBits / 8 != imported->objectLayout->alignmentBytes || !makeSimpleCRecordAbiReplay(*match))
        {
            return {};
        }
        const auto [position, inserted] = recordOrdinals.try_emplace(match->identityKey, selectedRecords.size());
        if (inserted)
        {
            selectedRecords.push_back(*match);
        }
        recordForArgument.push_back(position->second);
    }
    if (selectedRecords.empty() && selectedEnums.empty() && fixedRecords.empty())
    {
        return {};
    }
    std::string source;
    for (const auto& fixed : fixedRecords)
    {
        auto replay = makeSimpleCRecordAbiReplay(fixed);
        if (!replay)
        {
            return {};
        }
        const auto tag = replay->find("__nsc_abi_record");
        if (tag == std::string::npos)
        {
            return {};
        }
        replay->replace(tag, std::string("__nsc_abi_record").size(), fixed.name);
        std::string open, close;
        for (const auto& segment : fixed.namespaceSegments)
        {
            open += "namespace " + segment + " { ";
            close += " }";
        }
        source += open + *replay + close + "\n";
    }
    for (std::size_t i = 0; i < selectedEnums.size(); ++i)
    {
        const auto& item = selectedEnums[i].declaration;
        std::string prefix = item.qualifiedName.substr(0, item.qualifiedName.size() - item.name.size());
        std::string open, close;
        while (!prefix.empty())
        {
            const auto separator = prefix.find("::");
            if (separator == std::string::npos || !identifier(std::string_view(prefix).substr(0, separator)))
            {
                return {};
            }
            open += "namespace " + prefix.substr(0, separator) + " { ";
            close += " }";
            prefix.erase(0, separator + 2);
        }
        source +=
            open + "enum class " + item.name + " : " + *builtin(builtin, *item.underlyingType) + " {};" + close + "\n";
        source += "void __nsc_replay_enum_" + std::to_string(i) + "(" + item.qualifiedName + ");\n";
    }
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto record = makeSimpleCRecordAbiReplay(selectedRecords[i], i);
        if (!record)
        {
            return {};
        }
        source += *record;
        const auto tag = i == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(i);
        source += "void __nsc_replay_type_" + std::to_string(i) + "(struct " + tag + ");\n";
    }
    source += namespaceOpen + *resultType + " __attribute__((sysv_abi)) " + name + "(" + parameters + ", ...);" +
              namespaceClose + "\n";
    CppSessionOptions options;
    options.language = CppLanguageMode::Cpp;
    options.languageStandard = "c++20";
    options.targetTriple = environment.targetTriple;
    options.driverReferencePath = environment.driverReferencePath;
    options.targetCpu = environment.targetCpu;
    options.resourceDirectory = environment.resourceDirectory;
    options.workingDirectory = environment.workingDirectory;
    options.input = CppBufferInput{"nsc-cpp-variadic-replay.cpp", std::move(source)};
    auto opened = factory.open(std::move(options), {});
    auto* holder = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!holder || !*holder)
    {
        return {};
    }
    auto& session = **holder;
    const auto observedRecords = session.recordsSnapshotShared();
    const auto observedEnums = session.enumsSnapshotShared();
    const auto observedFunctions = session.freeFunctionsSnapshotShared();
    if (!observedRecords || !observedEnums || !observedFunctions)
    {
        return {};
    }
    const auto findRecord = replayLookup(*observedRecords,
                                         [](const auto& item) -> std::string_view
                                         {
                                             return item.name;
                                         });
    const auto findEnum = replayLookup(*observedEnums,
                                       [](const auto& item) -> std::string_view
                                       {
                                           return item.qualifiedName;
                                       });
    const auto findFunction = replayLookup(*observedFunctions,
                                           [](const auto& item) -> std::string_view
                                           {
                                               return item.name;
                                           });
    const auto findQualified = replayLookup(*observedRecords,
                                            [](const auto& item) -> std::string_view
                                            {
                                                return item.qualifiedName;
                                            });
    for (const auto& fixed : fixedRecords)
    {
        std::string qualified;
        for (const auto& segment : fixed.namespaceSegments)
        {
            qualified += segment + "::";
        }
        qualified += fixed.name;
        const auto observed = findQualified(qualified);
        if (observed == observedRecords->end() || observed->clangUsr != fixed.clangUsr)
        {
            return {};
        }
        auto physical = *observed;
        physical.name = "__nsc_abi_record";
        if (!matchesSimpleCRecordAbiReplay(fixed, physical, 0, {}, true))
        {
            return {};
        }
    }
    std::vector<CppType> replayEnums(selectedEnums.size());
    for (std::size_t i = 0; i < selectedEnums.size(); ++i)
    {
        const auto& original = selectedEnums[i].declaration;
        const auto observed = findEnum(original.qualifiedName);
        const auto helper = findFunction("__nsc_replay_enum_" + std::to_string(i));
        if (observed == observedEnums->end() || !observed->scoped || observed->clangUsr != original.clangUsr ||
            observed->sizeBits != original.sizeBits || observed->alignmentBits != original.alignmentBits ||
            !observed->underlyingType ||
            observed->underlyingType->canonicalSpelling != original.underlyingType->canonicalSpelling ||
            helper == observedFunctions->end() || helper->parameters.size() != 1)
        {
            return {};
        }
        replayEnums[i] = helper->parameters[0].type;
    }
    std::vector<CppType> replayTypes(selectedRecords.size());
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto tag = i == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(i);
        const auto record = findRecord(tag);
        const auto helper = findFunction("__nsc_replay_type_" + std::to_string(i));
        if (record == observedRecords->end() ||
            !matchesSimpleCRecordAbiReplay(selectedRecords[i], *record, i, {}, true) ||
            helper == observedFunctions->end() || helper->parameters.size() != 1)
        {
            return {};
        }
        replayTypes[i] = helper->parameters[0].type;
    }
    const auto replayFunction = std::find_if(observedFunctions->begin(), observedFunctions->end(),
                                             [&](const auto& item)
                                             {
                                                 return item.qualifiedName == declaration.qualifiedName &&
                                                        item.canonicalFunctionType == declaration.canonicalFunctionType;
                                             });
    if (replayFunction == observedFunctions->end() || replayFunction->clangUsr != function.cppClangUsr ||
        replayFunction->externalSymbol != std::optional<std::string>(function.mangledName))
    {
        return {};
    }
    const auto base = session.cVariadicCallAbiPlan(name, replayFunction->canonicalFunctionType, {});
    if (!base || abi_plan::encodeVariadicCallPlanForCache(*base) !=
                     abi_plan::encodeVariadicCallPlanForCache(*selected->variadicBasePlan))
    {
        return {};
    }
    std::vector<CppType> arguments;
    for (std::size_t i = 0; i < optionalTypeKeys.size(); ++i)
    {
        if (recordForArgument[i])
        {
            arguments.push_back(replayTypes[*recordForArgument[i]]);
        }
        else if (enumForArgument[i])
        {
            arguments.push_back(replayEnums[*enumForArgument[i]]);
        }
        else
        {
            auto type = simpleVariadicType(optionalTypeKeys[i]);
            if (!type)
            {
                return {};
            }
            arguments.push_back(std::move(*type));
        }
    }
    auto plan = session.cVariadicCallAbiPlan(name, replayFunction->canonicalFunctionType, arguments);
    if (!plan || !validateCppVariadicSysVCallPlan(*plan, function.mangledName, function.parameters.size()))
    {
        return {};
    }
    return std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*plan));
}

std::shared_ptr<const abi_plan::VariadicCallPlan> planPrecompiledCppVariadicCall(
    const compilation::ProjectGraph& graph, std::span<const frontend::PrecompiledSyntaxModule> modules,
    const frontend::ProjectNameLookup& lookup, const frontend::NamespaceFunctionSymbol& function,
    std::span<const std::string> optionalTypeKeys, const CppProjectSessionEnvironment& environment,
    CppInteropSessionFactory& factory)
{
    if (!function.isVariadic || function.cppCallingConvention != "sysv_abi" || !function.cppClangUsr ||
        !function.cppReturnType || function.projectOrdinal >= graph.projects().size() ||
        graph.projects()[function.projectOrdinal].moduleName() != function.moduleName ||
        !graph.projects()[function.projectOrdinal].cppLibraryReferences().empty() ||
        function.cppParameterTypes.size() != function.parameters.size() ||
        environment.targetTriple != "x86_64-pc-windows-msvc" || optionalTypeKeys.size() > 1024)
    {
        return {};
    }
    if (auto cpp = replayPrecompiledCppVariadicCall(modules, lookup, function, optionalTypeKeys, environment, factory))
    {
        return cpp;
    }
    bool erasedRecordPointer = false;
    const auto builtin = [&](const auto& self, const CppType& type, unsigned depth = 0) -> std::optional<std::string>
    {
        if (depth > 16)
        {
            return std::nullopt;
        }
        if (type.isConst || type.isVolatile || type.isRestrict)
        {
            return std::nullopt;
        }
        const auto& name = type.canonicalSpelling;
        if (type.kind == CppTypeKind::Pointer)
        {
            if (!type.element || type.sizeBits != 64 || type.alignmentBits != 64)
            {
                return std::nullopt;
            }
            if (type.element->kind == CppTypeKind::Record)
            {
                const auto& record = *type.element;
                if (depth != 0 || record.isConst || record.isVolatile || record.isRestrict || !record.recordIdentity ||
                    !record.recordIdentity->clangUsr || record.recordIdentity->clangUsr->empty() ||
                    record.recordIdentity->name.empty() || record.recordIdentity->anonymousContext ||
                    record.recordIdentity->specializationContext || !record.recordIdentity->namespaceSegments.empty() ||
                    !record.recordIdentity->containingRecords.empty() || name != record.canonicalSpelling + " *")
                {
                    return std::nullopt;
                }
                erasedRecordPointer = true;
                return std::string("void *");
            }
            const auto element = self(self, *type.element, depth + 1);
            if (!element || name != *element + " *")
            {
                return std::nullopt;
            }
            return name;
        }
        if (type.kind == CppTypeKind::Void && name == "void")
        {
            return name;
        }
        if (type.kind == CppTypeKind::Boolean && name == "_Bool")
        {
            return name;
        }
        if (type.kind == CppTypeKind::SignedInteger &&
            (name == "signed char" || name == "short" || name == "int" || name == "long" || name == "long long"))
        {
            return name;
        }
        if (type.kind == CppTypeKind::UnsignedInteger &&
            (name == "unsigned char" || name == "unsigned short" || name == "unsigned int" || name == "unsigned long" ||
             name == "unsigned long long"))
        {
            return name;
        }
        if (type.kind == CppTypeKind::Floating && (name == "float" || name == "double"))
        {
            return name;
        }
        return std::nullopt;
    };
    std::optional<metadata_detail::CDependencyFunctionSnapshot> selected;
    std::vector<CppCRecordSnapshot> records;
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> found;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        std::string error;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, found, enums, dependencies,
                                                                error))
        {
            return {};
        }
        for (const auto& candidate : dependencies.functions)
        {
            const auto& d = candidate.declaration;
            if (candidate.moduleName != function.moduleName || candidate.linkSymbol != function.mangledName ||
                d.name != function.name || d.clangUsr != function.cppClangUsr || !candidate.variadicBasePlan)
            {
                continue;
            }
            if (selected)
            {
                return {};
            }
            selected = candidate;
        }
        records.insert(records.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    }
    if (!selected || selected->declaration.name != selected->linkSymbol ||
        selected->declaration.parameters.size() != function.parameters.size() ||
        !sameVariadicType(selected->declaration.returnType, *function.cppReturnType, 1))
    {
        return {};
    }
    const auto& name = selected->declaration.name;
    const auto letter = [](char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    if (name.empty() || !letter(name.front()) ||
        !std::all_of(name.begin(), name.end(),
                     [&](char c)
                     {
                         return letter(c) || (c >= '0' && c <= '9');
                     }))
    {
        return {};
    }
    std::vector<CppCRecordSnapshot> fixedRecords;
    const auto uniqueRecord = uniqueReplayRecords(records);
    // EN: T09-003. Catalogue record replayed under its own name: the fixed records of the signature and the
    //     records nested in them, all with the same identity, provenance and layout checks.
    // ES: T09-003. Record del catalogo reconstruido con su propio nombre: los records fijos de la firma y los
    //     anidados en ellos, todos con las mismas comprobaciones de identidad, procedencia y layout.
    const auto checkedFixedRecord = [&](const CppType& type, std::string_view identity) -> const CppCRecordSnapshot*
    {
        if (!type.recordIdentity || !type.recordIdentity->clangUsr || type.recordIdentity->clangUsr->empty())
        {
            return nullptr;
        }
        const auto ordinal = lookup.typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
            !imported->clangUsr || !imported->deferredImportError.empty() ||
            (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
             imported->origin != frontend::CppImportedTypeOrigin::CUnion))
        {
            return nullptr;
        }
        const auto* match = uniqueRecord(identity);
        const auto expectedKind =
            imported->origin == frontend::CppImportedTypeOrigin::CStruct ? CppRecordKind::Struct : CppRecordKind::Union;
        if (!match || (!match->plainReplaySyntax && !match->packedReplaySyntax) ||
            match->moduleName != function.moduleName || match->targetTriple != environment.targetTriple ||
            match->clangUsr != imported->clangUsr || match->clangUsr != type.recordIdentity->clangUsr ||
            match->kind != expectedKind || match->name != imported->identity.name() || match->name.empty() ||
            !letter(match->name.front()) || match->name.starts_with("__nsc_") ||
            !std::all_of(match->name.begin(), match->name.end(),
                         [&](char c)
                         {
                             return letter(c) || (c >= '0' && c <= '9');
                         }) ||
            !match->namespaceSegments.empty() || !match->containingRecords.empty() || !match->sizeBits ||
            !match->alignmentBits || *match->sizeBits % 8 || *match->alignmentBits % 8 ||
            *match->sizeBits / 8 != imported->objectLayout->sizeBytes ||
            *match->alignmentBits / 8 != imported->objectLayout->alignmentBytes || !makeSimpleCRecordAbiReplay(*match))
        {
            return nullptr;
        }
        return match;
    };
    const auto fixedRecordSpelling = [&](const CppType& type, const std::string& key) -> std::optional<std::string>
    {
        if (!key.starts_with("type:") || key.ends_with('*'))
        {
            return {};
        }
        const auto* match = checkedFixedRecord(type, std::string_view(key).substr(5));
        if (!match)
        {
            return {};
        }
        const auto spelling = std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name;
        if (type.canonicalSpelling != spelling)
        {
            return {};
        }
        if (std::none_of(fixedRecords.begin(), fixedRecords.end(),
                         [&](const auto& record)
                         {
                             return record.identityKey == match->identityKey;
                         }))
        {
            fixedRecords.push_back(*match);
        }
        return spelling;
    };
    // A record nested in a fixed record: same checks; the field may be const or volatile.
    const auto fixedDependency = [&](const CppType& type) -> const CppCRecordSnapshot*
    {
        if (type.kind != CppTypeKind::Record)
        {
            return nullptr;
        }
        const auto identity = projectCppRecordTypeIdentity(type, function.moduleName);
        if (!identity)
        {
            return nullptr;
        }
        const auto* match = checkedFixedRecord(type, identity->key());
        if (!match || cppReplayUnqualifiedSpelling(type) !=
                          std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name)
        {
            return nullptr;
        }
        return match;
    };
    const CppReplayRecordResolver fixedResolver = [&](const CppType& type) -> std::optional<std::string>
    {
        const auto* match = fixedDependency(type);
        if (!match)
        {
            return std::nullopt;
        }
        return std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name;
    };
    const auto resultType = selected->declaration.returnType.kind == CppTypeKind::Record
                                ? fixedRecordSpelling(selected->declaration.returnType, function.declaredTypeKey)
                                : builtin(builtin, selected->declaration.returnType);
    if (!resultType || selected->declaration.parameters.empty())
    {
        return {};
    }
    std::string parameters;
    for (std::size_t i = 0; i < selected->declaration.parameters.size(); ++i)
    {
        const auto& type = selected->declaration.parameters[i].type;
        auto adjusted = type;
        if (selected->declaration.parameters[i].objectSizeMode && adjusted.kind == CppTypeKind::Pointer)
        {
            adjusted.isConst = adjusted.isVolatile = adjusted.isRestrict = false;
            adjusted.canonicalSpelling = adjusted.unqualifiedCanonicalSpelling;
        }
        auto spelling = builtin(builtin, adjusted);
        if (type.kind == CppTypeKind::Record)
        {
            spelling = fixedRecordSpelling(type, function.parameters[i].typeKey);
        }
        if (!spelling || *spelling == "void" || !sameVariadicType(type, function.cppParameterTypes[i], 1))
        {
            return {};
        }
        if (i)
        {
            parameters += ", ";
        }
        parameters += *spelling;
        if (selected->declaration.parameters[i].objectSizeMode)
        {
            if (type.isConst)
            {
                parameters += " const";
            }
            if (type.isVolatile)
            {
                parameters += " volatile";
            }
            if (type.isRestrict)
            {
                parameters += " __restrict";
            }
            parameters +=
                " __attribute__((" +
                std::string(selected->declaration.parameters[i].objectSizeDynamic ? "pass_dynamic_object_size("
                                                                                  : "pass_object_size(") +
                std::to_string(*selected->declaration.parameters[i].objectSizeMode) + ")))";
        }
    }

    struct ReplayRecord
    {
        CppCRecordSnapshot snapshot;
        std::string key;
    };

    std::vector<ReplayRecord> selectedRecords;
    std::unordered_map<std::string, std::size_t> recordOrdinals;
    std::vector<std::optional<std::pair<std::size_t, bool>>> recordForArgument;
    for (const auto& key : optionalTypeKeys)
    {
        if (!key.starts_with("type:"))
        {
            recordForArgument.push_back(std::nullopt);
            continue;
        }
        const bool pointer = key.ends_with('*');
        const auto identity = std::string_view(key).substr(5, key.size() - 5 - (pointer ? 1 : 0));
        if (identity.empty() || identity.ends_with('*'))
        {
            return {};
        }
        const auto baseKey = "type:" + std::string(identity);
        const auto ordinal = lookup.typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (!imported || !imported->fromPrecompiledCatalog || imported->isIncomplete || !imported->objectLayout ||
            !imported->clangUsr || !imported->deferredImportError.empty() ||
            (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
             imported->origin != frontend::CppImportedTypeOrigin::CUnion))
        {
            return {};
        }
        const auto [position, inserted] = recordOrdinals.try_emplace(baseKey, selectedRecords.size());
        if (!inserted)
        {
            recordForArgument.emplace_back(std::make_pair(position->second, pointer));
            continue;
        }
        const auto* match = uniqueRecord(identity);
        const auto expectedKind =
            imported->origin == frontend::CppImportedTypeOrigin::CStruct ? CppRecordKind::Struct : CppRecordKind::Union;
        if (!match || (!match->plainReplaySyntax && !match->packedReplaySyntax) ||
            match->clangUsr != imported->clangUsr || match->kind != expectedKind ||
            match->name != imported->identity.name() || !match->namespaceSegments.empty() ||
            !match->containingRecords.empty() || !match->sizeBits || !match->alignmentBits ||
            *match->sizeBits / 8 != imported->objectLayout->sizeBytes ||
            *match->alignmentBits / 8 != imported->objectLayout->alignmentBytes || !makeSimpleCRecordAbiReplay(*match))
        {
            return {};
        }
        if (selectedRecords.size() >= 1024)
        {
            return {};
        }
        recordForArgument.emplace_back(std::make_pair(selectedRecords.size(), pointer));
        selectedRecords.push_back({*match, baseKey});
    }
    if (selectedRecords.empty() && fixedRecords.empty())
    {
        return {};
    }
    const auto findDependency = [&](const CppType& type, std::string_view module) -> std::optional<std::size_t>
    {
        const auto identity = projectCppRecordTypeIdentity(type, module);
        if (!identity || !type.recordIdentity || !type.recordIdentity->clangUsr)
        {
            return std::nullopt;
        }
        const auto found = recordOrdinals.find("type:" + identity->key());
        if (found == recordOrdinals.end())
        {
            return std::nullopt;
        }
        const auto i = found->second;
        const auto& snapshot = selectedRecords[i].snapshot;
        if (snapshot.clangUsr != type.recordIdentity->clangUsr || snapshot.sizeBits != type.sizeBits ||
            snapshot.alignmentBits != type.alignmentBits || snapshot.name != type.recordIdentity->name ||
            cppReplayUnqualifiedSpelling(type) !=
                std::string(snapshot.kind == CppRecordKind::Struct ? "struct " : "union ") + snapshot.name)
        {
            return std::nullopt;
        }
        return i;
    };
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto parent = selectedRecords[i].snapshot;
        const auto collect = [&](const auto& self, const CppType& type, unsigned depth) -> bool
        {
            if (depth > 16)
            {
                return false;
            }
            if (type.kind == CppTypeKind::Array)
            {
                return type.element && self(self, *type.element, depth + 1);
            }
            if (type.kind != CppTypeKind::Record)
            {
                return true;
            }
            if (findDependency(type, parent.moduleName))
            {
                return true;
            }
            const auto identity = projectCppRecordTypeIdentity(type, parent.moduleName);
            if (!identity || !type.recordIdentity || !type.recordIdentity->clangUsr)
            {
                return false;
            }
            const auto* match = uniqueRecord(identity->key());
            const auto ordinal = lookup.typeOrdinalForIdentity(identity->key());
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (!match || (!match->plainReplaySyntax && !match->packedReplaySyntax) ||
                match->clangUsr != type.recordIdentity->clangUsr || match->sizeBits != type.sizeBits ||
                match->alignmentBits != type.alignmentBits || !match->sizeBits || !match->alignmentBits ||
                match->name != type.recordIdentity->name ||
                cppReplayUnqualifiedSpelling(type) !=
                    std::string(match->kind == CppRecordKind::Struct ? "struct " : "union ") + match->name ||
                !imported || !imported->fromPrecompiledCatalog || imported->isIncomplete ||
                imported->origin != (match->kind == CppRecordKind::Struct ? frontend::CppImportedTypeOrigin::CStruct
                                                                          : frontend::CppImportedTypeOrigin::CUnion) ||
                !imported->objectLayout || !imported->deferredImportError.empty() ||
                imported->clangUsr != match->clangUsr || imported->objectLayout->sizeBytes != *match->sizeBits / 8 ||
                imported->objectLayout->alignmentBytes != *match->alignmentBits / 8 ||
                !makeSimpleCRecordAbiReplay(*match))
            {
                return false;
            }
            if (selectedRecords.size() >= 1024)
            {
                return false;
            }
            recordOrdinals.try_emplace("type:" + identity->key(), selectedRecords.size());
            selectedRecords.push_back({*match, "type:" + identity->key()});
            return true;
        };
        for (const auto& field : parent.fields)
        {
            if (!collect(collect, field.type, 0))
            {
                return {};
            }
        }
    }
    std::string source;
    // EN: T09-003. Each fixed record is written after the records nested in it, all under their own names,
    //     so that the replayed function keeps the canonical type of the catalogue.
    // ES: T09-003. Cada record fijo se escribe despues de sus records anidados, todos con su propio nombre,
    //     para que la funcion reconstruida conserve el tipo canonico del catalogo.
    std::vector<const CppCRecordSnapshot*> fixedOrder;
    std::vector<std::string> fixedVisiting;
    std::function<bool(const CppCRecordSnapshot&, unsigned)> emitFixed =
        [&](const CppCRecordSnapshot& record, unsigned depth)
    {
        if (depth > 64 || fixedOrder.size() >= 1024)
        {
            return false;
        }
        if (std::any_of(fixedOrder.begin(), fixedOrder.end(),
                        [&](const auto* item)
                        {
                            return item->identityKey == record.identityKey;
                        }))
        {
            return true;
        }
        if (std::find(fixedVisiting.begin(), fixedVisiting.end(), record.identityKey) != fixedVisiting.end())
        {
            return false;
        }
        fixedVisiting.push_back(record.identityKey);
        const auto visitType = [&](const auto& self, const CppType& type, unsigned nesting) -> bool
        {
            if (nesting > 16)
            {
                return false;
            }
            if (type.kind == CppTypeKind::Array)
            {
                return type.element && self(self, *type.element, nesting + 1);
            }
            if (type.kind != CppTypeKind::Record)
            {
                return true;
            }
            const auto* dependency = fixedDependency(type);
            return dependency && emitFixed(*dependency, depth + 1);
        };
        for (const auto& field : record.fields)
        {
            if (!visitType(visitType, field.type, 0))
            {
                return false;
            }
        }
        fixedVisiting.pop_back();
        auto replay = makeSimpleCRecordAbiReplay(record, 0, fixedResolver);
        if (!replay)
        {
            return false;
        }
        const auto tag = replay->find("__nsc_abi_record");
        if (tag == std::string::npos)
        {
            return false;
        }
        replay->replace(tag, std::string("__nsc_abi_record").size(), record.name);
        source += *replay;
        fixedOrder.push_back(&record);
        return true;
    };
    for (const auto& fixed : fixedRecords)
    {
        if (!emitFixed(fixed, 0))
        {
            return {};
        }
    }
    const auto resolverFor = [&](std::size_t parent) -> CppReplayRecordResolver
    {
        return [&, parent](const CppType& type) -> std::optional<std::string>
        {
            const auto index = findDependency(type, selectedRecords[parent].snapshot.moduleName);
            if (!index)
            {
                return std::nullopt;
            }
            const auto tag =
                *index == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(*index);
            return std::string(selectedRecords[*index].snapshot.kind == CppRecordKind::Struct ? "struct " : "union ") +
                   tag;
        };
    };
    std::vector<unsigned char> visiting(selectedRecords.size());
    std::function<bool(std::size_t, unsigned)> emitRecord = [&](std::size_t i, unsigned depth)
    {
        if (depth > 64)
        {
            return false;
        }
        if (visiting[i] == 2)
        {
            return true;
        }
        if (visiting[i] != 0)
        {
            return false;
        }
        visiting[i] = 1;
        const auto visitType = [&](const auto& self, const CppType& type, unsigned depth) -> bool
        {
            if (depth > 16)
            {
                return false;
            }
            if (type.kind == CppTypeKind::Array)
            {
                return type.element && self(self, *type.element, depth + 1);
            }
            if (type.kind != CppTypeKind::Record)
            {
                return true;
            }
            const auto dependency = findDependency(type, selectedRecords[i].snapshot.moduleName);
            return dependency && emitRecord(*dependency, depth + 1);
        };
        for (const auto& field : selectedRecords[i].snapshot.fields)
        {
            if (!visitType(visitType, field.type, 0))
            {
                return false;
            }
        }
        const auto declaration = makeSimpleCRecordAbiReplay(selectedRecords[i].snapshot, i, resolverFor(i));
        if (!declaration)
        {
            return false;
        }
        source += *declaration;
        visiting[i] = 2;
        return true;
    };
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        if (!emitRecord(i, 0))
        {
            return {};
        }
    }
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto tag = i == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(i);
        source += "void __nsc_replay_type_" + std::to_string(i) + "(" +
                  (selectedRecords[i].snapshot.kind == CppRecordKind::Struct ? "struct " : "union ") + tag + ");\n";
    }
    source += *resultType + " __attribute__((sysv_abi)) " + name + "(" + parameters + ", ...);\n";
    CppSessionOptions options;
    options.language = CppLanguageMode::C;
    options.languageStandard = "c11";
    options.targetTriple = environment.targetTriple;
    options.targetCpu = environment.targetCpu;
    options.driverReferencePath = environment.driverReferencePath;
    options.resourceDirectory = environment.resourceDirectory;
    options.workingDirectory = environment.workingDirectory;
    options.input = CppBufferInput{"nsc-variadic-replay.c", std::move(source)};
    auto opened = factory.open(std::move(options), {});
    auto* holder = std::get_if<std::unique_ptr<CppInteropSession>>(&opened);
    if (!holder || !*holder)
    {
        return {};
    }
    auto& session = **holder;
    const auto observedRecords = session.recordsSnapshotShared();
    const auto observedFunctions = session.freeFunctionsSnapshotShared();
    if (!observedRecords || !observedFunctions)
    {
        return {};
    }
    const auto findRecord = replayLookup(*observedRecords,
                                         [](const auto& item) -> std::string_view
                                         {
                                             return item.name;
                                         });
    const auto findFunction = replayLookup(*observedFunctions,
                                           [](const auto& item) -> std::string_view
                                           {
                                               return item.name;
                                           });
    for (const auto* fixed : fixedOrder)
    {
        const auto observed = findRecord(fixed->name);
        if (observed == observedRecords->end() || observed->clangUsr != fixed->clangUsr)
        {
            return {};
        }
        auto physical = *observed;
        physical.name = "__nsc_abi_record";
        if (!matchesSimpleCRecordAbiReplay(*fixed, physical, 0, fixedResolver))
        {
            return {};
        }
    }
    std::vector<CppType> replayTypes(selectedRecords.size());
    for (std::size_t i = 0; i < selectedRecords.size(); ++i)
    {
        const auto tag = i == 0 ? std::string("__nsc_abi_record") : "__nsc_abi_record_" + std::to_string(i);
        const auto record = findRecord(tag);
        const auto helper = findFunction("__nsc_replay_type_" + std::to_string(i));
        if (record == observedRecords->end() ||
            !matchesSimpleCRecordAbiReplay(selectedRecords[i].snapshot, *record, i, resolverFor(i)) ||
            helper == observedFunctions->end() || helper->parameters.size() != 1)
        {
            return {};
        }
        replayTypes[i] = helper->parameters[0].type;
    }
    const auto replayFunction = findFunction(name);
    if (replayFunction == observedFunctions->end() || replayFunction->clangUsr != function.cppClangUsr ||
        (!erasedRecordPointer && replayFunction->canonicalFunctionType != selected->declaration.canonicalFunctionType))
    {
        return {};
    }
    const auto base = session.cVariadicCallAbiPlan(name, replayFunction->canonicalFunctionType, {});
    if (!base || abi_plan::encodeVariadicCallPlanForCache(*base) !=
                     abi_plan::encodeVariadicCallPlanForCache(*selected->variadicBasePlan))
    {
        return {};
    }
    std::vector<CppType> args;
    for (std::size_t i = 0; i < optionalTypeKeys.size(); ++i)
    {
        if (recordForArgument[i])
        {
            const auto [index, pointer] = *recordForArgument[i];
            if (!pointer)
            {
                args.push_back(replayTypes[index]);
            }
            else
            {
                CppType type;
                type.kind = CppTypeKind::Pointer;
                type.canonicalSpelling = replayTypes[index].canonicalSpelling + " *";
                type.sizeBits = type.alignmentBits = 64;
                type.element = std::make_shared<const CppType>(replayTypes[index]);
                args.push_back(std::move(type));
            }
            continue;
        }
        auto type = simpleVariadicType(optionalTypeKeys[i]);
        if (!type)
        {
            return {};
        }
        args.push_back(std::move(*type));
    }
    auto plan = session.cVariadicCallAbiPlan(name, replayFunction->canonicalFunctionType, args);
    if (!plan || !validateCppVariadicSysVCallPlan(*plan, function.mangledName, function.parameters.size()))
    {
        return {};
    }
    return std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*plan));
}
} // namespace nativesharp::interop

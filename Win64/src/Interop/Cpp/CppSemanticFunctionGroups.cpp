#include "nativesharp/Interop/CppSemanticFunctionGroups.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Interop/CppSemanticRecord.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "../Internal/CppCRecordMetadataCodec.h"
#include "../../Basic/PhaseCounters.h"

#include <map>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <span>
#include <string_view>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::interop
{
namespace
{
bool sameObjectSizeParameters(const CppFunctionDeclaration& left, const CppFunctionDeclaration& right)
{
    if (left.parameters.size() != right.parameters.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < left.parameters.size(); ++i)
    {
        if (left.parameters[i].objectSizeMode != right.parameters[i].objectSizeMode ||
            left.parameters[i].objectSizeDynamic != right.parameters[i].objectSizeDynamic)
        {
            return false;
        }
    }
    return true;
}

// EN: CR1. One C function declared by a C reference and by a C++ reference with a different pointee qualifier on
//     its returned pointer: UCRT's _CONST_RETURN makes `strstr`/`strchr` return `const char*` in C++ and `char*` in C.
//     Same C linkage, symbol, calling convention and parameters: one function with one ABI.
// ES: CR1. Una funcion C declarada por una referencia C y por una C++ con distinto calificador en el apuntado del
//     puntero que devuelve (_CONST_RETURN de UCRT). Mismo enlace C, simbolo, convencion y parametros: una funcion.
bool sameCFunctionExceptReturnQualifiers(const CppFunctionDeclaration& a, const CppFunctionDeclaration& b)
{
    if (a.languageLinkage != CppLanguageLinkage::C || b.languageLinkage != CppLanguageLinkage::C)
    {
        return false;
    }
    if (a.externalSymbol != b.externalSymbol || a.callingConvention != b.callingConvention ||
        a.variadic != b.variadic || a.dllImport != b.dllImport || !sameObjectSizeParameters(a, b))
    {
        return false;
    }
    for (std::size_t i = 0; i < a.parameters.size(); ++i)
    {
        if (a.parameters[i].type.canonicalSpelling != b.parameters[i].type.canonicalSpelling)
        {
            return false;
        }
    }
    const auto& ra = a.returnType;
    const auto& rb = b.returnType;
    return ra.kind == CppTypeKind::Pointer && rb.kind == CppTypeKind::Pointer && ra.element && rb.element &&
           ra.element->unqualifiedCanonicalSpelling == rb.element->unqualifiedCanonicalSpelling &&
           ra.element->sizeBits == rb.element->sizeBits;
}

// CF1: what differs between two declarations taken as one function, for the conflict message.
std::string describeDeclarationConflict(const CppSemanticInventoryEntry& left, const CppSemanticInventoryEntry& right)
{
    const auto& a = left.declaration;
    const auto& b = right.declaration;
    const auto pair = [](std::string_view what, const std::string& first, const std::string& second)
    {
        return " (" + std::string(what) + " '" + first + "' and '" + second + "')";
    };
    if (left.targetTriple != right.targetTriple)
    {
        return pair("target", left.targetTriple, right.targetTriple);
    }
    if (a.externalSymbol != b.externalSymbol)
    {
        return pair("external symbol", a.externalSymbol.value_or(""), b.externalSymbol.value_or(""));
    }
    if (a.canonicalFunctionType != b.canonicalFunctionType)
    {
        return pair("type", a.canonicalFunctionType, b.canonicalFunctionType);
    }
    if (a.callingConvention != b.callingConvention)
    {
        return pair("calling convention", a.callingConvention, b.callingConvention);
    }
    if (!sameObjectSizeParameters(a, b))
    {
        return " (object size contracts differ)";
    }
    if (a.languageLinkage != b.languageLinkage)
    {
        return " (language linkage differs)";
    }
    if (a.dllImport != b.dllImport)
    {
        return " (dllimport differs)";
    }
    return {};
}
} // namespace

std::variant<std::vector<std::size_t>, CppSignatureEnumFailure>
selectCppDemandedEnumCandidates(std::span<const CppSignatureEnumDependency> dependencies,
                                std::span<const CppSemanticDemandCandidates> demands, std::size_t functionCount,
                                std::size_t enumCandidateCount)
{
    std::set<std::size_t> selectedFunctions;
    for (const auto& demand : demands)
    {
        for (const auto& group : demand.candidates->groups)
        {
            selectedFunctions.insert(group.inventoryIndices.begin(), group.inventoryIndices.end());
        }
        selectedFunctions.insert(demand.candidates->unprojectedIndices.begin(),
                                 demand.candidates->unprojectedIndices.end());
        if (demand.deferredConflict)
        {
            selectedFunctions.insert(demand.deferredConflict->firstIndex);
            selectedFunctions.insert(demand.deferredConflict->conflictingIndex);
        }
    }
    if (!selectedFunctions.empty() && *selectedFunctions.rbegin() >= functionCount)
    {
        return CppSignatureEnumFailure{"demand references a function outside its inventory"};
    }
    std::set<std::size_t> selectedEnums;
    for (const auto& dependency : dependencies)
    {
        if (dependency.functionIndex >= functionCount)
        {
            return CppSignatureEnumFailure{"enum dependency references a function outside its inventory"};
        }
        if (!selectedFunctions.contains(dependency.functionIndex) ||
            dependency.status != CppSignatureEnumStatus::Matched)
        {
            continue;
        }
        if (!dependency.candidateIndex || *dependency.candidateIndex >= enumCandidateCount)
        {
            return CppSignatureEnumFailure{"enum dependency references a candidate outside its inventory"};
        }
        selectedEnums.insert(*dependency.candidateIndex);
    }
    return std::vector<std::size_t>(selectedEnums.begin(), selectedEnums.end());
}

CppSemanticFunctionGroupsResult groupCppSemanticFunctions(std::span<const CppSemanticInventoryEntry> entries)
{
    using Key = std::tuple<std::size_t, std::string, std::string>;
    std::map<Key, std::size_t> groupByKey;
    std::map<Key, std::size_t> firstExternalByKey;
    std::map<std::pair<std::size_t, std::string>, std::size_t> firstExternalByUsr;
    std::map<Key, std::size_t> groupByCLinkageUsr; // L-047
    CppSemanticFunctionGroups result;
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = entries[index];
        const auto& declaration = entry.declaration;
        if (declaration.externalLinkage && declaration.externalSymbol && !declaration.externalSymbol->empty())
        {
            if (entry.targetTriple.empty() || declaration.canonicalFunctionType.empty() ||
                declaration.callingConvention.empty() || declaration.qualifiedName.empty())
            {
                return CppSemanticFunctionGroupFailure{index, index, "function identity is incomplete"};
            }
            if (declaration.clangUsr && !declaration.clangUsr->empty())
            {
                const auto [prior, inserted] =
                    firstExternalByUsr.emplace(std::make_pair(entry.projectOrdinal, *declaration.clangUsr), index);
                if (!inserted)
                {
                    const auto& original = entries[prior->second];
                    const bool constReturn =
                        entry.targetTriple == original.targetTriple &&
                        sameCFunctionExceptReturnQualifiers(declaration, original.declaration); // CR1
                    if (!constReturn &&
                        (entry.targetTriple != original.targetTriple ||
                         declaration.externalSymbol != original.declaration.externalSymbol ||
                         declaration.canonicalFunctionType != original.declaration.canonicalFunctionType ||
                         declaration.callingConvention != original.declaration.callingConvention ||
                         !sameObjectSizeParameters(declaration, original.declaration) ||
                         declaration.languageLinkage != original.declaration.languageLinkage ||
                         declaration.dllImport != original.declaration.dllImport))
                    {
                        return CppSemanticFunctionGroupFailure{prior->second, index,
                                                               "conflicting declarations for one Clang USR" +
                                                                   describeDeclarationConflict(original, entry)};
                    }
                }
            }
            Key key{entry.projectOrdinal, {}, *declaration.externalSymbol};
            const auto [first, inserted] = firstExternalByKey.emplace(std::move(key), index);
            if (!inserted)
            {
                const auto& original = entries[first->second];
                const bool constReturn = entry.targetTriple == original.targetTriple &&
                                         sameCFunctionExceptReturnQualifiers(declaration, original.declaration); // CR1
                if (!constReturn && (entry.targetTriple != original.targetTriple ||
                                     declaration.canonicalFunctionType != original.declaration.canonicalFunctionType ||
                                     declaration.callingConvention != original.declaration.callingConvention ||
                                     !sameObjectSizeParameters(declaration, original.declaration) ||
                                     declaration.languageLinkage != original.declaration.languageLinkage ||
                                     declaration.dllImport != original.declaration.dllImport))
                {
                    return CppSemanticFunctionGroupFailure{first->second, index,
                                                           "conflicting declarations for one external function" +
                                                               describeDeclarationConflict(original, entry)};
                }
            }
        }
        const auto* symbol = std::get_if<frontend::NamespaceFunctionSymbol>(&entry.projection);
        if (!symbol)
        {
            result.unprojectedIndices.push_back(index);
            continue;
        }
        if (entry.targetTriple.empty() || declaration.canonicalFunctionType.empty() ||
            declaration.callingConvention.empty() || !declaration.externalSymbol ||
            symbol->projectOrdinal != entry.projectOrdinal)
        {
            return CppSemanticFunctionGroupFailure{index, index, "function identity is incomplete"};
        }
        // EN: L-035. A C `inline`/`static inline` definition gets a private link symbol per reference
        //     (cppCInlineLinkSymbol), so the same header reached by two references (UCRT's inline `snprintf` through
        //     stb_image.h and stdio.h) gave two functions and an ambiguous call. Its Clang USR names the definition
        //     (a `static` one is qualified by its file), so it is the group key; the first reference's copy is called.
        // ES: L-035. Una definicion C `inline`/`static inline` recibe un simbolo privado por referencia, asi el mismo
        //     encabezado alcanzado por dos referencias daba dos funciones y una llamada ambigua. Su USR de Clang
        //     nombra la definicion, asi que es la clave del grupo; se llama a la copia de la primera referencia.
        const bool cInlineDefinition = declaration.isCStaticInlineDefinition && !declaration.externalLinkage &&
                                       declaration.clangUsr && !declaration.clangUsr->empty();
        // L-057: a builtin's wrapper is written in each reference's own unit, so it is one function by its name. / El
        //     envoltorio de un builtin se escribe en la unidad de cada referencia: es una funcion por su nombre.
        const bool builtinWrapper = cInlineDefinition && declaration.cMacroWrapper.starts_with("__nsc_builtin__");
        Key key{symbol->projectOrdinal, declaration.qualifiedName,
                builtinWrapper      ? "c-builtin:" + declaration.cMacroWrapper
                : cInlineDefinition ? "c-inline:" + *declaration.clangUsr
                                    : *declaration.externalSymbol};
        // EN: L-047. The same C function reached by a C reference and by a C++ reference (UCRT's inline `fprintf`
        //     through stdio.h and through a C++ header that includes <cstdio>) is a C inline definition in the C
        //     reference and an `extern "C"` function in the C++ one, so the keys differ. Both name one function (same
        //     Clang USR, one C linkage name); when their NativeSharp signatures are equal, the second joins the
        //     first one's group instead of making the call ambiguous.
        // ES: L-047. La misma funcion C alcanzada por una referencia C y por una C++ (el `fprintf` inline de UCRT por
        //     stdio.h y por un encabezado C++ que incluye <cstdio>) es una definicion C inline en la referencia C y
        //     una funcion `extern "C"` en la C++, asi que las claves difieren. Ambas nombran una sola funcion (mismo
        //     USR de Clang, un nombre de enlace C); si sus firmas NativeSharp son iguales, la segunda se une al grupo
        //     de la primera en lugar de volver ambigua la llamada.
        const bool cLinkageExternal = declaration.externalLinkage &&
                                      declaration.languageLinkage == CppLanguageLinkage::C && declaration.clangUsr &&
                                      !declaration.clangUsr->empty();
        const bool crossLanguageCandidate = (cInlineDefinition && !builtinWrapper) || cLinkageExternal;
        const auto usrKey =
            crossLanguageCandidate
                ? std::optional<Key>(Key{symbol->projectOrdinal, declaration.qualifiedName, *declaration.clangUsr})
                : std::nullopt;
        if (usrKey && !groupByKey.contains(key))
        {
            if (const auto prior = groupByCLinkageUsr.find(*usrKey); prior != groupByCLinkageUsr.end())
            {
                auto& group = result.groups[prior->second];
                const auto& original = entries[group.inventoryIndices.front()];
                const bool originalInline =
                    original.declaration.isCStaticInlineDefinition && !original.declaration.externalLinkage;
                if (originalInline != cInlineDefinition && entry.targetTriple == original.targetTriple &&
                    declaration.callingConvention == original.declaration.callingConvention &&
                    symbol->moduleName == group.symbol.moduleName &&
                    symbol->namespaceName == group.symbol.namespaceName &&
                    symbol->signatureKey == group.symbol.signatureKey &&
                    symbol->declaredTypeKey == group.symbol.declaredTypeKey &&
                    symbol->isVariadic == group.symbol.isVariadic)
                {
                    group.inventoryIndices.push_back(index);
                    continue;
                }
            }
        }
        auto [it, inserted] = groupByKey.emplace(std::move(key), result.groups.size());
        if (inserted && usrKey)
        {
            groupByCLinkageUsr.emplace(*usrKey, result.groups.size());
        }
        if (!inserted && cInlineDefinition)
        {
            const auto& original = entries[result.groups[it->second].inventoryIndices.front()];
            if (entry.targetTriple == original.targetTriple &&
                declaration.canonicalFunctionType == original.declaration.canonicalFunctionType &&
                declaration.callingConvention == original.declaration.callingConvention &&
                symbol->moduleName == result.groups[it->second].symbol.moduleName)
            {
                result.groups[it->second].inventoryIndices.push_back(index);
                continue;
            }
        }
        if (inserted)
        {
            result.groups.push_back({*symbol, {index}});
            result.groups.back().symbol.cppClangUsr = declaration.clangUsr;
            if (result.groups.back().symbol.cppClangUsr && result.groups.back().symbol.cppClangUsr->empty())
            {
                result.groups.back().symbol.cppClangUsr.reset();
            }
            continue;
        }
        auto& group = result.groups[it->second];
        const auto first = group.inventoryIndices.front();
        const auto& original = entries[first];
        // EN: CR1. The C and C++ declarations of one C function that differ only in the qualifier of the returned
        //     pointee are one group. Its symbol is the one whose pointee is not const (the C declaration): its result
        //     converts to the const pointer the C++ declaration returns, so code written for either compiles.
        // ES: CR1. Las declaraciones C y C++ de una funcion C que solo difieren en el calificador del apuntado devuelto
        //     son un grupo. Su simbolo es el de apuntado no const (la declaracion C): su resultado convierte al
        //     puntero const que devuelve la C++, asi compila el codigo escrito para cualquiera de las dos.
        if (entry.targetTriple == original.targetTriple && symbol->moduleName == group.symbol.moduleName &&
            declaration.canonicalFunctionType != original.declaration.canonicalFunctionType &&
            sameCFunctionExceptReturnQualifiers(declaration, original.declaration))
        {
            if (original.declaration.returnType.element->isConst && !declaration.returnType.element->isConst)
            {
                const auto clangUsr = group.symbol.cppClangUsr;
                group.symbol = *symbol;
                group.symbol.cppClangUsr = clangUsr;
                group.inventoryIndices.insert(group.inventoryIndices.begin(), index);
            }
            else
            {
                group.inventoryIndices.push_back(index);
            }
            continue;
        }
        if (entry.targetTriple != original.targetTriple ||
            declaration.canonicalFunctionType != original.declaration.canonicalFunctionType ||
            declaration.callingConvention != original.declaration.callingConvention ||
            !sameObjectSizeParameters(declaration, original.declaration) ||
            declaration.languageLinkage != original.declaration.languageLinkage ||
            declaration.dllImport != original.declaration.dllImport || symbol->moduleName != group.symbol.moduleName ||
            symbol->cppCanonicalIdentity != group.symbol.cppCanonicalIdentity)
        {
            return CppSemanticFunctionGroupFailure{first, index, "conflicting declarations for one external function"};
        }
        if (declaration.clangUsr && !declaration.clangUsr->empty())
        {
            if (group.symbol.cppClangUsr && group.symbol.cppClangUsr != declaration.clangUsr)
            {
                return CppSemanticFunctionGroupFailure{first, index, "conflicting Clang USRs for one function"};
            }
            group.symbol.cppClangUsr = declaration.clangUsr;
        }
        // EN: T08-D13b. References that declare the function with different volatile modes leave it unknown.
        // ES: T08-D13b. Referencias que declaran la funcion con modos volatile distintos lo dejan desconocido.
        if (group.symbol.cppMicrosoftVolatileSemantics != symbol->cppMicrosoftVolatileSemantics)
        {
            group.symbol.cppMicrosoftVolatileSemantics.reset();
        }
        group.inventoryIndices.push_back(index);
    }
    return result;
}

CppSemanticFunctionGroupsResult selectCppSemanticFunctions(std::span<const CppSemanticInventoryEntry> entries,
                                                           std::size_t projectOrdinal, std::string_view qualifiedName)
{
    std::set<std::string> symbols;
    std::set<std::string> usrs;
    for (const auto& entry : entries)
    {
        if (entry.projectOrdinal == projectOrdinal && entry.declaration.qualifiedName == qualifiedName)
        {
            if (entry.declaration.externalSymbol && !entry.declaration.externalSymbol->empty())
            {
                symbols.insert(*entry.declaration.externalSymbol);
            }
            if (entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
            {
                usrs.insert(*entry.declaration.clangUsr);
            }
        }
    }

    std::vector<CppSemanticInventoryEntry> selected;
    std::vector<std::size_t> originalIndices;
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        const auto& entry = entries[i];
        if (entry.projectOrdinal != projectOrdinal)
        {
            continue;
        }
        if (entry.declaration.qualifiedName != qualifiedName &&
            (!entry.declaration.externalSymbol || !symbols.contains(*entry.declaration.externalSymbol)) &&
            (!entry.declaration.clangUsr || !usrs.contains(*entry.declaration.clangUsr)))
        {
            continue;
        }
        selected.push_back(entry);
        originalIndices.push_back(i);
    }
    auto grouped = groupCppSemanticFunctions(selected);
    if (auto* failure = std::get_if<CppSemanticFunctionGroupFailure>(&grouped))
    {
        failure->firstIndex = originalIndices[failure->firstIndex];
        failure->conflictingIndex = originalIndices[failure->conflictingIndex];
        return grouped;
    }
    auto& result = std::get<CppSemanticFunctionGroups>(grouped);
    std::erase_if(result.groups,
                  [&](const auto& group)
                  {
                      return selected[group.inventoryIndices.front()].declaration.qualifiedName != qualifiedName;
                  });
    std::erase_if(result.unprojectedIndices,
                  [&](std::size_t index)
                  {
                      return selected[index].declaration.qualifiedName != qualifiedName;
                  });
    for (auto& group : result.groups)
    {
        for (auto& index : group.inventoryIndices)
        {
            index = originalIndices[index];
        }
    }
    for (auto& index : result.unprojectedIndices)
    {
        index = originalIndices[index];
    }
    return grouped;
}

// EN: T10-016. An operator demand comes from an expression, not from a written namespace. As C++
//     argument-dependent lookup does, it is also looked up in every namespace that declares that operator
//     and is associated with one of its operand types.
// ES: T10-016. Una demanda de operador viene de una expresion, no de un namespace escrito. Como la
//     busqueda dependiente de argumentos de C++, tambien se busca en cada namespace que declara ese
//     operador y esta asociado a uno de los tipos de sus operandos.
static bool isCppOperatorDemandName(std::string_view name)
{
    return name.size() > 8 && name.starts_with("operator") && !std::isalnum(static_cast<unsigned char>(name[8])) &&
           name[8] != '_';
}

static bool cppOperatorNamespaceAssociatedWithOperand(const CppFunctionDeclaration& declaration,
                                                      std::string_view dotted)
{
    return std::any_of(
        declaration.parameters.begin(), declaration.parameters.end(),
        [&](const CppFunctionParameter& parameter)
        {
            const CppType* type = &parameter.type;
            // T19-007: a `T&&` operand names its type too. / Un operando `T&&` tambien nombra su tipo.
            if ((type->kind == CppTypeKind::LValueReference || type->kind == CppTypeKind::RValueReference) &&
                type->element)
            {
                type = type->element.get();
            }
            std::string owner;
            if (type->kind == CppTypeKind::Record && type->recordIdentity)
            {
                for (const auto& segment : type->recordIdentity->namespaceSegments)
                {
                    owner += (owner.empty() ? "" : ".") + segment;
                }
                return !type->recordIdentity->anonymousContext && owner == dotted;
            }
            if (type->kind != CppTypeKind::Enumeration || !type->enumIdentity)
            {
                return false;
            }
            const auto& enumQualified = type->enumIdentity->qualifiedName;
            std::vector<std::string> segments;
            for (std::size_t begin = 0; begin <= enumQualified.size();)
            {
                const auto end = enumQualified.find("::", begin);
                segments.push_back(
                    enumQualified.substr(begin, end == std::string::npos ? std::string::npos : end - begin));
                if (end == std::string::npos)
                {
                    break;
                }
                begin = end + 2;
            }
            if (segments.size() < 1 + type->enumIdentity->containingRecords.size())
            {
                return false;
            }
            segments.resize(segments.size() - 1 - type->enumIdentity->containingRecords.size());
            for (const auto& segment : segments)
            {
                owner += (owner.empty() ? "" : ".") + segment;
            }
            return !type->enumIdentity->anonymousContext && owner == dotted;
        });
}

CppSemanticDemandSelection selectCppSemanticDemands(std::span<const CppSemanticInventoryEntry> entries,
                                                    std::span<const frontend::CppFunctionDemand> demands,
                                                    bool deferConflicts)
{
    using Key = std::pair<std::size_t, std::string_view>;
    std::map<Key, std::vector<std::size_t>> byName;
    std::map<Key, std::vector<std::size_t>> bySymbol;
    std::map<Key, std::vector<std::size_t>> byUsr;
    std::unordered_map<std::string_view, std::vector<std::pair<std::size_t, std::string>>> operatorNamespacesByOpName;
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        const auto& entry = entries[i];
        byName[{entry.projectOrdinal, entry.declaration.qualifiedName}].push_back(i);
        // T10-002: an alternate qualified name (inline namespace, namespace alias, using-declaration)
        // selects the same declaration.
        for (const auto& alternate : entry.declaration.alternateQualifiedNames)
        {
            byName[{entry.projectOrdinal, alternate}].push_back(i);
        }
        if (entry.declaration.externalSymbol && !entry.declaration.externalSymbol->empty())
        {
            bySymbol[{entry.projectOrdinal, *entry.declaration.externalSymbol}].push_back(i);
        }
        if (entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
        {
            byUsr[{entry.projectOrdinal, *entry.declaration.clangUsr}].push_back(i);
        }
        if (isCppOperatorDemandName(entry.declaration.name))
        {
            auto& opNamespaces = operatorNamespacesByOpName[entry.declaration.name];
            const auto addAssociated = [&](std::string_view qualified)
            {
                const auto separator = qualified.rfind("::");
                std::string dotted;
                for (std::size_t k = 0; separator != std::string_view::npos && k < separator; ++k)
                {
                    if (qualified[k] == ':' && k + 1 < separator && qualified[k + 1] == ':')
                    {
                        dotted.push_back('.');
                        ++k;
                    }
                    else
                    {
                        dotted.push_back(qualified[k]);
                    }
                }
                if (!cppOperatorNamespaceAssociatedWithOperand(entry.declaration, dotted))
                {
                    return;
                }
                const std::pair<std::size_t, std::string> item{entry.projectOrdinal, dotted};
                if (std::find(opNamespaces.begin(), opNamespaces.end(), item) == opNamespaces.end())
                {
                    opNamespaces.push_back(std::move(item));
                }
            };
            addAssociated(entry.declaration.qualifiedName);
            for (const auto& alternate : entry.declaration.alternateQualifiedNames)
            {
                addAssociated(alternate);
            }
        }
    }
    const auto lookup = [&](std::size_t project, const std::string& qualified) -> CppSemanticFunctionGroupsResult
    {
        const auto named = byName.find({project, qualified});
        if (named == byName.end())
        {
            return CppSemanticFunctionGroups{};
        }
        std::vector<std::size_t> indices = named->second;
        for (const auto i : named->second)
        {
            const auto& external = entries[i].declaration.externalSymbol;
            if (external && !external->empty())
            {
                const auto aliases = bySymbol.find({project, *external});
                if (aliases != bySymbol.end())
                {
                    indices.insert(indices.end(), aliases->second.begin(), aliases->second.end());
                }
            }
            const auto& usr = entries[i].declaration.clangUsr;
            if (usr && !usr->empty())
            {
                const auto matching = byUsr.find({project, *usr});
                if (matching != byUsr.end())
                {
                    indices.insert(indices.end(), matching->second.begin(), matching->second.end());
                }
            }
        }
        std::sort(indices.begin(), indices.end());
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        std::vector<CppSemanticInventoryEntry> selected;
        selected.reserve(indices.size());
        for (const auto i : indices)
        {
            selected.push_back(entries[i]);
        }
        auto grouped = groupCppSemanticFunctions(selected);
        if (auto* failure = std::get_if<CppSemanticFunctionGroupFailure>(&grouped))
        {
            failure->firstIndex = indices[failure->firstIndex];
            failure->conflictingIndex = indices[failure->conflictingIndex];
            return grouped;
        }
        auto& groups = std::get<CppSemanticFunctionGroups>(grouped);
        const auto namesQualified = [&](const CppFunctionDeclaration& declaration)
        {
            return declaration.qualifiedName == qualified ||
                   std::find(declaration.alternateQualifiedNames.begin(), declaration.alternateQualifiedNames.end(),
                             qualified) != declaration.alternateQualifiedNames.end();
        };
        std::erase_if(groups.groups,
                      [&](const auto& group)
                      {
                          return !namesQualified(selected[group.inventoryIndices.front()].declaration);
                      });
        std::erase_if(groups.unprojectedIndices,
                      [&](std::size_t i)
                      {
                          return !namesQualified(selected[i].declaration);
                      });
        for (auto& group : groups.groups)
        {
            for (auto& i : group.inventoryIndices)
            {
                i = indices[i];
            }
        }
        for (auto& i : groups.unprojectedIndices)
        {
            i = indices[i];
        }
        return grouped;
    };

    // PF2: Demands come from call sites, so one project and qualified name is reached by many of them. Each
    //     pair is looked up once, and every demand that reaches it shares that lookup's candidates.
    struct SharedLookup
    {
        std::shared_ptr<const CppSemanticFunctionGroups> groups;
        std::optional<CppSemanticFunctionGroupFailure> conflict;
    };

    std::map<std::pair<std::size_t, std::string>, SharedLookup> lookups;
    const auto noCandidates = std::make_shared<const CppSemanticFunctionGroups>();
    std::vector<CppSemanticDemandCandidates> result;
    std::vector<std::string> operatorNamespacesScratch;

    // AB0 T205: the rows of a demand depend only on its visible projects, lookup namespaces and name (the operator
    //     namespaces added below too); a demand with the same three gets the rows of the first one, under its own
    //     index, instead of building every qualified name again.
    struct DemandRow
    {
        std::size_t project = 0;
        std::string namespaceName;
        std::shared_ptr<const CppSemanticFunctionGroups> groups;
        std::optional<CppSemanticFunctionGroupFailure> conflict;
    };

    std::unordered_map<std::string, std::vector<DemandRow>> rowsByLookup;
    std::string lookupKey;
    // AB0 T208: a qualified name the lookup builds is a namespace prefix, `::`, and the demand's name, or the name
    //     alone; so a name that is no key of byName and no text after a `::` of one cannot select anything, and
    //     its demand is cut before any qualified name is built. Built from the inventory of this call (the
    //     .nscppidx name index is internal to IndexedCppSession).
    std::unordered_set<std::string_view> nameTails;
    for (const auto& [key, unused] : byName)
    {
        const auto qualified = key.second;
        nameTails.insert(qualified);
        for (auto separator = qualified.find("::"); separator != std::string_view::npos;
             separator = qualified.find("::", separator + 1))
        {
            nameTails.insert(qualified.substr(separator + 2));
        }
    }
    for (std::size_t index = 0; index < demands.size(); ++index)
    {
        const auto& demand = demands[index];
        if (demand.lookupName.empty())
        {
            continue;
        }
        lookupKey.clear();
        for (const auto project : demand.visibleProjects)
        {
            lookupKey += std::to_string(project);
            lookupKey += ',';
        }
        lookupKey += '\x1f';
        for (const auto& ns : demand.lookupNamespaces)
        {
            lookupKey += ns;
            lookupKey += '\x1e';
        }
        lookupKey += '\x1f';
        lookupKey += demand.lookupName;
        if (const auto known = rowsByLookup.find(lookupKey); known != rowsByLookup.end())
        {
            basic::PhaseCounters::add("cpp.demands.select-replayed");
            for (const auto& row : known->second)
            {
                if (row.conflict)
                {
                    if (!deferConflicts)
                    {
                        return CppSemanticDemandFailure{index, *row.conflict};
                    }
                    result.push_back({index, row.project, row.namespaceName, noCandidates, *row.conflict});
                }
                else
                {
                    result.push_back({index, row.project, row.namespaceName, row.groups, std::nullopt});
                }
            }
            continue;
        }
        auto& rows = rowsByLookup[lookupKey];
        if (!nameTails.contains(demand.lookupName))
        {
            basic::PhaseCounters::add("cpp.demands.name-absent");
            continue;
        }
        std::span<const std::string> namespaces = demand.lookupNamespaces;
        if (isCppOperatorDemandName(demand.lookupName))
        {
            if (const auto opIt = operatorNamespacesByOpName.find(demand.lookupName);
                opIt != operatorNamespacesByOpName.end())
            {
                operatorNamespacesScratch = demand.lookupNamespaces;
                for (const auto& [entryProject, dotted] : opIt->second)
                {
                    if (std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), entryProject) ==
                        demand.visibleProjects.end())
                    {
                        continue;
                    }
                    if (std::find(operatorNamespacesScratch.begin(), operatorNamespacesScratch.end(), dotted) ==
                        operatorNamespacesScratch.end())
                    {
                        operatorNamespacesScratch.push_back(dotted);
                    }
                }
                namespaces = operatorNamespacesScratch;
            }
        }
        for (const auto project : demand.visibleProjects)
        {
            for (const auto& ns : namespaces)
            {
                std::string qualified;
                for (const char c : ns)
                {
                    qualified += c == '.' ? "::" : std::string(1, c);
                }
                if (!qualified.empty())
                {
                    qualified += "::";
                }
                qualified += demand.lookupName;
                auto cached = lookups.find({project, qualified});
                if (cached == lookups.end())
                {
                    auto selection = lookup(project, qualified);
                    SharedLookup shared;
                    if (auto* conflict = std::get_if<CppSemanticFunctionGroupFailure>(&selection))
                    {
                        shared.conflict = std::move(*conflict);
                    }
                    else
                    {
                        shared.groups = std::make_shared<const CppSemanticFunctionGroups>(
                            std::move(std::get<CppSemanticFunctionGroups>(selection)));
                    }
                    cached = lookups.emplace(std::make_pair(project, qualified), std::move(shared)).first;
                }
                const auto& shared = cached->second;
                if (shared.conflict)
                {
                    if (!deferConflicts)
                    {
                        return CppSemanticDemandFailure{index, *shared.conflict};
                    }
                    result.push_back({index, project, ns, noCandidates, *shared.conflict});
                    rows.push_back({project, ns, nullptr, *shared.conflict});
                    continue;
                }
                if (!shared.groups->groups.empty() || !shared.groups->unprojectedIndices.empty())
                {
                    result.push_back({index, project, ns, shared.groups, std::nullopt});
                    rows.push_back({project, ns, shared.groups, std::nullopt});
                }
            }
        }
    }
    return result;
}

std::vector<CppPublishedTemplateFunctionCandidates>
selectCppPublishedTemplateFunctions(const frontend::ProjectCompilation& compilation, const LibraryMetadata& metadata,
                                    std::span<const CppSemanticInventoryEntry> inventory)
{
    std::set<std::string> published;
    for (const auto& item : metadata.genericTemplates)
    {
        published.insert(item.canonicalKey);
    }
    std::vector<frontend::CppFunctionDemand> demands;
    std::vector<std::size_t> originalIndices;
    const auto input = compilation.cppTemplateDemands();
    for (std::size_t i = 0; i < input.size(); ++i)
    {
        if (published.contains(input[i].templateKey))
        {
            demands.push_back(input[i].demand);
            originalIndices.push_back(i);
        }
    }
    auto selected = selectCppSemanticDemands(inventory, demands, true);
    auto& matches = std::get<std::vector<CppSemanticDemandCandidates>>(selected);
    std::vector<CppPublishedTemplateFunctionCandidates> result;
    result.reserve(matches.size());
    for (auto& match : matches)
    {
        const auto original = originalIndices[match.demandIndex];
        match.demandIndex = original;
        result.push_back({input[original].templateKey, original, std::move(match)});
    }
    return result;
}

bool captureCppTemplateFunctionCandidates(const compilation::ProjectGraph& graph,
                                          std::span<const CppPublishedTemplateFunctionCandidates> candidates,
                                          std::span<const CppSemanticInventoryEntry> inventory,
                                          std::vector<metadata_detail::CDependencyFunctionSnapshot>& output,
                                          std::string& error)
{
    std::vector<metadata_detail::CDependencyFunctionSnapshot> result;
    std::set<std::tuple<std::size_t, std::size_t, std::string>> seen;
    for (const auto& candidate : candidates)
    {
        for (const auto& group : candidate.selection.candidates->groups)
        {
            for (const auto index : group.inventoryIndices)
            {
                if (index >= inventory.size())
                {
                    error = "C function candidate index is invalid";
                    return false;
                }
                const auto& entry = inventory[index];
                if (entry.projectOrdinal >= graph.projects().size())
                {
                    error = "C function candidate has no project owner";
                    return false;
                }
                const auto& project = graph.projects()[entry.projectOrdinal];
                if (entry.referenceIndex >= project.cppLibraryReferences().size())
                {
                    error = "C function candidate has no source reference";
                    return false;
                }
                if (!entry.declaration.externalLinkage && !entry.declaration.isCStaticInlineDefinition)
                {
                    continue;
                }
                // L-047: only the copies of the kind the group calls (a C inline definition or an extern "C"
                //     function). / Solo las copias del tipo que llama el grupo.
                if (group.inventoryIndices.front() < inventory.size() &&
                    inventory[group.inventoryIndices.front()].declaration.externalLinkage !=
                        entry.declaration.externalLinkage)
                {
                    continue;
                }
                const auto key = std::make_tuple(entry.projectOrdinal, entry.referenceIndex, group.symbol.mangledName);
                if (!seen.insert(key).second)
                {
                    continue;
                }
                metadata_detail::CDependencyFunctionSnapshot snapshot;
                auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
                const auto& runtime = project.cppLibraryReferences()[entry.referenceIndex].runtimePath;
                if (!runtime.empty())
                {
                    basic::Sha256Digest digest{};
                    std::uintmax_t size = 0;
                    if (!basic::sha256File(runtime, digest, size, error))
                    {
                        return false;
                    }
                    const auto name = runtime.filename().generic_u8string();
                    reference += "#dll:" + std::string(reinterpret_cast<const char*>(name.data()), name.size()) + ":" +
                                 basic::sha256Hex(digest);
                }
                if (!metadata_detail::captureCDependencyFunction(inventory, group.symbol, entry.referenceIndex,
                                                                 reference, snapshot, error))
                {
                    return false;
                }
                result.push_back(std::move(snapshot));
            }
        }
    }
    output = std::move(result);
    error.clear();
    return true;
}

// PF2: A deferred candidate exists per call site, and many call sites reach one inventory declaration; they
//     share one copy of it instead of each holding its own.
static std::shared_ptr<const CppFunctionDeclaration>
sharedCppDeclaration(std::span<const CppSemanticInventoryEntry> entries, std::size_t index,
                     std::map<std::size_t, std::shared_ptr<const CppFunctionDeclaration>>& shared)
{
    auto& declaration = shared[index];
    if (!declaration)
    {
        declaration = std::make_shared<const CppFunctionDeclaration>(entries[index].declaration);
    }
    return declaration;
}

CppDeferredFunctionResult materializeCppDeferredFunctions(std::span<const CppSemanticInventoryEntry> entries,
                                                          std::span<const frontend::CppFunctionDemand> demands,
                                                          std::span<const CppSemanticDemandCandidates> selections)
{
    std::map<std::size_t, std::shared_ptr<const CppFunctionDeclaration>> sharedDeclarations;
    std::vector<CppDeferredFunctionCandidate> result;
    // AB0 T206: the entries by project and qualified name, in inventory order, built at the first conflict; each
    //     conflict used to walk the whole inventory twice (the anchor, and every entry named like the demand).
    std::optional<std::map<std::pair<std::size_t, std::string_view>, std::vector<std::size_t>>> entriesByName;
    for (std::size_t i = 0; i < selections.size(); ++i)
    {
        const auto& selection = selections[i];
        if (selection.demandIndex >= demands.size())
        {
            return CppDeferredFunctionFailure{i, "demand index is out of range"};
        }
        const auto& demand = demands[selection.demandIndex];
        if (!demand.syntax || demand.lookupName.empty() ||
            std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), selection.projectOrdinal) ==
                demand.visibleProjects.end() ||
            (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), selection.namespaceName) ==
                 demand.lookupNamespaces.end() &&
             !isCppOperatorDemandName(demand.lookupName)))
        {
            return CppDeferredFunctionFailure{i, "selection does not belong to the demand"};
        }
        std::string qualified;
        for (const char c : selection.namespaceName)
        {
            qualified += c == '.' ? "::" : std::string(1, c);
        }
        if (!qualified.empty())
        {
            qualified += "::";
        }
        qualified += demand.lookupName;
        if (selection.deferredConflict)
        {
            const auto& conflict = *selection.deferredConflict;
            if (conflict.firstIndex >= entries.size() || conflict.conflictingIndex >= entries.size() ||
                conflict.message.empty() || entries[conflict.firstIndex].projectOrdinal != selection.projectOrdinal ||
                entries[conflict.conflictingIndex].projectOrdinal != selection.projectOrdinal ||
                !selection.candidates->groups.empty() || !selection.candidates->unprojectedIndices.empty())
            {
                return CppDeferredFunctionFailure{i, "invalid deferred C/C++ conflict"};
            }
            if (!entriesByName)
            {
                entriesByName.emplace();
                for (std::size_t entryIndex = 0; entryIndex < entries.size(); ++entryIndex)
                {
                    (*entriesByName)[{entries[entryIndex].projectOrdinal,
                                      entries[entryIndex].declaration.qualifiedName}]
                        .push_back(entryIndex);
                }
            }
            static const std::vector<std::size_t> noEntries;
            const auto namedIt = entriesByName->find({selection.projectOrdinal, std::string_view(qualified)});
            const auto& namedEntries = namedIt != entriesByName->end() ? namedIt->second : noEntries;
            if (namedEntries.empty())
            {
                return CppDeferredFunctionFailure{i, "conflict does not belong to the demand"};
            }
            const auto anchor = entries.begin() + static_cast<std::ptrdiff_t>(namedEntries.front());
            const auto relevant = [&](const CppSemanticInventoryEntry& source)
            {
                if (source.declaration.qualifiedName == qualified)
                {
                    return true;
                }
                return std::any_of(
                    namedEntries.begin(), namedEntries.end(),
                    [&](std::size_t namedIndex)
                    {
                        const auto& named = entries[namedIndex];
                        return named.projectOrdinal == selection.projectOrdinal &&
                               named.declaration.qualifiedName == qualified &&
                               ((source.declaration.externalSymbol && !source.declaration.externalSymbol->empty() &&
                                 named.declaration.externalSymbol == source.declaration.externalSymbol) ||
                                (source.declaration.clangUsr && !source.declaration.clangUsr->empty() &&
                                 named.declaration.clangUsr == source.declaration.clangUsr));
                    });
            };
            if (!relevant(entries[conflict.firstIndex]) || !relevant(entries[conflict.conflictingIndex]))
            {
                return CppDeferredFunctionFailure{i, "conflict declarations do not belong to the demand"};
            }
            std::vector<CppConflictingFunctionOrigin> origins;
            for (const auto sourceIndex : {conflict.firstIndex, conflict.conflictingIndex})
            {
                if (!origins.empty() && sourceIndex == conflict.firstIndex)
                {
                    continue;
                }
                const auto& source = entries[sourceIndex];
                origins.push_back(
                    {source.projectOrdinal, source.referenceIndex, source.projectFile, source.declaration});
            }
            const auto anchorIndex = static_cast<std::size_t>(anchor - entries.begin());
            result.push_back({demand.syntax, demand.directCall, demand.projectOrdinal, anchor->projectOrdinal,
                              anchor->referenceIndex, anchor->projectFile,
                              sharedCppDeclaration(entries, anchorIndex, sharedDeclarations),
                              "conflicting C/C++ declarations: " + conflict.message, std::move(origins)});
            continue;
        }
        for (const auto entryIndex : selection.candidates->unprojectedIndices)
        {
            if (entryIndex >= entries.size())
            {
                return CppDeferredFunctionFailure{i, "inventory index is out of range"};
            }
            const auto& entry = entries[entryIndex];
            const auto* failure = std::get_if<CppSemanticFunctionFailure>(&entry.projection);
            if (!failure || failure->message.empty() || entry.projectOrdinal != selection.projectOrdinal ||
                entry.declaration.qualifiedName != qualified)
            {
                return CppDeferredFunctionFailure{i, "inventory entry does not match the unprojected candidate"};
            }
            result.push_back({demand.syntax,
                              demand.directCall,
                              demand.projectOrdinal,
                              entry.projectOrdinal,
                              entry.referenceIndex,
                              entry.projectFile,
                              sharedCppDeclaration(entries, entryIndex, sharedDeclarations),
                              failure->message,
                              {}});
        }
    }
    return result;
}

static bool provideCppSemanticFunctionsImpl(const compilation::ProjectGraph& graph,
                                            std::span<const CppProjectSessions> projects,
                                            const frontend::ProjectNameLookup* lookup,
                                            std::span<const frontend::CppFunctionDemand> demands,
                                            std::vector<frontend::NamespaceFunctionSymbol>& projected,
                                            std::vector<CppDeferredFunctionCandidate>& deferred, std::string& error)
{
    // Deduplicate non-direct demands (operator expressions and identifier value reads) so large
    // projects do not materialize millions of identical CppDeferredFunctionCandidate copies
    // across thousands of operator/identifier AST nodes. Direct calls keep every call-site demand.
    std::vector<frontend::CppFunctionDemand> reducedDemands;
    reducedDemands.reserve(demands.size());
    std::set<std::tuple<std::size_t, std::vector<std::size_t>, std::string>> seenOperatorDemands;
    std::set<std::tuple<std::size_t, std::vector<std::size_t>, std::vector<std::string>, std::string>>
        seenNonDirectDemands;
    for (const auto& demand : demands)
    {
        if (demand.lookupName.empty())
        {
            continue;
        }
        if (demand.directCall)
        {
            reducedDemands.push_back(demand);
            continue;
        }
        if (isCppOperatorDemandName(demand.lookupName))
        {
            if (seenOperatorDemands.emplace(demand.projectOrdinal, demand.visibleProjects, demand.lookupName).second)
            {
                reducedDemands.push_back(demand);
            }
            continue;
        }
        if (seenNonDirectDemands
                .emplace(demand.projectOrdinal, demand.visibleProjects, demand.lookupNamespaces, demand.lookupName)
                .second)
        {
            reducedDemands.push_back(demand);
        }
    }

    // AB0 T205: the inventory pass and the pre-filter below only build name sets from the demands: the first
    //     demand of each distinct lookup gives the same sets (distinctCppDemandsByLookup).
    const auto lookupDemands = distinctCppDemandsByLookup(reducedDemands);
    auto inventory = collectDemandedCppSemanticFunctions(graph, projects, lookupDemands);
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&inventory))
    {
        error = "C/C++ function collection failed for project '" + failure->projectFile.generic_string() +
                "', reference " + std::to_string(failure->referenceIndex) + ": " + failure->message;
        return false;
    }
    auto& entries = std::get<std::vector<CppSemanticInventoryEntry>>(inventory);
    if (lookup)
    {
        if (!lookup->isBuilt())
        {
            error = "C/C++ record function projection requires completed name lookup";
            return false;
        }
        // T08-02: pre-filter raw declarations against demands (plus same-project externalSymbol/clangUsr
        // aliases that selectCppSemanticDemands merges) before running projectCppSemanticFunctionWithRecords.
        std::vector<std::uint8_t> candidateEntry(entries.size(), 0);
        bool anyCandidateNeedsRecordProjection = false;
        if (!reducedDemands.empty() && !entries.empty())
        {
            std::unordered_map<std::size_t, std::unordered_set<std::string>> demandedQualifiedByProject;
            std::unordered_map<std::size_t, std::unordered_set<std::string_view>> demandedOperatorsByProject;
            for (const auto& demand : lookupDemands)
            {
                if (demand.lookupName.empty())
                {
                    continue;
                }
                const bool isOperator = isCppOperatorDemandName(demand.lookupName);
                for (const auto project : demand.visibleProjects)
                {
                    if (isOperator)
                    {
                        demandedOperatorsByProject[project].insert(demand.lookupName);
                    }
                    auto& qualifiedSet = demandedQualifiedByProject[project];
                    for (const auto& ns : demand.lookupNamespaces)
                    {
                        std::string qualified;
                        qualified.reserve(ns.size() + demand.lookupName.size() + 4);
                        for (const char c : ns)
                        {
                            if (c == '.')
                            {
                                qualified += "::";
                            }
                            else
                            {
                                qualified.push_back(c);
                            }
                        }
                        if (!qualified.empty())
                        {
                            qualified += "::";
                        }
                        qualified += demand.lookupName;
                        qualifiedSet.insert(std::move(qualified));
                    }
                }
            }
            std::unordered_map<std::size_t, std::unordered_set<std::string_view>> candidateSymbolsByProject;
            std::unordered_map<std::size_t, std::unordered_set<std::string_view>> candidateUsrsByProject;
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                const auto& entry = entries[i];
                bool matched = false;
                if (isCppOperatorDemandName(entry.declaration.name))
                {
                    if (const auto opIt = demandedOperatorsByProject.find(entry.projectOrdinal);
                        opIt != demandedOperatorsByProject.end() && opIt->second.contains(entry.declaration.name))
                    {
                        matched = true;
                    }
                }
                if (!matched)
                {
                    if (const auto qualIt = demandedQualifiedByProject.find(entry.projectOrdinal);
                        qualIt != demandedQualifiedByProject.end())
                    {
                        if (qualIt->second.contains(entry.declaration.qualifiedName))
                        {
                            matched = true;
                        }
                        else
                        {
                            for (const auto& alternate : entry.declaration.alternateQualifiedNames)
                            {
                                if (qualIt->second.contains(alternate))
                                {
                                    matched = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (!matched)
                {
                    continue;
                }
                candidateEntry[i] = 1;
                if (std::holds_alternative<CppSemanticFunctionFailure>(entry.projection))
                {
                    anyCandidateNeedsRecordProjection = true;
                }
                if (entry.declaration.externalSymbol && !entry.declaration.externalSymbol->empty())
                {
                    candidateSymbolsByProject[entry.projectOrdinal].insert(*entry.declaration.externalSymbol);
                }
                if (entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
                {
                    candidateUsrsByProject[entry.projectOrdinal].insert(*entry.declaration.clangUsr);
                }
            }
            if (!candidateSymbolsByProject.empty() || !candidateUsrsByProject.empty())
            {
                for (std::size_t i = 0; i < entries.size(); ++i)
                {
                    if (candidateEntry[i])
                    {
                        continue;
                    }
                    const auto& entry = entries[i];
                    bool aliasMatched = false;
                    if (entry.declaration.externalSymbol && !entry.declaration.externalSymbol->empty())
                    {
                        if (const auto it = candidateSymbolsByProject.find(entry.projectOrdinal);
                            it != candidateSymbolsByProject.end() &&
                            it->second.contains(*entry.declaration.externalSymbol))
                        {
                            aliasMatched = true;
                        }
                    }
                    if (!aliasMatched && entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
                    {
                        if (const auto it = candidateUsrsByProject.find(entry.projectOrdinal);
                            it != candidateUsrsByProject.end() && it->second.contains(*entry.declaration.clangUsr))
                        {
                            aliasMatched = true;
                        }
                    }
                    if (aliasMatched)
                    {
                        candidateEntry[i] = 1;
                        if (std::holds_alternative<CppSemanticFunctionFailure>(entry.projection))
                        {
                            anyCandidateNeedsRecordProjection = true;
                        }
                    }
                }
            }
        }
        if (anyCandidateNeedsRecordProjection)
        {
            auto cached = getOrBuildCppRecordInventoryCache(graph, projects);
            if (const auto* failure = std::get_if<std::string>(&cached))
            {
                error = "C/C++ record collection failed: " + *failure;
                return false;
            }
            const auto& cache = *std::get<std::shared_ptr<const CppRecordInventoryCache>>(cached);
            CppRecordGroups groups;
            groups.unprojectedIndices = cache.groups.unprojectedIndices;
            for (const auto& group : cache.groups.groups)
            {
                const auto ordinal = lookup->typeOrdinalForIdentity(group.identity.key());
                const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
                const bool reconciled = lookup->isReconciledCppTypeIdentity(group.identity.key());
                if (imported && (reconciled || (imported->projectOrdinal == group.projectOrdinal &&
                                                imported->identity.key() == group.identity.key())))
                {
                    groups.groups.push_back(group);
                }
            }
            // EN: T19-003. A macro expansion session of a precompiled project declares no records: the records of its
            //     wrappers are the project's C records imported from its catalogue, by Clang identity.
            // ES: T19-003. Una sesion de expansion de macros de un proyecto precompilado no declara records: los
            // records
            //     de sus envoltorios son los records C del proyecto importados de su catalogo, por identidad de Clang.
            std::set<std::size_t> macroProjects;
            for (const auto& group : projects)
            {
                if (std::any_of(group.sessions.begin(), group.sessions.end(),
                                [](const auto& session)
                                {
                                    return session && session->optionsSnapshot().macroExpansionOnly;
                                }))
                {
                    for (std::size_t ordinal = 0; ordinal < graph.projects().size(); ++ordinal)
                    {
                        std::error_code ec;
                        if (std::filesystem::equivalent(group.projectFile, graph.projects()[ordinal].projectFile(),
                                                        ec) &&
                            !ec)
                        {
                            macroProjects.insert(ordinal);
                            break;
                        }
                    }
                }
            }
            if (!macroProjects.empty())
            {
                for (std::size_t ordinal = 0; ordinal < lookup->namedTypes().size(); ++ordinal)
                {
                    const auto* imported = lookup->cppImportedType(ordinal);
                    if (!imported || !imported->clangUsr || !macroProjects.contains(imported->projectOrdinal) ||
                        (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
                         imported->origin != frontend::CppImportedTypeOrigin::CUnion &&
                         imported->origin != frontend::CppImportedTypeOrigin::CppRecord))
                    {
                        continue;
                    }
                    const bool present = std::any_of(groups.groups.begin(), groups.groups.end(),
                                                     [&](const auto& group)
                                                     {
                                                         return group.projectOrdinal == imported->projectOrdinal &&
                                                                group.identity.key() == imported->identity.key();
                                                     });
                    if (!present)
                    {
                        groups.groups.push_back({imported->projectOrdinal,
                                                 imported->identity,
                                                 {},
                                                 imported->isIncomplete ? CppRecordGroupStatus::ForwardOnly
                                                                        : CppRecordGroupStatus::OneDefinition,
                                                 imported->clangUsr});
                    }
                }
            }
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                if (!candidateEntry[i])
                {
                    continue;
                }
                auto& entry = entries[i];
                if (std::holds_alternative<CppSemanticFunctionFailure>(entry.projection) &&
                    entry.projectOrdinal < graph.projects().size())
                {
                    entry.projection = projectCppSemanticFunctionWithRecords(
                        entry.declaration, entry.projectOrdinal, graph.projects()[entry.projectOrdinal].moduleName(),
                        groups, lookup);
                }
            }
        }
    }
    auto selection = selectCppSemanticDemands(entries, reducedDemands, true);
    if (const auto* failure = std::get_if<CppSemanticDemandFailure>(&selection))
    {
        error = "C/C++ function conflict for demand " + std::to_string(failure->demandIndex) + ": " +
                failure->conflict.message;
        return false;
    }
    auto& matches = std::get<std::vector<CppSemanticDemandCandidates>>(selection);
    auto materialized = materializeCppDeferredFunctions(entries, reducedDemands, matches);
    if (const auto* failure = std::get_if<CppDeferredFunctionFailure>(&materialized))
    {
        error =
            "C/C++ deferred function selection " + std::to_string(failure->selectionIndex) + ": " + failure->message;
        return false;
    }
    std::vector<frontend::NamespaceFunctionSymbol> result;
    std::set<std::tuple<std::size_t, std::string, std::string>> seen;
    for (auto& match : matches)
    {
        for (const auto& group : match.candidates->groups)
        {
            const auto& symbol = group.symbol;
            if (!seen.emplace(symbol.projectOrdinal, symbol.namespaceName, symbol.mangledName).second)
            {
                continue;
            }
            // EN: X2-05. The hidden direct variant of a by-value adapter: the original symbol, which the call of
            //     a prvalue argument reaches (ProjectOopHirModel::ownCppTemporaries); no name lookup finds it.
            // ES: X2-05. La variante directa oculta de un adaptador por valor: el simbolo original, que alcanza la
            //     llamada con un argumento prvalue; ninguna busqueda por nombre la encuentra.
            std::optional<frontend::NamespaceFunctionSymbol> direct;
            if (!symbol.cppByValueDirectSymbol.empty())
            {
                direct = symbol;
                direct->name = "__nsc_cpp_byvalue_direct_" + symbol.name;
                direct->signatureKey = "__nsc_cpp_byvalue_direct_" + symbol.signatureKey;
                direct->mangledName = symbol.cppByValueDirectSymbol;
                direct->cppDllImport = symbol.cppByValueDirectDllImport;
                direct->cppCanonicalIdentity = symbol.cppByValueDirectSymbol + "|" + symbol.cppCanonicalIdentity;
                if (direct->cppClangUsr)
                {
                    *direct->cppClangUsr += "-direct";
                }
                direct->cppAlternateNamespaces.clear();
                direct->cppByValueDirect = true;
            }
            result.push_back(symbol);
            if (direct)
            {
                result.push_back(std::move(*direct));
            }
        }
    }
    projected = std::move(result);
    deferred = std::move(std::get<std::vector<CppDeferredFunctionCandidate>>(materialized));
    error.clear();
    return true;
}

bool provideCppSemanticFunctions(const compilation::ProjectGraph& graph, std::span<const CppProjectSessions> projects,
                                 std::span<const frontend::CppFunctionDemand> demands,
                                 std::vector<frontend::NamespaceFunctionSymbol>& projected,
                                 std::vector<CppDeferredFunctionCandidate>& deferred, std::string& error)
{
    return provideCppSemanticFunctionsImpl(graph, projects, nullptr, demands, projected, deferred, error);
}

bool provideExperimentalCppFunctionsWithRecords(const compilation::ProjectGraph& graph,
                                                std::span<const CppProjectSessions> projects,
                                                const frontend::ProjectNameLookup& lookup,
                                                std::span<const frontend::CppFunctionDemand> demands,
                                                std::vector<frontend::NamespaceFunctionSymbol>& projected,
                                                std::vector<CppDeferredFunctionCandidate>& deferred, std::string& error)
{
    return provideCppSemanticFunctionsImpl(graph, projects, &lookup, demands, projected, deferred, error);
}

bool provideCppFunctionsWithPrecompiledCatalogs(const compilation::ProjectGraph& graph,
                                                std::span<const CppProjectSessions> projects,
                                                std::span<const frontend::PrecompiledSyntaxModule> modules,
                                                const frontend::ProjectNameLookup& lookup,
                                                std::span<const frontend::CppFunctionDemand> demands,
                                                std::vector<frontend::NamespaceFunctionSymbol>& projected,
                                                std::vector<CppDeferredFunctionCandidate>& deferred, std::string& error)
{
    std::vector<frontend::NamespaceFunctionSymbol> result;
    std::vector<CppDeferredFunctionCandidate> unresolved;
    if (!provideExperimentalCppFunctionsWithRecords(graph, projects, lookup, demands, result, unresolved, error))
    {
        return false;
    }
    std::map<std::string, std::size_t> owners;
    std::set<std::string> ambiguous;
    for (std::size_t i = 0; i < graph.projects().size(); ++i)
    {
        if (!owners.emplace(graph.projects()[i].moduleName(), i).second)
        {
            ambiguous.insert(graph.projects()[i].moduleName());
        }
    }

    struct IndexedDemand
    {
        bool isOperator = false;
        std::unordered_set<std::size_t> visibleProjects;
        std::unordered_set<std::string_view> lookupNamespaces;
    };

    std::unordered_map<std::string_view, std::vector<IndexedDemand>> demandsByName;
    demandsByName.reserve(demands.size());
    for (const auto& demand : demands)
    {
        IndexedDemand indexed;
        indexed.isOperator = isCppOperatorDemandName(demand.lookupName);
        indexed.visibleProjects.insert(demand.visibleProjects.begin(), demand.visibleProjects.end());
        if (!indexed.isOperator)
        {
            for (const auto& ns : demand.lookupNamespaces)
            {
                indexed.lookupNamespaces.insert(ns);
            }
        }
        demandsByName[demand.lookupName].push_back(std::move(indexed));
    }
    std::unordered_map<std::string, std::size_t> resultByProjectAndMangled;
    resultByProjectAndMangled.reserve(result.size());
    // Maps (mangledName + '\0' + cppClangUsr) -> unique cppCanonicalIdentity (nullopt if multiple distinct identities).
    std::unordered_map<std::string, std::optional<std::string>> canonicalByMangledAndUsr;
    canonicalByMangledAndUsr.reserve(result.size());
    for (std::size_t i = 0; i < result.size(); ++i)
    {
        const auto& other = result[i];
        resultByProjectAndMangled.try_emplace(std::to_string(other.projectOrdinal) + '\0' + other.mangledName, i);
        if (other.cppClangUsr && !other.cppClangUsr->empty())
        {
            auto [it, inserted] = canonicalByMangledAndUsr.try_emplace(other.mangledName + '\0' + *other.cppClangUsr,
                                                                       other.cppCanonicalIdentity);
            if (!inserted && it->second.has_value() && *it->second != other.cppCanonicalIdentity)
            {
                it->second.reset();
            }
        }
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
            return false;
        }
        for (const auto& function : dependencies.functions)
        {
            const auto owner = owners.find(function.moduleName);
            if (owner == owners.end() || ambiguous.contains(function.moduleName))
            {
                error = "precompiled C function owner is missing or ambiguous: " + function.moduleName;
                return false;
            }
            const auto demandBucket = demandsByName.find(function.declaration.name);
            if (demandBucket == demandsByName.end())
            {
                continue;
            }
            std::string functionNamespace;
            const auto separator = function.declaration.qualifiedName.rfind("::");
            if (separator != std::string::npos)
            {
                const auto cppNamespace = function.declaration.qualifiedName.substr(0, separator);
                for (std::size_t i = 0; i < cppNamespace.size(); ++i)
                {
                    if (cppNamespace[i] == ':' && i + 1 < cppNamespace.size() && cppNamespace[i + 1] == ':')
                    {
                        functionNamespace.push_back('.');
                        ++i;
                    }
                    else
                    {
                        functionNamespace.push_back(cppNamespace[i]);
                    }
                }
            }
            // T10-002: the alternate qualified names of the declaration are demanded like its own name.
            std::vector<std::string> functionNamespaces{functionNamespace};
            for (const auto& alternate : function.declaration.alternateQualifiedNames)
            {
                // EN: T19-005. An alternate without a namespace (`using T::f;` or `using namespace T;` in the
                //     global namespace) is demanded from the global namespace.
                // ES: T19-005. Un nombre alterno sin namespace se pide desde el namespace global.
                const auto end = alternate.rfind("::");
                if (end == std::string::npos)
                {
                    if (alternate == function.declaration.name)
                    {
                        functionNamespaces.push_back({});
                    }
                    continue;
                }
                std::string dotted;
                for (std::size_t i = 0; i < end; ++i)
                {
                    if (alternate[i] == ':' && i + 1 < end && alternate[i + 1] == ':')
                    {
                        dotted.push_back('.');
                        ++i;
                    }
                    else
                    {
                        dotted.push_back(alternate[i]);
                    }
                }
                functionNamespaces.push_back(std::move(dotted));
            }
            bool demanded = false;
            for (const auto& demand : demandBucket->second)
            {
                // T10-016: a saved operator was selected through the namespaces associated with its
                // operands.
                if (!demand.visibleProjects.contains(owner->second))
                {
                    continue;
                }
                if (demand.isOperator || std::any_of(functionNamespaces.begin(), functionNamespaces.end(),
                                                     [&](const std::string& ns)
                                                     {
                                                         return demand.lookupNamespaces.contains(ns);
                                                     }))
                {
                    demanded = true;
                    break;
                }
            }
            if (!demanded)
            {
                continue;
            }
            auto restored = projectCppPrecompiledCFunction(function, records, owner->second, function.moduleName,
                                                           "x86_64-pc-windows-msvc", lookup);
            const auto* failure = std::get_if<CppSemanticFunctionFailure>(&restored);
            if (failure)
            {
                error = "precompiled C function cannot be projected: " + failure->message;
                return false;
            }
            auto value = std::move(std::get<frontend::NamespaceFunctionSymbol>(restored));
            value.cppMicrosoftVolatileSemantics = function.microsoftVolatileSemantics;
            const auto dllMarker = function.referenceIdentity.rfind("#dll:");
            if (dllMarker != std::string::npos)
            {
                value.cppDllRuntimeIdentity = function.referenceIdentity.substr(dllMarker + 5);
            }
            if (function.declaration.externalLinkage && function.declaration.languageLinkage == CppLanguageLinkage::C &&
                value.cppClangUsr && !value.cppClangUsr->empty())
            {
                const auto conflictIt = canonicalByMangledAndUsr.find(value.mangledName + '\0' + *value.cppClangUsr);
                if (conflictIt != canonicalByMangledAndUsr.end() &&
                    (!conflictIt->second.has_value() || *conflictIt->second != value.cppCanonicalIdentity))
                {
                    error = "conflicting C function declarations across precompiled library and header: " + value.name;
                    return false;
                }
            }
            const std::string projectMangledKey = std::to_string(value.projectOrdinal) + '\0' + value.mangledName;
            const auto existingIt = resultByProjectAndMangled.find(projectMangledKey);
            if (existingIt != resultByProjectAndMangled.end())
            {
                auto& existing = result[existingIt->second];
                if (existing.cppCanonicalIdentity != value.cppCanonicalIdentity ||
                    existing.cppClangUsr != value.cppClangUsr)
                {
                    error = "conflicting precompiled C function: " + value.name;
                    return false;
                }
                // EN: T08-D13b. Two producer references with different volatile modes leave the mode unknown.
                // ES: T08-D13b. Dos referencias del productor con modos volatile distintos dejan el modo desconocido.
                if (existing.cppMicrosoftVolatileSemantics != value.cppMicrosoftVolatileSemantics)
                {
                    existing.cppMicrosoftVolatileSemantics.reset();
                }
                continue;
            }
            const std::size_t newIndex = result.size();
            resultByProjectAndMangled.emplace(projectMangledKey, newIndex);
            if (value.cppClangUsr && !value.cppClangUsr->empty())
            {
                auto [it, inserted] = canonicalByMangledAndUsr.try_emplace(
                    value.mangledName + '\0' + *value.cppClangUsr, value.cppCanonicalIdentity);
                if (!inserted && it->second.has_value() && *it->second != value.cppCanonicalIdentity)
                {
                    it->second.reset();
                }
            }
            result.push_back(std::move(value));
        }
    }
    // EN: R1-05. The producer's boundary contracts apply to its functions as in the producer's own project: the same
    //     mapping as the direct import (nullability, Retained bound, Transfer, owned result and its release).
    // ES: R1-05. Los contratos de frontera del productor se aplican a sus funciones como en su propio proyecto: la
    //     misma correspondencia que la importacion directa (nulidad, limite Retained, Transfer, resultado con dueno).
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
            return false;
        }
        for (const auto& saved : dependencies.contracts)
        {
            const auto owner = owners.find(saved.moduleName);
            if (owner == owners.end() || ambiguous.contains(saved.moduleName))
            {
                error = "precompiled C contract owner is missing or ambiguous: " + saved.moduleName;
                return false;
            }
            const auto& contract = saved.contract;
            for (auto& symbol : result)
            {
                if (symbol.projectOrdinal != owner->second)
                {
                    continue;
                }
                std::string qualified;
                for (const char c : symbol.namespaceName)
                {
                    if (c == '.')
                    {
                        qualified += "::";
                    }
                    else
                    {
                        qualified += c;
                    }
                }
                if (!qualified.empty())
                {
                    qualified += "::";
                }
                qualified += symbol.name;
                if (contract.function != symbol.name && contract.function != qualified)
                {
                    continue;
                }
                if (contract.parameter && *contract.parameter >= symbol.parameters.size())
                {
                    error = "precompiled contract of '" + contract.function + "' names a missing parameter";
                    return false;
                }
                if (!contract.parameter)
                {
                    symbol.cppOwnedRelease = contract.release;
                    continue;
                }
                auto& parameter = symbol.parameters[*contract.parameter];
                using K = CppContractKind;
                if (contract.kind == K::NonNull || (contract.kind == K::Out && !contract.optional))
                {
                    parameter.pointerNullable = false;
                }
                else if (contract.kind == K::Nullable || (contract.kind == K::Out && contract.optional))
                {
                    parameter.pointerNullable = true;
                }
                else if (contract.kind == K::Retained)
                {
                    parameter.cppRetainedUntil = contract.until;
                }
                else if (contract.kind == K::Transfer)
                {
                    parameter.cppTransfer = true;
                }
            }
        }
    }
    projected = std::move(result);
    deferred = std::move(unresolved);
    error.clear();
    return true;
}
} // namespace nativesharp::interop

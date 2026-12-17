#pragma once

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/Basic/FileId.h"
#include "nativesharp/Basic/SourceRange.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectInheritanceModel.h"
#include "nativesharp/Frontend/ProjectInterfaceModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectCallableBindingIndex.h"
#include "nativesharp/Frontend/ProjectCallableAnalysisContext.h"
#include "nativesharp/Frontend/ProjectCallableAnalysisResult.h"
#include "nativesharp/Frontend/ProjectCallableAnalysisStatistics.h"
#include "nativesharp/Frontend/MethodExpressionTypeBinding.h"
#include "nativesharp/Frontend/MethodEscapeOrigin.h"
#include "nativesharp/Frontend/OwnershipFlowSnapshot.h"
#include "nativesharp/Frontend/ProjectConstructionSite.h"
#include "nativesharp/Frontend/ProjectOwnershipFlowStatistics.h"
#include "nativesharp/Frontend/ProjectEscapePropagationStatistics.h"
#include "nativesharp/Frontend/ProjectMethodBodyBuildOptions.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Sema/ExpressionInfo.h"
#include "nativesharp/Frontend/MethodAggregateInitializerEntryBinding.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
// L-091: classification of a C++ braced initializer list (`{}`, `{{...}}`, `{ {k, v}, ... }`, `Type{...}`).
enum class CppBracedInitKind
{
    None,
    DefaultConstruct,
    DirectConstruct,
    SingleValueUnwrap,
    ArrayElements,
    SequenceInsert,
    MapEntries
};

struct CppBracedInitElementBinding final
{
    const ast::AstNode* valueSyntax = nullptr;
    ProjectImplicitConversion valueConversion;
    const ast::AstNode* keySyntax = nullptr;
    ProjectImplicitConversion keyConversion;
    std::optional<std::size_t> callMemberOrdinal;
    std::optional<std::size_t> assignFunctionOrdinal;
    bool assignRightByAddress = false;
    bool assignRightHasConversion = false;
    ProjectImplicitConversion assignRightConversion;
};

struct MethodAggregateInitializerBinding final
{
    const ast::AstNode* syntax = nullptr;
    std::string targetTypeKey;
    bool generalized = false;
    std::vector<MethodAggregateInitializerEntryBinding> entries;
    CppBracedInitKind cppKind = CppBracedInitKind::None;
    std::optional<std::size_t> cppTargetTypeOrdinal;
    std::optional<std::size_t> cppConstructorOrdinal;
    std::string cppElementTypeKey;
    std::vector<CppBracedInitElementBinding> cppElements;
};
} // namespace nativesharp::frontend

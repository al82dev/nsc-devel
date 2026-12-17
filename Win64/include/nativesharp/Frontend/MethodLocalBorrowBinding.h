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
#include "nativesharp/Frontend/MethodLocalBorrowSourceKind.h"
#include "nativesharp/Frontend/MethodBorrowState.h"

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
struct MethodLocalBorrowBinding final
{
    MethodLocalBorrowSourceKind sourceKind = MethodLocalBorrowSourceKind::OwnerLocal;
    MethodBorrowState state = MethodBorrowState::Valid;
    const ast::AstNode* syntax = nullptr;
    std::size_t methodMemberOrdinal = 0;
    std::size_t localOrdinal = 0;
    std::size_t creationScopeOrdinal = 0;
    std::size_t maximumValidScopeOrdinal = 0;
    std::optional<std::size_t> sourceLocalOrdinal;
    std::optional<std::size_t> sourceParameterOrdinal;
    std::optional<std::size_t> sourceOwnerLocalOrdinal;
    std::optional<std::size_t> sourceOwnerParameterOrdinal;
    // T41: a borrowed local may be reassigned along different control-flow paths.  Keep every
    // possible owner root; replacing the old root would make a later move/return check unsound.
    std::vector<std::size_t> possibleSourceOwnerLocalOrdinals;
    std::vector<std::size_t> possibleSourceOwnerParameterOrdinals;
    std::string typeKey;
    // L-044: the borrowed result of an instance call; while it is alive, its owner takes no other call or field
    //     write. / El resultado borrowed de una llamada de instancia; mientras vive, su dueno no recibe otra llamada.
    bool fromInstanceCall = false;
};
} // namespace nativesharp::frontend

#pragma once

#include "HirExpressionStatementMachineCommon.h"

namespace nativesharp::frontend::internal
{
struct AllocatorConstructionChild final
{
    const ast::AstNode* syntax = nullptr;
    bool addressContext = false;
};
} // namespace nativesharp::frontend::internal

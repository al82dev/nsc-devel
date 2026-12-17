#pragma once

#include "HirExpressionStatementMachineCommon.h"

namespace nativesharp::frontend::internal
{
struct EventInvokeChild final
{
    const ast::AstNode* syntax = nullptr;
    bool addressContext = false;
};
} // namespace nativesharp::frontend::internal

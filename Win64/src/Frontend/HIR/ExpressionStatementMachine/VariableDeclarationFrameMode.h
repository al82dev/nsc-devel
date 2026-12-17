#pragma once

#include "HirExpressionStatementMachineCommon.h"

namespace nativesharp::frontend::internal
{
enum class VariableDeclarationFrameMode : std::uint8_t
{
    NoChild,
    Initializer,
    ImplicitConstruction,
    VlaSingle,
    VlaExtents,
    Ready,
};
} // namespace nativesharp::frontend::internal

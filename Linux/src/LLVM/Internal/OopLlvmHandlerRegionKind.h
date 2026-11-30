#pragma once

namespace nativesharp::llvm_backend
{
// Whether the code being lowered handles an exception (Catch) or cleans up while it propagates (Cleanup).
enum class HandlerRegionKind
{
    Catch,
    Cleanup
};
}

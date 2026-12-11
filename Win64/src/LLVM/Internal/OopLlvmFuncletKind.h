#pragma once

namespace nativesharp::llvm_backend
{
enum class FuncletKind
{
    Catch,
    CppCatch,
    Cleanup
};
}

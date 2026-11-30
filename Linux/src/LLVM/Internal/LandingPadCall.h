#pragma once

namespace nativesharp::llvm_backend
{
// A call into C code made inside a protected region (LandingPadCompletion turns it into an invoke): `call` is the
// call instruction and `unwindDestination` the exception dispatch where an exception leaving it arrives.
struct LandingPadCall final
{
    void* call = nullptr;
    void* unwindDestination = nullptr;
};
}

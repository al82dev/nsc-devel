#pragma once

#include <llvm/ADT/StringRef.h>
#include <llvm/Support/SHA256.h>

#include <string>

namespace nativesharp::interop::detail
{
// The running hash of what the preprocessor decided while it read a translation unit: conditional results,
// include probes and every token. Two parses with the same trace saw the same preprocessed input.
struct PreprocessingTrace
{
    llvm::SHA256 hash;
    bool hasUnstableBuiltin = false;
    void record(llvm::StringRef kind, llvm::StringRef value)
    {
        hash.update(std::to_string(kind.size()));
        hash.update(":");
        hash.update(kind);
        hash.update(std::to_string(value.size()));
        hash.update(":");
        hash.update(value);
    }
};
}

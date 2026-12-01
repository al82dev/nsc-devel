#include "ClangPreprocessingTraceCallbacks.h"

namespace nativesharp::interop::detail
{
void attachPreprocessingTrace(clang::Preprocessor& preprocessor, std::shared_ptr<PreprocessingTrace> trace)
{
    preprocessor.addPPCallbacks(std::make_unique<TraceCallbacks>(trace));
    preprocessor.setTokenWatcher([trace, &preprocessor](const clang::Token& token) {
        if (token.isAnnotation()) return;
        trace->record("token-kind", std::to_string(static_cast<int>(token.getKind())));
        trace->record("token-spelling", preprocessor.getSpelling(token));
    });
}
}

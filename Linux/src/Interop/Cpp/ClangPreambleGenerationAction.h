#pragma once

#include "ClangPreambleInputs.h"
#include "ClangPreprocessingTrace.h"

#include <clang/Frontend/FrontendActions.h>

#include <memory>
#include <string>

namespace nativesharp::interop::detail
{
// Writes the precompiled header of a preamble to `outputPath`, records the preprocessing trace of the preamble
// and, at the end, the files and folders the generation read.
class ClangPreambleGenerationAction final : public clang::GeneratePCHAction
{
public:
    ClangPreambleGenerationAction(std::string outputPath, std::shared_ptr<PreprocessingTrace> trace,
                                  ClangPreambleInputs& inputs);

protected:
    bool BeginInvocation(clang::CompilerInstance& compiler) override;
    bool BeginSourceFileAction(clang::CompilerInstance& compiler) override;
    void EndSourceFileAction() override;

private:
    std::string outputPath_;
    std::shared_ptr<PreprocessingTrace> trace_;
    ClangPreambleInputs& inputs_;
};
}

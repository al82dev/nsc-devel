#include "ClangPreambleGenerationAction.h"
#include "ClangPreprocessingTraceCallbacks.h"

#include <clang/Basic/SourceManager.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Lex/HeaderSearch.h>

#include <algorithm>
#include <utility>

namespace nativesharp::interop::detail
{
ClangPreambleGenerationAction::ClangPreambleGenerationAction(
    std::string outputPath, std::shared_ptr<PreprocessingTrace> trace, ClangPreambleInputs& inputs)
    : outputPath_(std::move(outputPath)), trace_(std::move(trace)), inputs_(inputs)
{
}

bool ClangPreambleGenerationAction::BeginInvocation(clang::CompilerInstance& compiler)
{
    compiler.getFrontendOpts().OutputFile = outputPath_;
    return clang::GeneratePCHAction::BeginInvocation(compiler);
}

bool ClangPreambleGenerationAction::BeginSourceFileAction(clang::CompilerInstance& compiler)
{
    if (!clang::GeneratePCHAction::BeginSourceFileAction(compiler))
    {
        return false;
    }
    attachPreprocessingTrace(compiler.getPreprocessor(), trace_);
    return true;
}

void ClangPreambleGenerationAction::EndSourceFileAction()
{
    clang::CompilerInstance& compiler = getCompilerInstance();
    const clang::SourceManager& sources = compiler.getSourceManager();
    for (auto entry = sources.fileinfo_begin(); entry != sources.fileinfo_end(); ++entry)
    {
        const std::filesystem::path file = std::filesystem::absolute(entry->first.getName().str());
        inputs_.files.push_back(file.lexically_normal());
        inputs_.directories.push_back(file.lexically_normal().parent_path());
    }
    const clang::HeaderSearch& search = compiler.getPreprocessor().getHeaderSearchInfo();
    for (const clang::DirectoryLookup& lookup : search.search_dir_range())
    {
        const clang::OptionalDirectoryEntryRef directory = lookup.getDirRef();
        if (!directory)
        {
            continue;
        }
        inputs_.directories.push_back(std::filesystem::absolute(directory->getName().str()).lexically_normal());
    }
    std::sort(inputs_.files.begin(), inputs_.files.end());
    inputs_.files.erase(std::unique(inputs_.files.begin(), inputs_.files.end()), inputs_.files.end());
    std::sort(inputs_.directories.begin(), inputs_.directories.end());
    inputs_.directories.erase(std::unique(inputs_.directories.begin(), inputs_.directories.end()),
                              inputs_.directories.end());
    clang::GeneratePCHAction::EndSourceFileAction();
}
}

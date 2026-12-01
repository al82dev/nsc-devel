#pragma once

#include "ClangPreprocessingTrace.h"

#include <clang/Lex/PPCallbacks.h>
#include <clang/Lex/Preprocessor.h>

#include <memory>
#include <string>
#include <utility>

namespace nativesharp::interop::detail
{
// Records the decisions of the preprocessor into a PreprocessingTrace.
class TraceCallbacks final : public clang::PPCallbacks
{
public:
    explicit TraceCallbacks(std::shared_ptr<PreprocessingTrace> trace) : trace_(std::move(trace)) {}
    void MacroExpands(const clang::Token& name, const clang::MacroDefinition&,
                      clang::SourceRange, const clang::MacroArgs*) override
    {
        const auto* identifier = name.getIdentifierInfo();
        if (!identifier) return;
        const auto spelling = identifier->getName();
        if (spelling == "__DATE__" || spelling == "__TIME__" || spelling == "__TIMESTAMP__")
            trace_->hasUnstableBuiltin = true;
    }
    void If(clang::SourceLocation, clang::SourceRange, ConditionValueKind value) override
    { trace_->record("if", std::to_string(static_cast<int>(value))); }
    void Elif(clang::SourceLocation, clang::SourceRange, ConditionValueKind value,
              clang::SourceLocation) override
    { trace_->record("elif", std::to_string(static_cast<int>(value))); }
    void Ifdef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    { trace_->record("ifdef", macro.getMacroInfo() ? "defined" : "undefined"); }
    void Ifndef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    { trace_->record("ifndef", macro.getMacroInfo() ? "defined" : "undefined"); }
    void Elifdef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    { trace_->record("elifdef", macro.getMacroInfo() ? "defined" : "undefined"); }
    void Elifdef(clang::SourceLocation, clang::SourceRange, clang::SourceLocation) override
    { trace_->record("elifdef", "skipped"); }
    void Elifndef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    { trace_->record("elifndef", macro.getMacroInfo() ? "defined" : "undefined"); }
    void Elifndef(clang::SourceLocation, clang::SourceRange, clang::SourceLocation) override
    { trace_->record("elifndef", "skipped"); }
    void HasInclude(clang::SourceLocation, llvm::StringRef name, bool angled,
                    clang::OptionalFileEntryRef file, clang::SrcMgr::CharacteristicKind) override
    {
        trace_->record(angled ? "has-include-angled" : "has-include-quoted", name);
        trace_->record("has-include-result", file ? file->getName() : llvm::StringRef());
    }
    void HasEmbed(clang::SourceLocation, llvm::StringRef name, bool angled,
                  clang::OptionalFileEntryRef file) override
    {
        trace_->record(angled ? "has-embed-angled" : "has-embed-quoted", name);
        trace_->record("has-embed-result", file ? file->getName() : llvm::StringRef());
    }
private:
    std::shared_ptr<PreprocessingTrace> trace_;
};

// Adds the trace callbacks and a token watcher that records every token the preprocessor returns.
void attachPreprocessingTrace(clang::Preprocessor& preprocessor, std::shared_ptr<PreprocessingTrace> trace);
}

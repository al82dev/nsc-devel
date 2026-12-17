#include "ClangSessionSupport.h"
#include "CppPathTokens.h"
#include "../../Basic/PhaseCounters.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/HeapIntegrityCheck.h"
#include "nativesharp/Interop/CppPrecompiledHeader.h"

#include <clang/Basic/FileManager.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Frontend/PreprocessorOutputOptions.h>
#include <clang/Frontend/Utils.h>
#include <clang/Lex/PPCallbacks.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Serialization/PCHContainerOperations.h>
#include <clang/Tooling/ArgumentsAdjusters.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nativesharp::interop::detail
{
namespace
{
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

class TraceCallbacks final : public clang::PPCallbacks
{
public:
    explicit TraceCallbacks(std::shared_ptr<PreprocessingTrace> trace) : trace_(std::move(trace))
    {
    }

    void MacroExpands(const clang::Token& name, const clang::MacroDefinition&, clang::SourceRange,
                      const clang::MacroArgs*) override
    {
        const auto* identifier = name.getIdentifierInfo();
        if (!identifier)
        {
            return;
        }
        const auto spelling = identifier->getName();
        if (spelling == "__DATE__" || spelling == "__TIME__" || spelling == "__TIMESTAMP__")
        {
            trace_->hasUnstableBuiltin = true;
        }
    }

    void If(clang::SourceLocation, clang::SourceRange, ConditionValueKind value) override
    {
        trace_->record("if", std::to_string(static_cast<int>(value)));
    }

    void Elif(clang::SourceLocation, clang::SourceRange, ConditionValueKind value, clang::SourceLocation) override
    {
        trace_->record("elif", std::to_string(static_cast<int>(value)));
    }

    void Ifdef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    {
        trace_->record("ifdef", macro.getMacroInfo() ? "defined" : "undefined");
    }

    void Ifndef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    {
        trace_->record("ifndef", macro.getMacroInfo() ? "defined" : "undefined");
    }

    void Elifdef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    {
        trace_->record("elifdef", macro.getMacroInfo() ? "defined" : "undefined");
    }

    void Elifdef(clang::SourceLocation, clang::SourceRange, clang::SourceLocation) override
    {
        trace_->record("elifdef", "skipped");
    }

    void Elifndef(clang::SourceLocation, const clang::Token&, const clang::MacroDefinition& macro) override
    {
        trace_->record("elifndef", macro.getMacroInfo() ? "defined" : "undefined");
    }

    void Elifndef(clang::SourceLocation, clang::SourceRange, clang::SourceLocation) override
    {
        trace_->record("elifndef", "skipped");
    }

    void HasInclude(clang::SourceLocation, llvm::StringRef name, bool angled, clang::OptionalFileEntryRef file,
                    clang::SrcMgr::CharacteristicKind) override
    {
        trace_->record(angled ? "has-include-angled" : "has-include-quoted", name);
        trace_->record("has-include-result", file ? file->getName() : llvm::StringRef());
    }

    void HasEmbed(clang::SourceLocation, llvm::StringRef name, bool angled, clang::OptionalFileEntryRef file) override
    {
        trace_->record(angled ? "has-embed-angled" : "has-embed-quoted", name);
        trace_->record("has-embed-result", file ? file->getName() : llvm::StringRef());
    }

private:
    std::shared_ptr<PreprocessingTrace> trace_;
};

class SessionFrontendAction final : public clang::SyntaxOnlyAction
{
public:
    explicit SessionFrontendAction(std::shared_ptr<PreprocessingTrace> trace) : trace_(std::move(trace))
    {
    }

protected:
    bool BeginSourceFileAction(clang::CompilerInstance& compiler) override
    {
        if (!clang::SyntaxOnlyAction::BeginSourceFileAction(compiler))
        {
            return false;
        }
        if (auto* collector = dynamic_cast<DiagnosticCollector*>(compiler.getDiagnostics().getClient()))
        {
            collector->attachCompiler(&compiler);
        }
        if (!trace_)
        {
            return true;
        }
        auto& preprocessor = compiler.getPreprocessor();
        // T09-04: TraceCallbacks captures #if/#elif/#ifdef/#ifndef/__has_include/__has_embed and
        // volatile builtins (__DATE__/__TIME__/__TIMESTAMP__) without token-by-token SHA256 hashing.
        trace_->record("trace-format", "pp-callbacks-v2");
        preprocessor.addPPCallbacks(std::make_unique<TraceCallbacks>(trace_));
        return true;
    }

    void EndSourceFileAction() override
    {
        auto& compiler = getCompilerInstance();
        if (auto* collector = dynamic_cast<DiagnosticCollector*>(compiler.getDiagnostics().getClient()))
        {
            collector->attachCompiler(nullptr);
        }
        clang::SyntaxOnlyAction::EndSourceFileAction();
    }

private:
    std::shared_ptr<PreprocessingTrace> trace_;
};

class SessionAction final : public clang::tooling::ToolAction
{
public:
    SessionAction(std::unique_ptr<clang::ASTUnit>& ast, clang::FrontendAction* actionForTest,
                  std::shared_ptr<PreprocessingTrace> trace)
        : ast_(ast), actionForTest_(actionForTest), trace_(std::move(trace))
    {
    }

    bool runInvocation(std::shared_ptr<clang::CompilerInvocation> invocation, clang::FileManager* files,
                       std::shared_ptr<clang::PCHContainerOperations> pch, clang::DiagnosticConsumer* consumer) override
    {
        // EN: L-020. For a *-windows-msvc target before C++20 the Clang driver enables delayed template parsing, so
        //     the bodies of function templates stay unparsed tokens. This ASTUnit outlives its Parser and NSC
        //     instantiates templates on demand later (`glm::rotate`, `glm::scale`); Sema then asked the missing
        //     Parser for the late-parsed body and crashed in Parser::ParseLateTemplatedFuncDef. The session parses
        //     template bodies up front, as clang-cl does in C++20 mode.
        // ES: L-020. Para un destino *-windows-msvc antes de C++20 el driver de Clang activa el analisis diferido de
        //     plantillas, asi que los cuerpos de las plantillas de funcion quedan como tokens sin analizar. Este
        //     ASTUnit sobrevive a su Parser y NSC instancia plantillas a demanda despues (`glm::rotate`,
        //     `glm::scale`); Sema pedia entonces el cuerpo diferido al Parser inexistente y fallaba en
        //     Parser::ParseLateTemplatedFuncDef. La sesion analiza los cuerpos de las plantillas desde el principio,
        //     como clang-cl en modo C++20.
        if (invocation->getLangOpts().CPlusPlus)
        {
            invocation->getLangOpts().DelayedTemplateParsing = false;
        }
        if (auto* collector = dynamic_cast<DiagnosticCollector*>(consumer))
        {
            collector->resetErrorTracking();
        }
        auto diagnostics = clang::CompilerInstance::createDiagnostics(files->getVirtualFileSystem(),
                                                                      invocation->getDiagnosticOpts(), consumer, false);
        auto unit = clang::ASTUnit::create(invocation, nullptr, diagnostics, clang::CaptureDiagsKind::None, false);
        if (!unit)
        {
            return false;
        }
        unit->getFileManager().setVirtualFileSystem(files->getVirtualFileSystemPtr());
        SessionFrontendAction frontend(trace_);
        if (clang::ASTUnit::LoadFromCompilerInvocationAction(
                std::move(invocation), std::move(pch), nullptr, std::move(diagnostics),
                actionForTest_ ? actionForTest_ : &frontend, unit.get(), true) != unit.get())
        {
            return false;
        }
        ast_ = std::move(unit);
        return true;
    }

private:
    std::unique_ptr<clang::ASTUnit>& ast_;
    clang::FrontendAction* actionForTest_;
    std::shared_ptr<PreprocessingTrace> trace_;
};
} // namespace

namespace
{
// EN: T19-003. `-E -dD` into a string: the preprocessed tokens with line markers and the macro definitions.
// ES: T19-003. `-E -dD` en una cadena: los tokens preprocesados con marcas de linea y las definiciones de macros.
class PreprocessToStringAction final : public clang::PreprocessorFrontendAction
{
public:
    explicit PreprocessToStringAction(std::string& output) : output_(output)
    {
    }

protected:
    void ExecuteAction() override
    {
        auto& compiler = getCompilerInstance();
        auto options = compiler.getPreprocessorOutputOpts();
        options.ShowCPP = 1;
        options.ShowMacros = 1;
        options.ShowLineMarkers = 1;
        llvm::raw_string_ostream stream(output_);
        clang::DoPrintPreprocessedInput(compiler.getPreprocessor(), &stream, options);
        stream.flush();
    }

private:
    std::string& output_;
};
} // namespace

std::optional<std::string> preprocessClangSessionSource(std::string_view source,
                                                        const std::vector<std::string>& arguments,
                                                        std::string_view inputPath, std::string_view driverPath,
                                                        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem,
                                                        std::vector<CppSessionDiagnostic>* diagnosticsOut)
{
    const std::string input(inputPath);
    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(std::move(filesystem));
    auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    overlay->pushOverlay(memory);
    memory->addFile(input, 0, llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(source.data(), source.size())));
    auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions(), overlay);
    // AB0 I3 (T142): fixed driver name; `driverPath` is kept in the signature and no longer used.
    (void)driverPath;
    std::vector<std::string> args{kInProcessClangDriverName, "-E", "-dD"};
    const auto adjusted = clang::tooling::getClangStripDependencyFileAdjuster()(arguments, input);
    args.insert(args.end(), adjusted.begin(), adjusted.end());
    args.push_back(input);
    std::string output;
    std::vector<CppSessionDiagnostic> diagnostics;
    DiagnosticCollector collector(diagnostics);
    clang::tooling::ToolInvocation invocation(std::move(args), std::make_unique<PreprocessToStringAction>(output),
                                              files.get(), std::make_shared<clang::PCHContainerOperations>());
    invocation.setDiagnosticConsumer(&collector);
    // EN: Item 1.7. The caller receives the diagnostics of the auxiliary preprocessing, so a rejection explains
    //     itself. / ES: Item 1.7. El llamador recibe los diagnosticos del preprocesado auxiliar, asi un rechazo se
    //     explica.
    const bool ran = invocation.run();
    if (diagnosticsOut)
    {
        diagnosticsOut->insert(diagnosticsOut->end(), diagnostics.begin(), diagnostics.end());
    }
    if (!ran)
    {
        return std::nullopt;
    }
    for (const auto& diagnostic : diagnostics)
    {
        if (diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
            diagnostic.severity == CppSessionDiagnosticSeverity::Fatal)
        {
            return std::nullopt;
        }
    }
    return output;
}

std::unique_ptr<clang::ASTUnit>
runClangSessionAction(std::string_view source, const std::vector<std::string>& arguments, std::string_view inputPath,
                      std::string_view driverPath, clang::DiagnosticConsumer* consumer,
                      llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem, CppCancellationToken cancellation,
                      clang::FrontendAction* actionForTest,
                      std::optional<basic::Sha256Digest>* preprocessingFingerprint)
{
    const std::string input(inputPath);
    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(std::move(filesystem));
    auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    overlay->pushOverlay(memory);
    memory->addFile(input, 0, llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(source.data(), source.size())));
    auto cancellable = makeCancellationFileSystem(overlay, std::move(cancellation));
    auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions(), cancellable);

    // EN: The reference's header is this session's main file, so `#pragma once` would warn about NSC's own way of
    //     reading it (-Wpragma-once-outside-header), not about the library.
    // ES: El encabezado de la referencia es el archivo principal de la sesion, asi que `#pragma once` avisaria de la
    //     forma en que NSC lo lee, no de la biblioteca.
    // AB0 I3 (T142): fixed driver name; `driverPath` is kept in the signature and no longer used.
    (void)driverPath;
    std::vector<std::string> args{kInProcessClangDriverName, "-fsyntax-only", "-Wno-pragma-once-outside-header"};
    const auto adjusted = clang::tooling::getClangStripDependencyFileAdjuster()(arguments, input);
    args.insert(args.end(), adjusted.begin(), adjusted.end());
    args.push_back(input);

    std::unique_ptr<clang::ASTUnit> ast;
    auto trace = preprocessingFingerprint && !actionForTest ? std::make_shared<PreprocessingTrace>() : nullptr;
    if (preprocessingFingerprint)
    {
        preprocessingFingerprint->reset();
    }
    SessionAction action(ast, actionForTest, trace);
    clang::tooling::ToolInvocation invocation(std::move(args), &action, files.get(),
                                              std::make_shared<clang::PCHContainerOperations>());
    invocation.setDiagnosticConsumer(consumer);
    // AB0 V1: every parse is named before it starts, with its ordinal, the unit it parses and how much source
    //     it was given. This is the choke point of all C++ work in NSC: twenty-five call sites reach it, and
    //     until now the only thing kept of them was a total. The trace of a cold build is therefore the list
    //     of parses in the order they happened, and the last one in a crashed run is where it died.
    static std::atomic<std::uint64_t> actionOrdinal{0};
    const std::uint64_t ordinal = actionOrdinal.fetch_add(1U, std::memory_order_relaxed) + 1U;
    const bool tracedAction = basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Action);
    if (tracedAction)
    {
        std::string entering = "parse#" + std::to_string(ordinal) + " unit=" + input +
                               " bytes=" + std::to_string(source.size()) + " args=" + std::to_string(arguments.size()) +
                               " in=[" + basic::DiagnosticTrace::currentStack() + "]";
        if (const std::size_t prefix = basic::DiagnosticTrace::sourcePrefixLength(); prefix != 0U)
        {
            entering += " source={" + basic::DiagnosticTrace::sourceExcerpt(source, prefix) + "}";
        }
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Action, entering);
    }
    basic::HeapIntegrityCheck::verify(basic::HeapIntegrityCheck::Level::Action,
                                      "parse-enter#" + std::to_string(ordinal));
    // AB0 S0 (T025): every Clang parse of a source (a session or a snippet appended to it), and its wall time.
    const auto actionStarted = std::chrono::steady_clock::now();
    const bool ran = invocation.run();
    const auto actionMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - actionStarted).count();
    basic::PhaseCounters::add("cpp.snippet.actions");
    basic::PhaseCounters::add("cpp.snippet.us", static_cast<std::uint64_t>(actionMicros));
    basic::HeapIntegrityCheck::verify(basic::HeapIntegrityCheck::Level::Action,
                                      "parse-leave#" + std::to_string(ordinal));
    if (tracedAction)
    {
        basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Action,
                                      "parse#" + std::to_string(ordinal) + " done ran=" + (ran ? "yes" : "no") +
                                          " ast=" + (ast ? "yes" : "no") + " " + std::to_string(actionMicros) + "us");
    }
    if (!ran)
    {
        return nullptr;
    }
    if (trace && !trace->hasUnstableBuiltin)
    {
        *preprocessingFingerprint = trace->hash.result();
    }
    return ast;
}
} // namespace nativesharp::interop::detail

namespace nativesharp::interop
{
namespace
{
std::atomic<std::uint64_t> gPchTempOrdinal{0};

std::string pathToUtf8(const std::filesystem::path& path)
{
    const auto value = path.u8string();
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}

class EmitPchFrontendAction final : public clang::GeneratePCHAction
{
protected:
    bool BeginSourceFileAction(clang::CompilerInstance& compiler) override
    {
        if (!clang::GeneratePCHAction::BeginSourceFileAction(compiler))
        {
            return false;
        }
        if (auto* collector = dynamic_cast<detail::DiagnosticCollector*>(compiler.getDiagnostics().getClient()))
        {
            collector->attachCompiler(&compiler);
        }
        return true;
    }

    void EndSourceFileAction() override
    {
        auto& compiler = getCompilerInstance();
        if (auto* collector = dynamic_cast<detail::DiagnosticCollector*>(compiler.getDiagnostics().getClient()))
        {
            collector->attachCompiler(nullptr);
        }
        clang::GeneratePCHAction::EndSourceFileAction();
    }
};

class EmitPchToolAction final : public clang::tooling::ToolAction
{
public:
    explicit EmitPchToolAction(std::string outputPath) : outputPath_(std::move(outputPath))
    {
    }

    bool runInvocation(std::shared_ptr<clang::CompilerInvocation> invocation, clang::FileManager* files,
                       std::shared_ptr<clang::PCHContainerOperations> pch, clang::DiagnosticConsumer* consumer) override
    {
        if (invocation->getLangOpts().CPlusPlus)
        {
            invocation->getLangOpts().DelayedTemplateParsing = false;
        }
        if (auto* collector = dynamic_cast<detail::DiagnosticCollector*>(consumer))
        {
            collector->resetErrorTracking();
        }
        invocation->getFrontendOpts().OutputFile = outputPath_;
        invocation->getFrontendOpts().ProgramAction = clang::frontend::GeneratePCH;

        clang::CompilerInstance compiler(std::move(invocation), std::move(pch));
        compiler.setFileManager(llvm::IntrusiveRefCntPtr<clang::FileManager>(files));
        compiler.createDiagnostics(consumer, false);
        if (!compiler.hasDiagnostics())
        {
            return false;
        }
        compiler.createSourceManager();
        EmitPchFrontendAction action;
        return compiler.ExecuteAction(action);
    }

private:
    std::string outputPath_;
};
} // namespace

bool emitClangPrecompiledHeader(const CppSessionOptions& options, const std::filesystem::path& pchOutPath,
                                std::string& error)
{
    error.clear();
    if (pchOutPath.empty())
    {
        error = "precompiled header output path is empty";
        return false;
    }

    std::string source;
    std::filesystem::path inputPath;
    if (const auto* file = std::get_if<CppFileInput>(&options.input))
    {
        inputPath = file->path;
        std::ifstream stream(file->path, std::ios::binary);
        if (!stream)
        {
            error = "failed to read C/C++ header input for PCH generation";
            return false;
        }
        std::ostringstream buffer;
        buffer << stream.rdbuf();
        source = buffer.str();
    }
    else
    {
        const auto& buffer = std::get<CppBufferInput>(options.input);
        inputPath = buffer.virtualPath;
        source = buffer.contents;
    }

    std::error_code ec;
    if (pchOutPath.has_parent_path())
    {
        std::filesystem::create_directories(pchOutPath.parent_path(), ec);
        if (ec)
        {
            error = "failed to create PCH cache directory: " + ec.message();
            return false;
        }
    }

    const auto ordinal = gPchTempOrdinal.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const auto pid = static_cast<std::uint64_t>(_getpid());
#else
    const auto pid = static_cast<std::uint64_t>(getpid());
#endif
    auto tempPchPath = pchOutPath;
    tempPchPath += ".tmp." + std::to_string(pid) + "." + std::to_string(ordinal);

    CppSessionOptions pchOptions = options;
    pchOptions.precompiledHeaderPath.reset();
    auto builtArgs = detail::buildClangInvocationArguments(pchOptions);
    for (std::size_t i = 0; i + 1 < builtArgs.size(); ++i)
    {
        if (builtArgs[i] == "-x")
        {
            builtArgs[i + 1] = options.language == CppLanguageMode::C ? "c-header" : "c++-header";
            break;
        }
    }

    const std::string inputUtf8 = pathToUtf8(inputPath);
    auto realFs = llvm::vfs::getRealFileSystem();
    if (!options.workingDirectory.empty())
    {
        if (auto cwdFs = llvm::vfs::createPhysicalFileSystem())
        {
            (void)cwdFs->setCurrentWorkingDirectory(pathToUtf8(options.workingDirectory));
            realFs = std::move(cwdFs);
        }
    }
    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(std::move(realFs));
    auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    overlay->pushOverlay(memory);
    memory->addFile(inputUtf8, 0, llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(source.data(), source.size())));
    auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions(), overlay);

    // AB0 I3 (T142): fixed driver name instead of options.driverReferencePath.
    std::vector<std::string> args{detail::kInProcessClangDriverName, "-Wno-pragma-once-outside-header"};
    const auto adjusted = clang::tooling::getClangStripDependencyFileAdjuster()(builtArgs, inputUtf8);
    args.insert(args.end(), adjusted.begin(), adjusted.end());
    args.push_back(inputUtf8);

    std::vector<CppSessionDiagnostic> diagnostics;
    detail::DiagnosticCollector collector(diagnostics);
    EmitPchToolAction action(pathToUtf8(tempPchPath));
    clang::tooling::ToolInvocation invocation(std::move(args), &action, files.get(),
                                              std::make_shared<clang::PCHContainerOperations>());
    invocation.setDiagnosticConsumer(&collector);

    const bool ran = invocation.run();
    bool hasError = !ran;
    for (const auto& d : diagnostics)
    {
        if (d.severity == CppSessionDiagnosticSeverity::Error || d.severity == CppSessionDiagnosticSeverity::Fatal)
        {
            hasError = true;
            if (error.empty())
            {
                error = describeCppDiagnostic(d);
            }
        }
    }
    if (hasError || !std::filesystem::is_regular_file(tempPchPath, ec))
    {
        std::filesystem::remove(tempPchPath, ec);
        if (error.empty())
        {
            error = "Clang failed to emit precompiled header";
        }
        return false;
    }

#ifdef _WIN32
    if (!MoveFileExW(tempPchPath.c_str(), pchOutPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD lastErr = GetLastError();
        std::filesystem::remove(tempPchPath, ec);
        error = "failed to publish precompiled header (Win32 error " + std::to_string(lastErr) + ")";
        return false;
    }
#else
    std::filesystem::rename(tempPchPath, pchOutPath, ec);
    if (ec)
    {
        std::filesystem::remove(tempPchPath, ec);
        error = "failed to publish precompiled header: " + ec.message();
        return false;
    }
#endif
    return true;
}
} // namespace nativesharp::interop

namespace nativesharp::interop::detail
{
namespace
{
constexpr std::string_view kCanonicalSysrootRoot = "/nsc-sysroot";

std::string utf8Generic(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

// A YAML single-quoted scalar: a quote is written twice.
std::string yamlQuoted(std::string_view text)
{
    std::string quoted = "'";
    for (const char c : text)
    {
        if (c == '\'')
        {
            quoted += "''";
        }
        else
        {
            quoted.push_back(c);
        }
    }
    quoted.push_back('\'');
    return quoted;
}

// `path` under `root` (both generic UTF-8): the part after the root, with its leading slash; nullopt otherwise.
// Compared without case, as Windows paths are.
std::optional<std::string> pathUnder(std::string_view path, std::string_view root)
{
    if (root.empty() || path.size() < root.size())
    {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < root.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(path[i])) != std::tolower(static_cast<unsigned char>(root[i])))
        {
            return std::nullopt;
        }
    }
    if (path.size() == root.size())
    {
        return std::string();
    }
    if (path[root.size()] != '/' && root.back() != '/')
    {
        return std::nullopt;
    }
    return std::string(path.substr(root.size()));
}
} // namespace

CppCanonicalSysroot canonicalSysrootFor(const CppSessionOptions& options)
{
    CppCanonicalSysroot sysroot;
    const CppPathTokens tokens = CppPathTokens::fromSessionOptions(options);
    for (const auto& [name, normalizedRoot] : tokens.prefixes())
    {
        const auto real = tokens.toReal("<" + name + ">");
        if (!real)
        {
            continue;
        }
        const std::string version = utf8Generic(real->filename());
        if (version.empty())
        {
            continue;
        }
        sysroot.mounts.push_back({std::string(kCanonicalSysrootRoot) + "/" + name + "/" + version, *real});
    }
    return sysroot;
}

llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>
mountCanonicalSysroot(llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> physical, const CppCanonicalSysroot& sysroot,
                      std::string& error)
{
    error.clear();
    if (sysroot.empty())
    {
        return physical;
    }
    // /nsc-sysroot has several children, so it and every <kind> level are 'directory' entries (the YAML format
    // requires a directory with more than one child to be one entry); each <version> is a 'directory-remap'.
    std::string yaml = "{ 'version': 0, 'case-sensitive': 'false', 'use-external-names': false, "
                       "'redirecting-with': 'fallthrough', 'roots': [ { 'type': 'directory', 'name': " +
                       yamlQuoted(kCanonicalSysrootRoot) + ", 'contents': [ ";
    std::vector<std::string> kinds;
    for (const auto& mount : sysroot.mounts)
    {
        const std::string rest = mount.canonicalRoot.substr(kCanonicalSysrootRoot.size() + 1);
        const std::string kind = rest.substr(0, rest.find('/'));
        if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end())
        {
            kinds.push_back(kind);
        }
    }
    for (std::size_t k = 0; k < kinds.size(); ++k)
    {
        if (k != 0)
        {
            yaml += ", ";
        }
        yaml += "{ 'type': 'directory', 'name': " + yamlQuoted(kinds[k]) + ", 'contents': [ ";
        bool first = true;
        for (const auto& mount : sysroot.mounts)
        {
            const std::string rest = mount.canonicalRoot.substr(kCanonicalSysrootRoot.size() + 1);
            if (rest.substr(0, rest.find('/')) != kinds[k])
            {
                continue;
            }
            if (!first)
            {
                yaml += ", ";
            }
            first = false;
            yaml += "{ 'type': 'directory-remap', 'name': " + yamlQuoted(rest.substr(rest.find('/') + 1)) +
                    ", 'external-contents': " + yamlQuoted(utf8Generic(mount.realRoot)) + " }";
        }
        yaml += " ] }";
    }
    yaml += " ] } ] }";
    std::string diagnostics;
    auto handler = [](const llvm::SMDiagnostic& diagnostic, void* context)
    {
        auto* text = static_cast<std::string*>(context);
        text->append(diagnostic.getMessage().str());
        text->push_back('\n');
    };
    std::unique_ptr<llvm::vfs::FileSystem> overlay = llvm::vfs::getVFSFromYAML(
        llvm::MemoryBuffer::getMemBufferCopy(yaml, "nsc-canonical-sysroot.yaml"), handler, "", &diagnostics, physical);
    if (!overlay)
    {
        error = "cannot mount the canonical sysroot: " + diagnostics;
        return nullptr;
    }
    return llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>(overlay.release());
}

std::vector<std::string> canonicalizeSysrootArguments(const std::vector<std::string>& arguments,
                                                      const CppCanonicalSysroot& sysroot)
{
    std::vector<std::string> result = arguments;
    if (sysroot.empty())
    {
        return result;
    }
    const auto canonical = [&sysroot](const std::string& value) -> std::string
    {
        const std::string generic = utf8Generic(std::filesystem::path(std::u8string(value.begin(), value.end())));
        for (const auto& mount : sysroot.mounts)
        {
            if (const auto rest = pathUnder(generic, utf8Generic(mount.realRoot)))
            {
                return mount.canonicalRoot + *rest;
            }
        }
        return value;
    };
    for (std::size_t i = 0; i + 1 < result.size(); ++i)
    {
        if (result[i] == "-resource-dir" || result[i] == "-isystem" || result[i] == "-I")
        {
            result[i + 1] = canonical(result[i + 1]);
            ++i;
        }
    }
    return result;
}

std::filesystem::path realPathForCanonical(const std::filesystem::path& file, const CppCanonicalSysroot& sysroot)
{
    const std::string generic = utf8Generic(file);
    for (const auto& mount : sysroot.mounts)
    {
        const auto rest = pathUnder(generic, mount.canonicalRoot);
        if (!rest)
        {
            continue;
        }
        std::string relative = *rest;
        if (!relative.empty() && relative.front() == '/')
        {
            relative.erase(0, 1);
        }
        return relative.empty()
                   ? mount.realRoot
                   : mount.realRoot / std::filesystem::path(std::u8string(relative.begin(), relative.end()));
    }
    return file;
}

void translateCanonicalDiagnostics(std::vector<CppSessionDiagnostic>& diagnostics, const CppCanonicalSysroot& sysroot)
{
    if (sysroot.empty())
    {
        return;
    }
    for (CppSessionDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.location)
        {
            diagnostic.location->file = realPathForCanonical(diagnostic.location->file, sysroot);
        }
        translateCanonicalDiagnostics(diagnostic.notes, sysroot);
    }
}
} // namespace nativesharp::interop::detail

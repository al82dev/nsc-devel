#pragma once

#include "nativesharp/Interop/CppSessionDiagnostic.h"
#include "nativesharp/Interop/CppSessionOptions.h"
#include "nativesharp/Interop/CppInteropSessionFactory.h"

#include <clang/Basic/Diagnostic.h>
#include <llvm/Support/VirtualFileSystem.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace clang { class ASTUnit; class FrontendAction; }

namespace nativesharp::interop::detail
{
// EN: AB0 I3 (T142). The argv[0] of the in-process Clang driver, the same at every site and on every machine, so it
//     no longer carries the path of a clang.exe (driverReferencePath, which nothing opens). It is "clang", not the
//     "nsc-cpp" the plan names: the driver derives its mode from the program name's suffix, and its suffix table
//     maps "cpp" to --driver-mode=cpp (the string is in clangDriver.lib), which would make every action a
//     preprocessor run. "clang" is what the old path normalized to (".../bin/clang.exe" -> "clang"), so the driver
//     mode is unchanged.
// ES: AB0 I3 (T142). El argv[0] fijo del driver de Clang en proceso: "clang", no "nsc-cpp" (el sufijo "cpp" pone el
//     driver en modo preprocesador).
inline constexpr const char* kInProcessClangDriverName = "clang";

std::vector<std::string> buildClangInvocationArguments(const CppSessionOptions& options);
llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> makeCancellationFileSystem(
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> underlying, CppCancellationToken cancellation);
// EN: T19-003. Preprocesses the source like runClangSessionAction parses it and returns Clang's `-E -dD` output, with
//     line markers and the macro definitions kept; nullopt when Clang reports an error.
// ES: T19-003. Preprocesa la fuente como runClangSessionAction la analiza y devuelve la salida `-E -dD` de Clang, con
//     marcas de linea y las definiciones de macros; nullopt si Clang informa un error.
std::optional<std::string> preprocessClangSessionSource(
    std::string_view source, const std::vector<std::string>& arguments,
    std::string_view inputPath, std::string_view driverPath,
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem,
    std::vector<CppSessionDiagnostic>* diagnosticsOut = nullptr);
std::unique_ptr<clang::ASTUnit> runClangSessionAction(
    std::string_view source, const std::vector<std::string>& arguments,
    std::string_view inputPath, std::string_view driverPath,
    clang::DiagnosticConsumer* consumer, llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem,
    CppCancellationToken cancellation, clang::FrontendAction* actionForTest = nullptr,
    std::optional<basic::Sha256Digest>* preprocessingFingerprint = nullptr);

class DiagnosticCollector final : public clang::DiagnosticConsumer
{
public:
    explicit DiagnosticCollector(std::vector<CppSessionDiagnostic>& diagnostics);
    void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override;

private:
    std::vector<CppSessionDiagnostic>& diagnostics_;
};
}

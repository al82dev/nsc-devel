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

namespace clang
{
class ASTUnit;
class CompilerInstance;
class FrontendAction;
} // namespace clang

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
llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>
makeCancellationFileSystem(llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> underlying,
                           CppCancellationToken cancellation);
// EN: T19-003. Preprocesses the source like runClangSessionAction parses it and returns Clang's `-E -dD` output, with
//     line markers and the macro definitions kept; nullopt when Clang reports an error.
// ES: T19-003. Preprocesa la fuente como runClangSessionAction la analiza y devuelve la salida `-E -dD` de Clang, con
//     marcas de linea y las definiciones de macros; nullopt si Clang informa un error.
std::optional<std::string> preprocessClangSessionSource(std::string_view source,
                                                        const std::vector<std::string>& arguments,
                                                        std::string_view inputPath, std::string_view driverPath,
                                                        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem,
                                                        std::vector<CppSessionDiagnostic>* diagnosticsOut = nullptr);
std::unique_ptr<clang::ASTUnit>
runClangSessionAction(std::string_view source, const std::vector<std::string>& arguments, std::string_view inputPath,
                      std::string_view driverPath, clang::DiagnosticConsumer* consumer,
                      llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem, CppCancellationToken cancellation,
                      clang::FrontendAction* actionForTest = nullptr,
                      std::optional<basic::Sha256Digest>* preprocessingFingerprint = nullptr);

class DiagnosticCollector final : public clang::DiagnosticConsumer
{
public:
    explicit DiagnosticCollector(std::vector<CppSessionDiagnostic>& diagnostics);
    void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override;

    void attachCompiler(clang::CompilerInstance* compiler) noexcept
    {
        compiler_ = compiler;
    }

    void resetErrorTracking() noexcept
    {
        hasRealError_ = false;
    }

private:
    std::vector<CppSessionDiagnostic>& diagnostics_;
    clang::CompilerInstance* compiler_ = nullptr;
    bool hasRealError_ = false;
};

// EN: AB0 I3 (T153-T155). The canonical sysroot: the session's <vc>, <winsdk> and <clang> roots (CppPathTokens)
//     mounted at fixed virtual paths, /nsc-sysroot/vc/<version>, /nsc-sysroot/winsdk/<version> and
//     /nsc-sysroot/clang/<version>, so that what Clang records (the cache key, the index dependencies, the paths
//     inside a .pch) is the same on every machine and only the mount table changes. NOT WIRED (bounded option, rule
//     3): with the session parsing canonical paths, __FILE__ in a system header, the file names of the debug
//     information of the emitted C/C++ bodies and the paths of Clang's diagnostics change. The tanda 16 point is to
//     call these from runClangSessionAction, preprocessClangSessionSource and emitClangPrecompiledHeader
//     (ClangSessionAction.cpp) behind a measured switch.
// ES: AB0 I3 (T153-T155). El sysroot canonico montado con una superposicion VFS; escrito y no cableado (regla 3).
struct CppCanonicalSysroot
{
    struct Mount
    {
        // "/nsc-sysroot/<kind>/<version>".
        std::string canonicalRoot;
        std::filesystem::path realRoot;
    };

    std::vector<Mount> mounts;

    bool empty() const noexcept
    {
        return mounts.empty();
    }
};

// T153: the mounts for a session: one per prefix CppPathTokens::fromSessionOptions finds; <version> is the last
// component of the real root (14.52.36815, 10.0.28000.0, 23).
CppCanonicalSysroot canonicalSysrootFor(const CppSessionOptions& options);

// T153: `physical` with the canonical roots overlaid (a RedirectingFileSystem whose 'directory-remap' entries
// point at the real roots, without external names, falling through to `physical` for every other path). Null,
// with `error`, when the overlay cannot be built.
llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>
mountCanonicalSysroot(llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> physical, const CppCanonicalSysroot& sysroot,
                      std::string& error);

// T154: `arguments` with every path argument of -resource-dir, -isystem and -I that lies under a mounted root
// rewritten to its canonical path (the form `-isystem <path>` with the path as the next argument).
std::vector<std::string> canonicalizeSysrootArguments(const std::vector<std::string>& arguments,
                                                      const CppCanonicalSysroot& sysroot);

// T155: the real path of a canonical one (unchanged when it is under no mount), and every location of
// `diagnostics` (notes included) translated back, so the user keeps seeing the real paths.
std::filesystem::path realPathForCanonical(const std::filesystem::path& file, const CppCanonicalSysroot& sysroot);
void translateCanonicalDiagnostics(std::vector<CppSessionDiagnostic>& diagnostics, const CppCanonicalSysroot& sysroot);
} // namespace nativesharp::interop::detail

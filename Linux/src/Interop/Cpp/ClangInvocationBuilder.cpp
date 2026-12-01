#include "ClangSessionSupport.h"

#include <filesystem>

namespace nativesharp::interop::detail
{
namespace
{
std::string utf8(const std::filesystem::path& path)
{
    const auto value = path.u8string();
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}
}

std::vector<std::string> buildClangInvocationArguments(const CppSessionOptions& options)
{
    std::vector<std::string> args = {
        "-target", options.targetTriple, "-x",
        options.language == CppLanguageMode::C ? "c" : "c++",
        "-std=" + options.languageStandard, "-resource-dir", utf8(options.resourceDirectory)};
    // EN: Linux: the driver adds the include directories of the system as the system C compiler does (Clang's own
    //     headers, /usr/local/include, the multiarch folder and /usr/include; for C++ the system C++ standard
    //     library), and the reference adds its own after them.
    // ES: Linux: el driver agrega las carpetas de encabezados del sistema como lo hace el compilador C del sistema
    //     (los encabezados de Clang, /usr/local/include, la carpeta multiarquitectura y /usr/include; en C++ la
    //     biblioteca estandar de C++ del sistema), y la referencia agrega las suyas despues.
    if (!options.targetCpu.empty()) args.push_back("-march=" + options.targetCpu);
    if (options.volatileMode == CppVolatileMode::Microsoft) args.push_back("-fms-volatile");
    else if (options.volatileMode == CppVolatileMode::Iso) args.push_back("-fno-ms-volatile");
    if (!options.rtti && options.language == CppLanguageMode::Cpp) args.push_back("-fno-rtti");
    if (!options.exceptions && options.language == CppLanguageMode::Cpp) args.push_back("-fno-exceptions");
    if (cppSessionUsesMsvcDllRuntime(options)) args.push_back("-fms-runtime-lib=dll"); // MR1
    for (const auto& path : options.includePaths)
    {
        args.push_back(path.kind == CppIncludeKind::System ? "-isystem" : "-I");
        args.push_back(utf8(path.path));
    }
    for (const auto& macro : options.macros)
        args.push_back((macro.action == CppMacroAction::Define ? "-D" : "-U") + macro.text);
    return args;
}
}

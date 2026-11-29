#include "nativesharp/Platform/Linux/Runtime/LinuxRuntimeBuilder.h"

#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/Runtime/RuntimeAbiContract.h"
#include "nativesharp/Target/TargetInfo.h"

#include "Internal/LinuxRuntimeSupportIr.h"

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace nativesharp::runtime
{
namespace
{
// The contract requires this data symbol. The Linux runtime keeps the current exception in thread-local
// storage of its own and does not use an index, so the definition only satisfies the contract; it keeps
// the value the Win64 runtime uses for "no index".
constexpr std::string_view kExceptionIndexDefinition =
    "\n@__nativesharp_exception_tls_index = global i32 -1\n";

// Writes a global name in the quoted form of LLVM assembly, so any symbol of the frontend can be named.
// A quote, a backslash and bytes outside printable ASCII are written as \XX.
std::string quotedGlobalName(std::string_view name)
{
    std::string result = "@\"";
    for (const char character : name)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        bool escaped = byte < 0x20;
        if (byte >= 0x7f)
        {
            escaped = true;
        }
        if (character == '"')
        {
            escaped = true;
        }
        if (character == '\\')
        {
            escaped = true;
        }
        if (escaped)
        {
            char buffer[4] = {};
            std::snprintf(buffer, sizeof buffer, "\\%02X", static_cast<unsigned>(byte));
            result += buffer;
        }
        else
        {
            result.push_back(character);
        }
    }
    result.push_back('"');
    return result;
}

std::string supportText()
{
    std::string text(internal::linuxRuntimeSupportIr());
    text += kExceptionIndexDefinition;
    return text;
}

std::unique_ptr<llvm_backend::LlvmModule> parseRuntimeModule(
    const std::string& text,
    RuntimeAbiImageKind imageKind,
    std::string_view description,
    std::string& error)
{
    std::string moduleError;
    std::unique_ptr<llvm_backend::LlvmModule> module = llvm_backend::LlvmModule::parseText(text, moduleError);
    if (module == nullptr)
    {
        error = "NativeSharp Linux runtime " + std::string(description) + " could not be parsed: " + moduleError;
        return nullptr;
    }
    if (!module->verify(moduleError))
    {
        error = "NativeSharp Linux runtime " + std::string(description) + " LLVM verification failed: " +
            moduleError;
        return nullptr;
    }
    if (!verifyRuntimeAbiContract(module->text(), imageKind, moduleError))
    {
        error = "NativeSharp Linux runtime " + std::string(description) +
            " ABI contract verification failed: " + moduleError;
        return nullptr;
    }
    return module;
}

bool validMainSymbol(std::string_view mainSymbol, std::string& error)
{
    if (mainSymbol.empty())
    {
        error = "NativeSharp Linux runtime entry symbol is empty";
        return false;
    }
    if (mainSymbol == "main")
    {
        error = "NativeSharp Linux runtime entry symbol 'main' collides with the C entry point";
        return false;
    }
    if (mainSymbol == "__nativesharp_start")
    {
        error = "NativeSharp Linux runtime entry symbol '__nativesharp_start' collides with the runtime entry";
        return false;
    }
    return true;
}
}

std::unique_ptr<llvm_backend::LlvmModule> LinuxRuntimeBuilder::build(std::string& error) const
{
    return build("Main", error);
}

std::unique_ptr<llvm_backend::LlvmModule> LinuxRuntimeBuilder::build(
    std::string_view mainSymbol,
    std::string& error) const
{
    error.clear();
    if (!validMainSymbol(mainSymbol, error))
    {
        return nullptr;
    }
    std::string text = supportText();
    text += entryText(mainSymbol, false);
    return parseRuntimeModule(text, RuntimeAbiImageKind::Executable, "executable runtime", error);
}

std::unique_ptr<llvm_backend::LlvmModule> LinuxRuntimeBuilder::buildSupport(std::string& error) const
{
    error.clear();
    return parseRuntimeModule(supportText(), RuntimeAbiImageKind::SupportLibrary, "support library", error);
}

std::unique_ptr<llvm_backend::LlvmModule> LinuxRuntimeBuilder::buildEntry(
    std::string_view mainSymbol,
    std::string& error) const
{
    error.clear();
    if (!validMainSymbol(mainSymbol, error))
    {
        return nullptr;
    }
    std::string text = "target triple = \"";
    text += target::TargetInfo::LinuxX64().llvmTriple();
    text += "\"\n";
    text += entryText(mainSymbol, true);
    return parseRuntimeModule(text, RuntimeAbiImageKind::EntryPoint, "entry", error);
}

// The entry calls the NativeSharp entry method through __nsrt_entry_main, which initialises the
// exception state and builds the argument array. `main` returns the result to the C library startup;
// `__nativesharp_start` ends the process with it. The runtime functions are declared only when the text
// is a module of its own; in the executable module the support functions already define them.
std::string LinuxRuntimeBuilder::entryText(std::string_view mainSymbol, bool declareRuntime) const
{
    const std::string entry = quotedGlobalName(mainSymbol);
    const char* passArguments = mainArguments_ ? "1" : "0";
    std::string text = "\n";
    if (declareRuntime)
    {
        text += "declare i32 @__nsrt_entry_main(ptr, i32)\n";
        text += "declare void @__nsrt_entry_start(ptr, i32)\n";
    }
    if (mainArguments_)
    {
        text += "declare i32 " + entry + "(ptr)\n";
    }
    else
    {
        text += "declare i32 " + entry + "()\n";
    }
    text += "\ndefine i32 @main(i32 %argc, ptr %argv) {\n";
    text += "entry:\n";
    text += "  %result = call i32 @__nsrt_entry_main(ptr " + entry + ", i32 " + passArguments + ")\n";
    text += "  ret i32 %result\n";
    text += "}\n";
    text += "\ndefine void @__nativesharp_start() {\n";
    text += "entry:\n";
    text += "  call void @__nsrt_entry_start(ptr " + entry + ", i32 " + passArguments + ")\n";
    text += "  unreachable\n";
    text += "}\n";
    return text;
}
}

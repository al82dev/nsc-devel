#include "nativesharp/Platform/Linux/Linker/ElfExecutableLinker.h"

#include "lld/Common/Driver.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/raw_ostream.h"

#include <mutex>
#include <vector>

LLD_HAS_DRIVER(elf)

namespace nativesharp::linker
{
namespace
{
// LLD keeps global state while it links, so links of one process never overlap. Once LLD reports that it
// cannot run again (after a crash it recovered from), every later link fails instead of using that state.
std::mutex linkMutex;
bool linkerUsable = true;
}

bool ElfExecutableLinker::link(std::span<const std::string> arguments, std::string& error)
{
    error.clear();
    messages_.clear();
    std::vector<const char*> argv;
    argv.reserve(arguments.size() + 1);
    argv.push_back("ld.lld");
    for (const std::string& argument : arguments)
    {
        argv.push_back(argument.c_str());
    }
    std::string standardOutput;
    std::string standardError;
    llvm::raw_string_ostream outputStream(standardOutput);
    llvm::raw_string_ostream errorStream(standardError);
    const std::lock_guard<std::mutex> lock(linkMutex);
    if (!linkerUsable)
    {
        error = "the in-process ELF linker cannot run again after an earlier internal failure";
        return false;
    }
    const lld::DriverDef drivers[] = {{lld::Gnu, &lld::elf::link}};
    const lld::Result result = lld::lldMain(argv, outputStream, errorStream, drivers);
    outputStream.flush();
    errorStream.flush();
    if (!result.canRunAgain)
    {
        linkerUsable = false;
    }
    if (result.retCode != 0)
    {
        error = "ELF link failed";
        if (!standardError.empty())
        {
            error += ":\n" + standardError;
        }
        return false;
    }
    messages_ = standardOutput + standardError;
    return true;
}

const std::string& ElfExecutableLinker::messages() const noexcept
{
    return messages_;
}
}

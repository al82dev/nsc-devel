#pragma once

#include <span>
#include <string>

namespace nativesharp::linker
{
// Runs the ELF linker of LLD inside the nsc process (no external linker program).
class ElfExecutableLinker final
{
public:
    // `arguments` excludes the program name. Returns false with the linker diagnostics in `error` when
    // the link fails.
    bool link(std::span<const std::string> arguments, std::string& error);

    // Messages the linker wrote to its standard output and warnings of the last successful link.
    const std::string& messages() const noexcept;

private:
    std::string messages_;
};
}

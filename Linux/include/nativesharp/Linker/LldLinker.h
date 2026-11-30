#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace nativesharp::linker
{
// An external LLD found for the NSLink and NSAsm hooks (`--linker`, `--print-linker`); the products of nsc are
// linked by the ELF linker inside nsc.
class LldLinker final
{
public:
    LldLinker(const LldLinker&) = delete;
    LldLinker& operator=(const LldLinker&) = delete;

    static std::unique_ptr<LldLinker> discover(std::string& error);
    static std::unique_ptr<LldLinker> discoverSelected(std::string_view selection, std::string& error);
    const std::filesystem::path& executablePath() const noexcept;

private:
    explicit LldLinker(std::filesystem::path executablePath) noexcept;

    std::filesystem::path executablePath_;
};
}

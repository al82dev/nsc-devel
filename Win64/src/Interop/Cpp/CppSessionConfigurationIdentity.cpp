#include "nativesharp/Interop/CppSessionOptions.h"
#include "nativesharp/Basic/Sha256.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace nativesharp::interop
{
std::string cppSessionConfigurationIdentity(const CppSessionOptions& options)
{
    std::vector<std::uint8_t> bytes;
    const auto number = [&](std::uint64_t value)
    {
        for (unsigned i = 0; i < 8; ++i)
        {
            bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
        }
    };
    const auto text = [&](std::string_view value)
    {
        number(value.size());
        for (const unsigned char c : value)
        {
            bytes.push_back(c);
        }
    };
    const auto path = [&](const std::filesystem::path& value)
    {
        const auto encoded = value.generic_u8string();
        text(std::string_view(reinterpret_cast<const char*>(encoded.data()), encoded.size()));
    };
    // AB0 I3 (T143): v3, without driverReferencePath.
    text("NativeSharp.CppSessionConfiguration.v3");
    number(static_cast<std::uint64_t>(options.language));
    number(static_cast<std::uint64_t>(options.volatileMode));
    if (!options.rtti)
    {
        number(0x52545449U); // Rtti="false" changes the identity only when used.
    }
    if (!options.exceptions)
    {
        number(0x45584350U); // Exceptions="false", likewise.
    }
    // MR1: compiled for the MSVC DLL runtime. / Compilada para el runtime DLL de MSVC.
    if (cppSessionUsesMsvcDllRuntime(options))
    {
        text("ms-runtime-lib=dll");
    }
    text(options.languageStandard);
    text(options.targetTriple);
    // AB0 I3 (T143): driverReferencePath is no longer part of the identity: it was only the in-process driver's
    //     argv[0], which is now a fixed name (T142), so it never changes what a session parses.
    path(options.resourceDirectory);
    path(options.workingDirectory);
    number(options.includePaths.size());
    for (const auto& include : options.includePaths)
    {
        number(static_cast<std::uint64_t>(include.kind));
        path(include.path);
    }
    number(options.macros.size());
    for (const auto& macro : options.macros)
    {
        number(static_cast<std::uint64_t>(macro.action));
        text(macro.text);
    }
    number(options.input.index());
    if (const auto* file = std::get_if<CppFileInput>(&options.input))
    {
        path(file->path);
    }
    else
    {
        const auto& buffer = std::get<CppBufferInput>(options.input);
        path(buffer.virtualPath);
        text(buffer.contents);
    }
    // EN: T19-036. Only a selected CPU level adds to the identity, so the base target keeps its identities.
    // ES: T19-036. Solo un nivel de CPU elegido se agrega a la identidad; el destino base conserva las suyas.
    if (!options.targetCpu.empty())
    {
        text("target-cpu");
        text(options.targetCpu);
    }
    return basic::sha256Hex(basic::sha256(bytes));
}
} // namespace nativesharp::interop

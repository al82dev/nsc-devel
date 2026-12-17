#pragma once

#include "nativesharp/Linker/WindowsExecutableSubsystem.h"

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace nativesharp::linker
{
class LldLinker final
{
public:
    LldLinker(const LldLinker&) = delete;
    LldLinker& operator=(const LldLinker&) = delete;

    static std::unique_ptr<LldLinker> discover(std::string& error);
    static std::unique_ptr<LldLinker> discoverSelected(std::string_view selection, std::string& error);
    // EN: AB0 I2 (T127-T129). True when NSC_LINKER names a linker that is not lld-link and that linker answers
    //     `--nsc-capabilities` (exit 0) with a line equal to `capability` (`crt-startup`, `tls`, `load-config`).
    //     False when NSC_LINKER is unset, names lld-link, cannot be resolved or started, or does not list it: an
    //     NSLink without the option fails as an unknown switch and stays refused. One query per process and path.
    // ES: AB0 I2 (T127-T129). True si NSC_LINKER nombra un enlazador que no es lld-link y que declara `capability`
    //     en `--nsc-capabilities`.
    static bool configuredLinkerDeclares(std::string_view capability);
    static bool validateAddressSanitizerRuntime(const std::filesystem::path& clang,
                                                const std::filesystem::path& runtime, std::string& error);

    // Clang supplies its matching ASan runtime and CRT startup for explicitly sanitized builds.
    static bool linkAddressSanitizedExecutable(const std::filesystem::path& clang,
                                               std::span<const std::filesystem::path> objectFiles,
                                               std::span<const std::filesystem::path> libraries,
                                               const std::filesystem::path& outputPath, std::string& error);

    // Writes a separate runtime copy whose heap calls reach the ASan adapter.
    static bool adaptAddressSanitizerRuntime(const std::filesystem::path& input, const std::filesystem::path& output,
                                             std::string& error);

    const std::filesystem::path& executablePath() const noexcept;
    std::filesystem::path librarianExecutablePath() const;

    // EN: Executable and DLL links pass /opt:ref, so the linker drops every COMDAT section nothing
    //     reachable references (optimization part 2, item 50: ThinLTO objects of a final link).
    // ES: Los enlaces de ejecutable y DLL pasan /opt:ref, asi que el enlazador tira toda seccion
    //     COMDAT que nada alcanzable referencia (parte 2, punto 50: objetos ThinLTO de enlace final).
    void setRemoveUnreferencedSections(bool remove) noexcept;
    // T15: the executable entry symbol (default `__nativesharp_start`). / El simbolo de entrada del ejecutable.
    void setEntrySymbol(std::string entrySymbol);

    bool createImportLibrary(std::string_view dllName, std::span<const std::string_view> symbols,
                             const std::filesystem::path& outputPath, std::string& error) const;

    bool createStaticLibrary(std::span<const std::filesystem::path> objectFiles,
                             const std::filesystem::path& outputPath, std::string& error) const;

    bool linkDynamicLibrary(std::span<const std::filesystem::path> objectFiles,
                            std::span<const std::filesystem::path> importLibraries,
                            std::span<const std::string> exportSymbols, const std::filesystem::path& outputPath,
                            const std::filesystem::path& importLibraryPath, const std::filesystem::path& pdbPath,
                            std::string& error) const;

    bool linkExecutable(std::span<const std::filesystem::path> objectFiles,
                        std::span<const std::filesystem::path> importLibraries, const std::filesystem::path& outputPath,
                        WindowsExecutableSubsystem subsystem, std::string& error) const;

    bool linkExecutable(std::span<const std::filesystem::path> objectFiles,
                        std::span<const std::filesystem::path> importLibraries, const std::filesystem::path& outputPath,
                        WindowsExecutableSubsystem subsystem, const std::filesystem::path& pdbPath,
                        std::string& error) const;

private:
    explicit LldLinker(std::filesystem::path executablePath) noexcept;

    bool runResponseFile(const std::filesystem::path& responsePath, const std::filesystem::path& logPath,
                         std::string& error, bool libraryMode = false,
                         const std::filesystem::path& workingDirectory = {}) const;

    std::filesystem::path executablePath_;
    bool removeUnreferencedSections_ = false;
    std::string entrySymbol_ = "__nativesharp_start";
};
} // namespace nativesharp::linker

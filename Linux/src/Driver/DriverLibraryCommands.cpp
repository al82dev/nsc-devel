#include "Internal/DriverInternal.h"
#include "nativesharp/Platform/Linux/Linker/ElfDynamicSymbols.h"

#include <algorithm>

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

ExitCode Driver::runProjectHostHeaderGeneration(std::string_view inputPath, std::string_view outputPath,
                                                std::ostream &output, std::ostream &error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    addCompilationProductIdentity(
        *manifest, "host-header", pathFromUtf8(outputPath));
    frontend::ProjectCompilation compilation;
    configureProjectExecution(compilation);
    if (!measureDriverPhase(
            "precompiled-metadata",
            [&] { return configurePrecompiledModules(*manifest, compilation, loadError, true); }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        return ExitCode::CompilationError;
    }
    bool restored = false;
    if (!restoreCompilationBundle(*manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: "
              << loadError << '\n';
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    if (!compilation.compileProjectObjectLayouts(pathFromUtf8(inputPath), loadError))
    {
        if (!loadError.empty())
            error << "nsc: error: " << loadError << '\n';
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return ExitCode::CompilationError;
    }

    if (compilation.projectGraph() == nullptr || compilation.projectGraph()->rootProject() == nullptr)
    {
        error << "nsc: error: Stage 48.1 C header generation requires a valid root "
                 "project\n";
        return ExitCode::CompilationError;
    }
    const compilation::ProjectOutputKind outputKind = compilation.projectGraph()->rootProject()->outputKind();
    if (outputKind != compilation::ProjectOutputKind::Library &&
        outputKind != compilation::ProjectOutputKind::SharedLibrary)
    {
        error << "nsc: error: Stage 48.1 C headers require OutputType Library, "
                 "StaticLibrary, or SharedLibrary\n";
        return ExitCode::CompilationError;
    }

    interop::CHeaderGenerator generator;
    std::string generationError;
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    if (!measureDriverPhase("host-header",
                            [&] { return generator.writeHeader(compilation, destination, generationError); }))
    {
        error << "nsc: error: Stage 48.1 C header generation failed: " << generationError << '\n';
        return ExitCode::CompilationError;
    }
    std::ostringstream resultOutput;
    resultOutput << "C host header emission: ok\n"
                 << "output: " << destination.generic_string() << '\n';
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

ExitCode Driver::runProjectLibraryMetadataGeneration(std::string_view inputPath, std::string_view outputPath,
                                                     std::ostream &output, std::ostream &error)
{
    std::string loadError;
    std::optional<compilation::CompilationInputManifest> manifest =
        loadCompilationInputManifest(pathFromUtf8(inputPath), loadError);
    if (!manifest.has_value())
    {
        error << "nsc: error: " << loadError << '\n';
        return ExitCode::CompilationError;
    }
    addCompilationProductIdentity(
        *manifest, "library-metadata", pathFromUtf8(outputPath));
    frontend::ProjectCompilation compilation;
    configureProjectExecution(compilation);
    if (!measureDriverPhase(
            "precompiled-metadata",
            [&] { return configurePrecompiledModules(*manifest, compilation, loadError, true); }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        return ExitCode::CompilationError;
    }
    bool restored = false;
    if (!restoreCompilationBundle(*manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: "
              << loadError << '\n';
        return ExitCode::CompilationError;
    }
    if (restored)
    {
        output << manifest->bundleLookup().resultOutput;
        return ExitCode::Success;
    }
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        if (!loadError.empty())
            error << "nsc: error: " << loadError << '\n';
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return ExitCode::CompilationError;
    }
    if (compilation.projectGraph() == nullptr || compilation.projectGraph()->rootProject() == nullptr)
    {
        error << "nsc: error: Stage 48.2 metadata generation requires a valid root "
                 "project\n";
        return ExitCode::CompilationError;
    }
    const compilation::ProjectOutputKind outputKind = compilation.projectGraph()->rootProject()->outputKind();
    if (outputKind != compilation::ProjectOutputKind::Library &&
        outputKind != compilation::ProjectOutputKind::SharedLibrary)
    {
        error << "nsc: error: Stage 48.2 metadata requires OutputType Library, "
                 "StaticLibrary, or SharedLibrary\n";
        return ExitCode::CompilationError;
    }

    std::string metadataError;
    const std::filesystem::path destination = pathFromUtf8(outputPath);
    interop::LibraryMetadata metadata;
    if (!measureDriverPhase(
            "library-metadata",
            [&] { return writeVerifiedLibraryMetadata(compilation, destination, metadataError, &metadata); }))
    {
        error << "nsc: error: Stage 48.2 metadata generation failed: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    std::ostringstream resultOutput;
    resultOutput << "NativeSharp library metadata emission: ok\n"
                 << "output: " << destination.generic_string() << '\n'
                 << "format: NSMETA\n"
                 << "module: " << metadata.moduleName << '\n'
                 << "target: " << metadata.targetTriple << '\n'
                 << "types: " << metadata.types.size() << '\n'
                 << "members: " << metadata.members.size() << '\n'
                 << "exports: " << metadata.exports.size() << '\n'
                 << "abi-fingerprint: "
                 << interop::LibraryMetadataCodec::fingerprintHex(
                        metadata.abiFingerprint)
                 << '\n';
    manifest->setBundleResultOutput(resultOutput.str());
    publishCompilationBundle(*manifest);
    output << resultOutput.str();
    return ExitCode::Success;
}

ExitCode Driver::verifyLibraryMetadata(std::string_view inputPath, std::ostream &output, std::ostream &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    std::string metadataError;
    if (!codec.read(std::filesystem::path(inputPath), metadata, metadataError))
    {
        error << "nsc: error: invalid NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    if (!codec.verifyCurrentCompiler(metadata, metadataError))
    {
        error << "nsc: error: incompatible NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    output << "NativeSharp library metadata: valid\n"
           << "producer: " << metadata.producerVersion << '\n'
           << "format: NSMETA\n"
           << "module: " << metadata.moduleName << '\n'
           << "target: " << metadata.targetTriple << '\n'
           << "types: " << metadata.types.size() << '\n'
           << "members: " << metadata.members.size() << '\n'
           << "generic-templates: " << metadata.genericTemplates.size() << '\n'
           << "generic-specializations: " << metadata.genericSpecializations.size() << '\n'
           << "dispatch-tables: " << metadata.dispatchTables.size() << '\n'
           << "exports: " << metadata.exports.size() << '\n'
           << "abi-fingerprint: " << interop::LibraryMetadataCodec::fingerprintHex(metadata.abiFingerprint) << '\n';
    printMetadataAbiContract(metadata, output);
    return ExitCode::Success;
}

ExitCode Driver::diffLibraryApi(std::string_view oldMetadataPath, std::string_view newMetadataPath,
                                std::ostream &output, std::ostream &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata oldMetadata;
    interop::LibraryMetadata newMetadata;
    std::string metadataError;
    if (!codec.read(std::filesystem::path(oldMetadataPath), oldMetadata, metadataError) ||
        !codec.verifyCurrentCompiler(oldMetadata, metadataError))
    {
        error << "nsc: error: invalid old NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    if (!codec.read(std::filesystem::path(newMetadataPath), newMetadata, metadataError) ||
        !codec.verifyCurrentCompiler(newMetadata, metadataError))
    {
        error << "nsc: error: invalid new NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }

    const interop::LibraryApiDiffReport report = interop::LibraryApiDiffer::compare(oldMetadata, newMetadata);
    output << "NativeSharp API diff v1\n"
           << "old-module: " << oldMetadata.moduleName << '\n'
           << "new-module: " << newMetadata.moduleName << '\n'
           << "old-source-fingerprint: " << report.oldSourceFingerprint << '\n'
           << "new-source-fingerprint: " << report.newSourceFingerprint << '\n'
           << "old-abi-surface-fingerprint: " << report.oldAbiSurfaceFingerprint << '\n'
           << "new-abi-surface-fingerprint: " << report.newAbiSurfaceFingerprint << '\n'
           << "old-metadata-abi-fingerprint: "
           << interop::LibraryMetadataCodec::fingerprintHex(oldMetadata.abiFingerprint) << '\n'
           << "new-metadata-abi-fingerprint: "
           << interop::LibraryMetadataCodec::fingerprintHex(newMetadata.abiFingerprint) << '\n'
           << "source-compatible: " << (report.sourceCompatible ? "yes" : "no") << '\n'
           << "abi-compatible: " << (report.abiCompatible ? "yes" : "no") << '\n'
           << "classification: " << interop::LibraryApiDiffer::classification(report) << '\n'
           << "changes: " << report.changes.size() << '\n';
    for (const interop::LibraryApiChange &change : report.changes)
    {
        output << "  [" << interop::LibraryApiDiffer::impactName(change.impact) << "] " << change.domain << ' '
               << change.identity << ": " << change.detail << '\n';
    }
    return report.sourceCompatible && report.abiCompatible ? ExitCode::Success : ExitCode::CompilationError;
}

ExitCode Driver::dumpLibraryApiSurface(std::string_view metadataPath, std::ostream &output, std::ostream &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    std::string metadataError;
    if (!codec.read(std::filesystem::path(metadataPath), metadata, metadataError) ||
        !codec.verifyCurrentCompiler(metadata, metadataError))
    {
        error << "nsc: error: invalid NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    const std::string source = interop::LibraryApiDiffer::sourceSurfaceManifest(metadata);
    const std::string abi = interop::LibraryApiDiffer::abiSurfaceManifest(metadata);
    output << "NativeSharp canonical API surface v2\n"
           << "module: " << metadata.moduleName << '\n'
           << "source-fingerprint: " << interop::LibraryApiDiffer::sourceFingerprint(metadata) << '\n'
           << "abi-fingerprint: " << interop::LibraryApiDiffer::abiSurfaceFingerprint(metadata) << '\n'
           << "source-bytes: " << source.size() << '\n'
           << source << '\n'
           << "abi-bytes: " << abi.size() << '\n'
           << abi << '\n';
    return ExitCode::Success;
}

ExitCode Driver::dumpLibraryAbi(std::string_view metadataPath, std::ostream &output, std::ostream &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    std::string metadataError;
    if (!codec.read(std::filesystem::path(metadataPath), metadata, metadataError) ||
        !codec.verifyCurrentCompiler(metadata, metadataError))
    {
        error << "nsc: error: invalid NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    interop::LibraryAbiReporter::write(metadata, output);
    return ExitCode::Success;
}

ExitCode Driver::diffLibraryAbi(std::string_view oldMetadataPath, std::string_view newMetadataPath,
                                std::ostream &output, std::ostream &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata oldMetadata;
    interop::LibraryMetadata newMetadata;
    std::string metadataError;
    if (!codec.read(std::filesystem::path(oldMetadataPath), oldMetadata, metadataError) ||
        !codec.verifyCurrentCompiler(oldMetadata, metadataError))
    {
        error << "nsc: error: invalid old NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }
    if (!codec.read(std::filesystem::path(newMetadataPath), newMetadata, metadataError) ||
        !codec.verifyCurrentCompiler(newMetadata, metadataError))
    {
        error << "nsc: error: invalid new NativeSharp library metadata: " << metadataError << '\n';
        return ExitCode::CompilationError;
    }

    const interop::LibraryApiDiffReport report = interop::LibraryApiDiffer::compare(oldMetadata, newMetadata);
    std::vector<const interop::LibraryApiChange *> abiChanges;
    for (const interop::LibraryApiChange &change : report.changes)
        if (change.domain == "abi")
            abiChanges.push_back(&change);
    const std::string classification = abiChanges.empty()     ? "identical"
                                       : report.abiCompatible ? "additive"
                                                              : "abi-breaking";
    output << "NativeSharp ABI diff v1\n"
           << "old-module: " << oldMetadata.moduleName << '\n'
           << "new-module: " << newMetadata.moduleName << '\n'
           << "old-abi-surface-fingerprint: " << report.oldAbiSurfaceFingerprint << '\n'
           << "new-abi-surface-fingerprint: " << report.newAbiSurfaceFingerprint << '\n'
           << "abi-compatible: " << (report.abiCompatible ? "yes" : "no") << '\n'
           << "classification: " << classification << '\n'
           << "changes: " << abiChanges.size() << '\n';
    for (const interop::LibraryApiChange *change : abiChanges)
    {
        output << "  [" << interop::LibraryApiDiffer::impactName(change->impact) << "] " << change->identity << ": "
               << change->detail << '\n';
    }
    return report.abiCompatible ? ExitCode::Success : ExitCode::CompilationError;
}

void printVerifiedLibraryArtifacts(const interop::LibraryMetadata &metadata, const std::filesystem::path &metadataFile,
                                   const std::filesystem::path &libraryFile, bool sharedLibrary,
                                   const linker::TargetArchiveVerifier &archiveVerifier,
                                   std::span<const std::string> requiredSymbols, std::ostream &output)
{
    output << "NativeSharp library artifacts: valid\n"
           << "module: " << metadata.moduleName << '\n'
           << "metadata: " << metadataFile.generic_string() << '\n'
           << "library: " << libraryFile.generic_string() << '\n';
    if (sharedLibrary)
    {
        output << "product-kind: shared library\n"
               << "library-exports: " << archiveVerifier.info().symbolNames.size() << '\n';
    }
    else
    {
        output << "product-kind: static archive\n"
               << "archive-members: " << archiveVerifier.info().memberCount << '\n'
               << "archive-symbols: " << archiveVerifier.info().symbolNames.size() << '\n';
    }
    output << "required-symbols: " << requiredSymbols.size() << '\n'
           << "abi-fingerprint: " << interop::LibraryMetadataCodec::fingerprintHex(metadata.abiFingerprint) << '\n';
    printMetadataAbiContract(metadata, output);
}

ExitCode Driver::verifyLibraryArtifacts(std::string_view metadataPath, std::string_view libraryPath,
                                        std::ostream &output, std::ostream &error)
{
    const std::filesystem::path metadataFile(metadataPath);
    const std::filesystem::path libraryFile(libraryPath);

    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    std::string detail;
    if (!codec.read(metadataFile, metadata, detail))
    {
        error << "nsc: error: invalid metadata in library artifact set: " << detail << '\n';
        return ExitCode::CompilationError;
    }
    if (!codec.verifyCurrentCompiler(metadata, detail))
    {
        error << "nsc: error: incompatible metadata in library artifact set: " << detail << '\n';
        return ExitCode::CompilationError;
    }
    // A static archive must hold x86-64 ELF objects; a shared library must be an x86-64 ELF shared object whose
    // dynamic symbols include every symbol the metadata requires.
    const bool sharedLibrary = linker::ElfDynamicSymbols::isSharedLibrary(libraryFile);
    linker::TargetArchiveVerifier archiveVerifier;
    if (!archiveVerifier.verify(libraryFile))
    {
        error << "nsc: error: library artifact '" << libraryFile.generic_string() << "' is not a valid "
              << (sharedLibrary ? "shared library" : "static archive") << ": " << archiveVerifier.error() << '\n';
        return ExitCode::CompilationError;
    }

    const std::vector<std::string> requiredSymbols = metadataRequiredSymbols(metadata);
    const std::vector<std::string> archiveMissing = missingSymbols(requiredSymbols, archiveVerifier.info().symbolNames);
    // EN: The dynamic symbols of a shared library are its export table: like the DLL of the Windows tree, it must
    //     export exactly what the metadata requires, so both missing and unexpected exports are reported.
    // ES: Los simbolos dinamicos de una biblioteca compartida son su tabla de exportaciones: como la DLL del arbol
    //     de Windows, debe exportar exactamente lo que la metadata requiere; se reportan las faltantes y las de mas.
    if (sharedLibrary)
    {
        std::vector<std::string> actualExports = archiveVerifier.info().symbolNames;
        std::sort(actualExports.begin(), actualExports.end());
        actualExports.erase(std::unique(actualExports.begin(), actualExports.end()), actualExports.end());
        const std::vector<std::string> unexpectedExports = missingSymbols(actualExports, requiredSymbols);
        if (!archiveMissing.empty() || !unexpectedExports.empty())
        {
            error << "nsc: error: shared library export table of '" << libraryFile.generic_string()
                  << "' does not match metadata module '" << metadata.moduleName << "'";
            if (!archiveMissing.empty())
            {
                error << "; missing " << archiveMissing.size() << ": " << describeSymbols(archiveMissing);
            }
            if (!unexpectedExports.empty())
            {
                error << "; unexpected " << unexpectedExports.size() << ": " << describeSymbols(unexpectedExports);
            }
            error << '\n';
            return ExitCode::CompilationError;
        }
    }
    if (!archiveMissing.empty())
    {
        error << "nsc: error: library artifact '" << libraryFile.generic_string() << "' is missing "
              << archiveMissing.size() << " symbol(s) required by metadata module '" << metadata.moduleName
              << "': " << describeSymbols(archiveMissing) << '\n';
        return ExitCode::CompilationError;
    }

    // Artifact integrity is independent from source reconstruction. Validate the library first so a syntax failure
    // in generated public API does not hide a broken archive or export set.
    if (!verifyPrecompiledPublicSource(metadata, detail))
    {
        error << "nsc: error: metadata public API cannot be materialized for a consumer: " << detail
              << "\nlibrary validated before source materialization\n";
        return ExitCode::CompilationError;
    }

    printVerifiedLibraryArtifacts(metadata, metadataFile, libraryFile, sharedLibrary, archiveVerifier,
                                  requiredSymbols, output);
    return ExitCode::Success;
}
} // namespace nativesharp::driver

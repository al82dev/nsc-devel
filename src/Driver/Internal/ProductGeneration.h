#pragma once

#include "DriverCompilationUnit.h"

// EN: Common steps of product generation (DriverArtifactGeneration.cpp) that the platform box uses to link and
//     publish executables and libraries of the default target (src/Platform/<Box>/Driver/).
// ES: Pasos comunes de la generacion de productos (DriverArtifactGeneration.cpp) que la caja de plataforma usa
//     para enlazar y publicar ejecutables y bibliotecas del destino por defecto (src/Platform/<Caja>/Driver/).
namespace nativesharp::driver
{
std::vector<linker::ExternalImportModule> collectExternalImports(const frontend::ProjectOopMirModel &mirModel);
std::unique_ptr<llvm_backend::ProjectOopObjectBundle> generateProjectObjects(
    frontend::ProjectCompilation &compilation, llvm_backend::DebugInformationKind debugInformation,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
    llvm_backend::LinkTimeOptimizationMode linkTimeOptimization, std::string &error,
    bool captureThinLtoUnits = false, std::vector<llvm_backend::ThinLtoLibraryUnits> thinLtoLibraries = {},
    std::optional<std::vector<std::string>> thinLtoPreservedSymbols = std::nullopt,
    bool referencedCppInlineOnly = false);
bool validateSystemImportsWhenRequested(std::span<const linker::ExternalImportModule> externalImports,
                                        std::ostream &error);
bool appendCppTlsAliasedFunctionImports(
    const frontend::ProjectCompilation &compilation,
    const std::vector<std::filesystem::path> &runtimeLibraries,
    std::vector<linker::ExternalImportModule> &imports, std::string &error);
std::string selectDirectLinkedProductLinker(
    const compilation::CompilationInputManifest& manifest, std::string_view requested,
    const std::vector<std::filesystem::path>& extraLinkLibraries);
bool prepareExecutableProject(std::string_view inputPath,
                              compilation::CompilationInputManifest &manifest,
                              frontend::ProjectCompilation &compilation,
                              const frontend::ProjectOopMirFunction *&entryFunction,
                               bool &restored, std::ostream &error);
bool rejectUnstartedCrtInitializers(std::span<const std::filesystem::path> objects,
                                           std::span<const std::filesystem::path> linkLibraries, bool executable,
                                           std::ostream &error);
void explainMissingCppSymbols(const frontend::ProjectCompilation &compilation,
                                     std::span<const std::filesystem::path> objects,
                                     std::span<const std::filesystem::path> linkLibraries, std::ostream &error);
bool stageCppStaticDependencies(const frontend::ProjectCompilation &compilation,
                                const StaticLibraryPublication &publication,
                                ArtifactPublisher &publisher, std::string &error);
bool prepareStaticLibraryProject(std::string_view inputPath,
                                 compilation::CompilationInputManifest &manifest,
                                 frontend::ProjectCompilation &compilation,
                                 std::vector<std::filesystem::path> &referencedLibraries,
                                 std::vector<std::filesystem::path> &runtimeLibraries,
                                 std::vector<linker::ExternalImportModule> &inheritedImports,
                                 bool &restored, std::ostream &error);
bool prepareDynamicLibraryProject(std::string_view inputPath,
                                  compilation::CompilationInputManifest &manifest,
                                  frontend::ProjectCompilation &compilation,
                                  bool &restored, std::ostream &error);
bool collectDynamicLibraryExports(const frontend::ProjectCompilation &compilation,
                                  std::vector<std::string> &exportSymbols, std::ostream &error);
}

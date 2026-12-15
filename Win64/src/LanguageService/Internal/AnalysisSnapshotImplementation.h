#pragma once

#include "SemanticIndex.h"
#include "nativesharp/Compilation/ProjectLoadOptions.h"
#include "nativesharp/LanguageService/AnalysisSnapshot.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace nativesharp::language_service
{
class AnalysisSnapshot::Implementation final
{
public:
    AnalysisTimings timings;
    std::uint64_t generation = 0;
    std::uint64_t analysisNanoseconds = 0;
    std::filesystem::path projectPath;
    compilation::ProjectLoadOptions projectLoadOptions;
    std::unordered_map<std::string, std::int64_t> documentVersions;
    bool currentAnalysisSucceeded = false;
    bool usedPreviousSemanticModel = false;
    bool cancelled = false;
    std::string error;
    std::vector<LanguageDiagnostic> diagnostics;
    std::shared_ptr<frontend::ProjectCompilation> currentCompilation;
    std::shared_ptr<SemanticIndex> semanticIndex;
};
}

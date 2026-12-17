#pragma once

#include "SemanticIndex.h"
#include "nativesharp/Frontend/ProjectBodyReuse.h"
#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Compilation/ProjectLoader.h"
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
struct SourceGraphSnapshot
{
    compilation::ProjectLoader loader;
    compilation::ProjectGraph graph;
};

class AnalysisSnapshot::Implementation final
{
public:
    std::shared_ptr<const SourceGraphSnapshot> sourceGraph;
    std::shared_ptr<const frontend::ProjectBodyCache> bodyCache;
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
} // namespace nativesharp::language_service

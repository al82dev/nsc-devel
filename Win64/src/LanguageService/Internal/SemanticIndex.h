#pragma once

#include "IndexedCall.h"
#include "IndexedReference.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/LanguageService/LanguageSymbol.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace nativesharp::language_service
{
struct SemanticIndex final
{
    std::shared_ptr<frontend::ProjectCompilation> compilation;
    std::vector<LanguageSymbol> symbols;
    std::vector<IndexedReference> references;
    std::vector<IndexedCall> calls;

    struct FileEntries
    {
        std::vector<std::size_t> symbols;
        std::vector<std::size_t> references;
    };

    std::unordered_map<std::string, FileEntries> files;
    std::unordered_map<std::string, std::vector<std::size_t>> overloads;
    std::vector<std::vector<std::size_t>> referencesBySymbol;
};
} // namespace nativesharp::language_service

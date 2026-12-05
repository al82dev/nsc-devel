#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Interop/CppHeaderIndexFormat.h"
#include "nativesharp/Interop/CppInteropSession.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nativesharp::interop
{
struct CppHeaderIndexRecordExtra
{
    std::optional<CppRecordValueOperations> valueOperations;
    std::optional<std::vector<CppImplicitLifetimeDeclaration>> implicitLifetimeDeclarations;
    std::optional<bool> cPlainReplaySyntax;
    std::optional<bool> cppPlainReplaySyntax;
    std::optional<bool> cPackedReplaySyntax;
    bool hasMemberTemplates = false;
};

struct CppHeaderIndexInput
{
    CppSessionOptions options;
    std::string compilerBuildId;
    std::string clangVersion;
    std::optional<std::size_t> topLevelDeclarationCount;
    std::optional<bool> microsoftVolatileSemantics;
    std::optional<basic::Sha256Digest> preprocessingFingerprint;
    bool hasVariableTemplates = false;
    std::vector<CppSourceFileContent> dependencies;
    std::vector<CppSessionDiagnostic> diagnostics;
    std::vector<CppNamespaceDeclaration> namespaces;
    std::vector<CppTypeAliasDeclaration> typeAliases;
    std::vector<CppEnumDeclaration> enums;
    std::vector<CppRecordDeclaration> records;
    // Indexed in parallel with `records` (may be empty or have size == records.size()).
    std::vector<CppHeaderIndexRecordExtra> recordExtras;
    std::vector<CppFunctionDeclaration> freeFunctions;
    std::vector<CppGlobalDeclaration> globals;
    std::vector<CppMacroName> macros;
    std::vector<CppTemplateName> templates;
    std::vector<std::string> memberTemplateNames;
    std::vector<std::string> recordsWithMemberTemplates;
    std::vector<std::pair<std::string, std::string>> identifierMacroExpansions;
    std::vector<std::pair<std::string, std::string>> macroProvenances;
    std::vector<std::pair<std::string, std::string>> functionTemplateProvenances;
};

class CppHeaderIndexWriter
{
public:
    // Serializes `input` into a complete .nscppidx binary image in memory.
    static bool serialize(const CppHeaderIndexInput& input,
                          std::vector<std::uint8_t>& outBytes,
                          std::string& error);

    // Serializes `input` and publishes atomically to `outputPath` (.tmp.<pid>.<ord> + atomic rename).
    static bool writeToFile(const CppHeaderIndexInput& input,
                            const std::filesystem::path& outputPath,
                            std::string& error);

    // Captures all snapshots from a live CppInteropSession and writes .nscppidx atomically.
    static bool writeFromSession(const CppInteropSession& session,
                                 const std::filesystem::path& outputPath,
                                 std::string_view compilerBuildId,
                                 std::string_view clangVersion,
                                 std::string& error);
};
}

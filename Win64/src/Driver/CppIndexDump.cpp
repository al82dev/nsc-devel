#include "Internal/DriverInternal.h"

#ifdef NSC_ENABLE_CPP_INTEROP
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#include "nativesharp/Interop/CppIncrementalTemplateCache.h"
#endif

#include <algorithm>
#include <string>
#include <vector>

namespace nativesharp::driver
{
#ifdef NSC_ENABLE_CPP_INTEROP
namespace
{
// AB0 S9 (T050): an optional number, or "-" when the index does not carry it.
template <typename Value> std::string optionalNumber(const std::optional<Value>& value)
{
    return value ? std::to_string(*value) : std::string("-");
}

const char* recordKindName(interop::CppRecordKind kind)
{
    switch (kind)
    {
    case interop::CppRecordKind::Struct:
        return "struct";
    case interop::CppRecordKind::Class:
        return "class";
    case interop::CppRecordKind::Union:
        return "union";
    }
    return "?";
}

// AB0 S9 (T052): the keys of a .nscppinc, sorted so two dumps compare line by line.
ExitCode dumpIncrementalCache(std::string_view inputPath, const std::filesystem::path& cachePath, std::ostream& output,
                              std::ostream& error)
{
    interop::CppIncrementalTemplateCache cache;
    basic::Sha256Digest configHash{};
    std::string loadError;
    if (!cache.loadForInspection(cachePath, configHash, loadError))
    {
        error << "nsc: error: cannot read C/C++ incremental cache '" << inputPath << "': " << loadError << "\n";
        return ExitCode::CompilationError;
    }
    output << "cpp-incremental-cache " << inputPath << "\n";
    output << "config-hash " << basic::sha256Hex(configHash) << "\n";
    std::vector<const std::pair<const std::string, interop::CppTemplateInstantiation>*> instantiations;
    for (const auto& entry : cache.instantiations())
    {
        instantiations.push_back(&entry);
    }
    std::sort(instantiations.begin(), instantiations.end(),
              [](const auto* left, const auto* right)
              {
                  return left->first < right->first;
              });
    output << "instantiations " << instantiations.size() << "\n";
    for (const auto* entry : instantiations)
    {
        const interop::CppTemplateInstantiation& value = entry->second;
        output << "instantiation " << entry->first << " instantiated=" << (value.instantiated ? 1 : 0)
               << " name=" << value.name << " usr=" << (value.clangUsr ? *value.clangUsr : std::string("-"))
               << " alias=" << (value.aliasTarget ? 1 : 0) << "\n";
    }
    std::vector<const std::pair<const std::string, std::optional<std::pair<std::uint64_t, bool>>>*> constants;
    for (const auto& entry : cache.integerConstExprs())
    {
        constants.push_back(&entry);
    }
    std::sort(constants.begin(), constants.end(),
              [](const auto* left, const auto* right)
              {
                  return left->first < right->first;
              });
    output << "integer-constants " << constants.size() << "\n";
    for (const auto* entry : constants)
    {
        output << "integer-constant " << entry->first << " = ";
        if (entry->second)
        {
            output << entry->second->first << (entry->second->second ? " signed" : " unsigned") << "\n";
        }
        else
        {
            output << "rejected\n";
        }
    }
    return ExitCode::Success;
}
} // namespace
#endif

// AB0 S9 (T050, T052): `nsc --dump-cpp-index <file>` prints what a .nscppidx (or a .nscppinc) holds, one line per
// entry, so an audit can say whether the index carries what a query asked for. The file is opened without identity
// checks (no compiler, Clang or configuration hash is expected): this is a reading tool, never a reuse decision.
ExitCode Driver::runDumpCppIndex(std::string_view inputPath, std::ostream& output, std::ostream& error)
{
#ifndef NSC_ENABLE_CPP_INTEROP
    (void)inputPath;
    (void)output;
    error << "nsc: error: this compiler was built without C/C++ interoperability\n";
    return ExitCode::CommandLineError;
#else
    const std::filesystem::path indexPath = pathFromUtf8(inputPath);
    if (indexPath.extension() == ".nscppinc")
    {
        return dumpIncrementalCache(inputPath, indexPath, output, error);
    }
    interop::CppHeaderIndexReader reader;
    std::string openError;
    if (!reader.open(indexPath, interop::CppHeaderIndexValidation{}, openError))
    {
        error << "nsc: error: cannot read C/C++ header index '" << inputPath << "': " << openError << '\n';
        return ExitCode::CompilationError;
    }
    output << "cpp-index " << inputPath << '\n';
    const std::size_t recordCount = reader.recordCount();
    output << "records " << recordCount << '\n';
    for (std::size_t index = 0; index < recordCount; ++index)
    {
        const auto summary = reader.readRecordSummary(index);
        if (!summary)
        {
            output << "record " << index << " unreadable\n";
            continue;
        }
        output << "record " << index << ' ' << recordKindName(summary->kind) << " name=" << summary->qualifiedName
               << " usr=" << (summary->clangUsr ? *summary->clangUsr : std::string_view("-"))
               << " sizeBits=" << optionalNumber(summary->sizeBits)
               << " alignmentBits=" << optionalNumber(summary->alignmentBits)
               << " odrHash=" << optionalNumber(summary->odrHash) << " fields=" << summary->fieldCount
               << " methods=" << summary->methodCount << " complete=" << (summary->complete ? 1 : 0) << '\n';
    }
    // AB0 S9 (T051): template and macro names, member templates and provenances.
    const std::vector<interop::CppTemplateName> templates = reader.readAllTemplates();
    output << "templates " << templates.size() << '\n';
    for (const interop::CppTemplateName& name : templates)
    {
        output << "template " << (name.function ? "function" : "type") << ' ' << name.qualifiedName << '\n';
    }
    const std::vector<interop::CppMacroName> macros = reader.readAllMacros();
    output << "macros " << macros.size() << '\n';
    for (const interop::CppMacroName& macro : macros)
    {
        output << "macro " << macro.name << " functionLike=" << (macro.functionLike ? 1 : 0)
               << " constant=" << (macro.constant ? 1 : 0) << '\n';
    }
    interop::CppHeaderIndexSessionMetadata metadata;
    if (!reader.readSessionMetadata(metadata))
    {
        output << "metadata unreadable\n";
        return ExitCode::Success;
    }
    output << "member-templates " << metadata.memberTemplateNames.size() << '\n';
    for (const std::string& name : metadata.memberTemplateNames)
    {
        output << "member-template " << name << '\n';
    }
    output << "records-with-member-templates " << metadata.recordsWithMemberTemplates.size() << '\n';
    for (const std::string& usr : metadata.recordsWithMemberTemplates)
    {
        output << "record-with-member-templates " << usr << '\n';
    }
    output << "identifier-macro-expansions " << metadata.identifierMacroExpansions.size() << '\n';
    for (const auto& [name, expansion] : metadata.identifierMacroExpansions)
    {
        output << "identifier-macro-expansion " << name << " = " << expansion << '\n';
    }
    output << "macro-provenances " << metadata.macroProvenances.size() << '\n';
    for (const auto& [name, provenance] : metadata.macroProvenances)
    {
        output << "macro-provenance " << name << " = " << provenance << '\n';
    }
    output << "function-template-provenances " << metadata.functionTemplateProvenances.size() << '\n';
    for (const auto& [name, provenance] : metadata.functionTemplateProvenances)
    {
        output << "function-template-provenance " << name << " = " << provenance << '\n';
    }
    return ExitCode::Success;
#endif
}
} // namespace nativesharp::driver

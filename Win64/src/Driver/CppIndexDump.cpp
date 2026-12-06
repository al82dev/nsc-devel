#include "Internal/DriverInternal.h"

#ifdef NSC_ENABLE_CPP_INTEROP
#include "nativesharp/Interop/CppHeaderIndexReader.h"
#endif

#include <string>

namespace nativesharp::driver
{
#ifdef NSC_ENABLE_CPP_INTEROP
namespace
{
// AB0 S9 (T050): an optional number, or "-" when the index does not carry it.
template <typename Value>
std::string optionalNumber(const std::optional<Value>& value)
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
} // namespace
#endif

// AB0 S9 (T050): `nsc --dump-cpp-index <file>` prints what a .nscppidx holds, one line per entry, so an audit can
// say whether the index carries what a query asked for. The file is opened without identity checks (no compiler,
// Clang or configuration hash is expected): this is a reading tool, never a reuse decision.
ExitCode Driver::runDumpCppIndex(std::string_view inputPath, std::ostream& output, std::ostream& error)
{
#ifndef NSC_ENABLE_CPP_INTEROP
    (void)inputPath;
    (void)output;
    error << "nsc: error: this compiler was built without C/C++ interoperability\n";
    return ExitCode::CommandLineError;
#else
    const std::filesystem::path indexPath = pathFromUtf8(inputPath);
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
    return ExitCode::Success;
#endif
}
} // namespace nativesharp::driver

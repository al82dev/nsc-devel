#include "nativesharp/Compilation/ProjectLoader.h"

#include "Internal/LibraryReferenceDescriptor.h"
#include "Internal/ProjectDescriptor.h"
#include "Internal/ProjectLoaderCache.h"
#include "Internal/SourceIncludeRule.h"
#include "Internal/RuntimeTlsImportDirectory.h"
#include "Internal/StandardPackageLookup.h"

#include "nativesharp/Compilation/GlobPattern.h"
#include "nativesharp/Compilation/ImplicitProjectRegistry.h"
#include "nativesharp/Compilation/PrecompiledProductSidecarPath.h"
#include "nativesharp/Compilation/SimpleXmlParser.h"
#include "nativesharp/Compilation/SdkManifest.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nativesharp::compilation
{
namespace
{

bool parsePositiveDecimal(std::string_view value, std::size_t maximum, std::size_t& result)
{
    if (value.empty())
    {
        return false;
    }
    std::size_t parsed = 0;
    for (const char character : value)
    {
        if (character < '0' || character > '9')
        {
            return false;
        }
        const std::size_t digit = static_cast<std::size_t>(character - '0');
        if (parsed > (maximum - digit) / 10U)
        {
            return false;
        }
        parsed = parsed * 10U + digit;
    }
    if (parsed == 0 || parsed > maximum)
    {
        return false;
    }
    result = parsed;
    return true;
}

std::string trim(std::string_view value)
{
    std::size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin])) != 0)
    {
        ++begin;
    }
    std::size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0)
    {
        --end;
    }
    return std::string(value.substr(begin, end - begin));
}

const std::string* attribute(const SimpleXmlElement& element, std::string_view name)
{
    const auto found = std::find_if(element.attributes.begin(), element.attributes.end(),
                                    [name](const auto& item)
                                    {
                                        return item.first == name;
                                    });
    return found == element.attributes.end() ? nullptr : &found->second;
}

bool hasOnlyAttributes(const SimpleXmlElement& element, std::initializer_list<std::string_view> allowed,
                       std::string& error)
{
    for (const auto& [name, value] : element.attributes)
    {
        static_cast<void>(value);
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
        {
            error = "element '" + element.name + "' has unsupported attribute '" + name + "'";
            return false;
        }
    }
    return true;
}

bool isIdentifier(std::string_view value)
{
    if (value.empty())
    {
        return false;
    }
    const auto isStart = [](unsigned char character)
    {
        return std::isalpha(character) != 0 || character == '_';
    };
    if (!isStart(static_cast<unsigned char>(value.front())))
    {
        return false;
    }
    for (const char character : value.substr(1))
    {
        const unsigned char current = static_cast<unsigned char>(character);
        if (!isStart(current) && std::isdigit(current) == 0)
        {
            return false;
        }
    }
    return true;
}

bool equalsFolded(std::string_view left, std::string_view right)
{
    if (left.size() != right.size())
    {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index)
    {
        const unsigned char leftValue = static_cast<unsigned char>(left[index]);
        const unsigned char rightValue = static_cast<unsigned char>(right[index]);
        if (std::tolower(leftValue) != std::tolower(rightValue))
        {
            return false;
        }
    }
    return true;
}

std::string displayPathUtf8(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::filesystem::path pathFromUtf8(std::string_view value)
{
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}

std::string pathKey(const std::filesystem::path& path)
{
    std::string key = displayPathUtf8(path);
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char value)
                   {
                       return static_cast<char>(std::tolower(value));
                   });
    return key;
}

bool parsePatterns(std::string_view text, std::vector<GlobPattern>& patterns, std::string& error)
{
    std::size_t begin = 0;
    while (begin <= text.size())
    {
        const std::size_t end = text.find(';', begin);
        const std::size_t count = end == std::string_view::npos ? text.size() - begin : end - begin;
        const std::string item = trim(text.substr(begin, count));
        if (item.empty())
        {
            error = "glob list contains an empty pattern";
            return false;
        }
        GlobPattern pattern(item);
        if (!pattern.isValid())
        {
            error = "invalid glob pattern '" + item + "': " + pattern.validationError();
            return false;
        }
        patterns.push_back(std::move(pattern));
        if (end == std::string_view::npos)
        {
            break;
        }
        begin = end + 1;
    }
    return true;
}

bool validateEmptyBody(const SimpleXmlElement& element, std::string& error)
{
    if (!element.children.empty() || !trim(element.text).empty())
    {
        error = "element '" + element.name + "' must be empty";
        return false;
    }
    return true;
}

std::optional<bool> parseIdentityProperty(const SimpleXmlElement& property, const std::string& value,
                                          ProjectDescriptor& descriptor, std::string& error)
{
    if (property.name == "Name")
    {
        if (descriptor.name.has_value())
        {
            error = "project property 'Name' is declared more than once";
            return false;
        }
        descriptor.name = value;
        return true;
    }
    if (property.name == "Package")
    {
        if (descriptor.packageName.has_value())
        {
            error = "project property 'Package' is declared more than once";
            return false;
        }
        if (!isIdentifier(value))
        {
            error = "Package must be a NativeSharp identifier";
            return false;
        }
        descriptor.packageName = value;
        return true;
    }
    if (property.name == "VcToolsIncludeRoot")
    {
        if (descriptor.vcToolsIncludeRoot.has_value())
        {
            error = "project property 'VcToolsIncludeRoot' is declared more than once";
            return false;
        }
        if (value.empty())
        {
            error = "VcToolsIncludeRoot requires a directory";
            return false;
        }
        descriptor.vcToolsIncludeRoot = value;
        return true;
    }
    if (property.name == "WindowsSdkIncludeRoot")
    {
        if (descriptor.windowsSdkIncludeRoot.has_value())
        {
            error = "project property 'WindowsSdkIncludeRoot' is declared more than once";
            return false;
        }
        if (value.empty())
        {
            error = "WindowsSdkIncludeRoot requires a directory";
            return false;
        }
        descriptor.windowsSdkIncludeRoot = value;
        return true;
    }
    if (property.name == "OutputType")
    {
        if (descriptor.outputKind.has_value())
        {
            error = "project property 'OutputType' is declared more than once";
            return false;
        }
        if (equalsFolded(value, "Exe"))
        {
            descriptor.outputKind = ProjectOutputKind::Executable;
        }
        else if (equalsFolded(value, "Library") || equalsFolded(value, "StaticLibrary"))
        {
            descriptor.outputKind = ProjectOutputKind::Library;
        }
        else if (equalsFolded(value, "SharedLibrary"))
        {
            descriptor.outputKind = ProjectOutputKind::SharedLibrary;
        }
        else
        {
            error = "OutputType must be 'Exe', 'Library', 'StaticLibrary', or 'SharedLibrary'";
            return false;
        }
        return true;
    }
    return std::nullopt;
}

std::optional<bool> parseExecutionProperty(const SimpleXmlElement& property, const std::string& value,
                                           ProjectDescriptor& descriptor, std::string& error)
{
    if (property.name == "CppConsumerVolatileMode")
    {
        if (descriptor.cppConsumerVolatileMode.has_value())
        {
            error = "project property 'CppConsumerVolatileMode' is declared more than once";
            return false;
        }
        if (value == "Microsoft")
        {
            descriptor.cppConsumerVolatileMode = CppConsumerVolatileMode::Microsoft;
        }
        else if (value == "ISO")
        {
            descriptor.cppConsumerVolatileMode = CppConsumerVolatileMode::Iso;
        }
        else
        {
            error = "CppConsumerVolatileMode must be 'Microsoft' or 'ISO'";
            return false;
        }
        return true;
    }
    if (property.name == "OptimizationLevel")
    {
        if (descriptor.buildSettings.optimizationLevel.has_value())
        {
            error = "project property 'OptimizationLevel' is declared more than once";
            return false;
        }
        if (value.size() != 2U || (value[0] != 'O' && value[0] != 'o') || value[1] < '0' || value[1] > '3')
        {
            error = "OptimizationLevel must be 'O0', 'O1', 'O2', or 'O3'";
            return false;
        }
        descriptor.buildSettings.optimizationLevel = static_cast<unsigned>(value[1] - '0');
        return true;
    }
    if (property.name == "CpuLevel")
    {
        if (descriptor.buildSettings.cpuLevel.has_value())
        {
            error = "project property 'CpuLevel' is declared more than once";
            return false;
        }
        if (value != "x86-64" && value != "x86-64-v1" && value != "x86-64-v2" && value != "x86-64-v3" &&
            value != "x86-64-v4")
        {
            error = "CpuLevel must be 'x86-64', 'x86-64-v2', 'x86-64-v3', or 'x86-64-v4'";
            return false;
        }
        descriptor.buildSettings.cpuLevel = value;
        return true;
    }
    if (property.name == "Language")
    {
        // Compatibility-only input. Historical project files remain readable, but this
        // value cannot select, hide, or reject syntax in the cumulative language.
        (void)value;
        return true;
    }
    if (property.name == "PanicProfile")
    {
        if (descriptor.panicProfile.has_value())
        {
            error = "project property 'PanicProfile' is declared more than once";
            return false;
        }
        descriptor.panicProfile = language::parsePanicProfile(value);
        if (!descriptor.panicProfile.has_value())
        {
            error = "PanicProfile must be 'abort' or 'unwind-native'";
            return false;
        }
        return true;
    }
    if (property.name == "PanicHandler")
    {
        if (descriptor.panicHandler.has_value())
        {
            error = "project property 'PanicHandler' is declared more than once";
            return false;
        }
        if (value.empty() || value.size() > 255U ||
            std::ranges::any_of(value,
                                [](unsigned char ch)
                                {
                                    return ch <= 0x20U || ch == 0x7fU;
                                }))
        {
            error = "PanicHandler must be a non-empty qualified function name without whitespace";
            return false;
        }
        descriptor.panicHandler = value;
        return true;
    }
    return std::nullopt;
}

std::optional<bool> parsePathProperty(const SimpleXmlElement& property, const std::string& value,
                                      ProjectDescriptor& descriptor, std::string& error)
{
    if (property.name == "OutputPath")
    {
        if (descriptor.buildSettings.outputPath.has_value())
        {
            error = "project property 'OutputPath' is declared more than once";
            return false;
        }
        descriptor.buildSettings.outputPath = std::filesystem::path(value);
        return true;
    }
    if (property.name == "LibraryReferenceRoot")
    {
        if (descriptor.buildSettings.libraryReferenceRoot.has_value())
        {
            error = "project property 'LibraryReferenceRoot' is declared more than once";
            return false;
        }
        descriptor.buildSettings.libraryReferenceRoot = std::filesystem::path(value);
        return true;
    }
    if (property.name == "CompilerJobs")
    {
        if (descriptor.buildSettings.compilerJobs.has_value())
        {
            error = "project property 'CompilerJobs' is declared more than once";
            return false;
        }
        std::size_t jobs = 0;
        if (!parsePositiveDecimal(value, 1024U, jobs))
        {
            error = "CompilerJobs must be an integer from 1 through 1024";
            return false;
        }
        descriptor.buildSettings.compilerJobs = jobs;
        return true;
    }
    return std::nullopt;
}

std::optional<bool> parseGenericLimitProperty(const SimpleXmlElement& property, const std::string& value,
                                              ProjectDescriptor& descriptor, std::string& error)
{
    if (property.name == "GenericInstantiationDepth")
    {
        if (descriptor.buildSettings.genericInstantiationDepth.has_value())
        {
            error = "project property 'GenericInstantiationDepth' is declared more than once";
            return false;
        }
        std::size_t depth = 0;
        if (!parsePositiveDecimal(value, MaximumGenericInstantiationDepth, depth))
        {
            error = "GenericInstantiationDepth must be an integer from 1 through " +
                    std::to_string(MaximumGenericInstantiationDepth);
            return false;
        }
        descriptor.buildSettings.genericInstantiationDepth = depth;
        return true;
    }
    if (property.name == "GenericInstantiationLimit")
    {
        if (descriptor.buildSettings.genericInstantiationCount.has_value())
        {
            error = "project property 'GenericInstantiationLimit' is declared more than once";
            return false;
        }
        std::size_t count = 0;
        if (!parsePositiveDecimal(value, MaximumGenericInstantiationCount, count))
        {
            error = "GenericInstantiationLimit must be an integer from 1 through " +
                    std::to_string(MaximumGenericInstantiationCount);
            return false;
        }
        descriptor.buildSettings.genericInstantiationCount = count;
        return true;
    }
    return std::nullopt;
}

bool parsePropertyGroup(const SimpleXmlElement& group, ProjectDescriptor& descriptor, std::string& error)
{
    if (!group.attributes.empty() || !trim(group.text).empty())
    {
        error = "PropertyGroup does not accept attributes or text";
        return false;
    }
    for (const SimpleXmlElement& property : group.children)
    {
        if (!property.attributes.empty() || !property.children.empty())
        {
            error = "project property '" + property.name + "' must contain only text";
            return false;
        }
        const std::string value = trim(property.text);
        if (value.empty() && property.name != "Language")
        {
            error = "project property '" + property.name + "' cannot be empty";
            return false;
        }
        const std::optional<bool> identity = parseIdentityProperty(property, value, descriptor, error);
        if (identity.has_value())
        {
            if (!*identity)
            {
                return false;
            }
            continue;
        }
        const std::optional<bool> execution = parseExecutionProperty(property, value, descriptor, error);
        if (execution.has_value())
        {
            if (!*execution)
            {
                return false;
            }
            continue;
        }
        const std::optional<bool> path = parsePathProperty(property, value, descriptor, error);
        if (path.has_value())
        {
            if (!*path)
            {
                return false;
            }
            continue;
        }
        const std::optional<bool> generic = parseGenericLimitProperty(property, value, descriptor, error);
        if (generic.has_value())
        {
            if (!*generic)
            {
                return false;
            }
            continue;
        }
        error = "unsupported project property '" + property.name + "'";
        return false;
    }
    return true;
}

bool parseCompileItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!validateEmptyBody(item, error) || !hasOnlyAttributes(item, {"Include", "Exclude", "Remove"}, error))
    {
        return false;
    }
    const std::string* include = attribute(item, "Include");
    const std::string* exclude = attribute(item, "Exclude");
    const std::string* remove = attribute(item, "Remove");
    if ((include == nullptr) == (remove == nullptr))
    {
        error = "Compile requires exactly one of Include or Remove";
        return false;
    }
    if (remove != nullptr)
    {
        if (exclude != nullptr)
        {
            error = "Compile Remove cannot be combined with Exclude";
            return false;
        }
        return parsePatterns(*remove, descriptor.removes, error);
    }

    std::vector<GlobPattern> includes;
    if (!parsePatterns(*include, includes, error))
    {
        return false;
    }
    std::vector<GlobPattern> excludes;
    if (exclude != nullptr && !parsePatterns(*exclude, excludes, error))
    {
        return false;
    }
    for (GlobPattern& pattern : includes)
    {
        descriptor.includes.push_back(SourceIncludeRule{std::move(pattern), excludes});
    }
    return true;
}

bool parseProjectReferenceItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!validateEmptyBody(item, error) || !hasOnlyAttributes(item, {"Include"}, error))
    {
        return false;
    }
    const std::string* include = attribute(item, "Include");
    if (include == nullptr || trim(*include).empty())
    {
        error = "ProjectReference requires a non-empty Include attribute";
        return false;
    }
    if (include->find(';') != std::string::npos)
    {
        error = "ProjectReference Include accepts one project path per item";
        return false;
    }
    descriptor.projectReferences.push_back(trim(*include));
    return true;
}

bool parseLibraryReferenceItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!validateEmptyBody(item, error) || !hasOnlyAttributes(item, {"Include", "Metadata", "Runtime"}, error))
    {
        return false;
    }
    const std::string* include = attribute(item, "Include");
    const std::string* metadata = attribute(item, "Metadata");
    const std::string* runtime = attribute(item, "Runtime");
    if (include == nullptr || trim(*include).empty())
    {
        error = "LibraryReference requires a non-empty Include attribute";
        return false;
    }
    if (include->find(';') != std::string::npos)
    {
        error = "LibraryReference Include accepts one library path per item";
        return false;
    }
    LibraryReferenceDescriptor reference;
    reference.include = trim(*include);
    if (metadata != nullptr)
    {
        const std::string value = trim(*metadata);
        if (value.empty())
        {
            error = "LibraryReference Metadata cannot be empty";
            return false;
        }
        reference.metadata = value;
    }
    if (runtime != nullptr)
    {
        const std::string value = trim(*runtime);
        if (value.empty())
        {
            error = "LibraryReference Runtime cannot be empty";
            return false;
        }
        reference.runtime = value;
    }
    descriptor.libraryReferences.push_back(std::move(reference));
    return true;
}

// EN: T08-D04b. Replaces a Runtime declared with RuntimeTls="ImportDirectory" by NSC's adapted copy, written in
//     `.nsc/runtime-tls/<contents hash>/` next to the project file; the original is only read. The copy is
//     rewritten only when missing or different, through a temporary file and a rename.
// ES: T08-D04b. Sustituye un Runtime declarado con RuntimeTls="ImportDirectory" por la copia adaptada de NSC,
//     escrita en `.nsc/runtime-tls/<hash del contenido>/` junto al archivo de proyecto; el original solo se lee.
//     La copia solo se reescribe si falta o difiere, mediante un archivo temporal y un renombrado.
bool adaptRuntimeTlsImportDirectory(const std::filesystem::path& projectDirectory, std::filesystem::path& runtimePath,
                                    std::filesystem::path& originalRuntimePath, std::string& error)
{
    const auto display = displayPathUtf8(runtimePath);
    std::ifstream input(runtimePath, std::ios::binary);
    std::vector<std::uint8_t> original((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (!input.good() && !input.eof())
    {
        error = "cannot read CppLibraryReference Runtime '" + display + "'";
        return false;
    }
    std::vector<std::uint8_t> adapted;
    detail::RuntimeTlsAdaptation adaptation;
    std::string why;
    if (!detail::deriveRuntimeWithEmptyImportDirectory(original, adapted, adaptation, why))
    {
        error = "CppLibraryReference RuntimeTls=\"ImportDirectory\": runtime DLL '" + display + "' " + why;
        return false;
    }
    std::uint64_t hash = 14695981039346656037ull;
    for (const std::uint8_t value : original)
    {
        hash ^= value;
        hash *= 1099511628211ull;
    }
    std::string folder;
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        folder.push_back("0123456789abcdef"[(hash >> shift) & 0xFu]);
    }
    std::error_code ec;
    const auto directory = projectDirectory / ".nsc" / "runtime-tls" / folder;
    if ((std::filesystem::create_directories(directory, ec), ec))
    {
        error = "cannot create the directory of the adapted runtime DLL for '" + display + "'";
        return false;
    }
    const auto target = directory / runtimePath.filename();
    std::ifstream existing(target, std::ios::binary);
    const std::vector<std::uint8_t> current((std::istreambuf_iterator<char>(existing)),
                                            std::istreambuf_iterator<char>());
    existing.close();
    if (current != adapted)
    {
        auto staging = target;
        staging += ".nsc-tmp";
        {
            std::ofstream output(staging, std::ios::binary | std::ios::trunc);
            output.write(reinterpret_cast<const char*>(adapted.data()), static_cast<std::streamsize>(adapted.size()));
            if (!output)
            {
                error = "cannot write the adapted runtime DLL for '" + display + "'";
                return false;
            }
        }
        std::filesystem::rename(staging, target, ec);
        if (ec)
        {
            error = "cannot publish the adapted runtime DLL for '" + display + "': " + ec.message();
            return false;
        }
    }
    originalRuntimePath = runtimePath;
    runtimePath = target;
    return true;
}

bool parseCppLibraryReferenceItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!hasOnlyAttributes(item,
                           {"Header", "Language", "Standard", "Library", "Runtime", "VolatileMode", "Rtti",
                            "Exceptions", "RuntimeTls", "PublicTypes", "Implementation"},
                           error))
    {
        return false;
    }
    if (!trim(item.text).empty())
    {
        error = "CppLibraryReference does not accept text";
        return false;
    }
    const auto* header = attribute(item, "Header");
    const auto* language = attribute(item, "Language");
    const auto* standard = attribute(item, "Standard");
    if ((header && trim(*header).empty()) || !language || !standard || trim(*standard).empty())
    {
        error = "CppLibraryReference requires non-empty Header, Language and Standard attributes";
        return false;
    }
    CppLibraryReferenceDescriptor reference;
    if (header)
    {
        reference.headers.push_back(trim(*header));
    }
    reference.languageStandard = trim(*standard);
    if (const auto* mode = attribute(item, "VolatileMode"))
    {
        if (trim(*mode) == "Default")
        {
            reference.volatileMode = interop::CppVolatileMode::Default;
        }
        else if (trim(*mode) == "Microsoft")
        {
            reference.volatileMode = interop::CppVolatileMode::Microsoft;
        }
        else if (trim(*mode) == "ISO")
        {
            reference.volatileMode = interop::CppVolatileMode::Iso;
        }
        else
        {
            error = "CppLibraryReference VolatileMode must be Default, Microsoft or ISO";
            return false;
        }
    }
    if (const auto* rtti = attribute(item, "Rtti"))
    {
        if (trim(*rtti) == "false")
        {
            reference.rtti = false;
        }
        else if (trim(*rtti) != "true")
        {
            error = "CppLibraryReference Rtti must be true or false";
            return false;
        }
    }
    if (const auto* exceptions = attribute(item, "Exceptions"))
    {
        if (trim(*exceptions) == "false")
        {
            reference.exceptions = false;
        }
        else if (trim(*exceptions) != "true")
        {
            error = "CppLibraryReference Exceptions must be true or false";
            return false;
        }
    }
    if (trim(*language) == "C")
    {
        reference.language = interop::CppLanguageMode::C;
    }
    else if (trim(*language) == "C++")
    {
        reference.language = interop::CppLanguageMode::Cpp;
    }
    else
    {
        error = "CppLibraryReference Language must be C or C++";
        return false;
    }
    if (const auto* library = attribute(item, "Library"))
    {
        if (trim(*library).empty())
        {
            error = "CppLibraryReference Library cannot be empty";
            return false;
        }
        reference.library = trim(*library);
    }
    if (const auto* runtime = attribute(item, "Runtime"))
    {
        if (trim(*runtime).empty() || !reference.library)
        {
            error = "CppLibraryReference Runtime requires a non-empty Library and Runtime";
            return false;
        }
        reference.runtime = trim(*runtime);
    }
    if (const auto* runtimeTls = attribute(item, "RuntimeTls"))
    {
        if (trim(*runtimeTls) != "ImportDirectory")
        {
            error = "CppLibraryReference RuntimeTls must be ImportDirectory";
            return false;
        }
        if (!reference.runtime)
        {
            error = "CppLibraryReference RuntimeTls requires a Runtime";
            return false;
        }
        reference.runtimeTlsImportDirectory = true;
    }
    if (const auto* publicTypes = attribute(item, "PublicTypes"))
    {
        if (trim(*publicTypes) != "Header")
        {
            error = "CppLibraryReference PublicTypes must be Header";
            return false;
        }
        reference.publicTypes = true;
    }
    if (const auto* implementation = attribute(item, "Implementation"))
    {
        if (trim(*implementation).empty())
        {
            error = "CppLibraryReference Implementation requires a macro name";
            return false;
        }
        reference.implementationMacro = trim(*implementation);
        reference.macros.push_back({interop::CppMacroAction::Define, reference.implementationMacro});
    }
    for (const auto& child : item.children)
    {
        if (!validateEmptyBody(child, error))
        {
            return false;
        }
        if (child.name == "IncludeDirectory")
        {
            if (!hasOnlyAttributes(child, {"Path", "Kind"}, error))
            {
                return false;
            }
            const auto* path = attribute(child, "Path");
            const auto* kind = attribute(child, "Kind");
            if (!path || trim(*path).empty())
            {
                error = "IncludeDirectory requires Path";
                return false;
            }
            interop::CppIncludeKind includeKind = interop::CppIncludeKind::User;
            if (kind && trim(*kind) == "System")
            {
                includeKind = interop::CppIncludeKind::System;
            }
            else if (kind && trim(*kind) != "User")
            {
                error = "IncludeDirectory Kind must be User or System";
                return false;
            }
            reference.includePaths.push_back({pathFromUtf8(trim(*path)), includeKind});
        }
        // EN: H1. `<Header Path="..." />` children group several headers into one translation unit, in order.
        // ES: H1. Los hijos `<Header Path="..." />` agrupan varios encabezados en una sola unidad, en orden.
        else if (child.name == "Header")
        {
            if (!hasOnlyAttributes(child, {"Path"}, error))
            {
                return false;
            }
            const auto* path = attribute(child, "Path");
            if (!path || trim(*path).empty())
            {
                error = "Header requires Path";
                return false;
            }
            if (header)
            {
                error = "CppLibraryReference takes either a Header attribute or <Header> children, not both";
                return false;
            }
            reference.headers.push_back(trim(*path));
        }
        else if (child.name == "Library")
        {
            if (!hasOnlyAttributes(child, {"Path"}, error))
            {
                return false;
            }
            const auto* path = attribute(child, "Path");
            if (!path || trim(*path).empty())
            {
                error = "Library requires Path";
                return false;
            }
            reference.additionalLibraries.push_back(trim(*path));
        }
        else if (child.name == "Define" || child.name == "Undefine")
        {
            if (!hasOnlyAttributes(child, {"Value"}, error))
            {
                return false;
            }
            const auto* value = attribute(child, "Value");
            if (!value || trim(*value).empty())
            {
                error = child.name + " requires Value";
                return false;
            }
            reference.macros.push_back(
                {child.name == "Define" ? interop::CppMacroAction::Define : interop::CppMacroAction::Undefine,
                 trim(*value)});
        }
        // EN: R1 (D6). `<Contract Function="f" Parameter="0" Kind="Retained" Until="Static" />` or
        //     `<Contract Function="f" Result="Owned" Release="free_f" />`.
        // ES: R1 (D6). Un contrato de frontera de una funcion de la referencia.
        else if (child.name == "Contract")
        {
            if (!hasOnlyAttributes(child, {"Function", "Parameter", "Kind", "Until", "Optional", "Result", "Release"},
                                   error))
            {
                return false;
            }
            const auto* function = attribute(child, "Function");
            if (!function || trim(*function).empty())
            {
                error = "Contract requires Function";
                return false;
            }
            interop::CppContract contract;
            contract.function = trim(*function);
            const auto* parameter = attribute(child, "Parameter");
            const auto* result = attribute(child, "Result");
            if ((parameter != nullptr) == (result != nullptr))
            {
                error = "Contract requires exactly one of Parameter and Result";
                return false;
            }
            if (result)
            {
                const auto* release = attribute(child, "Release");
                if (trim(*result) != "Owned" || !release || trim(*release).empty() || attribute(child, "Kind") ||
                    attribute(child, "Until") || attribute(child, "Optional"))
                {
                    error = "a Result contract is Result=\"Owned\" with a Release function";
                    return false;
                }
                contract.kind = interop::CppContractKind::OwnedResult;
                contract.release = trim(*release);
            }
            else
            {
                const std::string text = trim(*parameter);
                std::size_t index = 0;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), index);
                if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                {
                    error = "Contract Parameter must be a parameter index";
                    return false;
                }
                contract.parameter = index;
                const auto* kind = attribute(child, "Kind");
                const std::string name = kind ? trim(*kind) : std::string{};
                if (name == "Borrowed")
                {
                    contract.kind = interop::CppContractKind::Borrowed;
                }
                else if (name == "Retained")
                {
                    contract.kind = interop::CppContractKind::Retained;
                }
                else if (name == "Transfer")
                {
                    contract.kind = interop::CppContractKind::Transfer;
                }
                else if (name == "Out")
                {
                    contract.kind = interop::CppContractKind::Out;
                }
                else if (name == "NonNull")
                {
                    contract.kind = interop::CppContractKind::NonNull;
                }
                else if (name == "Nullable")
                {
                    contract.kind = interop::CppContractKind::Nullable;
                }
                else
                {
                    error = "Contract Kind must be Borrowed, Retained, Transfer, Out, NonNull or Nullable";
                    return false;
                }
                const auto* until = attribute(child, "Until");
                if ((contract.kind == interop::CppContractKind::Retained) != (until != nullptr))
                {
                    error = "Contract Until is required for Kind=\"Retained\" and only for it";
                    return false;
                }
                if (until)
                {
                    contract.until = trim(*until);
                    if (contract.until != "Static" && contract.until != "Receiver" &&
                        !(contract.until.starts_with("Call:") && contract.until.size() > 5))
                    {
                        error = "Contract Until must be Static, Receiver or Call:<function>";
                        return false;
                    }
                }
                if (const auto* optional = attribute(child, "Optional"))
                {
                    if (contract.kind != interop::CppContractKind::Out ||
                        (trim(*optional) != "true" && trim(*optional) != "false"))
                    {
                        error = "Contract Optional is true or false, for Kind=\"Out\"";
                        return false;
                    }
                    contract.optional = trim(*optional) == "true";
                }
                if (attribute(child, "Release"))
                {
                    error = "Contract Release belongs to Result=\"Owned\"";
                    return false;
                }
            }
            reference.contracts.push_back(std::move(contract));
        }
        else
        {
            error = "unsupported CppLibraryReference child '" + child.name + "'";
            return false;
        }
    }
    if (reference.headers.empty())
    {
        error = "CppLibraryReference requires a Header attribute or at least one <Header Path=\"...\" /> child";
        return false;
    }
    // EN: H1. PublicTypes="Header" publishes the types of one header's directory; a group has several.
    // ES: H1. PublicTypes="Header" publica los tipos del directorio de un encabezado; un grupo tiene varios.
    if (reference.publicTypes && reference.headers.size() > 1)
    {
        error = "CppLibraryReference PublicTypes requires a single header";
        return false;
    }
    descriptor.cppLibraryReferences.push_back(std::move(reference));
    return true;
}

bool parseSdkReferenceItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!validateEmptyBody(item, error) || !hasOnlyAttributes(item, {"Include"}, error))
    {
        return false;
    }
    const std::string* include = attribute(item, "Include");
    if (include == nullptr || trim(*include).empty())
    {
        error = "SdkReference requires a non-empty Include attribute";
        return false;
    }
    if (include->find(';') != std::string::npos)
    {
        error = "SdkReference Include accepts one SDK manifest path per item";
        return false;
    }
    descriptor.sdkReferences.push_back(trim(*include));
    return true;
}

bool parseFriendItem(const SimpleXmlElement& item, ProjectDescriptor& descriptor, std::string& error)
{
    if (!validateEmptyBody(item, error) || !hasOnlyAttributes(item, {"Include"}, error))
    {
        return false;
    }
    const std::string* include = attribute(item, "Include");
    const std::string module = include == nullptr ? std::string{} : trim(*include);
    if (!isIdentifier(module))
    {
        error = "Friend requires one NativeSharp module identifier in Include";
        return false;
    }
    const auto duplicate = std::ranges::find_if(descriptor.friendModules,
                                                [&](const std::string& existing)
                                                {
                                                    return equalsFolded(existing, module);
                                                });
    if (duplicate != descriptor.friendModules.end())
    {
        error = "Friend module '" + module + "' is declared more than once";
        return false;
    }
    descriptor.friendModules.push_back(module);
    return true;
}

bool parseItemGroup(const SimpleXmlElement& group, ProjectDescriptor& descriptor, std::string& error)
{
    if (!group.attributes.empty() || !trim(group.text).empty())
    {
        error = "ItemGroup does not accept attributes or text";
        return false;
    }
    for (const SimpleXmlElement& item : group.children)
    {
        if (item.name == "Compile")
        {
            if (!parseCompileItem(item, descriptor, error))
            {
                return false;
            }
        }
        else if (item.name == "ProjectReference")
        {
            if (!parseProjectReferenceItem(item, descriptor, error))
            {
                return false;
            }
        }
        else if (item.name == "LibraryReference")
        {
            if (!parseLibraryReferenceItem(item, descriptor, error))
            {
                return false;
            }
        }
        else if (item.name == "CppLibraryReference")
        {
            if (!parseCppLibraryReferenceItem(item, descriptor, error))
            {
                return false;
            }
        }
        else if (item.name == "SdkReference")
        {
            if (!parseSdkReferenceItem(item, descriptor, error))
            {
                return false;
            }
        }
        else if (item.name == "Friend")
        {
            if (!parseFriendItem(item, descriptor, error))
            {
                return false;
            }
        }
        else
        {
            error = "unsupported project item '" + item.name + "'";
            return false;
        }
    }
    return true;
}

bool parseDescriptor(const SimpleXmlElement& root, ProjectDescriptor& descriptor, std::string& error)
{
    if (root.name != "Project")
    {
        error = "project root element must be 'Project'";
        return false;
    }
    if (!root.attributes.empty() || !trim(root.text).empty())
    {
        error = "Project does not accept attributes or text";
        return false;
    }
    for (const SimpleXmlElement& child : root.children)
    {
        if (child.name == "PropertyGroup")
        {
            if (!parsePropertyGroup(child, descriptor, error))
            {
                return false;
            }
        }
        else if (child.name == "ItemGroup")
        {
            if (!parseItemGroup(child, descriptor, error))
            {
                return false;
            }
        }
        else
        {
            error = "unsupported Project child element '" + child.name + "'";
            return false;
        }
    }
    return true;
}

bool isReservedDirectory(const std::filesystem::path& path)
{
    const auto encoded = path.filename().generic_u8string();
    const std::string name(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    return equalsFolded(name, "bin") || equalsFolded(name, "obj") || equalsFolded(name, ".git") ||
           equalsFolded(name, ".nsc");
}

bool matchesAny(const std::vector<GlobPattern>& patterns, const std::filesystem::path& path)
{
    return std::any_of(patterns.begin(), patterns.end(),
                       [&path](const GlobPattern& pattern)
                       {
                           return pattern.matches(path);
                       });
}

bool loadDescriptorFile(const std::filesystem::path& projectFile, std::filesystem::path& canonicalProject,
                        ProjectDescriptor& descriptor, ProjectLoaderCache& cache, std::string& error)
{
    error.clear();
    std::error_code filesystemError;
    canonicalProject = std::filesystem::weakly_canonical(projectFile, filesystemError);
    // EN: Freeze C-05: the implicit project of a lone `.ns` has no file; its text was
    //     registered by the driver. Its descriptor is parsed each time (it is tiny).
    // ES: Congelamiento C-05: el proyecto implicito de un `.ns` suelto no tiene archivo; el
    //     driver registro su texto. Su descriptor se analiza cada vez (es diminuto).
    if (!filesystemError)
    {
        const std::optional<std::string> implicitText = ImplicitProjectRegistry::find(canonicalProject);
        if (implicitText.has_value())
        {
            SimpleXmlElement implicitRoot;
            SimpleXmlParser implicitParser;
            if (implicitParser.parse(*implicitText, implicitRoot, error) &&
                parseDescriptor(implicitRoot, descriptor, error))
            {
                descriptor.implicitProject = true;
                return true;
            }
            error = canonicalProject.string() + ": " + error;
            return false;
        }
    }
    if (filesystemError || !std::filesystem::is_regular_file(canonicalProject))
    {
        error = "project file does not exist or is not a regular file: '" + projectFile.string() + "'";
        return false;
    }
    if (canonicalProject.extension() != ".nsproj")
    {
        error = "NativeSharp project file must use the canonical .nsproj extension";
        return false;
    }

    const std::string descriptorKey = pathKey(canonicalProject);
    {
        const std::lock_guard<std::mutex> lock(cache.mutex);
        const auto found = cache.descriptors.find(descriptorKey);
        if (found != cache.descriptors.end())
        {
            descriptor = found->second;
            ++cache.statistics.descriptorCacheHits;
            return true;
        }
    }

    std::ifstream stream(canonicalProject, std::ios::binary);
    if (!stream)
    {
        error = "cannot open project file '" + canonicalProject.string() + "'";
        return false;
    }
    constexpr std::uintmax_t kMaximumProjectBytes = 4U * 1024U * 1024U;
    const std::uintmax_t projectBytes = std::filesystem::file_size(canonicalProject, filesystemError);
    if (filesystemError || projectBytes > kMaximumProjectBytes)
    {
        error = filesystemError ? "cannot determine project file size for '" + canonicalProject.string() + "'"
                                : "project file exceeds the 4 MiB safety limit";
        return false;
    }
    std::string source(static_cast<std::size_t>(projectBytes), '\0');
    stream.read(source.data(), static_cast<std::streamsize>(source.size()));
    if ((!stream && !source.empty()) || stream.gcount() != static_cast<std::streamsize>(source.size()) ||
        stream.peek() != std::char_traits<char>::eof())
    {
        error = "cannot read project file '" + canonicalProject.string() + "'";
        return false;
    }

    SimpleXmlElement root;
    SimpleXmlParser parser;
    if (!parser.parse(source, root, error) || !parseDescriptor(root, descriptor, error))
    {
        error = canonicalProject.string() + ": " + error;
        return false;
    }
    {
        const std::lock_guard<std::mutex> lock(cache.mutex);
        const auto [found, inserted] = cache.descriptors.emplace(descriptorKey, descriptor);
        if (inserted && cache.trackSources && descriptor.libraryReferences.empty() &&
            descriptor.cppLibraryReferences.empty() && descriptor.sdkReferences.empty())
        {
            cache.descriptorBytes.emplace(descriptorKey, std::move(source));
        }
        ++cache.statistics.descriptorFileReads;
        if (!inserted)
        {
            descriptor = found->second;
            ++cache.statistics.descriptorCacheHits;
        }
    }
    return true;
}

std::filesystem::path resolveProjectPath(const std::filesystem::path& projectDirectory,
                                         const std::filesystem::path& value)
{
    return (value.is_absolute() ? value : projectDirectory / value).lexically_normal();
}

ProjectLoadOptions effectiveLoadOptions(const ProjectLoadOptions& options)
{
    ProjectLoadOptions effectiveOptions = options;
    if (effectiveOptions.libraryReferenceRoot.has_value() || effectiveOptions.libraryReferenceFallbackRoot.has_value())
    {
        return effectiveOptions;
    }
#if defined(_WIN32)
    char* environmentRoot = nullptr;
    std::size_t environmentRootLength = 0;
    if (_dupenv_s(&environmentRoot, &environmentRootLength, "NS_LIB_ROOT") == 0 && environmentRoot != nullptr &&
        *environmentRoot != '\0')
    {
        const std::filesystem::path root{environmentRoot};
        if (root.is_absolute())
        {
            effectiveOptions.libraryReferenceFallbackRoot = root.lexically_normal();
        }
    }
    std::free(environmentRoot);
#else
    const char* environmentRoot = std::getenv("NS_LIB_ROOT");
    if (environmentRoot != nullptr && *environmentRoot != '\0')
    {
        const std::filesystem::path root{environmentRoot};
        if (root.is_absolute())
        {
            effectiveOptions.libraryReferenceFallbackRoot = root.lexically_normal();
        }
    }
#endif
    return effectiveOptions;
}

bool prepareProjectDescriptor(const std::filesystem::path& canonicalProject, ProjectDescriptor& descriptor,
                              std::string& moduleName, std::string& error)
{
    moduleName = descriptor.name ? *descriptor.name : displayPathUtf8(canonicalProject.stem());
    if (!isIdentifier(moduleName))
    {
        error = "project Name '" + moduleName + "' is not a valid NativeSharp identifier";
        return false;
    }
    if (descriptor.includes.empty())
    {
        descriptor.includes.push_back(SourceIncludeRule{GlobPattern("**/*.ns"), {}});
    }
    return true;
}

struct SourceCandidate
{
    std::filesystem::path path;
    std::optional<std::filesystem::path> externalRoot;
};

bool collectSourceCandidates(const std::filesystem::path& projectDirectory, const ProjectDescriptor& descriptor,
                             std::vector<SourceCandidate>& candidates, std::string& error)
{
    std::vector<std::string> candidateKeys;
    std::error_code filesystemError;
    if (descriptor.implicitProject)
    {
        for (const SourceIncludeRule& rule : descriptor.includes)
        {
            const auto& pattern = rule.include.pattern();
            const std::filesystem::path relative =
                std::filesystem::path(std::u8string(pattern.begin(), pattern.end())).lexically_normal();
            const std::filesystem::path source = projectDirectory / relative;
            if (source.extension() != ".ns" || !std::filesystem::is_regular_file(source, filesystemError))
            {
                error = "implicit project source does not exist: '" + source.string() + "'";
                return false;
            }
            const std::string key = pathKey(relative);
            if (std::find(candidateKeys.begin(), candidateKeys.end(), key) != candidateKeys.end())
            {
                continue;
            }
            candidates.push_back(SourceCandidate{source, std::nullopt});
            candidateKeys.push_back(key);
        }
        return true;
    }
    std::filesystem::recursive_directory_iterator iterator(
        projectDirectory, std::filesystem::directory_options::skip_permission_denied, filesystemError);
    const std::filesystem::recursive_directory_iterator end;
    while (!filesystemError && iterator != end)
    {
        const std::filesystem::directory_entry entry = *iterator;
        if (entry.is_directory(filesystemError) && isReservedDirectory(entry.path()))
        {
            iterator.disable_recursion_pending();
        }
        else if (!filesystemError && entry.is_regular_file(filesystemError) && entry.path().extension() == ".ns")
        {
            const std::filesystem::path relative =
                std::filesystem::relative(entry.path(), projectDirectory, filesystemError).lexically_normal();
            if (!filesystemError)
            {
                bool included = false;
                for (const SourceIncludeRule& rule : descriptor.includes)
                {
                    if (rule.include.matches(relative) && !matchesAny(rule.excludes, relative))
                    {
                        included = true;
                        break;
                    }
                }
                if (included && !matchesAny(descriptor.removes, relative))
                {
                    const std::string key = pathKey(relative);
                    if (std::find(candidateKeys.begin(), candidateKeys.end(), key) == candidateKeys.end())
                    {
                        candidates.push_back(SourceCandidate{entry.path(), std::nullopt});
                        candidateKeys.push_back(key);
                    }
                }
            }
        }
        iterator.increment(filesystemError);
    }
    if (filesystemError)
    {
        error = "cannot enumerate project sources: " + filesystemError.message();
        return false;
    }

    for (const SourceIncludeRule& rule : descriptor.includes)
    {
        const std::filesystem::path pattern(rule.include.pattern());
        if (pattern.begin() == pattern.end() || *pattern.begin() != "..")
        {
            continue;
        }

        std::filesystem::path ancestor = projectDirectory;
        for (const auto& segment : pattern)
        {
            if (segment != "..")
            {
                break;
            }
            const std::filesystem::path parent = ancestor.parent_path();
            if (parent.empty() || parent == ancestor)
            {
                error = "external source pattern traverses above the filesystem root: '" + rule.include.pattern() + "'";
                return false;
            }
            ancestor = parent;
        }

        std::filesystem::path prefix;
        bool wildcard = false;
        bool recursive = false;
        std::size_t remainingSegments = 0;
        for (const auto& segment : pattern)
        {
            const std::string component = segment.string();
            if (component.find_first_of("*?") != std::string::npos)
            {
                wildcard = true;
            }
            if (wildcard)
            {
                ++remainingSegments;
                recursive = recursive || component == "**";
            }
            else
            {
                prefix /= segment;
            }
        }
        if (!wildcard)
        {
            prefix = prefix.parent_path();
            remainingSegments = 1;
        }
        bool reservedPrefix = false;
        for (const auto& segment : prefix)
        {
            if (segment != ".." && isReservedDirectory(segment))
            {
                reservedPrefix = true;
                break;
            }
        }
        if (reservedPrefix)
        {
            continue;
        }
        const std::filesystem::path root = (projectDirectory / prefix).lexically_normal();
        if (!std::filesystem::exists(root, filesystemError))
        {
            if (!filesystemError)
            {
                continue;
            }
            error = "cannot inspect external source root: " + filesystemError.message();
            return false;
        }
        if (!std::filesystem::is_directory(root, filesystemError) || filesystemError)
        {
            error = "external source root is not a directory: '" + root.string() + "'";
            return false;
        }
        const std::filesystem::path canonicalRoot = std::filesystem::canonical(root, filesystemError);
        if (filesystemError)
        {
            error = "cannot resolve external source root: " + filesystemError.message();
            return false;
        }
        std::filesystem::recursive_directory_iterator external(
            root, std::filesystem::directory_options::skip_permission_denied, filesystemError);
        while (!filesystemError && external != end)
        {
            const std::filesystem::directory_entry entry = *external;
            if (entry.is_directory(filesystemError))
            {
                if (isReservedDirectory(entry.path()) ||
                    (!recursive && static_cast<std::size_t>(external.depth()) + 1 >= remainingSegments))
                {
                    external.disable_recursion_pending();
                }
            }
            else if (!filesystemError && entry.is_regular_file(filesystemError) && entry.path().extension() == ".ns")
            {
                const std::filesystem::path relative = entry.path().lexically_relative(projectDirectory);
                if (rule.include.matches(relative) && !matchesAny(rule.excludes, relative) &&
                    !matchesAny(descriptor.removes, relative))
                {
                    candidates.push_back(SourceCandidate{entry.path(), canonicalRoot});
                }
            }
            external.increment(filesystemError);
        }
        if (filesystemError)
        {
            error = "cannot enumerate external project sources: " + filesystemError.message();
            return false;
        }
    }
    return true;
}

bool populateSourceSet(const std::vector<SourceCandidate>& candidates, bool hasProjectReferences,
                       ProjectSourceSet& sourceSet, std::string& error)
{
    std::vector<std::string> canonicalKeys;
    for (const SourceCandidate& candidate : candidates)
    {
        if (!candidate.externalRoot.has_value())
        {
            if (!sourceSet.add(candidate.path, error))
            {
                return false;
            }
            canonicalKeys.push_back(pathKey(sourceSet.sources().back().absolutePath));
            continue;
        }
        std::error_code filesystemError;
        const std::filesystem::path source = std::filesystem::canonical(candidate.path, filesystemError);
        if (filesystemError || !std::filesystem::is_regular_file(source) || source.extension() != ".ns")
        {
            error = "project source does not exist or is not a regular .ns file: '" + candidate.path.string() + "'";
            return false;
        }
        const std::filesystem::path withinRoot = source.lexically_relative(*candidate.externalRoot);
        if (withinRoot.empty() || *withinRoot.begin() == "..")
        {
            error = "external project source escapes its search root: '" + candidate.path.string() + "'";
            return false;
        }
        const std::string key = pathKey(source);
        if (std::find(canonicalKeys.begin(), canonicalKeys.end(), key) != canonicalKeys.end())
        {
            continue;
        }
        canonicalKeys.push_back(key);
        const std::filesystem::path relative = source.lexically_relative(sourceSet.projectDirectory());
        if (relative.empty())
        {
            error = "external project source cannot be expressed relative to the project: '" + source.string() + "'";
            return false;
        }
        if (!sourceSet.addCanonical(source, relative, error))
        {
            return false;
        }
    }
    return sourceSet.finalize(error, hasProjectReferences);
}

std::optional<std::vector<std::filesystem::path>> loadProjectReferences(const std::filesystem::path& projectDirectory,
                                                                        const ProjectDescriptor& descriptor,
                                                                        std::string& error)
{
    std::vector<std::filesystem::path> projectReferences;
    std::vector<std::string> referenceKeys;
    std::error_code filesystemError;
    for (const std::string& referenceText : descriptor.projectReferences)
    {
        const std::filesystem::path unresolved = projectDirectory / pathFromUtf8(referenceText);
        const std::filesystem::path reference = std::filesystem::weakly_canonical(unresolved, filesystemError);
        if (filesystemError || !std::filesystem::is_regular_file(reference))
        {
            error = "referenced project does not exist: '" + displayPathUtf8(unresolved) + "'";
            return std::nullopt;
        }
        if (reference.extension() != ".nsproj")
        {
            error = "ProjectReference must refer to a .nsproj file: '" + displayPathUtf8(reference) + "'";
            return std::nullopt;
        }
        const std::string key = pathKey(reference);
        if (std::find(referenceKeys.begin(), referenceKeys.end(), key) != referenceKeys.end())
        {
            error = "duplicate ProjectReference: '" + displayPathUtf8(reference) + "'";
            return std::nullopt;
        }
        referenceKeys.push_back(key);
        projectReferences.push_back(reference);
    }
    std::sort(projectReferences.begin(), projectReferences.end(),
              [](const std::filesystem::path& left, const std::filesystem::path& right)
              {
                  return pathKey(left) < pathKey(right);
              });
    return projectReferences;
}

std::optional<std::filesystem::path> standardPackageArtifactImpl(const std::filesystem::path& artifact,
                                                                 const ProjectLoadOptions& options, std::string& error)
{
    if (!options.standardPackageRoot.has_value() || artifact.has_parent_path() ||
        (artifact.extension() != ".lib" && artifact.extension() != ".nsmeta"))
    {
        return std::nullopt;
    }
    const std::string stem = artifact.stem().string();
    std::string_view package;
    if (stem == "NativeSharpCore")
    {
        package = "NativeSharp.Core";
    }
    else if (stem == "NativeSharpCoreCollectionsGeneric")
    {
        package = "NativeSharp.Core.Collections.Generic";
    }
    else if (stem == "NativeSharpCoreThreading")
    {
        package = "NativeSharp.Core.Threading";
    }
    else if (stem == "NativeSharpCoreIO")
    {
        package = "NativeSharp.Core.IO";
    }
    else if (stem == "NativeSharpCoreDiagnostics")
    {
        package = "NativeSharp.Core.Diagnostics";
    }
    else
    {
        return std::nullopt;
    }
    const std::filesystem::path root = *options.standardPackageRoot / package;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec))
    {
        return std::nullopt;
    }
    const auto directoryFor = [&](const std::filesystem::path& base)
    {
        return base / "windows-x64" / options.standardPackageOptimization;
    };
    const auto complete = [&](const std::filesystem::path& directory)
    {
        std::error_code fileError;
        return std::filesystem::is_regular_file(directory / (stem + ".lib"), fileError) &&
               std::filesystem::is_regular_file(directory / (stem + ".nsmeta"), fileError);
    };
    const auto current = directoryFor(root);
    if (complete(current))
    {
        return current / artifact;
    }
    // Only search legacy installations when the requested pair is unavailable.
    std::optional<std::filesystem::path> result;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto directory = directoryFor(it->path());
        if (!complete(directory))
        {
            continue;
        }
        if (result.has_value())
        {
            error = "multiple installed packages provide '" + artifact.string() + "'";
            return std::nullopt;
        }
        result = directory / artifact;
    }
    if (ec)
    {
        error = "cannot enumerate standard packages: " + ec.message();
    }
    return result;
}

std::filesystem::path resolveLibraryReferencePath(const std::filesystem::path& projectDirectory,
                                                  const ProjectDescriptor& descriptor,
                                                  const ProjectLoadOptions& options, std::string_view text,
                                                  std::string& error)
{
    const std::filesystem::path path{std::u8string(text.begin(), text.end())};
    const std::optional<std::filesystem::path>& explicitRoot = options.libraryReferenceRoot.has_value()
                                                                   ? options.libraryReferenceRoot
                                                                   : descriptor.buildSettings.libraryReferenceRoot;
    if (path.is_absolute())
    {
        return projectDirectory / path;
    }
    if (explicitRoot.has_value())
    {
        return resolveProjectPath(projectDirectory, *explicitRoot) / path;
    }
    const std::filesystem::path local = projectDirectory / path;
    std::error_code existenceError;
    if (std::filesystem::is_regular_file(local, existenceError))
    {
        return local;
    }
    if (options.libraryReferenceFallbackRoot.has_value())
    {
        return *options.libraryReferenceFallbackRoot / path;
    }
    const auto standard = standardPackageArtifact(path, options, error);
    return standard.value_or(local);
}

bool loadLibraryArtifact(const std::filesystem::path& unresolvedLibrary, std::filesystem::path& library,
                         std::string& error)
{
    std::error_code filesystemError;
    library = std::filesystem::weakly_canonical(unresolvedLibrary, filesystemError);
    if (filesystemError || !std::filesystem::is_regular_file(library))
    {
        error = "referenced library does not exist: '" + displayPathUtf8(unresolvedLibrary) + "'";
        return false;
    }
    if (equalsFolded(library.extension().string(), ".lib"))
    {
        return true;
    }
    error = "LibraryReference Include must refer to a .lib file: '" + displayPathUtf8(library) + "'";
    return false;
}

bool loadMetadataArtifact(const LibraryReferenceDescriptor& reference, const std::filesystem::path& unresolvedLibrary,
                          const std::filesystem::path& projectDirectory, const ProjectDescriptor& descriptor,
                          const ProjectLoadOptions& options, std::filesystem::path& metadata, std::string& error)
{
    std::filesystem::path unresolvedMetadata;
    if (reference.metadata.has_value())
    {
        unresolvedMetadata =
            resolveLibraryReferencePath(projectDirectory, descriptor, options, *reference.metadata, error);
    }
    else
    {
        unresolvedMetadata = unresolvedLibrary;
        unresolvedMetadata.replace_extension(".nsmeta");
    }
    if (!error.empty())
    {
        return false;
    }
    std::error_code filesystemError;
    metadata = std::filesystem::weakly_canonical(unresolvedMetadata, filesystemError);
    if (filesystemError || !std::filesystem::is_regular_file(metadata))
    {
        error = "LibraryReference metadata does not exist: '" + displayPathUtf8(unresolvedMetadata) + "'";
        return false;
    }
    if (equalsFolded(metadata.extension().string(), ".nsmeta"))
    {
        return true;
    }
    error = "LibraryReference Metadata must refer to a .nsmeta file: '" + displayPathUtf8(metadata) + "'";
    return false;
}

bool loadRuntimeArtifact(const LibraryReferenceDescriptor& reference, const std::filesystem::path& projectDirectory,
                         const ProjectDescriptor& descriptor, const ProjectLoadOptions& options,
                         std::filesystem::path& runtime, std::string& error)
{
    if (!reference.runtime.has_value())
    {
        return true;
    }
    const std::filesystem::path unresolvedRuntime =
        resolveLibraryReferencePath(projectDirectory, descriptor, options, *reference.runtime, error);
    if (!error.empty())
    {
        return false;
    }
    std::error_code filesystemError;
    runtime = std::filesystem::weakly_canonical(unresolvedRuntime, filesystemError);
    if (filesystemError || !std::filesystem::is_regular_file(runtime))
    {
        error = "LibraryReference runtime DLL does not exist: '" + displayPathUtf8(unresolvedRuntime) + "'";
        return false;
    }
    if (equalsFolded(runtime.extension().string(), ".dll"))
    {
        return true;
    }
    error = "LibraryReference Runtime must refer to a .dll file: '" + displayPathUtf8(runtime) + "'";
    return false;
}

std::optional<std::vector<LibraryReference>> loadLibraryReferences(const std::filesystem::path& projectDirectory,
                                                                   const ProjectDescriptor& descriptor,
                                                                   const ProjectLoadOptions& options,
                                                                   std::string& error)
{
    std::vector<LibraryReference> libraryReferences;
    std::vector<std::string> libraryReferenceKeys;
    for (const LibraryReferenceDescriptor& reference : descriptor.libraryReferences)
    {
        const std::filesystem::path unresolvedLibrary =
            resolveLibraryReferencePath(projectDirectory, descriptor, options, reference.include, error);
        if (!error.empty())
        {
            return std::nullopt;
        }
        std::filesystem::path library;
        if (!loadLibraryArtifact(unresolvedLibrary, library, error))
        {
            return std::nullopt;
        }
        std::filesystem::path metadata;
        if (!loadMetadataArtifact(reference, unresolvedLibrary, projectDirectory, descriptor, options, metadata, error))
        {
            return std::nullopt;
        }
        std::filesystem::path runtime;
        if (!loadRuntimeArtifact(reference, projectDirectory, descriptor, options, runtime, error))
        {
            return std::nullopt;
        }
        const std::filesystem::path productSidecar = availablePrecompiledProductSidecarPath(metadata);
        const std::string key = pathKey(library);
        if (std::find(libraryReferenceKeys.begin(), libraryReferenceKeys.end(), key) != libraryReferenceKeys.end())
        {
            error = "duplicate LibraryReference: '" + displayPathUtf8(library) + "'";
            return std::nullopt;
        }
        libraryReferenceKeys.push_back(key);
        libraryReferences.push_back(LibraryReference{library, metadata, runtime, productSidecar});
    }
    std::sort(libraryReferences.begin(), libraryReferences.end(),
              [](const LibraryReference& left, const LibraryReference& right)
              {
                  return pathKey(left.libraryPath) < pathKey(right.libraryPath);
              });
    return libraryReferences;
}

std::optional<std::vector<CppLibraryReference>> loadCppLibraryReferences(const std::filesystem::path& projectDirectory,
                                                                         const ProjectDescriptor& descriptor,
                                                                         const ProjectLoadOptions& options,
                                                                         std::string& error)
{
    std::vector<CppLibraryReference> result;
    for (const auto& input : descriptor.cppLibraryReferences)
    {
        CppLibraryReference reference;
        std::error_code ec;
        // H1: every header of the reference, in declaration order. / Cada encabezado, en el orden declarado.
        for (const auto& header : input.headers)
        {
            ec.clear();
            auto path = std::filesystem::weakly_canonical(projectDirectory / pathFromUtf8(header), ec);
            if (ec || !std::filesystem::is_regular_file(path, ec) || ec)
            {
                error = "CppLibraryReference header does not exist: '" + header + "'";
                return std::nullopt;
            }
            for (const auto& previous : reference.headerPaths)
            {
                std::error_code same;
                if (std::filesystem::equivalent(previous, path, same) && !same)
                {
                    error = "CppLibraryReference lists header '" + header + "' more than once";
                    return std::nullopt;
                }
            }
            reference.headerPaths.push_back(std::move(path));
        }
        reference.headerPath = reference.headerPaths.front();
        if (input.library)
        {
            const auto library =
                resolveLibraryReferencePath(projectDirectory, descriptor, options, *input.library, error);
            if (!error.empty())
            {
                return std::nullopt;
            }
            if (!loadLibraryArtifact(library, reference.libraryPath, error))
            {
                return std::nullopt;
            }
        }
        for (const auto& additional : input.additionalLibraries)
        {
            const auto library = resolveLibraryReferencePath(projectDirectory, descriptor, options, additional, error);
            if (!error.empty())
            {
                return std::nullopt;
            }
            std::filesystem::path loaded;
            if (!loadLibraryArtifact(library, loaded, error))
            {
                return std::nullopt;
            }
            reference.additionalLibraryPaths.push_back(std::move(loaded));
        }
        if (input.runtime)
        {
            const auto runtime =
                resolveLibraryReferencePath(projectDirectory, descriptor, options, *input.runtime, error);
            if (!error.empty())
            {
                return std::nullopt;
            }
            ec.clear();
            reference.runtimePath = std::filesystem::weakly_canonical(runtime, ec);
            if (ec || !std::filesystem::is_regular_file(reference.runtimePath, ec) || ec ||
                !equalsFolded(reference.runtimePath.extension().string(), ".dll"))
            {
                error = "CppLibraryReference Runtime must refer to an existing .dll file: '" + *input.runtime + "'";
                return std::nullopt;
            }
        }
        if (input.runtimeTlsImportDirectory && !adaptRuntimeTlsImportDirectory(projectDirectory, reference.runtimePath,
                                                                               reference.originalRuntimePath, error))
        {
            return std::nullopt;
        }
        // EN: T08-D25. Only a library publishes NSMeta, and the public C type catalog only carries C declarations.
        // ES: T08-D25. Solo una biblioteca publica NSMeta, y el catalogo publico de tipos C solo lleva declaraciones C.
        if (input.publicTypes &&
            descriptor.outputKind.value_or(ProjectOutputKind::Executable) == ProjectOutputKind::Executable)
        {
            error = "CppLibraryReference PublicTypes requires a Library or SharedLibrary project";
            return std::nullopt;
        }
        if (input.publicTypes && input.language != interop::CppLanguageMode::C)
        {
            error = "CppLibraryReference PublicTypes requires Language=\"C\"";
            return std::nullopt;
        }
        reference.publicTypes = input.publicTypes;
        reference.language = input.language;
        reference.languageStandard = input.languageStandard;
        reference.volatileMode = input.volatileMode;
        reference.rtti = input.rtti;
        reference.exceptions = input.exceptions;
        reference.macros = input.macros;
        reference.implementationMacro = input.implementationMacro;
        reference.contracts = input.contracts; // R1
        if (!reference.implementationMacro.empty() && input.language != interop::CppLanguageMode::C)
        {
            error = "CppLibraryReference Implementation requires Language=\"C\"";
            return std::nullopt;
        }
        for (const auto& include : input.includePaths)
        {
            ec.clear();
            const auto path = std::filesystem::weakly_canonical(projectDirectory / include.path, ec);
            if (ec || !std::filesystem::is_directory(path, ec) || ec)
            {
                error = "CppLibraryReference include directory does not exist: '" + displayPathUtf8(include.path) + "'";
                return std::nullopt;
            }
            reference.includePaths.push_back({path, include.kind});
        }
        // EN: Items 18.14 and 18.15 (D12). The installed Windows SDK the project names: its ucrt, um and shared
        //     include directories follow the reference's own, as system directories. A missing SDK, or one without
        //     the UCRT headers, is a clear error instead of a later "file not found" from Clang.
        // ES: Items 18.14 y 18.15 (D12). El Windows SDK instalado que nombra el proyecto: sus directorios ucrt, um y
        //     shared siguen a los de la referencia, como de sistema. Un SDK ausente, o sin los encabezados del UCRT,
        //     es un error claro en lugar de un "file not found" posterior de Clang.
        if (descriptor.windowsSdkIncludeRoot)
        {
            ec.clear();
            const auto root = std::filesystem::weakly_canonical(
                projectDirectory / pathFromUtf8(*descriptor.windowsSdkIncludeRoot), ec);
            if (ec || !std::filesystem::is_regular_file(root / "ucrt" / "stdio.h", ec) || ec ||
                !std::filesystem::is_directory(root / "um", ec) || !std::filesystem::is_directory(root / "shared", ec))
            {
                error = "WindowsSdkIncludeRoot must be the Include\\<version> directory of an installed Windows SDK "
                        "with ucrt, um and shared headers: '" +
                        *descriptor.windowsSdkIncludeRoot + "'";
                return std::nullopt;
            }
            for (const char* part : {"ucrt", "um", "shared"})
            {
                reference.includePaths.push_back({root / part, interop::CppIncludeKind::System});
            }
        }
        if (descriptor.vcToolsIncludeRoot)
        {
            ec.clear();
            const auto root =
                std::filesystem::weakly_canonical(projectDirectory / pathFromUtf8(*descriptor.vcToolsIncludeRoot), ec);
            if (ec || !std::filesystem::is_regular_file(root / "vcruntime.h", ec) || ec)
            {
                error = "VcToolsIncludeRoot must be the include directory of Visual C++ with vcruntime.h: '" +
                        *descriptor.vcToolsIncludeRoot + "'";
                return std::nullopt;
            }
            reference.includePaths.push_back({root, interop::CppIncludeKind::System});
        }
        result.push_back(std::move(reference));
    }
    return result;
}

std::optional<std::vector<SdkManifest>> loadSdkReferences(const std::filesystem::path& projectDirectory,
                                                          const ProjectDescriptor& descriptor, std::string& error)
{
    std::vector<SdkManifest> sdkReferences;
    std::vector<std::string> sdkReferenceKeys;
    SdkManifestLoader sdkLoader;
    for (const std::string& reference : descriptor.sdkReferences)
    {
        const std::filesystem::path unresolved = projectDirectory / reference;
        std::string sdkError;
        std::optional<SdkManifest> manifest = sdkLoader.load(unresolved, sdkError);
        if (!manifest.has_value())
        {
            error = sdkError;
            return std::nullopt;
        }
        for (const SdkLibraryDependency& dependency : manifest->libraries)
        {
            const std::filesystem::path libraryPath = manifest->manifestPath.parent_path() / dependency.relativePath;
            std::error_code dependencyError;
            if (!std::filesystem::is_regular_file(libraryPath, dependencyError))
            {
                error = "NSC-SDK-004: SDK '" + manifest->name + "' required library '" + dependency.name +
                        "' is missing: '" + libraryPath.string() + "'";
                return std::nullopt;
            }
        }
        const std::string key = pathKey(manifest->manifestPath);
        if (std::find(sdkReferenceKeys.begin(), sdkReferenceKeys.end(), key) != sdkReferenceKeys.end())
        {
            error = "duplicate SdkReference: '" + manifest->manifestPath.string() + "'";
            return std::nullopt;
        }
        sdkReferenceKeys.push_back(key);
        sdkReferences.push_back(std::move(*manifest));
    }
    std::sort(sdkReferences.begin(), sdkReferences.end(),
              [](const SdkManifest& left, const SdkManifest& right)
              {
                  return pathKey(left.manifestPath) < pathKey(right.manifestPath);
              });
    return sdkReferences;
}
} // namespace

std::optional<std::filesystem::path> standardPackageArtifact(const std::filesystem::path& artifact,
                                                             const ProjectLoadOptions& options, std::string& error)
{
    return standardPackageArtifactImpl(artifact, options, error);
}

ProjectLoader::ProjectLoader() : cache_(std::make_shared<ProjectLoaderCache>())
{
}

void ProjectLoader::trackSourceDescriptors()
{
    const std::lock_guard lock(cache_->mutex);
    cache_->trackSources = true;
}

bool ProjectLoader::sourceProjectUnchanged(const Project& project) const
{
    const auto& file = project.projectFile();
    if (ImplicitProjectRegistry::find(file))
    {
        return false;
    }
    std::error_code ec;
    if (std::filesystem::canonical(file, ec) != file || ec)
    {
        return false;
    }
    const auto key = pathKey(file);
    std::string expected;
    {
        const std::lock_guard lock(cache_->mutex);
        const auto it = cache_->descriptorBytes.find(key);
        if (it == cache_->descriptorBytes.end())
        {
            return false;
        }
        expected = it->second;
    }
    std::ifstream input(file, std::ios::binary);
    std::string bytes(expected.size(), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
        input.peek() != std::char_traits<char>::eof() || input.bad() || bytes != expected)
    {
        return false;
    }

    // Re-evaluate globs and canonical paths using the cached parsed descriptor.
    // A changed glob, a retargeted reference or overlapping source sets force a full load.
    std::string error;
    const auto current = load(file, error);
    if (!current || !std::ranges::equal(current->projectReferences(), project.projectReferences()))
    {
        return false;
    }
    return std::ranges::equal(current->sourceSet().sources(), project.sourceSet().sources(),
                              [](const ProjectSource& a, const ProjectSource& b)
                              {
                                  return a.absolutePath == b.absolutePath &&
                                         a.projectRelativePath == b.projectRelativePath && a.ordinal == b.ordinal;
                              });
}

std::optional<ProjectBuildSettings> ProjectLoader::loadBuildSettings(const std::filesystem::path& projectFile,
                                                                     std::string& error) const
{
    std::filesystem::path canonicalProject;
    ProjectDescriptor descriptor;
    if (!loadDescriptorFile(projectFile, canonicalProject, descriptor, *cache_, error))
    {
        return std::nullopt;
    }
    ProjectBuildSettings settings = std::move(descriptor.buildSettings);
    const std::filesystem::path projectDirectory = canonicalProject.parent_path();
    if (settings.outputPath.has_value())
    {
        settings.outputPath = resolveProjectPath(projectDirectory, *settings.outputPath);
    }
    if (settings.libraryReferenceRoot.has_value())
    {
        settings.libraryReferenceRoot = resolveProjectPath(projectDirectory, *settings.libraryReferenceRoot);
    }
    return settings;
}

std::optional<Project> ProjectLoader::load(const std::filesystem::path& projectFile, std::string& error) const
{
    return load(projectFile, ProjectLoadOptions{}, error);
}

std::optional<Project> ProjectLoader::load(const std::filesystem::path& projectFile, const ProjectLoadOptions& options,
                                           std::string& error) const
{
    const ProjectLoadOptions effectiveOptions = effectiveLoadOptions(options);
    std::filesystem::path canonicalProject;
    ProjectDescriptor descriptor;
    if (!loadDescriptorFile(projectFile, canonicalProject, descriptor, *cache_, error))
    {
        return std::nullopt;
    }
    std::string moduleName;
    if (!prepareProjectDescriptor(canonicalProject, descriptor, moduleName, error))
    {
        return std::nullopt;
    }

    const std::filesystem::path projectDirectory = canonicalProject.parent_path();
    ProjectSourceSet sourceSet(projectDirectory);
    std::vector<SourceCandidate> candidates;
    if (!collectSourceCandidates(projectDirectory, descriptor, candidates, error))
    {
        return std::nullopt;
    }
    if (!populateSourceSet(
            candidates,
            !descriptor.projectReferences.empty() ||
                (descriptor.outputKind == ProjectOutputKind::Library && !descriptor.libraryReferences.empty()),
            sourceSet, error))
    {
        return std::nullopt;
    }

    std::optional<std::vector<std::filesystem::path>> projectReferences =
        loadProjectReferences(projectDirectory, descriptor, error);
    if (!projectReferences.has_value())
    {
        return std::nullopt;
    }

    std::optional<std::vector<LibraryReference>> libraryReferences =
        loadLibraryReferences(projectDirectory, descriptor, effectiveOptions, error);
    if (!libraryReferences.has_value())
    {
        return std::nullopt;
    }

    std::optional<std::vector<CppLibraryReference>> cppLibraryReferences =
        loadCppLibraryReferences(projectDirectory, descriptor, effectiveOptions, error);
    if (!cppLibraryReferences.has_value())
    {
        return std::nullopt;
    }

    std::optional<std::vector<SdkManifest>> sdkReferences = loadSdkReferences(projectDirectory, descriptor, error);
    if (!sdkReferences.has_value())
    {
        return std::nullopt;
    }

    return Project(canonicalProject, moduleName, descriptor.outputKind.value_or(ProjectOutputKind::Executable),
                   std::move(sourceSet), std::move(*projectReferences), std::move(*libraryReferences),
                   std::move(*sdkReferences), descriptor.panicProfile.value_or(language::PanicProfile::Abort),
                   descriptor.panicHandler.value_or(std::string{}), descriptor.packageName.value_or(moduleName),
                   std::move(descriptor.friendModules), std::move(*cppLibraryReferences),
                   descriptor.cppConsumerVolatileMode);
}

ProjectLoaderStatistics ProjectLoader::statistics() const
{
    const std::lock_guard<std::mutex> lock(cache_->mutex);
    return cache_->statistics;
}
} // namespace nativesharp::compilation

#include "nativesharp/Compilation/CompilationBundleCache.h"

#include "nativesharp/Basic/ArtifactTransaction.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"

#include <atomic>
#include <charconv>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace nativesharp::compilation
{
namespace
{
constexpr std::string_view kManifestHeader = "nsc-compilation-bundle-v1";
std::atomic<unsigned long long> stagingOrdinal = 0;
std::atomic<unsigned long long> quarantineOrdinal = 0;

int hexDigit(char value)
{
    if (value >= '0' && value <= '9')
    {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f')
    {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F')
    {
        return value - 'A' + 10;
    }
    return -1;
}

bool decodeHex(std::string_view encoded, std::string& decoded)
{
    if (encoded.size() % 2 != 0)
    {
        return false;
    }
    decoded.clear();
    decoded.reserve(encoded.size() / 2);
    for (std::size_t index = 0; index < encoded.size(); index += 2)
    {
        const int high = hexDigit(encoded[index]);
        const int low = hexDigit(encoded[index + 1]);
        if (high < 0 || low < 0)
        {
            return false;
        }
        decoded.push_back(static_cast<char>((high << 4) | low));
    }
    return true;
}

std::string encodeHex(std::string_view value)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2);
    for (const unsigned char byte : value)
    {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

bool parseSize(std::string_view text, std::uintmax_t& result)
{
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const auto parsed = std::from_chars(begin, end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

// EN: A bundle artifact is a file name or, since T08-D05, one subdirectory and a file name (the files of a
//     private assembly next to an executable). Absolute paths, `.`, `..` and deeper paths are rejected.
// ES: Un artefacto del bundle es un nombre de archivo o, desde T08-D05, un subdirectorio y un nombre de archivo
//     (los archivos de un ensamblado privado junto al ejecutable). Se rechazan rutas absolutas, `.`, `..` y
//     rutas mas profundas.
bool validArtifactName(const std::filesystem::path& name)
{
    if (name.empty() || name.has_root_path())
    {
        return false;
    }
    std::size_t components = 0;
    for (const std::filesystem::path& component : name)
    {
        if (component.empty() || component == "." || component == "..")
        {
            return false;
        }
        if (++components > 2)
        {
            return false;
        }
    }
    return components != 0;
}

std::filesystem::path artifactPathFromUtf8(std::string_view text)
{
    // EN: native separators: a nested artifact name (T08-D05) may be joined to a long `\\?\` path, which does
    //     not accept `/`. / ES: separadores nativos: un nombre anidado (T08-D05) puede unirse a una ruta larga
    //     `\\?\`, que no admite `/`.
    std::filesystem::path path(std::u8string(text.begin(), text.end()));
    path.make_preferred();
    return path;
}

std::string artifactPathToUtf8(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

// EN: Hashes each file with sha256File, one file per worker when there are several. hashed[index]
//     is the result of sha256File for paths[index] and errors[index] its error.
// ES: Calcula el hash de cada archivo con sha256File, un archivo por worker cuando hay varios.
//     hashed[index] es el resultado de sha256File para paths[index] y errors[index] su error.
void hashFiles(const std::vector<std::filesystem::path>& paths, std::vector<basic::Sha256Digest>& digests,
               std::vector<std::uintmax_t>& sizes, std::vector<std::string>& errors, std::vector<std::uint8_t>& hashed)
{
    const std::size_t count = paths.size();
    const auto hashFile = [&](std::size_t index)
    {
        hashed[index] = basic::sha256File(paths[index], digests[index], sizes[index], errors[index]) ? 1 : 0;
    };
    if (count < 2)
    {
        for (std::size_t index = 0; index < count; ++index)
        {
            hashFile(index);
        }
        return;
    }
    driver::CompilationWorkerPool workers(count);
    for (std::size_t index = 0; index < count; ++index)
    {
        workers.submit(
            [&hashFile, index](std::size_t)
            {
                hashFile(index);
            });
    }
    workers.wait();
}

// EN: Hashes the outputs that store() would reach before its first invalid or duplicated name,
//     one file per worker. hashed[index] is the result of sha256File and errors[index] its error;
//     store() consumes them in the original order, so its manifest and its errors are unchanged.
// ES: Calcula el hash de las salidas que store() alcanzaría antes de su primer nombre inválido o
//     duplicado, un archivo por worker. hashed[index] es el resultado de sha256File y
//     errors[index] su error; store() los consume en el orden original, así que su manifiesto y
//     sus errores no cambian.
void hashBundleOutputs(const std::filesystem::path& outputDirectory, const std::vector<std::string>& outputNames,
                       std::vector<basic::Sha256Digest>& digests, std::vector<std::uintmax_t>& sizes,
                       std::vector<std::string>& errors, std::vector<std::uint8_t>& hashed)
{
    digests.assign(outputNames.size(), basic::Sha256Digest{});
    sizes.assign(outputNames.size(), 0);
    errors.assign(outputNames.size(), std::string{});
    hashed.assign(outputNames.size(), 0);
    std::set<std::string> names;
    std::vector<std::filesystem::path> paths;
    while (paths.size() < outputNames.size() && validArtifactName(artifactPathFromUtf8(outputNames[paths.size()])) &&
           names.insert(outputNames[paths.size()]).second)
    {
        paths.push_back(outputDirectory / artifactPathFromUtf8(outputNames[paths.size()]));
    }
    hashFiles(paths, digests, sizes, errors, hashed);
}

// EN: Reads the artifact records of a manifest with the checks verify() applied to each line.
//     Returns false at the first malformed record with the reason and detail verify() reported;
//     records holds the records before it (cachedPath, destinationPath, size and digest).
// ES: Lee los registros de artefactos de un manifiesto con las comprobaciones que verify()
//     aplicaba a cada línea. Devuelve false en el primer registro mal formado con la razón y el
//     detalle que reportaba verify(); records guarda los registros anteriores.
bool readArtifactRecords(std::istream& input, const std::filesystem::path& entryDirectory,
                         const std::filesystem::path& outputDirectory, std::set<std::string>& names,
                         std::vector<CompilationBundleArtifact>& records, CompilationBundleMissReason& reason,
                         std::string& detail)
{
    std::string line;
    while (std::getline(input, line))
    {
        reason = CompilationBundleMissReason::ManifestInvalid;
        if (!line.starts_with("artifact="))
        {
            detail = "artifact-record";
            return false;
        }
        const std::size_t firstTab = line.find('\t');
        const std::size_t secondTab = line.find('\t', firstTab + 1);
        if (firstTab == std::string::npos || secondTab == std::string::npos)
        {
            detail = "artifact-fields";
            return false;
        }
        std::string decodedName;
        if (!decodeHex(std::string_view(line).substr(9, firstTab - 9), decodedName))
        {
            detail = "artifact-name-encoding";
            return false;
        }
        std::filesystem::path name;
        try
        {
            name = artifactPathFromUtf8(decodedName);
        }
        catch (const std::exception&)
        {
            detail = "artifact-name-encoding";
            return false;
        }
        std::uintmax_t expectedSize = 0;
        const std::string digest = line.substr(secondTab + 1);
        if (!validArtifactName(name) || artifactPathToUtf8(name) != decodedName || !names.insert(decodedName).second ||
            !parseSize(std::string_view(line).substr(firstTab + 1, secondTab - firstTab - 1), expectedSize) ||
            digest.size() != 64)
        {
            detail = decodedName;
            return false;
        }
        records.push_back({entryDirectory / "artifacts" / name, outputDirectory / name, expectedSize, digest});
    }
    reason = CompilationBundleMissReason::None;
    return true;
}

// EN: The per-artifact checks of verify(), in their original order, on a precomputed hash.
// ES: Las comprobaciones por artefacto de verify(), en su orden original, sobre un hash previo.
bool checkArtifactRecord(const CompilationBundleArtifact& record, bool hashed, std::uintmax_t actualSize,
                         const basic::Sha256Digest& actualDigest, const std::string& hashError,
                         CompilationBundleMissReason& reason, std::string& detail)
{
    detail = artifactPathToUtf8(record.cachedPath.filename());
    std::error_code fileError;
    if (!std::filesystem::is_regular_file(record.cachedPath, fileError))
    {
        reason =
            fileError ? CompilationBundleMissReason::ArtifactUnreadable : CompilationBundleMissReason::ArtifactMissing;
        return false;
    }
    if (!hashed)
    {
        reason = CompilationBundleMissReason::ArtifactUnreadable;
        detail += ": " + hashError;
        return false;
    }
    if (actualSize != record.size)
    {
        reason = CompilationBundleMissReason::ArtifactSizeMismatch;
        return false;
    }
    if (basic::sha256Hex(actualDigest) != record.digest)
    {
        reason = CompilationBundleMissReason::ArtifactDigestMismatch;
        return false;
    }
    return true;
}
} // namespace

const char* compilationBundleMissReasonName(CompilationBundleMissReason reason) noexcept
{
    switch (reason)
    {
    case CompilationBundleMissReason::None:
        return "none";
    case CompilationBundleMissReason::Disabled:
        return "disabled";
    case CompilationBundleMissReason::NotFound:
        return "not-found";
    case CompilationBundleMissReason::ManifestUnreadable:
        return "manifest-unreadable";
    case CompilationBundleMissReason::ManifestInvalid:
        return "manifest-invalid";
    case CompilationBundleMissReason::IdentityMismatch:
        return "identity-mismatch";
    case CompilationBundleMissReason::ArtifactMissing:
        return "artifact-missing";
    case CompilationBundleMissReason::ArtifactUnreadable:
        return "artifact-unreadable";
    case CompilationBundleMissReason::ArtifactSizeMismatch:
        return "artifact-size-mismatch";
    case CompilationBundleMissReason::ArtifactDigestMismatch:
        return "artifact-digest-mismatch";
    case CompilationBundleMissReason::RequiredArtifactMissing:
        return "required-artifact-missing";
    case CompilationBundleMissReason::Hit:
        return "hit";
    }
    return "unknown";
}

void CompilationBundleCache::setRoot(std::filesystem::path root)
{
#if defined(_WIN32)
    // Cache entries add a SHA-256 directory and retain artifact names. Use the
    // extended spelling for absolute roots so staging and lookup can exceed
    // the legacy MAX_PATH limit without changing the logical cache layout.
    if (root.is_absolute())
    {
        const std::wstring value = root.lexically_normal().native();
        if (!value.starts_with(L"\\\\?\\"))
        {
            root = value.starts_with(L"\\\\") ? std::filesystem::path(L"\\\\?\\UNC\\" + value.substr(2))
                                              : std::filesystem::path(L"\\\\?\\" + value);
        }
    }
#endif
    root_ = std::move(root);
}

bool CompilationBundleCache::lookup(std::string_view identity, CompilationBundleLookup& result,
                                    std::string& error) const
{
    result = {};
    if (root_.empty())
    {
        result.reason = CompilationBundleMissReason::Disabled;
        return true;
    }
    if (identity.size() < 2)
    {
        error = "compilation bundle identity is incomplete";
        return false;
    }
    result.entryDirectory = root_ / std::string(identity.substr(0, 2)) / std::string(identity);
    result.manifestPath = result.entryDirectory / "bundle.manifest";
    std::error_code fileError;
    const bool present = std::filesystem::is_regular_file(result.manifestPath, fileError);
    if (fileError && fileError != std::errc::no_such_file_or_directory && fileError != std::errc::not_a_directory)
    {
        error = "cannot inspect compilation bundle manifest '" + result.manifestPath.generic_string() +
                "': " + fileError.message();
        return false;
    }
    result.kind = present ? CompilationBundleLookupKind::Candidate : CompilationBundleLookupKind::Missing;
    result.reason = present ? CompilationBundleMissReason::None : CompilationBundleMissReason::NotFound;
    return true;
}

void CompilationBundleCache::quarantine(CompilationBundleLookup& lookup, CompilationBundleMissReason reason,
                                        std::string detail) const noexcept
{
    lookup.kind = CompilationBundleLookupKind::Missing;
    lookup.reason = reason;
    lookup.detail = std::move(detail);
    lookup.artifacts.clear();
    lookup.resultOutput.clear();
    try
    {
        if (root_.empty() || lookup.entryDirectory.empty())
        {
            return;
        }
        const std::filesystem::path quarantineRoot = root_ / "quarantine";
        std::error_code filesystemError;
        std::filesystem::create_directories(quarantineRoot, filesystemError);
        if (filesystemError)
        {
            return;
        }
        const std::string suffix = std::to_string(quarantineOrdinal.fetch_add(1, std::memory_order_relaxed));
        const std::filesystem::path destination =
            quarantineRoot / (lookup.entryDirectory.filename().generic_string() + "." + suffix + ".bundle");
        std::filesystem::rename(lookup.entryDirectory, destination, filesystemError);
    }
    catch (...)
    {
    }
}

bool CompilationBundleCache::verify(std::string_view identity, const std::filesystem::path& outputDirectory,
                                    const std::vector<std::string>& requiredOutputNames,
                                    CompilationBundleLookup& lookup, bool& hit, std::string& error) const
{
    (void)error;
    hit = false;
    lookup.artifacts.clear();
    if (lookup.kind != CompilationBundleLookupKind::Candidate)
    {
        return true;
    }
    std::ifstream input(lookup.manifestPath, std::ios::binary);
    if (!input)
    {
        quarantine(lookup, CompilationBundleMissReason::ManifestUnreadable, lookup.manifestPath.generic_string());
        return true;
    }
    const auto reject = [&](CompilationBundleMissReason reason, std::string detail)
    {
        input.close();
        quarantine(lookup, reason, std::move(detail));
    };
    std::string line;
    if (!std::getline(input, line) || line != kManifestHeader)
    {
        reject(CompilationBundleMissReason::ManifestInvalid, "header");
        return true;
    }
    if (!std::getline(input, line) || line != std::string("identity=") + std::string(identity))
    {
        reject(CompilationBundleMissReason::IdentityMismatch, "identity");
        return true;
    }
    if (!std::getline(input, line) || !line.starts_with("result=") ||
        !decodeHex(std::string_view(line).substr(7), lookup.resultOutput))
    {
        reject(CompilationBundleMissReason::ManifestInvalid, "result-output");
        return true;
    }
    // EN: Every record is parsed first and the listed artifacts are hashed together on workers;
    //     the checks then run per record in the original order, so the first failing record and
    //     its reason are the ones the sequential loop reported. A parse failure stops the records
    //     exactly where the loop stopped, after the records before it were checked.
    // ES: Primero se interpretan todos los registros y los artefactos listados se hashean juntos
    //     en workers; luego las comprobaciones corren por registro en el orden original, así que
    //     el primer registro que falla y su razón son los que reportaba el ciclo secuencial. Una
    //     falla de interpretación detiene los registros justo donde se detenía el ciclo, después
    //     de comprobar los registros anteriores.
    std::set<std::string> names;
    std::vector<CompilationBundleArtifact> records;
    CompilationBundleMissReason parseReason = CompilationBundleMissReason::None;
    std::string parseDetail;
    const bool parsedAll =
        readArtifactRecords(input, lookup.entryDirectory, outputDirectory, names, records, parseReason, parseDetail);
    std::vector<std::filesystem::path> cachedPaths;
    cachedPaths.reserve(records.size());
    for (const CompilationBundleArtifact& record : records)
    {
        cachedPaths.push_back(record.cachedPath);
    }
    std::vector<basic::Sha256Digest> digests(records.size());
    std::vector<std::uintmax_t> sizes(records.size(), 0);
    std::vector<std::string> hashErrors(records.size());
    std::vector<std::uint8_t> hashed(records.size(), 0);
    hashFiles(cachedPaths, digests, sizes, hashErrors, hashed);
    for (std::size_t index = 0; index < records.size(); ++index)
    {
        CompilationBundleMissReason reason = CompilationBundleMissReason::None;
        std::string detail;
        if (!checkArtifactRecord(records[index], hashed[index] != 0, sizes[index], digests[index], hashErrors[index],
                                 reason, detail))
        {
            reject(reason, std::move(detail));
            return true;
        }
        lookup.artifacts.push_back(records[index]);
    }
    if (!parsedAll)
    {
        reject(parseReason, std::move(parseDetail));
        return true;
    }
    for (const std::string& required : requiredOutputNames)
    {
        if (!names.contains(required))
        {
            reject(CompilationBundleMissReason::RequiredArtifactMissing, required);
            return true;
        }
    }
    if (lookup.artifacts.empty() || requiredOutputNames.empty())
    {
        reject(CompilationBundleMissReason::ManifestInvalid, "empty-artifact-set");
        return true;
    }
    lookup.kind = CompilationBundleLookupKind::Verified;
    lookup.reason = CompilationBundleMissReason::Hit;
    lookup.detail.clear();
    hit = true;
    return true;
}

bool CompilationBundleCache::restore(const CompilationBundleLookup& lookup, bool& restored, std::string& error) const
{
    restored = false;
    if (lookup.kind != CompilationBundleLookupKind::Verified)
    {
        return true;
    }
    basic::ArtifactTransaction transaction;
    for (const CompilationBundleArtifact& artifact : lookup.artifacts)
    {
        if (!transaction.addStaged(artifact.destinationPath, artifact.cachedPath, error))
        {
            return false;
        }
    }
    if (!transaction.commit(error))
    {
        return false;
    }
    restored = true;
    return true;
}

bool CompilationBundleCache::store(std::string_view identity, const std::filesystem::path& outputDirectory,
                                   const std::vector<std::string>& outputNames, std::string_view resultOutput,
                                   std::string& error) const
{
    error.clear();
    if (root_.empty() || outputNames.empty())
    {
        return true;
    }
    if (identity.size() < 2)
    {
        error = "compilation bundle identity is incomplete";
        return false;
    }
    const std::filesystem::path parent = root_ / std::string(identity.substr(0, 2));
    const std::filesystem::path entry = parent / std::string(identity);
    std::error_code filesystemError;
    if (std::filesystem::is_directory(entry, filesystemError) && !filesystemError)
    {
        return true;
    }
    filesystemError.clear();
    std::filesystem::create_directories(parent, filesystemError);
    if (filesystemError)
    {
        error = "cannot create compilation bundle cache directory '" + parent.generic_string() +
                "': " + filesystemError.message();
        return false;
    }
    const std::filesystem::path staging =
        parent /
        (std::string(identity) + ".tmp-" + std::to_string(stagingOrdinal.fetch_add(1, std::memory_order_relaxed)));
    const std::filesystem::path artifacts = staging / "artifacts";
    std::filesystem::create_directories(artifacts, filesystemError);
    if (filesystemError)
    {
        error = "cannot create compilation bundle staging directory '" + artifacts.generic_string() +
                "': " + filesystemError.message();
        return false;
    }
    std::ostringstream manifest;
    manifest << kManifestHeader << '\n'
             << "identity=" << identity << '\n'
             << "result=" << encodeHex(resultOutput) << '\n';
    std::vector<basic::Sha256Digest> digests;
    std::vector<std::uintmax_t> sizes;
    std::vector<std::string> hashErrors;
    std::vector<std::uint8_t> hashed;
    hashBundleOutputs(outputDirectory, outputNames, digests, sizes, hashErrors, hashed);
    std::set<std::string> names;
    for (std::size_t index = 0; index < outputNames.size(); ++index)
    {
        const std::string& outputName = outputNames[index];
        const std::filesystem::path name = artifactPathFromUtf8(outputName);
        if (!validArtifactName(name) || !names.insert(outputName).second)
        {
            std::filesystem::remove_all(staging, filesystemError);
            error = "compilation bundle output name is invalid or duplicated: '" + outputName + "'";
            return false;
        }
        const std::filesystem::path source = outputDirectory / name;
        if (hashed[index] == 0)
        {
            error = hashErrors[index];
            std::filesystem::remove_all(staging, filesystemError);
            return false;
        }
        if (name.has_parent_path())
        {
            std::filesystem::create_directories(artifacts / name.parent_path(), filesystemError);
            if (filesystemError)
            {
                const std::string directoryError = filesystemError.message();
                std::error_code ignored;
                std::filesystem::remove_all(staging, ignored);
                error = "cannot stage compilation bundle directory for '" + outputName + "': " + directoryError;
                return false;
            }
        }
        std::filesystem::copy_file(source, artifacts / name, std::filesystem::copy_options::overwrite_existing,
                                   filesystemError);
        if (filesystemError)
        {
            const std::string copyError = filesystemError.message();
            std::error_code ignored;
            std::filesystem::remove_all(staging, ignored);
            error = "cannot stage compilation bundle artifact '" + source.generic_string() + "': " + copyError;
            return false;
        }
        manifest << "artifact=" << encodeHex(outputName) << '\t' << sizes[index] << '\t'
                 << basic::sha256Hex(digests[index]) << '\n';
    }
    const std::filesystem::path manifestPath = staging / "bundle.manifest";
    std::ofstream output(manifestPath, std::ios::binary | std::ios::trunc);
    output << manifest.str();
    output.close();
    if (!output)
    {
        std::filesystem::remove_all(staging, filesystemError);
        error = "cannot write compilation bundle manifest '" + manifestPath.generic_string() + "'";
        return false;
    }
    std::filesystem::rename(staging, entry, filesystemError);
    if (!filesystemError)
    {
        return true;
    }
    std::error_code existsError;
    if (std::filesystem::is_directory(entry, existsError) && !existsError)
    {
        std::filesystem::remove_all(staging, existsError);
        return true;
    }
    std::filesystem::remove_all(staging, existsError);
    error = "cannot publish compilation bundle '" + entry.generic_string() + "': " + filesystemError.message();
    return false;
}

bool CompilationBundleCache::loadCppDeps(std::string_view optionsKey,
                                         std::vector<CppSessionDependencyRecord>& records) const
{
    records.clear();
    if (root_.empty() || optionsKey.size() != 64)
    {
        return false;
    }
    const std::filesystem::path depsPath = root_ / (std::string(optionsKey) + ".cppdeps");
    std::error_code ec;
    if (!std::filesystem::is_regular_file(depsPath, ec) || ec)
    {
        return false;
    }
    std::ifstream input(depsPath, std::ios::binary);
    if (!input)
    {
        return false;
    }
    std::string line;
    if (!std::getline(input, line))
    {
        return false;
    }
    if (!line.empty() && line.back() == '\r')
    {
        line.pop_back();
    }
    if (line != "nsc-cppdeps-v1")
    {
        return false;
    }
    if (!std::getline(input, line))
    {
        return false;
    }
    if (!line.empty() && line.back() == '\r')
    {
        line.pop_back();
    }
    if (line != std::string("options-key=") + std::string(optionsKey))
    {
        return false;
    }

    std::vector<CppSessionDependencyRecord> parsed;
    while (std::getline(input, line))
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line.empty())
        {
            continue;
        }
        if (line.starts_with("session="))
        {
            const std::string_view body = std::string_view(line).substr(8);
            const std::size_t t1 = body.find('\t');
            const std::size_t t2 = t1 == std::string_view::npos ? std::string_view::npos : body.find('\t', t1 + 1);
            const std::size_t t3 = t2 == std::string_view::npos ? std::string_view::npos : body.find('\t', t2 + 1);
            const std::size_t t4 = t3 == std::string_view::npos ? std::string_view::npos : body.find('\t', t3 + 1);
            if (t4 == std::string_view::npos)
            {
                return false;
            }
            CppSessionDependencyRecord record;
            std::uintmax_t refIdx = 0;
            if (!decodeHex(body.substr(0, t1), record.ownerKey) ||
                !parseSize(body.substr(t1 + 1, t2 - t1 - 1), refIdx) ||
                !decodeHex(body.substr(t2 + 1, t3 - t2 - 1), record.optionsIdentity) ||
                !decodeHex(body.substr(t4 + 1), record.driverReferencePathUtf8))
            {
                return false;
            }
            record.referenceIndex = static_cast<std::size_t>(refIdx);
            record.preprocessingHex = std::string(body.substr(t3 + 1, t4 - t3 - 1));
            if (record.preprocessingHex.size() != 64)
            {
                return false;
            }
            parsed.push_back(std::move(record));
            continue;
        }
        if (line.starts_with("source="))
        {
            if (parsed.empty())
            {
                return false;
            }
            const std::string_view body = std::string_view(line).substr(7);
            const std::size_t t1 = body.find('\t');
            const std::size_t t2 = t1 == std::string_view::npos ? std::string_view::npos : body.find('\t', t1 + 1);
            const std::size_t t3 = t2 == std::string_view::npos ? std::string_view::npos : body.find('\t', t2 + 1);
            if (t3 == std::string_view::npos)
            {
                return false;
            }
            CppSessionDependencyFile file;
            if (!decodeHex(body.substr(0, t1), file.utf8Path) ||
                !parseSize(body.substr(t1 + 1, t2 - t1 - 1), file.size))
            {
                return false;
            }
            const std::string_view mtimeText = body.substr(t2 + 1, t3 - t2 - 1);
            const auto mtimeParsed =
                std::from_chars(mtimeText.data(), mtimeText.data() + mtimeText.size(), file.mtimeTicks);
            if (mtimeParsed.ec != std::errc{} || mtimeParsed.ptr != mtimeText.data() + mtimeText.size())
            {
                return false;
            }
            const std::size_t t4 = body.find('\t', t3 + 1);
            if (t4 == std::string_view::npos)
            {
                file.sha256Hex = std::string(body.substr(t3 + 1));
                if (file.sha256Hex.size() != 64)
                {
                    return false;
                }
            }
            else
            {
                const std::size_t t5 = body.find('\t', t4 + 1);
                if (t5 == std::string_view::npos)
                {
                    return false;
                }
                file.sha256Hex = std::string(body.substr(t3 + 1, t4 - t3 - 1));
                if (file.sha256Hex.size() != 64 || !parseSize(body.substr(t4 + 1, t5 - t4 - 1), file.diskSize))
                {
                    return false;
                }
                file.diskSha256Hex = std::string(body.substr(t5 + 1));
                if (file.diskSha256Hex.size() != 64)
                {
                    return false;
                }
            }
            parsed.back().sources.push_back(std::move(file));
            continue;
        }
        return false;
    }
    if (parsed.empty())
    {
        return false;
    }
    records = std::move(parsed);
    return true;
}

bool CompilationBundleCache::storeCppDeps(std::string_view optionsKey,
                                          std::span<const CppSessionDependencyRecord> records, std::string& error) const
{
    error.clear();
    if (root_.empty() || optionsKey.size() != 64 || records.empty())
    {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(root_, ec);
    if (ec)
    {
        error = "cannot create compilation bundle directory for .cppdeps: " + ec.message();
        return false;
    }
    std::ostringstream payload;
    payload << "nsc-cppdeps-v1\n"
            << "options-key=" << optionsKey << '\n';
    for (const auto& record : records)
    {
        payload << "session=" << encodeHex(record.ownerKey) << '\t' << record.referenceIndex << '\t'
                << encodeHex(record.optionsIdentity) << '\t' << record.preprocessingHex << '\t'
                << encodeHex(record.driverReferencePathUtf8) << '\n';
        for (const auto& source : record.sources)
        {
            payload << "source=" << encodeHex(source.utf8Path) << '\t' << source.size << '\t' << source.mtimeTicks
                    << '\t' << source.sha256Hex;
            if (!source.diskSha256Hex.empty())
            {
                payload << '\t' << source.diskSize << '\t' << source.diskSha256Hex;
            }
            payload << '\n';
        }
    }
    const std::filesystem::path destination = root_ / (std::string(optionsKey) + ".cppdeps");
    const unsigned long long ordinal = stagingOrdinal.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = 0;
#endif
    const std::filesystem::path tempPath =
        root_ / (std::string(optionsKey) + ".cppdeps.tmp-" + std::to_string(pid) + "-" + std::to_string(ordinal));
    {
        std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
        output << payload.str();
        output.close();
        if (!output)
        {
            std::filesystem::remove(tempPath, ec);
            error = "cannot write .cppdeps sidecar '" + tempPath.generic_string() + "'";
            return false;
        }
    }
#if defined(_WIN32)
    if (!MoveFileExW(tempPath.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD winError = GetLastError();
        std::filesystem::remove(tempPath, ec);
        error = "cannot publish .cppdeps sidecar (win32 error " + std::to_string(winError) + ")";
        return false;
    }
#else
    std::filesystem::rename(tempPath, destination, ec);
    if (ec)
    {
        std::error_code ignored;
        std::filesystem::remove(tempPath, ignored);
        error = "cannot publish .cppdeps sidecar: " + ec.message();
        return false;
    }
#endif
    return true;
}
} // namespace nativesharp::compilation

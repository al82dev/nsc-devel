#include "nativesharp/Linker/LldLinker.h"
#include "nativesharp/Basic/Sha256.h"
#include "Internal/ScopedTemporaryDirectory.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <sstream>
#include <system_error>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace nativesharp::linker
{
namespace
{
std::string readText(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return {};
    }
    stream.seekg(0, std::ios::end);
    const std::streamoff fileSize = stream.tellg();
    if (fileSize < 0 || static_cast<std::uintmax_t>(fileSize) > std::numeric_limits<std::size_t>::max())
    {
        return {};
    }
    stream.seekg(0, std::ios::beg);
    if (!stream)
    {
        return {};
    }

    std::string text(static_cast<std::size_t>(fileSize), '\0');
    constexpr std::size_t ReadBlockSize = 64U * 1024U;
    std::size_t offset = 0;
    while (offset < text.size())
    {
        const std::size_t blockSize = std::min(ReadBlockSize, text.size() - offset);
        stream.read(text.data() + offset, static_cast<std::streamsize>(blockSize));
        const std::size_t readSize = static_cast<std::size_t>(stream.gcount());
        offset += readSize;
        if (readSize != blockSize)
        {
            text.resize(offset);
            break;
        }
    }
    return text;
}

std::string trimTrailingWhitespace(std::string text)
{
    while (!text.empty())
    {
        const char character = text.back();
        if (character != ' ' && character != '\t' && character != '\r' && character != '\n')
        {
            break;
        }
        text.pop_back();
    }
    return text;
}

std::string getEnvironmentVariable(const char* name)
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;

    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
    {
        return {};
    }

    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

// NSL-ACT-001. Cuando NSC_KEEP_LINK_TEMPS esta puesta, los temporales del ENLACE no se borran.
//
// POR QUE EXISTE, y no es comodidad de quien depura este archivo. `nsc` escribe un fichero de
// respuesta, se lo pasa al enlazador, lee su salida y BORRA los dos en el mismo paso. Es correcto
// para una compilacion normal --nadie quiere basura en %TEMP%-- y deja un agujero concreto:
// cuando el enlace falla, la invocacion exacta que fallo ya no existe. Se tiene el mensaje de
// error y no el comando que lo produjo, asi que el fallo no es reproducible del todo.
//
// Quien desarrolla NSLink lo pidio por escrito (nsc_actions/001) despues de que el handover
// dijera que no se podia dar. Se podia: solo habia que no borrarlo.
//
// APAGADA POR OMISION. Sin la variable, el comportamiento es byte por byte el de siempre.
bool keepLinkTemporaries()
{
    return !getEnvironmentVariable("NSC_KEEP_LINK_TEMPS").empty();
}

bool containsQuote(const std::filesystem::path& path)
{
    return path.native().find(static_cast<std::filesystem::path::value_type>('"')) !=
           std::filesystem::path::string_type::npos;
}

std::string utf8Path(const std::filesystem::path& path)
{
    const std::u8string value = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
}

/// EN: True when `path` has a character outside ASCII. NSLink reads its command line and some response-file
///     paths through the ANSI code page, which turns such characters into '?' or into bytes it rejects.
/// ES: Verdadero cuando `path` tiene un caracter fuera de ASCII. NSLink lee su linea de comandos y algunas
///     rutas del archivo de respuesta con la pagina de codigos ANSI, que los vuelve '?' o bytes que rechaza.
bool hasNonAsciiSpelling(const std::filesystem::path& path)
{
    const std::u8string encoded = path.generic_u8string();
    return std::any_of(encoded.begin(), encoded.end(),
                       [](char8_t character)
                       {
                           return static_cast<unsigned char>(character) >= 0x80;
                       });
}

/// EN: File name NSLink can open for `path`: its own name when ASCII, otherwise `__nsc_output` plus the
///     extension (T08-002-09m7c0g2b).
/// ES: Nombre de archivo que NSLink puede abrir para `path`: el suyo si es ASCII; si no, `__nsc_output` con la
///     extension (T08-002-09m7c0g2b).
std::filesystem::path asciiProductName(const std::filesystem::path& path)
{
    const std::filesystem::path name = path.filename();
    if (!hasNonAsciiSpelling(name))
    {
        return name;
    }
    const std::filesystem::path extension = name.extension();
    std::filesystem::path ascii("__nsc_output");
    if (!hasNonAsciiSpelling(extension))
    {
        ascii += extension;
    }
    return ascii;
}

std::string responsePathArgument(std::string_view prefix, const std::filesystem::path& path)
{
    return std::string(prefix) + "\"" + utf8Path(path) + "\"";
}

std::string responseFileArgument(const std::filesystem::path& path)
{
    return "\"" + utf8Path(path) + "\"";
}

#ifndef _WIN32
std::string shellQuote(const std::filesystem::path& path)
{
    std::string result = "'";
    for (const char character : path.string())
    {
        if (character == '\'')
        {
            result += "'\"'\"'";
        }
        else
        {
            result.push_back(character);
        }
    }
    result.push_back('\'');
    return result;
}
#endif

std::vector<std::filesystem::path> pathCandidates(std::string_view fileName)
{
    std::vector<std::filesystem::path> result;
    const std::string pathText = getEnvironmentVariable("PATH");
    if (pathText.empty())
    {
        return result;
    }

#ifdef _WIN32
    constexpr char separator = ';';
#else
    constexpr char separator = ':';
#endif

    std::size_t begin = 0;
    while (begin <= pathText.size())
    {
        const std::size_t end = pathText.find(separator, begin);
        const std::string component =
            pathText.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        std::filesystem::path directory =
            component.empty() ? std::filesystem::current_path() : std::filesystem::path(component);
        result.push_back(directory / std::string(fileName));
        if (end == std::string::npos)
        {
            break;
        }
        begin = end + 1;
    }
    return result;
}

std::string executableName(std::filesystem::path executable)
{
    std::string name = utf8Path(executable.filename());
    std::ranges::transform(name, name.begin(),
                           [](const unsigned char character)
                           {
                               return static_cast<char>(std::tolower(character));
                           });
    return name;
}

bool isNsLinkExecutable(const std::filesystem::path& executable)
{
    const std::string name = executableName(executable);
    return name == "nslink" || name == "nslink.exe";
}

bool isLldLinkExecutable(const std::filesystem::path& executable)
{
    const std::string name = executableName(executable);
    return name == "lld-link" || name == "lld-link.exe";
}

std::string linkerProductName(const std::filesystem::path& executable)
{
    const std::string name = executableName(executable);
    if (name == "llvm-lib" || name == "llvm-lib.exe")
    {
        return "llvm-lib";
    }
    if (isLldLinkExecutable(executable))
    {
        return "lld-link";
    }
    if (name == "llvm-objcopy" || name == "llvm-objcopy.exe")
    {
        return "llvm-objcopy";
    }
    return "NSLink";
}

std::filesystem::path currentExecutablePath()
{
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length != 0 && length < buffer.size())
    {
        buffer.resize(length);
        return std::filesystem::path(buffer);
    }
#endif
    return {};
}

std::filesystem::path resolveConfiguredNsLink(std::string_view configured, std::string& error)
{
    const std::filesystem::path candidate(configured);
    if (!isNsLinkExecutable(candidate) && !isLldLinkExecutable(candidate))
    {
        error = "NSC_LINKER must name nslink.exe or lld-link.exe: '" + std::string(configured) + "'";
        return {};
    }
    if (candidate.has_parent_path())
    {
        std::error_code filesystemError;
        if (std::filesystem::is_regular_file(candidate, filesystemError) && !filesystemError)
        {
            return candidate;
        }
        error = "NSC_LINKER executable does not exist: '" + utf8Path(candidate) + "'";
        return {};
    }

    std::vector<std::string> names{candidate.string()};
#ifdef _WIN32
    if (!candidate.has_extension())
    {
        names.push_back(candidate.string() + ".exe");
    }
#endif
    for (const std::string& name : names)
    {
        for (const std::filesystem::path& pathCandidate : pathCandidates(name))
        {
            std::error_code filesystemError;
            if (std::filesystem::is_regular_file(pathCandidate, filesystemError) && !filesystemError)
            {
                return pathCandidate;
            }
        }
    }
    error = "NSC_LINKER executable '" + std::string(configured) + "' was not found in PATH";
    return {};
}

std::filesystem::path findNsLink(std::string& error)
{
    const std::string overridePath = getEnvironmentVariable("NSC_LINKER");
    if (!overridePath.empty())
    {
        return resolveConfiguredNsLink(overridePath, error);
    }

    const std::filesystem::path compiler = currentExecutablePath();
    if (!compiler.empty())
    {
        const std::filesystem::path sibling = compiler.parent_path() / "nslink.exe";
        std::error_code error;
        if (std::filesystem::is_regular_file(sibling, error) && !error)
        {
            return sibling;
        }
    }

    for (const std::string_view name : {std::string_view("nslink"), std::string_view("nslink.exe")})
    {
        for (const std::filesystem::path& candidate : pathCandidates(name))
        {
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error) && !error)
            {
                return candidate;
            }
        }
    }
    return {};
}

std::filesystem::path findLibrarian(const std::filesystem::path& linker)
{
    const std::string overridePath = getEnvironmentVariable("NSC_LLVM_LIB");
    if (!overridePath.empty())
    {
        return std::filesystem::path(overridePath);
    }

    const std::filesystem::path sibling = linker.parent_path() /
#ifdef _WIN32
                                          "llvm-lib.exe";
#else
                                          "llvm-lib";
#endif
    std::error_code filesystemError;
    if (std::filesystem::is_regular_file(sibling, filesystemError) && !filesystemError)
    {
        return sibling;
    }

    for (const std::string_view name : {std::string_view("llvm-lib"), std::string_view("llvm-lib.exe")})
    {
        for (const std::filesystem::path& candidate : pathCandidates(name))
        {
            filesystemError.clear();
            if (std::filesystem::is_regular_file(candidate, filesystemError) && !filesystemError)
            {
                return candidate;
            }
        }
    }

    // llvm-lib is selected independently. Alternative PE linkers are not assumed to be
    // librarians: treating an archive as an object was the NSLink gate failure fixed in 0.9.
    return {};
}

bool writeResponseFile(const std::filesystem::path& path, const std::vector<std::string>& arguments, std::string& error)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "could not create linker response file: " + utf8Path(path);
        return false;
    }
    for (const std::string& argument : arguments)
    {
        stream << argument << '\n';
    }
    if (!stream)
    {
        error = "failed while writing linker response file: " + utf8Path(path);
        return false;
    }
    return true;
}

bool validateObjectFiles(std::span<const std::filesystem::path> objectFiles, std::string_view productName,
                         std::string& error)
{
    if (objectFiles.empty())
    {
        error = std::string(productName) + " requires at least one COFF object file";
        return false;
    }
    for (const std::filesystem::path& path : objectFiles)
    {
        if (!std::filesystem::is_regular_file(path) || containsQuote(path))
        {
            error = std::string(productName) + " received a missing object file or unsupported object path";
            return false;
        }
    }
    return true;
}

bool validateLibraries(std::span<const std::filesystem::path> libraries, std::string_view productName,
                       std::string& error)
{
    for (const std::filesystem::path& path : libraries)
    {
        if (!std::filesystem::is_regular_file(path) || containsQuote(path))
        {
            error = std::string(productName) + " received a missing import library or unsupported library path";
            return false;
        }
    }
    return true;
}

#ifdef _WIN32
bool openLinkerHandles(const std::filesystem::path& executable, const std::filesystem::path& logPath,
                       SECURITY_ATTRIBUTES& securityAttributes, HANDLE& inputHandle, HANDLE& logHandle,
                       std::string& error)
{
    securityAttributes.nLength = sizeof(securityAttributes);
    securityAttributes.bInheritHandle = TRUE;
    logHandle = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &securityAttributes, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (logHandle == INVALID_HANDLE_VALUE)
    {
        error = "could not create " + linkerProductName(executable) +
                " log file: " + std::system_category().message(static_cast<int>(GetLastError()));
        return false;
    }
    inputHandle = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &securityAttributes,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (inputHandle != INVALID_HANDLE_VALUE)
    {
        return true;
    }
    const DWORD lastError = GetLastError();
    CloseHandle(logHandle);
    error = "could not open NUL for " + linkerProductName(executable) +
            " stdin: " + std::system_category().message(static_cast<int>(lastError));
    return false;
}

bool startLinkerProcess(const std::filesystem::path& executable, const std::filesystem::path& responsePath,
                        const std::filesystem::path& workingDirectory, bool libraryMode, HANDLE inputHandle,
                        HANDLE logHandle, PROCESS_INFORMATION& processInfo, std::string& error)
{
    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESTDHANDLES;
    startupInfo.hStdInput = inputHandle;
    startupInfo.hStdOutput = logHandle;
    startupInfo.hStdError = logHandle;
    // EN: A response file inside the working directory is named relative to it, so a link directory whose
    //     name the ANSI code page cannot spell does not reach NSLink's command line (T08-002).
    // ES: Un archivo de respuesta dentro del directorio de trabajo se nombra relativo a el, asi un directorio
    //     de enlace cuyo nombre no cabe en la pagina ANSI no llega a la linea de comandos de NSLink (T08-002).
    const std::filesystem::path responseArgument =
        !workingDirectory.empty() && responsePath.parent_path() == workingDirectory ? responsePath.filename()
                                                                                    : responsePath;
    std::wstring commandLine = L"\"" + executable.wstring() + L"\"";
    if (libraryMode)
    {
        commandLine += L" /lib";
    }
    commandLine += L" @\"" + responseArgument.wstring() + L"\"";
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');
    const BOOL created =
        CreateProcessW(executable.c_str(), mutableCommandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                       workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startupInfo, &processInfo);
    const DWORD createError = created ? ERROR_SUCCESS : GetLastError();
    CloseHandle(inputHandle);
    CloseHandle(logHandle);
    if (created)
    {
        return true;
    }
    error = "could not start " + linkerProductName(executable) + ": " +
            std::system_category().message(static_cast<int>(createError));
    return false;
}

bool waitForLinkerProcess(const std::filesystem::path& executable, const std::filesystem::path& logPath,
                          PROCESS_INFORMATION& processInfo, std::string& error)
{
    const DWORD waitResult = WaitForSingleObject(processInfo.hProcess, INFINITE);
    if (waitResult != WAIT_OBJECT_0)
    {
        const DWORD waitError = GetLastError();
        CloseHandle(processInfo.hThread);
        CloseHandle(processInfo.hProcess);
        error = "waiting for " + linkerProductName(executable) +
                " failed: " + std::system_category().message(static_cast<int>(waitError));
        return false;
    }
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(processInfo.hProcess, &exitCode))
    {
        const DWORD exitError = GetLastError();
        CloseHandle(processInfo.hThread);
        CloseHandle(processInfo.hProcess);
        error = "could not obtain " + linkerProductName(executable) +
                " exit code: " + std::system_category().message(static_cast<int>(exitError));
        return false;
    }
    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    const std::string diagnostic = trimTrailingWhitespace(readText(logPath));
    if (exitCode == 0)
    {
        return true;
    }
    std::ostringstream message;
    message << linkerProductName(executable) << " failed with process status " << exitCode;
    if (!diagnostic.empty())
    {
        message << ":\n" << diagnostic;
    }
    error = message.str();
    return false;
}
#else
bool runPortableLinkerProcess(const std::filesystem::path& executable, const std::filesystem::path& responsePath,
                              const std::filesystem::path& logPath, bool libraryMode, std::string& error)
{
    const std::string command = shellQuote(executable) + (libraryMode ? " /lib @" : " @") + shellQuote(responsePath) +
                                " >" + shellQuote(logPath) + " 2>&1";
    const int status = std::system(command.c_str());
    const std::string diagnostic = trimTrailingWhitespace(readText(logPath));
    if (status == 0)
    {
        return true;
    }
    std::ostringstream message;
    message << linkerProductName(executable) << " failed with process status " << status;
    if (!diagnostic.empty())
    {
        message << ":\n" << diagnostic;
    }
    error = message.str();
    return false;
}
#endif
} // namespace

namespace
{
// EN: AB0 I2 (T131, T132). Without NSC_KEEP_LINK_TEMPS nsc removes the response file after the link
// (keepLinkTemporaries), so the
//     exact link line is lost. NSC_KEEP_LINK_RESPONSE=<directory> copies every response file nsc hands to the
//     linker into that directory before the linker runs, as `<name>`, or `<name>.<n>` when that name is taken.
//     Unset: nothing changes. A copy that fails fails the link, naming the directory: the copy was asked for.
// ES: AB0 I2 (T131, T132). NSC_KEEP_LINK_RESPONSE=<carpeta> copia ahi cada archivo de respuesta antes del enlace.
bool copyLinkResponse(const std::filesystem::path& responsePath, std::string& error)
{
    const std::string directoryText = getEnvironmentVariable("NSC_KEEP_LINK_RESPONSE");
    if (directoryText.empty())
    {
        return true;
    }
    const std::filesystem::path directory =
        std::filesystem::path(std::u8string(directoryText.begin(), directoryText.end()));
    std::error_code filesystemError;
    std::filesystem::create_directories(directory, filesystemError);
    if (filesystemError)
    {
        error = "NSC_KEEP_LINK_RESPONSE: cannot create '" + utf8Path(directory) + "': " + filesystemError.message();
        return false;
    }
    std::filesystem::path target = directory / responsePath.filename();
    for (unsigned suffix = 1; std::filesystem::exists(target, filesystemError) && suffix < 10000; ++suffix)
    {
        target = directory / responsePath.filename();
        target += "." + std::to_string(suffix);
    }
    std::filesystem::copy_file(responsePath, target, std::filesystem::copy_options::overwrite_existing,
                               filesystemError);
    if (filesystemError)
    {
        error = "NSC_KEEP_LINK_RESPONSE: cannot copy '" + utf8Path(responsePath) + "' to '" + utf8Path(target) +
                "': " + filesystemError.message();
        return false;
    }
    return true;
}

// AB0 I2 (T127): the lines `<linker> --nsc-capabilities` prints; false when it cannot start or does not exit 0.
bool readLinkerCapabilities(const std::filesystem::path& executable, std::vector<std::string>& lines)
{
    lines.clear();
#ifdef _WIN32
    SECURITY_ATTRIBUTES securityAttributes{};
    securityAttributes.nLength = sizeof(securityAttributes);
    securityAttributes.bInheritHandle = TRUE;
    HANDLE readHandle = nullptr;
    HANDLE writeHandle = nullptr;
    if (!CreatePipe(&readHandle, &writeHandle, &securityAttributes, 0))
    {
        return false;
    }
    SetHandleInformation(readHandle, HANDLE_FLAG_INHERIT, 0);
    HANDLE inputHandle = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &securityAttributes,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (inputHandle == INVALID_HANDLE_VALUE)
    {
        CloseHandle(readHandle);
        CloseHandle(writeHandle);
        return false;
    }
    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESTDHANDLES;
    startupInfo.hStdInput = inputHandle;
    startupInfo.hStdOutput = writeHandle;
    startupInfo.hStdError = writeHandle;
    std::wstring commandLine = L"\"" + executable.wstring() + L"\" --nsc-capabilities";
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');
    PROCESS_INFORMATION processInfo{};
    const BOOL created = CreateProcessW(executable.c_str(), mutableCommandLine.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startupInfo, &processInfo);
    CloseHandle(inputHandle);
    CloseHandle(writeHandle);
    if (!created)
    {
        CloseHandle(readHandle);
        return false;
    }
    std::string output;
    char buffer[512];
    DWORD read = 0;
    // The output is three short lines; the cap keeps a misbehaving executable from growing it without end.
    while (output.size() < 65536 && ReadFile(readHandle, buffer, sizeof(buffer), &read, nullptr) && read != 0)
    {
        output.append(buffer, read);
    }
    CloseHandle(readHandle);
    DWORD exitCode = 1;
    const bool finished = WaitForSingleObject(processInfo.hProcess, 10000) == WAIT_OBJECT_0;
    if (!finished)
    {
        TerminateProcess(processInfo.hProcess, 1);
    }
    else if (!GetExitCodeProcess(processInfo.hProcess, &exitCode))
    {
        exitCode = 1;
    }
    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    if (!finished || exitCode != 0)
    {
        return false;
    }
    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line))
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
        {
            line.pop_back();
        }
        if (!line.empty())
        {
            lines.push_back(line);
        }
    }
    return true;
#else
    (void)executable;
    return false;
#endif
}
} // namespace

bool LldLinker::configuredLinkerDeclares(std::string_view capability)
{
    const std::string configured = getEnvironmentVariable("NSC_LINKER");
    if (configured.empty())
    {
        return false;
    }
    std::string resolveError;
    const std::filesystem::path executable = resolveConfiguredNsLink(configured, resolveError);
    if (executable.empty() || isLldLinkExecutable(executable))
    {
        return false;
    }
    static std::mutex cacheMutex;
    static std::map<std::filesystem::path, std::vector<std::string>> cache;
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const auto known = cache.find(executable);
        if (known != cache.end())
        {
            lines = known->second;
        }
        else
        {
            readLinkerCapabilities(executable, lines);
            cache.emplace(executable, lines);
        }
    }
    return std::find(lines.begin(), lines.end(), capability) != lines.end();
}

LldLinker::LldLinker(std::filesystem::path executablePath) noexcept : executablePath_(std::move(executablePath))
{
}

std::unique_ptr<LldLinker> LldLinker::discover(std::string& error)
{
    error.clear();
    const std::filesystem::path executable = findNsLink(error);
    if (executable.empty())
    {
        if (error.empty())
        {
            error = "NSLink was not found beside nsc.exe or in PATH; set NSC_LINKER to nslink.exe";
        }
        return nullptr;
    }
    if (containsQuote(executable))
    {
        error = "NSLink executable path contains an unsupported quote character";
        return nullptr;
    }
    return std::unique_ptr<LldLinker>(new LldLinker(executable));
}

std::unique_ptr<LldLinker> LldLinker::discoverSelected(std::string_view selection, std::string& error)
{
    error.clear();
    if (selection.empty())
    {
        return discover(error);
    }
    if (selection != "NSLink" && selection != "LLD")
    {
        error = "linker must be NSLink or LLD";
        return nullptr;
    }
    const std::string configured = getEnvironmentVariable("NSC_LINKER");
    if (!configured.empty())
    {
        const auto path = resolveConfiguredNsLink(configured, error);
        if (path.empty())
        {
            return nullptr;
        }
        if ((selection == "LLD") != isLldLinkExecutable(path))
        {
            error = "project linker selection conflicts with NSC_LINKER";
            return nullptr;
        }
        if (containsQuote(path))
        {
            error = "linker executable path contains an unsupported quote character";
            return nullptr;
        }
        return std::unique_ptr<LldLinker>(new LldLinker(path));
    }
    if (selection == "NSLink")
    {
        return discover(error);
    }
    const auto compiler = currentExecutablePath();
    if (!compiler.empty())
    {
        const auto sibling = compiler.parent_path() / "lld-link.exe";
        std::error_code filesystemError;
        if (std::filesystem::is_regular_file(sibling, filesystemError) && !filesystemError && !containsQuote(sibling))
        {
            return std::unique_ptr<LldLinker>(new LldLinker(sibling));
        }
    }
    const auto path = resolveConfiguredNsLink("lld-link", error);
    if (path.empty())
    {
        return nullptr;
    }
    if (containsQuote(path))
    {
        error = "linker executable path contains an unsupported quote character";
        return nullptr;
    }
    return std::unique_ptr<LldLinker>(new LldLinker(path));
}

const std::filesystem::path& LldLinker::executablePath() const noexcept
{
    return executablePath_;
}

void LldLinker::setRemoveUnreferencedSections(bool remove) noexcept
{
    removeUnreferencedSections_ = remove;
}

void LldLinker::setEntrySymbol(std::string entrySymbol)
{
    entrySymbol_ = std::move(entrySymbol);
}

std::filesystem::path LldLinker::librarianExecutablePath() const
{
    return findLibrarian(executablePath_);
}

bool LldLinker::runResponseFile(const std::filesystem::path& responsePath, const std::filesystem::path& logPath,
                                std::string& error, bool libraryMode,
                                const std::filesystem::path& workingDirectory) const
{
    error.clear();
    if (containsQuote(responsePath) || containsQuote(logPath))
    {
        error = "linker temporary paths contain an unsupported quote character";
        return false;
    }
    // AB0 I2 (T132): the response file, kept where NSC_KEEP_LINK_RESPONSE says.
    if (!copyLinkResponse(responsePath, error))
    {
        return false;
    }

#ifdef _WIN32
    SECURITY_ATTRIBUTES securityAttributes{};
    HANDLE inputHandle = INVALID_HANDLE_VALUE;
    HANDLE logHandle = INVALID_HANDLE_VALUE;
    if (!openLinkerHandles(executablePath_, logPath, securityAttributes, inputHandle, logHandle, error))
    {
        return false;
    }
    PROCESS_INFORMATION processInfo{};
    if (!startLinkerProcess(executablePath_, responsePath, workingDirectory, libraryMode, inputHandle, logHandle,
                            processInfo, error))
    {
        return false;
    }
    return waitForLinkerProcess(executablePath_, logPath, processInfo, error);
#else
    return runPortableLinkerProcess(executablePath_, responsePath, logPath, libraryMode, error);
#endif
}

bool LldLinker::createImportLibrary(std::string_view dllName, std::span<const std::string_view> symbols,
                                    const std::filesystem::path& outputPath, std::string& error) const
{
    error.clear();
    if (dllName.empty() || symbols.empty())
    {
        error = "import-library generation requires a DLL name and at least one symbol";
        return false;
    }
    if (outputPath.empty() || containsQuote(outputPath))
    {
        error = "import-library output path is empty or contains an unsupported quote character";
        return false;
    }

    std::filesystem::path definitionPath = outputPath;
    std::filesystem::path responsePath = outputPath;
    std::filesystem::path logPath = outputPath;
    std::filesystem::path dummyPath = outputPath;
    definitionPath += ".def";
    responsePath += ".rsp";
    logPath += ".log";
    dummyPath += ".dummy.dll";

    std::ofstream definition(definitionPath, std::ios::binary | std::ios::trunc);
    if (!definition)
    {
        error = "could not create import-library module-definition file";
        return false;
    }
    definition << "LIBRARY " << dllName << "\nEXPORTS\n";
    for (const std::string_view symbol : symbols)
    {
        if (symbol.empty() || symbol.find_first_of("\r\n\"") != std::string_view::npos)
        {
            error = "import-library symbol contains unsupported characters";
            return false;
        }
        definition << symbol << '\n';
    }
    definition.close();
    if (!definition)
    {
        error = "failed while writing import-library module-definition file";
        return false;
    }

    const std::vector<std::string> arguments = {"/dll",
                                                "/noentry",
                                                "/machine:x64",
                                                responsePathArgument("/def:", definitionPath),
                                                responsePathArgument("/implib:", outputPath),
                                                responsePathArgument("/out:", dummyPath)};
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return false;
    }

    const bool success = runResponseFile(responsePath, logPath, error);
    std::error_code cleanupError;
    std::filesystem::remove(definitionPath, cleanupError);
    if (!keepLinkTemporaries())
    {
        std::filesystem::remove(responsePath, cleanupError);
        std::filesystem::remove(logPath, cleanupError);
    }
    std::filesystem::remove(dummyPath, cleanupError);
    if (!success)
    {
        std::filesystem::remove(outputPath, cleanupError);
        return false;
    }
    if (!std::filesystem::is_regular_file(outputPath))
    {
        error =
            linkerProductName(executablePath_) + " reported success but did not create the requested import library";
        return false;
    }
    return true;
}

namespace
{
bool validateStaticLibraryRequest(std::span<const std::filesystem::path> objectFiles,
                                  const std::filesystem::path& outputPath, const std::filesystem::path& linkerPath,
                                  std::filesystem::path& librarianPath, std::string& error)
{
    if (!validateObjectFiles(objectFiles, "static-library generation", error))
    {
        return false;
    }
    if (outputPath.empty() || containsQuote(outputPath))
    {
        error = "static-library output path is empty or contains an unsupported quote character";
        return false;
    }
    librarianPath = findLibrarian(linkerPath);
    if (librarianPath.empty())
    {
        error = "static-library generation requires llvm-lib when NSC_LINKER selects a "
                "linker without /lib mode; set NSC_LLVM_LIB to the librarian executable";
        return false;
    }
    if (std::filesystem::is_regular_file(librarianPath) && !containsQuote(librarianPath))
    {
        return true;
    }
    error = "NSC_LLVM_LIB does not name a usable librarian executable: " + librarianPath.string();
    return false;
}

/// EN: Returns the directory shared by every object file, or an empty path when the objects do not
///     all live in one directory.
///     Parameters: `objectFiles`, the archive inputs in archive order; relative paths are resolved
///     against the current directory. Precondition: none; an empty span yields an empty path.
///     Returns: the common absolute parent directory, or an empty path. No side effects; reads no
///     files; thread safe. Complexity: O(n) path conversions for n objects.
///     Algorithm: compares each absolute parent with the first one, spelled exactly as
///     `appendStaticLibraryObjects` spells it, so both helpers agree on which objects are shortened.
/// ES: Devuelve el directorio que comparten todos los objetos, o una ruta vacia cuando no viven en
///     un solo directorio.
///     Parametros: `objectFiles`, las entradas del archivo en su orden; las rutas relativas se
///     resuelven contra el directorio actual. Precondicion: ninguna; un span vacio da ruta vacia.
///     Retorno: el directorio padre absoluto comun, o una ruta vacia. Sin efectos laterales; no lee
///     archivos; seguro entre hilos. Complejidad: O(n) conversiones de ruta para n objetos.
///     Algoritmo: compara el padre absoluto de cada objeto con el del primero, escrito igual que en
///     `appendStaticLibraryObjects`, para que ambos helpers coincidan en que objetos se acortan.
#ifdef _WIN32
std::filesystem::path commonObjectDirectory(std::span<const std::filesystem::path> objectFiles)
{
    std::filesystem::path common;
    for (const std::filesystem::path& path : objectFiles)
    {
        std::error_code absoluteError;
        const std::filesystem::path parent = std::filesystem::absolute(path, absoluteError).parent_path();
        if (absoluteError || parent.empty())
        {
            return {};
        }
        if (common.empty())
        {
            common = parent;
        }
        else if (parent != common)
        {
            return {};
        }
    }
    return common;
}
#endif

/// EN: Chooses the librarian working directory, which decides the archive member names.
///     Parameters: `outputPath`, the archive to create; `objectFiles`, its inputs.
///     Returns: the objects' common directory when the output path is absolute and every object
///     shares one directory (members become stable basenames such as `program-0.obj`); otherwise
///     the output's parent directory as before (only objects inside it are shortened); an empty
///     path on non-Windows hosts or for a relative output. No side effects; thread safe.
///     Why: partitioned code generation writes its objects to a fresh temporary directory whose
///     name embeds a clock stamp. Passing those absolute paths made every archive differ byte by
///     byte between two builds of identical input (HECHO, incremental audit 2026-10-22).
/// ES: Elige el directorio de trabajo del bibliotecario, que decide los nombres de los miembros.
///     Parametros: `outputPath`, el archivo a crear; `objectFiles`, sus entradas.
///     Retorno: el directorio comun de los objetos cuando la salida es absoluta y todos comparten
///     un directorio (los miembros quedan con nombres base estables como `program-0.obj`); en otro
///     caso el padre de la salida como antes (solo se acortan los objetos que viven en el); ruta
///     vacia fuera de Windows o con salida relativa. Sin efectos laterales; seguro entre hilos.
///     Motivo: la generacion particionada escribe sus objetos en un directorio temporal nuevo cuyo
///     nombre lleva una marca de reloj. Pasar esas rutas absolutas hacia que cada archivo difiriera
///     byte a byte entre dos builds de la misma entrada (HECHO, auditoria incremental 2026-10-22).
std::filesystem::path staticLibraryWorkingDirectory(const std::filesystem::path& outputPath,
                                                    std::span<const std::filesystem::path> objectFiles)
{
#ifdef _WIN32
    // llvm-lib preserves the spelling of an input path as the COFF archive member name.  Use
    // basenames from a common working directory so deterministic archives do not leak build-tree
    // paths into downstream PDB module records.
    if (!outputPath.is_absolute())
    {
        return {};
    }
    const std::filesystem::path objectDirectory = commonObjectDirectory(objectFiles);
    return objectDirectory.empty() ? outputPath.parent_path() : objectDirectory;
#else
    (void)objectFiles;
    return {};
#endif
}

void appendStaticLibraryObjects(std::vector<std::string>& arguments, std::span<const std::filesystem::path> objectFiles,
                                const std::filesystem::path& workingDirectory)
{
    for (const std::filesystem::path& path : objectFiles)
    {
#ifdef _WIN32
        std::error_code objectError;
        const std::filesystem::path absoluteObject = std::filesystem::absolute(path, objectError);
        if (!objectError && !workingDirectory.empty() && absoluteObject.parent_path() == workingDirectory)
        {
            arguments.push_back(responseFileArgument(absoluteObject.filename()));
        }
        else
#endif
        {
            arguments.push_back(responseFileArgument(path));
        }
    }
}

void cleanupLinkerTemporaries(const std::filesystem::path& responsePath, const std::filesystem::path& logPath,
                              std::error_code& cleanupError)
{
    if (keepLinkTemporaries())
    {
        return;
    }
    std::filesystem::remove(responsePath, cleanupError);
    std::filesystem::remove(logPath, cleanupError);
}

#ifdef _WIN32
std::string foldedLinkInputName(const std::filesystem::path& name)
{
    std::string folded = utf8Path(name);
    std::transform(folded.begin(), folded.end(), folded.begin(),
                   [](unsigned char character)
                   {
                       return static_cast<char>(std::tolower(character));
                   });
    return folded;
}
#endif

/// EN: Gives every object handed to NSLink a stable spelling inside a private link directory.
///     Parameters: `outputPath`, the PE product; `objectFiles`, the inputs in link order;
///     `directory` receives `<outputPath>.nslink-inputs`; `objectNames` receives each input's name
///     relative to that directory: its basename, or `<ordinal>-<basename>` when two inputs share
///     one (compared without case, as Windows does). Returns: false with `error` when the
///     directory or one input cannot be prepared. Side effects: replaces the directory and
///     hard-links every object into it, copying when a hard link is impossible (another volume).
///     Complexity: O(n^2) name comparisons for n objects; links have a handful of objects.
///     Why: NSLink spells each input path into the PDB module table and hashes it into the PDB
///     GUID that the RSDS record of the PE repeats. The objects live in temporary directories
///     whose names carry a clock stamp, so two O0 -g builds of identical input produced different
///     PDBs and PEs (HECHO, optimization part 2 item 6, 2026-10-25).
/// ES: Da a cada objeto que recibe NSLink un nombre estable dentro de un directorio de enlace
///     privado.
///     Parametros: `outputPath`, el producto PE; `objectFiles`, las entradas en orden de enlace;
///     `directory` recibe `<outputPath>.nslink-inputs`; `objectNames` recibe el nombre de cada
///     entrada relativo a ese directorio: su nombre base, o `<ordinal>-<nombre base>` cuando dos
///     entradas comparten uno (sin distinguir mayusculas, como Windows). Retorno: false con
///     `error` cuando no se puede preparar el directorio o una entrada. Efectos laterales:
///     reemplaza el directorio y crea un enlace duro de cada objeto dentro de el; copia cuando el
///     enlace duro no es posible (otro volumen). Complejidad: O(n^2) comparaciones de nombre para
///     n objetos; un enlace tiene pocos objetos.
///     Motivo: NSLink escribe la ruta de cada entrada en la tabla de modulos del PDB y la mete en
///     el hash del GUID del PDB, que el registro RSDS del PE repite. Los objetos viven en
///     directorios temporales cuyo nombre lleva una marca de reloj, asi que dos builds O0 -g de la
///     misma entrada producian PDB y PE distintos (HECHO, optimizacion parte 2 punto 6,
///     2026-10-25).
bool prepareStableLinkInputs(const std::filesystem::path& outputPath,
                             std::span<const std::filesystem::path> objectFiles, std::filesystem::path& directory,
                             std::vector<std::filesystem::path>& objectNames, std::string& error)
{
#ifndef _WIN32
    // The portable launcher has no working directory, so the inputs keep their own paths.
    // El lanzador portable no tiene directorio de trabajo; las entradas conservan sus rutas.
    (void)outputPath;
    (void)error;
    directory.clear();
    objectNames.assign(objectFiles.begin(), objectFiles.end());
    return true;
#else
    directory = outputPath;
    directory += ".nslink-inputs";
    objectNames.clear();
    std::error_code filesystemError;
    std::filesystem::remove_all(directory, filesystemError);
    filesystemError.clear();
    std::filesystem::create_directories(directory, filesystemError);
    if (filesystemError)
    {
        error =
            "could not create the linker input directory '" + utf8Path(directory) + "': " + filesystemError.message();
        return false;
    }
    std::vector<std::string> usedNames;
    for (std::size_t ordinal = 0; ordinal < objectFiles.size(); ++ordinal)
    {
        // EN: NSLink opens these names through the ANSI code page, so a non-ASCII one becomes
        //     `__nsc_output.obj`; the ordinal prefix below keeps several of them apart (T08-002).
        // ES: NSLink abre estos nombres con la pagina ANSI, asi que uno no ASCII queda como
        //     `__nsc_output.obj`; el prefijo ordinal de abajo distingue a varios (T08-002).
        const std::filesystem::path baseName = asciiProductName(objectFiles[ordinal]);
        std::filesystem::path name = baseName;
        for (std::size_t attempt = 0;
             std::find(usedNames.begin(), usedNames.end(), foldedLinkInputName(name)) != usedNames.end(); ++attempt)
        {
            const std::string prefix =
                std::to_string(ordinal) + "-" + (attempt == 0 ? std::string() : std::to_string(attempt) + "-");
            name = std::filesystem::path(prefix);
            name += baseName;
        }
        usedNames.push_back(foldedLinkInputName(name));
        const std::filesystem::path target = directory / name;
        filesystemError.clear();
        std::filesystem::create_hard_link(objectFiles[ordinal], target, filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            std::filesystem::copy_file(objectFiles[ordinal], target, filesystemError);
        }
        if (filesystemError)
        {
            error =
                "could not stage linker input '" + utf8Path(objectFiles[ordinal]) + "': " + filesystemError.message();
            return false;
        }
        objectNames.push_back(name);
    }
    return true;
#endif
}

// NSLink's response-file path handling cannot open some non-ASCII archive
// names. Keep their contents unchanged and supply ASCII names in the private
// link working directory; the original paths remain the source of identity.
bool stageUnicodeLinkLibraries(const std::filesystem::path& directory, std::span<const std::filesystem::path> libraries,
                               std::vector<std::filesystem::path>& staged, std::string& error)
{
    staged.clear();
    for (std::size_t index = 0; index < libraries.size(); ++index)
    {
#ifdef _WIN32
        if (hasNonAsciiSpelling(libraries[index]) && !directory.empty())
        {
            const auto name = std::filesystem::path("__nsc_archive_" + std::to_string(index) + ".lib");
            const auto target = directory / name;
            std::error_code ec;
            std::filesystem::create_hard_link(libraries[index], target, ec);
            if (ec)
            {
                ec.clear();
                std::filesystem::copy_file(libraries[index], target, ec);
            }
            if (ec)
            {
                error = "could not stage Unicode linker input '" + utf8Path(libraries[index]) + "': " + ec.message();
                return false;
            }
            staged.push_back(name);
            continue;
        }
#else
        (void)directory;
        (void)error;
#endif
        staged.push_back(libraries[index]);
    }
    return true;
}

/// EN: Moves the response file into the private link directory under an ASCII name when its own path has a
///     character outside ASCII (a non-ASCII output name or temporary directory). `startLinkerProcess` then
///     passes it relative to that directory. Before, NSLink received '?' or ANSI bytes and either could not
///     open the file or stopped with status 0xC0000409 (T08-002-09m7c0g2b).
/// ES: Mueve el archivo de respuesta al directorio de enlace privado con un nombre ASCII cuando su propia ruta
///     tiene un caracter fuera de ASCII (nombre de salida o directorio temporal no ASCII). `startLinkerProcess`
///     lo pasa entonces relativo a ese directorio. Antes NSLink recibia '?' o bytes ANSI y no podia abrir el
///     archivo o se detenia con estado 0xC0000409 (T08-002-09m7c0g2b).
void placeResponseFile(const std::filesystem::path& directory, std::filesystem::path& responsePath)
{
    if (!directory.empty() && hasNonAsciiSpelling(responsePath))
    {
        responsePath = directory / "__nsc_link.rsp";
    }
}

/// EN: Returns how `/pdb:` names the PDB: its file name inside the link directory on Windows,
///     the full path where the portable launcher cannot choose a working directory.
/// ES: Devuelve como nombra `/pdb:` al PDB: su nombre de archivo dentro del directorio de enlace en
///     Windows, la ruta completa donde el lanzador portable no puede elegir directorio de trabajo.
std::filesystem::path linkerPdbSpelling(const std::filesystem::path& pdbPath)
{
#ifdef _WIN32
    return pdbPath.filename();
#else
    return pdbPath;
#endif
}

/// EN: How NSLink names the products of one link. `relocated` is set when some product path has a character
///     outside ASCII: NSLink opens the paths of its response file through the ANSI code page, so it wrote the
///     product under a mangled name (or stopped) and NSC then found nothing (T08-002-09m7c0g2b). A relocated
///     link writes ASCII names relative to the private link directory and `publishRelocatedProducts` moves
///     them to the requested paths. `pdbAltPath` is empty for `%_PDB%`; otherwise it is the UTF-8 file name of
///     the published PDB, so the RSDS record of the PE names the PDB the debugger will find next to it.
/// ES: Como nombra NSLink los productos de un enlace. `relocated` se activa cuando la ruta de algun producto
///     tiene un caracter fuera de ASCII: NSLink abre las rutas de su archivo de respuesta con la pagina ANSI,
///     asi que escribia el producto con un nombre alterado (o se detenia) y NSC no encontraba nada
///     (T08-002-09m7c0g2b). Un enlace reubicado escribe nombres ASCII relativos al directorio de enlace
///     privado y `publishRelocatedProducts` los mueve a las rutas pedidas. `pdbAltPath` queda vacio para
///     `%_PDB%`; si no, es el nombre UTF-8 del PDB publicado, para que el registro RSDS del PE nombre el PDB
///     que el depurador encontrara junto a el.
struct LinkerProductSpelling
{
    std::filesystem::path output;
    std::filesystem::path importLibrary;
    std::filesystem::path pdb;
    std::string pdbAltPath;
    bool relocated = false;
};

LinkerProductSpelling linkerProductSpelling(const std::filesystem::path& directory,
                                            const std::filesystem::path& outputPath,
                                            const std::filesystem::path& importLibraryPath,
                                            const std::filesystem::path& pdbPath)
{
    LinkerProductSpelling spelling{outputPath, importLibraryPath, linkerPdbSpelling(pdbPath), {}, false};
    if (directory.empty() ||
        !(hasNonAsciiSpelling(outputPath) || hasNonAsciiSpelling(importLibraryPath) || hasNonAsciiSpelling(pdbPath)))
    {
        return spelling;
    }
    spelling.relocated = true;
    spelling.output = asciiProductName(outputPath);
    if (!importLibraryPath.empty())
    {
        spelling.importLibrary = asciiProductName(importLibraryPath);
    }
    if (!pdbPath.empty())
    {
        spelling.pdb = asciiProductName(pdbPath);
        if (spelling.pdb != pdbPath.filename())
        {
            spelling.pdbAltPath = utf8Path(pdbPath.filename());
        }
    }
    return spelling;
}

/// EN: Appends the debug-information switches for `spelling`; nothing when the link has no PDB.
/// ES: Agrega los switches de informacion de depuracion de `spelling`; nada si el enlace no tiene PDB.
void appendPdbArguments(std::vector<std::string>& arguments, const LinkerProductSpelling& spelling)
{
    if (spelling.pdb.empty())
    {
        return;
    }
    arguments.push_back("/debug:full");
    // NSLink runs inside the private link directory and records this spelling in the PDB.
    // NSLink corre dentro del directorio de enlace privado y guarda esta escritura en el PDB.
    arguments.push_back(responsePathArgument("/pdb:", spelling.pdb));
    arguments.push_back(spelling.pdbAltPath.empty() ? std::string("/pdbaltpath:%_PDB%")
                                                    : "/pdbaltpath:\"" + spelling.pdbAltPath + "\"");
}

bool publishRelocatedProduct(const std::filesystem::path& written, const std::filesystem::path& target,
                             std::string& error)
{
    std::error_code filesystemError;
    std::filesystem::rename(written, target, filesystemError);
    if (filesystemError)
    {
        filesystemError.clear();
        std::filesystem::copy_file(written, target, std::filesystem::copy_options::overwrite_existing, filesystemError);
    }
    if (!filesystemError)
    {
        return true;
    }
    error = "could not publish the linked product '" + utf8Path(target) + "': " + filesystemError.message();
    return false;
}

/// EN: Moves the products of a relocated link from the link directory to the requested paths. Returns
///     `linked`, or false with `error`; a product the linker did not write stays missing so the usual
///     product verification reports it. The PDB is published by `finishStableLinkInputs`.
/// ES: Mueve los productos de un enlace reubicado del directorio de enlace a las rutas pedidas. Retorna
///     `linked`, o false con `error`; un producto que el enlazador no escribio sigue ausente para que la
///     verificacion habitual lo reporte. El PDB lo publica `finishStableLinkInputs`.
bool publishRelocatedProducts(const std::filesystem::path& directory, const LinkerProductSpelling& spelling,
                              const std::filesystem::path& outputPath, const std::filesystem::path& importLibraryPath,
                              bool linked, std::string& error)
{
    if (!linked || !spelling.relocated)
    {
        return linked;
    }
    const std::filesystem::path writtenOutput = directory / spelling.output;
    if (std::filesystem::is_regular_file(writtenOutput) && !publishRelocatedProduct(writtenOutput, outputPath, error))
    {
        return false;
    }
    if (importLibraryPath.empty())
    {
        return true;
    }
    const std::filesystem::path writtenLibrary = directory / spelling.importLibrary;
    return !std::filesystem::is_regular_file(writtenLibrary) ||
           publishRelocatedProduct(writtenLibrary, importLibraryPath, error);
}

/// EN: Publishes the PDB that NSLink wrote inside the link directory and removes the directory.
///     Parameters: `directory`, from `prepareStableLinkInputs`; `pdbPath`, the requested PDB or
///     empty; `linked`, whether NSLink succeeded. Returns: `linked`, or false with `error` when
///     the PDB cannot be moved to `pdbPath`. Side effects: renames (or copies) the PDB and removes
///     the directory unless NSC_KEEP_LINK_TEMPS is set.
///     Why: NSLink records its `/pdb:` spelling inside the PDB, so it receives the bare file name
///     relative to the link directory instead of the transactional staging path.
/// ES: Publica el PDB que NSLink escribio dentro del directorio de enlace y borra el directorio.
///     Parametros: `directory`, de `prepareStableLinkInputs`; `pdbPath`, el PDB pedido o vacio;
///     `linked`, si NSLink tuvo exito. Retorno: `linked`, o false con `error` cuando el PDB no se
///     puede mover a `pdbPath`. Efectos laterales: renombra (o copia) el PDB y borra el directorio
///     salvo con NSC_KEEP_LINK_TEMPS.
///     Motivo: NSLink guarda dentro del PDB lo que recibe en `/pdb:`, asi que recibe el nombre
///     simple relativo al directorio de enlace en lugar de la ruta de staging transaccional.
bool finishStableLinkInputs(const std::filesystem::path& directory, const std::filesystem::path& linkerPdb,
                            const std::filesystem::path& pdbPath, bool linked, std::string& error)
{
    if (directory.empty())
    {
        return linked;
    }
    std::error_code filesystemError;
    if (linked && !pdbPath.empty())
    {
        const std::filesystem::path written = directory / linkerPdb;
        std::filesystem::rename(written, pdbPath, filesystemError);
        if (filesystemError)
        {
            filesystemError.clear();
            std::filesystem::copy_file(written, pdbPath, std::filesystem::copy_options::overwrite_existing,
                                       filesystemError);
        }
        if (filesystemError)
        {
            error = "could not publish the linked PDB '" + utf8Path(pdbPath) + "': " + filesystemError.message();
            linked = false;
        }
    }
    std::error_code cleanupError;
    if (!keepLinkTemporaries())
    {
        std::filesystem::remove_all(directory, cleanupError);
    }
    return linked;
}
} // namespace

bool LldLinker::createStaticLibrary(std::span<const std::filesystem::path> objectFiles,
                                    const std::filesystem::path& outputPath, std::string& error) const
{
    error.clear();
    std::filesystem::path librarianPath;
    if (!validateStaticLibraryRequest(objectFiles, outputPath, executablePath_, librarianPath, error))
    {
        return false;
    }
    std::filesystem::path responsePath = outputPath;
    std::filesystem::path logPath = outputPath;
    responsePath += ".lib.rsp";
    logPath += ".lib.log";
    std::vector<std::string> arguments = {"/machine:x64", responsePathArgument("/out:", outputPath)};
    const std::filesystem::path workingDirectory = staticLibraryWorkingDirectory(outputPath, objectFiles);
    appendStaticLibraryObjects(arguments, objectFiles, workingDirectory);
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return false;
    }
    std::error_code cleanupError;
    std::filesystem::remove(outputPath, cleanupError);
    LldLinker librarian(librarianPath);
    const bool success = librarian.runResponseFile(responsePath, logPath, error, false, workingDirectory);
    cleanupLinkerTemporaries(responsePath, logPath, cleanupError);
    if (!success)
    {
        std::filesystem::remove(outputPath, cleanupError);
        return false;
    }
    if (!std::filesystem::is_regular_file(outputPath))
    {
        error = "llvm-lib reported success but did not create the requested static library";
        return false;
    }
    return true;
}

namespace
{
bool validateDynamicLibraryRequest(std::span<const std::filesystem::path> objectFiles,
                                   std::span<const std::filesystem::path> importLibraries,
                                   std::span<const std::string> exportSymbols, const std::filesystem::path& outputPath,
                                   const std::filesystem::path& importLibraryPath, const std::filesystem::path& pdbPath,
                                   std::string& error)
{
    if (!validateObjectFiles(objectFiles, "DLL linking", error) ||
        !validateLibraries(importLibraries, "DLL linking", error))
    {
        return false;
    }
    if (outputPath.empty() || importLibraryPath.empty() || containsQuote(outputPath) ||
        containsQuote(importLibraryPath) || (!pdbPath.empty() && containsQuote(pdbPath)))
    {
        error = "DLL or import-library output path is empty or contains an unsupported quote character";
        return false;
    }
    for (const std::string& symbol : exportSymbols)
    {
        if (symbol.empty() || symbol.find_first_of("\r\n\"") != std::string::npos)
        {
            error = "DLL export symbol contains unsupported characters";
            return false;
        }
    }
    return true;
}

std::vector<std::string> dynamicLibraryArguments(std::span<const std::filesystem::path> objectFiles,
                                                 std::span<const std::filesystem::path> importLibraries,
                                                 std::span<const std::string> exportSymbols,
                                                 const LinkerProductSpelling& spelling, bool removeUnreferencedSections,
                                                 bool lldLink)
{
    std::vector<std::string> arguments = {
        "/dll",         "/noentry",  "/nodefaultlib",  "/machine:x64",
        "/dynamicbase", "/nxcompat", "/highentropyva", responsePathArgument("/out:", spelling.output)};
    if (removeUnreferencedSections)
    {
        arguments.push_back("/opt:ref");
    }
    // When a /noentry DLL links msvcrt.lib (for static /MD C++ libraries such as ImGui calling atexit),
    // msvcrt.lib(utility.obj) references the 11 CRT init/term symbols whose weak aliases normally live in
    // msvcrt.lib(dll_dllmain.obj). Because /noentry never pulls dll_dllmain.obj, supply the same /MD
    // stub aliases to lld-link so utility.obj resolves against msvcrt.lib's own __scrt_stub_for_* stubs.
    if (lldLink)
    {
        bool linksMsvcrt = false;
        for (const std::filesystem::path& path : importLibraries)
        {
            std::string name = path.filename().string();
            for (char& ch : name)
            {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            if (name == "msvcrt.lib" || name == "msvcrtd.lib")
            {
                linksMsvcrt = true;
                break;
            }
        }
        if (linksMsvcrt)
        {
            static constexpr const char* kMsvcrtStubAliases[] = {
                "/alternatename:__acrt_initialize=__scrt_stub_for_acrt_initialize",
                "/alternatename:__acrt_uninitialize=__scrt_stub_for_acrt_uninitialize",
                "/alternatename:__acrt_uninitialize_critical=__scrt_stub_for_acrt_uninitialize_critical",
                "/alternatename:__acrt_thread_attach=__scrt_stub_for_acrt_thread_attach",
                "/alternatename:__acrt_thread_detach=__scrt_stub_for_acrt_thread_detach",
                "/alternatename:__vcrt_initialize=__scrt_stub_for_acrt_initialize",
                "/alternatename:__vcrt_uninitialize=__scrt_stub_for_acrt_uninitialize",
                "/alternatename:__vcrt_uninitialize_critical=__scrt_stub_for_acrt_uninitialize_critical",
                "/alternatename:__vcrt_thread_attach=__scrt_stub_for_acrt_thread_attach",
                "/alternatename:__vcrt_thread_detach=__scrt_stub_for_acrt_thread_detach",
                "/alternatename:_is_c_termination_complete=__scrt_stub_for_is_c_termination_complete",
            };
            for (const char* alias : kMsvcrtStubAliases)
            {
                arguments.emplace_back(alias);
            }
        }
    }
    // NSLink ya fija TimeDateStamp=0 y deliberadamente rechaza switches desconocidos. /Brepro
    // sólo pertenece a lld-link; allí elimina el reloj de pared sin reescribir el PE después.
    appendPdbArguments(arguments, spelling);
    if (!exportSymbols.empty())
    {
        arguments.push_back(responsePathArgument("/implib:", spelling.importLibrary));
    }
    for (const std::string& symbol : exportSymbols)
    {
        arguments.push_back("/export:" + symbol);
    }
    for (const std::filesystem::path& path : objectFiles)
    {
        arguments.push_back(responseFileArgument(path));
    }
    for (const std::filesystem::path& path : importLibraries)
    {
        arguments.push_back(responseFileArgument(path));
    }
    return arguments;
}

void removeDynamicLibraryOutputs(const std::filesystem::path& outputPath,
                                 const std::filesystem::path& importLibraryPath, const std::filesystem::path& pdbPath,
                                 std::error_code& cleanupError)
{
    std::filesystem::remove(outputPath, cleanupError);
    std::filesystem::remove(importLibraryPath, cleanupError);
    if (!pdbPath.empty())
    {
        std::filesystem::remove(pdbPath, cleanupError);
    }
}

bool verifyDynamicLibraryProducts(const LldLinker& linker, std::span<const std::filesystem::path> objectFiles,
                                  std::span<const std::string> exportSymbols, const std::filesystem::path& outputPath,
                                  const std::filesystem::path& importLibraryPath, const std::filesystem::path& pdbPath,
                                  std::string& error)
{
    std::error_code cleanupError;
    if (!std::filesystem::is_regular_file(outputPath))
    {
        error = linkerProductName(linker.executablePath()) + " reported success but did not create the requested DLL";
        removeDynamicLibraryOutputs(outputPath, importLibraryPath, pdbPath, cleanupError);
        return false;
    }
    if (!pdbPath.empty() && !std::filesystem::is_regular_file(pdbPath))
    {
        error =
            linkerProductName(linker.executablePath()) + " reported success but did not create the requested DLL PDB";
        removeDynamicLibraryOutputs(outputPath, importLibraryPath, pdbPath, cleanupError);
        return false;
    }
    if (exportSymbols.empty())
    {
        // With no exported PE symbols there is no import library for the linker to
        // synthesize. LibraryReference still needs a validated COFF companion for
        // the NSMETA-only product, so archive one producer object without inventing
        // an import thunk or a callable export.
        const std::span<const std::filesystem::path> companionObject = objectFiles.first(1);
        if (linker.createStaticLibrary(companionObject, importLibraryPath, error))
        {
            return true;
        }
        std::filesystem::remove(outputPath, cleanupError);
        if (!pdbPath.empty())
        {
            std::filesystem::remove(pdbPath, cleanupError);
        }
        return false;
    }
    if (std::filesystem::is_regular_file(importLibraryPath))
    {
        return true;
    }
    error = linkerProductName(linker.executablePath()) +
            " reported success but did not create the requested import library";
    std::filesystem::remove(outputPath, cleanupError);
    if (!pdbPath.empty())
    {
        std::filesystem::remove(pdbPath, cleanupError);
    }
    return false;
}
} // namespace

bool LldLinker::linkDynamicLibrary(std::span<const std::filesystem::path> objectFiles,
                                   std::span<const std::filesystem::path> importLibraries,
                                   std::span<const std::string> exportSymbols, const std::filesystem::path& outputPath,
                                   const std::filesystem::path& importLibraryPath, const std::filesystem::path& pdbPath,
                                   std::string& error) const
{
    error.clear();
    if (!validateDynamicLibraryRequest(objectFiles, importLibraries, exportSymbols, outputPath, importLibraryPath,
                                       pdbPath, error))
    {
        return false;
    }
    // EN: NSLink opens the paths of its response file through the ANSI code page. A DLL whose name is not ASCII
    //     is linked under an ASCII name and published under the requested one; the export directory keeps the
    //     ASCII name, and the builder replaces the import library with the Unicode loader (T08-D01), because
    //     the Windows loader cannot import such a name. lld-link reads UTF-8 and links under the real name.
    // ES: NSLink abre las rutas de su archivo de respuesta con la pagina ANSI. Una DLL cuyo nombre no es ASCII
    //     se enlaza con un nombre ASCII y se publica con el pedido; el directorio de exportaciones conserva el
    //     nombre ASCII, y el constructor sustituye la biblioteca de importacion por la cargadora Unicode
    //     (T08-D01), porque el cargador de Windows no puede importar ese nombre. lld-link lee UTF-8 y enlaza
    //     con el nombre real.
    const bool nsLink = isNsLinkExecutable(executablePath_);
    std::filesystem::path responsePath = outputPath;
    std::filesystem::path logPath = outputPath;
    responsePath += ".dll.rsp";
    logPath += ".dll.log";
    std::filesystem::path linkDirectory;
    std::vector<std::filesystem::path> stableObjects;
    if (!prepareStableLinkInputs(outputPath, objectFiles, linkDirectory, stableObjects, error))
    {
        return false;
    }
    const std::filesystem::path nsLinkDirectory = nsLink ? linkDirectory : std::filesystem::path();
    placeResponseFile(nsLinkDirectory, responsePath);
    std::vector<std::filesystem::path> stableLibraries;
    if (!stageUnicodeLinkLibraries(linkDirectory, importLibraries, stableLibraries, error))
    {
        return finishStableLinkInputs(linkDirectory, {}, {}, false, error);
    }
    const LinkerProductSpelling spelling =
        linkerProductSpelling(nsLinkDirectory, outputPath, importLibraryPath, pdbPath);
    const std::vector<std::string> arguments = dynamicLibraryArguments(stableObjects, stableLibraries, exportSymbols,
                                                                       spelling, removeUnreferencedSections_, !nsLink);
    std::error_code cleanupError;
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return finishStableLinkInputs(linkDirectory, {}, {}, false, error);
    }
    removeDynamicLibraryOutputs(outputPath, importLibraryPath, pdbPath, cleanupError);
    bool success = runResponseFile(responsePath, logPath, error, false, linkDirectory);
    success = publishRelocatedProducts(linkDirectory, spelling, outputPath, importLibraryPath, success, error);
    success = finishStableLinkInputs(linkDirectory, spelling.pdb, pdbPath, success, error);
    cleanupLinkerTemporaries(responsePath, logPath, cleanupError);
    if (!success)
    {
        removeDynamicLibraryOutputs(outputPath, importLibraryPath, pdbPath, cleanupError);
        return false;
    }
    return verifyDynamicLibraryProducts(*this, objectFiles, exportSymbols, outputPath, importLibraryPath, pdbPath,
                                        error);
}

namespace
{
bool validateExecutableRequest(std::span<const std::filesystem::path> objectFiles,
                               std::span<const std::filesystem::path> importLibraries,
                               const std::filesystem::path& outputPath, const std::filesystem::path& pdbPath,
                               std::string& error)
{
    if (!validateObjectFiles(objectFiles, "PE linking", error) ||
        !validateLibraries(importLibraries, "PE linking", error))
    {
        return false;
    }
    if (outputPath.empty() || containsQuote(outputPath))
    {
        error = "PE output path is empty or contains an unsupported quote character";
        return false;
    }
    if (pdbPath.empty() || !containsQuote(pdbPath))
    {
        return true;
    }
    error = "PDB output path contains an unsupported quote character";
    return false;
}

std::vector<std::string> executableArguments(std::span<const std::filesystem::path> objectFiles,
                                             std::span<const std::filesystem::path> importLibraries,
                                             const LinkerProductSpelling& spelling,
                                             WindowsExecutableSubsystem subsystem, bool removeUnreferencedSections,
                                             std::string_view entrySymbol)
{
    std::vector<std::string> arguments = {"/nodefaultlib",
                                          "/entry:" + std::string(entrySymbol),
                                          subsystem == WindowsExecutableSubsystem::Windows ? "/subsystem:windows"
                                                                                           : "/subsystem:console",
                                          "/machine:x64",
                                          "/dynamicbase",
                                          "/nxcompat",
                                          "/highentropyva",
                                          responsePathArgument("/out:", spelling.output)};
    if (removeUnreferencedSections)
    {
        arguments.push_back("/opt:ref");
    }
    appendPdbArguments(arguments, spelling);
    for (const std::filesystem::path& path : objectFiles)
    {
        arguments.push_back(responseFileArgument(path));
    }
    for (const std::filesystem::path& path : importLibraries)
    {
        arguments.push_back(responseFileArgument(path));
    }
    return arguments;
}

void removeExecutableOutputs(const std::filesystem::path& outputPath, const std::filesystem::path& pdbPath,
                             std::error_code& cleanupError)
{
    std::filesystem::remove(outputPath, cleanupError);
    if (!pdbPath.empty())
    {
        std::filesystem::remove(pdbPath, cleanupError);
    }
}

bool verifyExecutableProducts(const std::filesystem::path& executable, const std::filesystem::path& outputPath,
                              const std::filesystem::path& pdbPath, std::string& error)
{
    if (!std::filesystem::is_regular_file(outputPath))
    {
        error = linkerProductName(executable) + " reported success but did not create the requested PE executable";
        return false;
    }
    if (pdbPath.empty() || std::filesystem::is_regular_file(pdbPath))
    {
        return true;
    }
    std::error_code cleanupError;
    std::filesystem::remove(outputPath, cleanupError);
    error = linkerProductName(executable) + " reported success but did not create the requested PDB";
    return false;
}
} // namespace

bool LldLinker::linkExecutable(std::span<const std::filesystem::path> objectFiles,
                               std::span<const std::filesystem::path> importLibraries,
                               const std::filesystem::path& outputPath, WindowsExecutableSubsystem subsystem,
                               std::string& error) const
{
    return linkExecutable(objectFiles, importLibraries, outputPath, subsystem, {}, error);
}

bool LldLinker::linkExecutable(std::span<const std::filesystem::path> objectFiles,
                               std::span<const std::filesystem::path> importLibraries,
                               const std::filesystem::path& outputPath, WindowsExecutableSubsystem subsystem,
                               const std::filesystem::path& pdbPath, std::string& error) const
{
    error.clear();
    if (!validateExecutableRequest(objectFiles, importLibraries, outputPath, pdbPath, error))
    {
        return false;
    }
    std::filesystem::path responsePath = outputPath;
    std::filesystem::path logPath = outputPath;
    responsePath += ".link.rsp";
    logPath += ".link.log";
    std::filesystem::path linkDirectory;
    std::vector<std::filesystem::path> stableObjects;
    if (!prepareStableLinkInputs(outputPath, objectFiles, linkDirectory, stableObjects, error))
    {
        return false;
    }
    // EN: Only NSLink needs ASCII spellings; lld-link reads UTF-8 (T08-002-09m7c0g2b).
    // ES: Solo NSLink necesita nombres ASCII; lld-link lee UTF-8 (T08-002-09m7c0g2b).
    const std::filesystem::path nsLinkDirectory =
        isNsLinkExecutable(executablePath_) ? linkDirectory : std::filesystem::path();
    placeResponseFile(nsLinkDirectory, responsePath);
    std::vector<std::filesystem::path> stableLibraries;
    if (!stageUnicodeLinkLibraries(linkDirectory, importLibraries, stableLibraries, error))
    {
        return finishStableLinkInputs(linkDirectory, {}, {}, false, error);
    }
    const LinkerProductSpelling spelling = linkerProductSpelling(nsLinkDirectory, outputPath, {}, pdbPath);
    const std::vector<std::string> arguments = executableArguments(stableObjects, stableLibraries, spelling, subsystem,
                                                                   removeUnreferencedSections_, entrySymbol_);
    std::error_code cleanupError;
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return finishStableLinkInputs(linkDirectory, {}, {}, false, error);
    }
    removeExecutableOutputs(outputPath, pdbPath, cleanupError);
    bool success = runResponseFile(responsePath, logPath, error, false, linkDirectory);
    success = publishRelocatedProducts(linkDirectory, spelling, outputPath, {}, success, error);
    success = finishStableLinkInputs(linkDirectory, spelling.pdb, pdbPath, success, error);
    cleanupLinkerTemporaries(responsePath, logPath, cleanupError);
    if (!success)
    {
        removeExecutableOutputs(outputPath, pdbPath, cleanupError);
        return false;
    }
    return verifyExecutableProducts(executablePath_, outputPath, pdbPath, error);
}

bool LldLinker::validateAddressSanitizerRuntime(const std::filesystem::path& clang,
                                                const std::filesystem::path& runtime, std::string& error)
{
    error.clear();
    if (!std::filesystem::is_regular_file(clang) || !std::filesystem::is_regular_file(runtime))
    {
        error = "AddressSanitizer requires existing Clang and runtime files";
        return false;
    }
    auto temp = ScopedTemporaryDirectory::create("nsc-asan-runtime-", "ASan runtime", {}, error);
    if (temp == nullptr)
    {
        return false;
    }
    const auto responsePath = temp->path() / "query.rsp";
    const auto logPath = temp->path() / "query.log";
    const std::vector<std::string> arguments = {"--target=x86_64-pc-windows-msvc",
                                                "-print-file-name=clang_rt.asan_dynamic-x86_64.dll"};
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return false;
    }
    const LldLinker clangDriver(clang);
    if (!clangDriver.runResponseFile(responsePath, logPath, error))
    {
        return false;
    }
    const std::string reported = trimTrailingWhitespace(readText(logPath));
    const std::filesystem::path expected(std::u8string(reported.begin(), reported.end()));
    if (!expected.is_absolute() || !std::filesystem::is_regular_file(expected))
    {
        error = "Clang could not locate its AddressSanitizer runtime DLL";
        return false;
    }
    basic::Sha256Digest expectedHash{}, actualHash{};
    std::uintmax_t expectedSize = 0, actualSize = 0;
    if (!basic::sha256File(expected, expectedHash, expectedSize, error) ||
        !basic::sha256File(runtime, actualHash, actualSize, error))
    {
        return false;
    }
    if (expectedSize == actualSize && expectedHash == actualHash)
    {
        return true;
    }
    error = "AddressSanitizer runtime does not match the DLL supplied by the selected Clang";
    return false;
}

bool LldLinker::adaptAddressSanitizerRuntime(const std::filesystem::path& input, const std::filesystem::path& output,
                                             std::string& error)
{
    error.clear();
    if (input == output || containsQuote(input) || containsQuote(output) || !std::filesystem::is_regular_file(input))
    {
        error = "AddressSanitizer runtime adaptation requires distinct valid input and output paths";
        return false;
    }
#ifdef _WIN32
    const DWORD pathSize = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::vector<wchar_t> searchPath(pathSize);
    const DWORD pathLength = pathSize == 0 ? 0 : GetEnvironmentVariableW(L"PATH", searchPath.data(), pathSize);
    if (pathLength == 0 || pathLength >= pathSize)
    {
        error = "AddressSanitizer runtime adaptation requires llvm-objcopy.exe in PATH";
        return false;
    }
    const DWORD size = SearchPathW(searchPath.data(), L"llvm-objcopy.exe", nullptr, 0, nullptr, nullptr);
    if (size == 0)
    {
        error = "AddressSanitizer runtime adaptation requires llvm-objcopy.exe in PATH";
        return false;
    }
    std::vector<wchar_t> resolved(size);
    const DWORD length = SearchPathW(searchPath.data(), L"llvm-objcopy.exe", nullptr, size, resolved.data(), nullptr);
    if (length == 0 || length >= size)
    {
        error = "could not resolve llvm-objcopy.exe for AddressSanitizer runtime adaptation";
        return false;
    }
    const LldLinker objcopy(std::filesystem::path(resolved.data()));
#else
    const LldLinker objcopy(std::filesystem::path("llvm-objcopy"));
#endif
    std::filesystem::path responsePath = output;
    std::filesystem::path logPath = output;
    responsePath += ".rsp";
    logPath += ".log";
    const std::vector<std::string> arguments = {
        "--redefine-sym=HeapAlloc=nsc_asan_heap_alloc", "--redefine-sym=HeapReAlloc=nsc_asan_heap_realloc",
        "--redefine-sym=HeapFree=nsc_asan_heap_free", responseFileArgument(input), responseFileArgument(output)};
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return false;
    }
    const bool success = objcopy.runResponseFile(responsePath, logPath, error);
    std::error_code cleanupError;
    cleanupLinkerTemporaries(responsePath, logPath, cleanupError);
    if (!success)
    {
        return false;
    }
    if (!std::filesystem::is_regular_file(output))
    {
        error = "llvm-objcopy did not produce the AddressSanitizer runtime copy";
        return false;
    }
    return true;
}

bool LldLinker::linkAddressSanitizedExecutable(const std::filesystem::path& clang,
                                               std::span<const std::filesystem::path> objectFiles,
                                               std::span<const std::filesystem::path> libraries,
                                               const std::filesystem::path& outputPath, std::string& error)
{
    error.clear();
    if (clang.empty() || containsQuote(clang) || !std::filesystem::is_regular_file(clang))
    {
        error = "AddressSanitizer requires a valid Clang executable path";
        return false;
    }
    if (!validateExecutableRequest(objectFiles, libraries, outputPath, {}, error))
    {
        return false;
    }
    std::filesystem::path responsePath = outputPath;
    std::filesystem::path logPath = outputPath;
    responsePath += ".asan-link.rsp";
    logPath += ".asan-link.log";
    std::vector<std::string> arguments = {"--target=x86_64-pc-windows-msvc", "-fuse-ld=lld", "-fsanitize=address"};
    for (const auto& object : objectFiles)
    {
        arguments.push_back(responseFileArgument(object));
    }
    for (const auto& library : libraries)
    {
        arguments.push_back(responseFileArgument(library));
    }
    arguments.push_back("-o");
    arguments.push_back(responseFileArgument(outputPath));
    if (!writeResponseFile(responsePath, arguments, error))
    {
        return false;
    }
    std::error_code cleanupError;
    removeExecutableOutputs(outputPath, {}, cleanupError);
    const LldLinker clangDriver(clang);
    const bool success = clangDriver.runResponseFile(responsePath, logPath, error);
    cleanupLinkerTemporaries(responsePath, logPath, cleanupError);
    if (!success)
    {
        removeExecutableOutputs(outputPath, {}, cleanupError);
        return false;
    }
    return verifyExecutableProducts(clang, outputPath, {}, error);
}
} // namespace nativesharp::linker

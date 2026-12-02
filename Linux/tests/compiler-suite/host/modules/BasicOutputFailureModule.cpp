#include "nsc_suite/TestRegistry.h"

#include "nativesharp/Basic/ArtifactTransaction.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#else
// Linux (S1-12): the Linux product has no Win32 error classifier (classifyWindowsOutputError); its outputs fail
// through std::filesystem error codes. TB-BAS-041..047 classify Win32 error codes and are n/a; TB-BAS-048 (the
// stable name fallback) runs.
#include "../support/LinuxNotApplicableCase.h"
#endif

#include <array>
#include <string>
#include <string_view>
#include <utility>

namespace nsc::suite
{
namespace
{
using nativesharp::basic::OutputFailureKind;

void addCase(TestRegistry& registry, std::string id, TestFunction function)
{
    registry.add(TestCase{
        std::move(id),
        "CB-BAS-010",
        "Host.Basic",
        "unit",
        "PR",
        {"basic", "windows", "output-failure"},
        std::move(function),
    });
}

#if defined(_WIN32)
template<std::size_t Size>
void expectClassification(
    TestContext& context,
    const std::array<unsigned long, Size>& codes,
    OutputFailureKind expected,
    std::string_view expectedName,
    std::string_view description)
{
    for (const unsigned long code : codes)
    {
        const OutputFailureKind actual = nativesharp::basic::classifyWindowsOutputError(code);
        context.expect(actual == expected, std::string(description) + " must use the expected category");
        context.expect(
            nativesharp::basic::outputFailureKindName(actual) == expectedName,
            std::string(description) + " must use the expected stable name");
    }
}
#else
void addNotApplicableCase(TestRegistry& registry, const char* id)
{
    addCase(registry, id, linux_support::notApplicableCase(id,
        "classifies Win32 error codes (classifyWindowsOutputError), which the Linux product does not have; "
        "Linux destination: the std::filesystem error messages of ArtifactTransaction"));
}
#endif
}

void registerBasicOutputFailureModule(TestRegistry& registry)
{
#if defined(_WIN32)
    addCase(registry, "TB-BAS-041", [](TestContext& context) {
        expectClassification(
            context,
            std::array{static_cast<unsigned long>(ERROR_SUCCESS)},
            OutputFailureKind::None,
            "none",
            "successful Win32 result");
    });
    addCase(registry, "TB-BAS-042", [](TestContext& context) {
        expectClassification(
            context,
            std::array{
                static_cast<unsigned long>(ERROR_FILENAME_EXCED_RANGE),
                static_cast<unsigned long>(ERROR_BUFFER_OVERFLOW),
            },
            OutputFailureKind::PathLimit,
            "path-limit",
            "Win32 path limit result");
    });
    addCase(registry, "TB-BAS-043", [](TestContext& context) {
        expectClassification(
            context,
            std::array{
                static_cast<unsigned long>(ERROR_FILE_NOT_FOUND),
                static_cast<unsigned long>(ERROR_PATH_NOT_FOUND),
                static_cast<unsigned long>(ERROR_INVALID_DRIVE),
                static_cast<unsigned long>(ERROR_DIRECTORY),
            },
            OutputFailureKind::MissingComponent,
            "missing-component",
            "Win32 missing component result");
    });
    addCase(registry, "TB-BAS-044", [](TestContext& context) {
        expectClassification(
            context,
            std::array{
                static_cast<unsigned long>(ERROR_ACCESS_DENIED),
                static_cast<unsigned long>(ERROR_PRIVILEGE_NOT_HELD),
                static_cast<unsigned long>(ERROR_WRITE_PROTECT),
            },
            OutputFailureKind::PermissionDenied,
            "permission-denied",
            "Win32 permission result");
    });
    addCase(registry, "TB-BAS-045", [](TestContext& context) {
        expectClassification(
            context,
            std::array{
                static_cast<unsigned long>(ERROR_SHARING_VIOLATION),
                static_cast<unsigned long>(ERROR_LOCK_VIOLATION),
                static_cast<unsigned long>(ERROR_USER_MAPPED_FILE),
            },
            OutputFailureKind::FileLocked,
            "file-locked",
            "Win32 file lock result");
    });
    addCase(registry, "TB-BAS-046", [](TestContext& context) {
        expectClassification(
            context,
            std::array{
                static_cast<unsigned long>(ERROR_DISK_FULL),
                static_cast<unsigned long>(ERROR_HANDLE_DISK_FULL),
            },
            OutputFailureKind::InsufficientSpace,
            "insufficient-space",
            "Win32 insufficient space result");
    });
    addCase(registry, "TB-BAS-047", [](TestContext& context) {
        expectClassification(
            context,
            std::array{0xdeadbeefUL},
            OutputFailureKind::IoError,
            "io-error",
            "unclassified Win32 result");
    });
#else
    for (const char* id : {"TB-BAS-041", "TB-BAS-042", "TB-BAS-043", "TB-BAS-044", "TB-BAS-045", "TB-BAS-046",
             "TB-BAS-047"})
    {
        addNotApplicableCase(registry, id);
    }
#endif
    addCase(registry, "TB-BAS-048", [](TestContext& context) {
        const auto invalid = static_cast<OutputFailureKind>(0xff);
        context.expect(
            nativesharp::basic::outputFailureKindName(invalid) == "io-error",
            "invalid output failure kind must use the io-error fallback name");
    });
}
}

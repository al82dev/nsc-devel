#include "nativesharp/Diagnostics/DiagnosticEngine.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

namespace nativesharp::diagnostics
{
namespace
{
// EL1: the process-wide limit set by --error-limit (kDefaultErrorLimit when not given).
std::atomic<std::size_t> processErrorLimit{DiagnosticEngine::kDefaultErrorLimit};
} // namespace

void DiagnosticEngine::setProcessErrorLimit(std::size_t errorLimit) noexcept
{
    processErrorLimit.store(errorLimit == 0 ? std::numeric_limits<std::size_t>::max() : errorLimit);
}

DiagnosticEngine::DiagnosticEngine(std::size_t errorLimit) noexcept
    : errorLimit_(errorLimit == kDefaultErrorLimit ? processErrorLimit.load()
                  : errorLimit == 0                ? 1
                                                   : errorLimit)
{
}

void DiagnosticEngine::report(DiagnosticId id, DiagnosticSeverity severity, SourceLocation location,
                              std::string message)
{
    if (suppress(severity))
    {
        return;
    }

    diagnostics_.emplace_back(id, severity, location, std::nullopt, std::move(message));

    if (severity == DiagnosticSeverity::Error)
    {
        ++errorCount_;
        errorLimitReached_ = errorCount_ >= errorLimit_;
    }
    else if (severity == DiagnosticSeverity::Warning)
    {
        ++warningCount_;
    }
    else if (severity == DiagnosticSeverity::Lint)
    {
        ++lintCount_;
    }
}

void DiagnosticEngine::report(DiagnosticId id, DiagnosticSeverity severity, SourceRange range, std::string message)
{
    if (suppress(severity))
    {
        return;
    }

    diagnostics_.emplace_back(id, severity, range.begin(), range, std::move(message));

    if (severity == DiagnosticSeverity::Error)
    {
        ++errorCount_;
        errorLimitReached_ = errorCount_ >= errorLimit_;
    }
    else if (severity == DiagnosticSeverity::Warning)
    {
        ++warningCount_;
    }
    else if (severity == DiagnosticSeverity::Lint)
    {
        ++lintCount_;
    }
}

void DiagnosticEngine::reportStructured(DiagnosticId id, DiagnosticSeverity severity, SourceRange primaryRange,
                                        std::string message, std::vector<DiagnosticLabel> secondaryLabels,
                                        std::vector<std::string> notes,
                                        std::optional<ExternalSourceLocation> externalLocation)
{
    if (suppress(severity))
    {
        return;
    }
    diagnostics_.emplace_back(id, severity, primaryRange.begin(), primaryRange, std::move(message),
                              std::move(secondaryLabels), std::move(notes), std::move(externalLocation));
    if (severity == DiagnosticSeverity::Error)
    {
        ++errorCount_;
        errorLimitReached_ = errorCount_ >= errorLimit_;
    }
    else if (severity == DiagnosticSeverity::Warning)
    {
        ++warningCount_;
    }
    else if (severity == DiagnosticSeverity::Lint)
    {
        ++lintCount_;
    }
}

const std::vector<Diagnostic>& DiagnosticEngine::diagnostics() const noexcept
{
    return diagnostics_;
}

std::size_t DiagnosticEngine::errorCount() const noexcept
{
    return errorCount_;
}

std::size_t DiagnosticEngine::warningCount() const noexcept
{
    return warningCount_;
}

std::size_t DiagnosticEngine::lintCount() const noexcept
{
    return lintCount_;
}

void DiagnosticEngine::append(const Diagnostic& diagnostic)
{
    if (!diagnostic.secondaryLabels().empty() || !diagnostic.notes().empty() || diagnostic.externalLocation())
    {
        const SourceRange primary =
            diagnostic.range().value_or(SourceRange(diagnostic.location(), diagnostic.location()));
        reportStructured(diagnostic.id(), diagnostic.severity(), primary, diagnostic.message(),
                         diagnostic.secondaryLabels(), diagnostic.notes(), diagnostic.externalLocation());
        return;
    }
    if (diagnostic.range().has_value())
    {
        report(diagnostic.id(), diagnostic.severity(), *diagnostic.range(), diagnostic.message());
        return;
    }
    report(diagnostic.id(), diagnostic.severity(), diagnostic.location(), diagnostic.message());
}

void DiagnosticEngine::mergeDeterministically(std::span<const DiagnosticEngine> shards)
{
    struct Entry final
    {
        const Diagnostic* diagnostic = nullptr;
    };

    std::vector<Entry> entries;
    std::size_t suppressedByShards = 0;
    for (const DiagnosticEngine& shard : shards)
    {
        entries.reserve(entries.size() + shard.diagnostics().size());
        for (const Diagnostic& diagnostic : shard.diagnostics())
        {
            entries.push_back({&diagnostic});
        }
        suppressedByShards += shard.suppressedDiagnosticCount();
    }

    const auto severityOrder = [](DiagnosticSeverity severity) noexcept
    {
        switch (severity)
        {
        case DiagnosticSeverity::Error:
            return 0;
        case DiagnosticSeverity::Warning:
            return 1;
        case DiagnosticSeverity::Lint:
            return 2;
        case DiagnosticSeverity::Note:
            return 3;
        }
        return 3;
    };
    const auto externalKey = [](const Diagnostic& diagnostic)
    {
        const auto& location = diagnostic.externalLocation();
        return std::tuple(location.has_value(), location ? location->file : std::filesystem::path{},
                          location ? location->line : 0U, location ? location->column : 0U);
    };
    std::sort(entries.begin(), entries.end(),
              [&](const Entry& left, const Entry& right)
              {
                  const Diagnostic& a = *left.diagnostic;
                  const Diagnostic& b = *right.diagnostic;
                  const std::uint32_t aFile = a.location().fileId().value();
                  const std::uint32_t bFile = b.location().fileId().value();
                  const std::uint32_t aEnd = a.range().has_value() ? a.range()->end().offset() : a.location().offset();
                  const std::uint32_t bEnd = b.range().has_value() ? b.range()->end().offset() : b.location().offset();
                  return std::tuple(a.location().isValid() ? 0 : 1, aFile, a.location().offset(), aEnd,
                                    severityOrder(a.severity()), static_cast<int>(a.id()),
                                    std::string_view(a.message()), externalKey(a)) <
                         std::tuple(b.location().isValid() ? 0 : 1, bFile, b.location().offset(), bEnd,
                                    severityOrder(b.severity()), static_cast<int>(b.id()),
                                    std::string_view(b.message()), externalKey(b));
              });
    for (const Entry& entry : entries)
    {
        append(*entry.diagnostic);
    }
    suppressedDiagnosticCount_ += suppressedByShards;
}

std::size_t DiagnosticEngine::errorLimit() const noexcept
{
    return errorLimit_;
}

bool DiagnosticEngine::errorLimitReached() const noexcept
{
    return errorLimitReached_;
}

std::size_t DiagnosticEngine::suppressedDiagnosticCount() const noexcept
{
    return suppressedDiagnosticCount_;
}

bool DiagnosticEngine::hasErrors() const noexcept
{
    return errorCount_ != 0;
}

void DiagnosticEngine::clear()
{
    diagnostics_.clear();
    errorCount_ = 0;
    warningCount_ = 0;
    lintCount_ = 0;
    suppressedDiagnosticCount_ = 0;
    errorLimitReached_ = false;
}

bool DiagnosticEngine::suppress(DiagnosticSeverity) noexcept
{
    if (!errorLimitReached_)
    {
        return false;
    }

    ++suppressedDiagnosticCount_;
    return true;
}
} // namespace nativesharp::diagnostics

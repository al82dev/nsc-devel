#pragma once

#include "nativesharp/Basic/SourceLocation.h"
#include "nativesharp/Basic/SourceRange.h"
#include "nativesharp/Diagnostics/Diagnostic.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"

#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::diagnostics
{
class DiagnosticEngine final
{
public:
    static constexpr std::size_t kDefaultErrorLimit = std::numeric_limits<std::size_t>::max();

    explicit DiagnosticEngine(std::size_t errorLimit = kDefaultErrorLimit) noexcept;
    // EL1: `--error-limit=N` replaces the default limit of every engine of the process (0: no limit). / Reemplaza
    //     el limite por defecto de cada motor del proceso (0: sin limite).
    static void setProcessErrorLimit(std::size_t errorLimit) noexcept;

    void report(DiagnosticId id, DiagnosticSeverity severity, SourceLocation location, std::string message);

    void report(DiagnosticId id, DiagnosticSeverity severity, SourceRange range, std::string message);

    void reportStructured(DiagnosticId id, DiagnosticSeverity severity, SourceRange primaryRange, std::string message,
                          std::vector<DiagnosticLabel> secondaryLabels, std::vector<std::string> notes,
                          std::optional<ExternalSourceLocation> externalLocation = std::nullopt);

    void append(const Diagnostic& diagnostic);

    // Reduces worker-local engines by canonical diagnostic content. The result is
    // independent of shard arrival order and applies this engine's error budget once.
    void mergeDeterministically(std::span<const DiagnosticEngine> shards);

    const std::vector<Diagnostic>& diagnostics() const noexcept;
    std::size_t errorCount() const noexcept;
    std::size_t warningCount() const noexcept;
    std::size_t lintCount() const noexcept;
    std::size_t errorLimit() const noexcept;
    bool errorLimitReached() const noexcept;
    std::size_t suppressedDiagnosticCount() const noexcept;
    bool hasErrors() const noexcept;
    void clear();

private:
    bool suppress(DiagnosticSeverity severity) noexcept;

    std::vector<Diagnostic> diagnostics_;
    std::size_t errorLimit_ = kDefaultErrorLimit;
    std::size_t errorCount_ = 0;
    std::size_t warningCount_ = 0;
    std::size_t lintCount_ = 0;
    std::size_t suppressedDiagnosticCount_ = 0;
    bool errorLimitReached_ = false;
};
} // namespace nativesharp::diagnostics

#include "nativesharp/LLVM/CppLifetimeObjectEmitter.h"
#include "../Basic/PhaseCounters.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmOptimizer.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif
#include <set>

namespace nativesharp::llvm_backend
{
bool emitCStaticInlineObject(const interop::CppInteropSession& session,
                             const std::vector<interop::CppCInlineIRExport>& exports,
                             const std::vector<interop::CppCInlineIRExport>& globals, LlvmOptimizationLevel level,
                             const std::filesystem::path& output, std::string& error)
{
    error.clear();
    if (session.optionsSnapshot().targetTriple != "x86_64-pc-windows-msvc" || (exports.empty() && globals.empty()) ||
        output.empty() || !output.is_absolute())
    {
        error = "C inline object requires a Windows x64 session, exports and absolute output path";
        return false;
    }
    const auto ir = session.emitCStaticInlineIR(exports, globals);
    if (!ir)
    {
        error = "cannot emit C static inline definitions through Clang";
        return false;
    }
    auto module = LlvmModule::parseText(*ir, error);
    if (!module)
    {
        return false;
    }
    auto target = LlvmTargetMachine::createWindowsX64(level, error);
    if (!target)
    {
        return false;
    }
    return target->emit(*module, output, LlvmCodeGenFileType::Object, error);
}

bool emitCppInlineObject(const std::string& ir, LlvmOptimizationLevel level, const std::filesystem::path& output,
                         std::string& error)
{
    return emitCppInlineObject(ir, {}, level, output, error);
}

bool emitCppInlineObject(const std::string& ir, std::span<const std::string> preservedSymbols,
                         LlvmOptimizationLevel level, const std::filesystem::path& output, std::string& error)
{
    error.clear();
    if (ir.empty() || output.empty() || !output.is_absolute())
    {
        error = "C++ inline object requires IR and an absolute output path";
        return false;
    }
    auto module = LlvmModule::parseText(ir, error);
    if (!module)
    {
        return false;
    }
    auto target = LlvmTargetMachine::createWindowsX64(level, error);
    if (!target)
    {
        return false;
    }
    // EN: T15-017. Clang's IR expects Clang's pass pipeline, which runs even at -O0: coroutine bodies and
    //     the `llvm.coro.*` intrinsics of <coroutine> are split and lowered there, and always_inline is
    //     honored. Without it instruction selection meets the coroutine intrinsics.
    // ES: T15-017. El IR de Clang espera el pipeline de pases de Clang, que corre incluso en -O0: ahi se
    //     dividen los cuerpos de corutina y se bajan los intrinsecos `llvm.coro.*` de <coroutine>, y se
    //     respeta always_inline. Sin el, la seleccion de instrucciones encuentra los intrinsecos.
    LlvmOptimizer optimizer;
    if (!optimizer.internalizeAndPruneBeforeOptimization(*module, preservedSymbols, error))
    {
        return false;
    }
    if (!optimizer.optimize(*module, *target, level, error))
    {
        return false;
    }
    return target->emit(*module, output, LlvmCodeGenFileType::Object, error);
}

bool emitCppInlineBitcodeObject(std::span<const std::uint8_t> bitcode, std::span<const std::string> preservedSymbols,
                                LlvmOptimizationLevel level, const std::filesystem::path& output, std::string& error)
{
    error.clear();
    if (bitcode.empty() || output.empty() || !output.is_absolute())
    {
        error = "C++ inline bitcode object requires bitcode and an absolute output path";
        return false;
    }
    auto module = LlvmModule::parseBitcode(bitcode, error);
    if (!module)
    {
        return false;
    }
    auto target = LlvmTargetMachine::createWindowsX64(level, error);
    if (!target)
    {
        return false;
    }
    LlvmOptimizer optimizer;
    if (!optimizer.internalizeAndPruneBeforeOptimization(*module, preservedSymbols, error))
    {
        return false;
    }
    if (!optimizer.optimize(*module, *target, level, error))
    {
        return false;
    }
    return target->emit(*module, output, LlvmCodeGenFileType::Object, error);
}

bool emitCppImplicitLifetimeObject(const interop::CppInteropSession& session, std::string_view qualifiedType,
                                   interop::CppImplicitLifetimeKind kind, LlvmOptimizationLevel level,
                                   const std::filesystem::path& output, std::string& error)
{
    error.clear();
    if (session.optionsSnapshot().targetTriple != "x86_64-pc-windows-msvc" || qualifiedType.empty() || output.empty() ||
        !output.is_absolute())
    {
        error = "C++ lifetime object requires a Windows x64 session, type and absolute output path";
        return false;
    }
    const auto ir = session.emitImplicitLifetimeIR(qualifiedType, kind);
    if (!ir)
    {
        error = "cannot emit the requested implicit C++ lifetime member for '" + std::string(qualifiedType) + "'";
        return false;
    }
    auto module = LlvmModule::parseText(*ir, error);
    if (!module)
    {
        return false;
    }
    auto target = LlvmTargetMachine::createWindowsX64(level, error);
    if (!target)
    {
        return false;
    }
    return target->emit(*module, output, LlvmCodeGenFileType::Object, error);
}

namespace
{
// AB0 S5 (T077): one object holding every implicit lifetime member a session was asked for. A single request
// keeps the single-member path; a batch the session cannot emit is retried one by one only to name the member
// that fails, and fails the group.
bool emitCppImplicitLifetimeGroupObject(std::span<const interop::CppImplicitLifetimeEmissionRequest> requests,
                                        std::span<const std::size_t> members, LlvmOptimizationLevel level,
                                        const std::filesystem::path& output, std::string& error)
{
    const auto& first = requests[members.front()];
    if (members.size() == 1)
    {
        return emitCppImplicitLifetimeObject(*first.session, first.qualifiedType, first.kind, level, output, error);
    }
    error.clear();
    if (first.session->optionsSnapshot().targetTriple != "x86_64-pc-windows-msvc" || output.empty() ||
        !output.is_absolute())
    {
        error = "C++ lifetime object requires a Windows x64 session, type and absolute output path";
        return false;
    }
    std::vector<interop::CppImplicitLifetimeIRRequest> batch;
    batch.reserve(members.size());
    for (const auto index : members)
    {
        batch.push_back({requests[index].qualifiedType, requests[index].kind});
    }
    const auto ir = first.session->emitImplicitLifetimeIRBatch(batch);
    if (!ir)
    {
        for (const auto index : members)
        {
            if (!first.session->emitImplicitLifetimeIR(requests[index].qualifiedType, requests[index].kind))
            {
                error = "cannot emit the requested implicit C++ lifetime member for '" + requests[index].qualifiedType +
                        "'";
                return false;
            }
        }
        error = "cannot emit the implicit C++ lifetime members of one session as one object";
        return false;
    }
    basic::PhaseCounters::add("cpp.lifetime.batched-members", members.size());
    auto module = LlvmModule::parseText(*ir, error);
    if (!module)
    {
        return false;
    }
    auto target = LlvmTargetMachine::createWindowsX64(level, error);
    if (!target)
    {
        return false;
    }
    return target->emit(*module, output, LlvmCodeGenFileType::Object, error);
}
} // namespace

bool emitCppImplicitLifetimeObjects(std::span<const interop::CppImplicitLifetimeEmissionRequest> requests,
                                    std::span<const std::filesystem::path> destinations, LlvmOptimizationLevel level,
                                    std::vector<std::filesystem::path>& output, std::string& error)
{
    // AB0 S5 (T077): the requests are grouped by session, in order of first appearance; each group becomes one
    // object. The caller passes one destination per group, or (the earlier contract) one per request, which
    // keeps one object per request.
    std::vector<std::vector<std::size_t>> groups;
    {
        std::vector<const interop::CppInteropSession*> groupSessions;
        for (std::size_t i = 0; i < requests.size(); ++i)
        {
            std::size_t group = 0;
            while (group < groupSessions.size() && groupSessions[group] != requests[i].session)
            {
                ++group;
            }
            if (group == groupSessions.size())
            {
                groupSessions.push_back(requests[i].session);
                groups.emplace_back();
            }
            groups[group].push_back(i);
        }
    }
    if (destinations.size() != groups.size())
    {
        if (requests.size() != destinations.size())
        {
            error = "C++ lifetime plan and destination counts differ";
            return false;
        }
        groups.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
        {
            groups.push_back({i});
        }
    }
    for (const auto& request : requests)
    {
        if (!request.session || request.qualifiedType.empty() || request.abiSymbol.empty())
        {
            error = "C++ lifetime plan contains an invalid session, symbol or destination";
            return false;
        }
    }
    // AB0 S5 (T078): distinct destinations through one set of canonical paths (case-folded on Windows) instead
    // of comparing every pair; std::filesystem::equivalent is consulted only between destinations that already
    // exist on disk, as before.
    std::set<std::filesystem::path::string_type> canonicalDestinations;
    std::vector<std::size_t> existingDestinations;
    for (std::size_t i = 0; i < destinations.size(); ++i)
    {
        if (destinations[i].empty() || !destinations[i].is_absolute())
        {
            error = "C++ lifetime plan contains an invalid session, symbol or destination";
            return false;
        }
        std::error_code filesystemError;
        const auto canonical = std::filesystem::weakly_canonical(destinations[i], filesystemError);
        if (filesystemError)
        {
            error = "cannot resolve C++ lifetime destination: " + filesystemError.message();
            return false;
        }
        const bool exists = std::filesystem::exists(destinations[i], filesystemError);
        if (filesystemError)
        {
            error = "cannot inspect C++ lifetime destination: " + filesystemError.message();
            return false;
        }
        auto key = canonical.native();
#ifdef _WIN32
        if (!key.empty())
        {
            const int folded =
                LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, key.c_str(), static_cast<int>(key.size()),
                              key.data(), static_cast<int>(key.size()), nullptr, nullptr, 0);
            if (folded != static_cast<int>(key.size()))
            {
                error = "cannot compare C++ lifetime destinations";
                return false;
            }
        }
#endif
        if (!canonicalDestinations.insert(std::move(key)).second)
        {
            error = "C++ lifetime destinations must be distinct";
            return false;
        }
        if (!exists)
        {
            continue;
        }
        for (const auto j : existingDestinations)
        {
            const bool sameFile = std::filesystem::equivalent(destinations[i], destinations[j], filesystemError);
            if (filesystemError)
            {
                error = "cannot compare C++ lifetime files: " + filesystemError.message();
                return false;
            }
            if (sameFile)
            {
                error = "C++ lifetime destinations must be distinct";
                return false;
            }
        }
        existingDestinations.push_back(i);
    }
    std::vector<std::filesystem::path> complete;
    complete.reserve(groups.size());
    for (std::size_t i = 0; i < groups.size(); ++i)
    {
        if (!emitCppImplicitLifetimeGroupObject(requests, groups[i], level, destinations[i], error))
        {
            return false;
        }
        complete.push_back(destinations[i]);
        // AB0 S0 (T024): one implicit lifetime object file written.
        basic::PhaseCounters::add("cpp.lifetime.objects");
    }
    output = std::move(complete);
    error.clear();
    return true;
}
} // namespace nativesharp::llvm_backend

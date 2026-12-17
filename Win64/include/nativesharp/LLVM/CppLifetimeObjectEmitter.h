#pragma once

#include "nativesharp/Interop/CppInteropSession.h"
#include "nativesharp/LLVM/LlvmOptimizationLevel.h"
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nativesharp::interop
{
struct CppImplicitLifetimeEmissionRequest;
struct CppCInlineIRExport;
} // namespace nativesharp::interop

namespace nativesharp::llvm_backend
{
bool emitCStaticInlineObject(const interop::CppInteropSession& session,
                             const std::vector<interop::CppCInlineIRExport>& exports,
                             const std::vector<interop::CppCInlineIRExport>& globals, LlvmOptimizationLevel level,
                             const std::filesystem::path& output, std::string& error);
// T10-012: emits the IR text a Clang session produced for inline C++ definitions as one object.
bool emitCppInlineObject(const std::string& ir, LlvmOptimizationLevel level, const std::filesystem::path& output,
                         std::string& error);
bool emitCppInlineObject(const std::string& ir, std::span<const std::string> preservedSymbols,
                         LlvmOptimizationLevel level, const std::filesystem::path& output, std::string& error);
// T12-01/T12-04: emits binary LLVM bitcode for inline/thunk/adapter C++ definitions with pre-O3 GlobalDCE.
bool emitCppInlineBitcodeObject(std::span<const std::uint8_t> bitcode, std::span<const std::string> preservedSymbols,
                                LlvmOptimizationLevel level, const std::filesystem::path& output, std::string& error);
// Experimental: produces one object, but does not schedule it in the project link.
bool emitCppImplicitLifetimeObject(const interop::CppInteropSession& session, std::string_view qualifiedType,
                                   interop::CppImplicitLifetimeKind kind, LlvmOptimizationLevel level,
                                   const std::filesystem::path& output, std::string& error);
// Publishes the output list only on complete success; partial files remain caller-owned on failure.
bool emitCppImplicitLifetimeObjects(std::span<const interop::CppImplicitLifetimeEmissionRequest> requests,
                                    std::span<const std::filesystem::path> destinations, LlvmOptimizationLevel level,
                                    std::vector<std::filesystem::path>& output, std::string& error);
} // namespace nativesharp::llvm_backend

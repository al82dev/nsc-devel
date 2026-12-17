#pragma once

#include "nativesharp/Interop/CppFunctionDeclaration.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace nativesharp::ast
{
class AstNode;
}

namespace nativesharp::interop
{
struct CppConflictingFunctionOrigin
{
    std::size_t declarationProject = 0;
    std::size_t referenceIndex = 0;
    std::filesystem::path declarationProjectFile;
    CppFunctionDeclaration declaration;
};

// The declaration is owned; syntax remains valid only while its compilation is alive.
struct CppDeferredFunctionCandidate
{
    const ast::AstNode* syntax = nullptr;
    bool directCall = false;
    std::size_t consumerProject = 0;
    std::size_t declarationProject = 0;
    std::size_t referenceIndex = 0;
    std::filesystem::path declarationProjectFile;
    // PF2: every call site that reaches one declaration shares it; a candidate exists per call site.
    std::shared_ptr<const CppFunctionDeclaration> declaration;
    std::string reason;
    std::vector<CppConflictingFunctionOrigin> conflictingOrigins;
};
} // namespace nativesharp::interop

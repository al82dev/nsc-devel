#pragma once

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/Frontend/MethodExpressionTypeBinding.h"
#include "nativesharp/Frontend/ProjectAllocatorFailureProfile.h"
#include "nativesharp/Frontend/ProjectConstructionSiteKind.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace nativesharp::frontend
{
// Typed hand-off from method-body analysis to constructor overload resolution. Sites are ordered
// by callableOrdinal/sequenceWithinCallable, never by discovery timing, so future parallel body
// analysis cannot perturb dumps, HIR ordinals, or layout consumers.
struct ProjectConstructionSite final
{
    const ast::AstNode* syntax = nullptr;
    std::size_t callableOrdinal = 0;
    std::size_t sequenceWithinCallable = 0;
    ProjectConstructionSiteKind kind = ProjectConstructionSiteKind::Object;
    std::string targetTypeKey;
    std::optional<std::size_t> targetTypeOrdinal;
    // NS304-T13-F02: the allocator operand type for an `Allocator` site (`new (allocator) T(...)`).
    std::string allocatorTypeKey;
    std::optional<std::size_t> allocatorAllocateMemberOrdinal;
    // NS304-T13-F07: the allocator's Deallocate member (the provenance pair of Allocate).
    std::optional<std::size_t> allocatorDeallocateMemberOrdinal;
    // NS304-T13-F08: the explicit failure profile (None when `failure:` is absent).
    ProjectAllocatorFailureProfile allocatorFailureProfile = ProjectAllocatorFailureProfile::None;
    // NS304-T13-F08 `failure: result`: the Ok/Error factory members of Result<T,E>.
    std::optional<std::size_t> allocatorResultOkFactoryMemberOrdinal;
    std::optional<std::size_t> allocatorResultErrorFactoryMemberOrdinal;
    std::string allocatorResultCarrierTypeKey;
    std::vector<MethodExpressionTypeBinding> argumentTypes;
    bool argumentsTyped = false;
    // EN: Freeze C-13: catch types active at the site and the enclosing callable's error, so
    //     constructor resolution can check a `throws E` constructor.
    // ES: Congelamiento C-13: tipos de catch activos en el sitio y el error del callable que lo
    //     contiene, para que la resolucion de constructores revise un constructor `throws E`.
    std::vector<std::string> activeErrorHandlers;
    std::string enclosingErrorTypeKey;
    // X2-05: a call to a C++ factory function, bound to its factory constructor. / Una llamada a una fabrica C++.
    std::optional<std::size_t> factoryConstructorMemberOrdinal;
    // HN1: `T* p = new T(...)` of a C++ record creates it on the heap. / Lo crea en el heap.
    bool cppHeap = false;
};
} // namespace nativesharp::frontend

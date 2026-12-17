#include "CppProviderMemo.h"

#include "../Basic/PhaseCounters.h"

#include <string_view>

namespace nativesharp::frontend
{
namespace
{
void appendField(std::string& out, std::string_view value)
{
    out += std::to_string(value.size());
    out += ':';
    out.append(value.data(), value.size());
}

void appendNumber(std::string& out, std::uint64_t value)
{
    out += std::to_string(value);
    out += ';';
}
} // namespace

void CppProviderMemoDemandKey::appendTo(std::string& out) const
{
    out += '{';
    appendNumber(out, projectOrdinal);
    appendNumber(out, fileId);
    appendNumber(out, reinterpret_cast<std::uintptr_t>(syntax));
    appendField(out, writtenName);
    appendField(out, lookupName);
    appendNumber(out, lookupNamespaces.size());
    for (const auto& ns : lookupNamespaces)
    {
        appendField(out, ns);
    }
    appendField(out, lexicalNamespace);
    appendNumber(out, importedNamespaces.size());
    for (const auto& ns : importedNamespaces)
    {
        appendField(out, ns);
    }
    appendNumber(out, aliases.size());
    for (const auto& [alias, target] : aliases)
    {
        appendField(out, alias);
        appendField(out, target);
    }
    appendNumber(out, visibleProjects.size());
    for (const auto project : visibleProjects)
    {
        appendNumber(out, project);
    }
    appendNumber(out, directCall ? 1U : 0U);
    appendNumber(out, deduced ? 1U : 0U);
    appendNumber(out, sessionGenerations.size());
    for (const auto& [session, generation] : sessionGenerations)
    {
        appendNumber(out, reinterpret_cast<std::uintptr_t>(session));
        appendNumber(out, generation);
    }
    out += '}';
}

std::string CppProviderMemo::callKey(std::span<const CppProviderMemoDemandKey> demands)
{
    std::string key;
    appendNumber(key, demands.size());
    for (const auto& demand : demands)
    {
        demand.appendTo(key);
    }
    return key;
}

const CppProviderMemo::FunctionResult* CppProviderMemo::findFunctions(const std::string& key) const
{
    if (!functions_ || functions_->first != key)
    {
        return nullptr;
    }
    basic::PhaseCounters::add("cpp.provider-memo.functions-hit");
    return &functions_->second;
}

const std::vector<NamespaceStateSymbol>* CppProviderMemo::findGlobals(const std::string& key) const
{
    if (!globals_ || globals_->first != key)
    {
        return nullptr;
    }
    basic::PhaseCounters::add("cpp.provider-memo.globals-hit");
    return &globals_->second;
}

void CppProviderMemo::storeFunctions(std::string key, FunctionResult result)
{
    functions_.emplace(std::move(key), std::move(result));
}

void CppProviderMemo::storeIncrementalFunctionBase(IncrementalFunctionBase base)
{
    incrementalBase_ = std::move(base);
}

void CppProviderMemo::storeGlobals(std::string key, std::vector<NamespaceStateSymbol> result)
{
    globals_.emplace(std::move(key), std::move(result));
}

void CppProviderMemo::clear()
{
    functions_.reset();
    incrementalBase_.reset();
    globals_.reset();
}
} // namespace nativesharp::frontend

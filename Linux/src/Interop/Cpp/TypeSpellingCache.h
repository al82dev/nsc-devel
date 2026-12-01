#pragma once

#include <clang/AST/TypeBase.h>

#include <string>
#include <unordered_map>

namespace nativesharp::interop::detail
{
// The spellings of the types printed while one snapshot walks a translation unit, with the printing policy of
// QualType::getAsString() (default language options). The object installs itself as the cache of its thread for its
// lifetime (a type is printed the same way for as long as its AST lives), and spelling() prints a type once per cache
// instead of once per use; without a cache it prints every time.
class TypeSpellingCache final
{
public:
    TypeSpellingCache();
    ~TypeSpellingCache();
    TypeSpellingCache(const TypeSpellingCache&) = delete;
    TypeSpellingCache& operator=(const TypeSpellingCache&) = delete;

    static std::string spelling(clang::QualType type);

private:
    std::unordered_map<void*, std::string> spellings_;
    TypeSpellingCache* previous_;
    static thread_local TypeSpellingCache* current_;
};
}

#include "TypeSpellingCache.h"

#include <clang/AST/PrettyPrinter.h>
#include <clang/Basic/LangOptions.h>

namespace nativesharp::interop::detail
{
thread_local TypeSpellingCache* TypeSpellingCache::current_ = nullptr;

namespace
{
const clang::PrintingPolicy& defaultPolicy()
{
    static const clang::LangOptions options;
    static const clang::PrintingPolicy policy(options);
    return policy;
}
}

TypeSpellingCache::TypeSpellingCache() : previous_(current_)
{
    current_ = this;
}

TypeSpellingCache::~TypeSpellingCache()
{
    current_ = previous_;
}

std::string TypeSpellingCache::spelling(clang::QualType type)
{
    if (current_ == nullptr)
    {
        return type.getAsString(defaultPolicy());
    }
    const auto found = current_->spellings_.find(type.getAsOpaquePtr());
    if (found != current_->spellings_.end())
    {
        return found->second;
    }
    std::string value = type.getAsString(defaultPolicy());
    current_->spellings_.emplace(type.getAsOpaquePtr(), value);
    return value;
}
}

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace nativesharp::language_service
{
struct StoredDocument final
{
    std::filesystem::path path;
    std::shared_ptr<const std::string> text;
    std::uint64_t revision = 0;
    std::int64_t version = 0;
};
} // namespace nativesharp::language_service

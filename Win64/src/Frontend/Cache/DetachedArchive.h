#pragma once

#include "CachePayloadReader.h"
#include "CachePayloadWriter.h"

#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace nativesharp::frontend::internal
{
// Private records are always scoped to the compiler build. Walk fields
// explicitly. A pointer, padding byte or container header cannot get written.
template <class T> struct DetachedFields;

template <bool Reading> class DetachedArchive final
{
public:
    explicit DetachedArchive(std::string_view input)
        requires Reading
        : input_(input)
    {
    }

    explicit DetachedArchive(std::string& output)
        requires(!Reading)
        : input_({}), output_(&output)
    {
    }

    bool exhausted() const noexcept
    {
        return input_.remaining().empty();
    }

    template <class... T> bool operator()(T&... values)
    {
        return (transfer(values) && ...);
    }

private:
    template <class T> bool transfer(T& item)
    {
        using V = std::remove_const_t<T>;
        if constexpr (std::is_same_v<V, std::string>)
        {
            if constexpr (Reading)
            {
                return input_.string(item);
            }
            else
            {
                if (item.size() > std::numeric_limits<std::uint32_t>::max())
                {
                    return false;
                }
                CachePayloadWriter::string(*output_, item);
                return true;
            }
        }
        else if constexpr (std::is_same_v<V, bool>)
        {
            std::uint8_t byte = item ? 1 : 0;
            if (!transfer(byte) || byte > 1)
            {
                return false;
            }
            if constexpr (Reading)
            {
                item = byte != 0;
            }
            return true;
        }
        else if constexpr (std::is_enum_v<V>)
        {
            auto bits = static_cast<std::underlying_type_t<V>>(item);
            if (!transfer(bits))
            {
                return false;
            }
            if constexpr (Reading)
            {
                item = static_cast<V>(bits);
            }
            return true;
        }
        else if constexpr (std::is_arithmetic_v<V>)
        {
            static_assert(sizeof(V) == 1 || sizeof(V) == 4 || sizeof(V) == 8);
            using Bits = std::conditional_t<sizeof(V) == 1, std::uint8_t,
                                            std::conditional_t<sizeof(V) == 4, std::uint32_t, std::uint64_t>>;
            if constexpr (Reading)
            {
                Bits bits{};
                if constexpr (sizeof(V) == 1)
                {
                    if (!input_.byte(bits))
                    {
                        return false;
                    }
                }
                else if constexpr (sizeof(V) == 4)
                {
                    if (!input_.u32(bits))
                    {
                        return false;
                    }
                }
                else if (!input_.u64(bits))
                {
                    return false;
                }
                item = std::bit_cast<V>(bits);
            }
            else
            {
                const auto bits = std::bit_cast<Bits>(item);
                if constexpr (sizeof(V) == 1)
                {
                    CachePayloadWriter::byte(*output_, bits);
                }
                else if constexpr (sizeof(V) == 4)
                {
                    CachePayloadWriter::u32(*output_, bits);
                }
                else
                {
                    CachePayloadWriter::u64(*output_, bits);
                }
            }
            return true;
        }
        else if constexpr (requires { item.has_value(); })
        {
            bool present = item.has_value();
            if (!transfer(present))
            {
                return false;
            }
            if constexpr (Reading)
            {
                if (present)
                {
                    item.emplace();
                }
                else
                {
                    item.reset();
                }
            }
            return !present || transfer(*item);
        }
        else if constexpr (requires {
                               item.size();
                               item.begin();
                               item.end();
                           })
        {
            constexpr std::size_t maximum = 1U << 20;
            if (item.size() > maximum)
            {
                return false;
            }
            auto count = static_cast<std::uint32_t>(item.size());
            if (!transfer(count) || count > maximum)
            {
                return false;
            }
            if constexpr (Reading)
            {
                if (count > input_.remaining().size())
                {
                    return false;
                }
                item.clear();
                for (std::uint32_t i = 0; i < count; ++i)
                {
                    typename V::value_type value{};
                    if (!transfer(value))
                    {
                        return false;
                    }
                    item.push_back(std::move(value));
                }
            }
            else
            {
                for (const auto& value : item)
                {
                    if (!transfer(value))
                    {
                        return false;
                    }
                }
            }
            return true;
        }
        else
        {
            return DetachedFields<V>::apply(*this, item);
        }
    }

    CachePayloadReader input_;
    std::string* output_ = nullptr;
};
} // namespace nativesharp::frontend::internal

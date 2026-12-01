#pragma once

#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace nativesharp::interop::detail
{
// The SHA-256 digests (hexadecimal) of the source buffers a session hashes, kept across its snapshots. A digest is
// reused only for a buffer with the same name and the same bytes (compared, not hashed), so a buffer whose contents
// changed between parses is hashed again. A snapshot installs the cache of its session for its thread with a Scope;
// without one, digest() hashes every time.
class BufferDigestCache final
{
public:
    // Installs a cache as the one of the current thread for its lifetime.
    class Scope;

    static std::string digest(std::string_view name, std::string_view contents);

private:
    std::map<std::string, std::pair<std::string, std::string>, std::less<>> digests_;
    static thread_local BufferDigestCache* current_;
};
}

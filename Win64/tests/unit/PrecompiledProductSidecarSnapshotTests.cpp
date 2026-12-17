#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"
#include "nativesharp/Compilation/PrecompiledProductSidecar.h"
#include "nativesharp/Compilation/PrecompiledProductSidecarCodec.h"

#include "../../src/Frontend/Cache/CachePayloadWriter.h"
#include "../support/TestContext.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using namespace nativesharp;
using Writer = frontend::internal::CachePayloadWriter;

std::string hexDigest(std::string_view bytes)
{
    const std::span<const std::uint8_t> view{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    return basic::sha256Hex(basic::sha256(view));
}

std::string encodeWithRelease(const compilation::PrecompiledProductSidecar& sidecar,
                              std::span<const std::uint8_t> metadataBytes, std::string_view releaseVersion)
{
    std::string bytes;
    Writer::string(bytes, "nsc-precompiled-product-sidecar");
    Writer::string(bytes, releaseVersion);
    Writer::u64(bytes, static_cast<std::uint64_t>(metadataBytes.size()));
    Writer::string(bytes, basic::sha256Hex(basic::sha256(metadataBytes)));
    Writer::string(bytes, sidecar.publicApiSource);
    Writer::string(bytes, sidecar.publicTemplateSource);
    Writer::string(bytes, sidecar.publicApiSyntax);
    Writer::string(bytes, sidecar.publicTemplateSyntax);
    Writer::string(bytes, sidecar.publicApiSnapshot);
    const std::string checksum = hexDigest(bytes);
    Writer::string(bytes, checksum);
    return bytes;
}

compilation::PrecompiledProductSidecar sampleSidecar()
{
    compilation::PrecompiledProductSidecar sidecar;
    sidecar.publicApiSource = "namespace Sample { public class A { } }";
    sidecar.publicTemplateSource = "namespace Sample { public class B<T> { } }";
    sidecar.publicApiSyntax = std::string("api-syntax\0bytes", 16);
    sidecar.publicTemplateSyntax = "template-syntax";
    return sidecar;
}
} // namespace

int main()
{
    tests::TestContext tests;
    const std::vector<std::uint8_t> metadata = {0x4eU, 0x53U, 0x4dU, 0x45U, 0x54U, 0x41U, 0x01U};
    const std::vector<std::uint8_t> otherMetadata = {0x4eU, 0x53U, 0x4dU, 0x45U, 0x54U, 0x41U, 0x02U};
    using Codec = compilation::PrecompiledProductSidecarCodec;

    const compilation::PrecompiledProductSidecar withoutSnapshot = sampleSidecar();
    const std::string encodedEmpty = Codec::encode(withoutSnapshot, metadata);
    tests.expect(encodedEmpty == encodeWithRelease(withoutSnapshot, metadata, kCompilerReleaseVersion),
                 "sidecar without snapshot uses the single canonical format keyed by compiler release version");

    compilation::PrecompiledProductSidecar decodedEmpty;
    decodedEmpty.publicApiSnapshot = "stale";
    std::string error;
    tests.expect(Codec::decode(encodedEmpty, metadata, decodedEmpty, error),
                 "sidecar without snapshot decodes: " + error);
    tests.expect(decodedEmpty.publicApiSnapshot.empty(), "sidecar without snapshot decodes empty snapshot");
    tests.expect(decodedEmpty.publicApiSyntax == withoutSnapshot.publicApiSyntax &&
                     decodedEmpty.publicTemplateSource == withoutSnapshot.publicTemplateSource,
                 "sidecar without snapshot keeps its four products");

    compilation::PrecompiledProductSidecar withSnapshot = sampleSidecar();
    withSnapshot.publicApiSnapshot = std::string("snapshot\0payload", 16);
    const std::string encoded = Codec::encode(withSnapshot, metadata);
    tests.expect(encoded == encodeWithRelease(withSnapshot, metadata, kCompilerReleaseVersion),
                 "sidecar with snapshot uses the same single canonical format");
    compilation::PrecompiledProductSidecar decoded;
    tests.expect(Codec::decode(encoded, metadata, decoded, error), "sidecar with snapshot decodes: " + error);
    tests.expect(decoded.publicApiSnapshot == withSnapshot.publicApiSnapshot, "sidecar returns its snapshot");
    tests.expect(decoded.publicApiSource == withSnapshot.publicApiSource &&
                     decoded.publicTemplateSyntax == withSnapshot.publicTemplateSyntax,
                 "sidecar keeps its four products");

    std::string tampered = encoded;
    tampered[tampered.size() / 2] = static_cast<char>(tampered[tampered.size() / 2] ^ 0x5a);
    compilation::PrecompiledProductSidecar rejected;
    tests.expect(!Codec::decode(tampered, metadata, rejected, error), "a modified sidecar is rejected");
    tests.expect(!Codec::decode(encoded, otherMetadata, rejected, error), "a sidecar of another NSMETA is rejected");
    tests.expect(!Codec::decode(encoded.substr(0, encoded.size() - 1), metadata, rejected, error),
                 "a truncated sidecar is rejected");
    const std::string wrongRelease = encodeWithRelease(withSnapshot, metadata, "0.0.0-other");
    tests.expect(!Codec::decode(wrongRelease, metadata, rejected, error),
                 "a sidecar of another compiler release is rejected");
    return tests.result();
}

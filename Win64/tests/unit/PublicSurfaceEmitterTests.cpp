#include "PublicSurfaceEmitter.h"

#include "nativesharp/Interop/LibraryMetadata.h"

#include "../support/TestContext.h"

#include <string>
#include <utility>

namespace
{
nativesharp::interop::LibraryMetadataType publicType(nativesharp::interop::LibraryMetadataTypeKind kind,
                                                     std::string identity, std::string name)
{
    nativesharp::interop::LibraryMetadataType type;
    type.kind = kind;
    type.accessibility = 3U;
    type.identityKey = std::move(identity);
    type.fullyQualifiedName = std::move(name);
    return type;
}
} // namespace

int main()
{
    using nativesharp::driver::PublicSurfaceEmitter;
    using nativesharp::interop::LibraryMetadata;
    using nativesharp::interop::LibraryMetadataTypeKind;
    using nativesharp::tests::TestContext;

    TestContext tests;
    LibraryMetadata metadata;
    metadata.moduleName = "Golden";
    metadata.types.push_back(publicType(LibraryMetadataTypeKind::Class, "Golden::Demo.Outer", "Demo.Outer"));
    metadata.types.push_back(
        publicType(LibraryMetadataTypeKind::Struct, "Golden::Demo.Outer+Inner", "Demo.Outer+Inner"));
    metadata.types.back().size = 1U;

    std::string source;
    std::string error;
    const bool built = PublicSurfaceEmitter::build(metadata, source, error);
    const std::string expected = "namespace Demo\n"
                                 "{\n"
                                 "public class Outer\n"
                                 "{\n"
                                 "public pack(1) align(1) size(1) struct Inner\n"
                                 "{\n"
                                 "}\n"
                                 "}\n"
                                 "}\n";
    tests.expect(built && error.empty(), "public surface golden metadata renders without a diagnostic");
    tests.expect(source == expected, "public surface rendering preserves nested declaration order byte for byte");

    error.clear();
    const bool verified = PublicSurfaceEmitter::verify(metadata, error);
    tests.expect(verified && error.empty(), "the golden public surface remains valid NativeSharp source: " + error);

    // Regression: NSC-01 / NSC-03 / NSC-06 — transitive internal class fields, nested types,
    // and public namespace state types must all be materialized in the public surface.
    LibraryMetadata transitive;
    transitive.moduleName = "Transitive";

    auto makeType = [](LibraryMetadataTypeKind kind, std::uint8_t accessibility, std::string identity, std::string name)
    {
        nativesharp::interop::LibraryMetadataType type;
        type.kind = kind;
        type.accessibility = accessibility;
        type.identityKey = std::move(identity);
        type.fullyQualifiedName = std::move(name);
        return type;
    };

    auto makeField = [](std::string name, std::string typeKey)
    {
        nativesharp::interop::LibraryMetadataField field;
        field.name = std::move(name);
        field.typeKey = std::move(typeKey);
        return field;
    };

    auto fontManager = makeType(LibraryMetadataTypeKind::Class, 3U, "Transitive::Demo.FontManager", "Demo.FontManager");
    fontManager.fields.push_back(makeField("cache", "type:Transitive::Demo.ShapingCache"));

    auto glyphPlacement =
        makeType(LibraryMetadataTypeKind::Struct, 2U, "Transitive::Demo.GlyphPlacement", "Demo.GlyphPlacement");
    glyphPlacement.size = 4U;

    auto outer = makeType(LibraryMetadataTypeKind::Class, 2U, "Transitive::Demo.Outer", "Demo.Outer");
    auto inner = makeType(LibraryMetadataTypeKind::Struct, 2U, "Transitive::Demo.Outer+Inner", "Demo.Outer+Inner");
    inner.size = 4U;

    auto shapingCache =
        makeType(LibraryMetadataTypeKind::Class, 2U, "Transitive::Demo.ShapingCache", "Demo.ShapingCache");
    shapingCache.fields.push_back(makeField("placements", "type:Transitive::Demo.GlyphPlacement[]"));
    shapingCache.fields.push_back(makeField("nested", "type:Transitive::Demo.Outer+Inner"));

    auto statePayload =
        makeType(LibraryMetadataTypeKind::Struct, 2U, "Transitive::Demo.StatePayload", "Demo.StatePayload");
    statePayload.size = 4U;

    // metadata.types must be sorted by identityKey (metadataTypeForKey uses std::lower_bound).
    transitive.types.push_back(std::move(fontManager));
    transitive.types.push_back(std::move(glyphPlacement));
    transitive.types.push_back(std::move(outer));
    transitive.types.push_back(std::move(inner));
    transitive.types.push_back(std::move(shapingCache));
    transitive.types.push_back(std::move(statePayload));

    nativesharp::interop::LibraryMetadataNamespaceState nsState;
    nsState.accessibility = 1U;
    nsState.namespaceName = "Demo";
    nsState.name = "GlobalPayload";
    nsState.declaredTypeKey = "type:Transitive::Demo.StatePayload";
    transitive.namespaceStates.push_back(std::move(nsState));

    std::string transitiveSource;
    error.clear();
    const bool builtTransitive = PublicSurfaceEmitter::build(transitive, transitiveSource, error);
    tests.expect(builtTransitive && error.empty(),
                 "transitive internal class fields and namespace state build cleanly: " + error);
    tests.expect(transitiveSource.find("class ShapingCache") != std::string::npos,
                 "transitive surface emits internal class ShapingCache");
    tests.expect(transitiveSource.find("struct GlyphPlacement") != std::string::npos,
                 "transitive surface emits depth-2 internal struct GlyphPlacement");
    tests.expect(transitiveSource.find("class Outer") != std::string::npos &&
                     transitiveSource.find("struct Inner") != std::string::npos,
                 "transitive surface emits enclosing Outer and nested Inner");
    tests.expect(transitiveSource.find("struct StatePayload") != std::string::npos,
                 "transitive surface emits internal struct referenced by public namespace state");

    error.clear();
    const bool verifiedTransitive = PublicSurfaceEmitter::verify(transitive, error);
    tests.expect(verifiedTransitive && error.empty(),
                 "transitive public surface remains valid NativeSharp source: " + error);
    return tests.result();
}

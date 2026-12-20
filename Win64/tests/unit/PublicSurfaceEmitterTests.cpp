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

    // Regression P68 & P69: ordinary interfaces without a local implementer and nominal classes
    // with interleaved virtual methods and properties must preserve canonical dispatch order
    // (properties must NOT be hoisted ahead of methods).
    {
        constexpr std::uint8_t kMethodKind = 2U;
        constexpr std::uint32_t kVirtualFlag = 1U << 3U;
        constexpr std::uint32_t kAbstractFlag = 1U << 5U;
        constexpr std::uint32_t kPropertyFlag = 1U << 12U;
        constexpr std::uint32_t kGetterFlag = 1U << 14U;

        LibraryMetadata dispatchOrder;
        dispatchOrder.moduleName = "DispatchOrder";

        // P68: ordinary interface with method at slot 0, properties at slots 1..3, no local implementer.
        auto appWindow = makeType(LibraryMetadataTypeKind::Interface, 3U, "DispatchOrder::Demo.IApplicationWindow",
                                  "Demo.IApplicationWindow");
        appWindow.traitMethodSignatures = {
            "BindHost(int)",
            "get_StartupTitle()",
            "get_StartupSize()",
            "get_StartupResizable()",
        };

        // P69: class with interleaved virtual method (slot 0), virtual property (slot 1), virtual method (slot 2).
        auto topLevel = makeType(LibraryMetadataTypeKind::Class, 3U, "DispatchOrder::Demo.TopLevel", "Demo.TopLevel");

        // Sorted by identityKey.
        dispatchOrder.types.push_back(std::move(appWindow));
        dispatchOrder.types.push_back(std::move(topLevel));

        auto makeMember = [](std::string ownerKey, std::string name, std::string sig, std::string retType,
                             std::uint32_t flags)
        {
            nativesharp::interop::LibraryMetadataMember m;
            m.kind = kMethodKind;
            m.accessibility = 3U;
            m.flags = flags;
            m.declaringTypeKey = std::move(ownerKey);
            m.mangledName = "sym_" + name;
            m.name = std::move(name);
            m.signatureKey = std::move(sig);
            m.declaredTypeKey = std::move(retType);
            return m;
        };

        // Deliberately insert interface members out of dispatch order (getters before BindHost).
        const std::string ifaceKey = "type:DispatchOrder::Demo.IApplicationWindow";
        dispatchOrder.members.push_back(makeMember(ifaceKey, "get_StartupResizable", "get_StartupResizable()",
                                                   "builtin:bool", kAbstractFlag | kPropertyFlag | kGetterFlag));
        dispatchOrder.members.push_back(makeMember(ifaceKey, "get_StartupSize", "get_StartupSize()", "builtin:int",
                                                   kAbstractFlag | kPropertyFlag | kGetterFlag));
        dispatchOrder.members.push_back(makeMember(ifaceKey, "get_StartupTitle", "get_StartupTitle()", "builtin:int",
                                                   kAbstractFlag | kPropertyFlag | kGetterFlag));
        auto bindHost = makeMember(ifaceKey, "BindHost", "BindHost(int)", "builtin:void", kAbstractFlag);
        nativesharp::interop::LibraryMetadataParameter hostParam;
        hostParam.name = "host";
        hostParam.typeKey = "builtin:int";
        bindHost.parameters.push_back(std::move(hostParam));
        dispatchOrder.members.push_back(std::move(bindHost));

        // Deliberately insert class members out of dispatch order (ClientSize before HandleWindowEvent).
        const std::string classKey = "type:DispatchOrder::Demo.TopLevel";
        dispatchOrder.members.push_back(makeMember(classKey, "get_ClientSize", "get_ClientSize()", "builtin:int",
                                                   kVirtualFlag | kPropertyFlag | kGetterFlag));
        dispatchOrder.members.push_back(makeMember(classKey, "Close", "Close()", "builtin:void", kVirtualFlag));
        auto handleEvent =
            makeMember(classKey, "HandleWindowEvent", "HandleWindowEvent(int)", "builtin:int", kVirtualFlag);
        nativesharp::interop::LibraryMetadataParameter evParam;
        evParam.name = "ev";
        evParam.typeKey = "builtin:int";
        handleEvent.parameters.push_back(std::move(evParam));
        dispatchOrder.members.push_back(std::move(handleEvent));

        nativesharp::interop::LibraryMetadataDispatch topLevelDispatch;
        topLevelDispatch.typeKey = classKey;
        topLevelDispatch.slotSignatures = {
            "HandleWindowEvent(int)",
            "get_ClientSize()",
            "Close()",
        };
        dispatchOrder.dispatchTables.push_back(std::move(topLevelDispatch));

        std::string dispatchSource;
        error.clear();
        const bool builtDispatch = PublicSurfaceEmitter::build(dispatchOrder, dispatchSource, error);
        tests.expect(builtDispatch && error.empty(),
                     "P68/P69 dispatch order public surface builds cleanly: " + error);

        const std::size_t posBindHost = dispatchSource.find("BindHost(");
        const std::size_t posTitle = dispatchSource.find("StartupTitle");
        const std::size_t posSize = dispatchSource.find("StartupSize");
        const std::size_t posResizable = dispatchSource.find("StartupResizable");
        tests.expect(posBindHost != std::string::npos && posTitle != std::string::npos &&
                         posSize != std::string::npos && posResizable != std::string::npos &&
                         posBindHost < posTitle && posTitle < posSize && posSize < posResizable,
                     "P68: ordinary interface emits BindHost before StartupTitle, StartupSize, StartupResizable");

        const std::size_t posHandle = dispatchSource.find("HandleWindowEvent(");
        const std::size_t posClientSize = dispatchSource.find("ClientSize");
        const std::size_t posClose = dispatchSource.find("Close(");
        tests.expect(posHandle != std::string::npos && posClientSize != std::string::npos &&
                         posClose != std::string::npos && posHandle < posClientSize && posClientSize < posClose,
                     "P69: class emits interleaved HandleWindowEvent before ClientSize before Close");

        error.clear();
        const bool verifiedDispatch = PublicSurfaceEmitter::verify(dispatchOrder, error);
        tests.expect(verifiedDispatch && error.empty(),
                     "P68/P69 dispatch order public surface remains valid NativeSharp source: " + error);
    }

    return tests.result();
}

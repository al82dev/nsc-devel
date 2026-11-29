#include "Internal/DriverInternal.h"
#include "Internal/ProjectCommandSupport.h"
#include "Internal/ProductGeneration.h"
#include "ThinLtoLibraryLinking.h"
#include "../LLVM/Internal/CppTlsDllAlias.h"

#include "nativesharp/Linker/ExternalImportValidation.h"
#include "nativesharp/Interop/CppBinaryDependencies.h"
#include "nativesharp/Basic/ArtifactTransaction.h"
#include "nativesharp/Basic/Sha256.h"
#include <map>
#include <algorithm>
#include <iterator>
#include <set>
#ifdef NSC_ENABLE_CPP_INTEROP
#include "nativesharp/Frontend/ProjectConstructionModel.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/PrecompiledSyntaxModule.h"
#include "nativesharp/Interop/CppSemanticInventory.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "nativesharp/LLVM/CppLifetimeObjectEmitter.h"
#include "../Interop/Internal/CppCRecordMetadataCodec.h"
#endif
// EN: T08-D19 template dependencies are NativeSharp surface, needed with or without C/C++ interoperability.
// ES: Las dependencias de plantilla de T08-D19 son superficie NativeSharp, necesarias con o sin interop C/C++.
#include "../Interop/Internal/TemplateDependencyMembers.h"
#if defined(_WIN32)
#include "ProductContractLock.h"
#include "nativesharp/Frontend/ClassImplicitLifecycleProof.h"
#include "nativesharp/Frontend/ClassReceiverContractManifest.h"
#include <algorithm>
#include <fstream>
#endif

namespace nativesharp::driver
{
// Direct linked products have no project-command selection; inspect static inputs before caching.
std::string selectDirectLinkedProductLinker(
    const compilation::CompilationInputManifest& manifest, std::string_view requested,
    const std::vector<std::filesystem::path>& extraLinkLibraries)
{
    if (!requested.empty()) return std::string(requested);
    // EN: T15. NSLink does not link the MSVC C runtime (its COMDAT rules reject libucrt), so a product started
    //     through it is linked with lld-link unless a linker is requested on the command line.
    // ES: T15. NSLink no enlaza el runtime de C de MSVC (sus reglas COMDAT rechazan libucrt), asi que un producto
    //     que arranca por el se enlaza con lld-link salvo que la linea de ordenes pida un enlazador.
    if (activeExecutionScope != nullptr && activeExecutionScope->crtStartup) return "LLD";
    if (environmentValue("NSC_LINKER")) return std::string(requested);
    std::set<std::filesystem::path> inspected;
    const auto requiresLld = [&](const std::filesystem::path& path) {
        if (path.empty() || !inspected.insert(path).second) return false;
        bool required = false;
        std::string inspectionError;
        if (!llvm_backend::ProjectOopObjectGenerator::requiresLldForStaticInput(path, required, inspectionError))
            return true;
        return required;
    };
    for (const auto& project : manifest.projectGraph().projects())
    {
        for (const auto& reference : project.cppLibraryReferences())
            if (reference.runtimePath.empty() && requiresLld(reference.libraryPath)) return "LLD";
        for (const auto& reference : project.libraryReferences())
            if ((reference.runtimePath.empty() && requiresLld(reference.libraryPath)) ||
                precompiledReferenceRequiresLld(reference, manifest.loadOptions())) return "LLD";
    }
    for (const auto& library : extraLinkLibraries)
        if (requiresLld(library)) return "LLD";
    return {};
}

// EN: Item 6.1. Each C reference with Implementation="MACRO" contributes the object of its whole translation unit,
//     compiled once with MACRO defined: the definitions of a single-file library.
// ES: Item 6.1. Cada referencia C con Implementation="MACRO" aporta el objeto de toda su unidad, compilada una vez
//     con MACRO definida: las definiciones de una biblioteca de un archivo.
static bool appendCImplementationObjects(frontend::ProjectCompilation &compilation,
                                         llvm_backend::ProjectOopObjectBundle &bundle,
                                         llvm_backend::LlvmOptimizationLevel level, std::string &error)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    std::vector<const interop::CppInteropSession *> sessions;
    if (compilation.projectGraph())
        for (const auto &project : compilation.projectGraph()->projects())
        {
            const auto &references = project.cppLibraryReferences();
            for (const auto &group : compilation.cppProjectSessions())
            {
                if (group.projectFile != project.projectFile()) continue;
                for (std::size_t index = 0; index < references.size() && index < group.sessions.size(); ++index)
                    if (!references[index].implementationMacro.empty() && group.sessions[index])
                        sessions.push_back(group.sessions[index].get());
            }
        }
    if (sessions.empty()) { error.clear(); return true; }
    return bundle.appendGeneratedObjects(sessions.size(),
        [&](std::span<const std::filesystem::path> paths, std::string &emitError)
        {
            for (std::size_t i = 0; i < sessions.size(); ++i)
            {
                const auto ir = sessions[i]->emitCTranslationUnitIR();
                if (!ir)
                {
                    emitError = "cannot compile the C implementation unit of a single-file library through Clang";
                    return false;
                }
                if (!llvm_backend::emitCppInlineObject(*ir, level, paths[i], emitError)) return false;
            }
            return true;
        }, error);
#else
    (void)compilation; (void)bundle; (void)level;
    error.clear(); return true;
#endif
}

static bool appendCStaticInlineObjects(frontend::ProjectCompilation &compilation,
                                       llvm_backend::ProjectOopObjectBundle &bundle,
                                       llvm_backend::LlvmOptimizationLevel level, std::string &error)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    if (compilation.cppProjectSessions().empty()) { error.clear(); return true; }
    if (!compilation.projectGraph() || !compilation.namespaceFunctionModel())
    { error = "C inline emission requires completed project models"; return false; }
    auto inventory = interop::collectCppSemanticFunctions(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<interop::CppSemanticInventoryFailure>(&inventory))
    { error = "C inline inventory failed: " + failure->message; return false; }
    struct Group {
        const interop::CppInteropSession* session;
        std::vector<interop::CppCInlineIRExport> exports;
        std::vector<interop::CppCInlineIRExport> globals;
    };
    std::vector<Group> groups;
    // T19-039: the symbols of the C complex functions that MIR calls. / Los simbolos de las funciones C complejas
    //     que llama MIR.
    std::optional<std::set<std::string>> calledComplexSymbols;
    for (const auto& entry : std::get<std::vector<interop::CppSemanticInventoryEntry>>(inventory))
    {
        if (!entry.declaration.isCStaticInlineDefinition || !entry.declaration.externalSymbol) continue;
        // EN: T19-039. A C operator or conversion of a `_Complex` carrier is imported whenever an expression could
        //     use it, so it is emitted only when the program calls it: the multiplication and division need
        //     compiler-rt, which a program without complex arithmetic does not link.
        // ES: T19-039. Un operador o conversion C de un portador `_Complex` se importa siempre que una expresion
        //     podria usarlo, asi que se emite solo si el programa lo llama: la multiplicacion y la division necesitan
        //     compiler-rt, que un programa sin aritmetica compleja no enlaza.
        if (entry.declaration.cMacroWrapper.starts_with("__nsc_complex_"))
        {
            if (!calledComplexSymbols)
            {
                calledComplexSymbols.emplace();
                const auto* mir = compilation.oopMirModel();
                const auto functions = compilation.namespaceFunctionModel()->functions();
                std::vector<const frontend::ProjectOopMirNode*> pending;
                if (mir)
                    for (const auto& function : mir->functions())
                        if (function.body) pending.push_back(function.body.get());
                while (!pending.empty())
                {
                    const auto* node = pending.back();
                    pending.pop_back();
                    if (node->namespaceFunctionOrdinal && *node->namespaceFunctionOrdinal < functions.size())
                        calledComplexSymbols->insert(functions[*node->namespaceFunctionOrdinal].mangledName);
                    for (const auto& child : node->children)
                        if (child) pending.push_back(child.get());
                }
            }
            if (!calledComplexSymbols->contains(*entry.declaration.externalSymbol)) continue;
        }
        bool selected = false;
        for (const auto& function : compilation.namespaceFunctionModel()->functions())
            if (function.projectOrdinal == entry.projectOrdinal && function.mangledName == *entry.declaration.externalSymbol)
            { selected = true; break; }
        if (!selected)
            for (const auto& request : compilation.cppTemplateDemands())
                if (request.demand.lookupName == entry.declaration.name &&
                    std::find(request.demand.visibleProjects.begin(), request.demand.visibleProjects.end(), entry.projectOrdinal) != request.demand.visibleProjects.end() &&
                    std::find(request.demand.lookupNamespaces.begin(), request.demand.lookupNamespaces.end(), "") != request.demand.lookupNamespaces.end())
                { selected = true; break; }
        if (!selected) continue;
        const interop::CppInteropSession* session = nullptr;
        for (const auto& project : compilation.cppProjectSessions())
            if (project.projectFile == entry.projectFile && entry.referenceIndex < project.sessions.size())
            { session = project.sessions[entry.referenceIndex].get(); break; }
        if (!session) { error = "C inline function has no matching Clang session"; return false; }
        auto found = std::find_if(groups.begin(), groups.end(),
            [&](const Group& group) { return group.session == session; });
        if (found == groups.end()) { groups.push_back({session, {}, {}}); found = std::prev(groups.end()); }
        // T19-003: a macro wrapper is found by its own C name. / Un envoltorio de macro se busca por su nombre C.
        found->exports.push_back({entry.declaration.cMacroWrapper.empty() ? entry.declaration.name
                                                                          : entry.declaration.cMacroWrapper,
                                  *entry.declaration.externalSymbol});
    }
    auto globalInventory = interop::collectCppSemanticGlobals(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<interop::CppSemanticInventoryFailure>(&globalInventory))
    { error = "C internal global inventory failed: " + failure->message; return false; }
    for (const auto& entry : std::get<std::vector<interop::CppSemanticGlobalEntry>>(globalInventory))
    {
        if (!entry.cLanguage || entry.declaration.externalLinkage) continue;
        const auto symbol = interop::cppCInlineLinkSymbol(entry.projectFile, entry.referenceIndex,
                                                        "global:" + entry.declaration.name);
        const auto states = compilation.namespaceFunctionModel()->states();
        bool selected = std::any_of(states.begin(), states.end(), [&](const auto& state) {
            return state.projectOrdinal == entry.projectOrdinal && state.isCppExternal && state.storageName == symbol;
        });
        if (!selected)
            for (const auto& request : compilation.cppTemplateDemands())
                if (request.demand.lookupName == entry.declaration.name &&
                    std::find(request.demand.visibleProjects.begin(), request.demand.visibleProjects.end(), entry.projectOrdinal) != request.demand.visibleProjects.end() &&
                    std::find(request.demand.lookupNamespaces.begin(), request.demand.lookupNamespaces.end(), "") != request.demand.lookupNamespaces.end())
                { selected = true; break; }
        if (!selected) continue;
        // EN: Item 5.4. A constant macro (`#define ANSWER 42`) is a value with no storage: a precompiled template that
        //     names it asks for nothing to emit. Only value storage and accessors have a C definition.
        // ES: Item 5.4. Una macro constante es un valor sin almacenamiento: una plantilla precompilada que la nombra no
        //     pide nada que emitir. Solo el almacenamiento de valores y las accesoras tienen definicion C.
        if (entry.declaration.macro && entry.declaration.cMacroStorage.empty() &&
            entry.declaration.cMacroAccessor.empty()) continue;
        const interop::CppInteropSession* session = nullptr;
        for (const auto& project : compilation.cppProjectSessions())
            if (project.projectFile == entry.projectFile && entry.referenceIndex < project.sessions.size())
            { session = project.sessions[entry.referenceIndex].get(); break; }
        if (!session) { error = "C internal global has no matching Clang session"; return false; }
        auto found = std::find_if(groups.begin(), groups.end(),
            [&](const Group& group) { return group.session == session; });
        if (found == groups.end()) { groups.push_back({session, {}, {}}); found = std::prev(groups.end()); }
        // EN: T19-041. A macro that is not a constant exports its accessor function under the global's symbol.
        // ES: T19-041. Una macro no constante exporta su funcion accesora con el simbolo de la global.
        if (!entry.declaration.cMacroAccessor.empty())
        {
            found->exports.push_back({entry.declaration.cMacroAccessor, symbol});
            continue;
        }
        // T19-003: a macro value is found by its own C name. / El valor de una macro se busca por su nombre C.
        found->globals.push_back({entry.declaration.cMacroStorage.empty() ? entry.declaration.name
                                                                          : entry.declaration.cMacroStorage, symbol});
    }
    if (groups.empty()) { error.clear(); return true; }
    return bundle.appendGeneratedObjects(groups.size(),
        [&](std::span<const std::filesystem::path> paths, std::string& emitError)
        {
            for (std::size_t i = 0; i < groups.size(); ++i)
                if (!llvm_backend::emitCStaticInlineObject(*groups[i].session, groups[i].exports, groups[i].globals,
                        level, paths[i], emitError)) return false;
            return true;
        }, error);
#else
    (void)compilation; (void)bundle; (void)level;
    error.clear(); return true;
#endif
}

// EN: T10-012. Every C++ symbol the program imports is offered to the Clang sessions of the project; a
//     session emits the ones it defines inline (functions and inline variables), which a library need
//     not export. A symbol is emitted once, by the first session that defines it.
// ES: T10-012. Cada simbolo C++ que importa el programa se ofrece a las sesiones Clang del proyecto; una
//     sesion emite los que define inline (funciones y variables inline), que una biblioteca no tiene
//     por que exportar. Cada simbolo se emite una vez, en la primera sesion que lo define.
static bool appendCppInlineObjects(frontend::ProjectCompilation &compilation,
                                   const frontend::ProjectOopMirModel &mir,
                                   llvm_backend::ProjectOopObjectBundle &bundle,
                                   llvm_backend::LlvmOptimizationLevel level,
                                   llvm_backend::DebugInformationKind debugInformation, std::string &error,
                                   bool referencedOnly)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    error.clear();
    if (compilation.cppProjectSessions().empty()) return true;
    std::vector<std::string> remaining;
    // EN: X2-05. A by-value adapter is generated only when a call reaches it: a call whose by-value records are all
    //     prvalues calls the original function instead, and an unused adapter of several non-trivial records would
    //     still bring Clang's EH cleanup (`__CxxFrameHandler3`) into a link without the CRT.
    // ES: X2-05. Un adaptador por valor se genera solo si una llamada lo alcanza: una llamada cuyos records por valor
    //     son todos prvalues llama a la funcion original, y un adaptador sin uso de varios records no triviales
    //     traeria igual la limpieza EH de Clang a un enlace sin CRT.
    std::set<std::string> called;
    {
        std::vector<const frontend::ProjectOopMirNode*> pending;
        for (const auto& function : mir.functions()) pending.push_back(function.body.get());
        while (!pending.empty())
        {
            const auto* node = pending.back();
            pending.pop_back();
            if (node == nullptr) continue;
            if (!node->calleeName.empty()) called.insert(node->calleeName);
            for (const auto* name : {&node->secondaryCalleeName, &node->allocatorDeallocateCalleeName,
                                     &node->resultSuccessTestCalleeName, &node->resultSuccessExtractorCalleeName,
                                     &node->resultErrorExtractorCalleeName, &node->resultErrorFactoryCalleeName,
                                     &node->resultErrorConversionCalleeName})
                if (!name->empty()) called.insert(*name);
            for (const auto& child : node->children) pending.push_back(child.get());
        }
    }
    const auto* namespaceFunctions = compilation.namespaceFunctionModel();
    for (const auto& function : mir.functions())
    {
        if ((!function.isImportedC && !function.isCppExternal) || function.cppDllImport ||
            !function.importDllName.empty()) continue;
        if (namespaceFunctions && function.namespaceFunctionOrdinal &&
            *function.namespaceFunctionOrdinal < namespaceFunctions->functions().size())
        {
            const auto& symbol = namespaceFunctions->functions()[*function.namespaceFunctionOrdinal];
            if (symbol.cppClangUsr && symbol.cppClangUsr->ends_with("@nsc-byvalue") &&
                !called.contains(function.mangledName)) continue;
        }
        const auto& symbol = function.cAbiName.empty() ? function.mangledName : function.cAbiName;
        if (!symbol.empty()) remaining.push_back(symbol);
    }
    if (compilation.namespaceFunctionModel())
        for (const auto& state : compilation.namespaceFunctionModel()->states())
            if (state.isCppExternal && !state.storageName.empty()) remaining.push_back(state.storageName);
    if (compilation.memberModel())
        for (const auto& member : compilation.memberModel()->members())
            if (member.isCppExternal && !member.cppExternalSymbol.empty()) remaining.push_back(member.cppExternalSymbol);
    std::sort(remaining.begin(), remaining.end());
    remaining.erase(std::unique(remaining.begin(), remaining.end()), remaining.end());
    // EN: L-020/L-026. The imported model lists every C++ function and member of the referenced headers (thousands
    //     with the standard library behind GLM or Assimp), used or not. Only a definition some generated object
    //     leaves undefined has to be emitted; asking Clang for all of them instantiates declarations no program
    //     reaches and crashed the compiler on an empty Main. When the objects cannot be inspected the complete list
    //     is kept, as before.
    // ES: L-020/L-026. El modelo importado lista cada funcion y miembro C++ de los encabezados referidos (miles con
    //     la biblioteca estandar detras de GLM o Assimp), se usen o no. Solo hay que emitir una definicion que algun
    //     objeto generado deja indefinida; pedir todas a Clang instancia declaraciones que ningun programa alcanza
    //     y hacia fallar al compilador con un Main vacio. Si los objetos no se pueden inspeccionar se conserva la
    //     lista completa, como antes.
    // EN: T10-012. Only an executable filters. A library (static or DLL) keeps the complete list: a consumer
    //     instantiates the library's precompiled templates, whose calls to these inline functions are in no object of
    //     the library, and a consumer without the header can take the definitions only from the library.
    // ES: T10-012. Solo un ejecutable filtra. Una biblioteca (estatica o DLL) conserva la lista completa: un
    //     consumidor instancia sus plantillas precompiladas, cuyas llamadas a estas funciones inline no estan en ningun
    //     objeto de la biblioteca, y un consumidor sin el encabezado solo puede tomar las definiciones de ella.
    if (referencedOnly)
    {
        std::vector<std::string> undefined;
        std::string inspectionError;
        bool inspected = true;
        for (const auto& object : bundle.objectFiles())
            if (!llvm_backend::ProjectOopObjectGenerator::collectUndefinedSymbols(object, undefined, inspectionError))
            {
                inspected = false;
                break;
            }
        if (inspected)
        {
            const std::set<std::string> referenced(undefined.begin(), undefined.end());
            std::erase_if(remaining, [&](const std::string& symbol) { return !referenced.contains(symbol); });
        }
    }
    std::vector<std::string> modules;
    const interop::CppDebugInformation cppDebugInformation =
        debugInformation == llvm_backend::DebugInformationKind::Full ? interop::CppDebugInformation::Full :
        debugInformation == llvm_backend::DebugInformationKind::LineTablesOnly ? interop::CppDebugInformation::LineTables :
        interop::CppDebugInformation::None;
    // EN: NSMeta X4-06. A precompiled project's source session (opened from its .nsmeta) generates only the member
    //     adapters a call of the program reaches: a consumer of a precompiled DLL does not link the producer's C++
    //     library, so an unused adapter that calls a non-inline C++ member would stay unresolved.
    // ES: NSMeta X4-06. La sesion de fuente de un proyecto precompilado genera solo los adaptadores de miembro que
    //     alcanza una llamada: un consumidor de una DLL precompilada no enlaza la biblioteca C++ del productor.
    const auto sourceSessionSymbols = [&](const interop::CppProjectSessions& project) {
        if (project.projectFile.extension() != ".nsmeta") return remaining;
        std::vector<std::string> reached;
        for (const auto& symbol : remaining)
            if (!std::string_view(symbol).starts_with(interop::cppMemberThunkPrefix) || called.contains(symbol))
                reached.push_back(symbol);
        return reached;
    };
    for (const auto& project : compilation.cppProjectSessions())
        for (const auto& session : project.sessions)
        {
            if (remaining.empty() || !session) break;
            std::vector<std::string> emitted;
            auto ir = session->emitCppInlineIR(sourceSessionSymbols(project), emitted, cppDebugInformation);
            if (!ir || emitted.empty()) continue;
            modules.push_back(std::move(*ir));
            const std::set<std::string> done(emitted.begin(), emitted.end());
            std::erase_if(remaining, [&](const std::string& symbol) { return done.contains(symbol); });
        }
    // EN: T12-004. The member adapters still requested are generated by the session whose translation unit
    //     defines the derived record.
    // ES: T12-004. Los adaptadores de miembro que siguen pedidos los genera la sesion cuya unidad de
    //     traduccion define el record derivado.
    for (const auto& project : compilation.cppProjectSessions())
        for (const auto& session : project.sessions)
        {
            if (!session || std::none_of(remaining.begin(), remaining.end(), [](const std::string& symbol) {
                    return std::string_view(symbol).starts_with(interop::cppMemberThunkPrefix); })) break;
            std::vector<std::string> emitted;
            auto irs = session->emitCppMemberThunkIR(sourceSessionSymbols(project), emitted);
            for (auto& ir : irs) modules.push_back(std::move(ir));
            const std::set<std::string> done(emitted.begin(), emitted.end());
            std::erase_if(remaining, [&](const std::string& symbol) { return done.contains(symbol); });
        }
    // SE1: a definition the program needs that Clang could not instantiate or generate is reported with the reason
    //     (Clang's diagnostics, or the undefined specialization it reaches), instead of being left undefined for the
    //     linker to report without one. Only the symbols an executable's
    //     objects leave undefined are needed; a library keeps every member, used or not (T10-012), so an unusable
    //     member there stays out silently, as before.
    if (referencedOnly)
    {
        const std::set<std::string> needed(remaining.begin(), remaining.end());
        std::string reported;
        std::set<std::string> seen;
        for (const auto& project : compilation.cppProjectSessions())
            for (const auto& session : project.sessions)
            {
                if (!session) continue;
                for (const auto& failure : session->cppInstantiationFailures())
                {
                    if (!needed.contains(failure.symbol) || !seen.insert(failure.symbol).second) continue;
                    reported += "C/C++ definition '" + failure.declaration + "' (symbol '" + failure.symbol +
                        "') cannot be generated from its C++ header:";
                    for (const auto& diagnostic : failure.diagnostics) reported += "\n  " + diagnostic;
                    reported += "\n";
                }
            }
        if (!reported.empty())
        {
            reported.pop_back();
            error = reported;
            return false;
        }
    }
    // EN: X3-04. The C++ adapter of each NativeSharp class that implements an abstract C++ interface: Clang compiles
    //     its vtable and overrides, which call the C boundaries of the class's methods.
    // ES: X3-04. El adaptador C++ de cada clase NativeSharp que implementa una interfaz C++ abstracta: Clang compila
    //     su vtable y sus sobreescrituras, que llaman a los limites C de los metodos de la clase.
    if (const auto* members = compilation.memberModel(); members && compilation.nameLookup())
        for (const auto& field : members->members())
        {
            if (!field.cppInterfaceTypeOrdinal || field.name != "__nsc_cpp_interface_vptr") continue;
            // NSMeta X4-06: a precompiled class's adapter is in its producer's library. / El adaptador de una clase
            //     precompilada esta en la biblioteca de su productor.
            if (compilation.nameLookup()->namedTypes()[field.declaringTypeOrdinal].isPrecompiled) continue;
            const auto* interface = compilation.nameLookup()->cppImportedType(*field.cppInterfaceTypeOrdinal);
            if (!interface || !interface->clangUsr) { error = "C++ interface has no Clang identity"; return false; }
            const auto classKey = compilation.nameLookup()->namedTypes()[field.declaringTypeOrdinal].identity.key();
            interop::CppInteropSession::CppInterfaceAdapterRequest request;
            request.interfaceUsr = *interface->clangUsr;
            request.adapterName = interop::cppInterfaceAdapterName(classKey, *interface->clangUsr);
            // X3-01: where the adapter lives in the object, for its destroy function. / Donde vive el adaptador.
            for (std::size_t member = 0; member < members->members().size(); ++member)
                if (&members->members()[member] == &field && compilation.objectLayoutModel())
                    if (const auto* layout = compilation.objectLayoutModel()->fieldLayoutForMember(member))
                        request.storageOffset = layout->offset;
            // X3-04: each C++ overload the class implements, matched by its NativeSharp signature; one it does not
            //     override keeps its C++ body. / Cada sobrecarga C++ que implementa la clase, por su firma NativeSharp.
            for (const auto& name : interface->cppInterfaceMethods)
                for (const auto cppOrdinal : members->findMembers(*field.cppInterfaceTypeOrdinal, name))
                {
                    const auto& cpp = members->members()[cppOrdinal];
                    if (cpp.kind != frontend::ClassMemberKind::Method || cpp.isStatic) continue;
                    const frontend::ProjectOopMirFunction* implementation = nullptr;
                    for (const auto member : members->findMembers(field.declaringTypeOrdinal, name))
                    {
                        const auto& own = members->members()[member];
                        if (own.kind != frontend::ClassMemberKind::Method || own.declaredTypeKey != cpp.declaredTypeKey ||
                            own.parameters.size() != cpp.parameters.size() ||
                            !std::equal(own.parameters.begin(), own.parameters.end(), cpp.parameters.begin(),
                                [](const auto& left, const auto& right) {
                                    return left.typeKey == right.typeKey && left.passKind == right.passKind;
                                })) continue;
                        for (const auto& function : mir.functions())
                            if (!function.namespaceFunctionOrdinal && function.memberOrdinal == member)
                                implementation = &function;
                    }
                    if (!implementation) continue;
                    request.methods.emplace_back(name, implementation->mangledName + "__c_boundary");
                    request.methodParameterSpellings.push_back(cpp.cppParameterSpellings);
                }
            std::string reason = "no Clang session declares the interface";
            bool emitted = false;
            for (const auto& project : compilation.cppProjectSessions())
            {
                for (const auto& session : project.sessions)
                    if (session)
                        if (auto ir = session->emitCppInterfaceAdapterIR(request, reason))
                        { modules.push_back(std::move(*ir)); emitted = true; break; }
                if (emitted) break;
            }
            if (!emitted)
            { error = "cannot generate the C++ adapter of '" + classKey + "': " + reason; return false; }
        }
    if (modules.empty()) return true;
    return bundle.appendGeneratedObjects(modules.size(),
        [&](std::span<const std::filesystem::path> paths, std::string& emitError)
        {
            for (std::size_t i = 0; i < modules.size(); ++i)
                if (!llvm_backend::emitCppInlineObject(modules[i], level, paths[i], emitError)) return false;
            return true;
        }, error);
#else
    (void)compilation; (void)mir; (void)bundle; (void)level; (void)debugInformation; (void)referencedOnly;
    error.clear(); return true;
#endif
}

bool appendCppImplicitLifetimeObjects(frontend::ProjectCompilation &compilation,
                                      const frontend::ProjectOopMirModel &mir,
                                      llvm_backend::ProjectOopObjectBundle &bundle,
                                      llvm_backend::LlvmOptimizationLevel level, std::string &error)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    if (compilation.cppProjectSessions().empty()) { error.clear(); return true; }
    if (!compilation.projectGraph() || !compilation.nameLookup() || !compilation.memberModel() ||
        !compilation.constructionModel())
    { error = "C++ lifetime emission requires completed project models"; return false; }
    std::vector<interop::CppImplicitLifetimeEmissionRequest> plan;
    if (!interop::planCppImplicitLifetimeFromValues(*compilation.projectGraph(),
            compilation.cppProjectSessions(), *compilation.nameLookup(), *compilation.memberModel(),
            compilation.constructionModel()->constructions(), mir, plan, error)) return false;
    if (plan.empty()) { error.clear(); return true; }
    return bundle.appendGeneratedObjects(plan.size(),
        [&](std::span<const std::filesystem::path> paths, std::string &emitError)
        {
            std::vector<std::filesystem::path> generated;
            return llvm_backend::emitCppImplicitLifetimeObjects(plan, paths, level, generated, emitError);
        }, error);
#else
    (void)compilation; (void)mir; (void)bundle; (void)level;
    error.clear();
    return true;
#endif
}
using target::BuiltinLayoutKind;

// Interop Foundation: gather the project's `extern C from "<dll>"` declarations
// as (dll -> its symbols), in first-appearance order, for the linker's
// import-library step. The compiler learned no API by name at any point -- this
// is purely the shape the frontend recorded.
std::vector<linker::ExternalImportModule> collectExternalImports(const frontend::ProjectOopMirModel &mirModel)
{
    std::vector<linker::ExternalImportModule> modules;
    ExternalImportListBuilder moduleList(modules);
    bool anyRuntimeBoundImport = false;
    const auto addSymbol = [&moduleList](const std::string &dllName, const std::string &symbol)
    { moduleList.append(dllName, symbol); };
    for (const frontend::ProjectOopMirFunction &function : mirModel.functions())
    {
        if (!function.isImportedC || function.importDllName.empty())
            continue;
        // C1.2 "import identity": an import whose C symbol name is shared by two
        // libraries has NO import-library entry at all -- there is exactly one slot
        // per symbol name in a PE import table and the two would fight over it. The
        // backend binds those at first call instead.
        if (function.importRequiresRuntimeBinding)
        {
            anyRuntimeBoundImport = true;
            continue;
        }
        // The symbol that goes into the import library is the EXTERNAL one
        // (`cAbiName`), never the internal mangled name -- they coincide for a
        // statically resolved import, and this is the line that keeps them from
        // being confused if they ever stop coinciding.
        addSymbol(function.importDllName, function.cAbiName);
    }
    if (anyRuntimeBoundImport)
    {
        // The two entry points every runtime-bound import needs, requested through
        // the SAME door the project's own imports use, so the runtime's single
        // import table merges and deduplicates them (a project that never needs
        // runtime binding never imports them).
        addSymbol("KERNEL32.dll", "LoadLibraryA");
        addSymbol("KERNEL32.dll", "GetProcAddress");
    }
    return modules;
}

// An import library for the packaged name must precede the original import archive.
// Only declarations with an unambiguous Clang origin are added here; other cases
// retain the existing post-link diagnostic instead of selecting an arbitrary DLL.
bool appendCppTlsAliasedFunctionImports(
    const frontend::ProjectCompilation &compilation,
    const std::vector<std::filesystem::path> &runtimeLibraries,
    std::vector<linker::ExternalImportModule> &imports, std::string &error)
{
#ifdef NSC_ENABLE_CPP_INTEROP
    if (!compilation.projectGraph() || !compilation.oopMirModel())
        return true;
    auto runtimeCandidates = runtimeLibraries;
    std::vector<std::filesystem::path> dynamicRuntimes;
    linker::PeExecutableInfo beforeLink;
    if (!appendReferencedCppRuntimes(compilation, beforeLink, runtimeCandidates, dynamicRuntimes, error))
        return false;
    CppTlsRuntimeAliases aliases;
    if (!selectCppTlsRuntimeAliases(compilation, dynamicRuntimes, aliases, error)) return false;
    if (aliases.empty()) return true;
    auto inventory = interop::collectCppSemanticFunctions(*compilation.projectGraph(), compilation.cppProjectSessions());
    if (const auto *failure = std::get_if<interop::CppSemanticInventoryFailure>(&inventory))
    { error = "C/C++ import inventory failed: " + failure->message; return false; }
    std::unordered_set<std::string> required;
    for (const auto &function : compilation.oopMirModel()->functions())
        if (function.isImportedC && function.cppDllImport)
            required.insert(function.mangledName);
    std::unordered_map<std::string, std::string> origins;
    const auto addOrigin = [&](const std::string &name, const std::string &identity) {
        const auto [it, inserted] = origins.emplace(name, identity);
        if (!inserted && it->second != identity) it->second.clear();
    };
    for (const auto &entry : std::get<std::vector<interop::CppSemanticInventoryEntry>>(inventory))
    {
        const auto *symbol = std::get_if<frontend::NamespaceFunctionSymbol>(&entry.projection);
        const std::string name = symbol ? symbol->mangledName : entry.declaration.externalSymbol.value_or("");
        if (!required.contains(name)) continue;
        const auto &references = compilation.projectGraph()->projects()[entry.projectOrdinal].cppLibraryReferences();
        std::string identity;
        if (symbol && entry.referenceIndex < references.size() && !references[entry.referenceIndex].runtimePath.empty())
        {
            const auto &path = references[entry.referenceIndex].runtimePath;
            basic::Sha256Digest digest{};
            std::uintmax_t size = 0;
            if (!basic::sha256File(path, digest, size, error)) return false;
            identity = pathToUtf8(path.filename()) + ":" + basic::sha256Hex(digest);
        }
        addOrigin(name, identity);
    }
    for (const auto &module : compilation.precompiledModules())
    {
        if (module.cppCTypeCatalog.empty()) continue;
        std::vector<interop::CppCRecordSnapshot> records;
        std::vector<interop::CppCEnumSnapshot> enums;
        interop::metadata_detail::CDependencyCatalog dependencies;
        if (!interop::metadata_detail::decodeCTypeCatalogAndDependencies(
                module.cppCTypeCatalog, records, enums, dependencies, error)) return false;
        for (const auto &function : dependencies.functions)
        {
            if (!required.contains(function.linkSymbol)) continue;
            const auto marker = function.referenceIdentity.rfind("#dll:");
            addOrigin(function.linkSymbol, marker == std::string::npos ? std::string{} :
                function.referenceIdentity.substr(marker + 5));
        }
    }
    ExternalImportListBuilder builder(imports);
    for (const auto &[symbol, identity] : origins)
    {
        if (identity.empty()) continue;
        const std::string alias = interop::cppTlsDllAlias(identity);
        if (alias.empty() || std::none_of(aliases.begin(), aliases.end(),
                [&](const auto &item) { return item.second == alias; })) continue;
        const bool claimed = std::any_of(imports.begin(), imports.end(), [&](const auto &module) {
            return foldedName(module.dllName) != foldedName(alias) &&
                std::find(module.symbols.begin(), module.symbols.end(), symbol) != module.symbols.end();
        });
        if (!claimed) builder.append(alias, symbol);
    }
#else
    (void)compilation; (void)runtimeLibraries; (void)imports; (void)error;
#endif
    return true;
}

std::unique_ptr<llvm_backend::ProjectOopObjectBundle> generateProjectObjects(
    frontend::ProjectCompilation &compilation, llvm_backend::DebugInformationKind debugInformation,
    llvm_backend::LlvmOptimizationLevel optimizationLevel,
    const std::vector<llvm_backend::DebugPrefixMap> &debugPrefixMaps,
    llvm_backend::LinkTimeOptimizationMode linkTimeOptimization, std::string &error,
    bool captureThinLtoUnits, std::vector<llvm_backend::ThinLtoLibraryUnits> thinLtoLibraries,
    std::optional<std::vector<std::string>> thinLtoPreservedSymbols,
    bool referencedCppInlineOnly)
{
    llvm_backend::ProjectOopObjectGenerator objectGenerator;
    configureObjectGeneratorProgress(objectGenerator);
    if (activeExecutionScope != nullptr && !activeExecutionScope->addressSanitizerClang.empty())
        objectGenerator.setAddressSanitizer(true);
    objectGenerator.setThinLtoUnitBitcodeCapture(captureThinLtoUnits);
    objectGenerator.setThinLtoLibraryUnits(std::move(thinLtoLibraries));
    // Native objects emitted from Clang sessions are appended after ThinLTO.
    // Their undefined references cannot be scanned before the backend runs,
    // so retain all externally visible definitions for mixed compilations.
    if (!compilation.cppProjectSessions().empty()) thinLtoPreservedSymbols.reset();
    objectGenerator.setThinLtoPreservedSymbols(std::move(thinLtoPreservedSymbols));
    std::unique_ptr<llvm_backend::ProjectOopObjectBundle> objectBundle =
        measureDriverPhase("llvm-object-generation",
                           [&]
                           {
                               return objectGenerator.generate(
                                   *compilation.nameLookup(), *compilation.memberModel(), *compilation.oopMirModel(),
                                   compilation.sourceManager(), debugInformation, optimizationLevel,
                                   effectiveCompilationJobs(), debugPrefixMaps, linkTimeOptimization, error,
                                   &compilation.lifetime().workerPool());
                           });
    if (objectBundle == nullptr)
        return nullptr;
    if (!appendCppImplicitLifetimeObjects(compilation, *compilation.oopMirModel(),
                                          *objectBundle, optimizationLevel, error))
        return nullptr;
    if (!appendCStaticInlineObjects(compilation, *objectBundle, optimizationLevel, error))
        return nullptr;
    if (!appendCImplementationObjects(compilation, *objectBundle, optimizationLevel, error))
        return nullptr;
    if (!appendCppInlineObjects(compilation, *compilation.oopMirModel(), *objectBundle, optimizationLevel,
                                debugInformation, error, referencedCppInlineOnly))
        return nullptr;
    if (!compilation.completeCodeGeneration(error))
        return nullptr;
    return objectBundle;
}

bool prepareExecutableProject(std::string_view inputPath,
                              compilation::CompilationInputManifest &manifest,
                              frontend::ProjectCompilation &compilation,
                              const frontend::ProjectOopMirFunction *&entryFunction,
                               bool &restored, std::ostream &error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase(
            "precompiled-metadata",
            [&] { return configurePrecompiledModules(manifest, compilation, loadError, true); }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: "
              << loadError << '\n';
        return false;
    }
    if (restored) return true;
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        if (!loadError.empty())
            error << "nsc: error: " << loadError << '\n';
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.nameLookup() == nullptr || compilation.memberModel() == nullptr ||
        compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 45.12 OOP executable compilation did not "
                 "produce required lowering models\n";
        return false;
    }
    if (compilation.namespaceFunctionModel() == nullptr)
    {
        error << "nsc: internal error: namespace function model is unavailable" << std::endl;
        return false;
    }
    bool ambiguousEntryPoint = false;
    entryFunction =
        compilation.oopMirModel()->executableEntryPoint(*compilation.namespaceFunctionModel(), ambiguousEntryPoint);
    if (ambiguousEntryPoint)
    {
        error << "nsc: error: OOP executable has multiple int Main() entry points" << std::endl;
        return false;
    }
    if (entryFunction == nullptr)
    {
        error << "nsc: error: OOP executable requires exactly one int Main() "
                 "or int Main(string[] args) function or static method"
              << std::endl;
        return false;
    }
    return true;
}

bool validateSystemImportsWhenRequested(std::span<const linker::ExternalImportModule> externalImports,
                                        std::ostream &error)
{
    if (activeExecutionScope == nullptr || !activeExecutionScope->validateSystemImports) return true;
    std::string validationError;
    if (linker::validateExternalImportExports(externalImports, validationError)) return true;
    error << "nsc: error: system import validation failed: " << validationError << '\n';
    return false;
}

// EN: T16-003. A C or C++ dynamic initializer (`.CRT$XCU`, `.CRT$XIU`) that the link takes, from a static library
//     member or from the C++ code emitted for the program, relies on the C runtime startup to call it. The entry
//     of NativeSharp does not, so the program would read the objects before their construction: the link is
//     rejected, naming the input, unless an executable starts through the C runtime (--crt-startup). A C or C++
//     DLL runs its own initializers.
// ES: T16-003. Un inicializador dinamico de C o C++ (`.CRT$XCU`, `.CRT$XIU`) que toma el enlace, de un miembro de
//     una biblioteca estatica o del codigo C++ emitido para el programa, depende de que el arranque del runtime
//     de C lo llame. La entrada de NativeSharp no lo hace, asi que el programa leeria los objetos antes de
//     construirlos: el enlace se rechaza nombrando la entrada, salvo en un ejecutable que arranca por el runtime
//     de C (--crt-startup). Una DLL C o C++ ejecuta sus propios inicializadores.
bool rejectUnstartedCrtInitializers(std::span<const std::filesystem::path> objects,
                                           std::span<const std::filesystem::path> linkLibraries, bool executable,
                                           std::ostream &error)
{
    if (executable && activeExecutionScope != nullptr && activeExecutionScope->crtStartup) return true;
    std::string input;
    std::string member;
    std::string inspectionError;
    if (!llvm_backend::ProjectOopObjectGenerator::findLinkedCrtInitializers(objects, linkLibraries, input, member,
                                                                           inspectionError))
    {
        error << "nsc: error: C/C++ initializer inspection failed: " << inspectionError << '\n';
        return false;
    }
    if (input.empty()) return true;
    error << "nsc: error: C/C++ library '" << input << "' has dynamic initializers";
    if (!member.empty()) error << " in its linked member '" << member << "'";
    error << ", which only the C runtime startup runs; "
          << (executable ? "build the executable with --crt-startup and the C runtime libraries (--link-lib), or "
                           "reference the library as a DLL\n"
                         : "a NativeSharp DLL does not start the C runtime, so reference the library as a DLL\n");
    return false;
}

// CR3: an executable whose link takes C runtime initializers or terminators (CR1) starts through the C runtime:
//     the startup runs them once before the program and the C runtime's termination runs the exit handlers, the
//     C++ global destructors and the terminators once after it (CR2). The selection is made from the inputs the
//     link takes, as T16-003 inspects them, so it applies to any object or static library member. The C runtime
//     startup libraries of the target are added (appendCrtStartupLibraries) and the executable is linked with
//     lld-link, which links the MSVC C runtime. An executable without such inputs keeps the NativeSharp entry and
//     its link unchanged. --crt-startup still selects the startup explicitly; it also adds the startup libraries
//     when the references identify them.
static bool selectCrtStartup(const frontend::ProjectCompilation &compilation,
                             std::span<const std::filesystem::path> objects,
                             std::vector<std::filesystem::path> &linkLibraries, std::string_view selectedLinker,
                             linker::WindowsExecutableBuilder &builder, std::ostream &error)
{
    const bool requested = activeExecutionScope != nullptr && activeExecutionScope->crtStartup;
    std::string input;
    std::string member;
    if (!requested)
    {
        std::string inspectionError;
        if (!llvm_backend::ProjectOopObjectGenerator::findLinkedCrtInitializers(objects, linkLibraries, input, member,
                                                                               inspectionError))
        {
            error << "nsc: error: C/C++ initializer inspection failed: " << inspectionError << '\n';
            return false;
        }
        if (input.empty()) return true;
    }
    const std::string origin = input + (member.empty() ? std::string() : " (member '" + member + "')");
    if (!requested)
    {
        std::string linkerName;
        if (!selectedLinker.empty() && selectedLinker != "LLD") linkerName = std::string(selectedLinker);
        else if (selectedLinker.empty())
            if (const auto configured = environmentValue("NSC_LINKER"))
            {
                std::string name = std::filesystem::path(*configured).filename().string();
                std::transform(name.begin(), name.end(), name.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (name != "lld-link" && name != "lld-link.exe") linkerName = *configured;
            }
        if (!linkerName.empty())
        {
            error << "nsc: error: C/C++ library '" << origin << "' has initializers that only the C runtime startup "
                  << "runs; the executable starts through the C runtime, which links with lld-link, but the linker "
                  << "'" << linkerName << "' is selected\n";
            return false;
        }
    }
    std::string libraryError;
    std::vector<std::filesystem::path> startupLibraries = linkLibraries;
    if (!appendCrtStartupLibraries(compilation, startupLibraries, libraryError))
    {
        // An explicit --crt-startup names its C runtime libraries itself (--link-lib).
        if (!requested)
        {
            error << "nsc: error: C/C++ library '" << origin << "' has initializers that only the C runtime startup "
                  << "runs, so the executable starts through the C runtime, but " << libraryError << '\n';
            return false;
        }
    }
    else linkLibraries = std::move(startupLibraries);
    builder.setExtraLinkLibraries(linkLibraries);
    builder.setCrtStartup(true);
    if (!requested && selectedLinker.empty()) builder.setLinkerSelection("LLD");
    return true;
}

// EN: T17-005, T17-006. After a failed link, each C/C++ function the program calls that no object defines and
//     no library provides is named with its declaration. When a library defines the same C++ name with another
//     decoration, the header and the library disagree on the declaration (types, convention or qualifiers),
//     which the linker alone reports as a missing symbol.
// ES: T17-005, T17-006. Tras un enlace fallido, cada funcion C/C++ que llama el programa y que ningun objeto
//     define ni ninguna biblioteca da se nombra con su declaracion. Si una biblioteca define el mismo nombre C++
//     con otra decoracion, el encabezado y la biblioteca discrepan en la declaracion (tipos, convencion o
//     calificadores), lo que el enlazador solo informa como simbolo ausente.
void explainMissingCppSymbols(const frontend::ProjectCompilation &compilation,
                                     std::span<const std::filesystem::path> objects,
                                     std::span<const std::filesystem::path> linkLibraries, std::ostream &error)
{
    if (compilation.oopMirModel() == nullptr) return;
    std::vector<std::string> symbols;
    for (const auto &function : compilation.oopMirModel()->functions())
    {
        if ((!function.isImportedC && !function.isCppExternal) || !function.importDllName.empty()) continue;
        const auto &symbol = function.cAbiName.empty() ? function.mangledName : function.cAbiName;
        if (!symbol.empty()) symbols.push_back(symbol);
    }
    // EN: R2-08 (T17-005). An imported C/C++ global variable is explained like a function: its declaration exists
    //     and no linked library defines it. A macro accessor, a constant and a DLL import are not link symbols here.
    // ES: R2-08 (T17-005). Una variable global C/C++ importada se explica como una funcion: su declaracion existe y
    //     ninguna biblioteca enlazada la define. Un accesor de macro, una constante y una importacion de DLL no son
    //     simbolos de enlace aqui.
    std::map<std::string, std::string> globals;
    for (const auto &field : compilation.oopMirModel()->staticFields())
    {
        if (!field.isCppExternal || field.cppDllImport || field.cppMacroAccessor || field.hasConstantInitializer ||
            field.storageSymbol.empty()) continue;
        symbols.push_back(field.storageSymbol);
        globals.emplace(field.storageSymbol, field.debugDisplayName.empty() ? field.name : field.debugDisplayName);
    }
    std::sort(symbols.begin(), symbols.end());
    symbols.erase(std::unique(symbols.begin(), symbols.end()), symbols.end());
    if (symbols.empty()) return;
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> missing;
    std::string inspectionError;
    if (!llvm_backend::ProjectOopObjectGenerator::findMissingLinkSymbols(objects, linkLibraries, symbols, missing,
                                                                        inspectionError))
        return;
    for (const auto &[symbol, sameName] : missing)
    {
        if (const auto global = globals.find(symbol); global != globals.end())
        {
            error << "nsc: error: C/C++ global variable '" << global->second << "' (symbol '" << symbol << "')"
                  << (sameName.empty() ? " is declared by the header but not defined by any linked library\n"
                                       : " is not defined with this declaration: the header and the library disagree "
                                         "on it\n");
            for (const auto &[library, other] : sameName)
                error << "nsc: note: '" << library << "' defines '"
                      << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(other) << "' (symbol '" << other
                      << "')\n";
            continue;
        }
        std::string location;
        if (compilation.namespaceFunctionModel())
            for (const auto &function : compilation.namespaceFunctionModel()->functions())
                if (function.mangledName == symbol && function.cppLocation)
                {
                    location = interop::describeCppSourcePoint(*function.cppLocation);
                    break;
                }
        error << "nsc: error: C/C++ function '" << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(symbol)
              << "' (symbol '" << symbol << "')";
        if (!location.empty()) error << ", declared at " << location << ",";
        // EN: Item 1.9. A wrapper or thunk that NSC generates from the header (`__nsc_` names, macro accessors)
        //     belongs to the code emitted for the program, not to a library: its absence is an emission failure.
        // ES: Item 1.9. Un wrapper o thunk que NSC genera desde el encabezado (nombres `__nsc_`, accesores de
        //     macros) pertenece al codigo emitido para el programa, no a una biblioteca: su ausencia es un fallo de
        //     emision.
        if (symbol.find("__nsc_") != std::string::npos)
        {
            error << " is a wrapper that NSC generates from the C/C++ header, and its code was not emitted; "
                     "this is a NativeSharp compiler defect, not a missing library\n";
            continue;
        }
        if (sameName.empty())
        {
            error << " is not defined by any linked library\n";
            continue;
        }
        error << " is not defined with this declaration: the header and the library disagree on it\n";
        for (const auto &[library, other] : sameName)
            error << "nsc: note: '" << library << "' defines '"
                  << llvm_backend::ProjectOopObjectGenerator::demangleSymbol(other) << "' (symbol '" << other << "')\n";
    }
}

bool prepareStaticLibraryProject(std::string_view inputPath,
                                 compilation::CompilationInputManifest &manifest,
                                 frontend::ProjectCompilation &compilation,
                                 std::vector<std::filesystem::path> &referencedLibraries,
                                 std::vector<std::filesystem::path> &runtimeLibraries,
                                 std::vector<linker::ExternalImportModule> &inheritedImports,
                                 bool &restored, std::ostream &error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase(
            "precompiled-metadata",
            [&] { return configurePrecompiledModules(manifest, compilation, loadError, true); }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: "
              << loadError << '\n';
        return false;
    }
    if (restored) return true;
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        if (!loadError.empty())
            error << "nsc: error: " << loadError << '\n';
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.projectGraph() == nullptr || compilation.nameLookup() == nullptr ||
        compilation.memberModel() == nullptr || compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 46 static-library compilation did not produce required models\n";
        return false;
    }
    const compilation::Project *rootProject = compilation.projectGraph()->rootProject();
    if (rootProject == nullptr || rootProject->outputKind() != compilation::ProjectOutputKind::Library)
    {
        error << "nsc: error: --emit-project-oop-lib requires root OutputType Library or StaticLibrary\n";
        return false;
    }
    std::string referenceError;
    if (!appendValidatedLibraryReferences(compilation, referencedLibraries, runtimeLibraries, referenceError,
                                          &inheritedImports))
    {
        error << "nsc: error: precompiled library reference validation failed: " << referenceError << '\n';
        return false;
    }
    return true;
}

bool stageCppStaticDependencies(const frontend::ProjectCompilation &compilation,
                                const StaticLibraryPublication &publication,
                                ArtifactPublisher &publisher, std::string &error)
{
    interop::LibraryMetadataCodec codec;
    interop::LibraryMetadata metadata;
    if (!codec.read(publication.metadataStage, metadata, error)) return false;
    if (metadata.cppBinaryDependencies.empty()) return true;
    std::vector<interop::LibraryMetadataCppBinaryDependency> current;
    if (!interop::collectCppGraphBinaryMetadataDependencies(*compilation.projectGraph(), current, error)) return false;
    if (current != metadata.cppBinaryDependencies)
    {
        error = "C/C++ binary dependencies changed after metadata generation";
        return false;
    }
    std::unordered_map<std::string, const interop::LibraryMetadataCppBinaryDependency *> declaredRuntimes;
    for (const auto &record : current)
        if (!record.runtimeFileName.empty()) declaredRuntimes.emplace(foldedName(record.runtimeFileName), &record);
    for (const auto &project : compilation.projectGraph()->projects())
        for (const auto &reference : project.cppLibraryReferences())
        {
            if (reference.runtimePath.empty()) continue;
            linker::PeExecutableVerifier verifier;
            if (!verifier.verifyDynamicLibrary(reference.runtimePath))
            {
                error = "invalid C/C++ runtime '" + reference.runtimePath.string() + "': " + verifier.error();
                return false;
            }
            for (const auto &imported : verifier.info().importedLibraries)
            {
                const auto leaf = pathFromUtf8(imported);
                if (leaf.empty() || leaf != leaf.filename() || leaf.has_root_name())
                {
                    error = "invalid DLL import name in C/C++ runtime: " + imported;
                    return false;
                }
                const auto sibling = reference.runtimePath.parent_path() / leaf;
                std::error_code siblingError;
                const bool present = std::filesystem::is_regular_file(sibling, siblingError);
                if (siblingError && siblingError != std::errc::no_such_file_or_directory)
                { error = "cannot inspect C/C++ runtime dependency: " + siblingError.message(); return false; }
                if (!present) continue;
                const auto found = declaredRuntimes.find(foldedName(imported));
                if (found == declaredRuntimes.end())
                {
                    error = "C/C++ runtime dependency must be declared for publication: " + imported;
                    return false;
                }
                basic::Sha256Digest digest{};
                std::uintmax_t size = 0;
                if (!basic::sha256File(sibling, digest, size, error)) return false;
                if (size != found->second->runtimeSize || digest != found->second->runtimeDigest)
                {
                    error = "C/C++ runtime dependency differs from declared runtime: " + imported;
                    return false;
                }
            }
        }
    std::error_code ec;
    const auto outputDirectory = std::filesystem::absolute(publication.destination, ec).parent_path();
    if (ec) { error = "cannot resolve static-library output directory: " + ec.message(); return false; }
    std::unordered_set<std::string> reserved;
    for (const auto &path : {publication.destination, publication.headerDestination, publication.metadataDestination,
                             publication.productSidecarDestination, publication.thinLtoSidecarDestination})
        reserved.insert(foldedPathKey(outputDirectory / path.filename()));
    std::unordered_set<std::string> stagedNames;
    std::vector<std::filesystem::path> staged;
    const auto stageArtifact = [&](const std::filesystem::path &source, std::uint64_t expectedSize,
                                   const basic::Sha256Digest &expectedDigest) {
        const auto destination = outputDirectory / source.filename();
        const auto key = foldedPathKey(destination);
        if (reserved.contains(key))
        {
            error = "C/C++ binary dependency conflicts with a NativeSharp product: " + destination.string();
            return false;
        }
        if (!stagedNames.insert(key).second) return true;
        const auto stage = publication.stage.parent_path() / "cpp-static-dependencies" / source.filename();
        if (!basic::seedArtifactStage(source, stage, error)) return false;
        basic::Sha256Digest digest{};
        std::uintmax_t size = 0;
        if (!basic::sha256File(stage, digest, size, error)) return false;
        if (size != expectedSize || digest != expectedDigest)
        {
            error = "C/C++ binary dependency changed while being staged: " + source.string();
            return false;
        }
        staged.push_back(stage);
        return true;
    };
    std::size_t index = 0;
    for (const auto &project : compilation.projectGraph()->projects())
        for (const auto &reference : project.cppLibraryReferences())
        {
            if (reference.libraryPath.empty()) continue;
            const auto &record = current[index++];
            if (!stageArtifact(reference.libraryPath, record.librarySize, record.libraryDigest)) return false;
            if (!reference.runtimePath.empty() &&
                !stageArtifact(reference.runtimePath, record.runtimeSize, record.runtimeDigest)) return false;
        }
    return publisher.addRuntimeArtifacts(outputDirectory, staged, error, true);
}

bool prepareDynamicLibraryProject(std::string_view inputPath,
                                  compilation::CompilationInputManifest &manifest,
                                  frontend::ProjectCompilation &compilation,
                                  bool &restored, std::ostream &error)
{
    configureProjectExecution(compilation);
    std::string loadError;
    if (!measureDriverPhase(
            "precompiled-metadata",
            [&] { return configurePrecompiledModules(manifest, compilation, loadError, true); }))
    {
        error << "nsc: error: " << loadError << '\n';
        if (!compilation.diagnostics().diagnostics().empty())
            diagnostics::DiagnosticRenderer(compilation.sourceManager()).renderAll(compilation.diagnostics(), error);
        return false;
    }
    if (!restoreCompilationBundle(manifest, restored, loadError))
    {
        error << "nsc: error: compilation bundle restore failed: "
              << loadError << '\n';
        return false;
    }
    if (restored) return true;
    if (!compilation.compileProjectOopMir(pathFromUtf8(inputPath), loadError))
    {
        if (!loadError.empty())
            error << "nsc: error: " << loadError << '\n';
        if (compilation.diagnostics().hasErrors())
        {
            diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
            renderer.renderAll(compilation.diagnostics(), error);
        }
        return false;
    }
    // EN: LKF-108. A successful build still shows its warnings (for example stackalloc in a loop);
    //     only a failed one rendered diagnostics before.
    // ES: LKF-108. Una compilacion correcta tambien muestra sus advertencias (por ejemplo stackalloc
    //     en un bucle); antes solo una fallida mostraba diagnosticos.
    if (compilation.diagnostics().warningCount() != 0U)
    {
        diagnostics::DiagnosticRenderer renderer(compilation.sourceManager());
        renderer.renderAll(compilation.diagnostics(), error);
    }
    if (compilation.projectGraph() == nullptr || compilation.nameLookup() == nullptr ||
        compilation.memberModel() == nullptr || compilation.oopMirModel() == nullptr)
    {
        error << "nsc: error: Stage 47 DLL compilation did not produce required models\n";
        return false;
    }
    const compilation::Project *rootProject = compilation.projectGraph()->rootProject();
    if (rootProject == nullptr || rootProject->outputKind() != compilation::ProjectOutputKind::SharedLibrary)
    {
        error << "nsc: error: --emit-project-oop-dll requires root OutputType SharedLibrary\n";
        return false;
    }
    return true;
}

void collectDynamicMethodExports(const frontend::ProjectCompilation &compilation,
                                 std::span<const frontend::NamedTypeDeclaration> types,
                                 std::span<const frontend::ClassMemberSymbol> members, std::size_t rootProjectOrdinal,
                                 std::vector<std::string> &exportSymbols)
{
    // EN: T08-D19: non-public members named by published templates are part of the consumable surface.
    // ES: T08-D19: los miembros no publicos que nombran las plantillas publicadas son parte de la superficie.
    const auto templateDependencies =
        interop::metadata_detail::templateDependencyMemberOrdinals(compilation, rootProjectOrdinal);
    for (const frontend::ProjectOopMirFunction &function : compilation.oopMirModel()->functions())
    {
        if (function.isLambda || function.destructor || function.declaringTypeOrdinal >= types.size())
            continue;
        // EN: Item 2.8. The constructors and methods of an imported C/C++ type belong to the C/C++ library, or to
        //     the code NSC emits for it; a NativeSharp DLL that uses the type does not export them.
        // ES: Item 2.8. Los constructores y metodos de un tipo C/C++ importado son de la biblioteca C/C++, o del
        //     codigo que NSC emite para ella; una DLL NativeSharp que usa el tipo no los exporta.
        if (function.isCppExternal || function.isImportedC) continue;
        const frontend::NamedTypeDeclaration &type = types[function.declaringTypeOrdinal];
        if (function.isSyntheticImplicitConstructor)
        {
            if (type.projectOrdinal == rootProjectOrdinal &&
                isPubliclyReachableNamedType(types, function.declaringTypeOrdinal))
                exportSymbols.push_back(function.mangledName);
            continue;
        }
        if (function.memberOrdinal >= members.size())
            continue;
        const frontend::ClassMemberSymbol &member = members[function.memberOrdinal];
        if (type.projectOrdinal != rootProjectOrdinal ||
            !isPubliclyReachableNamedType(types, function.declaringTypeOrdinal) ||
            (!hasConsumerCallableAccessibility(member.accessibility) &&
             !templateDependencies.contains(function.memberOrdinal)))
            continue;
        if (function.constructor)
        {
            exportSymbols.push_back(function.mangledName);
            continue;
        }
        if (member.kind != frontend::ClassMemberKind::Method ||
            (!member.isStatic && type.kind != frontend::NamedTypeDeclarationKind::Struct &&
             type.kind != frontend::NamedTypeDeclarationKind::Class &&
             type.kind != frontend::NamedTypeDeclarationKind::Interface) ||
            member.isAbstract || member.isCompilerGenerated || (member.isExternC && !member.isExportedC))
            continue;
        exportSymbols.push_back(function.mangledName);
        if (member.isExportedC)
            exportSymbols.push_back(member.cAbiName);
    }
}

void collectDynamicNamespaceExports(const frontend::ProjectCompilation &compilation, std::size_t rootProjectOrdinal,
                                    std::vector<std::string> &exportSymbols)
{
    if (compilation.namespaceFunctionModel() == nullptr)
        return;
    const auto namespaceFunctions = compilation.namespaceFunctionModel()->functions();
    for (const frontend::ProjectOopMirFunction &function : compilation.oopMirModel()->functions())
    {
        if (!function.namespaceFunctionOrdinal.has_value() ||
            *function.namespaceFunctionOrdinal >= namespaceFunctions.size())
            continue;
        const frontend::NamespaceFunctionSymbol &symbol = namespaceFunctions[*function.namespaceFunctionOrdinal];
        if (symbol.projectOrdinal != rootProjectOrdinal ||
            symbol.accessibility != frontend::NamespaceFunctionAccessibility::Public || function.isImportedC ||
            function.isImportedNative)
            continue;
        exportSymbols.push_back(function.mangledName);
        if (function.isExportedC && !function.cAbiName.empty())
            exportSymbols.push_back(function.cAbiName);
    }
}

void collectDynamicLayoutExports(const frontend::ProjectCompilation &compilation,
                                 std::span<const frontend::NamedTypeDeclaration> types, std::size_t rootProjectOrdinal,
                                 std::vector<std::string> &exportSymbols)
{
    for (const frontend::ProjectOopMirDispatchTable &table : compilation.oopMirModel()->dispatchTables())
    {
        if (table.isImported || table.typeOrdinal >= types.size())
            continue;
        const frontend::NamedTypeDeclaration &type = types[table.typeOrdinal];
        if (type.projectOrdinal == rootProjectOrdinal && !type.isStatic &&
            isPubliclyReachableNamedType(types, table.typeOrdinal))
            exportSymbols.push_back(table.descriptorAccessorName);
    }
    for (const frontend::ProjectOopMirStructLayout &layout : compilation.oopMirModel()->structLayouts())
    {
        if (layout.isImported || !layout.requiresDrop || layout.dropGlueEntryName.empty() ||
            layout.typeOrdinal >= types.size())
            continue;
        const frontend::NamedTypeDeclaration &type = types[layout.typeOrdinal];
        if (type.projectOrdinal == rootProjectOrdinal && isPubliclyReachableNamedType(types, layout.typeOrdinal))
            exportSymbols.push_back(layout.dropGlueEntryName);
    }
}

void collectDynamicStateExports(const frontend::ProjectCompilation &compilation,
                                std::span<const frontend::NamedTypeDeclaration> types,
                                std::span<const frontend::ClassMemberSymbol> members, std::size_t rootProjectOrdinal,
                                std::vector<std::string> &exportSymbols)
{
    const auto templateDependencies =
        interop::metadata_detail::templateDependencyMemberOrdinals(compilation, rootProjectOrdinal);
    for (const frontend::ProjectOopMirStaticField &field : compilation.oopMirModel()->staticFields())
    {
        if (field.isImported || field.isConst || field.declaringTypeOrdinal >= types.size() ||
            field.memberOrdinal >= members.size())
            continue;
        const frontend::NamedTypeDeclaration &type = types[field.declaringTypeOrdinal];
        const frontend::ClassMemberSymbol &member = members[field.memberOrdinal];
        // Item 2.8: a static member of an imported C/C++ type is the library's storage, not a DLL export.
        //     / Un miembro static de un tipo C/C++ importado es almacenamiento de la biblioteca.
        if (member.isCppExternal || member.isImportedC) continue;
        if (type.projectOrdinal == rootProjectOrdinal &&
            isPubliclyReachableNamedType(types, field.declaringTypeOrdinal) &&
            (hasConsumerCallableAccessibility(member.accessibility) ||
             templateDependencies.contains(field.memberOrdinal)))
            exportSymbols.push_back(field.accessorName);
    }
    if (compilation.namespaceFunctionModel() == nullptr)
        return;
    for (const frontend::NamespaceStateSymbol &state : compilation.namespaceFunctionModel()->states())
    {
        if (state.projectOrdinal == rootProjectOrdinal &&
            state.accessibility == frontend::NamespaceFunctionAccessibility::Public && !state.isConst &&
            !state.isPrecompiled && !state.isCppExternal)
            exportSymbols.push_back("__nsc_get_" + state.storageName);
    }
}

bool hasDynamicPublicMetadataSurface(const frontend::ProjectCompilation &compilation,
                                     std::span<const frontend::NamedTypeDeclaration> types,
                                     std::size_t rootProjectOrdinal)
{
    const bool hasPublicType = std::ranges::any_of(
        types,
        [&](const auto &type)
        {
            return type.projectOrdinal == rootProjectOrdinal &&
                   isPubliclyReachableNamedType(types, static_cast<std::size_t>(&type - types.data()));
        });
    const bool hasPublicFunction =
        compilation.namespaceFunctionModel() != nullptr &&
        std::ranges::any_of(compilation.namespaceFunctionModel()->functions(),
                            [&](const auto &function)
                            {
                                return function.projectOrdinal == rootProjectOrdinal &&
                                       function.accessibility == frontend::NamespaceFunctionAccessibility::Public &&
                                       !function.isPrecompiled;
                            });
    const bool hasPublicState =
        compilation.namespaceFunctionModel() != nullptr &&
        std::ranges::any_of(compilation.namespaceFunctionModel()->states(),
                            [&](const auto &state)
                            {
                                return state.projectOrdinal == rootProjectOrdinal &&
                                       state.accessibility == frontend::NamespaceFunctionAccessibility::Public &&
                                       !state.isPrecompiled;
                            });
    const bool hasPublicGeneric =
        compilation.genericModel() != nullptr &&
        std::ranges::any_of(compilation.genericModel()->templates(),
                            [&](const auto &generic)
                            {
                                if (generic.projectOrdinal != rootProjectOrdinal || generic.syntax == nullptr)
                                    return false;
                                return generic.kind == frontend::GenericTemplateKind::Method
                                           ? generic.syntax->hasModifier(lexer::TokenKind::KwPublic)
                                           : generic.syntax->tokenKind() == lexer::TokenKind::KwPublic;
                            });
    return hasPublicType || hasPublicFunction || hasPublicState || hasPublicGeneric;
}

bool collectDynamicLibraryExports(const frontend::ProjectCompilation &compilation,
                                  std::vector<std::string> &exportSymbols, std::ostream &error)
{
    const auto types = compilation.nameLookup()->namedTypes();
    const auto members = compilation.memberModel()->members();
    const std::size_t rootProjectOrdinal = compilation.projectGraph()->projects().size() - 1;
    collectDynamicMethodExports(compilation, types, members, rootProjectOrdinal, exportSymbols);
    collectDynamicNamespaceExports(compilation, rootProjectOrdinal, exportSymbols);
    collectDynamicLayoutExports(compilation, types, rootProjectOrdinal, exportSymbols);
    collectDynamicStateExports(compilation, types, members, rootProjectOrdinal, exportSymbols);
    std::sort(exportSymbols.begin(), exportSymbols.end());
    exportSymbols.erase(std::unique(exportSymbols.begin(), exportSymbols.end()), exportSymbols.end());
    if (!exportSymbols.empty() || hasDynamicPublicMetadataSurface(compilation, types, rootProjectOrdinal))
        return true;
    error << "nsc: error: NativeSharp DLL requires at least one publishable "
             "public type or method in the root project\n";
    return false;
}

} // namespace nativesharp::driver

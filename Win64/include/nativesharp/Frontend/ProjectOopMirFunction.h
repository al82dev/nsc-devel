#pragma once

#include "nativesharp/Interop/CppAbiPlan.h"

#include "nativesharp/Frontend/MemoryContractInfo.h"
#include "nativesharp/Frontend/ProjectOopMirNode.h"
#include "nativesharp/Frontend/ProjectOopMirFunctionAbi.h"
#include "nativesharp/Frontend/ProjectOopMirCleanupRegion.h"
#include "nativesharp/Frontend/ProjectOopMirExceptionFlow.h"
#include "nativesharp/Frontend/ProjectOopMirYieldFact.h"

#include "nativesharp/Language/ErrorSemantics.h"

#include "nativesharp/Frontend/InliningPolicy.h"

#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Frontend/ProjectDestructionModel.h"
#include "nativesharp/Frontend/ProjectInterfaceModel.h"
#include "nativesharp/Frontend/ProjectVirtualDispatchModel.h"
#include "nativesharp/Frontend/TemplateParseCache.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <limits>

namespace nativesharp::frontend
{
// EN: NSC-NEW-029: the asyncFrameParameters slot that holds the receiver of an async or generator
//     instance method. The poll and MoveNext are static, so `this` reaches them through the frame,
//     stored there by the constructor like a parameter.
// ES: NSC-NEW-029: la ranura de asyncFrameParameters que guarda el receptor de un método async o
//     generador de instancia. El poll y MoveNext son estáticos, así que `this` les llega por el
//     frame, donde el constructor lo guarda como un parámetro.
inline constexpr std::size_t kAsyncFrameThisOrdinal = std::numeric_limits<std::size_t>::max();

struct ProjectOopMirFunction final
{
    std::size_t memberOrdinal = 0;
    std::optional<std::size_t> namespaceFunctionOrdinal{};
    std::size_t declaringTypeOrdinal = 0;
    bool constructor = false;
    bool destructor = false;
    bool isStatic = false;
    bool referenceReturn = false;
    bool isNoHeap = false;
    sema::EffectSet effects;
    InliningPolicy inliningPolicy = InliningPolicy::Automatic;
    bool isExportedC = false;
    bool isImportedC = false;
    bool cppDllImport = false;
    bool isVariadic = false;
    bool isImportedNative = false;
    bool isCppExternal = false;
    // EN: T08-D22: an imported C function declared `__vectorcall`; declaration and calls use that convention.
    // ES: T08-D22: una funcion C importada declarada `__vectorcall`; declaracion y llamadas usan esa convencion.
    bool cppVectorCall = false;
    bool cppRegCall = false;
    bool cppPreserveMost = false;
    bool cppPreserveAll = false;
    bool cppPreserveNone = false;
    // Imported C function using the x86-64 System V calling convention.
    bool cppSysVCall = false;
    // X2-05: a C++ factory function; its calls construct in place through its factory constructor, so it is never
    //     declared itself. / Una fabrica C++; sus llamadas construyen en sitio por su constructor de fabrica.
    bool cppFactoryConstruction = false;
    // X2-05: a NativeSharp function returning a non-trivial C++ record constructs it in the caller's storage (sret).
    //     / Una funcion NativeSharp que devuelve un record C++ no trivial lo construye en el almacenamiento del
    //     llamador.
    bool cppConstructedResult = false;
    // X2-05: the parameters (by-value records) whose temporary the callee destroys; the caller clears their drop
    //     flags just before the call. / Los parametros cuyo temporal destruye el llamado.
    std::vector<std::size_t> cppCalleeDestroyedParameters;
    std::vector<std::uint8_t> cppObjectSizeModes;
    // EN: C3-02. The N of each `_BitInt(N)` parameter, then of the result (0 for any other type); empty when none.
    // ES: C3-02. El N de cada parametro `_BitInt(N)` y luego del resultado (0 para otro tipo); vacio si no hay.
    std::vector<std::uint8_t> cppBitIntWidths;
    bool cppSysVRecordArguments = false;
    bool cppSysVDirectRecordReturn = false;
    std::shared_ptr<const interop::abi_plan::Plan> cppAbiPlan;
    std::shared_ptr<const interop::abi_plan::VariadicCallPlan> cppVariadicBasePlan;
    bool isTransportedInlineBody = false;
    bool isSyntheticImplicitConstructor = false;
    std::string importDllName;
    // C1.2 "import identity" -- see ProjectOopHirFunction for the full note.
    bool importRequiresRuntimeBinding = false;
    std::string cAbiName;
    // MM1: the mangled C++ names, separated by '\n', under which this method of a NativeSharp struct is also defined,
    //     because the struct's C++ mirror declares it (`operator()` of a quickSort functor, `getHash()`). / Los nombres
    //     C++ decorados, separados por '\n', con los que este metodo tambien se define.
    std::string cppMirrorSymbols;
    bool isLambda = false;
    std::optional<std::size_t> lambdaOrdinal;
    bool hasClosureEnvironment = false;
    std::vector<std::string> captureTypeKeys;
    std::vector<std::string> captureNames;
    std::vector<MethodLambdaCaptureSourceKind> captureSourceKinds;
    std::vector<language::CaptureMode> captureModes;
    std::vector<bool> captureOwnsValues;
    language::CallableTrait callableTrait = language::CallableTrait::Fn;
    std::uint64_t closureLayoutSize = 0;
    std::uint64_t closureLayoutAlignment = 1;
    std::vector<std::size_t> capturedLocalOrdinals;
    std::vector<std::size_t> capturedParameterOrdinals;
    bool capturesThisCell = false;
    std::string genericSpecializationKey;
    std::string mangledName;
    std::string debugDisplayName;
    std::string returnTypeKey;
    std::string errorTypeKey;
    // NS304-T05-F08: async frame storage selected by [FrameStorage(...)].
    language::FrameStorage frameStorage = language::FrameStorage::CallerStack;
    std::vector<MemoryContractInfo> memoryContracts;
    sema::OwnershipKind returnOwnership = sema::OwnershipKind::None;
    std::uint64_t asyncFrameSize = 0; // poll functions only: bytes needed to hold awaited futures
    // NS304-T05-F04: locals that must survive a suspension, with their byte offset and type key.
    std::vector<std::tuple<std::size_t, std::uint64_t, std::string>> asyncFrameLocals;
    // NS304-T06-F04: generator parameters that must survive a yield (captured into the frame),
    // with their byte offset and type key. parameterOrdinal refers to the ORIGINAL callable.
    std::vector<std::tuple<std::size_t, std::uint64_t, std::string>> asyncFrameParameters;
    // EN: Frame objects (`T value;`) of a coroutine: local ordinal, byte offset of the object storage in the
    //     coroutine frame and the class type key (docs/3.0/main-fixes/18).
    // ES: Objetos de marco (`T value;`) de una corrutina: ordinal del local, desplazamiento del almacenamiento
    //     del objeto en el frame de la corrutina y la clave de tipo de la clase (docs/3.0/main-fixes/18).
    std::vector<std::tuple<std::size_t, std::uint64_t, std::string>> asyncFrameObjects;
    // NS304-T06-F04: true for the generator CONSTRUCTOR (the original callable) — it must allocate
    // the frame and store the parameters so $moveNext/$poll can read them.
    bool isGeneratorConstructor = false;
    // NS304-T06-F04: original callable's parameter type keys (for $moveNext/$poll frame slots).
    std::vector<std::string> generatorParameterTypeKeys;
    std::vector<std::string> parameterNames;
    std::vector<std::string> parameterTypeKeys;
    std::vector<ParameterPassKind> parameterPassKinds{};
    std::vector<sema::OwnershipKind> parameterOwnerships;
    ProjectOopMirFunctionAbi abi;
    std::vector<std::size_t> localOrdinals;
    std::vector<ProjectOopMirCleanupRegion> cleanupRegions;
    ProjectOopMirExceptionFlow exceptionFlow;
    // Rebuilt from current semantic bindings, including after MIR cache restore.
    std::vector<ProjectOopMirYieldFact> asyncYieldFacts;
    std::unique_ptr<ProjectOopMirNode> body;
};
} // namespace nativesharp::frontend

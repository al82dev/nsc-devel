#pragma once

#include "nativesharp/Interop/CppSessionDiagnostic.h"
#include "nativesharp/Interop/CppSessionOptions.h"
#include "nativesharp/Interop/CppFunctionDeclaration.h"
#include "nativesharp/Interop/CppGlobalDeclaration.h"
#include "nativesharp/Interop/CppNamespaceDeclaration.h"
#include "nativesharp/Interop/CppRecordDeclaration.h"
#include "nativesharp/Interop/CppTypeAliasDeclaration.h"
#include "nativesharp/Interop/CppEnumDeclaration.h"
#include "nativesharp/Interop/CppAbiPlan.h"
#include "nativesharp/Interop/CppInteropProjectCache.h"
#include "nativesharp/Basic/Sha256.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <memory>
#include <optional>
#include <variant>
#include <tuple>
#include <vector>

namespace nativesharp::interop
{
enum class CppSessionState
{
    Ready,
    Closing,
    Closed
};
// EN: T17-008. The debug information of C++ code that NSC emits from a session.
// ES: T17-008. La informacion de depuracion del codigo C++ que NSC emite desde una sesion.
enum class CppDebugInformation
{
    None,
    LineTables,
    Full
};

struct CppSessionCloseResult
{
    bool succeeded = true;
    std::string message;
};

struct CppSourceFileContent final
{
    std::filesystem::path path;
    std::uintmax_t size = 0;
    basic::Sha256Digest digest{};
};

enum class CppImplicitLifetimeKind
{
    DefaultConstructor,
    CopyConstructor,
    MoveConstructor,
    Destructor
};

// AB0 S5 (T074): one implicit lifetime member asked of emitImplicitLifetimeIRBatch.
struct CppImplicitLifetimeIRRequest
{
    std::string qualifiedType;
    CppImplicitLifetimeKind kind = CppImplicitLifetimeKind::DefaultConstructor;
};
enum class CppExceptionSpecification
{
    Unresolved,
    NonThrowing,
    PotentiallyThrowing
};

struct CppImplicitLifetimeDeclaration
{
    CppImplicitLifetimeKind kind;
    std::string canonicalFunctionType;
    std::vector<CppFunctionParameter> parameters;
    CppAccess access;
    bool isDeleted;
    bool isTrivial;
    CppExceptionSpecification exceptionSpecification;
    // ABI name only: declaration does not imply an emitted or linkable definition.
    std::optional<std::string> abiSymbol;
    bool dllImport = false;
};

enum class CppSpecialMemberSelectionStatus
{
    Selected,
    MissingOrDeleted,
    Ambiguous
};

struct CppSpecialMemberSelection
{
    CppSpecialMemberSelectionStatus status = CppSpecialMemberSelectionStatus::MissingOrDeleted;
    // Declared member access, not a context-dependent accessibility decision.
    std::optional<CppAccess> access;
    std::optional<bool> isDeleted;
    std::optional<bool> isTrivial;
};

struct CppRecordValueOperations
{
    CppSpecialMemberSelection copyFromConst;
    CppSpecialMemberSelection copyFromMutable;
    CppSpecialMemberSelection destructor;
    CppSpecialMemberSelection defaultConstructor;
    CppSpecialMemberSelection assignFromConst;
    CppSpecialMemberSelection assignFromMutable;
    std::optional<std::string> clangUsr{};
    std::optional<CppSpecialMemberSelection> constructFromRvalue{};
};

// Shared by live and reconstructed observations. Identity, origin, target and
// layout must be verified separately by the caller.
inline bool cppRecordValueOperationsEligible(const CppRecordValueTraits& traits,
                                             const CppRecordValueOperations& operations) noexcept
{
    // EN: T12-001. A trivially copyable record with trivial default construction and destruction is a value
    //     whose bytes are the object, also when it is not standard layout (fields in a base and in the
    //     derived record, mixed access). The call ABI of such a value is still Clang's for each function.
    // ES: T12-001. Un record trivialmente copiable con construccion por defecto y destruccion triviales es un
    //     valor cuyos bytes son el objeto, tambien si no es de disposicion estandar (campos en una base y en
    //     el derivado, acceso mixto). El ABI de llamada de ese valor sigue siendo el de Clang en cada funcion.
    // EN: Item 10.1 (T16). The default constructor no longer takes part: a value whose copy, assignment and
    //     destruction are trivial is transported as bytes; default-initializing a local of a type whose default
    //     constructor is not trivial is rejected where the local is declared.
    // ES: Item 10.1 (T16). El constructor por defecto ya no participa: un valor con copia, asignacion y destruccion
    //     triviales se transporta como bytes; inicializar por defecto un local de un tipo cuyo constructor por
    //     defecto no es trivial se rechaza donde se declara el local.
    if (traits.hasNonLiteralOrVolatileFieldsOrBases || !traits.triviallyCopyable || !traits.trivialDestructor)
    {
        return false;
    }
    const auto valid = [](const CppSpecialMemberSelection& operation)
    {
        return operation.status == CppSpecialMemberSelectionStatus::Selected && operation.access == CppAccess::Public &&
               operation.isDeleted == false && operation.isTrivial == true;
    };
    return valid(operations.copyFromConst) && valid(operations.copyFromMutable) && valid(operations.destructor) &&
           valid(operations.assignFromConst) && valid(operations.assignFromMutable);
}

// EN: Item 10.1 (T16). Passing, returning and copying a value only needs its bytes to be the object: trivially
//     copyable with trivial copy, assignment and destruction. A non-trivial default constructor (`ImVec2() : x(0),
//     y(0) {}`) matters only when NativeSharp default-initializes a local, which still requires construction.
// ES: Item 10.1 (T16). Pasar, devolver y copiar un valor solo necesita que sus bytes sean el objeto: trivialmente
//     copiable con copia, asignacion y destruccion triviales. Un constructor por defecto no trivial solo importa
//     cuando NativeSharp inicializa por defecto un local, que sigue exigiendo construccion.
// VT1: whether a type is literal (usable in constant expressions) says nothing about its bytes. A trivially copyable
//     record whose base has no constexpr constructor is still copied, passed and returned as its bytes, and Clang
//     passes it that way; only a volatile field or base keeps the record out.
inline bool cppRecordValueTransportEligible(const CppRecordValueTraits& traits,
                                            const CppRecordValueOperations& operations) noexcept
{
    if (traits.hasVolatileFieldsOrBases || !traits.triviallyCopyable || !traits.trivialDestructor)
    {
        return false;
    }
    const auto valid = [](const CppSpecialMemberSelection& operation)
    {
        return operation.status == CppSpecialMemberSelectionStatus::Selected && operation.access == CppAccess::Public &&
               operation.isDeleted == false && operation.isTrivial == true;
    };
    // EN: The default constructor may have a body, but it must exist, be public and not deleted: a type that
    //     C++ cannot default-construct (`Small() = delete`, a private one) stays a guarded value.
    // ES: El constructor por defecto puede tener cuerpo, pero debe existir, ser publico y no estar eliminado: un tipo
    //     que C++ no puede construir por defecto sigue siendo un valor protegido.
    const auto& construct = operations.defaultConstructor;
    if (construct.status != CppSpecialMemberSelectionStatus::Selected || construct.access != CppAccess::Public ||
        construct.isDeleted != false)
    {
        return false;
    }
    return valid(operations.copyFromConst) && valid(operations.copyFromMutable) && valid(operations.destructor) &&
           valid(operations.assignFromConst) && valid(operations.assignFromMutable);
}

struct CppCInlineIRExport
{
    std::string name;
    std::string symbol;
};

// Implementations own their compiler state. Snapshots remain valid after close.
// close() is idempotent; no caller may use implementation-specific state after it.
// Callers must keep the session alive during every call and coordinate destruction.
// The Clang implementation serializes calls on the same live session; callers must
// not assume concurrent factory opens or other implementations have that guarantee.
// EN: T13-006. A template argument NativeSharp supplies: a builtin C++ type, a record or enum by its Clang
//     identity, either with pointers, or an integral or bool constant for a non-type parameter.
// ES: T13-006. Un argumento de plantilla que aporta NativeSharp: un tipo C++ basico, un record o enum por su
//     identidad de Clang, con punteros, o una constante integral o bool para un parametro no tipo.
// EN: T13-007, T13-008. A trivial NativeSharp struct given as a C++ template argument: the session declares a
//     C++ struct with the same fields, in order, in namespace `__nsc::<module>::<namespace>`, which NativeSharp
//     maps back to the struct itself. A field is a builtin type, a pointer, or another such struct.
// ES: T13-007, T13-008. Un struct NativeSharp trivial dado como argumento de plantilla C++: la sesion declara un
//     struct C++ con los mismos campos, en orden, en el namespace `__nsc::<modulo>::<namespace>`, que
//     NativeSharp vuelve a asociar con el propio struct. Un campo es un tipo basico, un puntero u otro struct asi.
struct CppNativeStruct;

struct CppNativeStructField
{
    std::string name;
    std::string builtin;
    std::shared_ptr<const CppNativeStruct> structure;
    unsigned pointerDepth = 0;
    // NA1: the extents of a fixed array field (`float[4] xyzw`), outermost first. / Las extensiones de un campo
    //     arreglo fijo, la exterior primero.
    std::vector<std::uint64_t> arrayExtents;
    // NA1: a field of an imported C++ record type, by its Clang USR. / Un campo de un tipo record C++ importado.
    std::optional<std::string> recordUsr;
    // MM2: `T const* f` (a const pointee). / Un apuntado const.
    bool pointeeConst = false;
};

// EN: MM1. A public instance method of a NativeSharp struct declared in its C++ mirror, so a C++ template can call it
//     (`CompareFunc(a, b)` through the call operator, `key.getHash()`, `key.equals(other)`); NativeSharp defines it
//     under the mangled name Clang gives the declaration. A parameter is a builtin scalar, a pointer to one, or a
//     NativeSharp struct or imported C++ record passed by reference (`in` is `const T&`, `ref` is `T&`).
// ES: MM1. Un metodo de instancia publico de un struct NativeSharp declarado en su espejo C++, para que una plantilla
//     C++ lo llame; NativeSharp lo define con el nombre decorado que Clang da a la declaracion.
struct CppNativeStructParameter
{
    std::string builtin;
    std::shared_ptr<const CppNativeStruct> structure;
    std::optional<std::string> recordUsr;
    unsigned pointerDepth = 0;
    bool reference = false;
    bool constReference = false;
    // MM2: `T const* p` (a const pointee). / Un apuntado const.
    bool pointeeConst = false;
};

struct CppNativeStructMethod
{
    std::uint32_t sourceFileId = 0;
    std::uint32_t sourceOffset = 0;
    // The NativeSharp name; `op_Call` is the call operator. / El nombre NativeSharp; `op_Call` es el operador de
    // llamada.
    std::string name;
    std::string returnBuiltin;
    // EN: MM2. A result that is not a builtin scalar: a C++ typedef of one, a C++ record or NativeSharp struct by
    //     value, a pointer, or a reference (`ref readonly T` is `const T&`), spelled as a parameter is.
    // ES: MM2. Un resultado que no es un escalar builtin, escrito como un parametro.
    std::optional<CppNativeStructParameter> result;
    std::vector<CppNativeStructParameter> parameters;
    bool isConst = false;
};

struct CppNativeStruct
{
    std::string moduleName;
    std::vector<std::string> namespaceSegments;
    // NT1: the NativeSharp types the struct is nested in, outermost first; the mirror spells them as C++
    //     namespaces after namespaceSegments. / Los tipos NativeSharp que lo contienen; el espejo los escribe como
    //     namespaces C++.
    std::vector<std::string> containingTypes;
    std::string name;
    std::vector<CppNativeStructField> fields;
    // NA1: the `align(N)` of the NativeSharp struct; 0 for its natural alignment. / El `align(N)` del struct.
    std::uint64_t alignmentBytes = 0;
    // NA2: only declared (an incomplete C++ struct), for an argument that is a pointer to a struct whose layout is
    //     not mirrored (`b3AlignedObjectArray<b3GraphicsInstance*>`): C++ needs no layout to hold `T*`.
    // ES: NA2: solo declarado (struct C++ incompleto), para un argumento puntero a un struct cuyo layout no se espeja.
    bool opaque = false;
    // L-096: true when this opaque mirror represents a NativeSharp reference class (`std::shared_ptr<MyClass>`).
    bool isClass = false;
    // MM1: the methods its mirror declares. / Los metodos que declara su espejo.
    std::vector<CppNativeStructMethod> methods;
    // EN: L-101. A NativeSharp enum given as a C++ template argument (`std::atomic<SFXStatus>`): its mirror is a
    //     scoped C++ enum with the same underlying type and no enumerators, which NativeSharp maps back to the enum.
    // ES: L-101. Un enum NativeSharp dado como argumento de plantilla C++: su espejo es un enum C++ con ambito y el
    //     mismo tipo subyacente, sin enumeradores, que NativeSharp vuelve a asociar con el enum.
    bool isEnum = false;
    std::string enumUnderlying;
    // EN: L-106. The imported C++ record the struct derives from (`struct Vec3 : btVector3`), by its Clang USR: the
    //     mirror derives from it, so its layout starts with the base subobject as NativeSharp's does.
    // ES: L-106. El record C++ importado del que deriva el struct, por su USR de Clang: el espejo deriva de el, asi
    //     que su layout empieza por el subobjeto base como el de NativeSharp.
    std::optional<std::string> baseRecordUsr;
    // EN: L-105. The struct declares a destructor: the mirror declares `~Mirror()`, which NativeSharp defines with the
    //     struct's destructor, so a C++ container destroys its elements as NativeSharp does.
    // ES: L-105. El struct declara un destructor: el espejo declara `~Espejo()`, que NativeSharp define con el
    //     destructor del struct, asi un contenedor C++ destruye sus elementos como NativeSharp.
    bool hasDestructor = false;
};

inline constexpr std::string_view cppNativeStructNamespace = "__nsc";
// EN: L-104. A containing NativeSharp type of a mirror is spelled as the C++ namespace `<Type>__nsc_t`, so it never
//     clashes with the mirror of that type itself (`struct Outer` and `namespace Outer__nsc_t { struct Inner; }`).
// ES: L-104. Un tipo NativeSharp contenedor de un espejo se escribe como el namespace C++ `<Tipo>__nsc_t`, para que no
//     choque con el espejo del propio tipo.
inline constexpr std::string_view cppNativeContainingTypeSuffix = "__nsc_t";

inline std::string cppNativeContainingTypeNamespace(std::string_view type)
{
    return std::string(type) + std::string(cppNativeContainingTypeSuffix);
}

// T13-007: the layout Clang gives a mirror, checked against NativeSharp's. / El layout del espejo segun Clang.
struct CppNativeStructLayout
{
    std::string moduleName;
    std::vector<std::string> namespaceSegments;
    std::vector<std::string> containingTypes; // NT1
    std::string name;
    std::uint64_t sizeBytes = 0;
    std::uint64_t alignmentBytes = 0;
    std::vector<std::uint64_t> fieldOffsets;
    // Mirrored method name, parameter count, mangled symbol, source file id and token offset.
    // The source location identifies the exact NativeSharp declaration even for overloaded methods.
    std::vector<std::tuple<std::string, std::size_t, std::string, std::uint32_t, std::uint32_t>> methodSymbols;
};

struct CppRecordSpecialization;

struct CppTemplateArgument
{
    enum class Kind
    {
        Type,
        Integral,
        Boolean,
        Template,
        NativeStruct,
        FunctionPointer
    };
    Kind kind = Kind::Type;
    // EN: FN1. A FunctionPointer argument (a NativeSharp static function passed to `quickSort(compareFunc)`) is a
    //     pointer to a C function: functionParts[0] is its result type, the rest its parameter types, each a Type
    //     argument. / ES: FN1. Un argumento FunctionPointer (una funcion static NativeSharp pasada a
    //     `quickSort(compareFunc)`) es un puntero a funcion C: functionParts[0] es su tipo de resultado y el resto los
    //     tipos de sus parametros, cada uno un argumento Type.
    std::vector<CppTemplateArgument> functionParts;
    // L-102: a FunctionPointer argument written `fn(params) -> result` is the C++ function type itself
    //     (`std::function<void(irr::video::IImage*)>`), not a pointer to it. / Un argumento FunctionPointer escrito
    //     `fn(params) -> result` es el tipo funcion C++ mismo, no un puntero a el.
    bool functionTypeOnly = false;
    std::string builtin;
    std::optional<std::string> recordUsr;
    // NA3: the qualified C++ name of the record (`tinyxml2::XMLElement`), so a session that does not declare it can
    //     declare it for a pointer argument. / El nombre C++ calificado del record, para que una sesion que no lo
    //     declara pueda declararlo en un argumento puntero.
    std::string recordQualifiedName;
    // B-T01-01: nested member type chain after a record/template specialization (e.g. `std.vector<T>.iterator`).
    std::vector<std::string> nestedMembers;
    unsigned pointerDepth = 0;
    std::int64_t integral = 0;
    // Item 13.6: `integral` holds the bits of an unsigned value above INT64_MAX. / Guarda los bits de un valor sin
    //     signo mayor que INT64_MAX.
    bool integralUnsigned = false;
    bool boolean = false;
    // T13-013: a class template for a template template parameter. / Una plantilla de clase como argumento.
    std::string templateName;
    // T13-005: a call argument passed as an lvalue (`ref`, `in`). / Un argumento de llamada pasado como lvalue.
    bool lvalue = false;
    // L-091: a call argument that is explicitly a prvalue (e.g. a braced initializer or temporary C++ record).
    bool prvalue = false;
    // STL: an `in` argument, a readonly place (`const T&` in a forwarding reference). / Un argumento `in`.
    bool constQualified = false;
    // T13-007: the NativeSharp struct of a NativeStruct argument. / El struct NativeSharp del argumento.
    std::shared_ptr<const CppNativeStruct> nativeStruct;
    // EN: T19-040. For a call to a C function-like macro: the argument as the call wrote it (its NativeSharp tokens,
    //     one space where they were separated), and whether the macro only stringifies or pastes it (`token`), so
    //     it has no type and is not passed as a value.
    // ES: T19-040. Para una llamada a una macro de funcion C: el argumento tal como lo escribio la llamada (sus
    //     tokens NativeSharp, un espacio donde estaban separados), y si la macro solo lo convierte en cadena o lo
    //     pega (`token`), asi que no tiene tipo ni se pasa como valor.
    std::string sourceSpelling;
    bool token = false;
    // EN: C2-05. The argument has no side effects (literals, names that are not volatile C/C++ storage, operators
    //     without assignment or increment, casts, member and index reads): evaluating it once is what C does when the
    //     macro evaluates it several times or conditionally.
    // ES: C2-05. El argumento no tiene efectos (literales, nombres que no son almacenamiento C/C++ volatile,
    //     operadores sin asignacion ni incremento, casts, lecturas de miembros e indices): evaluarlo una vez es lo que
    //     hace C cuando la macro lo evalua varias veces o de forma condicional.
    bool sideEffectFree = false;
    bool cSignedChar = false; // C5-02: a C `signed char` value, kept apart from `char`. / Un valor C `signed char`.
    // EN: VA1. For a call to a C function-like macro: the innermost pointee of a pointer argument is const
    //     (`sbyte const*`), so the wrapper parameter keeps the const and accepts the argument.
    // ES: VA1. Para una llamada a una macro de funcion C: el apuntado mas interno de un argumento puntero es const
    //     (`sbyte const*`), asi el parametro del envoltorio conserva el const y acepta el argumento.
    bool pointeeConst = false;
    // EN: T5. For a record argument that is a class template specialization: its template and arguments, so a
    //     session whose translation unit declares the template but never named that specialization can form the
    //     same record (`glm::vec<3, float, packed_highp>` for a template of `glm/gtx/norm.hpp`).
    std::shared_ptr<const CppRecordSpecialization> recordSpecialization;
};

// EN: T5. A class template specialization described by its template's qualified name and its template
//     arguments. A Type argument names a builtin or a record (by USR, with its own description when it is a
//     specialization too); an Integral or Boolean argument carries its value and its type: `builtin`, or
//     `recordUsr` for an enumeration.
struct CppRecordSpecialization
{
    std::string templateName;
    std::vector<CppTemplateArgument> arguments;
};

// T13-010: the specialization Sema produced, or Clang's diagnostics. / La especializacion de Sema, o sus diagnosticos.
// EN: T19-005. The type an alias template (`template<class X> using A = ...;`) names with some arguments, written
//     as NativeSharp names it: a builtin scalar spelled as C++ does, or a record or enum by its namespaces and
//     enclosing records and its name (a class template specialization by its NativeSharp name); then pointers.
// ES: T19-005. El tipo que nombra una plantilla alias con unos argumentos, escrito como lo nombra NativeSharp: un
//     escalar predefinido con la ortografia de C++, o un record o enum por sus namespaces y records contenedores y
//     su nombre (una especializacion de plantilla de clase por su nombre NativeSharp); luego los punteros.
struct CppTemplateAliasTarget
{
    std::string builtin;
    std::vector<std::string> path;
    unsigned pointerDepth = 0;
};

struct CppTemplateInstantiation
{
    bool instantiated = false;
    std::string name;
    std::optional<std::string> clangUsr{};
    // T19-005: set when the template is an alias template. / Presente cuando la plantilla es una plantilla alias.
    std::optional<CppTemplateAliasTarget> aliasTarget;
    std::vector<std::string> diagnostics;
    // T13-007: the mirrors of NativeSharp structs this session declared. / Los espejos que declaro la sesion.
    std::vector<CppNativeStructLayout> nativeLayouts;
    // EN: T19-040. The C wrapper of a macro call whose expansion depends on the text of the call (`#` or `##`):
    //     that call, and no other, calls it. Empty when the wrapper depends only on the argument types.
    // ES: T19-040. El envoltorio C de una llamada a macro cuya expansion depende del texto de la llamada (`#` o
    //     `##`): esa llamada, y ninguna otra, lo llama. Vacio si el envoltorio depende solo de los tipos.
    std::string cMacroWrapper;
    // X2: for a member function template, the C++ namespaces of its record. / Para una plantilla de funcion
    //     miembro, los namespaces C++ de su record.
    std::optional<std::vector<std::string>> memberNamespace{};
    // True when the expansion depends on volatile builtins (__COUNTER__, __DATE__, __TIME__, __TIMESTAMP__)
    // and therefore must never be served from a cross-run positive cache.
    bool nonCacheable = false;
};

// EN: T14-001. A macro the header defines, as NativeSharp can use it: an object-like macro that expands to a
//     constant is imported as one; a function-like macro or any other expansion is not.
// ES: T14-001. Una macro que define el encabezado, segun la puede usar NativeSharp: una macro de objeto que se
//     expande a una constante se importa como tal; una macro de funcion u otra expansion no.
inline constexpr unsigned kCppVariadicTokenParameters = 0x40000000U;

struct CppMacroName
{
    std::string name;
    bool functionLike = false;
    bool constant = false;
    // EN: T19-040. The parameters a function-like macro uses only with `#` or `##`, or not at all: C does not
    //     evaluate their arguments, so NativeSharp passes them as tokens.
    // ES: T19-040. Los parametros que una macro de funcion usa solo con `#` o `##`, o que no usa: C no evalua sus
    //     argumentos, asi que NativeSharp los pasa como tokens.
    std::vector<unsigned> tokenParameters{};
    // EN: C2-06. In tokenParameters, kCppVariadicTokenParameters + n marks every argument from position n on (the
    //     variable arguments of a macro that only stringifies or pastes __VA_ARGS__) as tokens.
    // ES: C2-06. En tokenParameters, kCppVariadicTokenParameters + n marca como tokens todos los argumentos desde la
    //     posicion n (los argumentos variables de una macro que solo convierte en cadena o pega __VA_ARGS__).
    // EN: C2-02. An object-like macro that expands to a list of arguments (`"$clr.diffuse", 0, 0`): its element
    //     count. Each element is imported as the macro `<name>__nsc_arg<i>`, and a call argument that names the
    //     macro stands for all of them, in order, as the C preprocessor expands it.
    // ES: C2-02. Una macro de objeto que se expande a una lista de argumentos: su numero de elementos. Cada
    //     elemento se importa como la macro `<nombre>__nsc_arg<i>`, y un argumento de llamada que nombra la macro
    //     equivale a todos ellos, en orden, como los expande el preprocesador C.
    std::size_t argumentListCount = 0;
    // EN: C2-03. A macro whose expansion is a brace initializer list: the record types (as NativeSharp spells them)
    //     that Clang accepts it for. Each is imported as `<name>__nsc_init_<type>`.
    // ES: C2-03. Una macro cuya expansion es una lista entre llaves: los tipos record (como los escribe NativeSharp)
    //     para los que Clang la acepta. Cada uno se importa como `<nombre>__nsc_init_<tipo>`.
    std::vector<std::string> braceInitializerTypes{};
};

// C2-06: the NativeSharp site of a macro call. / El sitio NativeSharp de una llamada a macro.
struct CppMacroCallSite
{
    std::string file;
    std::uint32_t line = 0;
};

struct CppMacroCallRequest
{
    std::string name;
    std::vector<CppTemplateArgument> arguments;
    CppMacroCallSite site;
};

struct CppTemplateName
{
    std::string qualifiedName;
    bool function = false;
};

class CppInteropSession
{
public:
    virtual ~CppInteropSession() = default;
    virtual CppSessionState state() const noexcept = 0;

    virtual std::uint64_t astGeneration() const
    {
        return 0;
    }

    virtual CppSessionOptions optionsSnapshot() const = 0;
    virtual std::vector<CppSessionDiagnostic> diagnosticsSnapshot() const = 0;

    // Effective Clang language option, not an inference from the target triple.
    // nullopt means unavailable or that the session has closed.
    virtual std::optional<bool> microsoftVolatileSemantics() const
    {
        return std::nullopt;
    }

    // Empty after close; the count is a control query, not a C++ import API.
    virtual std::optional<std::size_t> topLevelDeclarationCount() const = 0;
    // Initial projection: concrete free functions in namespaces and linkage specifications.
    // nullopt means closed; returned values own their data independently of the session.
    virtual std::optional<std::vector<CppFunctionDeclaration>> freeFunctionsSnapshot() const = 0;

    virtual std::shared_ptr<const std::vector<CppFunctionDeclaration>> freeFunctionsSnapshotShared() const
    {
        auto snapshot = freeFunctionsSnapshot();
        return snapshot ? std::make_shared<std::vector<CppFunctionDeclaration>>(std::move(*snapshot)) : nullptr;
    }

    // Experimental C-only query: the name and canonical type select one declaration in this session.
    // The returned value owns its data; nullopt also covers unsupported ABI plans and closed sessions.
    virtual std::optional<abi_plan::Plan> cFunctionAbiPlan(std::string_view, std::string_view) const
    {
        return std::nullopt;
    }

    // Experimental C-only query for an observed function-pointer typedef.
    // The plan's synthetic symbol is not a linkable function or an emission authorization.
    virtual std::optional<abi_plan::Plan> cFunctionPointerAbiPlan(std::string_view, std::string_view) const
    {
        return std::nullopt;
    }

    // C++ alias query: qualified name, USR and canonical pointer type must identify one declaration.
    // For regcall and sysv_abi; its synthetic symbol is not a linkable function.
    virtual std::optional<abi_plan::Plan> cppFunctionPointerAbiPlan(std::string_view, std::string_view,
                                                                    std::string_view) const
    {
        return std::nullopt;
    }

    // Types must come from this session and describe already-promoted optional
    // arguments. Identity and layout checks are not proof of cross-session ODR
    // equivalence. nullopt includes a closed session or unsupported form.
    virtual std::optional<abi_plan::VariadicCallPlan> cVariadicCallAbiPlan(std::string_view, std::string_view,
                                                                           const std::vector<CppType>&) const
    {
        return std::nullopt;
    }

    // Experimental C-only observation for one variadic function-pointer typedef.
    // Its synthetic symbol is not linkable and the result does not authorize emission.
    virtual std::optional<abi_plan::VariadicCallPlan>
    cVariadicFunctionPointerCallAbiPlan(std::string_view, std::string_view, const std::vector<CppType>&) const
    {
        return std::nullopt;
    }

    // Initial projection of named, non-dependent records; nullopt means closed.
    virtual std::optional<std::vector<CppRecordDeclaration>> recordsSnapshot() const = 0;

    virtual std::shared_ptr<const std::vector<CppRecordDeclaration>> recordsSnapshotShared() const
    {
        auto snapshot = recordsSnapshot();
        return snapshot ? std::make_shared<std::vector<CppRecordDeclaration>>(std::move(*snapshot)) : nullptr;
    }

    // Live C AST observation only: true means a unique, complete, plain record
    // with unqualified builtin or named-record fields, fixed arrays or
    // attribute-free typedefs or named bitfields, and no declaration attributes. This observation
    // alone is not an ABI-equivalence proof.
    virtual std::optional<bool> cRecordHasPlainReplaySyntax(std::string_view) const
    {
        return std::nullopt;
    }

    // Plain, trivial, standard-layout C++ struct without bases or ABI-relevant attributes.
    virtual std::optional<bool> cppRecordHasPlainReplaySyntax(std::string_view) const
    {
        return std::nullopt;
    }

    // As above, for a C record with only Clang's packed attribute.
    virtual std::optional<bool> cRecordHasPackedReplaySyntax(std::string_view) const
    {
        return std::nullopt;
    }

    // A missing value means this session cannot provide an alias snapshot.
    virtual std::optional<std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshot() const
    {
        return std::nullopt;
    }

    virtual std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshotShared() const
    {
        auto snapshot = typeAliasesSnapshot();
        return snapshot ? std::make_shared<std::vector<CppTypeAliasDeclaration>>(std::move(*snapshot)) : nullptr;
    }

    // Includes anonymous enums; this snapshot does not imply semantic import.
    virtual std::optional<std::vector<CppEnumDeclaration>> enumsSnapshot() const
    {
        return std::nullopt;
    }

    virtual std::shared_ptr<const std::vector<CppEnumDeclaration>> enumsSnapshotShared() const
    {
        auto snapshot = enumsSnapshot();
        return snapshot ? std::make_shared<std::vector<CppEnumDeclaration>>(std::move(*snapshot)) : nullptr;
    }

    // Requests declaration from Clang Sema; no body or linkable symbol is implied.
    // nullopt also covers unavailable Sema, ambiguous names and unsupported records.
    virtual std::optional<std::vector<CppImplicitLifetimeDeclaration>>
    implicitLifetimeDeclarations(std::string_view) const
    {
        return std::nullopt;
    }

    // Live C++ Sema selection; nullopt means closed, ambiguous record name,
    // incomplete record or unavailable Sema. This does not authorize a call.
    virtual std::optional<CppRecordValueOperations> recordValueOperations(std::string_view) const
    {
        return std::nullopt;
    }

    // Experimental isolated IR only; no object, linkage, or lifetime integration is implied.
    virtual std::optional<std::string> emitImplicitLifetimeIR(std::string_view, CppImplicitLifetimeKind) const
    {
        return std::nullopt;
    }

    // AB0 S5 (T074): the IR of several implicit lifetime members of this session in ONE module, each with the
    // definition emitImplicitLifetimeIR would give it. Nullopt when any of them cannot be emitted; the caller then
    // falls back to emitImplicitLifetimeIR one by one, which keeps today's behavior and diagnostics. The default
    // has no batch path.
    virtual std::optional<std::string> emitImplicitLifetimeIRBatch(std::span<const CppImplicitLifetimeIRRequest>) const
    {
        return std::nullopt;
    }

    // EN: Item 6.1. IR of every definition of this C translation unit, with their own symbols (a single-file
    //     library compiled with its implementation macro). Nullopt for C++ or a failed code generation.
    // ES: Item 6.1. IR de todas las definiciones de esta unidad C, con sus propios simbolos.
    virtual std::optional<std::string> emitCTranslationUnitIR() const
    {
        return std::nullopt;
    }

    // Isolated C static-inline IR; the caller owns symbol uniqueness and linkage integration.
    virtual std::optional<std::string> emitCStaticInlineIR(const std::vector<CppCInlineIRExport>&,
                                                           const std::vector<CppCInlineIRExport>& = {}) const
    {
        return std::nullopt;
    }

    // T10-012: IR with weak_odr definitions for the requested C++ symbols whose definition is inline in
    // this translation unit (functions and inline variables); `emitted` lists the symbols defined.
    // Symbols without an inline definition are left to the library that defines them.
    // T17-008: `debugInformation` asks Clang for CodeView line tables or full debug information in that IR.
    //     / `debugInformation` pide a Clang tablas de lineas CodeView o depuracion completa en ese IR.
    virtual std::optional<std::string>
    emitCppInlineIR(const std::vector<std::string>&, std::vector<std::string>& emitted,
                    CppDebugInformation debugInformation = CppDebugInformation::None) const
    {
        emitted.clear();
        (void)debugInformation;
        return std::nullopt;
    }

    // T12-01/T12-03: streaming binary bitcode emission in bounded chunks (default 192 symbols/module).
    using CppBitcodeChunkCallback =
        std::function<bool(std::span<const std::uint8_t>, std::span<const std::string>, std::string&)>;

    virtual bool supportsBitcodeEmission() const noexcept
    {
        return false;
    }

    virtual bool emitCppInlineBitcodeChunks(const std::vector<std::string>&, std::vector<std::string>& emitted,
                                            CppDebugInformation debugInformation, const CppBitcodeChunkCallback&,
                                            std::string& error, std::size_t maxSymbolsPerChunk = 192) const
    {
        (void)debugInformation;
        (void)maxSymbolsPerChunk;
        emitted.clear();
        error.clear();
        return true;
    }

    virtual bool emitCppMemberThunkBitcodeChunks(const std::vector<std::string>&, std::vector<std::string>& emitted,
                                                 bool allMembers, const CppBitcodeChunkCallback&, std::string& error,
                                                 std::size_t maxSymbolsPerChunk = 192) const
    {
        (void)allMembers;
        (void)maxSymbolsPerChunk;
        emitted.clear();
        error.clear();
        return true;
    }

    // SE1: the requested definitions that emitting inline IR could not produce: Clang rejected their instantiation,
    //     its code generator discarded their module, or they reach a function template specialization that has no
    //     definition. Each comes with the reason. A caller that needs one of these symbols reports it instead of
    //     leaving the symbol to fail at link time.
    struct CppInstantiationFailure
    {
        std::string symbol;
        std::string declaration;
        std::vector<std::string> diagnostics;
    };

    virtual std::vector<CppInstantiationFailure> cppInstantiationFailures() const
    {
        return {};
    }

    // T12-004: IR modules with weak_odr definitions of the requested member adapters (cppMemberThunkSymbol)
    // for the records of this translation unit; `emitted` lists the adapters defined.
    // UM1: `allMembers` marks a request for every member (a library), not only for the members a call reaches; an
    //     adapter whose member no implicit instantiation can define is then left out.
    virtual std::vector<std::string> emitCppMemberThunkIR(const std::vector<std::string>&,
                                                          std::vector<std::string>& emitted,
                                                          bool allMembers = false) const
    {
        (void)allMembers;
        emitted.clear();
        return {};
    }

    // EN: X3-04. The C++ adapter of a NativeSharp class that implements the abstract C++ interface `interfaceUsr`:
    //     `struct <adapterName> final : Interface { void* self; overrides }` whose override of each method calls the
    //     NativeSharp C boundary given for its name with `self` first, and `extern "C" void* <adapterName>_bind(void*
    //     storage, void* self)`, which constructs it in storage and returns the interface pointer. IR with a weak_odr
    //     bind, or null with the reason (also when the record is not in this translation unit).
    // ES: X3-04. El adaptador C++ de una clase NativeSharp que implementa la interfaz C++ abstracta `interfaceUsr`,
    //     cuyas sobreescrituras llaman al limite C NativeSharp de cada metodo con `self` primero, y su bind.
    struct CppInterfaceAdapterRequest
    {
        std::string interfaceUsr;
        std::string adapterName;
        std::vector<std::pair<std::string, std::string>> methods; // C++ method name, NativeSharp C boundary symbol
        // X3-04: per method, the C++ parameter spellings that select an overload. / Por metodo, las escrituras C++
        //     de los parametros que eligen una sobrecarga.
        std::vector<std::vector<std::string>> methodParameterSpellings;
        // X3-01: the offset of the adapter storage in the NativeSharp object, for `<adapterName>_destroy(void*
        // object)`.
        std::uint64_t storageOffset = 0;
    };

    virtual std::optional<std::string> emitCppInterfaceAdapterIR(const CppInterfaceAdapterRequest&,
                                                                 std::string& error) const
    {
        error = "the session cannot generate C++ interface adapters";
        return std::nullopt;
    }

    virtual std::optional<std::vector<std::uint8_t>> emitCppInterfaceAdapterBitcode(const CppInterfaceAdapterRequest&,
                                                                                    std::string& error) const
    {
        error = "the session cannot generate C++ interface adapters";
        return std::nullopt;
    }

    // AB0 V1 (C1): every interface adapter this session declares, emitted as one object instead of one
    //     each. A session that answers nullopt without writing an error does not support the batch, and
    //     the caller emits the adapters one by one as before; an error means the batch itself failed.
    virtual std::optional<std::vector<std::uint8_t>>
    emitCppInterfaceAdapterBatchBitcode(std::span<const CppInterfaceAdapterRequest>, std::string&) const
    {
        return std::nullopt;
    }

    // T13-006: the class and function templates declared at namespace scope.
    virtual std::vector<CppTemplateName> templatesSnapshot() const
    {
        return {};
    }

    // NSMeta X4-06: whether the record with this Clang USR (or a public base) declares a member function template.
    //     Si el record con este USR de Clang (o una base publica) declara una plantilla de funcion miembro.
    virtual bool recordHasMemberTemplates(std::string_view) const
    {
        return false;
    }

    // MM1: the layouts of the NativeSharp struct mirrors this session has built so far. / Los layouts de los
    //     espejos de structs NativeSharp que esta sesion construyo hasta ahora.
    virtual std::vector<CppNativeStructLayout> nativeStructLayoutsSnapshot() const
    {
        return {};
    }

    // X2: the names of the member function templates the session's records declare. / Los nombres de las
    //     plantillas de funcion miembro que declaran los records de la sesion.
    virtual std::vector<std::string> memberTemplateNames() const
    {
        return {};
    }

    // NSMeta X4-06: whether a namespace of the session declares a variable template. / Si un namespace de la sesion
    //     declara una plantilla de variable.
    virtual bool hasVariableTemplates() const
    {
        return false;
    }

    // STL: whether a function template of this qualified name has a template parameter pack that the first
    //     `explicitCount` explicit arguments do not bind (`make_unique<T>(args...)`), so a call deduces the rest.
    //     Si una plantilla de funcion tiene un paquete que los argumentos explicitos no fijan.
    virtual bool functionTemplateHasUnboundPack(std::string_view, std::size_t) const
    {
        return false;
    }

    // T14-001: the macros of the header and whether each is an imported constant. / Las macros del encabezado.
    virtual std::vector<CppMacroName> macrosSnapshot() const
    {
        return {};
    }

    // EN: NM1. The identifier an object-like macro expands to when its whole expansion is one identifier
    //     (`#define btInverseDynamics btInverseDynamicsBullet3`), or nullopt.
    // ES: NM1. El identificador al que se expande una macro de objeto cuya expansion entera es un identificador.
    virtual std::optional<std::string> identifierMacroExpansion(std::string_view) const
    {
        return std::nullopt;
    }

    // Evaluates one object-like macro in the original translation unit, preserving its Clang type and value.
    // Evalua una macro de objeto en la unidad original, conservando el tipo y el valor de Clang.
    virtual std::optional<CppGlobalDeclaration> evaluateObjectMacroConstant(std::string_view) const
    {
        return std::nullopt;
    }

    virtual std::vector<std::optional<CppGlobalDeclaration>>
    evaluateObjectMacroConstantsBatch(std::span<const std::string> names) const
    {
        std::vector<std::optional<CppGlobalDeclaration>> results;
        results.reserve(names.size());
        for (const auto& name : names)
        {
            results.push_back(evaluateObjectMacroConstant(name));
        }
        return results;
    }

    // EN: C2-04. Evaluates a C/C++ expression written with the header's macros (`LZ4_COMPRESSBOUND(64)`) as an integer
    //     constant expression of the session's language, with the session's options; null when Clang does not accept
    //     it as one. The value is the two's complement bits with the expression's signedness.
    // ES: C2-04. Evalua una expresion C/C++ escrita con las macros del encabezado como expresion constante entera del
    //     lenguaje de la sesion, con sus opciones; nulo si Clang no la acepta como tal.
    virtual std::optional<std::pair<std::uint64_t, bool>> evaluateIntegerConstantExpression(std::string_view) const
    {
        return std::nullopt;
    }

    // EN: X4-04. A C++ variable template specialization that is not a constant (`lib::zero<double>`), written as an
    //     expression: the session declares an accessor to its address and reports it as a global of the returned
    //     name, as for a macro that is not a constant (T19-041). Null when Clang rejects it.
    // ES: X4-04. Una especializacion de plantilla de variable C++ que no es constante: la sesion declara una accesora
    //     a su direccion y la informa como una global con el nombre devuelto, como una macro no constante (T19-041).
    virtual std::optional<std::string> declareVariableTemplateAccessor(std::string_view) const
    {
        return std::nullopt;
    }

    // T13-010: Sema instantiates the template with the arguments; nullopt when it is not a template here.
    virtual std::optional<CppTemplateInstantiation> instantiateTemplate(std::string_view, bool,
                                                                        std::span<const CppTemplateArgument>) const
    {
        return std::nullopt;
    }

    // L-096: Instantiates `std::shared_ptr<ClassMirror>` and declares a `__nsc_rt::__make_shared_class__t...`
    //     factory that wraps a NativeSharp class instance with the runtime `__nsc_destroy_class_object` deleter.
    virtual std::optional<CppTemplateInstantiation> instantiateMakeSharedClass(const CppNativeStruct&) const
    {
        return std::nullopt;
    }

    // EN: AR1. When NativeSharp names a C++ typedef/using alias whose underlying type is an uninstantiated class
    //     template specialization (such as std::ofstream -> std::basic_ofstream<char, std::char_traits<char>>),
    //     complete and instantiate that specialization on demand so it enters the imported record inventory.
    // ES: AR1. Cuando NativeSharp nombra un alias C++ cuya especializacion de plantilla aun no se instancio
    //     (como std::ofstream), se instancia bajo demanda para incorporarla al inventario de records.
    virtual bool instantiateRecordAliasTarget(std::string_view) const
    {
        return false;
    }

    // STL (CTAD): Clang deduces the arguments of the class template with that name from the types of a
    //     construction's arguments (`pair(40, 2)`, with its deduction guides) and instantiates the specialization as
    //     instantiateTemplate does; nullopt when the template or the deduction is not available.
    //     Clang deduce los argumentos de la plantilla de clase de los tipos de los argumentos de una construccion.
    virtual std::optional<CppTemplateInstantiation> deduceClassTemplate(std::string_view,
                                                                        std::span<const CppTemplateArgument>) const
    {
        return std::nullopt;
    }

    // EN: T5. The template and arguments of the class template specialization with this Clang USR, when this
    //     session declares it; nullopt otherwise or when an argument cannot be described.
    virtual std::optional<CppRecordSpecialization> describeRecordSpecialization(std::string_view) const
    {
        return std::nullopt;
    }

    // T13-005: Sema deduces the arguments of the function templates with that name from the types of a call's
    // arguments; nullopt when it declares no such template. Deduced specializations are imported under the
    // template's own name. / Sema deduce los argumentos de las plantillas de funcion con ese nombre a partir de
    // los tipos de los argumentos de una llamada; las especializaciones deducidas se importan con su nombre.
    virtual std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCall(std::string_view, std::span<const CppTemplateArgument>) const
    {
        return std::nullopt;
    }

    // X2: the same with explicit template type arguments first (`m.add<int>(40)`), deducing the rest. / Lo mismo
    //     con argumentos de tipo de plantilla explicitos primero, deduciendo el resto.
    virtual std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCallWithExplicit(std::string_view name, std::span<const CppTemplateArgument> arguments,
                                           std::span<const CppTemplateArgument> explicitArguments) const
    {
        return explicitArguments.empty() ? deduceFunctionTemplateCall(name, arguments) : std::nullopt;
    }

    // EN: C2-06. The same request for a call to a C function-like macro, with the NativeSharp call site: a macro that
    //     expands __FILE__ or __LINE__ describes the site of its invocation, as in C.
    // ES: C2-06. La misma peticion para una llamada a una macro de funcion C, con el sitio de la llamada
    //     NativeSharp: una macro que expande __FILE__ o __LINE__ describe el sitio de su invocacion, como en C.
    virtual std::optional<CppTemplateInstantiation>
    deduceFunctionMacroCall(std::string_view name, std::span<const CppTemplateArgument> arguments,
                            const CppMacroCallSite&) const
    {
        return deduceFunctionTemplateCall(name, arguments);
    }

    virtual std::vector<std::optional<CppTemplateInstantiation>>
    deduceFunctionMacroCallsBatch(std::span<const CppMacroCallRequest> requests) const
    {
        std::vector<std::optional<CppTemplateInstantiation>> results;
        results.reserve(requests.size());
        for (const auto& request : requests)
        {
            results.push_back(deduceFunctionMacroCall(request.name, request.arguments, request.site));
        }
        return results;
    }

    virtual std::optional<std::string> macroDefinitionProvenance(std::string_view) const
    {
        return std::nullopt;
    }

    virtual std::optional<std::string> functionTemplateProvenance(std::string_view) const
    {
        return std::nullopt;
    }

    // Experimental structural comparison only; nullopt means no reliable comparison was possible.
    // A true result is not proof of full ODR or ABI equivalence.
    virtual std::optional<bool> structurallyEquivalentRecord(const CppInteropSession&, std::string_view) const
    {
        return std::nullopt;
    }

    // AB0 T193-T196: the same comparison answered only from data the session already holds (the header index),
    //     never materializing Clang; nullopt means it cannot decide and structurallyEquivalentRecord must be asked.
    virtual std::optional<bool> structurallyEquivalentRecordFromIndex(const CppInteropSession&, std::string_view) const
    {
        return std::nullopt;
    }

    // AB0 IA1: whether this session declares the record with this Clang USR, answered without parsing anything:
    //     a live session looks in its own AST, an indexed one in its header index. nullopt means it cannot tell,
    //     so the caller must try the session. It lets a caller skip the sessions that would only fail.
    virtual std::optional<bool> declaresRecordUsr(std::string_view) const
    {
        return std::nullopt;
    }

    // Microsoft C++ EH type descriptor identity for a complete record in this session.
    // This observes a symbol name only; it does not emit the descriptor or authorize a catch.
    virtual std::optional<std::string> cppExceptionTypeDescriptor(std::string_view) const
    {
        return std::nullopt;
    }

    // Named namespace/file variables; nullopt means closed.
    virtual std::optional<std::vector<CppGlobalDeclaration>> globalsSnapshot() const = 0;

    virtual std::shared_ptr<const std::vector<CppGlobalDeclaration>> globalsSnapshotShared() const
    {
        auto snapshot = globalsSnapshot();
        return snapshot ? std::make_shared<std::vector<CppGlobalDeclaration>>(std::move(*snapshot)) : nullptr;
    }

    // Includes empty and anonymous namespaces; nullopt means closed.
    virtual std::optional<std::vector<CppNamespaceDeclaration>> namespacesSnapshot() const = 0;
    // File names observed by Clang's SourceManager, not a complete cache identity:
    // absent-header probes, virtual buffers and concurrent file changes are not captured.
    virtual std::optional<std::vector<std::filesystem::path>> sourceFilesSnapshot() const = 0;
    // Hashes already-loaded Clang buffers; nullopt also means a buffer is unavailable.
    // This is not a full cache key or a snapshot of files changing concurrently.
    virtual std::optional<std::vector<CppSourceFileContent>> sourceFileContentsSnapshot() const = 0;

    // Fingerprint of the expanded tokens and observed preprocessor decisions.
    // It must be combined with options, file contents and toolchain identity;
    // by itself it is not a complete or validated cache key. nullopt also denotes
    // an unstable builtin such as __TIME__, __DATE__ or __TIMESTAMP__.
    virtual std::optional<basic::Sha256Digest> preprocessingFingerprint() const
    {
        return std::nullopt;
    }

    // EN: T19-003. The analyzed C/C++ source preprocessed by Clang with its macro definitions kept (`-E -dD`),
    //     with line markers, so a precompiled consumer can expand the function-like macros of a published template
    //     without the header; nullopt when it is not available.
    // ES: T19-003. La fuente C/C++ analizada, preprocesada por Clang conservando sus definiciones de macros
    //     (`-E -dD`), con marcas de linea, para que un consumidor precompilado expanda las macros de funcion de una
    //     plantilla publicada sin el encabezado; nullopt si no esta disponible.
    virtual std::optional<std::string> preprocessedSourceWithMacros() const
    {
        return std::nullopt;
    }

    virtual void releaseAst()
    {
    }

    virtual CppSessionCloseResult close() = 0;

    std::optional<CppInteropLibraryIdentity> cacheIdentity() const
    {
        return cacheIdentity_;
    }

    void setCacheIdentity(CppInteropLibraryIdentity identity)
    {
        cacheIdentity_ = std::move(identity);
    }

    // Deterministic digest of specializations/deductions materialized in this session (empty when none).
    virtual std::string activeSpecializationDigest() const
    {
        return {};
    }

    // Lightweight summary of declarations created or mutated by the most recent template/macro call,
    // allowing incremental caches to attribute deltas in O(mutated decls) without rescanning the TU.
    struct MutationRecord
    {
        std::vector<std::string> recordUsrs;
        std::vector<std::string> functionUsrs;
        std::vector<std::string> macroWrappers;
    };

    virtual MutationRecord takeLastMutationRecord() const
    {
        return {};
    }

private:
    std::optional<CppInteropLibraryIdentity> cacheIdentity_;
};

struct CppSessionOpenFailure
{
    std::string phase;
    std::string message;
    std::vector<CppSessionDiagnostic> diagnostics;
};

// A successful alternative must contain a non-null, ready session.
using CppSessionOpenResult = std::variant<std::unique_ptr<CppInteropSession>, CppSessionOpenFailure>;

// AB0 T193-T196: asks each side's index first (in both orders, so a live ClangSession compared with an indexed one
// is still answered by the index) and only then the comparison that may materialize Clang.
inline std::optional<bool> structurallyEquivalentRecordIndexFirst(const CppInteropSession& self,
                                                                  const CppInteropSession& other, std::string_view name)
{
    if (const auto answer = self.structurallyEquivalentRecordFromIndex(other, name))
    {
        return answer;
    }
    if (const auto answer = other.structurallyEquivalentRecordFromIndex(self, name))
    {
        return answer;
    }
    return self.structurallyEquivalentRecord(other, name);
}

} // namespace nativesharp::interop

#include "nativesharp/Interop/CppAbiPlanQueries.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppVariadicAbiValidation.h"
#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/CppImportedEnumNumeric.h"
#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Frontend/ProjectCompilationIndexes.h"
#include "HirLoweringSupport.h"
#include "../Cache/FunctionProducts.h"
#include "../Internal/TypeIndexShadowCheck.h"
#include "Internal/RegularFunctionResult.h"
#include "Internal/StackClassLocalUseFrame.h"
#include "../../LLVM/Internal/CppTlsDllAlias.h"

#include "nativesharp/Sema/EffectContext.h"

#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectMetaprogrammingModel.h"

#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"

#include "nativesharp/AST/AstNodeKind.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <limits>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

namespace nativesharp::frontend
{
namespace
{
template <typename Index, typename Values> void indexValuesBySyntax(Index& index, const Values& values)
{
    index.reserve(values.size());
    for (const auto& value : values)
    {
        index[value.syntax] = &value;
    }
}

std::string hirSpecializationKey(const ast::AstNode* syntax)
{
    constexpr std::string_view kSpecializationPrefix = "stage44-specialization:";
    if (syntax == nullptr || !syntax->auxiliaryText().starts_with(kSpecializationPrefix))
    {
        return {};
    }
    std::string key = syntax->auxiliaryText().substr(kSpecializationPrefix.size());
    if (const std::size_t metadata = key.find(";nsc-meta:"); metadata != std::string::npos)
    {
        key.resize(metadata);
    }
    return key;
}

void appendUniqueOrdinal(std::vector<std::size_t>& values, std::size_t value)
{
    if (std::ranges::find(values, value) == values.end())
    {
        values.push_back(value);
    }
}

// LA UNICA TABLA de las operaciones nucleo que se bajan por el bloque compartido de "llamada
// tipo string" de lowerExpression. Contesta LAS TRES preguntas que hay que hacer sobre una de
// ellas: si entra en el bloque, cuantos operandos toma, y en que nodo HIR se convierte.
//
// POR QUE EXISTE, y es la correccion del 2026-09-02 (arity) ampliada el 2026-09-03 (nodo HIR).
// Antes esto eran TRES cosas separadas dentro de la misma funcion, a cientos de lineas unas de
// otras:
//
//   1) una cadena de `core->kind == ... ||` que decidia si la operacion entraba en el bloque;
//   2) una cadena de if/else-if que le asignaba la aridad, con un `expected = 2U` por omision;
//   3) una cadena de if/else-if que le asignaba el nodo HIR, con `StringConcat` por omision.
//
// Anadir una operacion y olvidar cualquiera de las tres NO daba ningun error, y cada olvido
// fallaba de una forma distinta -- ninguna decia el nombre de la operacion:
//
//   * solo en (1): la aridad caia al 2 por omision. Si la operacion no tomaba dos operandos, el
//     resultado era "Stage 51 string intrinsic received an invalid operand count" -- un mensaje
//     que no nombra ni la operacion ni la lista.
//   * solo en (2): la operacion nunca entraba al bloque, asi que la llamada se quedaba siendo el
//     metodo NativeSharp normal -- el que devuelve -1 o "" como marcador de posicion. Compila,
//     enlaza, ejecuta, y da una respuesta plausible y FALSA. Medido al implementar File.GetSize:
//     el gancho aparecia declarado en el IR y sin una sola llamada.
//   * olvidar (3) era el peor de los tres: la operacion no se quedaba sin nodo, se convertia en
//     `StringConcat`. Es decir, `File.GetSize(ruta)` se habria bajado como una CONCATENACION DE
//     CADENAS. Ningun mensaje, ningun aviso; codigo generado que hace otra cosa.
//
// Con una sola funcion las tres respuestas salen del mismo `case`, asi que no pueden discrepar.
//
// Y EL SWITCH NO TIENE `default` A PROPOSITO. Con -Wswitch (y /WX, que este proyecto usa),
// anadir un enumerador a MethodCoreOperationKind y no tocar esta funcion es un ERROR DE
// COMPILACION que nombra el enumerador que falta. Ese es todo el punto: la comprobacion la hace
// el compilador y no la memoria de quien anade la operacion numero 105. Si la operacion nueva no
// va por este bloque, se pone en el grupo de `std::nullopt` y ya esta -- pero hay que decirlo.
//
// COMPROBADO ANTES DE FUSIONAR, para no fusionar dos cosas que ya discreparan: las 50 operaciones
// autorizadas por (1) y las 49 mapeadas explicitamente en (3) --mas `StringConcat`, que era el
// valor por omision-- eran exactamente el mismo conjunto. Cero codigo muerto, cero operacion sin
// mapeo. La tabla de abajo se derivo de las dos cadenas con un script, no a mano.
//
// LOS COMENTARIOS POR OPERACION son los de las cadenas viejas, movidos aqui tal cual: son la
// historia de por que cada operacion cae donde cae, y se pierden si se quedan en un fichero que ya
// no existe.
std::string sanitize(std::string value)
{
    for (char& ch : value)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) == 0 && ch != '_')
        {
            ch = '_';
        }
    }
    return value;
}

std::string stableSymbolSuffix(std::string_view value)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const char raw : value)
    {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(raw));
        hash *= 1099511628211ULL;
    }
    std::ostringstream stream;
    stream << std::hex << hash;
    return stream.str();
}

// C1.2 "import identity": the INTERNAL name of an import whose C symbol name is shared by two
// libraries. It encodes the identity's library and symbol so the two never collide again, and it
// is never seen by the linker as an external symbol -- the backend gives this name a real body
// that binds the external symbol at first call. The `__nsc_` prefix is already reserved (see
// isReservedStage47CAbiExportName), so no user declaration can land on it.
std::string importIdentityInternalName(std::string_view dllName, std::string_view symbolName)
{
    return "__nsc_import_" + sanitize(std::string(dllName)) + "__" + sanitize(std::string(symbolName));
}

std::string typeSuffix(const ClassMemberSymbol& member)
{
    std::string result;
    for (const MethodParameterSymbol& parameter : member.parameters)
    {
        // C4 "language references": `F(int* p)` and `F(ref int p)` are different members of the
        // language that lower to the same machine signature, so the mangled name has to keep them
        // apart or the two would become one LLVM function.
        if (parameter.passKind != ParameterPassKind::Value)
        {
            result += "__";
            result += parameterPassKindKeyword(parameter.passKind);
        }
        // NSC-LIMIT-009: mismo motivo que en mangleCallable. Un parametro de tipo anidado
        // colapsaba con uno del tipo homonimo de namespace, y dos sobrecargas distintas se
        // convertian en una sola funcion LLVM.
        result += "__" + compilation::symbolFragmentForIdentityKey(parameter.typeKey);
    }
    // Conversion overload identity includes the target type. Without this suffix,
    // `implicit operator A(Source)` and `implicit operator B(Source)` become the same
    // LLVM/COFF symbol even though the language resolves them by the requested target.
    if (member.isUserConversion)
    {
        result += "__to__" + compilation::symbolFragmentForIdentityKey(member.declaredTypeKey);
    }
    return result;
}
} // namespace

// Item 323 deliberately proves only uses that cannot expose the address of the containing class.
// Reading a field copies its value. A FieldAddress is equally safe only while it is the direct
// destination of a store; every other appearance of the local is conservatively an escape.
bool ProjectOopHirModel::stackClassLocalUsesAreSafe(const ProjectOopHirNode* node, const ProjectOopHirNode* declaration,
                                                    std::size_t localOrdinal, const ProjectOopHirNode* parent,
                                                    const ProjectOopHirNode* grandparent, std::size_t childIndex,
                                                    std::size_t parentChildIndex)
{
    using internal::StackClassLocalUseFrame;
    std::vector<StackClassLocalUseFrame> stack;
    stack.push_back(StackClassLocalUseFrame{node, parent, grandparent, childIndex, parentChildIndex});
    while (!stack.empty())
    {
        const StackClassLocalUseFrame frame = stack.back();
        stack.pop_back();
        if (frame.node == nullptr)
        {
            continue;
        }
        if (frame.node != declaration && frame.node->localOrdinal == localOrdinal)
        {
            const bool copiedField = frame.node->kind == ProjectOopHirNodeKind::LocalValue && frame.parent != nullptr &&
                                     frame.parent->kind == ProjectOopHirNodeKind::FieldValue && frame.childIndex == 0;
            const bool directFieldStore =
                frame.node->kind == ProjectOopHirNodeKind::LocalValue && frame.parent != nullptr &&
                frame.parent->kind == ProjectOopHirNodeKind::FieldAddress && frame.childIndex == 0 &&
                frame.grandparent != nullptr && frame.parentChildIndex == 0 &&
                (frame.grandparent->kind == ProjectOopHirNodeKind::Assignment ||
                 frame.grandparent->kind == ProjectOopHirNodeKind::CompoundStore);
            if (!copiedField && !directFieldStore)
            {
                return false;
            }
        }
        for (std::size_t index = frame.node->children.size(); index > 0; --index)
        {
            stack.push_back(StackClassLocalUseFrame{frame.node->children[index - 1U].get(), frame.node, frame.parent,
                                                    index - 1U, frame.childIndex});
        }
    }
    return true;
}

void ProjectOopHirModel::collectLocalDeclarations(ProjectOopHirNode* node,
                                                  std::vector<ProjectOopHirNode*>& declarations)
{
    std::vector<ProjectOopHirNode*> stack;
    stack.push_back(node);
    while (!stack.empty())
    {
        ProjectOopHirNode* current = stack.back();
        stack.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind == ProjectOopHirNodeKind::LocalDeclaration)
        {
            declarations.push_back(current);
        }
        for (auto child = current->children.rbegin(); child != current->children.rend(); ++child)
        {
            stack.push_back(child->get());
        }
    }
}

const ProjectOopHirNode* ProjectOopHirModel::firstUnpromotedObjectConstruction(const ProjectOopHirNode* node)
{
    std::vector<const ProjectOopHirNode*> stack;
    stack.push_back(node);
    while (!stack.empty())
    {
        const ProjectOopHirNode* current = stack.back();
        stack.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind == ProjectOopHirNodeKind::ObjectConstruction && !current->stackPromotedObject)
        {
            return current;
        }
        for (auto child = current->children.rbegin(); child != current->children.rend(); ++child)
        {
            stack.push_back(child->get());
        }
    }
    return nullptr;
}

void ProjectOopHirModel::scanParallelOrdinals(const ProjectOopHirNode* node, std::size_t localFloor,
                                              std::size_t cleanupFloor, std::size_t& localCount,
                                              std::size_t& cleanupCount, std::size_t& regionCount)
{
    std::vector<const ProjectOopHirNode*> stack;
    stack.push_back(node);
    while (!stack.empty())
    {
        const ProjectOopHirNode* current = stack.back();
        stack.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow)
        {
            if (current->localOrdinal.has_value() && *current->localOrdinal >= localFloor)
            {
                localCount = std::max(localCount, *current->localOrdinal - localFloor + 1U);
            }
            if (current->cleanupRegionOrdinal.has_value() && *current->cleanupRegionOrdinal >= cleanupFloor)
            {
                cleanupCount = std::max(cleanupCount, *current->cleanupRegionOrdinal - cleanupFloor + 1U);
            }
        }
        if (current->hirRegionOrdinal.has_value())
        {
            regionCount = std::max(regionCount, *current->hirRegionOrdinal + 1U);
        }
        // EN: LKF-380: an exit path (return, throw, structured exit) can name a synthetic region created
        //     while lowering this body; it is counted and rebased like the region itself.
        // ES: LKF-380: una ruta de salida (return, throw, salida estructurada) puede nombrar una región
        //     sintética creada al bajar este cuerpo; se cuenta y se rebasa como la región misma.
        for (const std::size_t ordinal : current->cleanupRegionOrdinals)
        {
            if (ordinal >= cleanupFloor)
            {
                cleanupCount = std::max(cleanupCount, ordinal - cleanupFloor + 1U);
            }
        }
        for (auto child = current->children.rbegin(); child != current->children.rend(); ++child)
        {
            stack.push_back(child->get());
        }
    }
}

void ProjectOopHirModel::applyParallelOrdinalOffsets(ProjectOopHirNode* node, std::size_t localFloor,
                                                     std::size_t cleanupFloor, std::size_t localOffset,
                                                     std::size_t cleanupOffset, std::size_t regionOffset)
{
    std::vector<ProjectOopHirNode*> stack;
    stack.push_back(node);
    while (!stack.empty())
    {
        ProjectOopHirNode* current = stack.back();
        stack.pop_back();
        if (current == nullptr)
        {
            continue;
        }
        if (current->kind == ProjectOopHirNodeKind::OwnedTemporaryBorrow)
        {
            if (current->localOrdinal.has_value() && *current->localOrdinal >= localFloor)
            {
                *current->localOrdinal += localOffset;
            }
            if (current->cleanupRegionOrdinal.has_value() && *current->cleanupRegionOrdinal >= cleanupFloor)
            {
                *current->cleanupRegionOrdinal += cleanupOffset;
            }
        }
        if (current->hirRegionOrdinal.has_value())
        {
            *current->hirRegionOrdinal += regionOffset;
        }
        if (current->exceptionTargetRegionOrdinal.has_value())
        {
            *current->exceptionTargetRegionOrdinal += regionOffset;
        }
        // LKF-380: synthetic regions named by an exit path move with their region.
        // LKF-380: las regiones sintéticas nombradas por una ruta de salida se mueven con su región.
        for (std::size_t& ordinal : current->cleanupRegionOrdinals)
        {
            if (ordinal >= cleanupFloor)
            {
                ordinal += cleanupOffset;
            }
        }
        for (auto child = current->children.rbegin(); child != current->children.rend(); ++child)
        {
            stack.push_back(child->get());
        }
    }
}

#define NSC_HIR_NODE_KIND_NAMES_01                                                                                     \
    case ProjectOopHirNodeKind::Block:                                                                                 \
        return "block";                                                                                                \
    case ProjectOopHirNodeKind::BlockExpression:                                                                       \
        return "block-expression";                                                                                     \
    case ProjectOopHirNodeKind::LocalDeclaration:                                                                      \
        return "local-declaration";                                                                                    \
    case ProjectOopHirNodeKind::ExpressionStatement:                                                                   \
        return "expression-statement";                                                                                 \
    case ProjectOopHirNodeKind::InlineAssembly:                                                                        \
        return "inline-assembly";                                                                                      \
    case ProjectOopHirNodeKind::InlineAssemblyLine:                                                                    \
        return "inline-assembly-line";                                                                                 \
    case ProjectOopHirNodeKind::InlineAssemblyInput:                                                                   \
        return "inline-assembly-input";                                                                                \
    case ProjectOopHirNodeKind::InlineAssemblyOutput:                                                                  \
        return "inline-assembly-output";                                                                               \
    case ProjectOopHirNodeKind::InlineAssemblyClobber:                                                                 \
        return "inline-assembly-clobber";                                                                              \
    case ProjectOopHirNodeKind::If:                                                                                    \
        return "if";                                                                                                   \
    case ProjectOopHirNodeKind::While:                                                                                 \
        return "while";                                                                                                \
    case ProjectOopHirNodeKind::DoWhile:                                                                               \
        return "do-while";                                                                                             \
    case ProjectOopHirNodeKind::For:                                                                                   \
        return "for";                                                                                                  \
    case ProjectOopHirNodeKind::Switch:                                                                                \
        return "switch";                                                                                               \
    case ProjectOopHirNodeKind::SwitchSection:                                                                         \
        return "switch-section";                                                                                       \
    case ProjectOopHirNodeKind::Break:                                                                                 \
        return "break";                                                                                                \
    case ProjectOopHirNodeKind::Continue:                                                                              \
        return "continue";                                                                                             \
    case ProjectOopHirNodeKind::Return:                                                                                \
        return "return";                                                                                               \
    case ProjectOopHirNodeKind::TryRegion:                                                                             \
        return "try-region";                                                                                           \
    case ProjectOopHirNodeKind::CatchRegion:                                                                           \
        return "catch-region";                                                                                         \
    case ProjectOopHirNodeKind::FinallyRegion:                                                                         \
        return "finally-region";                                                                                       \
    case ProjectOopHirNodeKind::UsingRegion:                                                                           \
        return "using-region";                                                                                         \
    case ProjectOopHirNodeKind::Throw:                                                                                 \
        return "throw";                                                                                                \
    case ProjectOopHirNodeKind::Rethrow:                                                                               \
        return "rethrow";                                                                                              \
    case ProjectOopHirNodeKind::CleanupContinuation:                                                                   \
        return "cleanup-continuation";                                                                                 \
    case ProjectOopHirNodeKind::OwnedParameterCleanup:                                                                 \
        return "owned-parameter-cleanup";                                                                              \
    case ProjectOopHirNodeKind::MoveValue:                                                                             \
        return "move-value";                                                                                           \
    case ProjectOopHirNodeKind::MoveArrayElement:                                                                      \
        return "move-array-element";                                                                                   \
    case ProjectOopHirNodeKind::MoveOwnedField:                                                                        \
        return "move-owned-field";                                                                                     \
    case ProjectOopHirNodeKind::MoveIteratorCurrent:                                                                   \
        return "move-iterator-current";                                                                                \
    case ProjectOopHirNodeKind::OwnedTemporaryBorrow:                                                                  \
        return "owned-temporary-borrow";                                                                               \
    case ProjectOopHirNodeKind::FullExpressionCleanup:                                                                 \
        return "full-expression-cleanup";                                                                              \
    case ProjectOopHirNodeKind::PointerLoad:                                                                           \
        return "pointer-load";                                                                                         \
    case ProjectOopHirNodeKind::RawElementAddress:                                                                     \
        return "raw-element-address";                                                                                  \
    case ProjectOopHirNodeKind::StackAllocation:                                                                       \
        return "stack-allocation";                                                                                     \
    case ProjectOopHirNodeKind::RawAllocation:                                                                         \
        return "raw-allocation";                                                                                       \
    case ProjectOopHirNodeKind::PointerArithmetic:                                                                     \
        return "pointer-arithmetic";                                                                                   \
    case ProjectOopHirNodeKind::ValueConstruction:                                                                     \
        return "value-construction";                                                                                   \
    case ProjectOopHirNodeKind::PlacementConstruction:                                                                 \
        return "placement-construction";                                                                               \
    case ProjectOopHirNodeKind::AggregateInitializer:                                                                  \
        return "aggregate-initializer";

#define NSC_HIR_NODE_KIND_NAMES_02                                                                                     \
    case ProjectOopHirNodeKind::AggregateSpread:                                                                       \
        return "aggregate-spread";                                                                                     \
    case ProjectOopHirNodeKind::AggregateElement:                                                                      \
        return "aggregate-element";                                                                                    \
    case ProjectOopHirNodeKind::TupleDeconstruct:                                                                      \
        return "tuple-deconstruct";                                                                                    \
    case ProjectOopHirNodeKind::TupleDeconstructElement:                                                               \
        return "tuple-deconstruct-element";                                                                            \
    case ProjectOopHirNodeKind::ParameterPack:                                                                         \
        return "parameter-pack";                                                                                       \
    case ProjectOopHirNodeKind::TemporaryAddress:                                                                      \
        return "temporary-address";                                                                                    \
    case ProjectOopHirNodeKind::AddressValue:                                                                          \
        return "address-value";                                                                                        \
    case ProjectOopHirNodeKind::BorrowValue:                                                                           \
        return "borrow-value";                                                                                         \
    case ProjectOopHirNodeKind::ThisValue:                                                                             \
        return "this";                                                                                                 \
    case ProjectOopHirNodeKind::ParameterValue:                                                                        \
        return "parameter-value";                                                                                      \
    case ProjectOopHirNodeKind::LocalValue:                                                                            \
        return "local-value";                                                                                          \
    case ProjectOopHirNodeKind::FieldValue:                                                                            \
        return "field-value";                                                                                          \
    case ProjectOopHirNodeKind::NullConditionalFieldValue:                                                             \
        return "null-conditional-field-value";                                                                         \
    case ProjectOopHirNodeKind::NullConditionalFieldStore:                                                             \
        return "null-conditional-field-store";                                                                         \
    case ProjectOopHirNodeKind::NullConditionalArrayLoad:                                                              \
        return "null-conditional-array-load";                                                                          \
    case ProjectOopHirNodeKind::NullConditionalArrayStore:                                                             \
        return "null-conditional-array-store";                                                                         \
    case ProjectOopHirNodeKind::StaticFieldValue:                                                                      \
        return "static-field-value";                                                                                   \
    case ProjectOopHirNodeKind::NamespaceStateValue:                                                                   \
        return "namespace-state-value";                                                                                \
    case ProjectOopHirNodeKind::ParameterAddress:                                                                      \
        return "parameter-address";                                                                                    \
    case ProjectOopHirNodeKind::LocalAddress:                                                                          \
        return "local-address";                                                                                        \
    case ProjectOopHirNodeKind::FieldAddress:                                                                          \
        return "field-address";                                                                                        \
    case ProjectOopHirNodeKind::FutureFieldAddress:                                                                    \
        return "future-field-address";                                                                                 \
    case ProjectOopHirNodeKind::AwaitFuture:                                                                           \
        return "await-future";                                                                                         \
    case ProjectOopHirNodeKind::SuspendPoint:                                                                          \
        return "suspend-point";                                                                                        \
    case ProjectOopHirNodeKind::PollAddress:                                                                           \
        return "poll-address";                                                                                         \
    case ProjectOopHirNodeKind::YieldValue:                                                                            \
        return "yield-value";                                                                                          \
    case ProjectOopHirNodeKind::YieldBreak:                                                                            \
        return "yield-break";                                                                                          \
    case ProjectOopHirNodeKind::IteratorCurrent:                                                                       \
        return "iterator-current";                                                                                     \
    case ProjectOopHirNodeKind::IteratorMoveNext:                                                                      \
        return "iterator-move-next";                                                                                   \
    case ProjectOopHirNodeKind::IteratorGetEnumerator:                                                                 \
        return "iterator-get-enumerator";                                                                              \
    case ProjectOopHirNodeKind::IteratorDrop:                                                                          \
        return "iterator-drop";                                                                                        \
    case ProjectOopHirNodeKind::IteratorMoveNextAsync:                                                                 \
        return "iterator-move-next-async";                                                                             \
    case ProjectOopHirNodeKind::IteratorCancel:                                                                        \
        return "iterator-cancel";                                                                                      \
    case ProjectOopHirNodeKind::AsyncYieldValue:                                                                       \
        return "async-yield-value";                                                                                    \
    case ProjectOopHirNodeKind::DropFrame:                                                                             \
        return "drop-frame";                                                                                           \
    case ProjectOopHirNodeKind::StaticFieldAddress:                                                                    \
        return "static-field-address";                                                                                 \
    case ProjectOopHirNodeKind::NamespaceStateAddress:                                                                 \
        return "namespace-state-address";                                                                              \
    case ProjectOopHirNodeKind::IntegerConstant:                                                                       \
        return "integer-constant";                                                                                     \
    case ProjectOopHirNodeKind::FloatingConstant:                                                                      \
        return "floating-constant";                                                                                    \
    case ProjectOopHirNodeKind::BooleanConstant:                                                                       \
        return "boolean-constant";

#define NSC_HIR_NODE_KIND_NAMES_03                                                                                     \
    case ProjectOopHirNodeKind::NullConstant:                                                                          \
        return "null-constant";                                                                                        \
    case ProjectOopHirNodeKind::DefaultValue:                                                                          \
        return "default-value";                                                                                        \
    case ProjectOopHirNodeKind::StringLiteral:                                                                         \
        return "string-literal";                                                                                       \
    case ProjectOopHirNodeKind::Utf8StringLiteral:                                                                     \
        return "utf8-string-literal";                                                                                  \
    case ProjectOopHirNodeKind::ArrayAllocation:                                                                       \
        return "array-allocation";                                                                                     \
    case ProjectOopHirNodeKind::RangeArrayAllocation:                                                                  \
        return "range-array-allocation";                                                                               \
    case ProjectOopHirNodeKind::ArrayLength:                                                                           \
        return "array-length";                                                                                         \
    case ProjectOopHirNodeKind::ArrayElementValue:                                                                     \
        return "array-element-value";                                                                                  \
    case ProjectOopHirNodeKind::SimdMaskElementValue:                                                                  \
        return "simd-mask-element-value";                                                                              \
    case ProjectOopHirNodeKind::VaStart:                                                                               \
        return "va-start";                                                                                             \
    case ProjectOopHirNodeKind::VaEnd:                                                                                 \
        return "va-end";                                                                                               \
    case ProjectOopHirNodeKind::VaCopy:                                                                                \
        return "va-copy";                                                                                              \
    case ProjectOopHirNodeKind::VaArg:                                                                                 \
        return "va-arg";                                                                                               \
    case ProjectOopHirNodeKind::ArrayElementAddress:                                                                   \
        return "array-element-address";                                                                                \
    case ProjectOopHirNodeKind::RangeArrayElementValue:                                                                \
        return "range-array-element-value";                                                                            \
    case ProjectOopHirNodeKind::RangeArrayElementAddress:                                                              \
        return "range-array-element-address";                                                                          \
    case ProjectOopHirNodeKind::RangeSlice:                                                                            \
        return "range-slice";                                                                                          \
    case ProjectOopHirNodeKind::StringLength:                                                                          \
        return "string-length";                                                                                        \
    case ProjectOopHirNodeKind::StringElementValue:                                                                    \
        return "string-element-value";                                                                                 \
    case ProjectOopHirNodeKind::EnumName:                                                                              \
        return "enum-name";                                                                                            \
    case ProjectOopHirNodeKind::StringConcat:                                                                          \
        return "string-concat";                                                                                        \
    case ProjectOopHirNodeKind::StringEquals:                                                                          \
        return "string-equals";                                                                                        \
    case ProjectOopHirNodeKind::StringSubstring:                                                                       \
        return "string-substring";                                                                                     \
    case ProjectOopHirNodeKind::StringCharacterPointer:                                                                \
        return "string-character-pointer";                                                                             \
    case ProjectOopHirNodeKind::StringFromCharArray:                                                                   \
        return "string-from-char-array";                                                                               \
    case ProjectOopHirNodeKind::StringViewFromString:                                                                  \
        return "string-view-from-string";                                                                              \
    case ProjectOopHirNodeKind::SpanFromArray:                                                                         \
        return "span-from-array";                                                                                      \
    case ProjectOopHirNodeKind::ReadOnlySpanFromArray:                                                                 \
        return "readonly-span-from-array";                                                                             \
    case ProjectOopHirNodeKind::SpanFromFixedArray:                                                                    \
        return "span-from-fixed-array";                                                                                \
    case ProjectOopHirNodeKind::ReadOnlySpanFromFixedArray:                                                            \
        return "readonly-span-from-fixed-array";                                                                       \
    case ProjectOopHirNodeKind::CoreConsoleWriteLine:                                                                  \
        return "core-console-writeline";                                                                               \
    case ProjectOopHirNodeKind::CoreConsoleReadLine:                                                                   \
        return "core-console-readline";                                                                                \
    case ProjectOopHirNodeKind::AggregateEquals:                                                                       \
        return "aggregate-equals";                                                                                     \
    case ProjectOopHirNodeKind::AggregateHash:                                                                         \
        return "aggregate-hash";                                                                                       \
    case ProjectOopHirNodeKind::CoreObjectTypeName:                                                                    \
        return "core-object-type-name";                                                                                \
    case ProjectOopHirNodeKind::CoreObjectReferenceHash:                                                               \
        return "core-object-reference-hash";                                                                           \
    case ProjectOopHirNodeKind::CoreClockQueryCounter:                                                                 \
        return "core-clock-query-counter";                                                                             \
    case ProjectOopHirNodeKind::CoreClockQueryFrequency:                                                               \
        return "core-clock-query-frequency";                                                                           \
    case ProjectOopHirNodeKind::CoreClockQuerySystemFileTime:                                                          \
        return "core-clock-query-system-filetime";                                                                     \
    case ProjectOopHirNodeKind::CoreEnvironmentTickCount64:                                                            \
        return "core-environment-tick-count64";                                                                        \
    case ProjectOopHirNodeKind::CoreEnvironmentProcessorCount:                                                         \
        return "core-environment-processor-count";                                                                     \
    case ProjectOopHirNodeKind::CoreEnvironmentExit:                                                                   \
        return "core-environment-exit";                                                                                \
    case ProjectOopHirNodeKind::CoreEnvironmentGetVariable:                                                            \
        return "core-environment-get-variable";                                                                        \
    case ProjectOopHirNodeKind::CoreEnvironmentSetVariable:                                                            \
        return "core-environment-set-variable";                                                                        \
    case ProjectOopHirNodeKind::CoreFileExists:                                                                        \
        return "core-file-exists";

#define NSC_HIR_NODE_KIND_NAMES_04                                                                                     \
    case ProjectOopHirNodeKind::CoreFileDelete:                                                                        \
        return "core-file-delete";                                                                                     \
    case ProjectOopHirNodeKind::CoreDirectoryExists:                                                                   \
        return "core-directory-exists";                                                                                \
    case ProjectOopHirNodeKind::CoreDirectoryCreate:                                                                   \
        return "core-directory-create";                                                                                \
    case ProjectOopHirNodeKind::CoreFileReadAllText:                                                                   \
        return "core-file-read-all-text";                                                                              \
    case ProjectOopHirNodeKind::CoreFileGetSize:                                                                       \
        return "core-file-get-size";                                                                                   \
    case ProjectOopHirNodeKind::CoreFileReadAllBytes:                                                                  \
        return "core-file-read-all-bytes";                                                                             \
    case ProjectOopHirNodeKind::CoreFileReadBytes:                                                                     \
        return "core-file-read-bytes";                                                                                 \
    case ProjectOopHirNodeKind::CoreFileWriteAllBytes:                                                                 \
        return "core-file-write-all-bytes";                                                                            \
    case ProjectOopHirNodeKind::CoreEnvironmentCurrentDirectory:                                                       \
        return "core-environment-current-directory";                                                                   \
    case ProjectOopHirNodeKind::CoreProcessRun:                                                                        \
        return "core-process-run";                                                                                     \
    case ProjectOopHirNodeKind::CoreFileWriteAllText:                                                                  \
        return "core-file-write-all-text";                                                                             \
    case ProjectOopHirNodeKind::CoreFileAppendAllText:                                                                 \
        return "core-file-append-all-text";                                                                            \
    case ProjectOopHirNodeKind::CoreDirectoryDelete:                                                                   \
        return "core-directory-delete";                                                                                \
    case ProjectOopHirNodeKind::CorePathGetFullPath:                                                                   \
        return "core-path-get-full-path";                                                                              \
    case ProjectOopHirNodeKind::CoreEnvironmentGetCommandLineArgCount:                                                 \
        return "core-environment-get-command-line-arg-count";                                                          \
    case ProjectOopHirNodeKind::CoreEnvironmentGetCommandLineArgs:                                                     \
        return "core-environment-get-command-line-args";                                                               \
    case ProjectOopHirNodeKind::CoreDirectoryGetFileCount:                                                             \
        return "core-directory-get-file-count";                                                                        \
    case ProjectOopHirNodeKind::CoreDirectoryGetFiles:                                                                 \
        return "core-directory-get-files";                                                                             \
    case ProjectOopHirNodeKind::CoreDirectoryGetDirectoryCount:                                                        \
        return "core-directory-get-directory-count";                                                                   \
    case ProjectOopHirNodeKind::CoreDirectoryGetDirectories:                                                           \
        return "core-directory-get-directories";                                                                       \
    case ProjectOopHirNodeKind::CoreThreadCreate:                                                                      \
        return "core-thread-create";                                                                                   \
    case ProjectOopHirNodeKind::CoreThreadJoin:                                                                        \
        return "core-thread-join";                                                                                     \
    case ProjectOopHirNodeKind::CoreThreadDetach:                                                                      \
        return "core-thread-detach";                                                                                   \
    case ProjectOopHirNodeKind::CoreAtomicLoadInt32:                                                                   \
        return "core-atomic-load-int32";                                                                               \
    case ProjectOopHirNodeKind::CoreAtomicStoreInt32:                                                                  \
        return "core-atomic-store-int32";                                                                              \
    case ProjectOopHirNodeKind::CoreInterlockedIncrementInt32:                                                         \
        return "core-interlocked-increment-int32";                                                                     \
    case ProjectOopHirNodeKind::CoreInterlockedDecrementInt32:                                                         \
        return "core-interlocked-decrement-int32";                                                                     \
    case ProjectOopHirNodeKind::CoreInterlockedAddInt32:                                                               \
        return "core-interlocked-add-int32";                                                                           \
    case ProjectOopHirNodeKind::CoreInterlockedExchangeInt32:                                                          \
        return "core-interlocked-exchange-int32";                                                                      \
    case ProjectOopHirNodeKind::CoreInterlockedCompareExchangeInt32:                                                   \
        return "core-interlocked-compare-exchange-int32";                                                              \
    case ProjectOopHirNodeKind::CoreAtomicLoadInt64:                                                                   \
        return "core-atomic-load-int64";                                                                               \
    case ProjectOopHirNodeKind::CoreAtomicStoreInt64:                                                                  \
        return "core-atomic-store-int64";                                                                              \
    case ProjectOopHirNodeKind::CoreInterlockedIncrementInt64:                                                         \
        return "core-interlocked-increment-int64";                                                                     \
    case ProjectOopHirNodeKind::CoreInterlockedDecrementInt64:                                                         \
        return "core-interlocked-decrement-int64";                                                                     \
    case ProjectOopHirNodeKind::CoreInterlockedAddInt64:                                                               \
        return "core-interlocked-add-int64";                                                                           \
    case ProjectOopHirNodeKind::CoreInterlockedExchangeInt64:                                                          \
        return "core-interlocked-exchange-int64";                                                                      \
    case ProjectOopHirNodeKind::CoreInterlockedCompareExchangeInt64:                                                   \
        return "core-interlocked-compare-exchange-int64";                                                              \
    case ProjectOopHirNodeKind::CoreAtomicLoadPointer:                                                                 \
        return "core-atomic-load-pointer";                                                                             \
    case ProjectOopHirNodeKind::CoreAtomicStorePointer:                                                                \
        return "core-atomic-store-pointer";                                                                            \
    case ProjectOopHirNodeKind::CoreInterlockedExchangePointer:                                                        \
        return "core-interlocked-exchange-pointer";

#define NSC_HIR_NODE_KIND_NAMES_05                                                                                     \
    case ProjectOopHirNodeKind::CoreInterlockedCompareExchangePointer:                                                 \
        return "core-interlocked-compare-exchange-pointer";                                                            \
    case ProjectOopHirNodeKind::CoreAtomicThreadFence:                                                                 \
        return "core-atomic-thread-fence";                                                                             \
    case ProjectOopHirNodeKind::CoreAtomicCompilerFence:                                                               \
        return "core-atomic-compiler-fence";                                                                           \
    case ProjectOopHirNodeKind::CoreSimdFloat32x4Add:                                                                  \
        return "core-simd-float32x4-add";                                                                              \
    case ProjectOopHirNodeKind::CoreSimdFloat32x4Subtract:                                                             \
        return "core-simd-float32x4-subtract";                                                                         \
    case ProjectOopHirNodeKind::CoreSimdFloat32x4Multiply:                                                             \
        return "core-simd-float32x4-multiply";                                                                         \
    case ProjectOopHirNodeKind::CoreSimdInt128Add:                                                                     \
        return "core-simd-int128-add";                                                                                 \
    case ProjectOopHirNodeKind::CoreSimdInt128Subtract:                                                                \
        return "core-simd-int128-subtract";                                                                            \
    case ProjectOopHirNodeKind::CoreSimdInt128Multiply:                                                                \
        return "core-simd-int128-multiply";                                                                            \
    case ProjectOopHirNodeKind::CoreSimdFloat256Add:                                                                   \
        return "core-simd-float256-add";                                                                               \
    case ProjectOopHirNodeKind::CoreSimdFloat256Subtract:                                                              \
        return "core-simd-float256-subtract";                                                                          \
    case ProjectOopHirNodeKind::CoreSimdFloat256Multiply:                                                              \
        return "core-simd-float256-multiply";                                                                          \
    case ProjectOopHirNodeKind::CoreSimdInt256Add:                                                                     \
        return "core-simd-int256-add";                                                                                 \
    case ProjectOopHirNodeKind::CoreSimdInt256Subtract:                                                                \
        return "core-simd-int256-subtract";                                                                            \
    case ProjectOopHirNodeKind::CoreSimdInt256Multiply:                                                                \
        return "core-simd-int256-multiply";                                                                            \
    case ProjectOopHirNodeKind::CoreSimdLoadAligned128:                                                                \
        return "core-simd-load-aligned-128";                                                                           \
    case ProjectOopHirNodeKind::CoreSimdStoreAligned128:                                                               \
        return "core-simd-store-aligned-128";                                                                          \
    case ProjectOopHirNodeKind::CoreSimdLoadUnaligned128:                                                              \
        return "core-simd-load-unaligned-128";                                                                         \
    case ProjectOopHirNodeKind::CoreSimdStoreUnaligned128:                                                             \
        return "core-simd-store-unaligned-128";                                                                        \
    case ProjectOopHirNodeKind::CoreHalfFromFloat:                                                                     \
        return "core-half-from-float";                                                                                 \
    case ProjectOopHirNodeKind::CoreHalfToFloat:                                                                       \
        return "core-half-to-float";                                                                                   \
    case ProjectOopHirNodeKind::CoreSimdSwizzleWzyx:                                                                   \
        return "core-simd-swizzle-wzyx";                                                                               \
    case ProjectOopHirNodeKind::CoreSimdShuffleLowHigh:                                                                \
        return "core-simd-shuffle-low-high";                                                                           \
    case ProjectOopHirNodeKind::CoreSimdSqrt:                                                                          \
        return "core-simd-sqrt";                                                                                       \
    case ProjectOopHirNodeKind::CoreSimdReciprocalSqrt:                                                                \
        return "core-simd-reciprocal-sqrt";                                                                            \
    case ProjectOopHirNodeKind::CoreSimdFusedMultiplyAdd:                                                              \
        return "core-simd-fused-multiply-add";                                                                         \
    case ProjectOopHirNodeKind::CoreBitPopulationCount:                                                                \
        return "core-bit-popcount";                                                                                    \
    case ProjectOopHirNodeKind::CoreBitLeadingZeroCount:                                                               \
        return "core-bit-clz";                                                                                         \
    case ProjectOopHirNodeKind::CoreBitTrailingZeroCount:                                                              \
        return "core-bit-ctz";                                                                                         \
    case ProjectOopHirNodeKind::CoreBitRotateLeft:                                                                     \
        return "core-bit-rotate-left";                                                                                 \
    case ProjectOopHirNodeKind::CoreBitRotateRight:                                                                    \
        return "core-bit-rotate-right";                                                                                \
    case ProjectOopHirNodeKind::CoreBitByteSwap:                                                                       \
        return "core-bit-byte-swap";                                                                                   \
    case ProjectOopHirNodeKind::CoreCpuPrefetchRead:                                                                   \
        return "core-cpu-prefetch-read";                                                                               \
    case ProjectOopHirNodeKind::CoreCpuPause:                                                                          \
        return "core-cpu-pause";                                                                                       \
    case ProjectOopHirNodeKind::CoreCpuReadTimestamp:                                                                  \
        return "core-cpu-read-timestamp";                                                                              \
    case ProjectOopHirNodeKind::CoreMutexCreate:                                                                       \
        return "core-mutex-create";                                                                                    \
    case ProjectOopHirNodeKind::CoreMutexCreateNamed:                                                                  \
        return "core-mutex-create-named";                                                                              \
    case ProjectOopHirNodeKind::CoreMutexLock:                                                                         \
        return "core-mutex-lock";                                                                                      \
    case ProjectOopHirNodeKind::CoreMutexUnlock:                                                                       \
        return "core-mutex-unlock";                                                                                    \
    case ProjectOopHirNodeKind::CoreMutexClose:                                                                        \
        return "core-mutex-close";

#define NSC_HIR_NODE_KIND_NAMES_06                                                                                     \
    case ProjectOopHirNodeKind::CoreMonitorEnter:                                                                      \
        return "core-monitor-enter";                                                                                   \
    case ProjectOopHirNodeKind::CoreMonitorExit:                                                                       \
        return "core-monitor-exit";                                                                                    \
    case ProjectOopHirNodeKind::CoreMonitorWait:                                                                       \
        return "core-monitor-wait";                                                                                    \
    case ProjectOopHirNodeKind::CoreMonitorPulse:                                                                      \
        return "core-monitor-pulse";                                                                                   \
    case ProjectOopHirNodeKind::CoreMonitorPulseAll:                                                                   \
        return "core-monitor-pulse-all";                                                                               \
    case ProjectOopHirNodeKind::CoreSemaphoreCreate:                                                                   \
        return "core-semaphore-create";                                                                                \
    case ProjectOopHirNodeKind::CoreSemaphoreCreateNamed:                                                              \
        return "core-semaphore-create-named";                                                                          \
    case ProjectOopHirNodeKind::CoreSemaphoreWait:                                                                     \
        return "core-semaphore-wait";                                                                                  \
    case ProjectOopHirNodeKind::CoreSemaphoreRelease:                                                                  \
        return "core-semaphore-release";                                                                               \
    case ProjectOopHirNodeKind::CoreSemaphoreClose:                                                                    \
        return "core-semaphore-close";                                                                                 \
    case ProjectOopHirNodeKind::CoreEventCreate:                                                                       \
        return "core-event-create";                                                                                    \
    case ProjectOopHirNodeKind::CoreEventCreateNamed:                                                                  \
        return "core-event-create-named";                                                                              \
    case ProjectOopHirNodeKind::CoreEventSet:                                                                          \
        return "core-event-set";                                                                                       \
    case ProjectOopHirNodeKind::CoreEventReset:                                                                        \
        return "core-event-reset";                                                                                     \
    case ProjectOopHirNodeKind::CoreEventWait:                                                                         \
        return "core-event-wait";                                                                                      \
    case ProjectOopHirNodeKind::CoreEventClose:                                                                        \
        return "core-event-close";                                                                                     \
    case ProjectOopHirNodeKind::CoreProcessGetCurrentProcessId:                                                        \
        return "core-process-get-current-process-id";                                                                  \
    case ProjectOopHirNodeKind::CoreProcessGetWorkingSetSize:                                                          \
        return "core-process-get-working-set-size";                                                                    \
    case ProjectOopHirNodeKind::CoreProcessGetKernelTime:                                                              \
        return "core-process-get-kernel-time";                                                                         \
    case ProjectOopHirNodeKind::CoreProcessGetUserTime:                                                                \
        return "core-process-get-user-time";                                                                           \
    case ProjectOopHirNodeKind::CoreProcessGetPriorityClass:                                                           \
        return "core-process-get-priority-class";                                                                      \
    case ProjectOopHirNodeKind::CoreProcessSetPriorityClass:                                                           \
        return "core-process-set-priority-class";                                                                      \
    case ProjectOopHirNodeKind::CoreSystemInfoGetPageSize:                                                             \
        return "core-system-info-get-page-size";                                                                       \
    case ProjectOopHirNodeKind::CoreSystemInfoGetProcessorArchitecture:                                                \
        return "core-system-info-get-processor-architecture";                                                          \
    case ProjectOopHirNodeKind::CoreSystemInfoGetAllocationGranularity:                                                \
        return "core-system-info-get-allocation-granularity";                                                          \
    case ProjectOopHirNodeKind::CoreSystemInfoGetTotalPhysicalMemoryBytes:                                             \
        return "core-system-info-get-total-physical-memory-bytes";                                                     \
    case ProjectOopHirNodeKind::CoreSystemInfoGetAvailablePhysicalMemoryBytes:                                         \
        return "core-system-info-get-available-physical-memory-bytes";                                                 \
    case ProjectOopHirNodeKind::CoreSystemInfoGetMemoryLoadPercent:                                                    \
        return "core-system-info-get-memory-load-percent";                                                             \
    case ProjectOopHirNodeKind::CoreDebugIsDebuggerPresent:                                                            \
        return "core-debug-is-debugger-present";                                                                       \
    case ProjectOopHirNodeKind::CoreDebugCaptureStackFrameCount:                                                       \
        return "core-debug-capture-stack-frame-count";                                                                 \
    case ProjectOopHirNodeKind::CoreDebugOutputString:                                                                 \
        return "core-debug-output-string";                                                                             \
    case ProjectOopHirNodeKind::CoreThreadSleep:                                                                       \
        return "core-thread-sleep";                                                                                    \
    case ProjectOopHirNodeKind::CoreFileCopy:                                                                          \
        return "core-file-copy";                                                                                       \
    case ProjectOopHirNodeKind::CoreFileMove:                                                                          \
        return "core-file-move";                                                                                       \
    case ProjectOopHirNodeKind::CoreDirectoryMove:                                                                     \
        return "core-directory-move";                                                                                  \
    case ProjectOopHirNodeKind::DelegateCreate:                                                                        \
        return "delegate-create";                                                                                      \
    case ProjectOopHirNodeKind::LambdaCreate:                                                                          \
        return "lambda-create";                                                                                        \
    case ProjectOopHirNodeKind::ClosureCaptureValue:                                                                   \
        return "closure-capture-value";                                                                                \
    case ProjectOopHirNodeKind::ClosureCaptureAddress:                                                                 \
        return "closure-capture-address";                                                                              \
    case ProjectOopHirNodeKind::CaptureCellReference:                                                                  \
        return "capture-cell-reference";

#define NSC_HIR_NODE_KIND_NAMES_07                                                                                     \
    case ProjectOopHirNodeKind::ClosureCaptureCellReference:                                                           \
        return "closure-capture-cell-reference";                                                                       \
    case ProjectOopHirNodeKind::DelegateInvoke:                                                                        \
        return "delegate-invoke";                                                                                      \
    case ProjectOopHirNodeKind::EventAdd:                                                                              \
        return "event-add";                                                                                            \
    case ProjectOopHirNodeKind::EventRemove:                                                                           \
        return "event-remove";                                                                                         \
    case ProjectOopHirNodeKind::EventInvoke:                                                                           \
        return "event-invoke";                                                                                         \
    case ProjectOopHirNodeKind::Unary:                                                                                 \
        return "unary";                                                                                                \
    case ProjectOopHirNodeKind::Binary:                                                                                \
        return "binary";                                                                                               \
    case ProjectOopHirNodeKind::Conditional:                                                                           \
        return "conditional";                                                                                          \
    case ProjectOopHirNodeKind::NullCoalescing:                                                                        \
        return "null-coalescing";                                                                                      \
    case ProjectOopHirNodeKind::OptionalCoalescing:                                                                    \
        return "optional-coalescing";                                                                                  \
    case ProjectOopHirNodeKind::NullCoalescingAssignment:                                                              \
        return "null-coalescing-assignment";                                                                           \
    case ProjectOopHirNodeKind::Assignment:                                                                            \
        return "assignment";                                                                                           \
    case ProjectOopHirNodeKind::CompoundStore:                                                                         \
        return "compound-store";                                                                                       \
    case ProjectOopHirNodeKind::Conversion:                                                                            \
        return "conversion";                                                                                           \
    case ProjectOopHirNodeKind::RuntimeTypeTest:                                                                       \
        return "runtime-type-test";                                                                                    \
    case ProjectOopHirNodeKind::SafeReferenceCast:                                                                     \
        return "safe-reference-cast";                                                                                  \
    case ProjectOopHirNodeKind::CheckedReferenceCast:                                                                  \
        return "checked-reference-cast";                                                                               \
    case ProjectOopHirNodeKind::InstanceCall:                                                                          \
        return "instance-call";                                                                                        \
    case ProjectOopHirNodeKind::StaticCall:                                                                            \
        return "static-call";                                                                                          \
    case ProjectOopHirNodeKind::ConstructorInitializerCall:                                                            \
        return "constructor-initializer-call";                                                                         \
    case ProjectOopHirNodeKind::ObjectConstruction:                                                                    \
        return "object-construction";                                                                                  \
    case ProjectOopHirNodeKind::Deallocation:                                                                          \
        return "deallocation";                                                                                         \
    case ProjectOopHirNodeKind::ObjectDestruction:                                                                     \
        return "object-destruction";                                                                                   \
    case ProjectOopHirNodeKind::Assert:                                                                                \
        return "assert";                                                                                               \
    case ProjectOopHirNodeKind::Unreachable:                                                                           \
        return "unreachable";                                                                                          \
    case ProjectOopHirNodeKind::Assume:                                                                                \
        return "assume";                                                                                               \
    case ProjectOopHirNodeKind::Panic:                                                                                 \
        return "panic";                                                                                                \
    case ProjectOopHirNodeKind::ResultPropagation:                                                                     \
        return "result-propagation";                                                                                   \
    case ProjectOopHirNodeKind::LoopExpression:                                                                        \
        return "loop-expression";                                                                                      \
    case ProjectOopHirNodeKind::MatchExpression:                                                                       \
        return "match-expression";                                                                                     \
    case ProjectOopHirNodeKind::MatchArm:                                                                              \
        return "match-arm";                                                                                            \
    case ProjectOopHirNodeKind::MatchValue:                                                                            \
        return "match-value";                                                                                          \
    case ProjectOopHirNodeKind::OverflowPolicy:                                                                        \
        return "overflow-policy";

const char* projectOopHirNodeKindName(ProjectOopHirNodeKind kind) noexcept
{
    switch (kind)
    {
        NSC_HIR_NODE_KIND_NAMES_01
        NSC_HIR_NODE_KIND_NAMES_02
        NSC_HIR_NODE_KIND_NAMES_03
        NSC_HIR_NODE_KIND_NAMES_04
        NSC_HIR_NODE_KIND_NAMES_05
        NSC_HIR_NODE_KIND_NAMES_06
        NSC_HIR_NODE_KIND_NAMES_07
    }
    return "unknown";
}

#undef NSC_HIR_NODE_KIND_NAMES_01

#undef NSC_HIR_NODE_KIND_NAMES_02

#undef NSC_HIR_NODE_KIND_NAMES_03

#undef NSC_HIR_NODE_KIND_NAMES_04

#undef NSC_HIR_NODE_KIND_NAMES_05

#undef NSC_HIR_NODE_KIND_NAMES_06

#undef NSC_HIR_NODE_KIND_NAMES_07

std::string ProjectOopHirModel::mangleCallable(const NamedTypeDeclaration& type, const ClassMemberSymbol& member) const
{
    const std::string prefix = member.kind == ClassMemberKind::Constructor
                                   ? (member.isStatic ? "__nsc_cctor_body_" : "__nsc_ctor_")
                               : member.kind == ClassMemberKind::Destructor ? "__nsc_dtor_body_"
                                                                            : "__nsc_method_";
    // NSC-LIMIT-009: la identidad pasa por el codificador que conserva el `+`, no por `sanitize`.
    // El nombre del MIEMBRO si usa `sanitize`: no puede contener `+`, y cambiarlo moveria todos
    // los simbolos ya existentes.
    std::string result = prefix + compilation::symbolFragmentForIdentityKey(type.identity.key()) + "__" +
                         sanitize(member.name) + typeSuffix(member);
    // LKF-062: overloads that differ only in the `owned`/`borrowed` qualifier of a parameter are
    // distinct members that lower to the same machine signature, so they shared one symbol and the
    // link failed with a duplicate definition. Only such a collision adds the qualifiers, so every
    // other symbol keeps its name.
    if (memberModel_ != nullptr && member.kind == ClassMemberKind::Method)
    {
        bool ownershipOverload = false;
        for (const std::size_t siblingOrdinal : memberModel_->membersOfType(member.declaringTypeOrdinal))
        {
            if (siblingOrdinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& sibling = memberModel_->members()[siblingOrdinal];
            if (&sibling == &member || sibling.kind != ClassMemberKind::Method || sibling.name != member.name ||
                sibling.isStatic != member.isStatic || sibling.parameters.size() != member.parameters.size())
            {
                continue;
            }
            bool sameMachineSignature = true;
            bool ownershipDiffers = false;
            for (std::size_t index = 0; index < member.parameters.size(); ++index)
            {
                const MethodParameterSymbol& left = member.parameters[index];
                const MethodParameterSymbol& right = sibling.parameters[index];
                if (left.typeKey != right.typeKey || left.passKind != right.passKind)
                {
                    sameMachineSignature = false;
                    break;
                }
                if (left.ownership != right.ownership)
                {
                    ownershipDiffers = true;
                }
            }
            if (sameMachineSignature && ownershipDiffers)
            {
                ownershipOverload = true;
                break;
            }
        }
        for (std::size_t index = 0; ownershipOverload && index < member.parameters.size(); ++index)
        {
            const sema::OwnershipKind ownership = member.parameters[index].ownership;
            result += ownership == sema::OwnershipKind::Owned      ? "__p" + std::to_string(index) + "owned"
                      : ownership == sema::OwnershipKind::Borrowed ? "__p" + std::to_string(index) + "borrowed"
                                                                   : std::string();
        }
    }
    if (member.isControlledSpecialization)
    {
        result += "__specialize_" + stableSymbolSuffix(member.genericTemplateKey);
    }
    if (member.genericSignatureCollision)
    {
        result += "__gsig_" + stableSymbolSuffix(member.genericTemplateParamSignature);
    }
    return result;
}

bool ProjectOopHirModel::initializeBuildState(
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectInheritanceModel& inheritanceModel, const ProjectInterfaceModel& interfaceModel,
    const ProjectMethodBodyModel& methodBodyModel, const ProjectConstructionModel& constructionModel,
    const ProjectObjectLayoutModel& objectLayoutModel, const ProjectNamespaceFunctionModel* namespaceFunctionModel,
    std::string& error)
{
    if (built_)
    {
        error = "ProjectOopHirModel instances are single-use";
        return false;
    }
    if (!nameLookup.isBuilt() || !memberModel.isBuilt() || !inheritanceModel.isBuilt() || !interfaceModel.isBuilt() ||
        !methodBodyModel.isBuilt() || !constructionModel.isBuilt() || !objectLayoutModel.isBuilt())
    {
        error = "Stage 34 OOP HIR requires completed Stage 24-29 project models";
        return false;
    }

    nameLookup_ = &nameLookup;
    memberModel_ = &memberModel;
    inheritanceModel_ = &inheritanceModel;
    interfaceModel_ = &interfaceModel;
    methodBodyModel_ = &methodBodyModel;
    namespaceFunctionModel_ = namespaceFunctionModel;
    constructionModel_ = &constructionModel;
    objectLayoutModel_ = &objectLayoutModel;
    nextSyntheticLocalOrdinal_ = methodBodyModel.locals().size();
    nextSyntheticCleanupRegionOrdinal_ = methodBodyModel.cleanupRegions().size();
    return true;
}

void ProjectOopHirModel::indexBuildBindings(const ProjectMethodBodyModel& methodBodyModel,
                                            const ProjectConstructionModel& constructionModel)
{
    if (lookupSource_ != nullptr)
    {
        return;
    }
    if (indexes_ != nullptr)
    {
        indexes_->rebuildHirBindings(methodBodyModel.locals(), methodBodyModel.lambdaBindings(),
                                     methodBodyModel.lambdaValueBindings(), methodBodyModel.cleanupRegions());
    }
    indexValuesBySyntax(nameBindingBySyntax_, methodBodyModel.nameBindings());
    indexValuesBySyntax(expressionTypeBySyntax_, methodBodyModel.expressionTypes());
    indexValuesBySyntax(callBySyntax_, methodBodyModel.calls());
    indexValuesBySyntax(namespaceFunctionCallBySyntax_, methodBodyModel.namespaceFunctionCalls());
    indexValuesBySyntax(switchBindingBySyntax_, methodBodyModel.switchBindings());
    indexValuesBySyntax(runtimeTypeBindingBySyntax_, methodBodyModel.runtimeTypeBindings());
    indexValuesBySyntax(delegateBindingBySyntax_, methodBodyModel.delegateBindings());
    if (indexes_ == nullptr)
    {
        indexValuesBySyntax(lambdaBindingBySyntax_, methodBodyModel.lambdaBindings());
        indexValuesBySyntax(lambdaValueBindingBySyntax_, methodBodyModel.lambdaValueBindings());
    }
    indexValuesBySyntax(eventBindingBySyntax_, methodBodyModel.eventBindings());
    indexValuesBySyntax(coreBindingBySyntax_, methodBodyModel.coreBindings());
    indexValuesBySyntax(optionalCarrierBindingBySyntax_, methodBodyModel.optionalCarrierBindings());
    indexValuesBySyntax(resultPropagationBindingBySyntax_, methodBodyModel.resultPropagationBindings());
    indexValuesBySyntax(rangeSliceBindingBySyntax_, methodBodyModel.rangeSliceBindings());
    indexValuesBySyntax(exceptionBindingBySyntax_, methodBodyModel.exceptionBindings());
    if (indexes_ == nullptr)
    {
        indexValuesBySyntax(cleanupRegionBySyntax_, methodBodyModel.cleanupRegions());
    }
    indexValuesBySyntax(usingBindingBySyntax_, methodBodyModel.usingBindings());
    indexValuesBySyntax(moveBindingBySyntax_, methodBodyModel.moveBindings());
    indexValuesBySyntax(borrowBindingBySyntax_, methodBodyModel.borrowBindings());
    indexValuesBySyntax(structuredExitBySyntax_, methodBodyModel.structuredExits());
    indexValuesBySyntax(constructionBySyntax_, constructionModel.constructions());
    if (indexes_ == nullptr)
    {
        indexValuesBySyntax(localBySyntax_, methodBodyModel.locals());
    }
}

bool ProjectOopHirModel::buildRegularFunctionsInParallel(std::size_t, std::string& error)
{
    using internal::RegularFunctionResult;
    std::vector<RegularFunctionResult> results(memberModel_->members().size());
    driver::CompilationWorkerPool& workers = *workerPool_;
    auto* products = internal::FunctionProducts::current(methodBodyModel_);
    const auto buildMember = [this, &results, products](std::size_t memberOrdinal)
    {
        internal::FunctionProducts::Binding binding(products);
        ProjectOopHirModel worker;
        RegularFunctionResult& result = results[memberOrdinal];
        result.success =
            worker.buildImpl(*nameLookup_, *memberModel_, *inheritanceModel_, *interfaceModel_, *methodBodyModel_,
                             *constructionModel_, *objectLayoutModel_, result.error, genericConstraintModel_, 1,
                             namespaceFunctionModel_, metaprogrammingModel_, memberOrdinal, this);
        result.errorRange = worker.lastErrorRange();
        if (result.success && !worker.functions_.empty())
        {
            result.functions = std::move(worker.functions_);
        }
    };
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel_->members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
        if (regularFunctionShouldBeSkipped(memberOrdinal, member))
        {
            results[memberOrdinal].success = true;
            continue;
        }
        const bool declarationOnly = member.isImportedC || member.isCppExternal ||
                                     (member.isPrecompiled && member.kind != ClassMemberKind::Destructor);
        // A declaration-only member (imported C, precompiled) has no body: its function is built
        // from the member alone, as a worker model filtered to it would, without constructing a
        // whole ProjectOopHirModel per member.
        if (declarationOnly)
        {
            buildDeclarationOnlyFunction(memberOrdinal, member, results[memberOrdinal]);
        }
        else
        {
            workers.submit(
                [&buildMember, memberOrdinal](std::size_t)
                {
                    buildMember(memberOrdinal);
                });
        }
    }
    workers.wait();
    return mergeParallelRegularFunctions(results, error);
}

bool ProjectOopHirModel::mergeParallelRegularFunctions(std::vector<internal::RegularFunctionResult>& results,
                                                       std::string& error)
{
    const std::size_t localFloor = methodBodyModel_->locals().size();
    const std::size_t cleanupFloor = methodBodyModel_->cleanupRegions().size();
    for (std::size_t memberOrdinal = 0; memberOrdinal < results.size(); ++memberOrdinal)
    {
        internal::RegularFunctionResult& result = results[memberOrdinal];
        if (!result.success)
        {
            error = std::move(result.error);
            lastErrorRange_ = result.errorRange;
            return false;
        }
        if (result.functions.empty())
        {
            continue;
        }
        const std::size_t wrapperIndex = functions_.size();
        functionByMember_[memberOrdinal] = wrapperIndex;
        for (ProjectOopHirFunction& function : result.functions)
        {
            std::size_t localCount = 0;
            std::size_t cleanupCount = 0;
            std::size_t regionCount = 0;
            scanParallelOrdinals(function.body.get(), localFloor, cleanupFloor, localCount, cleanupCount, regionCount);
            applyParallelOrdinalOffsets(function.body.get(), localFloor, cleanupFloor,
                                        nextSyntheticLocalOrdinal_ - localFloor,
                                        nextSyntheticCleanupRegionOrdinal_ - cleanupFloor, nextHirRegionOrdinal_);
            nextSyntheticLocalOrdinal_ += localCount;
            nextSyntheticCleanupRegionOrdinal_ += cleanupCount;
            nextHirRegionOrdinal_ += regionCount;
            functions_.push_back(std::move(function));
        }
        recordCoroutineBody(wrapperIndex);
    }
    return true;
}

// EN: Freeze C-05. A coroutine's body sits right after its wrapper: the poll (async, async
//     generator) or the MoveNext (generator).
// ES: Congelamiento C-05. El cuerpo de una corrutina queda justo despues de su envoltorio: el
//     poll (async, generador async) o el MoveNext (generador).
void ProjectOopHirModel::recordCoroutineBody(std::size_t wrapperIndex)
{
    if (wrapperIndex + 1 >= functions_.size())
    {
        return;
    }
    const ProjectOopHirFunction& wrapper = functions_[wrapperIndex];
    const ProjectOopHirFunction& next = functions_[wrapperIndex + 1];
    if (next.isAsyncPoll || next.mangledName == wrapper.mangledName + "$moveNext")
    {
        coroutineBodyFunction_[wrapperIndex] = wrapperIndex + 1;
    }
}

bool ProjectOopHirModel::regularFunctionShouldBeSkipped(std::size_t memberOrdinal,
                                                        const ClassMemberSymbol& member) const
{
    if ((member.kind != ClassMemberKind::Method && member.kind != ClassMemberKind::Constructor &&
         member.kind != ClassMemberKind::Destructor) ||
        member.isAbstract)
    {
        return true;
    }
    // EN: BM1. A method declared without a definition has no code; its uses are reported after HIR is built.
    if (ProjectMemberModel::isUndefinedMethodDeclaration(member))
    {
        return true;
    }
    // NSC-LIMIT-018. Signatures of a closed generic type are eager. For executables, ordinary
    // template method bodies are analyzed only after a real call or delegate conversion
    // selects them. Library products additionally demand their complete public/protected
    // closed surface because an external consumer is itself the call site. In both cases this
    // exact query prevents HIR from lowering a body for which semantic bindings do not exist.
    constexpr std::string_view kDeferredSpecializationPrefix = "stage44-specialization:";
    const ast::AstNode* declaringSyntaxForDemand = member.declaringTypeOrdinal < nameLookup_->namedTypes().size()
                                                       ? nameLookup_->namedTypes()[member.declaringTypeOrdinal].syntax
                                                       : nullptr;
    // EN: Freeze (item 130a): an instance constructor of a closed generic type is deferred too.
    // ES: Congelamiento (elemento 130a): un constructor de instancia de un tipo generico cerrado
    //     tambien se difiere.
    const bool deferredKind = (member.kind == ClassMemberKind::Method && !member.isVirtual && !member.isOverride &&
                               !member.isAbstract && !member.isUserConversion) ||
                              (member.kind == ClassMemberKind::Constructor && !member.isStatic);
    const bool deferredGenericMethod =
        deferredKind &&
        ((member.syntax != nullptr && member.syntax->auxiliaryText().starts_with(kDeferredSpecializationPrefix)) ||
         (declaringSyntaxForDemand != nullptr &&
          declaringSyntaxForDemand->auxiliaryText().starts_with(kDeferredSpecializationPrefix)));
    if (deferredGenericMethod && !methodBodyModel_->callableBodyAnalyzed(memberOrdinal))
    {
        return true;
    }
    // NSC-LIMIT-007. La misma pregunta que hace el modelo de cuerpos, y hace falta aqui
    // TAMBIEN: este bucle vuelve a recorrer todos los miembros y baja sus cuerpos, asi que
    // saltarla solo alla dejaria un miembro con cuerpo sin analizar del que HIR pediria
    // bindings que nadie escribio.
    //
    // Se preguntan DOS nodos, y hacen falta los dos. Para un METODO generico la invalidez
    // esta en su propio nodo; para un TIPO generico --`Caja<int>` con `where T : class`--
    // esta en el nodo del tipo, y sus metodos son hijos suyos, asi que preguntar solo por
    // `member.syntax` no la veria nunca.
    if (genericConstraintModel_ != nullptr &&
        (!genericConstraintModel_->specializationSatisfiesConstraints(member.syntax) ||
         (member.declaringTypeOrdinal < nameLookup_->namedTypes().size() &&
          !genericConstraintModel_->specializationSatisfiesConstraints(
              nameLookup_->namedTypes()[member.declaringTypeOrdinal].syntax))))
    {
        return true;
    }
    if (member.kind == ClassMemberKind::Destructor && member.isPrecompiled)
    {
        // The consumer needs the declaration to build the destruction plan, but never imports
        // or regenerates the destructor body. Destruction crosses the producer-owned entry
        // stored in the runtime class descriptor.
        return true;
    }
    return false;
}

bool ProjectOopHirModel::makePrecompiledRegularFunction(std::size_t memberOrdinal, const ClassMemberSymbol& member,
                                                        ProjectOopHirFunction& imported, std::string& error)
{
    // The declaration came from .nsmeta and participates in the ordinary NativeSharp
    // overload set, but its implementation is already in the referenced .lib/DLL. The
    // The semantic signature came from synthetic source, but the physical identity was
    // produced once by the library producer and transported through NSMETA.  Recomputing
    // it here is incorrect when a closed generic argument acquired a qualified spelling
    // during source reconstruction.
    imported.memberOrdinal = memberOrdinal;
    imported.declaringTypeOrdinal = member.declaringTypeOrdinal;
    imported.constructor = member.kind == ClassMemberKind::Constructor;
    imported.destructor = member.isCppExternal && member.kind == ClassMemberKind::Destructor;
    imported.isStatic = member.isStatic;
    imported.referenceReturn = member.isReferenceReturn;
    imported.isNoHeap = member.isNoHeap;
    imported.effects = member.effects;
    // NSMETA declarations carry optimization policy as part of their callable contract.
    // In particular, `noinline` has no transported body but must still constrain calls
    // emitted by this consumer.
    imported.inliningPolicy = member.inliningPolicy;
    imported.isImportedNative = true;
    imported.isCppExternal = member.isCppExternal;
    imported.cppDllImport = member.isCppExternal && member.cppDllImport;
    imported.cppObjectSizeModes = member.cppObjectSizeModes;
    if (member.precompiledMangledName.empty())
    {
        error = "precompiled callable '" + member.signatureKey + "' has no physical symbol bound from NSMETA";
        return false;
    }
    imported.mangledName = member.precompiledMangledName;
    imported.returnTypeKey = (imported.constructor || imported.destructor) ? "builtin:void" : member.declaredTypeKey;
    imported.errorTypeKey = member.declaredErrorTypeKey;
    imported.returnOwnership =
        (imported.constructor || imported.destructor) ? sema::OwnershipKind::None : member.declaredOwnership;
    for (const MethodParameterSymbol& parameter : member.parameters)
    {
        imported.parameterTypeKeys.push_back(parameter.typeKey);
        imported.parameterPassKinds.push_back(parameter.passKind);
        imported.parameterOwnerships.push_back(parameter.ownership);
    }
    return true;
}

bool ProjectOopHirModel::appendPrecompiledRegularFunction(std::size_t memberOrdinal, const ClassMemberSymbol& member,
                                                          std::string& error)
{
    ProjectOopHirFunction imported;
    if (!makePrecompiledRegularFunction(memberOrdinal, member, imported, error))
    {
        return false;
    }
    if (!functionByMember_.empty())
    {
        functionByMember_[memberOrdinal] = functions_.size();
    }
    functions_.push_back(std::move(imported));
    return true;
}

ProjectOopHirFunction ProjectOopHirModel::makeImportedCRegularFunction(std::size_t memberOrdinal,
                                                                       const ClassMemberSymbol& member)
{
    // Interop Foundation: an imported C function is a DECLARATION by definition -- the
    // body lives in the named DLL. Record the function (C symbol as its mangled name, no
    // body) so ordinary call resolution and the backend's declaration pass see it, and
    // move on before the body requirement below.
    ProjectOopHirFunction imported;
    imported.memberOrdinal = memberOrdinal;
    imported.declaringTypeOrdinal = member.declaringTypeOrdinal;
    imported.isStatic = true;
    imported.isImportedC = true;
    imported.isVariadic = member.isVariadic;
    imported.importDllName = member.importDllName;
    imported.importRequiresRuntimeBinding = member.importRequiresRuntimeBinding;
    imported.cAbiName = member.name;
    // C1.2 "import identity": `cAbiName` is always the EXTERNAL symbol (what the DLL or
    // the archive exports); `mangledName` is the INTERNAL name the module and every call
    // site use. In the ordinary case the two coincide, which is exactly what makes the
    // link resolve the import statically by name -- unchanged, and what the certified
    // user32/kernel32 scenarios exercise. When one symbol name is claimed by two
    // libraries the two MUST diverge: a single LLVM module cannot hold two functions
    // called `Init`, and asking for it silently produced `Init.1`, which the linker then
    // could not resolve (measured). The internal name is derived from the whole identity,
    // so `a.dll!Init` and `b.dll!Init` are two distinct functions from here on.
    imported.mangledName = member.importRequiresRuntimeBinding
                               ? importIdentityInternalName(member.importDllName, member.name)
                               : member.name;
    imported.returnTypeKey = member.declaredTypeKey;
    imported.returnOwnership = sema::OwnershipKind::None;
    for (const MethodParameterSymbol& parameter : member.parameters)
    {
        imported.parameterTypeKeys.push_back(parameter.typeKey);
        imported.parameterPassKinds.push_back(parameter.passKind);
        imported.parameterOwnerships.push_back(parameter.ownership);
    }
    return imported;
}

void ProjectOopHirModel::appendImportedCRegularFunction(std::size_t memberOrdinal, const ClassMemberSymbol& member)
{
    ProjectOopHirFunction imported = makeImportedCRegularFunction(memberOrdinal, member);
    if (!functionByMember_.empty())
    {
        functionByMember_[memberOrdinal] = functions_.size();
    }
    functions_.push_back(std::move(imported));
}

void ProjectOopHirModel::buildDeclarationOnlyFunction(std::size_t memberOrdinal, const ClassMemberSymbol& member,
                                                      internal::RegularFunctionResult& result)
{
    // The branches buildRegularFunction takes for a member that is not skipped and is either
    // imported from C or a precompiled method or constructor. A worker model filtered to this
    // member produced exactly this one function, or this error, and no error range.
    if (member.isImportedC)
    {
        result.functions.push_back(makeImportedCRegularFunction(memberOrdinal, member));
        result.success = true;
        return;
    }
    if (member.isCppExternal)
    {
        ClassMemberSymbol external = member;
        external.precompiledMangledName = member.cppExternalSymbol;
        ProjectOopHirFunction imported;
        result.success = makePrecompiledRegularFunction(memberOrdinal, external, imported, result.error);
        if (result.success)
        {
            result.functions.push_back(std::move(imported));
        }
        return;
    }
    ProjectOopHirFunction imported;
    result.success = makePrecompiledRegularFunction(memberOrdinal, member, imported, result.error);
    if (result.success)
    {
        result.functions.push_back(std::move(imported));
    }
}

void ProjectOopHirModel::initializeRegularFunction(ProjectOopHirFunction& function, std::size_t memberOrdinal,
                                                   const ClassMemberSymbol& member)
{
    function.memberOrdinal = memberOrdinal;
    function.declaringTypeOrdinal = member.declaringTypeOrdinal;
    function.constructor = member.kind == ClassMemberKind::Constructor;
    function.destructor = member.kind == ClassMemberKind::Destructor;
    function.isStatic = member.isStatic;
    function.referenceReturn = member.isReferenceReturn;
    // L-062: a C-variadic method with a body is defined with a variadic LLVM signature.
    function.isVariadic = member.isVariadic;
    function.isNoHeap = member.isNoHeap;
    function.effects = member.effects;
    function.inliningPolicy = member.inliningPolicy;
    function.isTransportedInlineBody = member.isTransportedInlineBody;
    function.isExportedC = member.isExportedC;
    function.cAbiName = member.cAbiName;
    function.cppMirrorSymbols = member.cppMirrorSymbols; // MM1
    constexpr std::string_view kSpecializationPrefix = "stage44-specialization:";
    if (member.syntax != nullptr && member.syntax->auxiliaryText().starts_with(kSpecializationPrefix))
    {
        function.genericSpecializationKey = hirSpecializationKey(member.syntax);
    }
    else
    {
        const ast::AstNode* declaringSyntax = nameLookup_->namedTypes()[member.declaringTypeOrdinal].syntax;
        if (declaringSyntax != nullptr && declaringSyntax->auxiliaryText().starts_with(kSpecializationPrefix))
        {
            function.genericSpecializationKey = hirSpecializationKey(declaringSyntax);
        }
    }
    function.mangledName = mangleCallable(nameLookup_->namedTypes()[member.declaringTypeOrdinal], member);
    function.returnTypeKey = (function.constructor || function.destructor) ? "builtin:void" : member.declaredTypeKey;
    function.errorTypeKey = member.declaredErrorTypeKey;
    function.frameStorage = member.frameStorage;
    if (metaprogrammingModel_ != nullptr)
    {
        for (const StaticAttributeInfo& attribute : metaprogrammingModel_->attributes())
        {
            const bool matchesMember = attribute.memberOrdinal.has_value() && *attribute.memberOrdinal == memberOrdinal;
            const bool matchesDeclaringType = !attribute.memberOrdinal.has_value() &&
                                              attribute.typeOrdinal.has_value() &&
                                              *attribute.typeOrdinal == member.declaringTypeOrdinal;
            if (!matchesMember && !matchesDeclaringType)
            {
                continue;
            }
            MemoryContractInfo contract;
            std::string parseError;
            if (ProjectMetaprogrammingModel::parseMemoryContractAttribute(attribute, contract, parseError))
            {
                function.memoryContracts.push_back(contract);
            }
        }
    }
    function.returnOwnership =
        (function.constructor || function.destructor) ? sema::OwnershipKind::None : member.declaredOwnership;
    for (const MethodParameterSymbol& parameter : member.parameters)
    {
        function.parameterNames.push_back(parameter.name);
        function.parameterTypeKeys.push_back(parameter.typeKey);
        function.parameterPassKinds.push_back(parameter.passKind);
        function.parameterOwnerships.push_back(parameter.ownership);
    }
    const ProjectOopHirModel* indexSource = lookupSource_ == nullptr ? this : lookupSource_;
    if (indexSource->indexes_ != nullptr && indexSource->indexes_->hasHirOwnerIndexes())
    {
        const std::span<const std::size_t> localOrdinals =
            indexSource->indexes_->hirLocalOrdinalsForMember(memberOrdinal);
        function.localOrdinals.assign(localOrdinals.begin(), localOrdinals.end());
    }
    else
    {
        for (std::size_t localOrdinal = 0; localOrdinal < methodBodyModel_->locals().size(); ++localOrdinal)
        {
            const MethodLocalSymbol& local = methodBodyModel_->locals()[localOrdinal];
            if (local.methodMemberOrdinal == memberOrdinal && !local.lambdaOrdinal.has_value())
            {
                function.localOrdinals.push_back(localOrdinal);
            }
        }
    }
}

bool ProjectOopHirModel::appendRegularFunctionParameterCleanups(
    ProjectOopHirFunction& function, const ClassMemberSymbol& member,
    std::vector<std::unique_ptr<ProjectOopHirNode>>& cleanupNodes, std::string& error)
{
    activeHirCleanupRegions_.clear();
    const ProjectOopHirModel* indexSource = lookupSource_ == nullptr ? this : lookupSource_;
    std::vector<std::size_t> fallbackOrdinals;
    std::span<const std::size_t> cleanupOrdinals;
    if (indexSource->indexes_ != nullptr && indexSource->indexes_->hasHirCleanupOwnerIndex())
    {
        cleanupOrdinals = indexSource->indexes_->hirCleanupRegionOrdinalsForMember(function.memberOrdinal);
    }
    else
    {
        fallbackOrdinals.resize(methodBodyModel_->cleanupRegions().size());
        std::iota(fallbackOrdinals.begin(), fallbackOrdinals.end(), 0U);
        cleanupOrdinals = fallbackOrdinals;
    }
    for (const std::size_t cleanupOrdinal : cleanupOrdinals)
    {
        const MethodCleanupRegion& region = methodBodyModel_->cleanupRegions()[cleanupOrdinal];
        if (region.methodMemberOrdinal != function.memberOrdinal ||
            (region.kind != MethodCleanupRegionKind::OwnedParameterDestroy &&
             region.kind != MethodCleanupRegionKind::ValueParameterDrop) ||
            !region.resourceParameterOrdinal.has_value())
        {
            continue;
        }
        const std::size_t parameterOrdinal = *region.resourceParameterOrdinal;
        if (parameterOrdinal >= member.parameters.size())
        {
            error = "Stage 50.8 owned-parameter cleanup has an invalid parameter ordinal";
            return false;
        }
        activeHirCleanupRegions_.push_back(cleanupOrdinal);
        auto cleanup = makeNode(ProjectOopHirNodeKind::OwnedParameterCleanup, member.syntax,
                                member.parameters[parameterOrdinal].typeKey);
        cleanup->parameterOrdinal = parameterOrdinal;
        cleanup->cleanupRegionOrdinal = cleanupOrdinal;
        cleanup->automaticDestruction = region.kind == MethodCleanupRegionKind::ValueParameterDrop;
        cleanupNodes.push_back(std::move(cleanup));
    }
    return true;
}

bool ProjectOopHirModel::appendConstructorInitializerArguments(ProjectOopHirNode& initializerCall,
                                                               const ConstructorInitializerBinding& binding,
                                                               const ClassMemberSymbol& selectedConstructor,
                                                               std::size_t memberOrdinal, bool& hasOwnedTemporary,
                                                               std::string& error)
{
    ProjectOopHirNode* expandedPack = nullptr;
    for (std::size_t index = 0; index < binding.initializerSyntax->children().size(); ++index)
    {
        const ast::AstNode* argumentSyntax = binding.initializerSyntax->children()[index];
        const bool placeReference = std::ranges::find(binding.selectedPlaceReferenceArgumentOrdinals, index) !=
                                    binding.selectedPlaceReferenceArgumentOrdinals.end();
        auto argument = lowerExpression(argumentSyntax, memberOrdinal, placeReference, error);
        if (argument == nullptr)
        {
            return false;
        }
        if (index < binding.selectedConversions.size() &&
            binding.selectedConversions[index].kind != ProjectConversionKind::Identity)
        {
            argument = wrapImplicitConversion(std::move(argument), binding.selectedConversions[index], argumentSyntax);
        }
        if (index >= binding.selectedArgumentParameterOrdinals.size())
        {
            error = "named constructor initializer argument has no parameter ordinal";
            return false;
        }
        const std::size_t parameterIndex = binding.selectedArgumentParameterOrdinals[index];
        const bool packElement =
            index < binding.selectedParameterPackElements.size() && binding.selectedParameterPackElements[index];
        if (packElement)
        {
            if (parameterIndex >= selectedConstructor.parameters.size())
            {
                error = "T01-F02 constructor initializer pack has no parameter";
                return false;
            }
            const std::string& elementType = selectedConstructor.parameters[parameterIndex].parameterPackElementTypeKey;
            if (elementType.empty())
            {
                error = "T01-F02 constructor initializer pack lost its element type";
                return false;
            }
            if (expandedPack == nullptr)
            {
                auto pack = makeNode(ProjectOopHirNodeKind::ParameterPack, argumentSyntax,
                                     selectedConstructor.parameters[parameterIndex].typeKey);
                pack->elementTypeKey = elementType;
                expandedPack = pack.get();
                initializerCall.children.push_back(std::move(pack));
                initializerCall.argumentParameterOrdinals.push_back(parameterIndex);
            }
            expandedPack->children.push_back(std::move(argument));
            continue;
        }
        if (std::ranges::find(binding.selectedFullExpressionBorrowArgumentOrdinals, index) !=
            binding.selectedFullExpressionBorrowArgumentOrdinals.end())
        {
            argument = wrapFreshOwnedTemporaryBorrow(std::move(argument), argumentSyntax, hasOwnedTemporary);
        }
        argument = wrapOwnedArgumentTransfer(std::move(argument), argumentSyntax,
                                             parameterIndex < selectedConstructor.parameters.size() &&
                                                 ownedValueParameter(selectedConstructor.parameters[parameterIndex]),
                                             hasOwnedTemporary);
        if (placeReference)
        {
            auto address = makeNode(ProjectOopHirNodeKind::AddressValue, argumentSyntax,
                                    selectedConstructor.parameters[parameterIndex].typeKey);
            address->children.push_back(std::move(argument));
            argument = std::move(address);
        }
        initializerCall.children.push_back(std::move(argument));
        initializerCall.argumentParameterOrdinals.push_back(parameterIndex);
    }
    return true;
}

bool ProjectOopHirModel::appendConstructorInitializerDefaults(ProjectOopHirNode& initializerCall,
                                                              const ConstructorInitializerBinding& binding,
                                                              const ClassMemberSymbol& selectedConstructor,
                                                              std::string& error)
{
    for (std::size_t index = 0; index < binding.selectedDefaultArguments.size(); ++index)
    {
        if (index >= binding.selectedDefaultArgumentParameterOrdinals.size())
        {
            error = "selected constructor initializer default has no parameter ordinal";
            return false;
        }
        const std::size_t parameterIndex = binding.selectedDefaultArgumentParameterOrdinals[index];
        if (parameterIndex >= selectedConstructor.parameters.size())
        {
            error = "NSC-LIMIT-020 constructor initializer default has no parameter";
            return false;
        }
        auto argument = lowerDefaultArgument(binding.selectedDefaultArguments[index],
                                             selectedConstructor.parameters[parameterIndex].typeKey, error);
        if (argument == nullptr)
        {
            return false;
        }
        initializerCall.children.push_back(std::move(argument));
        initializerCall.argumentParameterOrdinals.push_back(parameterIndex);
    }
    if (!binding.selectedSynthesizesEmptyParameterPack)
    {
        return true;
    }
    if (!binding.selectedParameterPackOrdinal.has_value() ||
        *binding.selectedParameterPackOrdinal >= selectedConstructor.parameters.size())
    {
        error = "T01-F02 empty constructor initializer pack has no parameter";
        return false;
    }
    const std::size_t parameterIndex = *binding.selectedParameterPackOrdinal;
    const std::string& elementType = selectedConstructor.parameters[parameterIndex].parameterPackElementTypeKey;
    if (elementType.empty())
    {
        error = "T01-F02 empty constructor initializer pack lost its element type";
        return false;
    }
    auto pack = makeNode(ProjectOopHirNodeKind::ParameterPack, binding.initializerSyntax,
                         selectedConstructor.parameters[parameterIndex].typeKey);
    pack->elementTypeKey = elementType;
    initializerCall.children.push_back(std::move(pack));
    initializerCall.argumentParameterOrdinals.push_back(parameterIndex);
    return true;
}

namespace
{
bool validateNoHeapConstructorInitializer(const ClassMemberSymbol& member, const ConstructorInitializerBinding* binding,
                                          const ProjectMemberModel* memberModel, std::string& error)
{
    if (!member.isNoHeap || binding == nullptr ||
        (binding->resolution != ConstructorInitializerResolutionKind::ResolvedExplicit &&
         binding->resolution != ConstructorInitializerResolutionKind::ResolvedImplicitDefault))
    {
        return true;
    }
    if (!binding->selectedEntryConstructorMemberOrdinal.has_value() ||
        *binding->selectedEntryConstructorMemberOrdinal >= memberModel->members().size())
    {
        error = "NS3030: noheap constructor '" + member.signatureKey +
                "' cannot call an implicit constructor without a noheap contract";
        return false;
    }
    const ClassMemberSymbol& selectedConstructor =
        memberModel->members()[*binding->selectedEntryConstructorMemberOrdinal];
    if (selectedConstructor.isNoHeap)
    {
        return true;
    }
    error = "NS3030: noheap constructor '" + member.signatureKey + "' cannot call non-noheap constructor '" +
            selectedConstructor.signatureKey + "'";
    return false;
}
} // namespace

bool ProjectOopHirModel::prependConstructorWork(ProjectOopHirFunction& function, std::size_t memberOrdinal,
                                                const ClassMemberSymbol& member, std::string& error)
{
    if (!function.constructor || function.isStatic)
    {
        return true;
    }
    std::vector<std::unique_ptr<ProjectOopHirNode>> prefix;
    const ConstructorInitializerBinding* binding =
        constructionModel_->constructorInitializerBindingForMember(memberOrdinal);
    if (!validateNoHeapConstructorInitializer(member, binding, memberModel_, error))
    {
        return false;
    }
    if (!appendConstructorInitializerCall(prefix, memberOrdinal, binding, error))
    {
        return false;
    }
    if (!appendConstructorFieldInitializerWork(prefix, memberOrdinal, member, binding, error))
    {
        return false;
    }
    function.body->children.insert(function.body->children.begin(), std::make_move_iterator(prefix.begin()),
                                   std::make_move_iterator(prefix.end()));
    return true;
}

bool ProjectOopHirModel::appendConstructorInitializerCall(std::vector<std::unique_ptr<ProjectOopHirNode>>& prefix,
                                                          std::size_t memberOrdinal,
                                                          const ConstructorInitializerBinding* binding,
                                                          std::string& error)
{
    if (binding != nullptr &&
        (binding->resolution == ConstructorInitializerResolutionKind::ResolvedExplicit ||
         binding->resolution == ConstructorInitializerResolutionKind::ResolvedImplicitDefault) &&
        binding->selectedEntryConstructorMemberOrdinal.has_value() && binding->targetTypeOrdinal.has_value())
    {
        auto initializerCall =
            makeNode(ProjectOopHirNodeKind::ConstructorInitializerCall, binding->initializerSyntax, "builtin:void");
        initializerCall->memberOrdinal = binding->selectedEntryConstructorMemberOrdinal;
        initializerCall->baseReceiver = binding->kind != ConstructorInitializerKind::ExplicitThis;
        // EN: X3-01. A C++ base constructor builds the C++ object in the class's hidden fields: the receiver stays the
        //     NativeSharp object, and the node names its class (MIR targets the adapter's constructor entry there).
        // ES: X3-01. Un constructor de base C++ construye el objeto C++ en los campos ocultos de la clase: el receptor
        //     sigue siendo el objeto NativeSharp y el nodo nombra su clase.
        const bool cppBase = *binding->selectedEntryConstructorMemberOrdinal < memberModel_->members().size() &&
                             memberModel_->members()[*binding->selectedEntryConstructorMemberOrdinal].isCppExternal &&
                             binding->kind == ConstructorInitializerKind::ExplicitBase;
        if (cppBase)
        {
            initializerCall->targetTypeOrdinal = binding->containingTypeOrdinal;
        }
        initializerCall->children.push_back(
            makeNode(ProjectOopHirNodeKind::ThisValue, binding->initializerSyntax,
                     inheritanceModel_->typeKeyForOrdinal(cppBase ? binding->containingTypeOrdinal
                                                                  : *binding->targetTypeOrdinal)));
        bool hasOwnedTemporary = false;
        if (binding->resolution == ConstructorInitializerResolutionKind::ResolvedExplicit &&
            binding->initializerSyntax != nullptr)
        {
            if (!binding->selectedEntryConstructorMemberOrdinal.has_value() ||
                *binding->selectedEntryConstructorMemberOrdinal >= memberModel_->members().size())
            {
                error = "NSC-LIMIT-020 selected constructor initializer has no callable metadata";
                return false;
            }
            const ClassMemberSymbol& selectedConstructor =
                memberModel_->members()[*binding->selectedEntryConstructorMemberOrdinal];
            if (!appendConstructorInitializerArguments(*initializerCall, *binding, selectedConstructor, memberOrdinal,
                                                       hasOwnedTemporary, error) ||
                !appendConstructorInitializerDefaults(*initializerCall, *binding, selectedConstructor, error))
            {
                return false;
            }
        }
        // EN: LKF-346: a constructor written without an initializer calls base() implicitly. The
        //     selected base constructor may take parameters with defaults; their values were not
        //     passed and the LLVM verifier rejected the call ("Incorrect number of arguments").
        // ES: LKF-346: un constructor escrito sin inicializador llama a base() de forma implícita. El
        //     constructor base elegido puede tener parámetros con valor predeterminado; esos valores no
        //     se pasaban y el verificador de LLVM rechazaba la llamada ("Incorrect number of arguments").
        else if (binding->resolution == ConstructorInitializerResolutionKind::ResolvedExplicit &&
                 binding->initializerSyntax == nullptr && !binding->selectedDefaultArguments.empty())
        {
            if (*binding->selectedEntryConstructorMemberOrdinal >= memberModel_->members().size())
            {
                error = "LKF-346 implicit base() call has no callable metadata";
                return false;
            }
            if (!appendConstructorInitializerDefaults(
                    *initializerCall, *binding,
                    memberModel_->members()[*binding->selectedEntryConstructorMemberOrdinal], error))
            {
                return false;
            }
        }
        prefix.push_back(
            wrapFullExpressionCleanup(std::move(initializerCall), binding->initializerSyntax, hasOwnedTemporary));
    }
    return true;
}

bool ProjectOopHirModel::appendConstructorFieldInitializerWork(std::vector<std::unique_ptr<ProjectOopHirNode>>& prefix,
                                                               std::size_t memberOrdinal,
                                                               const ClassMemberSymbol& member,
                                                               const ConstructorInitializerBinding* binding,
                                                               std::string& error)
{
    // A this(...) delegating constructor must not execute this type's field initializers:
    // the terminal constructor in the delegation chain executes them exactly once.
    const bool delegatesToThis = binding != nullptr && binding->kind == ConstructorInitializerKind::ExplicitThis;
    if (!delegatesToThis)
    {
        // When the immediate base has only an implicit constructor, Macro A can elide the
        // physical callable and jump to the nearest explicit ancestor.  Stage 37 must still
        // execute field initializers for every skipped implicit base, in base-to-derived order.
        if (binding != nullptr &&
            binding->resolution == ConstructorInitializerResolutionKind::ResolvedImplicitDefault &&
            binding->targetTypeOrdinal.has_value())
        {
            for (const std::size_t typeOrdinal :
                 implicitInitializerTypes(*binding->targetTypeOrdinal, binding->selectedEntryConstructorMemberOrdinal))
            {
                appendInstanceFieldInitializers(typeOrdinal, prefix, error, memberOrdinal);
                if (!error.empty())
                {
                    return false;
                }
                auto completed = makeNode(ProjectOopHirNodeKind::Block, nullptr, "builtin:void");
                completed->stringValue = "constructor.implicit.base.completed";
                completed->targetTypeOrdinal = typeOrdinal;
                prefix.push_back(std::move(completed));
            }
        }
        appendInstanceFieldInitializers(member.declaringTypeOrdinal, prefix, error, memberOrdinal);
        if (!error.empty())
        {
            return false;
        }
    }
    return true;
}

void ProjectOopHirModel::promoteEligibleStackClassLocals(ProjectOopHirFunction& function,
                                                         const std::vector<ProjectOopHirNode*>& localDeclarations)
{
    // Item 323. Promotion is intentionally a post-HIR proof: every use of each local is now
    // visible, including nested control flow and synthesized work. Only a trivial, local class
    // construction whose identity never becomes observable may exchange owned heap storage
    // for frame storage. The one-mebibyte cap matches explicit stackalloc's fixed budget.
    constexpr std::uint64_t kMaximumPromotedObjectBytes = std::uint64_t{1} << 20;
    for (ProjectOopHirNode* declaration : localDeclarations)
    {
        if (declaration == nullptr || !declaration->localOrdinal.has_value() || declaration->children.size() != 1 ||
            declaration->children.front() == nullptr)
        {
            continue;
        }
        ProjectOopHirNode* construction = declaration->children.front().get();
        if (construction->kind != ProjectOopHirNodeKind::ObjectConstruction || construction->argumentCount != 0 ||
            !construction->children.empty() || !construction->constructionOrdinal.has_value() ||
            !construction->targetTypeOrdinal.has_value())
        {
            continue;
        }
        const MethodLocalSymbol* local = localSymbol(declaration->syntax);
        const ObjectConstructionBinding* binding = constructionBinding(construction->syntax);
        const std::size_t targetTypeOrdinal = *construction->targetTypeOrdinal;
        const ClassObjectLayout* layout =
            objectLayoutModel_ != nullptr ? objectLayoutModel_->layoutForType(targetTypeOrdinal) : nullptr;
        if (local == nullptr || local->isStatic || !local->isRaii || local->isReference ||
            local->objectLifetimeOwnership != sema::OwnershipKind::Owned ||
            local->storageOwnership != sema::OwnershipKind::Owned || binding == nullptr ||
            !binding->selectedImplicitDefault || binding->selectedConstructorMemberOrdinal.has_value() ||
            binding->implicitDefaultBaseConstructorMemberOrdinal.has_value() || layout == nullptr ||
            layout->baseTypeOrdinal.has_value() || layout->size == 0 || layout->size > kMaximumPromotedObjectBytes ||
            targetTypeOrdinal >= nameLookup_->namedTypes().size() ||
            nameLookup_->namedTypes()[targetTypeOrdinal].isPrecompiled)
        {
            continue;
        }
        bool hasNontrivialLifetimeMember = false;
        std::vector<std::size_t> fallbackMemberOrdinals;
        std::span<const std::size_t> memberOrdinals = memberModel_->membersDeclaredByType(targetTypeOrdinal);
        if (!memberModel_->hasMembersDeclaredByTypeIndex())
        {
            for (std::size_t ordinal = 0; ordinal < memberModel_->members().size(); ++ordinal)
            {
                if (memberModel_->members()[ordinal].declaringTypeOrdinal == targetTypeOrdinal)
                {
                    fallbackMemberOrdinals.push_back(ordinal);
                }
            }
            memberOrdinals = fallbackMemberOrdinals;
        }
        for (const std::size_t memberOrdinal : memberOrdinals)
        {
            if (memberOrdinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& targetMember = memberModel_->members()[memberOrdinal];
            if (targetMember.kind == ClassMemberKind::Destructor ||
                (targetMember.kind == ClassMemberKind::Field && !targetMember.isStatic &&
                 targetMember.declaredOwnership == sema::OwnershipKind::Owned))
            {
                hasNontrivialLifetimeMember = true;
                break;
            }
        }
        if (hasNontrivialLifetimeMember ||
            !stackClassLocalUsesAreSafe(function.body.get(), declaration, *declaration->localOrdinal))
        {
            continue;
        }
        declaration->stackPromotedObject = true;
        declaration->storageOwnership = sema::OwnershipKind::None;
        construction->stackPromotedObject = true;
        construction->localOrdinal = declaration->localOrdinal;
        construction->storageOwnership = sema::OwnershipKind::None;
    }
}

bool ProjectOopHirModel::promoteScopeClassLocals(const std::vector<ProjectOopHirNode*>& localDeclarations,
                                                 bool coroutine, std::string& error)
{
    // NS304-T13-F03: `scope T x = new T(args)` forces frame storage even with constructor
    // arguments. Sema has already rejected escape, so the alloca cannot dangle.
    constexpr std::uint64_t kMaximumPromotedObjectBytes = std::uint64_t{1} << 20;
    for (ProjectOopHirNode* declaration : localDeclarations)
    {
        const MethodLocalSymbol* implicitLocal = declaration != nullptr ? localSymbol(declaration->syntax) : nullptr;
        const ObjectConstructionBinding* implicitBinding = declaration != nullptr && declaration->syntax != nullptr
                                                               ? constructionBinding(declaration->syntax)
                                                               : nullptr;
        const bool requiresFrameObject = implicitLocal != nullptr && implicitLocal->isScope &&
                                         declaration->syntax != nullptr && declaration->syntax->first() == nullptr &&
                                         implicitBinding != nullptr && !implicitBinding->targetIsStruct;
        // EN: A coroutine keeps the frame object's bytes in its own frame (doc 18).
        // ES: Una corrutina guarda los bytes del objeto de marco en su propio frame (doc 18).
        (void)coroutine;
        if (declaration == nullptr || !declaration->localOrdinal.has_value() || declaration->children.size() != 1 ||
            declaration->children.front() == nullptr)
        {
            if (requiresFrameObject)
            {
                error = "local class construction could not be placed in the frame";
                return false;
            }
            continue;
        }
        ProjectOopHirNode* construction = declaration->children.front().get();
        if (construction->kind != ProjectOopHirNodeKind::ObjectConstruction ||
            !construction->constructionOrdinal.has_value() || !construction->targetTypeOrdinal.has_value())
        {
            if (requiresFrameObject)
            {
                error = "local class construction lacks a frame-eligible constructor";
                return false;
            }
            continue;
        }
        const MethodLocalSymbol* local = localSymbol(declaration->syntax);
        const std::size_t targetTypeOrdinal = *construction->targetTypeOrdinal;
        const ClassObjectLayout* layout =
            objectLayoutModel_ != nullptr ? objectLayoutModel_->layoutForType(targetTypeOrdinal) : nullptr;
        const auto assessments = constructionModel_ != nullptr
                                     ? constructionModel_->classConstructorReceiverAssessments()
                                     : std::span<const ClassConstructorReceiverAssessment>{};
        const bool provenImplicitBase =
            requiresFrameObject && *construction->constructionOrdinal < assessments.size() &&
            assessments[*construction->constructionOrdinal] == ClassConstructorReceiverAssessment::NoEscape;
        if (local == nullptr || !local->isScope || local->isStatic || local->isReference || layout == nullptr ||
            (layout->baseTypeOrdinal.has_value() && !provenImplicitBase) || layout->size == 0 ||
            layout->size > kMaximumPromotedObjectBytes || targetTypeOrdinal >= nameLookup_->namedTypes().size() ||
            nameLookup_->namedTypes()[targetTypeOrdinal].isPrecompiled)
        {
            if (requiresFrameObject)
            {
                error = "local class layout cannot currently be placed in the frame";
                return false;
            }
            continue;
        }
        declaration->stackPromotedObject = true;
        declaration->storageOwnership = sema::OwnershipKind::None;
        construction->stackPromotedObject = true;
        construction->localOrdinal = declaration->localOrdinal;
        construction->storageOwnership = sema::OwnershipKind::None;
    }
    return true;
}

bool ProjectOopHirModel::validateNoHeapRegularFunction(const ProjectOopHirFunction& function,
                                                       const ClassMemberSymbol& member, std::string& error) const
{
    // Object construction is deferred until after the proof so a noheap callable can use a
    // proven frame object. Every construction that remains heap-backed keeps item 321's exact
    // diagnostic and contract.
    if (!function.isNoHeap)
    {
        return true;
    }
    const ProjectOopHirNode* allocation = firstUnpromotedObjectConstruction(function.body.get());
    if (allocation == nullptr)
    {
        return true;
    }
    error = "NS3030: noheap callable '" + member.name + "' cannot contain direct heap allocation '" +
            std::string(projectOopHirNodeKindName(allocation->kind)) + "'";
    return false;
}

bool ProjectOopHirModel::appendRegularCoroutineFunctions(ProjectOopHirFunction function, std::string& error)
{
    std::unique_ptr<ProjectOopHirFunction> poll;
    std::unique_ptr<ProjectOopHirFunction> moveNext;
    std::unique_ptr<ProjectOopHirFunction> drop;
    if (function.body != nullptr)
    {
        ownDroppableTemporaries(function.body.get());
    }
    // NS304-T07-F02: an async generator is ONE machine (await + yield) — the async-generator
    // split produces MoveNext (future) + poll + drop. A precompiled declaration (no lowered
    // body) is NOT re-split: its facade symbols live in the referenced .lib, so the consumer
    // calls them instead of synthesizing empty duplicates.
    const bool hasBody = function.body != nullptr && !function.isImportedNative;
    const bool asyncGenerator = hasBody && !function.constructor && !function.destructor &&
                                function.effects.contains(sema::Effect::Generator) &&
                                function.effects.contains(sema::Effect::Async);
    if (asyncGenerator)
    {
        auto split = splitAsyncGeneratorFunction(function, error);
        if (split.size() != 3U)
        {
            return false;
        }
        moveNext = std::move(split[0]);
        poll = std::move(split[1]);
        drop = std::move(split[2]);
    }
    else
    {
        if (hasBody && !function.constructor && !function.destructor && function.effects.contains(sema::Effect::Async))
        {
            poll = splitAsyncFunction(function, error);
            if (poll == nullptr)
            {
                return false;
            }
            drop = createAsyncFunctionDrop(function, function.returnTypeKey, function.body->syntax);
        }
        if (hasBody && !function.constructor && !function.destructor &&
            function.effects.contains(sema::Effect::Generator))
        {
            auto split = splitGeneratorFunction(function, error);
            if (split.first == nullptr)
            {
                return false;
            }
            moveNext = std::move(split.first);
            drop = std::move(split.second);
        }
    }
    std::unique_ptr<ProjectOopHirFunction> entry;
    if (poll && isAsyncEntryMain(function))
    {
        entry = createAsyncEntryFunction(function, error);
        if (entry == nullptr)
        {
            return false;
        }
    }
    if (!functionByMember_.empty())
    {
        functionByMember_[function.memberOrdinal] = functions_.size();
    }
    const std::size_t wrapperIndex = functions_.size();
    functions_.push_back(std::move(function));
    if (poll)
    {
        functions_.push_back(std::move(*poll));
    }
    if (moveNext)
    {
        functions_.push_back(std::move(*moveNext));
    }
    if (drop)
    {
        functions_.push_back(std::move(*drop));
    }
    if (entry)
    {
        functions_.push_back(std::move(*entry));
    }
    recordCoroutineBody(wrapperIndex);
    return true;
}

bool ProjectOopHirModel::buildRegularFunction(std::size_t memberOrdinal, std::string& error)
{
    const ClassMemberSymbol& member = memberModel_->members()[memberOrdinal];
    if (regularFunctionShouldBeSkipped(memberOrdinal, member))
    {
        return true;
    }
    if (member.isCppExternal)
    {
        ClassMemberSymbol external = member;
        external.precompiledMangledName = member.cppExternalSymbol;
        return appendPrecompiledRegularFunction(memberOrdinal, external, error);
    }
    if ((member.kind == ClassMemberKind::Method || member.kind == ClassMemberKind::Constructor) &&
        member.isPrecompiled && !member.isImportedC)
    {
        return appendPrecompiledRegularFunction(memberOrdinal, member, error);
    }
    if (member.isImportedC)
    {
        appendImportedCRegularFunction(memberOrdinal, member);
        return true;
    }
    if (member.syntax == nullptr || member.syntax->first() == nullptr)
    {
        error = "Stage 35 concrete OOP callable has no body: " + member.signatureKey;
        return false;
    }
    if (member.declaringTypeOrdinal >= nameLookup_->namedTypes().size())
    {
        error = "Stage 34 OOP callable refers to invalid declaring type ordinal";
        return false;
    }

    ProjectOopHirFunction function;
    initializeRegularFunction(function, memberOrdinal, member);
    std::vector<std::unique_ptr<ProjectOopHirNode>> cleanupNodes;
    if (!appendRegularFunctionParameterCleanups(function, member, cleanupNodes, error))
    {
        return false;
    }
    loweringAsyncBody_ = function.effects.contains(sema::Effect::Async);
    auto* products = internal::FunctionProducts::current(methodBodyModel_);
    if (products)
    {
        function.body = products->restore(memberOrdinal);
    }
    if (!function.body)
    {
        function.body = lowerBlock(member.syntax->first(), memberOrdinal, error);
        if (products && function.body && error.empty())
        {
            products->capture(memberOrdinal, *function.body);
        }
    }
    activeHirCleanupRegions_.clear();
    if (function.body == nullptr)
    {
        return false;
    }
    if (!cleanupNodes.empty())
    {
        function.body->children.insert(function.body->children.begin(), std::make_move_iterator(cleanupNodes.begin()),
                                       std::make_move_iterator(cleanupNodes.end()));
    }
    if (!prependConstructorWork(function, memberOrdinal, member, error))
    {
        return false;
    }
    std::vector<ProjectOopHirNode*> localDeclarations;
    collectLocalDeclarations(function.body.get(), localDeclarations);
    promoteEligibleStackClassLocals(function, localDeclarations);
    if (!promoteScopeClassLocals(localDeclarations,
                                 function.effects.contains(sema::Effect::Async) ||
                                     function.effects.contains(sema::Effect::Generator),
                                 error))
    {
        return false;
    }
    if (!validateNoHeapRegularFunction(function, member, error))
    {
        return false;
    }
    return appendRegularCoroutineFunctions(std::move(function), error);
}

bool ProjectOopHirModel::buildRegularFunctionsSequentially(std::optional<std::size_t> memberFilter, std::string& error)
{
    // With a filter only that member is built (when it exists), as the loop below would do after
    // skipping every other ordinal.
    if (memberFilter.has_value())
    {
        return *memberFilter >= memberModel_->members().size() || buildRegularFunction(*memberFilter, error);
    }
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel_->members().size(); ++memberOrdinal)
    {
        if (!buildRegularFunction(memberOrdinal, error))
        {
            return false;
        }
    }
    return true;
}

void ProjectOopHirModel::initializeNamespaceFunction(ProjectOopHirFunction& function, std::size_t functionOrdinal,
                                                     const NamespaceFunctionSymbol& symbol) const
{
    function.memberOrdinal = memberModel_->members().size() + functionOrdinal;
    function.namespaceFunctionOrdinal = functionOrdinal;
    function.declaringTypeOrdinal = nameLookup_->namedTypes().size();
    function.isStatic = true;
    function.inliningPolicy = symbol.inliningPolicy;
    function.referenceReturn = symbol.isReferenceReturn;
    function.isVariadic = symbol.isVariadic;
    function.isExportedC = symbol.isExportedC;
    if (symbol.isExportedC)
    {
        function.cAbiName = symbol.name;
    }
    function.mangledName = symbol.mangledName;
    function.cppAbiPlan = symbol.cppAbiPlan;
    function.debugDisplayName = symbol.namespaceName.empty() ? symbol.name : symbol.namespaceName + "." + symbol.name;
    function.returnTypeKey = symbol.declaredTypeKey;
    function.errorTypeKey = symbol.declaredErrorTypeKey;
    function.effects = symbol.effects;
    if (metaprogrammingModel_ != nullptr && nameLookup_ != nullptr)
    {
        const auto namespaceDeclarations = nameLookup_->namespaceFunctions();
        for (const StaticAttributeInfo& attribute : metaprogrammingModel_->attributes())
        {
            if (!attribute.namespaceFunctionOrdinal.has_value() ||
                *attribute.namespaceFunctionOrdinal >= namespaceDeclarations.size())
            {
                continue;
            }
            const NamespaceFunctionDeclaration& decl = namespaceDeclarations[*attribute.namespaceFunctionOrdinal];
            bool matches = false;
            if (decl.syntax != nullptr)
            {
                matches = decl.syntax == symbol.declarationSyntax || decl.syntax == symbol.definitionSyntax;
                if (!matches)
                {
                    for (const NamespaceFunctionPart& part : symbol.parts)
                    {
                        if (part.syntax == decl.syntax)
                        {
                            matches = true;
                            break;
                        }
                    }
                }
            }
            else
            {
                matches = decl.projectOrdinal == symbol.projectOrdinal && decl.sourceOrdinal == symbol.sourceOrdinal &&
                          decl.range.begin().offset() == symbol.range.begin().offset() &&
                          decl.range.end().offset() == symbol.range.end().offset();
            }
            if (!matches)
            {
                continue;
            }
            MemoryContractInfo contract;
            std::string parseError;
            if (ProjectMetaprogrammingModel::parseMemoryContractAttribute(attribute, contract, parseError))
            {
                function.memoryContracts.push_back(contract);
            }
        }
    }
    function.returnOwnership = symbol.declaredOwnership;
    for (const MethodParameterSymbol& parameter : symbol.parameters)
    {
        function.parameterNames.push_back(parameter.name);
        function.parameterTypeKeys.push_back(parameter.typeKey);
        function.parameterPassKinds.push_back(parameter.passKind);
        function.parameterOwnerships.push_back(parameter.ownership);
    }
}

bool ProjectOopHirModel::appendNamespaceFunctionParameterCleanups(
    ProjectOopHirFunction&, std::size_t callableOrdinal, const NamespaceFunctionSymbol& symbol,
    std::vector<std::unique_ptr<ProjectOopHirNode>>& cleanupNodes, std::string& error)
{
    activeHirCleanupRegions_.clear();
    const ProjectOopHirModel* indexSource = lookupSource_ == nullptr ? this : lookupSource_;
    std::vector<std::size_t> fallbackOrdinals;
    std::span<const std::size_t> cleanupOrdinals;
    if (indexSource->indexes_ != nullptr && indexSource->indexes_->hasHirCleanupOwnerIndex())
    {
        cleanupOrdinals = indexSource->indexes_->hirCleanupRegionOrdinalsForMember(callableOrdinal);
    }
    else
    {
        fallbackOrdinals.resize(methodBodyModel_->cleanupRegions().size());
        std::iota(fallbackOrdinals.begin(), fallbackOrdinals.end(), 0U);
        cleanupOrdinals = fallbackOrdinals;
    }
    for (const std::size_t cleanupOrdinal : cleanupOrdinals)
    {
        const MethodCleanupRegion& region = methodBodyModel_->cleanupRegions()[cleanupOrdinal];
        if (region.methodMemberOrdinal != callableOrdinal ||
            (region.kind != MethodCleanupRegionKind::OwnedParameterDestroy &&
             region.kind != MethodCleanupRegionKind::ValueParameterDrop) ||
            !region.resourceParameterOrdinal.has_value())
        {
            continue;
        }
        const std::size_t parameterOrdinal = *region.resourceParameterOrdinal;
        if (parameterOrdinal >= symbol.parameters.size())
        {
            error = "namespace function owned-parameter cleanup has an invalid parameter ordinal";
            return false;
        }
        activeHirCleanupRegions_.push_back(cleanupOrdinal);
        auto cleanup = makeNode(ProjectOopHirNodeKind::OwnedParameterCleanup, symbol.definitionSyntax,
                                symbol.parameters[parameterOrdinal].typeKey);
        cleanup->parameterOrdinal = parameterOrdinal;
        cleanup->cleanupRegionOrdinal = cleanupOrdinal;
        cleanup->automaticDestruction = region.kind == MethodCleanupRegionKind::ValueParameterDrop;
        cleanupNodes.push_back(std::move(cleanup));
    }
    return true;
}

bool ProjectOopHirModel::buildNamespaceFunction(std::size_t functionOrdinal, bool distinctDlls, std::string& error)
{
    const NamespaceFunctionSymbol& symbol = namespaceFunctionModel_->functions()[functionOrdinal];
    ProjectOopHirFunction function;
    initializeNamespaceFunction(function, functionOrdinal, symbol);

    if (symbol.definitionSyntax == nullptr)
    {
        if (!symbol.cppCanonicalIdentity.empty())
        {
            // EN: T08-D22: `__vectorcall` C functions are imported with their convention.
            // ES: T08-D22: las funciones C `__vectorcall` se importan con su convencion.
            function.cppVectorCall = symbol.cppCallingConvention == "vectorcall";
            function.cppRegCall = symbol.cppCallingConvention == "regcall";
            function.cppPreserveMost = symbol.cppCallingConvention == "preserve_most";
            function.cppPreserveAll = symbol.cppCallingConvention == "preserve_all";
            function.cppPreserveNone = symbol.cppCallingConvention == "preserve_none";
            function.cppSysVCall = symbol.cppCallingConvention == "sysv_abi";
            function.cppFactoryConstruction = symbol.cppFactoryConstruction; // X2-05
            function.cppObjectSizeModes = symbol.cppObjectSizeModes;
            // C3-02: the widths of the `_BitInt(N)` positions whose carrier is wider than N. / Los anchos de las
            //     posiciones `_BitInt(N)` cuyo portador es mas ancho que N.
            {
                const auto width = [](const interop::CppType& type) -> std::uint8_t
                {
                    return type.bitIntWidth && type.sizeBits && *type.bitIntWidth < *type.sizeBits &&
                                   *type.bitIntWidth <= 128U
                               ? static_cast<std::uint8_t>(*type.bitIntWidth)
                               : 0U;
                };
                std::vector<std::uint8_t> widths;
                for (const auto& parameter : symbol.cppParameterTypes)
                {
                    widths.push_back(width(parameter));
                }
                widths.push_back(symbol.cppReturnType ? width(*symbol.cppReturnType) : 0U);
                if (std::any_of(widths.begin(), widths.end(),
                                [](std::uint8_t value)
                                {
                                    return value != 0U;
                                }))
                {
                    function.cppBitIntWidths = std::move(widths);
                }
            }
            // EN: T09-003. Clang passes a C enum by value as its underlying integer. The convention gates below
            //     read these keys, where each C enum whose Clang identity, size and underlying integer match the
            //     imported enum is replaced by that integer; any other key is kept and judged as before.
            // ES: T09-003. Clang pasa un enum C por valor como su entero subyacente. Las compuertas de convencion
            //     leen estas claves: cada enum C cuya identidad de Clang, tamano y entero subyacente coinciden con
            //     el enum importado se sustituye por ese entero; cualquier otra clave se conserva y se juzga igual.
            const auto cEnumAbiKey = [&](const std::string& key, const interop::CppType& source) -> std::string
            {
                if (!nameLookup_ || source.kind != interop::CppTypeKind::Enumeration || source.isConst ||
                    source.isVolatile || source.isRestrict || !source.enumIdentity || !source.enumIdentity->clangUsr ||
                    source.enumIdentity->clangUsr->empty() || !source.enumUnderlying)
                {
                    return key;
                }
                const auto mapped = cppEnumAbiScalarKey(nameLookup_, key);
                if (!mapped)
                {
                    return key;
                }
                const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(key).substr(5));
                const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                const auto* info = builtins::findIntegerType(*mapped);
                const auto underlyingKind = source.enumUnderlying->kind;
                if (!imported || !info || imported->clangUsr != source.enumIdentity->clangUsr ||
                    source.sizeBits != info->width || source.alignmentBits != info->width ||
                    source.enumUnderlying->sizeBits != info->width ||
                    (underlyingKind != interop::CppTypeKind::SignedInteger &&
                     underlyingKind != interop::CppTypeKind::UnsignedInteger) ||
                    (underlyingKind == interop::CppTypeKind::SignedInteger) != info->isSigned)
                {
                    return key;
                }
                return *mapped;
            };
            std::vector<std::string> abiParameterKeys = function.parameterTypeKeys;
            std::string abiReturnKey = function.returnTypeKey;
            bool cEnumIdentitiesValid = true;
            if (symbol.cppParameterTypes.size() == abiParameterKeys.size())
            {
                for (std::size_t i = 0; i < abiParameterKeys.size(); ++i)
                {
                    abiParameterKeys[i] = cEnumAbiKey(abiParameterKeys[i], symbol.cppParameterTypes[i]);
                    if (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Enumeration &&
                        abiParameterKeys[i] == function.parameterTypeKeys[i])
                    {
                        cEnumIdentitiesValid = false;
                    }
                }
            }
            if (symbol.cppReturnType)
            {
                abiReturnKey = cEnumAbiKey(abiReturnKey, *symbol.cppReturnType);
                if (symbol.cppReturnType->kind == interop::CppTypeKind::Enumeration &&
                    abiReturnKey == function.returnTypeKey)
                {
                    cEnumIdentitiesValid = false;
                }
            }
            const auto scalarObjectSizeType = [](const std::string& type)
            {
                return type.ends_with('*') || type == "builtin:void" || type == "builtin:bool" ||
                       type == "builtin:sbyte" || type == "builtin:byte" || type == "builtin:short" ||
                       type == "builtin:ushort" || type == "builtin:int" || type == "builtin:uint" ||
                       type == "builtin:long" || type == "builtin:ulong" || type == "builtin:float" ||
                       type == "builtin:double";
            };
            const bool sysvScalarObjectSize = function.cppSysVCall && scalarObjectSizeType(function.returnTypeKey) &&
                                              std::ranges::all_of(function.parameterTypeKeys, scalarObjectSizeType);
            // SysV records use a checked Clang call plan for both fixed and variadic calls.
            const bool hasRecordResult =
                symbol.cppReturnType && symbol.cppReturnType->kind == interop::CppTypeKind::Record;
            const bool hasFixedObjectSizePlan =
                !function.isVariadic && symbol.cppAbiPlan && !symbol.cppAbiPlan->objectSizeAfter.empty();
            const bool sysvPlannedObjectSize =
                function.cppSysVCall && (function.isVariadic || hasFixedObjectSizePlan) &&
                (scalarObjectSizeType(function.returnTypeKey) || hasRecordResult) &&
                std::ranges::all_of(function.parameterTypeKeys,
                                    [&](const std::string& type)
                                    {
                                        return scalarObjectSizeType(type) ||
                                               (type.starts_with("type:") && !type.ends_with('*'));
                                    });
            const bool hasFixedRecord = std::ranges::any_of(symbol.cppParameterTypes,
                                                            [](const auto& type)
                                                            {
                                                                return type.kind == interop::CppTypeKind::Record;
                                                            });
            if (sysvPlannedObjectSize && (hasFixedRecord || hasRecordResult))
            {
                if (hasRecordResult)
                {
                    const auto& result = *symbol.cppReturnType;
                    const auto ordinal =
                        nameLookup_ && function.returnTypeKey.starts_with("type:")
                            ? nameLookup_->typeOrdinalForIdentity(std::string_view(function.returnTypeKey).substr(5))
                            : std::nullopt;
                    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                    if (!imported || imported->isIncomplete || !imported->deferredImportError.empty() ||
                        !imported->objectLayout || !result.sizeBits || !result.alignmentBits ||
                        !result.recordIdentity || !result.recordIdentity->clangUsr ||
                        imported->clangUsr != result.recordIdentity->clangUsr ||
                        imported->objectLayout->sizeBytes * 8 != *result.sizeBits ||
                        imported->objectLayout->alignmentBytes * 8 != *result.alignmentBits ||
                        (imported->origin != CppImportedTypeOrigin::CStruct &&
                         imported->origin != CppImportedTypeOrigin::CUnion &&
                         !(imported->origin == CppImportedTypeOrigin::CppRecord &&
                           nameLookup_->cppTrivialValueEligible(*ordinal))))
                    {
                        error = "sysv_abi record return identity or layout is invalid for " + symbol.mangledName;
                        return false;
                    }
                }
                if (function.isVariadic && cppVariadicCallPlanProvider_)
                {
                    function.cppVariadicBasePlan = cppVariadicCallPlanProvider_(symbol, {});
                }
                else if (hasFixedObjectSizePlan)
                {
                    auto fixed = interop::makeSysVFixedObjectSizeCallPlan(*symbol.cppAbiPlan, symbol.mangledName);
                    if (fixed)
                    {
                        function.cppVariadicBasePlan =
                            std::make_shared<const interop::abi_plan::VariadicCallPlan>(std::move(*fixed));
                    }
                }
                if (!function.cppVariadicBasePlan ||
                    !interop::validateCppVariadicSysVCallPlan(*function.cppVariadicBasePlan, symbol.mangledName,
                                                              function.parameterTypeKeys.size()) ||
                    function.cppVariadicBasePlan->arguments.size() != function.parameterTypeKeys.size() ||
                    (hasRecordResult &&
                     function.cppVariadicBasePlan->result.passing != interop::abi_plan::Passing::Indirect &&
                     function.cppVariadicBasePlan->result.passing != interop::abi_plan::Passing::Direct) ||
                    (!hasRecordResult &&
                     function.cppVariadicBasePlan->result.passing == interop::abi_plan::Passing::Indirect))
                {
                    error = "sysv_abi record call plan is not available for " + symbol.mangledName;
                    return false;
                }
            }
            const bool supportedSysVRecordPlan = sysvPlannedObjectSize && (hasFixedRecord || hasRecordResult) &&
                                                 static_cast<bool>(function.cppVariadicBasePlan);
            for (const auto mode : function.cppObjectSizeModes)
            {
                if (mode > 8 || (mode && symbol.cppCallingConvention != "cdecl" && !sysvScalarObjectSize &&
                                 !supportedSysVRecordPlan))
                {
                    error = "object size mode or calling convention is not yet supported for " + symbol.mangledName;
                    return false;
                }
            }
            const bool preserveNoneMixed =
                abiReturnKey == "builtin:double" && abiParameterKeys.size() == 4 &&
                abiParameterKeys[0] == "builtin:double" && abiParameterKeys[1] == "builtin:int*" &&
                abiParameterKeys[2] == "builtin:short" && abiParameterKeys[3] == "builtin:bool";
            const bool preserveNoneSingle =
                abiParameterKeys.size() == 1 &&
                ((abiReturnKey == abiParameterKeys[0] &&
                  (abiReturnKey == "builtin:float" || abiReturnKey == "builtin:int" || abiReturnKey == "builtin:uint" ||
                   abiReturnKey == "builtin:long" || abiReturnKey == "builtin:ulong" ||
                   abiReturnKey == "builtin:double" || abiReturnKey == "builtin:bool" ||
                   abiReturnKey == "builtin:sbyte" || abiReturnKey == "builtin:byte" ||
                   abiReturnKey == "builtin:short" || abiReturnKey == "builtin:ushort")) ||
                 (abiReturnKey == "builtin:void" && abiParameterKeys[0] == "builtin:int*"));
            const bool preserveNoneMixedInt = abiReturnKey == "builtin:long" && abiParameterKeys.size() == 3 &&
                                              abiParameterKeys[0] == "builtin:long" &&
                                              abiParameterKeys[1] == "builtin:uint" &&
                                              abiParameterKeys[2] == "builtin:float";
            const bool preserveNoneScalarConversions =
                abiParameterKeys.size() == 1 &&
                ((abiReturnKey == "builtin:int" && abiParameterKeys[0] == "builtin:short") ||
                 (abiReturnKey == "builtin:uint" && abiParameterKeys[0] == "builtin:byte") ||
                 (abiReturnKey == "builtin:long" && abiParameterKeys[0] == "builtin:int") ||
                 (abiReturnKey == "builtin:double" && abiParameterKeys[0] == "builtin:float"));
            const bool preserveNoneRecord =
                function.parameterTypeKeys.size() == 1 && function.returnTypeKey == function.parameterTypeKeys[0] &&
                isStructValueType(function.returnTypeKey) && symbol.cppReturnType &&
                symbol.cppReturnType->kind == interop::CppTypeKind::Record &&
                (symbol.cppReturnType->sizeBits == 64 || symbol.cppReturnType->sizeBits == 96 ||
                 symbol.cppReturnType->sizeBits == 128 || symbol.cppReturnType->sizeBits == 160 ||
                 symbol.cppReturnType->sizeBits == 192 || symbol.cppReturnType->sizeBits == 224 ||
                 symbol.cppReturnType->sizeBits == 256 || symbol.cppReturnType->sizeBits == 320) &&
                symbol.cppReturnType->recordIdentity && symbol.cppReturnType->recordIdentity->clangUsr &&
                symbol.cppParameterTypes.size() == 1 &&
                symbol.cppParameterTypes[0].kind == interop::CppTypeKind::Record &&
                symbol.cppParameterTypes[0].sizeBits == symbol.cppReturnType->sizeBits &&
                symbol.cppParameterTypes[0].recordIdentity &&
                symbol.cppParameterTypes[0].recordIdentity->clangUsr == symbol.cppReturnType->recordIdentity->clangUsr;
            const bool preserveNonePlannedRecord = [&]
            {
                if (!function.cppPreserveNone || !symbol.cppAbiPlan || !symbol.cppReturnType ||
                    function.parameterTypeKeys.size() != 1 || function.returnTypeKey != function.parameterTypeKeys[0] ||
                    !isStructValueType(function.returnTypeKey))
                {
                    return false;
                }
                interop::CppFunctionType signature;
                signature.returnType = *symbol.cppReturnType;
                signature.parameterTypes = symbol.cppParameterTypes;
                signature.callingConvention = symbol.cppCallingConvention;
                signature.hasPrototype = true;
                signature.variadic = function.isVariadic;
                return interop::abi_plan::isPreserveNoneCppRecordRoundTrip(*symbol.cppAbiPlan, signature,
                                                                           symbol.mangledName);
            }();
            const bool preserveNonePlannedScalar = [&]
            {
                if (!function.cppPreserveNone || !symbol.cppAbiPlan || !symbol.cppReturnType ||
                    symbol.cppParameterTypes.size() != function.parameterTypeKeys.size())
                {
                    return false;
                }
                const auto recordPointerMatches = [&](const interop::CppType& source, std::string_view key)
                {
                    const auto* leaf = &source;
                    unsigned depth = 0;
                    while (leaf->kind == interop::CppTypeKind::Pointer && leaf->element)
                    {
                        if (++depth > 16 || !key.ends_with('*'))
                        {
                            return false;
                        }
                        key.remove_suffix(1);
                        leaf = leaf->element.get();
                    }
                    if (leaf->kind != interop::CppTypeKind::Record)
                    {
                        return true;
                    }
                    if (!key.starts_with("type:") || !nameLookup_ || !leaf->recordIdentity || !leaf->sizeBits ||
                        !leaf->alignmentBits)
                    {
                        return false;
                    }
                    const auto ordinal = nameLookup_->typeOrdinalForIdentity(key.substr(5));
                    const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                    // C structs and unions are always trivially copyable; C++ records must be trivial values.
                    const bool valueRecord = imported && (imported->origin == CppImportedTypeOrigin::CStruct ||
                                                          imported->origin == CppImportedTypeOrigin::CUnion ||
                                                          (imported->origin == CppImportedTypeOrigin::CppRecord &&
                                                           nameLookup_->cppTrivialValueEligible(*ordinal)));
                    return ordinal && valueRecord && !imported->isIncomplete && imported->deferredImportError.empty() &&
                           imported->objectLayout && imported->clangUsr == leaf->recordIdentity->clangUsr &&
                           imported->objectLayout->sizeBytes * 8 == *leaf->sizeBits &&
                           imported->objectLayout->alignmentBytes * 8 == *leaf->alignmentBits;
                };
                if (!recordPointerMatches(*symbol.cppReturnType, function.returnTypeKey))
                {
                    return false;
                }
                for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                {
                    if (!recordPointerMatches(symbol.cppParameterTypes[i], function.parameterTypeKeys[i]))
                    {
                        return false;
                    }
                }
                interop::CppFunctionType signature;
                signature.returnType = *symbol.cppReturnType;
                signature.parameterTypes = symbol.cppParameterTypes;
                signature.callingConvention = symbol.cppCallingConvention;
                signature.hasPrototype = true;
                signature.variadic = function.isVariadic;
                return interop::abi_plan::isPreserveNoneCppScalarPlan(*symbol.cppAbiPlan, signature,
                                                                      symbol.mangledName) ||
                       interop::abi_plan::isPreserveNoneCppScalarWithRecord(*symbol.cppAbiPlan, signature,
                                                                            symbol.mangledName);
            }();
            if (function.cppPreserveNone && (function.isVariadic || !cEnumIdentitiesValid ||
                                             (!preserveNoneMixed && !preserveNoneSingle && !preserveNoneMixedInt &&
                                              !preserveNoneScalarConversions && !preserveNoneRecord &&
                                              !preserveNonePlannedRecord && !preserveNonePlannedScalar)))
            {
                error = "preserve_none does not yet support this signature for " + symbol.mangledName;
                return false;
            }
            const auto preserveParameter = [this](const std::string& type)
            {
                return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" ||
                       type == "builtin:ulong" || type == "builtin:sbyte" || type == "builtin:byte" ||
                       type == "builtin:short" || type == "builtin:ushort" || type == "builtin:float" ||
                       type == "builtin:double" || type == "builtin:bool" || type.ends_with('*') ||
                       isStructValueType(type);
            };
            if ((function.cppPreserveMost || function.cppPreserveAll) &&
                (function.isVariadic || !cEnumIdentitiesValid ||
                 (abiReturnKey != "builtin:int" && abiReturnKey != "builtin:long" && abiReturnKey != "builtin:double" &&
                  abiReturnKey != "builtin:void" && !abiReturnKey.ends_with('*') && abiReturnKey != "builtin:bool" &&
                  abiReturnKey != "builtin:sbyte" && abiReturnKey != "builtin:byte" &&
                  abiReturnKey != "builtin:short" && abiReturnKey != "builtin:ushort" &&
                  abiReturnKey != "builtin:uint" && abiReturnKey != "builtin:ulong" &&
                  abiReturnKey != "builtin:float" && !isStructValueType(abiReturnKey)) ||
                 !std::ranges::all_of(abiParameterKeys, preserveParameter)))
            {
                error = symbol.cppCallingConvention + " does not yet support this signature for " + symbol.mangledName;
                return false;
            }
            const auto regCallScalar = [](const std::string& type)
            {
                return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" ||
                       type == "builtin:ulong" || type == "builtin:float" || type == "builtin:double" ||
                       type == "builtin:sbyte" || type == "builtin:byte" || type == "builtin:short" ||
                       type == "builtin:ushort" || type == "builtin:bool";
            };
            const bool regCallRecordRoundTrip =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType &&
                symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                symbol.cppReturnType->alignmentBits && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                *symbol.cppReturnType->alignmentBits % 8 == 0 && symbol.cppParameterTypes.size() == 1 &&
                symbol.cppParameterTypes[0].kind == interop::CppTypeKind::Record &&
                symbol.cppParameterTypes[0].sizeBits == symbol.cppReturnType->sizeBits &&
                symbol.cppParameterTypes[0].alignmentBits == symbol.cppReturnType->alignmentBits &&
                function.parameterTypeKeys.size() == 1 && function.parameterTypeKeys[0] == function.returnTypeKey &&
                isStructValueType(function.returnTypeKey) &&
                (interop::abi_plan::isRegCallWin64RecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName,
                                                                  *symbol.cppReturnType->sizeBits / 8,
                                                                  *symbol.cppReturnType->alignmentBits / 8) ||
                 interop::abi_plan::isRegCallWin64FloatRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName,
                                                                       *symbol.cppReturnType->sizeBits / 8,
                                                                       *symbol.cppReturnType->alignmentBits / 8));
            const bool regCallRecordIntRoundTrip =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType &&
                symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                symbol.cppReturnType->alignmentBits && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                *symbol.cppReturnType->alignmentBits % 8 == 0 && symbol.cppParameterTypes.size() >= 2 &&
                symbol.cppParameterTypes[0].kind == interop::CppTypeKind::Record &&
                symbol.cppParameterTypes[0].sizeBits == symbol.cppReturnType->sizeBits &&
                symbol.cppParameterTypes[0].alignmentBits == symbol.cppReturnType->alignmentBits &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                function.parameterTypeKeys[0] == function.returnTypeKey &&
                std::all_of(function.parameterTypeKeys.begin() + 1, function.parameterTypeKeys.end(),
                            [](const auto& type)
                            {
                                return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" ||
                                       type == "builtin:ulong" || type.ends_with('*') || type == "builtin:sbyte" ||
                                       type == "builtin:byte" || type == "builtin:short" || type == "builtin:ushort" ||
                                       type == "builtin:bool" || type == "builtin:float" || type == "builtin:double";
                            }) &&
                isStructValueType(function.returnTypeKey) &&
                interop::abi_plan::isRegCallWin64FloatRecordRoundTrip(
                    *symbol.cppAbiPlan, symbol.mangledName, *symbol.cppReturnType->sizeBits / 8,
                    *symbol.cppReturnType->alignmentBits / 8, function.parameterTypeKeys.size() - 1, true) &&
                interop::abi_plan::regCallFloatRecordTailMatches(*symbol.cppAbiPlan, symbol.cppParameterTypes);
            const auto expandedRecords =
                symbol.cppAbiPlan ? interop::abi_plan::regCallExpandedRecordCount(*symbol.cppAbiPlan) : 0;
            const bool regCallRecordSequence =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType &&
                symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                symbol.cppReturnType->alignmentBits && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                *symbol.cppReturnType->alignmentBits % 8 == 0 && expandedRecords >= 2 &&
                expandedRecords <= symbol.cppParameterTypes.size() &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                isStructValueType(function.returnTypeKey) &&
                [&]
            {
                for (std::size_t i = 0; i < expandedRecords; ++i)
                {
                    const auto& parameter = symbol.cppParameterTypes[i];
                    if (!isStructValueType(function.parameterTypeKeys[i]) ||
                        parameter.kind != interop::CppTypeKind::Record || !parameter.recordIdentity ||
                        !parameter.recordIdentity->clangUsr || parameter.recordIdentity->clangUsr->empty() ||
                        !parameter.sizeBits || parameter.alignmentBits != 32 ||
                        *parameter.sizeBits != symbol.cppAbiPlan->logicalParameters[i].physicalCount * 32)
                    {
                        return false;
                    }
                }
                return true;
            }() &&
                interop::abi_plan::isRegCallWin64FloatRecordSequence(*symbol.cppAbiPlan, symbol.mangledName,
                                                                     *symbol.cppReturnType->sizeBits / 8,
                                                                     *symbol.cppReturnType->alignmentBits / 8) &&
                interop::abi_plan::regCallFloatRecordTailMatches(*symbol.cppAbiPlan, symbol.cppParameterTypes,
                                                                 expandedRecords);
            const auto regCallAdditionalRecordEligible = [&](std::size_t i)
            {
                const auto& key = function.parameterTypeKeys[i];
                const auto& parameter = symbol.cppParameterTypes[i];
                const auto& logical = symbol.cppAbiPlan->logicalParameters[i];
                const auto ordinal = nameLookup_ && key.starts_with("type:")
                                         ? nameLookup_->typeOrdinalForIdentity(std::string_view(key).substr(5))
                                         : std::nullopt;
                const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                return interop::abi_plan::regCallRecordResultIdentityConsistent(*symbol.cppReturnType, parameter) &&
                       isStructValueType(key) && imported && !imported->isIncomplete &&
                       imported->deferredImportError.empty() && imported->objectLayout && parameter.sizeBits &&
                       parameter.alignmentBits && imported->objectLayout->sizeBytes * 8 == *parameter.sizeBits &&
                       imported->objectLayout->alignmentBytes * 8 == *parameter.alignmentBits &&
                       parameter.recordIdentity && imported->clangUsr == parameter.recordIdentity->clangUsr &&
                       (imported->origin != CppImportedTypeOrigin::CppRecord ||
                        nameLookup_->cppTrivialValueEligible(*ordinal)) &&
                       logical.firstPhysical < symbol.cppAbiPlan->physicalParameters.size() &&
                       (interop::abi_plan::regCallDirectIntegerRecordMatches(
                            parameter, logical, symbol.cppAbiPlan->physicalParameters[logical.firstPhysical]) ||
                        interop::abi_plan::regCallIndirectRecordMatches(
                            parameter, logical, symbol.cppAbiPlan->physicalParameters[logical.firstPhysical]));
            };
            const bool regCallRecordInterleaved =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType &&
                symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                symbol.cppReturnType->alignmentBits && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                *symbol.cppReturnType->alignmentBits % 8 == 0 &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                symbol.cppAbiPlan->logicalParameters.size() == symbol.cppParameterTypes.size() &&
                isStructValueType(function.returnTypeKey) &&
                (interop::abi_plan::isRegCallWin64FloatRecordInterleaved(*symbol.cppAbiPlan, symbol.mangledName,
                                                                         *symbol.cppReturnType->sizeBits / 8,
                                                                         *symbol.cppReturnType->alignmentBits / 8) ||
                 (((interop::abi_plan::isRegCallWin64DoubleRecordInterleaved(
                        *symbol.cppAbiPlan, symbol.mangledName, *symbol.cppReturnType->sizeBits / 8,
                        *symbol.cppReturnType->alignmentBits / 8) ||
                    interop::abi_plan::isRegCallWin64HomogeneousRecordReturn(
                        *symbol.cppAbiPlan, symbol.mangledName, *symbol.cppReturnType->sizeBits / 8,
                        *symbol.cppReturnType->alignmentBits / 8)) ||
                   interop::abi_plan::isRegCallWin64FloatRecordsReturningCompactRecord(
                       *symbol.cppAbiPlan, symbol.mangledName, *symbol.cppReturnType->sizeBits / 8,
                       *symbol.cppReturnType->alignmentBits / 8) ||
                   interop::abi_plan::isRegCallWin64FloatRecordsReturningIndirectRecord(
                       *symbol.cppAbiPlan, symbol.mangledName, *symbol.cppReturnType->sizeBits / 8,
                       *symbol.cppReturnType->alignmentBits / 8)) &&
                  [&]
                  {
                      const auto ordinal =
                          nameLookup_ && function.returnTypeKey.starts_with("type:")
                              ? nameLookup_->typeOrdinalForIdentity(std::string_view(function.returnTypeKey).substr(5))
                              : std::nullopt;
                      const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                      return imported && !imported->isIncomplete && imported->deferredImportError.empty() &&
                             imported->objectLayout && symbol.cppReturnType->recordIdentity &&
                             symbol.cppReturnType->recordIdentity->clangUsr &&
                             !symbol.cppReturnType->recordIdentity->clangUsr->empty() &&
                             imported->clangUsr == symbol.cppReturnType->recordIdentity->clangUsr &&
                             imported->objectLayout->sizeBytes * 8 == *symbol.cppReturnType->sizeBits &&
                             imported->objectLayout->alignmentBytes * 8 == *symbol.cppReturnType->alignmentBits &&
                             (imported->origin != CppImportedTypeOrigin::CppRecord ||
                              nameLookup_->cppTrivialValueEligible(*ordinal));
                  }())) &&
                [&]
            {
                for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                {
                    const auto& logical = symbol.cppAbiPlan->logicalParameters[i];
                    if (logical.passing == interop::abi_plan::Passing::Expand)
                    {
                        if (!isStructValueType(function.parameterTypeKeys[i]) ||
                            (!interop::abi_plan::regCallRecordMatchesExpansion(*symbol.cppReturnType,
                                                                               symbol.cppParameterTypes[i], logical) &&
                             !interop::abi_plan::regCallRecordMatchesDoubleExpansion(
                                 *symbol.cppAbiPlan, *symbol.cppReturnType, symbol.cppParameterTypes[i], logical)))
                        {
                            return false;
                        }
                    }
                    else if (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record)
                    {
                        if (!regCallAdditionalRecordEligible(i))
                        {
                            return false;
                        }
                    }
                    else if (logical.passing == interop::abi_plan::Passing::Indirect ||
                             logical.firstPhysical >= symbol.cppAbiPlan->physicalParameters.size() ||
                             !interop::abi_plan::regCallFloatRecordScalarMatches(
                                 symbol.cppAbiPlan->physicalParameters[logical.firstPhysical].type,
                                 symbol.cppParameterTypes[i]))
                    {
                        return false;
                    }
                }
                return true;
            }();
            // Records passed only directly as integers or indirectly, mixed with scalars, with a scalar,
            // void, compact record or indirect record result. The shared validator reconciles each source parameter
            // with the Clang plan, and each record must still match its imported identity and layout.
            const bool regCallPlainRecords =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType && !function.isVariadic &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                symbol.cppAbiPlan->logicalParameters.size() == symbol.cppParameterTypes.size() &&
                (symbol.cppReturnType->kind == interop::CppTypeKind::Record
                     ? isStructValueType(function.returnTypeKey) &&
                           [&]
                           {
                               const auto ordinal = nameLookup_ && function.returnTypeKey.starts_with("type:")
                                                        ? nameLookup_->typeOrdinalForIdentity(
                                                              std::string_view(function.returnTypeKey).substr(5))
                                                        : std::nullopt;
                               const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                               return imported && !imported->isIncomplete && imported->deferredImportError.empty() &&
                                      imported->objectLayout && symbol.cppReturnType->recordIdentity &&
                                      imported->clangUsr == symbol.cppReturnType->recordIdentity->clangUsr &&
                                      symbol.cppReturnType->sizeBits && symbol.cppReturnType->alignmentBits &&
                                      imported->objectLayout->sizeBytes * 8 == *symbol.cppReturnType->sizeBits &&
                                      imported->objectLayout->alignmentBytes * 8 ==
                                          *symbol.cppReturnType->alignmentBits &&
                                      (imported->origin != CppImportedTypeOrigin::CppRecord ||
                                       nameLookup_->cppTrivialValueEligible(*ordinal));
                           }()
                     : interop::abi_plan::regCallPhysicalReturnMatchesKey(symbol.cppAbiPlan->physicalReturn,
                                                                          abiReturnKey)) &&
                [&]
            {
                interop::CppFunctionType signature;
                signature.returnType = *symbol.cppReturnType;
                signature.parameterTypes = symbol.cppParameterTypes;
                signature.callingConvention = symbol.cppCallingConvention;
                signature.hasPrototype = true;
                signature.variadic = function.isVariadic;
                if (!interop::abi_plan::isRegCallWin64NonExpandedRecordsPlan(*symbol.cppAbiPlan, signature,
                                                                             symbol.mangledName))
                {
                    return false;
                }
                for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                {
                    if (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record
                            ? !regCallAdditionalRecordEligible(i)
                            : isStructValueType(function.parameterTypeKeys[i]))
                    {
                        return false;
                    }
                }
                return true;
            }();
            // T09-003: a reconciled enum result is read as its underlying integer (abiReturnKey).
            const bool regCallRecordsReturningScalar =
                function.cppRegCall && symbol.cppAbiPlan && symbol.cppReturnType &&
                (abiReturnKey == "builtin:int" || abiReturnKey == "builtin:uint" || abiReturnKey == "builtin:bool" ||
                 abiReturnKey == "builtin:sbyte" || abiReturnKey == "builtin:byte" || abiReturnKey == "builtin:short" ||
                 abiReturnKey == "builtin:ushort" || abiReturnKey == "builtin:long" ||
                 abiReturnKey == "builtin:ulong" || abiReturnKey == "builtin:double" ||
                 abiReturnKey == "builtin:float" || abiReturnKey == "builtin:void" || abiReturnKey.ends_with('*')) &&
                (abiReturnKey == "builtin:void"
                     ? symbol.cppReturnType->kind == interop::CppTypeKind::Void &&
                           symbol.cppReturnType->canonicalSpelling == "void" &&
                           (interop::abi_plan::isRegCallWin64FloatRecordsReturningVoid(*symbol.cppAbiPlan,
                                                                                       symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64IndirectRecordsReturningVoid(*symbol.cppAbiPlan,
                                                                                          symbol.mangledName))
                     : interop::abi_plan::regCallFloatRecordScalarMatches(symbol.cppAbiPlan->physicalReturn,
                                                                          *symbol.cppReturnType) &&
                           (!abiReturnKey.ends_with('*') ||
                            interop::abi_plan::regCallFloatRecordScalarPointerReturnSupported(*symbol.cppReturnType)) &&
                           (interop::abi_plan::isRegCallWin64FloatRecordsReturningInt(*symbol.cppAbiPlan,
                                                                                      symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64IndirectRecordsReturningInt(*symbol.cppAbiPlan,
                                                                                         symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningDouble(*symbol.cppAbiPlan,
                                                                                         symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64IndirectRecordsReturningDouble(*symbol.cppAbiPlan,
                                                                                            symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningFloat(*symbol.cppAbiPlan,
                                                                                        symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningInt64(*symbol.cppAbiPlan,
                                                                                        symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningPointer(*symbol.cppAbiPlan,
                                                                                          symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningNarrowInteger(*symbol.cppAbiPlan,
                                                                                                symbol.mangledName) ||
                            interop::abi_plan::isRegCallWin64FloatRecordsReturningBool(*symbol.cppAbiPlan,
                                                                                       symbol.mangledName))) &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                symbol.cppAbiPlan->logicalParameters.size() == symbol.cppParameterTypes.size() && [&]
            {
                for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                {
                    const auto& logical = symbol.cppAbiPlan->logicalParameters[i];
                    if (logical.passing == interop::abi_plan::Passing::Expand)
                    {
                        if (!isStructValueType(function.parameterTypeKeys[i]) ||
                            (!interop::abi_plan::regCallRecordMatchesExpansion(*symbol.cppReturnType,
                                                                               symbol.cppParameterTypes[i], logical) &&
                             !interop::abi_plan::regCallRecordMatchesDoubleExpansion(
                                 *symbol.cppAbiPlan, *symbol.cppReturnType, symbol.cppParameterTypes[i], logical)))
                        {
                            return false;
                        }
                    }
                    else if (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record)
                    {
                        if (!regCallAdditionalRecordEligible(i))
                        {
                            return false;
                        }
                    }
                    else if (logical.passing == interop::abi_plan::Passing::Indirect ||
                             logical.firstPhysical >= symbol.cppAbiPlan->physicalParameters.size() ||
                             !interop::abi_plan::regCallFloatRecordScalarMatches(
                                 symbol.cppAbiPlan->physicalParameters[logical.firstPhysical].type,
                                 symbol.cppParameterTypes[i]))
                    {
                        return false;
                    }
                }
                return true;
            }();
            if (function.cppRegCall &&
                (function.isVariadic || !cEnumIdentitiesValid ||
                 (!regCallRecordRoundTrip && !regCallRecordIntRoundTrip && !regCallRecordSequence &&
                  !regCallRecordInterleaved && !regCallRecordsReturningScalar && !regCallPlainRecords &&
                  ((!regCallScalar(abiReturnKey) && abiReturnKey != "builtin:void" && !abiReturnKey.ends_with('*')) ||
                   !std::ranges::all_of(abiParameterKeys,
                                        [&](const auto& type)
                                        {
                                            return regCallScalar(type) || type.ends_with('*');
                                        })))))
            {
                error = "regcall currently supports only int scalar signatures or other integer types, bool, float, "
                        "double, void and pointers for " +
                        symbol.mangledName;
                return false;
            }
            if (function.cppSysVCall)
            {
                const auto supportedScalar = [](const std::string& type)
                {
                    return type == "builtin:int" || type == "builtin:uint" || type == "builtin:long" ||
                           type == "builtin:ulong" || type == "builtin:float" || type == "builtin:double" ||
                           type.ends_with('*') || type == "builtin:sbyte" || type == "builtin:byte" ||
                           type == "builtin:short" || type == "builtin:ushort" || type == "builtin:bool";
                };
                const bool supportedReturn = abiReturnKey == "builtin:void" || supportedScalar(abiReturnKey);
                const bool supportedParameters = std::ranges::all_of(abiParameterKeys, supportedScalar);
                const bool supportedRecord =
                    symbol.cppAbiPlan && symbol.cppReturnType &&
                    symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                    symbol.cppParameterTypes.size() == 1 &&
                    symbol.cppParameterTypes[0].kind == interop::CppTypeKind::Record &&
                    symbol.cppParameterTypes[0].sizeBits == symbol.cppReturnType->sizeBits &&
                    function.parameterTypeKeys.size() == 1 && function.returnTypeKey == function.parameterTypeKeys[0] &&
                    ((*symbol.cppReturnType->sizeBits == symbol.cppAbiPlan->physicalReturn.widthOrCount &&
                      interop::abi_plan::isSysVSmallRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName)) ||
                     (*symbol.cppReturnType->sizeBits == 64 && symbol.cppReturnType->alignmentBits == 32 &&
                      interop::abi_plan::isSysVSingleVector2FRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName)) ||
                     (interop::abi_plan::isSysVSingleFloatingRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName) &&
                      ((symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Float &&
                        *symbol.cppReturnType->sizeBits == 32 && symbol.cppReturnType->alignmentBits == 32) ||
                       (symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Double &&
                        *symbol.cppReturnType->sizeBits == 64 && symbol.cppReturnType->alignmentBits == 64))) ||
                     (interop::abi_plan::isSysVTwoIntegerRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName) &&
                      *symbol.cppReturnType->sizeBits ==
                          64 + symbol.cppAbiPlan->physicalReturn.elements[1].widthOrCount) ||
                     (interop::abi_plan::isSysVMixedRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName) &&
                      ((symbol.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Float &&
                        symbol.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Double &&
                        *symbol.cppReturnType->sizeBits == 128 && symbol.cppReturnType->alignmentBits == 64) ||
                       (symbol.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Float &&
                        symbol.cppAbiPlan->physicalReturn.elements[0].kind != interop::abi_plan::TypeKind::Double &&
                        *symbol.cppReturnType->sizeBits == 96 && symbol.cppReturnType->alignmentBits == 32) ||
                       (((symbol.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Vector &&
                          symbol.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Double) ||
                         (symbol.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Double &&
                          symbol.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Vector)) &&
                        *symbol.cppReturnType->sizeBits == 128 && symbol.cppReturnType->alignmentBits == 64) ||
                       (symbol.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Vector &&
                        *symbol.cppReturnType->sizeBits ==
                            64 + symbol.cppAbiPlan->physicalReturn.elements[1].widthOrCount &&
                        symbol.cppReturnType->alignmentBits == 32) ||
                       (symbol.cppAbiPlan->physicalReturn.elements[1].kind == interop::abi_plan::TypeKind::Vector &&
                        symbol.cppAbiPlan->physicalReturn.elements[0].kind != interop::abi_plan::TypeKind::Double &&
                        *symbol.cppReturnType->sizeBits == 128 &&
                        (symbol.cppReturnType->alignmentBits == 32 ||
                         (symbol.cppAbiPlan->physicalReturn.elements[0].kind == interop::abi_plan::TypeKind::Vector &&
                          symbol.cppReturnType->alignmentBits == 128))) ||
                       (symbol.cppAbiPlan->physicalReturn.elements[1].kind != interop::abi_plan::TypeKind::Float &&
                        symbol.cppAbiPlan->physicalReturn.elements[0].kind != interop::abi_plan::TypeKind::Vector &&
                        symbol.cppAbiPlan->physicalReturn.elements[1].kind != interop::abi_plan::TypeKind::Vector &&
                        *symbol.cppReturnType->sizeBits == 128 && symbol.cppReturnType->alignmentBits == 64))) ||
                     (*symbol.cppReturnType->sizeBits > 0 && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                      interop::abi_plan::isSysVIndirectRecordRoundTrip(*symbol.cppAbiPlan, symbol.mangledName) &&
                      symbol.cppReturnType->alignmentBits == symbol.cppAbiPlan->logicalReturn.alignment * 8));
                const bool supportedIndirectWithArguments =
                    symbol.cppAbiPlan && symbol.cppReturnType &&
                    ((symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                      *symbol.cppReturnType->sizeBits > 0 && *symbol.cppReturnType->sizeBits % 8 == 0 &&
                      symbol.cppReturnType->alignmentBits == symbol.cppAbiPlan->logicalReturn.alignment * 8 &&
                      interop::abi_plan::isSysVIndirectRecordWithArguments(*symbol.cppAbiPlan, symbol.mangledName)) ||
                     (interop::abi_plan::isSysVScalarReturnWithRecordArguments(*symbol.cppAbiPlan,
                                                                               symbol.mangledName) &&
                      ((symbol.cppReturnType->kind == interop::CppTypeKind::Void &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Void) ||
                       (symbol.cppReturnType->kind == interop::CppTypeKind::Boolean &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer &&
                        symbol.cppAbiPlan->physicalReturn.widthOrCount == 1 && symbol.cppAbiPlan->returnZeroExtend) ||
                       (symbol.cppReturnType->kind == interop::CppTypeKind::Enumeration &&
                        symbol.cppReturnType->enumUnderlying &&
                        (symbol.cppReturnType->enumUnderlying->kind == interop::CppTypeKind::SignedInteger ||
                         symbol.cppReturnType->enumUnderlying->kind == interop::CppTypeKind::UnsignedInteger) &&
                        symbol.cppReturnType->sizeBits == 32 && symbol.cppReturnType->enumUnderlying->sizeBits == 32 &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer &&
                        symbol.cppAbiPlan->physicalReturn.widthOrCount == 32) ||
                       // T09-003: a reconciled C enum of any fixed-width base, extended like that integer.
                       (abiReturnKey != function.returnTypeKey && symbol.cppReturnType->enumUnderlying &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer &&
                        symbol.cppReturnType->sizeBits == symbol.cppAbiPlan->physicalReturn.widthOrCount &&
                        ((symbol.cppReturnType->sizeBits == 32 || symbol.cppReturnType->sizeBits == 64)
                             ? !symbol.cppAbiPlan->returnSignExtend && !symbol.cppAbiPlan->returnZeroExtend
                             : symbol.cppAbiPlan->returnSignExtend == (symbol.cppReturnType->enumUnderlying->kind ==
                                                                       interop::CppTypeKind::SignedInteger) &&
                                   symbol.cppAbiPlan->returnZeroExtend == (symbol.cppReturnType->enumUnderlying->kind ==
                                                                           interop::CppTypeKind::UnsignedInteger))) ||
                       (symbol.cppReturnType->kind == interop::CppTypeKind::Pointer && symbol.cppReturnType->element &&
                        symbol.cppReturnType->element->kind != interop::CppTypeKind::Function &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Pointer) ||
                       ((symbol.cppReturnType->kind == interop::CppTypeKind::SignedInteger ||
                         symbol.cppReturnType->kind == interop::CppTypeKind::UnsignedInteger) &&
                        symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Integer &&
                        symbol.cppReturnType->sizeBits == symbol.cppAbiPlan->physicalReturn.widthOrCount &&
                        ((symbol.cppReturnType->sizeBits == 32 || symbol.cppReturnType->sizeBits == 64) ||
                         (symbol.cppAbiPlan->returnSignExtend ==
                              (symbol.cppReturnType->kind == interop::CppTypeKind::SignedInteger) &&
                          symbol.cppAbiPlan->returnZeroExtend ==
                              (symbol.cppReturnType->kind == interop::CppTypeKind::UnsignedInteger)))) ||
                       (symbol.cppReturnType->kind == interop::CppTypeKind::Floating &&
                        ((symbol.cppReturnType->sizeBits == 32 &&
                          symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Float) ||
                         (symbol.cppReturnType->sizeBits == 64 &&
                          symbol.cppAbiPlan->physicalReturn.kind == interop::abi_plan::TypeKind::Double))))) ||
                     (symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                      symbol.cppReturnType->alignmentBits &&
                      interop::abi_plan::isSysVDirectPairReturnWithArguments(*symbol.cppAbiPlan, symbol.mangledName) &&
                      interop::abi_plan::isSysVDirectPairLayout(symbol.cppAbiPlan->physicalReturn,
                                                                *symbol.cppReturnType->sizeBits,
                                                                *symbol.cppReturnType->alignmentBits)) ||
                     (symbol.cppReturnType->kind == interop::CppTypeKind::Record && symbol.cppReturnType->sizeBits &&
                      symbol.cppReturnType->alignmentBits &&
                      interop::abi_plan::isSysVDirectSingleReturnWithArguments(*symbol.cppAbiPlan,
                                                                               symbol.mangledName) &&
                      interop::abi_plan::isSysVDirectSingleRecordLayout(symbol.cppAbiPlan->physicalReturn,
                                                                        *symbol.cppReturnType->sizeBits,
                                                                        *symbol.cppReturnType->alignmentBits))) &&
                    function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                    symbol.cppParameterTypes.size() == symbol.cppAbiPlan->logicalParameters.size() && [&]
                {
                    for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                    {
                        // T09-003: a reconciled C enum is checked as its underlying integer.
                        const bool cEnum = abiParameterKeys[i] != function.parameterTypeKeys[i];
                        const auto& type =
                            cEnum ? *symbol.cppParameterTypes[i].enumUnderlying : symbol.cppParameterTypes[i];
                        const auto& key = abiParameterKeys[i];
                        const auto& logical = symbol.cppAbiPlan->logicalParameters[i];
                        const auto& physical = symbol.cppAbiPlan->physicalParameters[logical.firstPhysical].type;
                        if (logical.passing == interop::abi_plan::Passing::Indirect)
                        {
                            if (type.kind != interop::CppTypeKind::Record || !type.sizeBits || *type.sizeBits == 0 ||
                                *type.sizeBits % 8 != 0 || !type.alignmentBits || *type.alignmentBits == 0 ||
                                *type.alignmentBits % 8 != 0 ||
                                logical.alignment != (*type.alignmentBits < 64 ? 8 : *type.alignmentBits / 8))
                            {
                                return false;
                            }
                            continue;
                        }
                        const bool directRecord =
                            type.kind == interop::CppTypeKind::Record &&
                            ((logical.physicalCount == 1 && type.sizeBits && type.alignmentBits &&
                              interop::abi_plan::isSysVDirectSingleRecordLayout(physical, *type.sizeBits,
                                                                                *type.alignmentBits)) ||
                             (logical.physicalCount == 2 && logical.coercion && type.sizeBits && type.alignmentBits &&
                              interop::abi_plan::isSysVDirectPairLayout(*logical.coercion, *type.sizeBits,
                                                                        *type.alignmentBits)));
                        if (!directRecord &&
                            !((((key == "builtin:int" || key == "builtin:long" || key == "builtin:sbyte" ||
                                 key == "builtin:short") &&
                                type.kind == interop::CppTypeKind::SignedInteger) ||
                               ((key == "builtin:uint" || key == "builtin:ulong" || key == "builtin:byte" ||
                                 key == "builtin:ushort") &&
                                type.kind == interop::CppTypeKind::UnsignedInteger)) &&
                              physical.kind == interop::abi_plan::TypeKind::Integer &&
                              type.sizeBits == physical.widthOrCount &&
                              ((type.sizeBits == 32 || type.sizeBits == 64) ||
                               (logical.passing == interop::abi_plan::Passing::Extend &&
                                logical.signExtend == (type.kind == interop::CppTypeKind::SignedInteger) &&
                                logical.zeroExtend == (type.kind == interop::CppTypeKind::UnsignedInteger)))) &&
                            !(key == "builtin:float" && type.kind == interop::CppTypeKind::Floating &&
                              physical.kind == interop::abi_plan::TypeKind::Float) &&
                            !(key == "builtin:double" && type.kind == interop::CppTypeKind::Floating &&
                              physical.kind == interop::abi_plan::TypeKind::Double) &&
                            !(type.kind == interop::CppTypeKind::Enumeration && type.enumUnderlying &&
                              type.sizeBits == 32 && type.enumUnderlying->sizeBits == 32 &&
                              (type.enumUnderlying->kind == interop::CppTypeKind::SignedInteger ||
                               type.enumUnderlying->kind == interop::CppTypeKind::UnsignedInteger) &&
                              physical.kind == interop::abi_plan::TypeKind::Integer && physical.widthOrCount == 32) &&
                            !(key == "builtin:bool" && type.kind == interop::CppTypeKind::Boolean &&
                              physical.kind == interop::abi_plan::TypeKind::Integer && physical.widthOrCount == 1 &&
                              logical.passing == interop::abi_plan::Passing::Extend && logical.zeroExtend) &&
                            !(type.kind == interop::CppTypeKind::Pointer && type.element &&
                              type.element->kind != interop::CppTypeKind::Function &&
                              physical.kind == interop::abi_plan::TypeKind::Pointer))
                        {
                            return false;
                        }
                    }
                    return true;
                }();
                const bool supportedPairWithScalars =
                    symbol.cppAbiPlan && symbol.cppReturnType &&
                    symbol.cppReturnType->kind == interop::CppTypeKind::Record &&
                    symbol.cppParameterTypes.size() >= 2 &&
                    function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                    interop::abi_plan::isSysVTwoIntegerRecordWithScalars(*symbol.cppAbiPlan, symbol.mangledName) &&
                    symbol.cppReturnType->sizeBits == 64 + symbol.cppAbiPlan->physicalReturn.elements[1].widthOrCount &&
                    [&]
                {
                    bool hasRecord = false;
                    for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                    {
                        const auto physicalIndex = symbol.cppAbiPlan->logicalParameters[i].firstPhysical;
                        const auto kind = symbol.cppAbiPlan->physicalParameters[physicalIndex].type.kind;
                        const auto& key = function.parameterTypeKeys[i];
                        const bool scalarInteger =
                            (((key == "builtin:int" || key == "builtin:long") &&
                              symbol.cppParameterTypes[i].kind == interop::CppTypeKind::SignedInteger) ||
                             ((key == "builtin:uint" || key == "builtin:ulong") &&
                              symbol.cppParameterTypes[i].kind == interop::CppTypeKind::UnsignedInteger)) &&
                            kind == interop::abi_plan::TypeKind::Integer &&
                            symbol.cppParameterTypes[i].sizeBits ==
                                symbol.cppAbiPlan->physicalParameters[physicalIndex].type.widthOrCount;
                        const bool directRecord =
                            symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record &&
                            ((symbol.cppAbiPlan->logicalParameters[i].physicalCount == 2 &&
                              symbol.cppParameterTypes[i].sizeBits ==
                                  64 + symbol.cppAbiPlan->physicalParameters[physicalIndex + 1].type.widthOrCount) ||
                             (symbol.cppAbiPlan->logicalParameters[i].physicalCount == 1 &&
                              symbol.cppParameterTypes[i].sizeBits ==
                                  symbol.cppAbiPlan->physicalParameters[physicalIndex].type.widthOrCount));
                        hasRecord |= directRecord;
                        if (!(scalarInteger || directRecord ||
                              (key == "builtin:float" &&
                               symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Floating &&
                               kind == interop::abi_plan::TypeKind::Float) ||
                              (key == "builtin:double" &&
                               symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Floating &&
                               kind == interop::abi_plan::TypeKind::Double) ||
                              (key == "builtin:int*" &&
                               symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Pointer &&
                               kind == interop::abi_plan::TypeKind::Pointer)))
                        {
                            return false;
                        }
                    }
                    return hasRecord;
                }();
                const bool supportedSmallRecords =
                    symbol.cppAbiPlan && symbol.cppReturnType &&
                    symbol.cppReturnType->kind == interop::CppTypeKind::Record &&
                    symbol.cppReturnType->sizeBits == symbol.cppAbiPlan->physicalReturn.widthOrCount &&
                    symbol.cppParameterTypes.size() >= 2 &&
                    function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                    interop::abi_plan::isSysVSmallRecordsRoundTrip(*symbol.cppAbiPlan, symbol.mangledName) && [&]
                {
                    bool hasRecord = false;
                    for (std::size_t i = 0; i < symbol.cppParameterTypes.size(); ++i)
                    {
                        if (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record)
                        {
                            hasRecord = true;
                        }
                        if (!((symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Record &&
                               symbol.cppParameterTypes[i].sizeBits ==
                                   symbol.cppAbiPlan->physicalParameters[i].type.widthOrCount) ||
                              ((((function.parameterTypeKeys[i] == "builtin:int" ||
                                  function.parameterTypeKeys[i] == "builtin:long") &&
                                 symbol.cppParameterTypes[i].kind == interop::CppTypeKind::SignedInteger) ||
                                ((function.parameterTypeKeys[i] == "builtin:uint" ||
                                  function.parameterTypeKeys[i] == "builtin:ulong") &&
                                 symbol.cppParameterTypes[i].kind == interop::CppTypeKind::UnsignedInteger)) &&
                               symbol.cppAbiPlan->physicalParameters[i].type.kind ==
                                   interop::abi_plan::TypeKind::Integer &&
                               symbol.cppParameterTypes[i].sizeBits ==
                                   symbol.cppAbiPlan->physicalParameters[i].type.widthOrCount) ||
                              (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Pointer &&
                               function.parameterTypeKeys[i] == "builtin:int*" &&
                               symbol.cppAbiPlan->physicalParameters[i].type.kind ==
                                   interop::abi_plan::TypeKind::Pointer) ||
                              (symbol.cppParameterTypes[i].kind == interop::CppTypeKind::Floating &&
                               ((function.parameterTypeKeys[i] == "builtin:float" &&
                                 symbol.cppAbiPlan->physicalParameters[i].type.kind ==
                                     interop::abi_plan::TypeKind::Float) ||
                                (function.parameterTypeKeys[i] == "builtin:double" &&
                                 symbol.cppAbiPlan->physicalParameters[i].type.kind ==
                                     interop::abi_plan::TypeKind::Double)))))
                        {
                            return false;
                        }
                    }
                    return hasRecord;
                }();
                if ((!supportedReturn || !supportedParameters) && !supportedRecord && !supportedSmallRecords &&
                    !supportedPairWithScalars && !supportedIndirectWithArguments && !supportedSysVRecordPlan)
                {
                    error = "sysv_abi currently supports only selected scalar, pointer and record signatures for " +
                            symbol.mangledName;
                    return false;
                }
                function.cppSysVDirectRecordReturn =
                    supportedIndirectWithArguments && symbol.cppAbiPlan && symbol.cppReturnType &&
                    symbol.cppReturnType->kind == interop::CppTypeKind::Record && !supportedRecord &&
                    !supportedSmallRecords && !supportedPairWithScalars &&
                    (interop::abi_plan::isSysVDirectPairReturnWithArguments(*symbol.cppAbiPlan, symbol.mangledName) ||
                     interop::abi_plan::isSysVDirectSingleReturnWithArguments(*symbol.cppAbiPlan, symbol.mangledName));
                function.cppSysVRecordArguments =
                    supportedIndirectWithArguments && symbol.cppAbiPlan &&
                    ((symbol.cppReturnType && symbol.cppReturnType->kind != interop::CppTypeKind::Record &&
                      interop::abi_plan::isSysVScalarReturnWithRecordArguments(*symbol.cppAbiPlan,
                                                                               symbol.mangledName) &&
                      std::ranges::any_of(symbol.cppParameterTypes,
                                          [](const auto& type)
                                          {
                                              return type.kind == interop::CppTypeKind::Record;
                                          })) ||
                     function.cppSysVDirectRecordReturn);
            }
            // EN: T09-003. swiftcall, swiftasynccall and intel_ocl_bicc are lowered only for scalar and pointer
            //     signatures whose Clang plan passes the shared validator; the emitter takes the LLVM
            //     convention from that plan.
            // ES: T09-003. swiftcall, swiftasynccall e intel_ocl_bicc solo se proyectan para firmas escalares y
            //     de punteros cuyo plan de Clang pasa el validador compartido.
            // EN: T19-028. An intel_ocl_bicc signature with records by value is lowered too, by the Win64 record
            //     path, when its plan has the Win64 form.
            // ES: T19-028. Tambien se baja una firma intel_ocl_bicc con records por valor, por la ruta Win64 de
            //     records, cuando su plan tiene la forma Win64.
            const auto plannedSignature = [&]
            {
                interop::CppFunctionType signature;
                signature.returnType = *symbol.cppReturnType;
                signature.parameterTypes = symbol.cppParameterTypes;
                signature.callingConvention = symbol.cppCallingConvention;
                signature.hasPrototype = true;
                signature.variadic = function.isVariadic;
                return signature;
            };
            const bool plannedScalarConvention =
                interop::abi_plan::cppPlannedScalarConventionId(symbol.cppCallingConvention) != 0 &&
                symbol.cppAbiPlan && symbol.cppReturnType && !function.isVariadic && cEnumIdentitiesValid &&
                function.parameterTypeKeys.size() == symbol.cppParameterTypes.size() &&
                ((!isStructValueType(function.returnTypeKey) &&
                  std::none_of(function.parameterTypeKeys.begin(), function.parameterTypeKeys.end(),
                               [&](const std::string& key)
                               {
                                   return isStructValueType(key);
                               }) &&
                  interop::abi_plan::isCppPlannedScalarConventionPlan(*symbol.cppAbiPlan, plannedSignature(),
                                                                      symbol.mangledName)) ||
                 interop::abi_plan::isIntelOclWin64RecordPlan(*symbol.cppAbiPlan, plannedSignature(),
                                                              symbol.mangledName) ||
                 interop::abi_plan::isSwiftRecordPlan(*symbol.cppAbiPlan, plannedSignature(), symbol.mangledName));
            if (symbol.cppCallingConvention != "cdecl" && !function.cppVectorCall && !function.cppSysVCall &&
                !function.cppRegCall && !function.cppPreserveMost && !function.cppPreserveAll &&
                !function.cppPreserveNone && !plannedScalarConvention)
            {
                error = "C/C++ calling convention '" + symbol.cppCallingConvention +
                        "' is not yet supported in HIR for " + symbol.mangledName;
                return false;
            }
            // The existing external-declaration representation carries a raw linker symbol.
            // It does not assert that all C++ types or calling conventions share the C ABI.
            function.isImportedC = true;
            function.cppDllImport = symbol.cppDllImport;
            if (symbol.cppByValueDirect) // X2-05
            {
                for (std::size_t index = 0; index < symbol.parameters.size(); ++index)
                {
                    if (symbol.parameters[index].cppByValueRecord)
                    {
                        function.cppCalleeDestroyedParameters.push_back(index);
                    }
                }
            }
            function.cAbiName = symbol.mangledName;
            function.mangledName = symbol.mangledName;
            // EN: T08-D05b. A function of a TLS-aliased DLL whose dependencies must be isolated is bound at run time
            //     too, even when only that DLL exports it: the import table would load the alias before any
            //     activation context exists. Without that need, an exclusive function keeps its direct import.
            // ES: T08-D05b. Una funcion de una DLL con alias TLS cuyas dependencias deben aislarse tambien se enlaza
            //     en ejecucion, aunque solo esa DLL la exporte: la tabla de importacion cargaria el alias antes de
            //     que exista un contexto de activacion. Sin esa necesidad, una funcion exclusiva conserva su
            //     importacion directa.
            const bool isolatedDll = cppDllRequiresIsolation(symbol.cppDllRuntimeIdentity);
            const auto states = namespaceFunctionModel_->states();
            const bool requiresTlsAliases =
                (distinctDlls || isolatedDll) &&
                std::any_of(states.begin(), states.end(),
                            [&](const auto& state)
                            {
                                if (!state.cppThreadLocal || !state.cppDllImport ||
                                    state.cppTlsRuntimeIdentity != symbol.cppDllRuntimeIdentity)
                                {
                                    return false;
                                }
                                return std::any_of(states.begin(), states.end(),
                                                   [&](const auto& other)
                                                   {
                                                       return other.cppThreadLocal && other.cppDllImport &&
                                                              other.storageName == state.storageName &&
                                                              !other.cppTlsRuntimeIdentity.empty() &&
                                                              other.cppTlsRuntimeIdentity !=
                                                                  state.cppTlsRuntimeIdentity &&
                                                              interop::cppTlsSameDllName(other.cppTlsRuntimeIdentity,
                                                                                         state.cppTlsRuntimeIdentity);
                                                   });
                            });
            if (requiresTlsAliases)
            {
                if (function.cppSysVCall || function.cppRegCall || function.cppPreserveMost ||
                    function.cppPreserveAll || function.cppPreserveNone || plannedScalarConvention)
                {
                    error = symbol.cppCallingConvention + " with isolated TLS DLL binding is not yet supported for " +
                            symbol.mangledName;
                    return false;
                }
                function.importDllName = interop::cppTlsDllAlias(symbol.cppDllRuntimeIdentity);
                if (function.importDllName.empty())
                {
                    error = "C/C++ function has an invalid DLL identity";
                    return false;
                }
                function.importRequiresRuntimeBinding = true;
                function.cppDllImport = false;
                function.mangledName = "__nsc_cpp_tls_import_" + function.importDllName.substr(10, 64) + "__" +
                                       compilation::symbolFragmentForIdentityKey(symbol.mangledName);
            }
            functionByNamespaceFunction_[functionOrdinal] = functions_.size();
            functions_.push_back(std::move(function));
            return true;
        }
        if (symbol.isPrecompiled && !symbol.isExternC)
        {
            function.isImportedNative = true;
            functionByNamespaceFunction_[functionOrdinal] = functions_.size();
            functions_.push_back(std::move(function));
            return true;
        }
        if (!symbol.isExternC)
        {
            // A prototype that is never selected emits no code. A selected call or
            // delegate conversion was already rejected by method-body binding.
            return true;
        }
        function.isImportedC = true;
        function.cAbiName = symbol.name;
        function.mangledName = symbol.name;
        functionByNamespaceFunction_[functionOrdinal] = functions_.size();
        functions_.push_back(std::move(function));
        return true;
    }
    if (!methodBodyModel_->namespaceFunctionBodyAnalyzed(functionOrdinal))
    {
        error = "namespace function '" + symbol.signatureKey + "' reached HIR without analyzed body bindings";
        return false;
    }
    if (symbol.definitionSyntax->first() == nullptr)
    {
        error = "namespace function '" + symbol.signatureKey + "' has no body syntax";
        return false;
    }

    const std::size_t callableOrdinal = memberModel_->members().size() + functionOrdinal;
    const ProjectOopHirModel* indexSource = lookupSource_ == nullptr ? this : lookupSource_;
    if (indexSource->indexes_ != nullptr && indexSource->indexes_->hasHirOwnerIndexes())
    {
        const std::span<const std::size_t> localOrdinals =
            indexSource->indexes_->hirLocalOrdinalsForMember(callableOrdinal);
        function.localOrdinals.assign(localOrdinals.begin(), localOrdinals.end());
    }
    else
    {
        for (std::size_t localOrdinal = 0; localOrdinal < methodBodyModel_->locals().size(); ++localOrdinal)
        {
            const MethodLocalSymbol& local = methodBodyModel_->locals()[localOrdinal];
            if (local.methodMemberOrdinal == callableOrdinal && !local.lambdaOrdinal.has_value())
            {
                function.localOrdinals.push_back(localOrdinal);
            }
        }
    }
    std::vector<std::unique_ptr<ProjectOopHirNode>> cleanupNodes;
    if (!appendNamespaceFunctionParameterCleanups(function, callableOrdinal, symbol, cleanupNodes, error))
    {
        return false;
    }
    loweringAsyncBody_ = function.effects.contains(sema::Effect::Async);
    function.body = lowerBlock(symbol.definitionSyntax->first(), callableOrdinal, error);
    activeHirCleanupRegions_.clear();
    if (function.body == nullptr)
    {
        return false;
    }
    ownDroppableTemporaries(function.body.get());
    if (!cleanupNodes.empty())
    {
        function.body->children.insert(function.body->children.begin(), std::make_move_iterator(cleanupNodes.begin()),
                                       std::make_move_iterator(cleanupNodes.end()));
    }
    std::vector<ProjectOopHirNode*> localDeclarations;
    collectLocalDeclarations(function.body.get(), localDeclarations);
    if (!promoteScopeClassLocals(localDeclarations,
                                 function.effects.contains(sema::Effect::Async) ||
                                     function.effects.contains(sema::Effect::Generator),
                                 error))
    {
        return false;
    }
    std::unique_ptr<ProjectOopHirFunction> poll;
    std::unique_ptr<ProjectOopHirFunction> moveNext;
    std::unique_ptr<ProjectOopHirFunction> drop;
    if (function.effects.contains(sema::Effect::Generator) && function.effects.contains(sema::Effect::Async))
    {
        auto split = splitAsyncGeneratorFunction(function, error);
        if (split.size() != 3U)
        {
            return false;
        }
        moveNext = std::move(split[0]);
        poll = std::move(split[1]);
        drop = std::move(split[2]);
    }
    else if (function.effects.contains(sema::Effect::Async))
    {
        poll = splitAsyncFunction(function, error);
        if (poll == nullptr)
        {
            return false;
        }
        drop = createAsyncFunctionDrop(function, function.returnTypeKey, function.body->syntax);
    }
    const std::size_t wrapperIndex = functions_.size();
    functionByNamespaceFunction_[functionOrdinal] = wrapperIndex;
    functions_.push_back(std::move(function));
    if (poll)
    {
        functions_.push_back(std::move(*poll));
    }
    if (moveNext)
    {
        functions_.push_back(std::move(*moveNext));
    }
    if (drop)
    {
        functions_.push_back(std::move(*drop));
    }
    recordCoroutineBody(wrapperIndex);
    return true;
}

static std::vector<bool> namespaceDllCollisions(std::span<const NamespaceFunctionSymbol> functions)
{
    // Match cppTlsSameDllName on the prefix before the last colon. A group
    // collides only when it contains two distinct, case-sensitive identities.
    using Key = std::pair<std::string_view, std::string>;
    std::map<Key, std::size_t> first;
    std::vector<bool> collisions(functions.size());
    std::vector<std::pair<std::size_t, std::size_t>> duplicates;
    for (std::size_t i = 0; i < functions.size(); ++i)
    {
        const auto& identity = functions[i].cppDllRuntimeIdentity;
        if (identity.empty())
        {
            continue;
        }
        const auto end = identity.rfind(':');
        if (end == std::string::npos)
        {
            continue;
        }
        std::string name(identity, 0, end);
        for (char& c : name)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const auto [it, inserted] = first.try_emplace(Key{functions[i].mangledName, std::move(name)}, i);
        if (inserted)
        {
            continue;
        }
        const auto ordinal = it->second;
        duplicates.emplace_back(i, ordinal);
        if (functions[ordinal].cppDllRuntimeIdentity != identity)
        {
            collisions[ordinal] = true;
        }
    }
    for (const auto& [index, ordinal] : duplicates)
    {
        collisions[index] = collisions[ordinal];
    }
    return collisions;
}

bool ProjectOopHirModel::buildNamespaceFunctions(std::string& error)
{
    if (namespaceFunctionModel_ == nullptr)
    {
        return true;
    }
    const auto collisions = namespaceDllCollisions(namespaceFunctionModel_->functions());
    for (std::size_t functionOrdinal = 0; functionOrdinal < collisions.size(); ++functionOrdinal)
    {
        if (!buildNamespaceFunction(functionOrdinal, collisions[functionOrdinal], error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopHirModel::lowerExpressionLambdaBody(ProjectOopHirFunction& function, const MethodLambdaBinding& lambda,
                                                   std::string& error)
{
    auto block = makeNode(ProjectOopHirNodeKind::Block, lambda.syntax, "builtin:void");
    auto value = lowerExpression(lambda.syntax->first(), lambda.ownerMemberOrdinal, false, error);
    if (value != nullptr)
    {
        if (lambda.returnTypeKey == "builtin:void")
        {
            auto statement =
                makeNode(ProjectOopHirNodeKind::ExpressionStatement, lambda.syntax->first(), "builtin:void");
            statement->children.push_back(std::move(value));
            block->children.push_back(std::move(statement));
        }
        else
        {
            const ProjectImplicitConversion conversion =
                classifyExpressionConversion(lambda.syntax->first(), value->typeKey, lambda.returnTypeKey);
            if (!conversion.exists())
            {
                error = "Stage 43 lambda body lost its validated return conversion";
            }
            else
            {
                if (conversion.kind != ProjectConversionKind::Identity)
                {
                    value = wrapImplicitConversion(std::move(value), conversion, lambda.syntax->first());
                }
                auto statement = makeNode(ProjectOopHirNodeKind::Return, lambda.syntax->first(), "builtin:void");
                statement->children.push_back(std::move(value));
                block->children.push_back(std::move(statement));
            }
        }
    }
    function.body = std::move(block);
    return error.empty();
}

bool ProjectOopHirModel::buildLambdaFunction(const MethodLambdaBinding& lambda, std::string& error)
{
    const std::size_t memberCount = memberModel_->members().size();
    const bool globalOwner = lambda.ownerMemberOrdinal >= memberCount && namespaceFunctionModel_ != nullptr &&
                             lambda.ownerMemberOrdinal - memberCount < namespaceFunctionModel_->functions().size();
    if (lambda.ownerMemberOrdinal >= memberCount && !globalOwner)
    {
        error = "Stage 43 lambda owner member ordinal is invalid";
        return false;
    }
    ProjectOopHirFunction function;
    function.memberOrdinal = lambda.ownerMemberOrdinal;
    function.declaringTypeOrdinal = globalOwner
                                        ? nameLookup_->namedTypes().size()
                                        : memberModel_->members()[lambda.ownerMemberOrdinal].declaringTypeOrdinal;
    function.isLambda = true;
    function.lambdaOrdinal = lambda.lambdaOrdinal;
    function.hasClosureEnvironment = !lambda.captures.empty();
    function.callableTrait = lambda.callableTrait;
    function.closureLayoutSize = lambda.closureLayout.size;
    function.closureLayoutAlignment = lambda.closureLayout.alignment;
    function.isStatic = !function.hasClosureEnvironment;
    function.mangledName = lambda.generatedName;
    function.returnTypeKey = lambda.returnTypeKey;
    function.errorTypeKey = lambda.errorTypeKey;
    if (!lambda.errorTypeKey.empty())
    {
        function.effects = function.effects.with(sema::Effect::Throws);
    }
    function.parameterNames = lambda.parameterNames;
    function.parameterTypeKeys = lambda.parameterTypeKeys;
    function.parameterPassKinds.assign(lambda.parameterTypeKeys.size(), ParameterPassKind::Value);
    for (const MethodLambdaCapture& capture : lambda.captures)
    {
        function.captureTypeKeys.push_back(capture.typeKey);
        function.captureNames.push_back(capture.name);
        function.captureSourceKinds.push_back(capture.sourceKind);
        function.captureModes.push_back(capture.mode);
        function.captureOwnsValues.push_back(capture.ownsCapturedValue);
    }
    const ProjectOopHirModel* indexSource = lookupSource_ == nullptr ? this : lookupSource_;
    if (indexSource->indexes_ != nullptr && indexSource->indexes_->hasHirLambdaIndexes())
    {
        const std::span<const std::size_t> localOrdinals =
            indexSource->indexes_->hirLocalOrdinalsForLambda(lambda.lambdaOrdinal);
        function.localOrdinals.assign(localOrdinals.begin(), localOrdinals.end());
    }
    else
    {
        for (std::size_t localOrdinal = 0; localOrdinal < methodBodyModel_->locals().size(); ++localOrdinal)
        {
            const MethodLocalSymbol& local = methodBodyModel_->locals()[localOrdinal];
            if (local.lambdaOrdinal == lambda.lambdaOrdinal && !local.lambdaParameterOrdinal.has_value())
            {
                function.localOrdinals.push_back(localOrdinal);
            }
        }
    }
    currentLambda_ = &lambda;
    if (lambda.blockBody)
    {
        function.body = lowerBlock(lambda.syntax->first(), lambda.ownerMemberOrdinal, error);
    }
    else
    {
        lowerExpressionLambdaBody(function, lambda, error);
    }
    currentLambda_ = nullptr;
    if (function.body == nullptr || !error.empty())
    {
        return false;
    }
    ownDroppableTemporaries(function.body.get());
    std::vector<ProjectOopHirNode*> localDeclarations;
    collectLocalDeclarations(function.body.get(), localDeclarations);
    if (!promoteScopeClassLocals(localDeclarations, false, error))
    {
        return false;
    }
    if (lambda.lambdaOrdinal >= functionByLambda_.size())
    {
        functionByLambda_.resize(lambda.lambdaOrdinal + 1U);
    }
    if (!functionByLambda_[lambda.lambdaOrdinal].has_value())
    {
        functionByLambda_[lambda.lambdaOrdinal] = functions_.size();
    }
    functions_.push_back(std::move(function));
    return true;
}

bool ProjectOopHirModel::buildLambdaFunctions(std::string& error)
{
    // Stage 43 lowers every target-typed lambda as a synthetic native callable.  Capturing
    // lambdas use the Stage 42 receiver slot as a closure-environment pointer; non-capturing
    // lambdas remain ordinary static callables with a null delegate receiver.
    for (const MethodLambdaBinding& lambda : methodBodyModel_->lambdaBindings())
    {
        if (!buildLambdaFunction(lambda, error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopHirModel::markLambdaClosureCells(std::string& error)
{
    // E11 closure cells belong to the callable that creates the lambda.  Mark the creator's
    // locals/parameters here, after regular and synthetic functions both exist, so LLVM can
    // heap-home those variables once and every delegate can retain the same cell.
    for (const MethodLambdaBinding& lambda : methodBodyModel_->lambdaBindings())
    {
        if (lambda.captures.empty())
        {
            continue;
        }
        ProjectOopHirFunction* creator = nullptr;
        if (lambda.parentLambdaOrdinal.has_value())
        {
            const std::size_t parentOrdinal = *lambda.parentLambdaOrdinal;
            if (parentOrdinal < functionByLambda_.size() && functionByLambda_[parentOrdinal].has_value())
            {
                creator = &functions_[*functionByLambda_[parentOrdinal]];
            }
        }
        else if (lambda.ownerMemberOrdinal < functionByMember_.size() &&
                 functionByMember_[lambda.ownerMemberOrdinal].has_value())
        {
            creator = &functions_[*functionByMember_[lambda.ownerMemberOrdinal]];
        }
        else if (lambda.ownerMemberOrdinal >= memberModel_->members().size())
        {
            const std::size_t functionOrdinal = lambda.ownerMemberOrdinal - memberModel_->members().size();
            if (functionOrdinal < functionByNamespaceFunction_.size() &&
                functionByNamespaceFunction_[functionOrdinal].has_value() &&
                *functionByNamespaceFunction_[functionOrdinal] < functions_.size())
            {
                creator = &functions_[*functionByNamespaceFunction_[functionOrdinal]];
            }
        }
        if (creator == nullptr)
        {
            error = "E11 lambda creator function is unavailable";
            return false;
        }
        // EN: A coroutine's locals live in the function that now holds its body.
        // ES: Los locales de una corrutina viven en la funcion que ahora tiene su cuerpo.
        ProjectOopHirFunction* localOwner = creator;
        const auto body = coroutineBodyFunction_.find(static_cast<std::size_t>(creator - functions_.data()));
        if (body != coroutineBodyFunction_.end() && body->second < functions_.size())
        {
            localOwner = &functions_[body->second];
        }
        for (const MethodLambdaCapture& capture : lambda.captures)
        {
            switch (capture.sourceKind)
            {
            case MethodLambdaCaptureSourceKind::OriginalLocal:
            case MethodLambdaCaptureSourceKind::ParentLocal:
                if (capture.sourceOrdinal.has_value())
                {
                    appendUniqueOrdinal(localOwner->capturedLocalOrdinals, *capture.sourceOrdinal);
                }
                break;
            case MethodLambdaCaptureSourceKind::OriginalParameter:
            case MethodLambdaCaptureSourceKind::ParentParameter:
                if (capture.sourceOrdinal.has_value())
                {
                    appendUniqueOrdinal(creator->capturedParameterOrdinals, *capture.sourceOrdinal);
                }
                break;
            case MethodLambdaCaptureSourceKind::OriginalThis:
                creator->capturesThisCell = true;
                break;
            case MethodLambdaCaptureSourceKind::ParentCapture:
                break;
            }
        }
    }
    return true;
}

bool ProjectOopHirModel::buildFieldInitializer(std::size_t memberOrdinal, std::string& error)
{
    const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
    if (field.kind != ClassMemberKind::Field)
    {
        return true;
    }
    // Stage 51.x: an enum constant has no real initializer expression to lower for the
    // (common) auto-increment case -- its value was already computed by
    // ProjectMemberModel::collectEnumMembers. Synthesize the same IntegerConstant HIR node
    // `lowerExpression` would have produced for a literal, so every downstream consumer
    // (Stage 37 const-field materialization in the MIR builder, then LLVM constant-global
    // lowering) sees an ordinary `static const int` field and needs no enum-specific code.
    if (field.isEnumConstant)
    {
        // EL LITERAL LLEVA EL TIPO SUBYACENTE DEL ENUM, no `builtin:int`.
        //
        // Aguas abajo, `normalizeInteger` trunca al ancho de esta clave y extiende el signo. Con
        // `builtin:int` fijo, TODO enumerador se truncaba a 32 bits antes de llegar al IR: en un
        // `enum : ulong`, el valor 4294967295 salia valiendo -1, y el modelo de miembros --que
        // ya lo habia aceptado como valido-- no tenia forma de enterarse. La regla esta en
        // EnumUnderlyingType.h.
        const frontend::NamedTypeDeclaration* enumType = field.declaringTypeOrdinal < nameLookup_->namedTypes().size()
                                                             ? &nameLookup_->namedTypes()[field.declaringTypeOrdinal]
                                                             : nullptr;
        const std::string_view underlyingKey =
            enumType != nullptr ? enumUnderlyingTypeKey(enumType->syntax) : std::string_view("builtin:int");
        auto literal = makeNode(ProjectOopHirNodeKind::IntegerConstant, field.syntax, std::string(underlyingKey));
        literal->integerValue = static_cast<std::uint64_t>(field.enumConstantValue);
        fieldInitializers_.push_back(ProjectOopHirFieldInitializer{memberOrdinal, field.declaringTypeOrdinal,
                                                                   field.isStatic, field.isConst, std::move(literal)});
        return true;
    }
    // EN: X2-06. A non-trivial C++ record instance field without an initializer is constructed by default with the
    //     object, as a C++ member is (ProjectOopHirModel::appendInstanceFieldInitializers does the same).
    // ES: X2-06. Un campo de instancia record C++ no trivial sin inicializador se construye por defecto con el objeto.
    // NSMeta X4-06: a precompiled class's fields are constructed by its producer's constructors; a consumer only sees
    //     their declarations (without initializers), so it neither requires nor emits their construction.
    //     / Los campos de una clase precompilada los construyen los constructores del productor; el consumidor solo ve
    //     sus declaraciones, asi que no exige ni emite su construccion.
    // EN: X2-06 / SF2 / B-T01-01. A non-trivial C++ record field (or a fixed-size array of them on a class)
    //     without an initializer is constructed by default: with the object for instance fields, or by the type
    //     initializer for static fields.
    // ES: X2-06 / SF2 / B-T01-01. Un campo record C++ no trivial (o arreglo fijo de ellos en una clase) sin
    //     inicializador se construye por defecto.
    const bool precompiledDeclaringType = field.declaringTypeOrdinal < nameLookup_->namedTypes().size() &&
                                          nameLookup_->namedTypes()[field.declaringTypeOrdinal].isPrecompiled;
    if (!precompiledDeclaringType && field.syntax != nullptr && field.syntax->first() == nullptr)
    {
        std::string leafTypeKey = field.declaredTypeKey;
        bool isFixedArrayField = false;
        if (!field.isStatic)
        {
            while (const auto elem = ProjectMemberModel::fixedArrayElementTypeKey(leafTypeKey))
            {
                isFixedArrayField = true;
                leafTypeKey = *elem;
            }
        }
        if (leafTypeKey.starts_with("type:") && !leafTypeKey.ends_with('*'))
        {
            if (const auto type = nameLookup_->typeOrdinalForIdentity(std::string_view(leafTypeKey).substr(5));
                type && nameLookup_->cppImportedType(*type) &&
                nameLookup_->cppImportedType(*type)->origin == CppImportedTypeOrigin::CppRecord && // not a C struct
                !nameLookup_->cppTrivialValueEligible(*type))
            {
                std::optional<std::size_t> constructor;
                for (const auto ordinal : memberModel_->findMembers(*type, ".ctor"))
                {
                    if (ordinal < memberModel_->members().size() && memberModel_->members()[ordinal].isCppExternal &&
                        memberModel_->members()[ordinal].parameters.empty() &&
                        !memberModel_->members()[ordinal].cppDeleted &&
                        memberModel_->members()[ordinal].accessibility == ClassMemberAccessibility::Public)
                    {
                        constructor = ordinal;
                    }
                }
                if (!constructor)
                {
                    error = "C++ field '" + field.name + "' of type '" + leafTypeKey.substr(5) +
                            "' has no accessible default constructor; give it an initializer (= new T(...))";
                    return false;
                }
                auto construction =
                    makeNode(ProjectOopHirNodeKind::ValueConstruction, field.syntax, field.declaredTypeKey);
                if (isFixedArrayField)
                {
                    construction->elementTypeKey = leafTypeKey;
                }
                construction->targetTypeOrdinal = *type;
                construction->memberOrdinal = constructor;
                construction->argumentCount = 0;
                fieldInitializers_.push_back(ProjectOopHirFieldInitializer{
                    memberOrdinal, field.declaringTypeOrdinal, field.isStatic, field.isConst, std::move(construction)});
                return true;
            }
        }
    }
    if (field.syntax == nullptr || field.syntax->first() == nullptr)
    {
        return true;
    }
    // EN: SF1. A static field of a C++ record with a trivial destructor and a non-trivial copy is constructed in place
    //     by the type initializer: `= new T(...)` (or a C++ function returning T) as written, and `= place` (the
    //     `const T&` of `btTransform::getIdentity()`) with the record's copy constructor from the place's address, as
    //     CC1 builds a local.
    // ES: SF1. Un campo estatico de un record C++ con destructor trivial y copia no trivial lo construye en su lugar
    //     el inicializador de tipo: la construccion escrita, o `= lugar` con el constructor de copia, como CC1.
    std::optional<std::size_t> staticRecord;
    if (field.isStatic && field.declaredTypeKey.starts_with("type:") && !field.declaredTypeKey.ends_with('*'))
    {
        if (const auto type = nameLookup_->typeOrdinalForIdentity(std::string_view(field.declaredTypeKey).substr(5));
            type && nameLookup_->cppImportedType(*type) &&
            nameLookup_->cppImportedType(*type)->origin == CppImportedTypeOrigin::CppRecord &&
            !nameLookup_->cppTrivialValueEligible(*type))
        {
            staticRecord = *type;
        }
    }
    if (staticRecord)
    {
        auto source = lowerExpression(field.syntax->first(), memberOrdinal, true, error);
        if (source == nullptr)
        {
            return false;
        }
        if (source->kind != ProjectOopHirNodeKind::ValueConstruction)
        {
            std::optional<std::size_t> copyConstructor;
            for (const std::size_t member : memberModel_->findMembers(*staticRecord, ".ctor"))
            {
                if (member >= memberModel_->members().size())
                {
                    continue;
                }
                const auto& constructor = memberModel_->members()[member];
                if (!constructor.isCppExternal || constructor.cppDeleted || constructor.cppFactoryConstructor ||
                    constructor.parameters.size() != 1 || constructor.accessibility != ClassMemberAccessibility::Public)
                {
                    continue;
                }
                const auto& parameter = constructor.parameters[0];
                if (parameter.pointeeTypeKey == field.declaredTypeKey && parameter.passKind == ParameterPassKind::In)
                {
                    copyConstructor = member;
                }
            }
            if (!copyConstructor)
            {
                error = "C++ static field '" + field.name + "' of type '" + field.declaredTypeKey.substr(5) +
                        "' has no accessible copy constructor; initialize it with a construction (= new T(...))";
                return false;
            }
            auto pointer =
                makeNode(ProjectOopHirNodeKind::AddressValue, field.syntax->first(), field.declaredTypeKey + "*");
            pointer->children.push_back(std::move(source));
            source = makeNode(ProjectOopHirNodeKind::ValueConstruction, field.syntax->first(), field.declaredTypeKey);
            source->targetTypeOrdinal = *staticRecord;
            source->memberOrdinal = *copyConstructor;
            source->argumentCount = 1;
            source->children.push_back(std::move(pointer));
        }
        fieldInitializers_.push_back(ProjectOopHirFieldInitializer{memberOrdinal, field.declaringTypeOrdinal,
                                                                   field.isStatic, field.isConst, std::move(source)});
        return true;
    }
    auto value = lowerExpression(field.syntax->first(), memberOrdinal, false, error);
    if (value == nullptr)
    {
        return false;
    }
    const ProjectImplicitConversion conversion =
        classifyExpressionConversion(field.syntax->first(), value->typeKey, field.declaredTypeKey);
    if (conversion.exists() && conversion.kind != ProjectConversionKind::Identity)
    {
        value = wrapImplicitConversion(std::move(value), conversion, field.syntax->first());
    }
    fieldInitializers_.push_back(ProjectOopHirFieldInitializer{memberOrdinal, field.declaringTypeOrdinal,
                                                               field.isStatic, field.isConst, std::move(value)});
    return true;
}

bool ProjectOopHirModel::buildFieldInitializers(std::string& error)
{
    // Keep a canonical lowered form for every explicit field initializer.  Static initializers are
    // consumed by the Stage 37 native type-initialization routine; instance initializers are also
    // useful to dumps/tests even though constructor lowering injects per-construction copies.
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel_->members().size(); ++memberOrdinal)
    {
        if (!buildFieldInitializer(memberOrdinal, error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopHirModel::buildImplicitConstructor(std::size_t typeOrdinal, std::string& error)
{
    const NamedTypeDeclaration& type = nameLookup_->namedTypes()[typeOrdinal];
    if (type.kind != NamedTypeDeclarationKind::Class || type.isPrecompiled || type.isStatic)
    {
        return true;
    }
    const bool hasExplicitConstructor =
        std::ranges::any_of(memberModel_->membersOfType(typeOrdinal),
                            [&](const std::size_t ordinal)
                            {
                                return ordinal < memberModel_->members().size() &&
                                       memberModel_->members()[ordinal].kind == ClassMemberKind::Constructor;
                            });
    if (hasExplicitConstructor)
    {
        return true;
    }

    const ImplicitDefaultConstructorBinding* binding =
        constructionModel_->implicitDefaultConstructorBindingForType(typeOrdinal);
    if (binding == nullptr || binding->resolution == ImplicitDefaultConstructorResolutionKind::Invalid ||
        binding->resolution == ImplicitDefaultConstructorResolutionKind::NoViableBaseConstructor ||
        binding->resolution == ImplicitDefaultConstructorResolutionKind::InaccessibleBaseConstructor)
    {
        return true;
    }

    ProjectOopHirFunction function;
    function.memberOrdinal = std::numeric_limits<std::size_t>::max();
    function.declaringTypeOrdinal = typeOrdinal;
    function.constructor = true;
    function.isSyntheticImplicitConstructor = true;
    const std::string fullyQualifiedName = type.identity.fullyQualifiedName();
    const std::size_t separator = fullyQualifiedName.find_last_of(".+");
    const std::string typeName =
        separator == std::string::npos ? fullyQualifiedName : fullyQualifiedName.substr(separator + 1U);
    function.mangledName =
        "__nsc_ctor_" + compilation::symbolFragmentForIdentityKey(type.identity.key()) + "__" + sanitize(typeName);
    function.returnTypeKey = "builtin:void";
    function.body = makeNode(ProjectOopHirNodeKind::Block, type.syntax, "builtin:void");
    if (binding->entryConstructorMemberOrdinal.has_value() && binding->baseTypeOrdinal.has_value())
    {
        auto baseCall = makeNode(ProjectOopHirNodeKind::ConstructorInitializerCall, type.syntax, "builtin:void");
        baseCall->memberOrdinal = binding->entryConstructorMemberOrdinal;
        baseCall->baseReceiver = true;
        baseCall->children.push_back(makeNode(ProjectOopHirNodeKind::ThisValue, type.syntax,
                                              inheritanceModel_->typeKeyForOrdinal(*binding->baseTypeOrdinal)));
        function.body->children.push_back(std::move(baseCall));
    }
    if (binding->baseTypeOrdinal.has_value())
    {
        for (const std::size_t initializerType :
             implicitInitializerTypes(*binding->baseTypeOrdinal, binding->entryConstructorMemberOrdinal))
        {
            appendInstanceFieldInitializers(initializerType, function.body->children, error);
            if (!error.empty())
            {
                return false;
            }
            auto completed = makeNode(ProjectOopHirNodeKind::Block, nullptr, "builtin:void");
            completed->stringValue = "constructor.implicit.base.completed";
            completed->targetTypeOrdinal = initializerType;
            function.body->children.push_back(std::move(completed));
        }
    }
    appendInstanceFieldInitializers(typeOrdinal, function.body->children, error);
    if (!error.empty())
    {
        return false;
    }
    functions_.push_back(std::move(function));
    return true;
}

bool ProjectOopHirModel::buildImplicitConstructors(std::string& error)
{
    // A source class with no written constructor still owns executable construction semantics:
    // base chaining, zero initialization (performed by the allocator path), and its instance
    // field initializers. Publish those semantics through the same void(this) ABI as a written
    // constructor so a metadata consumer never has to recreate producer source expressions.
    for (std::size_t typeOrdinal = 0; typeOrdinal < nameLookup_->namedTypes().size(); ++typeOrdinal)
    {
        if (!buildImplicitConstructor(typeOrdinal, error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopHirModel::buildImpl(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                   const ProjectInheritanceModel& inheritanceModel,
                                   const ProjectInterfaceModel& interfaceModel,
                                   const ProjectMethodBodyModel& methodBodyModel,
                                   const ProjectConstructionModel& constructionModel,
                                   const ProjectObjectLayoutModel& objectLayoutModel, std::string& error,
                                   const ProjectGenericConstraintModel* genericConstraintModel, std::size_t workerCount,
                                   const ProjectNamespaceFunctionModel* namespaceFunctionModel,
                                   const ProjectMetaprogrammingModel* metaprogrammingModel,
                                   std::optional<std::size_t> memberFilter, const ProjectOopHirModel* lookupSource)
{
    error.clear();
    genericConstraintModel_ = genericConstraintModel;
    lookupSource_ = lookupSource;
    metaprogrammingModel_ = metaprogrammingModel;
    if (!initializeBuildState(nameLookup, memberModel, inheritanceModel, interfaceModel, methodBodyModel,
                              constructionModel, objectLayoutModel, namespaceFunctionModel, error))
    {
        return false;
    }
    indexBuildBindings(methodBodyModel, constructionModel);
    if (!memberFilter.has_value())
    {
        functionByMember_.resize(memberModel.members().size());
        if (namespaceFunctionModel_ != nullptr)
        {
            functionByNamespaceFunction_.resize(namespaceFunctionModel_->functions().size());
        }
    }
    const bool regularFunctionsBuiltInParallel = workerCount > 1 && !memberFilter.has_value();
    if (regularFunctionsBuiltInParallel && !buildRegularFunctionsInParallel(workerCount, error))
    {
        return false;
    }

    if (!regularFunctionsBuiltInParallel && !buildRegularFunctionsSequentially(memberFilter, error))
    {
        return false;
    }
    if (!memberFilter.has_value() && !buildNamespaceFunctions(error))
    {
        return false;
    }
    if (memberFilter.has_value())
    {
        built_ = true;
        return true;
    }
    functionByLambda_.resize(methodBodyModel.lambdaBindings().size());
    if (!buildLambdaFunctions(error) || !markLambdaClosureCells(error))
    {
        return false;
    }

    if (!buildFieldInitializers(error))
    {
        return false;
    }

    if (!buildImplicitConstructors(error))
    {
        return false;
    }

    built_ = true;
    return true;
}

// C8 "type root", struct half: the SHORT name a struct's synthesized ToString() answers --
// `Vector3`, not `Proj::game.math.Vector3`. Same rule the class descriptor's runtime name uses,
// so the two spellings of "what is this type called" cannot drift apart.
std::string ProjectOopHirModel::shortTypeName(std::string_view typeKey) const
{
    std::string_view identity = typeKey;
    if (identity.starts_with("type:"))
    {
        identity = identity.substr(5);
    }
    const std::size_t lastSeparator = identity.find_last_of(".:");
    return std::string(lastSeparator == std::string_view::npos ? identity : identity.substr(lastSeparator + 1));
}

bool ProjectOopHirModel::isStructValueType(std::string_view typeKey) const noexcept
{
    if (ProjectTypeConversion::isTuple(typeKey))
    {
        return true;
    }
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return false;
    }
    const std::string_view key = typeKey.substr(5);
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        internal::shadowCheckTypeIdentityIndex(*nameLookup_, key, "ProjectOopHirModel::isStructValueType");
    }
    // The shared type index keeps the first type of an identity, as the scan below; the scan
    // only runs for hand-assembled models that have no type index.
    if (const std::optional<std::size_t> ordinal = nameLookup_->typeOrdinalForIdentity(key))
    {
        const NamedTypeDeclaration* type = nameLookup_->typeForOrdinal(*ordinal);
        return type != nullptr && type->kind == NamedTypeDeclarationKind::Struct;
    }
    if (nameLookup_->hasTypeIndex())
    {
        return false;
    }
    for (const NamedTypeDeclaration& type : nameLookup_->namedTypes())
    {
        if (type.identity.key() == key)
        {
            return type.kind == NamedTypeDeclarationKind::Struct;
        }
    }
    return false;
}

bool ProjectOopHirModel::isClassReferenceType(std::string_view typeKey) const noexcept
{
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return false;
    }
    const std::string_view identity = typeKey.substr(5);
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        internal::shadowCheckTypeIdentityIndex(*nameLookup_, identity, "ProjectOopHirModel::isClassReferenceType");
    }
    // The shared type index keeps the first type of an identity, as the scan below; the scan
    // only runs for hand-assembled models that have no type index.
    if (const std::optional<std::size_t> ordinal = nameLookup_->typeOrdinalForIdentity(identity))
    {
        const NamedTypeDeclaration* type = nameLookup_->typeForOrdinal(*ordinal);
        return type != nullptr && type->kind == NamedTypeDeclarationKind::Class;
    }
    if (nameLookup_->hasTypeIndex())
    {
        return false;
    }
    for (const NamedTypeDeclaration& type : nameLookup_->namedTypes())
    {
        if (type.identity.key() == identity)
        {
            return type.kind == NamedTypeDeclarationKind::Class;
        }
    }
    return false;
}

const ClassMemberSymbol* ProjectOopHirModel::callableSymbol(std::size_t ordinal) const noexcept
{
    if (methodBodyModel_ != nullptr)
    {
        return methodBodyModel_->callableSymbol(ordinal);
    }
    if (memberModel_ == nullptr)
    {
        return nullptr;
    }
    if (ordinal < memberModel_->members().size())
    {
        return &memberModel_->members()[ordinal];
    }
    return nullptr;
}

bool ProjectOopHirModel::isReferenceType(std::string_view typeKey) const noexcept
{
    if (const std::optional<language::FunctionType> functionType = language::parseFunctionTypeIdentity(typeKey))
    {
        return functionType->carrier == language::FunctionCarrier::Reference;
    }
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:"))
    {
        return false;
    }
    const std::string_view identity = typeKey.substr(5);
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        internal::shadowCheckTypeIdentityIndex(*nameLookup_, identity, "ProjectOopHirModel::isReferenceType");
    }
    // The shared type index keeps the first type of an identity, as the scan below; the scan
    // only runs for hand-assembled models that have no type index.
    if (const std::optional<std::size_t> indexed = nameLookup_->typeOrdinalForIdentity(identity))
    {
        const NamedTypeDeclaration* type = nameLookup_->typeForOrdinal(*indexed);
        return type != nullptr &&
               (type->kind == NamedTypeDeclarationKind::Class || type->kind == NamedTypeDeclarationKind::Interface ||
                type->kind == NamedTypeDeclarationKind::Delegate);
    }
    if (nameLookup_->hasTypeIndex())
    {
        return false;
    }
    for (std::size_t ordinal = 0; ordinal < nameLookup_->namedTypes().size(); ++ordinal)
    {
        const NamedTypeDeclaration& type = nameLookup_->namedTypes()[ordinal];
        if (type.identity.key() == identity)
        {
            return type.kind == NamedTypeDeclarationKind::Class || type.kind == NamedTypeDeclarationKind::Interface ||
                   type.kind == NamedTypeDeclarationKind::Delegate;
        }
    }
    return false;
}
} // namespace nativesharp::frontend

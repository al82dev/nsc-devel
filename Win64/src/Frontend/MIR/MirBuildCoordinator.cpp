#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "nativesharp/Compilation/TypeIdentity.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Frontend/ProjectOopMirModel.h"
#include "nativesharp/Frontend/ProjectCompilationIndexes.h"

#include "MirConstantEvaluator.h"
#include "../Cache/CachePayloadReader.h"
#include "MirVerifier.h"

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Language/CoroutineSemantics.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <string_view>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
namespace
{
// EN: SA1. A static fixed-size array field of numbers or booleans whose brace initializer contains only compile-time
//     constants is materialized as static constant data (matching L-039 for namespace state) instead of building a
//     giant SSA aggregate in the type's runtime `.cctor` (which overflows LLVM SelectionDAG on large tables).
// ES: SA1. Un campo estatico de arreglo fijo de numeros o booleanos con inicializador entre llaves de solo constantes
//     se materializa como dato estatico (como L-039 en estado de namespace) en vez de armar un agregado SSA en
//     `.cctor`.
bool tryMaterializeConstantArrayStaticField(const ProjectOopHirFieldInitializer* initializer,
                                            const std::vector<ProjectOopMirStaticField>& knownFields,
                                            ProjectOopMirStaticField& staticField)
{
    if (initializer == nullptr || initializer->value == nullptr ||
        initializer->value->kind != ProjectOopHirNodeKind::AggregateInitializer)
    {
        return false;
    }
    const auto elementKey = ProjectMemberModel::fixedArrayElementTypeKey(staticField.typeKey);
    const auto count = ProjectMemberModel::fixedArrayCount(staticField.typeKey);
    if (!elementKey || !count)
    {
        return false;
    }
    const bool floating = *elementKey == "builtin:float" || *elementKey == "builtin:double";
    const bool boolean = *elementKey == "builtin:bool";
    const bool integral = ProjectTypeConversion::isIntegral(*elementKey);
    if (!floating && !boolean && !integral)
    {
        return false;
    }
    std::uint64_t elementSize = 0;
    if (*elementKey == "builtin:bool" || *elementKey == "builtin:sbyte" || *elementKey == "builtin:byte" ||
        *elementKey == "builtin:char")
    {
        elementSize = 1;
    }
    else if (*elementKey == "builtin:short" || *elementKey == "builtin:ushort")
    {
        elementSize = 2;
    }
    else if (*elementKey == "builtin:int" || *elementKey == "builtin:uint" || *elementKey == "builtin:float")
    {
        elementSize = 4;
    }
    else if (*elementKey == "builtin:long" || *elementKey == "builtin:ulong" || *elementKey == "builtin:nint" ||
             *elementKey == "builtin:nuint" || *elementKey == "builtin:double")
    {
        elementSize = 8;
    }
    else
    {
        return false;
    }
    std::vector<std::uint64_t> integers;
    std::vector<double> floatings;
    if (floating)
    {
        floatings.assign(static_cast<std::size_t>(*count), 0.0);
    }
    else
    {
        integers.assign(static_cast<std::size_t>(*count), 0U);
    }
    for (const std::unique_ptr<ProjectOopHirNode>& slot : initializer->value->children)
    {
        if (slot == nullptr || slot->kind != ProjectOopHirNodeKind::AggregateElement || slot->children.size() != 1U ||
            slot->bitWidth.has_value() || slot->typeKey != *elementKey || (slot->integerValue % elementSize) != 0U)
        {
            return false;
        }
        const std::uint64_t index = slot->integerValue / elementSize;
        if (index >= *count)
        {
            return false;
        }
        const ProjectOopHirNode* valueNode = slot->children.front().get();
        if (floating)
        {
            const auto value = MirConstantEvaluator::floatingValue(valueNode, knownFields);
            if (!value.has_value())
            {
                return false;
            }
            floatings[static_cast<std::size_t>(index)] = *value;
        }
        else if (boolean)
        {
            const auto value = MirConstantEvaluator::booleanValue(valueNode, knownFields);
            if (!value.has_value())
            {
                return false;
            }
            integers[static_cast<std::size_t>(index)] = *value ? 1U : 0U;
        }
        else
        {
            const auto value = MirConstantEvaluator::integerValue(valueNode, knownFields);
            if (!value.has_value())
            {
                return false;
            }
            integers[static_cast<std::size_t>(index)] = *value;
        }
    }
    staticField.hasConstantInitializer = true;
    staticField.constantArrayInitializer = true;
    if (floating)
    {
        staticField.constantArrayFloatings = std::move(floatings);
    }
    else
    {
        staticField.constantArrayIntegers = std::move(integers);
    }
    return true;
}

std::string sanitizeDispatchName(std::string_view value)
{
    return compilation::symbolFragmentForIdentityKey(value);
}

std::uint64_t stableTypeId(std::string_view value) noexcept
{
    // FNV-1a 64-bit. This is an ABI-visible deterministic identity seed, not reflection.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const char character : value)
    {
        const auto byte = static_cast<unsigned char>(character);
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string genericSpecializationKeyForType(const ProjectNameLookup& nameLookup, std::size_t typeOrdinal)
{
    if (typeOrdinal >= nameLookup.namedTypes().size())
    {
        return {};
    }
    constexpr std::string_view kSpecializationPrefix = "stage44-specialization:";
    const NamedTypeDeclaration& type = nameLookup.namedTypes()[typeOrdinal];
    const auto keyForSyntax = [&](const ast::AstNode* syntax) -> std::string
    {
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
    };
    if (std::string key = keyForSyntax(type.syntax); !key.empty())
    {
        return key;
    }
    for (const NamedTypeDeclarationPart& part : type.parts)
    {
        if (std::string key = keyForSyntax(part.syntax); !key.empty())
        {
            return key;
        }
    }
    // Name aggregation can select the open template as the declaration's primary syntax even
    // though this ordinal names the generated closed type.  The generated name is itself a
    // stable compiler contract: __g<arity>__<arguments>__h<16 hex>.  Treat it as reusable when
    // the AST marker is no longer reachable from the aggregate declaration.
    const std::string& name = type.identity.fullyQualifiedName();
    const std::size_t generic = name.rfind("__g");
    const std::size_t hash = name.rfind("__h");
    if (generic != std::string::npos && hash != std::string::npos && hash > generic + 3U &&
        hash + 3U + 16U == name.size())
    {
        bool validHash = true;
        for (const char character : std::string_view(name).substr(hash + 3U))
        {
            validHash = validHash && std::isxdigit(static_cast<unsigned char>(character));
        }
        if (validHash)
        {
            return "type:" + type.identity.key();
        }
    }
    return {};
}

} // namespace

ProjectOopMirModel::ProjectOopMirModel(ProjectCompilationIndexes& indexes) noexcept : indexes_(&indexes)
{
}

bool ProjectOopMirModel::initializeBuild(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                         const ProjectObjectLayoutModel& objectLayoutModel,
                                         const ProjectVirtualDispatchModel& virtualDispatchModel,
                                         const ProjectInterfaceModel& interfaceModel,
                                         const ProjectDestructionModel& destructionModel,
                                         const ProjectOopHirModel& hirModel, std::string& error)
{
    error.clear();
    if (built_)
    {
        error = "ProjectOopMirModel instances are single-use";
        return false;
    }
    if (!nameLookup.isBuilt() || !memberModel.isBuilt() || !objectLayoutModel.isBuilt() ||
        !virtualDispatchModel.isBuilt() || !interfaceModel.isBuilt() || !destructionModel.isBuilt() ||
        !hirModel.isBuilt())
    {
        error = "Stage 34 OOP MIR requires built OOP HIR and Stage 29 object layouts";
        return false;
    }
    nameLookup_ = &nameLookup;
    memberModel_ = &memberModel;
    objectLayoutModel_ = &objectLayoutModel;
    virtualDispatchModel_ = &virtualDispatchModel;
    interfaceModel_ = &interfaceModel;
    destructionModel_ = &destructionModel;
    hirModel_ = &hirModel;
    if (!importLayouts(nameLookup, memberModel, objectLayoutModel, hirModel, error))
    {
        return false;
    }
    if (indexes_ != nullptr)
    {
        indexes_->rebuildMirLayouts(structLayouts_, classLayouts_, nameLookup.namedTypes().size());
    }
    functionByMember_.resize(memberModel.members().size());
    for (const ProjectOopHirFunction& function : hirModel.functions())
    {
        if (function.namespaceFunctionOrdinal.has_value() &&
            *function.namespaceFunctionOrdinal >= functionByNamespaceFunction_.size())
        {
            functionByNamespaceFunction_.resize(*function.namespaceFunctionOrdinal + 1U);
        }
    }
    dispatchTableByType_.resize(nameLookup.namedTypes().size());
    return true;
}

bool ProjectOopMirModel::appendDispatchSlots(const ClassVirtualTable& sourceTable, const ProjectOopHirModel& hirModel,
                                             ProjectOopMirDispatchTable& table, std::string& error)
{
    table.slotMemberOrdinals = sourceTable.slotMemberOrdinals;
    for (std::size_t slot = 0; slot < sourceTable.slotMemberOrdinals.size(); ++slot)
    {
        const std::size_t slotMember = sourceTable.slotMemberOrdinals[slot];
        const bool abstractSlot = slot < sourceTable.slotAbstract.size() && sourceTable.slotAbstract[slot];
        if (abstractSlot)
        {
            table.slotCalleeNames.emplace_back();
            continue;
        }
        const ProjectOopHirFunction* target = hirModel.functionForMember(slotMember);
        if (target == nullptr)
        {
            error = "Stage 35 concrete vtable slot refers to a method without OOP HIR body";
            return false;
        }
        table.slotCalleeNames.push_back(target->mangledName);
    }
    return true;
}

bool ProjectOopMirModel::appendDispatchDestructors(const ProjectMemberModel& memberModel,
                                                   const ProjectDestructionModel& destructionModel,
                                                   const ProjectOopHirModel& hirModel,
                                                   ProjectOopMirDispatchTable& table, std::string& error)
{
    const ClassDestructionPlan* destruction = destructionModel.planForType(table.typeOrdinal);
    if (destruction == nullptr)
    {
        error = "Stage 35 dispatch table has no class destruction plan";
        return false;
    }
    table.destructionEntryName = destruction->destructionEntryName;
    table.objectDestructionEntryName = destruction->objectDestructionEntryName;
    table.destructorMemberOrdinals = destruction->destructorMemberOrdinals;
    if (table.isImported)
    {
        return true;
    }
    for (const std::size_t destructorMember : destruction->destructorMemberOrdinals)
    {
        if (destructorMember < memberModel.members().size() && memberModel.members()[destructorMember].isPrecompiled)
        {
            continue;
        }
        const ProjectOopHirFunction* destructorBody = hirModel.functionForMember(destructorMember);
        if (destructorBody == nullptr || !destructorBody->destructor)
        {
            error = "Stage 35 destruction plan refers to a destructor without OOP HIR body";
            return false;
        }
        table.destructorCalleeNames.push_back(destructorBody->mangledName);
    }
    return true;
}

bool ProjectOopMirModel::appendDispatchInterfaces(const ProjectNameLookup& nameLookup,
                                                  const ProjectMemberModel& memberModel,
                                                  const ProjectInterfaceModel& interfaceModel,
                                                  const ProjectOopHirModel& hirModel, std::string_view suffix,
                                                  ProjectOopMirDispatchTable& table, std::string& error)
{
    for (const std::size_t interfaceOrdinal : interfaceModel.interfacesOfClass(table.typeOrdinal))
    {
        const ClassInterfaceTablePlan* plan = interfaceModel.tablePlan(table.typeOrdinal, interfaceOrdinal);
        if (plan == nullptr)
        {
            error = "Stage 36 class interface map has no semantic table plan";
            return false;
        }
        ProjectOopMirDispatchTable::InterfaceTable interfaceTable;
        interfaceTable.interfaceTypeOrdinal = interfaceOrdinal;
        interfaceTable.interfaceTypeKey = interfaceModel.typeKeyForOrdinal(interfaceOrdinal);
        interfaceTable.stableInterfaceTypeId = plan->stableInterfaceTypeId;
        interfaceTable.methodTableName = "__nsc_iftable_" + std::string(suffix) + "__" +
                                         sanitizeDispatchName(nameLookup.namedTypes()[interfaceOrdinal].identity.key());
        interfaceTable.interfaceMemberOrdinals = plan->interfaceMethodMemberOrdinals;
        for (const std::optional<std::size_t> implementation : plan->implementationMemberOrdinals)
        {
            if (!implementation.has_value())
            {
                interfaceTable.implementationMemberOrdinals.push_back(memberModel.members().size());
                interfaceTable.calleeNames.emplace_back();
                continue;
            }
            interfaceTable.implementationMemberOrdinals.push_back(*implementation);
            const ProjectOopHirFunction* implementationFunction = hirModel.functionForMember(*implementation);
            if (implementationFunction == nullptr)
            {
                error = "Stage 36 concrete interface implementation has no OOP HIR function";
                return false;
            }
            interfaceTable.calleeNames.push_back(implementationFunction->mangledName);
        }
        table.interfaceTables.push_back(std::move(interfaceTable));
    }
    return true;
}

bool ProjectOopMirModel::appendDispatchTable(const ClassVirtualTable& sourceTable, const ProjectNameLookup& nameLookup,
                                             const ProjectMemberModel& memberModel,
                                             const ProjectInterfaceModel& interfaceModel,
                                             const ProjectDestructionModel& destructionModel,
                                             const ProjectOopHirModel& hirModel, std::string& error)
{
    if (sourceTable.typeOrdinal >= nameLookup.namedTypes().size())
    {
        error = "Macro A virtual table refers to an invalid class ordinal";
        return false;
    }
    ProjectOopMirDispatchTable table;
    table.isImported = nameLookup.namedTypes()[sourceTable.typeOrdinal].isPrecompiled;
    table.genericSpecializationKey = genericSpecializationKeyForType(nameLookup, sourceTable.typeOrdinal);
    table.typeOrdinal = sourceTable.typeOrdinal;
    table.baseTypeOrdinal = sourceTable.baseTypeOrdinal;
    table.typeKey = "type:" + nameLookup.namedTypes()[sourceTable.typeOrdinal].identity.key();
    const std::string suffix = sanitizeDispatchName(nameLookup.namedTypes()[sourceTable.typeOrdinal].identity.key());
    table.descriptorName = "__nsc_classdesc_" + suffix;
    table.descriptorAccessorName = "__nsc_get_classdesc_" + suffix;
    table.vtableName = "__nsc_vtable_" + suffix;
    table.interfaceMapName = "__nsc_ifmap_" + suffix;
    table.stableTypeId = stableTypeId(table.typeKey);
    // C8: the SHORT name, not the fully-qualified key -- `Dictionary`, not
    // `Proj::NativeSharp.Core.Collections.Generic.Dictionary`. That is what a ToString()
    // default is useful for, and it matches what real C#'s GetType().Name gives.
    {
        const std::string& identity = nameLookup.namedTypes()[sourceTable.typeOrdinal].identity.key();
        const std::size_t lastDot = identity.find_last_of(".:");
        table.typeDisplayName = lastDot == std::string::npos ? identity : identity.substr(lastDot + 1);
    }
    table.typeNameGlobalName = "__nsc_typename_" + suffix;
    if (!appendDispatchSlots(sourceTable, hirModel, table, error) ||
        !appendDispatchDestructors(memberModel, destructionModel, hirModel, table, error) ||
        !appendDispatchInterfaces(nameLookup, memberModel, interfaceModel, hirModel, suffix, table, error))
    {
        return false;
    }
    dispatchTableByType_[table.typeOrdinal] = dispatchTables_.size();
    dispatchTables_.push_back(std::move(table));
    return true;
}

bool ProjectOopMirModel::buildDispatchTables(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                             const ProjectVirtualDispatchModel& virtualDispatchModel,
                                             const ProjectInterfaceModel& interfaceModel,
                                             const ProjectDestructionModel& destructionModel,
                                             const ProjectOopHirModel& hirModel, std::string& error)
{
    for (const ClassVirtualTable& sourceTable : virtualDispatchModel.classTables())
    {
        if (!appendDispatchTable(sourceTable, nameLookup, memberModel, interfaceModel, destructionModel, hirModel,
                                 error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopMirModel::appendOwnedFieldDestructionSteps(
    ProjectOopMirDispatchTable& table, const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    const ProjectObjectLayoutModel& objectLayoutModel, const ProjectDestructionModel& destructionModel,
    const ProjectOopHirModel& hirModel, const std::unordered_set<std::string>& destroyableClassTypeKeys,
    std::string& error)
{
    // The producer already emitted this complete plan behind destructionEntryName.
    // Rebuilding it would require importing private destructor bodies and field layout.
    if (table.isImported)
    {
        return true;
    }
    // The chain is walked MOST-DERIVED FIRST, and within each class the owned fields are
    // taken in REVERSE declaration order -- destruction is the exact reverse of
    // construction. This is the frozen order contract; the full statement and its
    // rationale live on ProjectOopMirDispatchTable::destructionSteps.
    std::vector<std::size_t> chain;
    for (std::optional<std::size_t> current = table.typeOrdinal; current.has_value();)
    {
        chain.push_back(*current);
        const std::optional<std::size_t> tableIndex =
            *current < dispatchTableByType_.size() ? dispatchTableByType_[*current] : std::nullopt;
        current = tableIndex.has_value() ? dispatchTables_[*tableIndex].baseTypeOrdinal : std::nullopt;
    }
    for (const std::size_t chainTypeOrdinal : chain)
    {
        // The precompiled producer owns the complete remainder of this base chain,
        // including private destructor bodies and private owned-field layout. Calling its
        // descriptor's destruction entry is the only complete operation available to a
        // consumer, and it is terminal because that entry also releases the allocation.
        if (chainTypeOrdinal < nameLookup.namedTypes().size() &&
            nameLookup.namedTypes()[chainTypeOrdinal].isPrecompiled)
        {
            table.delegatedBaseDestructionTypeOrdinal = chainTypeOrdinal;
            break;
        }
        // This class's destructor body first: it runs while every one of its own owned
        // fields is still alive, and the null-guarded releases right after it skip
        // anything it already discharged by hand.
        const ClassDestructionPlan* chainPlan = destructionModel.planForType(chainTypeOrdinal);
        if (chainPlan != nullptr && chainPlan->explicitDestructorMemberOrdinal.has_value())
        {
            const ProjectOopHirFunction* body = hirModel.functionForMember(*chainPlan->explicitDestructorMemberOrdinal);
            if (body == nullptr || !body->destructor)
            {
                error = "Bloque 1 destruction order refers to a destructor without OOP HIR body";
                return false;
            }
            ProjectOopMirDispatchTable::DestructionStep bodyStep;
            bodyStep.destructorCalleeName = body->mangledName;
            table.destructionSteps.push_back(std::move(bodyStep));
        }
        const std::span<const std::size_t> classMembers = memberModel.membersOfType(chainTypeOrdinal);
        for (auto memberIt = classMembers.rbegin(); memberIt != classMembers.rend(); ++memberIt)
        {
            const std::size_t memberOrdinal = *memberIt;
            const ClassMemberSymbol& member = memberModel.members()[memberOrdinal];
            if (member.kind != ClassMemberKind::Field || member.isStatic)
            {
                continue;
            }
            // EN: Freeze (owned arrays): an owned array field is released too, with its elements.
            // ES: Congelamiento (arreglos owned): un campo de arreglo owned tambien se libera,
            //     con sus elementos.
            const bool ownedArray = member.declaredOwnership == sema::OwnershipKind::Owned &&
                                    ProjectTypeConversion::isNativeArray(member.declaredTypeKey);
            // Delegate cells use their own release callback, not a class descriptor.
            // Retain the type key for the same cleanup path used by owned struct fields.
            bool ownedDelegate = false;
            if (member.declaredOwnership == sema::OwnershipKind::Owned && !ownedArray)
            {
                const std::string_view key = member.declaredTypeKey;
                if (key.starts_with("type:"))
                {
                    const auto ordinal = nameLookup.typeOrdinalForIdentity(key.substr(5));
                    const auto* type = ordinal ? nameLookup.typeForOrdinal(*ordinal) : nullptr;
                    ownedDelegate = type && type->kind == NamedTypeDeclarationKind::Delegate;
                }
                else if (const auto function = language::parseFunctionTypeIdentity(key))
                {
                    ownedDelegate = function->carrier == language::FunctionCarrier::Reference;
                }
            }
            const bool releasesHeap = member.declaredOwnership == sema::OwnershipKind::Owned &&
                                      (member.declaredTypeKey == "builtin:string" || ownedArray || ownedDelegate ||
                                       destroyableClassTypeKeys.contains(member.declaredTypeKey));
            // X2-06: a non-trivial C++ record field is destroyed by its C++ destructor, in its place. / Un campo
            //     record C++ no trivial lo destruye su destructor C++, en su lugar.
            if (member.declaredTypeKey.starts_with("type:") && !member.declaredTypeKey.ends_with('*'))
            {
                if (const auto type =
                        nameLookup.typeOrdinalForIdentity(std::string_view(member.declaredTypeKey).substr(5));
                    type && nameLookup.cppImportedType(*type) &&
                    nameLookup.cppImportedType(*type)->origin == CppImportedTypeOrigin::CppRecord && // not a C struct
                    !nameLookup.cppTrivialValueEligible(*type))
                {
                    std::optional<std::size_t> destructor;
                    for (const auto ordinal : memberModel.findMembers(*type, ".dtor"))
                    {
                        if (ordinal < memberModel.members().size() && memberModel.members()[ordinal].isCppExternal)
                        {
                            destructor = ordinal;
                        }
                    }
                    const ProjectOopHirFunction* body = destructor ? hirModel.functionForMember(*destructor) : nullptr;
                    const ObjectFieldLayout* layout = objectLayoutModel.fieldLayoutForMember(memberOrdinal);
                    if (body == nullptr || layout == nullptr)
                    {
                        error = "X2-06 C++ field '" + member.name + "' has no destructor or layout";
                        return false;
                    }
                    ProjectOopMirDispatchTable::DestructionStep step;
                    step.ownedField = ProjectOopMirDispatchTable::OwnedField{memberOrdinal, layout->offset, false,
                                                                             false, std::string{}};
                    step.cppFieldDestructorCalleeName = body->mangledName;
                    table.destructionSteps.push_back(std::move(step));
                    continue;
                }
            }
            if (!releasesHeap)
            {
                if (!appendValueFieldDropStep(table, memberModel, objectLayoutModel, member, memberOrdinal, error))
                {
                    return false;
                }
                continue;
            }
            const ObjectFieldLayout* layout = objectLayoutModel.fieldLayoutForMember(memberOrdinal);
            if (layout == nullptr)
            {
                error = "Bloque 1 owned field has no object layout";
                return false;
            }
            const ProjectOopMirDispatchTable::OwnedField ownedField{
                memberOrdinal, layout->offset, member.declaredTypeKey == "builtin:string", ownedArray,
                (ownedArray || ownedDelegate) ? member.declaredTypeKey : std::string{}};
            table.ownedFields.push_back(ownedField);
            ProjectOopMirDispatchTable::DestructionStep fieldStep;
            fieldStep.ownedField = ownedField;
            fieldStep.isFieldRelease = true;
            table.destructionSteps.push_back(std::move(fieldStep));
        }
        // EN: X3-01. The C++ object a class derived from a C++ class holds is destroyed after the class's own fields,
        //     as a C++ base subobject is.
        // ES: X3-01. El objeto C++ que guarda una clase derivada de una clase C++ se destruye despues de los campos
        //     propios de la clase, como un subobjeto base C++.
        for (const std::size_t memberOrdinal : classMembers)
        {
            const ClassMemberSymbol& field = memberModel.members()[memberOrdinal];
            if (!field.cppInterfaceTypeOrdinal || field.name != "__nsc_cpp_interface_vptr")
            {
                continue;
            }
            table.hasCppInterfaceAdapter = true;
            const auto* interface = nameLookup.cppImportedType(*field.cppInterfaceTypeOrdinal);
            if (interface == nullptr || !interface->cppInterfaceDestructor || !interface->clangUsr)
            {
                continue;
            }
            ProjectOopMirDispatchTable::DestructionStep step;
            step.cppInterfaceDestroySymbol =
                interop::cppInterfaceAdapterName(nameLookup.namedTypes()[chainTypeOrdinal].identity.key(),
                                                 *interface->clangUsr) +
                "_destroy";
            table.destructionSteps.push_back(std::move(step));
        }
    }
    return true;
}

// EN: Freeze C-11 (found while probing value lifetimes): an object's struct field with a
//     destructor or owned fields was never destroyed when the object was, so its resources
//     leaked. It is dropped in place, in the same reverse declaration order as owned fields.
// ES: Congelamiento C-11 (hallazgo al sondear lifetimes de valores): un campo struct de un
//     objeto con destructor o campos owned nunca se destruia junto con el objeto, asi que sus
//     recursos se fugaban. Se destruye en su lugar, en el mismo orden inverso de declaracion que
//     los campos owned.
bool ProjectOopMirModel::appendValueFieldDropStep(ProjectOopMirDispatchTable& table,
                                                  const ProjectMemberModel& memberModel,
                                                  const ProjectObjectLayoutModel& objectLayoutModel,
                                                  const ClassMemberSymbol& member, std::size_t memberOrdinal,
                                                  std::string& error)
{
    if (!memberModel.typeRequiresValueDrop(member.declaredTypeKey))
    {
        return true;
    }
    const ObjectFieldLayout* layout = objectLayoutModel.fieldLayoutForMember(memberOrdinal);
    if (layout == nullptr)
    {
        error = "Freeze C-11 value field has no object layout";
        return false;
    }
    ProjectOopMirDispatchTable::DestructionStep step;
    step.ownedField =
        ProjectOopMirDispatchTable::OwnedField{memberOrdinal, layout->offset, false, false, std::string{}};
    step.isValueFieldDrop = true;
    step.valueFieldTypeKey = member.declaredTypeKey;
    table.destructionSteps.push_back(std::move(step));
    return true;
}

bool ProjectOopMirModel::buildOwnedFieldDestructionPlans(const ProjectNameLookup& nameLookup,
                                                         const ProjectMemberModel& memberModel,
                                                         const ProjectObjectLayoutModel& objectLayoutModel,
                                                         const ProjectDestructionModel& destructionModel,
                                                         const ProjectOopHirModel& hirModel, std::string& error)
{
    // Bloque 1 item 1 (owning field storage) -- collect, per class, the instance fields it OWNS, so
    // the destruction entry can release them without the author writing a `delete` by hand. Done as
    // a pass of its own AFTER every dispatch table exists, because deciding whether a field's type
    // is destroyable means asking whether that type has a class descriptor at all -- and that is
    // exactly the set of types that got a table above.
    //
    // Only fields whose type genuinely owns a separate allocation are listed. A value-typed `owned`
    // field owns no heap block for the traversal to release, which is the same rule already applied
    // to `owned` PARAMETERS (requiresOwnedDestruction) and to `owned` LOCALS
    // (ProjectMethodBodyModel) -- the three spellings agree on purpose.
    std::unordered_set<std::string> destroyableClassTypeKeys;
    for (const ProjectOopMirDispatchTable& built : dispatchTables_)
    {
        destroyableClassTypeKeys.insert(built.typeKey);
    }
    for (ProjectOopMirDispatchTable& built : dispatchTables_)
    {
        if (!appendOwnedFieldDestructionSteps(built, nameLookup, memberModel, objectLayoutModel, destructionModel,
                                              hirModel, destroyableClassTypeKeys, error))
        {
            return false;
        }
    }
    return true;
}

bool ProjectOopMirModel::lowerFieldInitializers(const ProjectOopHirModel& hirModel, std::string& error)
{
    std::unordered_set<std::size_t> constantArrayMembers;
    for (const ProjectOopMirStaticField& field : staticFields_)
    {
        if (field.constantArrayInitializer && !field.namespaceStateOrdinal.has_value())
        {
            constantArrayMembers.insert(field.memberOrdinal);
        }
        // L-089: the initializer of a NativeSharp thread_local field lives in the TLS image.
        else if (field.cppThreadLocal && !field.isCppExternal && !field.namespaceStateOrdinal.has_value())
        {
            constantArrayMembers.insert(field.memberOrdinal);
        }
    }
    for (const ProjectOopHirFieldInitializer& source : hirModel.fieldInitializers())
    {
        if (source.isStatic && constantArrayMembers.contains(source.memberOrdinal))
        {
            continue;
        }
        auto value = lowerNode(source.value.get(), error);
        if (value == nullptr)
        {
            // Same reason as the function body above: a field initializer that fails to lower
            // otherwise reports nothing at all about which field it was.
            error += "\n  while lowering the field initializer of member #" + std::to_string(source.memberOrdinal);
            if (memberModel_ != nullptr && source.memberOrdinal < memberModel_->members().size())
            {
                const ClassMemberSymbol& field = memberModel_->members()[source.memberOrdinal];
                error += " ('" + field.name + "' of type '" + field.declaredTypeKey + "')";
            }
            return false;
        }
        fieldInitializers_.push_back(ProjectOopMirFieldInitializer{source.memberOrdinal, source.declaringTypeOrdinal,
                                                                   source.isStatic, source.isConst, std::move(value)});
    }
    return true;
}

bool ProjectOopMirModel::materializeStaticFieldConstant(std::size_t memberOrdinal, const ClassMemberSymbol& field,
                                                        const ProjectOopHirModel& hirModel,
                                                        ProjectOopMirStaticField& staticField, std::string& error)
{
    const ProjectOopHirFieldInitializer* initializer = nullptr;
    if (hirFieldInitializerIndexBuilt_)
    {
        if (memberOrdinal < hirFieldInitializerByMember_.size())
        {
            initializer = hirFieldInitializerByMember_[memberOrdinal];
        }
    }
    else
    {
        for (const ProjectOopHirFieldInitializer& candidate : hirModel.fieldInitializers())
        {
            if (candidate.memberOrdinal == memberOrdinal && candidate.value != nullptr)
            {
                initializer = &candidate;
                break;
            }
        }
    }
    if (initializer != nullptr)
    {
        // Stage 51.x: an enum member's declaredTypeKey is its own enum type (see the
        // comment in ProjectMemberModel::collectEnumMembers), so isIntegral() alone
        // would miss it here -- it is still an int-sized compile-time constant.
        if (ProjectTypeConversion::isIntegral(field.declaredTypeKey) || field.isEnumConstant)
        {
            const std::optional<std::uint64_t> value =
                MirConstantEvaluator::integerValue(initializer->value.get(), staticFields_);
            if (value.has_value())
            {
                staticField.hasConstantInitializer = true;
                staticField.constantIntegerValue = *value;
            }
        }
        else if (field.declaredTypeKey == "builtin:bool")
        {
            const std::optional<bool> value =
                MirConstantEvaluator::booleanValue(initializer->value.get(), staticFields_);
            if (value.has_value())
            {
                staticField.hasConstantInitializer = true;
                staticField.constantBooleanValue = *value;
            }
        }
        else if (field.declaredTypeKey == "builtin:float" || field.declaredTypeKey == "builtin:double" ||
                 field.declaredTypeKey == "builtin:decimal")
        {
            const std::optional<double> value =
                MirConstantEvaluator::floatingValue(initializer->value.get(), staticFields_);
            if (value.has_value())
            {
                staticField.hasConstantInitializer = true;
                staticField.constantFloatingValue = *value;
                if (field.declaredTypeKey == "builtin:decimal")
                {
                    const ProjectOopHirNode* literal = initializer->value.get();
                    while (
                        literal != nullptr && literal->children.size() == 1U &&
                        ((literal->kind == ProjectOopHirNodeKind::Conversion && literal->typeKey == "builtin:decimal" &&
                          literal->children.front()->typeKey == "builtin:decimal") ||
                         (literal->kind == ProjectOopHirNodeKind::Unary &&
                          (literal->operation == lexer::TokenKind::Plus ||
                           literal->operation == lexer::TokenKind::Minus))))
                    {
                        literal = literal->children.front().get();
                    }
                    if (literal != nullptr && literal->kind == ProjectOopHirNodeKind::FloatingConstant &&
                        literal->typeKey == "builtin:decimal")
                    {
                        staticField.constantStringValue = literal->stringValue;
                    }
                }
            }
        }
        else if (field.declaredTypeKey == "builtin:string")
        {
            const std::optional<std::string> value =
                MirConstantEvaluator::stringValue(initializer->value.get(), staticFields_);
            if (value.has_value())
            {
                staticField.hasConstantInitializer = true;
                staticField.constantStringValue = *value;
            }
        }
        else
        {
            tryMaterializeConstantArrayStaticField(initializer, staticFields_, staticField);
        }
    }
    if (!staticField.hasConstantInitializer)
    {
        error = "Stage 37 const initializer validated semantically but could not be "
                "materialized as a native constant";
        return false;
    }
    return true;
}

bool ProjectOopMirModel::appendStaticField(std::size_t memberOrdinal, const ProjectNameLookup& nameLookup,
                                           const ProjectMemberModel& memberModel, const ProjectOopHirModel&,
                                           std::string& error)
{
    const ClassMemberSymbol& field = memberModel.members()[memberOrdinal];
    ProjectOopMirStaticField staticField;
    staticField.memberOrdinal = memberOrdinal;
    staticField.declaringTypeOrdinal = field.declaringTypeOrdinal;
    staticField.name = field.name;
    staticField.typeKey = field.declaredTypeKey;
    staticField.isReadonly = field.isReadonly;
    staticField.isVolatile = field.isVolatile;
    staticField.isConst = field.isConst;
    if (field.isCppExternal && field.cppHasConstantValue)
    {
        staticField.isConst = true;
        staticField.hasConstantInitializer = true;
        if (field.cppConstantKind == 0)
        {
            staticField.constantIntegerValue = field.cppConstantIntegerBits;
        }
        else if (field.cppConstantKind == 1)
        {
            staticField.constantFloatingValue = field.cppConstantFloating;
        }
        else if (field.cppConstantKind == 2)
        {
            staticField.constantBooleanValue = field.cppConstantBoolean;
        }
    }
    staticField.isImported = field.isPrecompiled;
    staticField.isCppExternal = field.isCppExternal;
    staticField.cppDllImport = field.cppDllImport;
    staticField.cppThreadLocal = field.cppThreadLocal;
    staticField.cppTlsOnDemand = field.cppTlsOnDemand;
    staticField.cppReferenceStorage = field.cppReferenceStorage;
    staticField.genericSpecializationKey = genericSpecializationKeyForType(nameLookup, field.declaringTypeOrdinal);
    if (field.declaringTypeOrdinal >= nameLookup.namedTypes().size())
    {
        error = "Stage 37 static field has an invalid declaring type ordinal";
        return false;
    }
    const std::string typeFragment =
        compilation::symbolFragmentForIdentityKey(nameLookup.namedTypes()[field.declaringTypeOrdinal].identity.key());
    const std::string fieldFragment = compilation::symbolFragmentForIdentityKey(field.name);
    if (field.isCppExternal && field.cppExternalSymbol.empty())
    {
        error = "C++ static field has no external symbol";
        return false;
    }
    staticField.storageSymbol =
        field.isCppExternal ? field.cppExternalSymbol : "__nsc_static_" + typeFragment + "__" + fieldFragment;
    staticField.accessorName = "__nsc_get_static_" + typeFragment + "__" + fieldFragment;
    staticField.sourceRange = field.range;
    staticField.debugDisplayName =
        nameLookup.namedTypes()[field.declaringTypeOrdinal].identity.fullyQualifiedName() + "." + field.name;
    staticField.isEnumConstant = field.isEnumConstant;
    staticFields_.push_back(std::move(staticField));
    return true;
}

bool ProjectOopMirModel::buildStaticFields(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                           const ProjectOopHirModel& hirModel, std::string& error)
{
    for (std::size_t memberOrdinal = 0; memberOrdinal < memberModel.members().size(); ++memberOrdinal)
    {
        const ClassMemberSymbol& field = memberModel.members()[memberOrdinal];
        if (field.kind == ClassMemberKind::Field && field.isStatic &&
            !appendStaticField(memberOrdinal, nameLookup, memberModel, hirModel, error))
        {
            return false;
        }
    }
    const std::size_t missing = std::numeric_limits<std::size_t>::max();
    const std::size_t memberCount = memberModel.members().size();
    std::vector<std::size_t> fieldIndex(memberCount, missing);
    std::vector<std::vector<std::size_t>> dependents(memberCount);
    std::vector<std::size_t> remaining(memberCount, 0U);
    std::vector<std::size_t> ready;
    std::size_t constantCount = 0U;
    for (std::size_t index = 0; index < staticFields_.size(); ++index)
    {
        const auto ordinal = staticFields_[index].memberOrdinal;
        if (ordinal < memberCount)
        {
            fieldIndex[ordinal] = index;
        }
    }
    for (const auto& field : staticFields_)
    {
        if (!field.isConst || field.memberOrdinal >= memberCount)
        {
            continue;
        }
        const auto ordinal = field.memberOrdinal;
        ++constantCount;
        std::vector<std::size_t> dependencies;
        if (ordinal < hirFieldInitializerByMember_.size() && hirFieldInitializerByMember_[ordinal] != nullptr)
        {
            std::vector<const ProjectOopHirNode*> nodes{hirFieldInitializerByMember_[ordinal]->value.get()};
            while (!nodes.empty())
            {
                const ProjectOopHirNode* node = nodes.back();
                nodes.pop_back();
                if (node == nullptr)
                {
                    continue;
                }
                if (node->kind == ProjectOopHirNodeKind::StaticFieldValue && node->memberOrdinal.has_value())
                {
                    const auto dependency = *node->memberOrdinal;
                    if (dependency < memberCount && fieldIndex[dependency] != missing &&
                        staticFields_[fieldIndex[dependency]].isConst)
                    {
                        dependencies.push_back(dependency);
                    }
                }
                for (const auto& child : node->children)
                {
                    nodes.push_back(child.get());
                }
            }
        }
        std::sort(dependencies.begin(), dependencies.end());
        dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
        remaining[ordinal] = dependencies.size();
        for (const auto dependency : dependencies)
        {
            dependents[dependency].push_back(ordinal);
        }
        if (dependencies.empty())
        {
            ready.push_back(ordinal);
        }
    }
    std::size_t completed = 0U;
    for (std::size_t index = 0; index < ready.size(); ++index)
    {
        const auto ordinal = ready[index];
        if (!materializeStaticFieldConstant(ordinal, memberModel.members()[ordinal], hirModel,
                                            staticFields_[fieldIndex[ordinal]], error))
        {
            return false;
        }
        ++completed;
        for (const auto dependent : dependents[ordinal])
        {
            if (--remaining[dependent] == 0U)
            {
                ready.push_back(dependent);
            }
        }
    }
    if (completed != constantCount)
    {
        error = "Stage 37 const initializer validated semantically but could not be "
                "materialized as a native constant";
        return false;
    }
    for (ProjectOopMirStaticField& field : staticFields_)
    {
        if (field.hasConstantInitializer || field.isConst || field.isCppExternal || field.isImported ||
            field.namespaceStateOrdinal.has_value() || field.memberOrdinal >= hirFieldInitializerByMember_.size())
        {
            continue;
        }
        tryMaterializeConstantArrayStaticField(hirFieldInitializerByMember_[field.memberOrdinal], staticFields_, field);
    }
    // EN: L-089. A NativeSharp `thread_local` static field is initialized in the TLS image, which every thread copies
    //     when it starts, so its initializer must be a compile-time constant (as C++ constant initialization).
    // ES: L-089. Un campo estatico `thread_local` se inicializa en la imagen TLS, que cada hilo copia al iniciar,
    //     asi que su inicializador debe ser una constante de compilacion.
    for (ProjectOopMirStaticField& field : staticFields_)
    {
        if (!field.cppThreadLocal || field.isCppExternal || field.isImported ||
            field.memberOrdinal >= hirFieldInitializerByMember_.size())
        {
            continue;
        }
        const ProjectOopHirFieldInitializer* initializer = hirFieldInitializerByMember_[field.memberOrdinal];
        if (initializer == nullptr || initializer->value == nullptr || field.hasConstantInitializer)
        {
            continue;
        }
        const ClassMemberSymbol& symbol = memberModel.members()[field.memberOrdinal];
        std::string ignored;
        materializeStaticFieldConstant(field.memberOrdinal, symbol, hirModel, field, ignored);
        if (!field.hasConstantInitializer)
        {
            const std::optional<std::uint64_t> value =
                MirConstantEvaluator::integerValue(initializer->value.get(), staticFields_);
            if (value.has_value())
            {
                field.hasConstantInitializer = true;
                field.constantIntegerValue = *value;
            }
        }
        if (!field.hasConstantInitializer)
        {
            error = "thread_local static field '" + symbol.name +
                    "' needs a compile-time constant initializer: every thread starts from the same constant image";
            return false;
        }
    }
    return true;
}

void ProjectOopMirModel::buildNamespaceStateFields(const ProjectNameLookup& nameLookup,
                                                   const ProjectMemberModel& memberModel,
                                                   const ProjectNamespaceFunctionModel& namespaceFunctionModel)
{
    const std::size_t namespaceStateMemberBase = memberModel.members().size();
    for (std::size_t stateOrdinal = 0; stateOrdinal < namespaceFunctionModel.states().size(); ++stateOrdinal)
    {
        const NamespaceStateSymbol& state = namespaceFunctionModel.states()[stateOrdinal];
        if (!state.cppImportError.empty())
        {
            continue;
        }
        ProjectOopMirStaticField staticField;
        staticField.memberOrdinal = namespaceStateMemberBase + stateOrdinal;
        staticField.declaringTypeOrdinal = nameLookup.namedTypes().size();
        staticField.name = state.name;
        staticField.typeKey = state.declaredTypeKey;
        staticField.isReadonly = state.isConst || state.isCppReadonly;
        staticField.isConst = state.isConst;
        staticField.isVolatile = state.isVolatile;
        staticField.isImported = state.isPrecompiled;
        staticField.isCppExternal = state.isCppExternal;
        staticField.cppDllImport = state.cppDllImport;
        staticField.cppThreadLocal = state.cppThreadLocal;
        staticField.cppTlsOnDemand = state.cppTlsOnDemand;
        staticField.cppReferenceStorage = state.cppReferenceStorage;
        staticField.cppMacroAccessor = state.cppMacroAccessor;
        staticField.cppMacroValue = state.cppMacroAccessor && state.cppMacroValue;
        staticField.cppTlsRuntimeIdentity = state.cppTlsRuntimeIdentity;
        staticField.cppCBoolStorage =
            state.isCppExternal && state.cppCGlobal && !state.cppAtomicStorage &&
            (state.declaredTypeKey == "builtin:bool" || state.declaredTypeKey.starts_with("builtin:bool["));
        staticField.storageSymbol = state.storageName;
        staticField.accessorName = "__nsc_get_" + state.storageName;
        staticField.namespaceStateOrdinal = stateOrdinal;
        staticField.sourceRange = state.range;
        staticField.debugDisplayName =
            state.namespaceName.empty() ? state.name : state.namespaceName + "." + state.name;
        if (state.hasArrayInitializer)
        {
            staticField.hasConstantInitializer = true;
            staticField.constantArrayInitializer = true;
            staticField.constantArrayIntegers = state.arrayIntegerValues;
            staticField.constantArrayFloatings = state.arrayFloatingValues;
        }
        switch (state.initializerKind)
        {
        case NamespaceStateInitializerKind::Integer:
            staticField.hasConstantInitializer = true;
            staticField.constantIntegerValue = state.integerValue;
            break;
        case NamespaceStateInitializerKind::Floating:
            staticField.hasConstantInitializer = true;
            staticField.constantFloatingValue = state.floatingValue;
            break;
        case NamespaceStateInitializerKind::Boolean:
            staticField.hasConstantInitializer = true;
            staticField.constantBooleanValue = state.booleanValue;
            break;
        case NamespaceStateInitializerKind::String:
            staticField.hasConstantInitializer = true;
            staticField.constantStringValue = state.stringValue;
            // L-002: a C string pointer state points at the literal's bytes. / Apunta a los bytes del literal.
            staticField.constantStringPointer =
                state.declaredTypeKey == "builtin:sbyte*" || state.declaredTypeKey == "builtin:byte*";
            break;
        case NamespaceStateInitializerKind::Null:
            staticField.hasConstantInitializer = true;
            break;
        case NamespaceStateInitializerKind::Zero:
            if (state.isConst)
            {
                staticField.hasConstantInitializer = true;
            }
            break;
        }
        staticFields_.push_back(std::move(staticField));
    }
}

bool ProjectOopMirModel::build(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                               const ProjectObjectLayoutModel& objectLayoutModel,
                               const ProjectVirtualDispatchModel& virtualDispatchModel,
                               const ProjectInterfaceModel& interfaceModel,
                               const ProjectDestructionModel& destructionModel, const ProjectOopHirModel& hirModel,
                               const ProjectNamespaceFunctionModel& namespaceFunctionModel, std::string& error,
                               std::size_t workerCount)
{
    driver::CompilationWorkerPool workerPool(workerCount);
    return build(nameLookup, memberModel, objectLayoutModel, virtualDispatchModel, interfaceModel, destructionModel,
                 hirModel, namespaceFunctionModel, error, workerCount, &workerPool);
}

bool ProjectOopMirModel::build(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                               const ProjectObjectLayoutModel& objectLayoutModel,
                               const ProjectVirtualDispatchModel& virtualDispatchModel,
                               const ProjectInterfaceModel& interfaceModel,
                               const ProjectDestructionModel& destructionModel, const ProjectOopHirModel& hirModel,
                               const ProjectNamespaceFunctionModel& namespaceFunctionModel, std::string& error,
                               std::size_t workerCount, driver::CompilationWorkerPool* workerPool)
{
    if (!initializeBuild(nameLookup, memberModel, objectLayoutModel, virtualDispatchModel, interfaceModel,
                         destructionModel, hirModel, error))
    {
        return false;
    }
    if (!buildDispatchTables(nameLookup, memberModel, virtualDispatchModel, interfaceModel, destructionModel, hirModel,
                             error))
    {
        return false;
    }
    if (!buildOwnedFieldDestructionPlans(nameLookup, memberModel, objectLayoutModel, destructionModel, hirModel, error))
    {
        return false;
    }
    calculateMirCacheKeys(hirModel);
    lookupMirCachePayloads();
    if (!lowerFunctions(nameLookup, memberModel, objectLayoutModel, virtualDispatchModel, interfaceModel,
                        destructionModel, hirModel, error, workerCount, workerPool))
    {
        return false;
    }

    hirFieldInitializerIndexBuilt_ = false;
    hirFieldInitializerByMember_.clear();
    for (const ProjectOopHirFieldInitializer& source : hirModel.fieldInitializers())
    {
        if (source.value != nullptr)
        {
            if (source.memberOrdinal >= hirFieldInitializerByMember_.size())
            {
                hirFieldInitializerByMember_.resize(source.memberOrdinal + 1U, nullptr);
            }
            if (hirFieldInitializerByMember_[source.memberOrdinal] == nullptr)
            {
                hirFieldInitializerByMember_[source.memberOrdinal] = &source;
            }
        }
    }
    hirFieldInitializerIndexBuilt_ = true;
    // MC1: the namespace state fields, whose C/C++ constants carry their values, are known before the const fields
    //     of types that read them are materialized; afterwards they return to their place after the type fields.
    const std::size_t namespaceStateFieldsBegin = staticFields_.size();
    buildNamespaceStateFields(nameLookup, memberModel, namespaceFunctionModel);
    const std::size_t namespaceStateFieldsEnd = staticFields_.size();
    if (!buildStaticFields(nameLookup, memberModel, hirModel, error))
    {
        return false;
    }
    std::rotate(staticFields_.begin() + static_cast<std::ptrdiff_t>(namespaceStateFieldsBegin),
                staticFields_.begin() + static_cast<std::ptrdiff_t>(namespaceStateFieldsEnd), staticFields_.end());
    if (!lowerFieldInitializers(hirModel, error))
    {
        return false;
    }
    interfaceIndexesBuilt_ = false;
    interfaceBindingIndexByImplementingType_.clear();
    interfaceBindingIndexByImplementingType_.resize(nameLookup.namedTypes().size());
    interfaceSlotIndexByMember_.clear();
    std::size_t interfaceBindingCount = 0;
    std::size_t interfaceSlotCount = 0;
    for (const ProjectOopMirDispatchTable& table : dispatchTables_)
    {
        interfaceBindingCount += table.interfaceTables.size();
        for (const ProjectOopMirDispatchTable::InterfaceTable& interfaceTable : table.interfaceTables)
        {
            interfaceSlotCount += interfaceTable.interfaceMemberOrdinals.size();
        }
    }
    interfaceBindings_.reserve(interfaceBindingCount);
    interfaceSlotIndexByMember_.reserve(interfaceSlotCount);
    interfaceIndexesBuilt_ = true;
    MirVerifier verifier(*this);
    if (!verifier.finalize(error))
    {
        return false;
    }

    if (indexes_ != nullptr)
    {
        indexes_->rebuildMirFunctions(functions_, memberModel.members().size(), functionByNamespaceFunction_.size());
        indexes_->rebuildMirLayouts(structLayouts_, classLayouts_, nameLookup.namedTypes().size());
        indexes_->rebuildMirInterfaces(interfaceBindings_);
    }
    built_ = true;
    // NSC305-C04. Persist the built MIR functions (no-op when the cache is disabled).
    storeMirFunctions();
    return true;
}

void ProjectOopMirModel::setPanicProfile(language::PanicProfile profile) noexcept
{
    panicProfile_ = profile;
}

language::PanicProfile ProjectOopMirModel::panicProfile() const noexcept
{
    return panicProfile_;
}

void ProjectOopMirModel::setPanicHandler(std::string handler)
{
    panicHandler_ = std::move(handler);
}

std::string_view ProjectOopMirModel::panicHandler() const noexcept
{
    return panicHandler_;
}

std::string_view ProjectOopMirModel::panicHandlerMangledName() const noexcept
{
    return panicHandlerMangledName_;
}

std::span<const ProjectOopMirFunction> ProjectOopMirModel::functions() const noexcept
{
    return functions_;
}

std::span<const ProjectOopMirFieldInitializer> ProjectOopMirModel::fieldInitializers() const noexcept
{
    return fieldInitializers_;
}

std::span<const ProjectOopMirStaticField> ProjectOopMirModel::staticFields() const noexcept
{
    return staticFields_;
}

std::span<const ProjectOopMirStructLayout> ProjectOopMirModel::structLayouts() const noexcept
{
    return structLayouts_;
}

std::span<const ProjectOopMirClassLayout> ProjectOopMirModel::classLayouts() const noexcept
{
    return classLayouts_;
}

const ProjectOopMirStructLayout* ProjectOopMirModel::structLayoutForType(std::size_t typeOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirStructLayoutForType(typeOrdinal);
    }
    for (const ProjectOopMirStructLayout& layout : structLayouts_)
    {
        if (layout.typeOrdinal == typeOrdinal)
        {
            return &layout;
        }
    }
    return nullptr;
}

const ProjectOopMirStructLayout* ProjectOopMirModel::structLayoutForTypeKey(std::string_view typeKey) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirStructLayoutForTypeKey(typeKey);
    }
    for (const ProjectOopMirStructLayout& layout : structLayouts_)
    {
        if (layout.typeKey == typeKey)
        {
            return &layout;
        }
    }
    return nullptr;
}

const ProjectOopMirClassLayout* ProjectOopMirModel::classLayoutForType(std::size_t typeOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirClassLayoutForType(typeOrdinal);
    }
    for (const ProjectOopMirClassLayout& layout : classLayouts_)
    {
        if (layout.typeOrdinal == typeOrdinal)
        {
            return &layout;
        }
    }
    return nullptr;
}

const ProjectOopMirClassLayout* ProjectOopMirModel::classLayoutForTypeKey(std::string_view typeKey) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirClassLayoutForTypeKey(typeKey);
    }
    for (const ProjectOopMirClassLayout& layout : classLayouts_)
    {
        if (layout.typeKey == typeKey)
        {
            return &layout;
        }
    }
    return nullptr;
}

std::span<const ProjectOopMirDispatchTable> ProjectOopMirModel::dispatchTables() const noexcept
{
    return dispatchTables_;
}

std::span<const ProjectOopMirGenericSpecialization> ProjectOopMirModel::genericSpecializations() const noexcept
{
    return genericSpecializations_;
}

std::span<const ProjectOopMirInterfaceBinding> ProjectOopMirModel::interfaceBindings() const noexcept
{
    return interfaceBindings_;
}

const ProjectOopMirDispatchTable* ProjectOopMirModel::dispatchTableForType(std::size_t typeOrdinal) const noexcept
{
    if (typeOrdinal >= dispatchTableByType_.size() || !dispatchTableByType_[typeOrdinal].has_value())
    {
        return nullptr;
    }
    const std::size_t index = *dispatchTableByType_[typeOrdinal];
    return index < dispatchTables_.size() ? &dispatchTables_[index] : nullptr;
}

const ProjectOopMirInterfaceBinding*
ProjectOopMirModel::interfaceBindingForTypes(std::size_t implementingTypeOrdinal,
                                             std::size_t interfaceTypeOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirInterfaceBindingForTypes(implementingTypeOrdinal, interfaceTypeOrdinal);
    }
    if (interfaceIndexesBuilt_)
    {
        if (implementingTypeOrdinal >= interfaceBindingIndexByImplementingType_.size())
        {
            return nullptr;
        }
        const auto& bindings = interfaceBindingIndexByImplementingType_[implementingTypeOrdinal];
        const auto iterator = bindings.find(interfaceTypeOrdinal);
        return iterator == bindings.end() ? nullptr : &interfaceBindings_[iterator->second];
    }
    const auto found =
        std::find_if(interfaceBindings_.begin(), interfaceBindings_.end(),
                     [implementingTypeOrdinal, interfaceTypeOrdinal](const ProjectOopMirInterfaceBinding& binding)
                     {
                         return binding.implementingTypeOrdinal == implementingTypeOrdinal &&
                                binding.interfaceTypeOrdinal == interfaceTypeOrdinal;
                     });
    return found == interfaceBindings_.end() ? nullptr : &*found;
}

bool ProjectOopMirModel::interfaceSlotForMember(std::size_t interfaceMemberOrdinal,
                                                std::uint64_t& stableInterfaceTypeId, std::size_t& slot) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirInterfaceSlotForMember(interfaceMemberOrdinal, stableInterfaceTypeId, slot);
    }
    if (interfaceIndexesBuilt_)
    {
        const auto iterator = interfaceSlotIndexByMember_.find(interfaceMemberOrdinal);
        if (iterator == interfaceSlotIndexByMember_.end())
        {
            return false;
        }
        stableInterfaceTypeId = iterator->second.first;
        slot = iterator->second.second;
        return true;
    }
    for (const ProjectOopMirInterfaceBinding& binding : interfaceBindings_)
    {
        const auto found = std::find(binding.interfaceMemberOrdinals.begin(), binding.interfaceMemberOrdinals.end(),
                                     interfaceMemberOrdinal);
        if (found == binding.interfaceMemberOrdinals.end())
        {
            continue;
        }
        stableInterfaceTypeId = binding.stableInterfaceTypeId;
        slot = static_cast<std::size_t>(found - binding.interfaceMemberOrdinals.begin());
        return true;
    }
    return false;
}

const ProjectOopMirFunction* ProjectOopMirModel::functionForMember(std::size_t memberOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirFunctionForMember(memberOrdinal);
    }
    if (memberOrdinal >= functionByMember_.size() || !functionByMember_[memberOrdinal].has_value())
    {
        return nullptr;
    }
    return &functions_[*functionByMember_[memberOrdinal]];
}

const ProjectOopMirFunction*
ProjectOopMirModel::functionForNamespaceFunction(std::size_t functionOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirFunctionForNamespaceFunction(functionOrdinal);
    }
    if (functionOrdinal >= functionByNamespaceFunction_.size() ||
        !functionByNamespaceFunction_[functionOrdinal].has_value())
    {
        return nullptr;
    }
    return &functions_[*functionByNamespaceFunction_[functionOrdinal]];
}

const ProjectOopMirFunction* ProjectOopMirModel::functionForMangledName(std::string_view mangledName) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirFunctionForMangledName(mangledName);
    }
    for (const ProjectOopMirFunction& function : functions_)
    {
        if (function.mangledName == mangledName)
        {
            return &function;
        }
    }
    return nullptr;
}

const ProjectOopMirFunction* ProjectOopMirModel::functionForLambda(std::size_t lambdaOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirFunctionForLambda(lambdaOrdinal);
    }
    for (const ProjectOopMirFunction& function : functions_)
    {
        if (function.isLambda && function.lambdaOrdinal == lambdaOrdinal)
        {
            return &function;
        }
    }
    return nullptr;
}

const std::tuple<std::size_t, std::uint64_t, std::string>*
ProjectOopMirModel::asyncFrameLocal(const ProjectOopMirFunction& function, std::size_t localOrdinal) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirAsyncLocalForOrdinal(function, localOrdinal);
    }
    for (const auto& slot : function.asyncFrameLocals)
    {
        if (std::get<0>(slot) == localOrdinal)
        {
            return &slot;
        }
    }
    return nullptr;
}

const std::tuple<std::size_t, std::uint64_t, std::string>*
ProjectOopMirModel::asyncFrameParameter(const ProjectOopMirFunction& function, std::size_t parameterOrdinal,
                                        std::string_view typeKey) const noexcept
{
    if (built_ && indexes_ != nullptr)
    {
        return indexes_->mirAsyncParameterForOrdinal(function, parameterOrdinal, typeKey);
    }
    for (const auto& slot : function.asyncFrameParameters)
    {
        if (std::get<0>(slot) == parameterOrdinal && std::get<2>(slot) == typeKey)
        {
            return &slot;
        }
    }
    return nullptr;
}

const ProjectOopMirFunction*
ProjectOopMirModel::executableEntryPoint(const ProjectNamespaceFunctionModel& namespaceFunctionModel,
                                         bool& ambiguous) const noexcept
{
    ambiguous = false;
    const ProjectOopMirFunction* result = nullptr;
    const auto entryParameters = [](const auto& parameters)
    {
        return parameters.empty() ||
               (parameters.size() == 1 && parameters.front().typeKey == "builtin:string[]" &&
                parameters.front().passKind == ParameterPassKind::Value &&
                parameters.front().ownership == sema::OwnershipKind::None && !parameters.front().isParameterPack);
    };
    for (const ProjectOopMirFunction& function : functions_)
    {
        bool candidate = false;
        bool sourceHasArguments = false;
        if (function.namespaceFunctionOrdinal.has_value())
        {
            if (*function.namespaceFunctionOrdinal >= namespaceFunctionModel.functions().size())
            {
                continue;
            }
            const NamespaceFunctionSymbol& symbol =
                namespaceFunctionModel.functions()[*function.namespaceFunctionOrdinal];
            sourceHasArguments = !symbol.parameters.empty();
            candidate = symbol.name == "Main" && entryParameters(symbol.parameters) &&
                        symbol.declaredTypeKey == "builtin:int" && !symbol.isExternC;
        }
        else if (!function.isLambda && !function.constructor && !function.destructor && memberModel_ != nullptr &&
                 function.memberOrdinal < memberModel_->members().size())
        {
            const ClassMemberSymbol& member = memberModel_->members()[function.memberOrdinal];
            sourceHasArguments = !member.parameters.empty();
            candidate = member.kind == ClassMemberKind::Method && member.name == "Main" && member.isStatic &&
                        entryParameters(member.parameters) && member.declaredTypeKey == "builtin:int";
            // Freeze C-02: `static async int Main()` enters through its synthesized
            // `Main$entry`, never through the future constructor or the poll.
            // Congelamiento C-02: `static async int Main()` entra por su `Main$entry`.
            if (!candidate && member.kind == ClassMemberKind::Method && member.name == "Main" && member.isStatic &&
                member.parameters.empty() && function.mangledName.ends_with("$entry"))
            {
                candidate = true;
            }
        }
        if (candidate && sourceHasArguments)
        {
            candidate = function.parameterTypeKeys.size() == 1 &&
                        function.parameterTypeKeys.front() == "builtin:string[]" &&
                        function.returnTypeKey == "builtin:int";
        }
        if (!candidate)
        {
            continue;
        }
        if (result != nullptr)
        {
            ambiguous = true;
            return nullptr;
        }
        result = &function;
    }
    return result;
}

bool ProjectOopMirModel::isBuilt() const noexcept
{
    return built_;
}

const ObjectFieldLayout* ProjectOopMirModel::fieldLayout(std::size_t memberOrdinal) const noexcept
{
    return objectLayoutModel_ != nullptr ? objectLayoutModel_->fieldLayoutForMember(memberOrdinal) : nullptr;
}

const ObjectAllocationPlan* ProjectOopMirModel::allocationPlan(std::size_t constructionOrdinal) const noexcept
{
    if (objectLayoutModel_ == nullptr)
    {
        return nullptr;
    }
    if (indexes_ != nullptr && indexes_->hasLayoutIndexes())
    {
        return indexes_->allocationPlanForConstruction(constructionOrdinal);
    }
    // The plan vector is NOT indexed by construction ordinal, and treating it as if it were was
    // the bug. buildAllocationPlans() walks every construction but APPENDS a plan only for the
    // ones that actually allocate: it skips an unresolved construction, and -- since C6 -- every
    // STRUCT construction, which has no class layout and needs no plan at all because there is
    // nothing to allocate.
    //
    // So `allocationPlans()[ordinal]` was only correct while every construction produced a plan.
    // One skipped construction shifted every later plan down by one, and from there the lookup
    // either ran off the end -- the reported "Stage 34 cannot find Stage 29 allocation plan", an
    // internal error with no file and no line, which cost nine bisection steps to isolate when it
    // showed up in a 300-line file -- or, in the cases that stayed in range, silently returned
    // SOMEBODY ELSE'S plan and would have allocated a class with the wrong size and alignment.
    // The loud half is what got reported; the silent half is the reason this is worth fixing at
    // the root instead of widening the bounds check.
    //
    // Each plan already records the ordinal it belongs to, so match on it.
    for (const ObjectAllocationPlan& plan : objectLayoutModel_->allocationPlans())
    {
        if (plan.constructionOrdinal == constructionOrdinal)
        {
            return &plan;
        }
    }
    return nullptr;
}

// C2.1 "fixed arrays": the size and alignment of one element, for every element type this
// compiler can put in an array -- managed (heap, length-prefixed) or raw (inline storage, a raw
// pointer). Extracted from an inline lambda in the managed-array case so the raw case asks the
// SAME question the same way; two answers that could disagree about a struct's size would produce
// a GEP stride that does not match the layout the field was given.
std::optional<std::pair<std::uint64_t, std::uint64_t>> ProjectOopMirModel::elementLayout(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr || objectLayoutModel_ == nullptr)
    {
        return std::nullopt;
    }
    // One rule for "how big is one of these", shared with the OOP HIR model's aggregate-element
    // offsets (C7). See ProjectObjectLayoutModel::valueLayoutForTypeKey.
    return objectLayoutModel_->valueLayoutForTypeKey(*nameLookup_, typeKey);
}

} // namespace nativesharp::frontend

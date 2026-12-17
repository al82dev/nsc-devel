#include "HirLoweringSupport.h"

#include "nativesharp/Frontend/ProjectOopHirModel.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <vector>

namespace nativesharp::frontend
{
std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerBlock(const ast::AstNode* block, std::size_t memberOrdinal,
                                                                  std::string& error)
{
    if (block == nullptr || block->kind() != ast::AstNodeKind::BlockStatement)
    {
        error = "Stage 34 OOP HIR requires block statement body";
        return nullptr;
    }

    struct BlockFrame final
    {
        const ast::AstNode* syntax = nullptr;
        std::unique_ptr<ProjectOopHirNode> result;
        std::size_t cleanupDepthAtEntry = 0;
        std::size_t statementIndex = 0;
    };

    const auto makeFrame = [&](const ast::AstNode* syntax)
    {
        BlockFrame frame;
        frame.syntax = syntax;
        frame.result = makeNode(ProjectOopHirNodeKind::Block, syntax, "builtin:void");
        frame.cleanupDepthAtEntry = activeHirCleanupRegions_.size();
        return frame;
    };

    const std::size_t rootCleanupDepth = activeHirCleanupRegions_.size();
    std::vector<BlockFrame> pending;
    pending.push_back(makeFrame(block));
    while (!pending.empty())
    {
        BlockFrame& frame = pending.back();
        if (frame.statementIndex >= frame.syntax->children().size())
        {
            activeHirCleanupRegions_.resize(frame.cleanupDepthAtEntry);
            std::unique_ptr<ProjectOopHirNode> completed = std::move(frame.result);
            pending.pop_back();
            if (pending.empty())
            {
                return completed;
            }
            pending.back().result->children.push_back(std::move(completed));
            continue;
        }

        const ast::AstNode* statement = frame.syntax->children()[frame.statementIndex++];
        if (statement != nullptr && statement->kind() == ast::AstNodeKind::BlockStatement)
        {
            pending.push_back(makeFrame(statement));
            continue;
        }

        std::unique_ptr<ProjectOopHirNode> lowered = lowerStatement(statement, memberOrdinal, error);
        if (lowered == nullptr)
        {
            activeHirCleanupRegions_.resize(rootCleanupDepth);
            return nullptr;
        }
        if (lowered->kind == ProjectOopHirNodeKind::LocalDeclaration && lowered->cleanupRegionOrdinal.has_value())
        {
            activeHirCleanupRegions_.push_back(*lowered->cleanupRegionOrdinal);
        }
        frame.result->children.push_back(std::move(lowered));
    }
    return nullptr;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerImplicitReceiver(const ast::AstNode* receiverSyntax,
                                                                             std::string_view receiverTypeKey,
                                                                             std::string& error)
{
    if (receiverTypeKey.empty())
    {
        error = "Stage 40 receiver has no semantic class/interface/struct type";
        return nullptr;
    }
    if (currentLambda_ != nullptr)
    {
        const std::optional<std::size_t> capture = currentLambdaThisCapture();
        if (!capture.has_value())
        {
            error = "Stage 43 implicit instance receiver has no captured this";
            return nullptr;
        }
        auto node = makeNode(isStructValueType(receiverTypeKey) ? ProjectOopHirNodeKind::ClosureCaptureAddress
                                                                : ProjectOopHirNodeKind::ClosureCaptureValue,
                             receiverSyntax, std::string(receiverTypeKey));
        node->integerValue = *capture;
        return node;
    }
    return makeNode(ProjectOopHirNodeKind::ThisValue, receiverSyntax, std::string(receiverTypeKey));
}

std::optional<std::string> cppInterfacePointerTypeForReceiver(const ProjectMemberModel* memberModel,
                                                              const ProjectNameLookup* nameLookup,
                                                              const ProjectInheritanceModel* inheritanceModel,
                                                              std::string_view receiverTypeKey,
                                                              std::size_t targetMemberOrdinal)
{
    if (memberModel == nullptr || nameLookup == nullptr || targetMemberOrdinal >= memberModel->members().size())
    {
        return std::nullopt;
    }
    const ClassMemberSymbol& member = memberModel->members()[targetMemberOrdinal];
    if (!member.isCppExternal || member.isStatic)
    {
        return std::nullopt;
    }
    if (!receiverTypeKey.starts_with("type:") || receiverTypeKey.ends_with('*'))
    {
        return std::nullopt;
    }
    const auto receiverType = nameLookup->typeOrdinalForIdentity(receiverTypeKey.substr(5));
    if (!receiverType.has_value() || *receiverType == member.declaringTypeOrdinal)
    {
        return std::nullopt;
    }
    std::optional<std::size_t> current = *receiverType;
    while (current.has_value())
    {
        for (const std::size_t ordinal : memberModel->membersOfType(*current))
        {
            if (ordinal >= memberModel->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& field = memberModel->members()[ordinal];
            if (field.kind == ClassMemberKind::Field && field.name == "__nsc_cpp_interface_vptr" &&
                field.cppInterfaceTypeOrdinal == member.declaringTypeOrdinal &&
                member.declaringTypeOrdinal < nameLookup->namedTypes().size())
            {
                return "type:" + nameLookup->namedTypes()[member.declaringTypeOrdinal].identity.key() + "*";
            }
        }
        current = inheritanceModel != nullptr ? inheritanceModel->baseTypeOrdinal(*current) : std::nullopt;
    }
    return std::nullopt;
}

std::unique_ptr<ProjectOopHirNode> wrapCppInterfaceReceiverIfNeeded(const ProjectMemberModel* memberModel,
                                                                    const ProjectNameLookup* nameLookup,
                                                                    const ProjectInheritanceModel* inheritanceModel,
                                                                    std::unique_ptr<ProjectOopHirNode> receiver,
                                                                    std::size_t targetMemberOrdinal)
{
    if (receiver == nullptr)
    {
        return nullptr;
    }
    const std::optional<std::string> pointerType = cppInterfacePointerTypeForReceiver(
        memberModel, nameLookup, inheritanceModel, receiver->typeKey, targetMemberOrdinal);
    if (!pointerType.has_value())
    {
        return receiver;
    }
    auto convert = makeNode(ProjectOopHirNodeKind::Conversion, receiver->syntax, *pointerType);
    convert->children.push_back(std::move(receiver));
    return convert;
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerReceiver(const ast::AstNode* receiverSyntax,
                                                                     std::string_view receiverTypeKey,
                                                                     std::size_t memberOrdinal, std::string& error)
{
    if (receiverSyntax == nullptr || receiverSyntax->kind() == ast::AstNodeKind::BaseExpression)
    {
        return lowerImplicitReceiver(receiverSyntax, receiverTypeKey, error);
    }
    if (receiverTypeKey.empty())
    {
        error = "Stage 40 receiver has no semantic class/interface/struct type";
        return nullptr;
    }
    // Struct instance methods receive the address of existing value storage.  Unlike a class
    // receiver, lowering a struct receiver as a value here would copy it and mutations of `this`
    // would be lost.  Stage 40 therefore requires an addressable receiver and preserves that
    // address explicitly into MIR/LLVM.
    //
    // C6 "struct members": ... and a struct temporary has no address until one is made for it.
    // Before C6 that did not come up much, because a struct expression was almost always a local
    // or a field. Operators change that completely -- `(a + b).x`, `Cross(u, v).z`,
    // `(-v).LengthSquared`, `new Vector3(1,2,3)[0]` are ordinary math, and every one of them
    // reaches a member of a value that lives nowhere. Measured before this: the operator path had
    // no addressability check at all and produced IR the verifier rejected ("GEP base pointer is
    // not a vector", GEPing into a loaded `[12 x i8]`), while the call path reported "temporary
    // struct values are not addressable".
    //
    // So a temporary receiver is MATERIALIZED: given a home, and the member reached through it.
    // Anything that is naturally addressable keeps its own address, unchanged -- this adds a slot
    // only where there was none to begin with.
    if (isStructValueType(receiverTypeKey) && !isNaturallyAddressable(receiverSyntax))
    {
        auto value = lowerExpression(receiverSyntax, memberOrdinal, false, error);
        if (value == nullptr)
        {
            return nullptr;
        }
        auto node = makeNode(ProjectOopHirNodeKind::TemporaryAddress, receiverSyntax, std::string(receiverTypeKey));
        node->elementTypeKey = std::string(receiverTypeKey);
        node->children.push_back(std::move(value));
        return node;
    }
    return lowerExpression(receiverSyntax, memberOrdinal, isStructValueType(receiverTypeKey), error);
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::lowerDefaultArgument(const ast::AstNode* syntax,
                                                                            std::string_view parameterTypeKey,
                                                                            std::string& error)
{
    if (syntax == nullptr)
    {
        error = "NSC-LIMIT-020 selected optional parameter has no default expression";
        return nullptr;
    }
    const std::string target(parameterTypeKey);
    std::vector<const ast::AstNode*> unaryFrames;
    const ast::AstNode* current = syntax;
    while (current != nullptr && current->kind() == ast::AstNodeKind::UnaryExpression)
    {
        unaryFrames.push_back(current);
        current = current->first();
    }
    if (current == nullptr)
    {
        error = "NSC-LIMIT-020 selected optional parameter has no default expression";
        return nullptr;
    }

    std::unique_ptr<ProjectOopHirNode> value;
    switch (current->kind())
    {
    case ast::AstNodeKind::IntegerLiteralExpression:
    case ast::AstNodeKind::CharacterLiteralExpression:
        if (target == "builtin:float" || target == "builtin:double")
        {
            value = makeNode(ProjectOopHirNodeKind::FloatingConstant, current, target);
            value->floatingValue = static_cast<double>(current->integerValue());
        }
        else
        {
            value = makeNode(ProjectOopHirNodeKind::IntegerConstant, current, target);
            value->integerValue = current->integerValue();
        }
        break;
    case ast::AstNodeKind::FloatingLiteralExpression:
        value = makeNode(ProjectOopHirNodeKind::FloatingConstant, current, target);
        value->floatingValue = current->floatingValue();
        break;
    case ast::AstNodeKind::BooleanLiteralExpression:
        value = makeNode(ProjectOopHirNodeKind::BooleanConstant, current, "builtin:bool");
        value->booleanValue = current->tokenKind() == lexer::TokenKind::KwTrue;
        break;
    case ast::AstNodeKind::StringLiteralExpression:
    {
        value = makeNode(ProjectOopHirNodeKind::StringLiteral, current, "string-literal");
        value->stringValue = current->text();
        ProjectImplicitConversion conversion = classifyImplicit("string-literal", target, std::nullopt);
        // SD2: the member model accepted it for a readonly `sbyte*` / `byte*` only (D2). / Solo apuntado const.
        if (!conversion.exists() && (target == "builtin:sbyte*" || target == "builtin:byte*"))
        {
            conversion = ProjectImplicitConversion{ProjectConversionKind::StringLiteralToCharPointer, 4,
                                                   "string-literal", target, std::nullopt};
        }
        if (!conversion.exists())
        {
            error = "NSC-LIMIT-020 string default cannot convert to parameter type '" + target + "'";
            return nullptr;
        }
        if (conversion.kind != ProjectConversionKind::Identity)
        {
            value = wrapImplicitConversion(std::move(value), conversion, current);
        }
        break;
    }
    case ast::AstNodeKind::NullLiteralExpression:
        value = makeNode(ProjectOopHirNodeKind::NullConstant, current, target);
        break;
    case ast::AstNodeKind::MemberExpression:
    {
        // EN: ED1. A constant of the parameter's enum (the member model checked that the default names one):
        //     the same value node a written `E.Member` lowers to, so the call gets the enum value itself.
        const std::optional<std::size_t> enumOrdinal =
            target.starts_with("type:") && nameLookup_ != nullptr
                ? nameLookup_->typeOrdinalForIdentity(std::string_view(target).substr(5))
                : std::nullopt;
        std::optional<std::size_t> constantOrdinal;
        if (enumOrdinal.has_value() && memberModel_ != nullptr)
        {
            for (const std::size_t ordinal : memberModel_->membersOfType(*enumOrdinal))
            {
                if (ordinal < memberModel_->members().size() && memberModel_->members()[ordinal].isEnumConstant &&
                    memberModel_->members()[ordinal].name == current->text())
                {
                    constantOrdinal = ordinal;
                    break;
                }
            }
        }
        if (!constantOrdinal.has_value())
        {
            error = "NSC-LIMIT-020 default argument names no constant of enum '" + target + "'";
            return nullptr;
        }
        value = makeNode(ProjectOopHirNodeKind::StaticFieldValue, current, target);
        value->memberOrdinal = *constantOrdinal;
        break;
    }
    default:
        error = "NSC-LIMIT-020 default argument is not a supported literal constant";
        return nullptr;
    }

    for (auto frame = unaryFrames.rbegin(); frame != unaryFrames.rend(); ++frame)
    {
        auto unary = makeNode(ProjectOopHirNodeKind::Unary, *frame, target);
        unary->operation = (*frame)->tokenKind();
        unary->children.push_back(std::move(value));
        value = std::move(unary);
    }
    return value;
}

std::unique_ptr<ProjectOopHirNode>
ProjectOopHirModel::lowerInstanceFieldInitialization(std::size_t fieldMemberOrdinal,
                                                     std::optional<std::size_t> callerMemberOrdinal, std::string& error)
{
    if (memberModel_ == nullptr || inheritanceModel_ == nullptr || fieldMemberOrdinal >= memberModel_->members().size())
    {
        error = "Stage 37 cannot lower an invalid instance field initializer";
        return nullptr;
    }
    const ClassMemberSymbol& field = memberModel_->members()[fieldMemberOrdinal];
    if (field.kind != ClassMemberKind::Field || field.isStatic || field.syntax == nullptr ||
        field.syntax->first() == nullptr)
    {
        error = "Stage 37 instance initializer helper received a non-instance field";
        return nullptr;
    }

    auto target = makeNode(ProjectOopHirNodeKind::FieldAddress, field.syntax, field.declaredTypeKey);
    target->memberOrdinal = fieldMemberOrdinal;
    target->volatileAccess = field.isVolatile;
    target->children.push_back(makeNode(ProjectOopHirNodeKind::ThisValue, field.syntax,
                                        inheritanceModel_->typeKeyForOrdinal(field.declaringTypeOrdinal)));

    auto value = lowerExpression(field.syntax->first(), callerMemberOrdinal.value_or(fieldMemberOrdinal), false, error);
    if (value == nullptr)
    {
        return nullptr;
    }
    // EN: L-067. `null` for a delegate field (`public QuitFn Quit = null;`) was validated by the semantic analysis,
    //     but the delegate types are not part of the numeric conversion table re-read here: the literal is the
    //     field's null value. / `null` para un campo delegado ya lo valido el analisis: el literal es el nulo del
    //     campo.
    if (field.syntax->first()->kind() == ast::AstNodeKind::NullLiteralExpression)
    {
        value->typeKey = field.declaredTypeKey;
    }
    const ProjectImplicitConversion conversion =
        classifyExpressionConversion(field.syntax->first(), value->typeKey, field.declaredTypeKey);
    if (!conversion.exists())
    {
        error = "Stage 37 field initializer lost its validated implicit conversion";
        return nullptr;
    }
    if (conversion.kind != ProjectConversionKind::Identity)
    {
        value = wrapImplicitConversion(std::move(value), conversion, field.syntax->first());
    }

    // X2-06: a non-trivial C++ record field is constructed in place by its initializer (`new T(...)` or a factory).
    //     / Un campo record C++ no trivial lo construye en su lugar su inicializador.
    // A C++ record only, not a C struct. / Solo un record C++, no un struct C.
    if (isCppNonTrivialRecordTypeKey(field.declaredTypeKey) && value->kind != ProjectOopHirNodeKind::ValueConstruction)
    {
        error = "C++ field '" + field.name +
                "' must be initialized by a construction (new T(...) or a C++ function "
                "returning T), which builds it in place";
        return nullptr;
    }
    auto assignment = makeNode(ProjectOopHirNodeKind::Assignment, field.syntax, field.declaredTypeKey);
    assignment->operation = lexer::TokenKind::Equal;
    assignment->children.push_back(std::move(target));
    assignment->children.push_back(std::move(value));
    return assignment;
}

bool ProjectOopHirModel::isCppNonTrivialRecordTypeKey(std::string_view typeKey) const
{
    if (nameLookup_ == nullptr || !typeKey.starts_with("type:") || typeKey.ends_with('*'))
    {
        return false;
    }
    const auto type = nameLookup_->typeOrdinalForIdentity(typeKey.substr(5));
    const auto* imported = type ? nameLookup_->cppImportedType(*type) : nullptr;
    return imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord &&
           !nameLookup_->cppTrivialValueEligible(*type);
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::cppResultTemporary(std::unique_ptr<ProjectOopHirNode> call,
                                                                          const ast::AstNode* syntax)
{
    const std::string typeKey = call->typeKey;
    auto temporary = makeNode(ProjectOopHirNodeKind::TemporaryAddress, syntax, typeKey);
    temporary->elementTypeKey = typeKey;
    temporary->children.push_back(std::move(call));
    return temporary;
}

bool ProjectOopHirModel::isCppDefaultConstructedField(const ClassMemberSymbol& field) const
{
    if (field.kind != ClassMemberKind::Field || field.isStatic || field.syntax == nullptr ||
        field.syntax->first() != nullptr || nameLookup_ == nullptr)
    {
        return false;
    }
    std::string leafKey = field.declaredTypeKey;
    while (const auto elem = ProjectMemberModel::fixedArrayElementTypeKey(leafKey))
    {
        leafKey = *elem;
    }
    if (!leafKey.starts_with("type:") || leafKey.ends_with('*'))
    {
        return false;
    }
    const auto type = nameLookup_->typeOrdinalForIdentity(std::string_view(leafKey).substr(5));
    // A C++ record only: a C struct field is plain storage. / Solo un record C++: un campo struct C es almacenamiento.
    return type && nameLookup_->cppImportedType(*type) &&
           nameLookup_->cppImportedType(*type)->origin == CppImportedTypeOrigin::CppRecord &&
           !nameLookup_->cppTrivialValueEligible(*type);
}

std::unique_ptr<ProjectOopHirNode> ProjectOopHirModel::cppDefaultFieldConstruction(std::size_t fieldMemberOrdinal,
                                                                                   std::string& error)
{
    const ClassMemberSymbol& field = memberModel_->members()[fieldMemberOrdinal];
    std::string leafKey = field.declaredTypeKey;
    bool isFixedArrayField = false;
    while (const auto elem = ProjectMemberModel::fixedArrayElementTypeKey(leafKey))
    {
        isFixedArrayField = true;
        leafKey = *elem;
    }
    const auto type = nameLookup_->typeOrdinalForIdentity(std::string_view(leafKey).substr(5));
    std::optional<std::size_t> constructor;
    for (const auto ordinal : memberModel_->findMembers(*type, ".ctor"))
    {
        if (ordinal < memberModel_->members().size() && memberModel_->members()[ordinal].isCppExternal &&
            memberModel_->members()[ordinal].parameters.empty() && !memberModel_->members()[ordinal].cppDeleted &&
            memberModel_->members()[ordinal].accessibility == ClassMemberAccessibility::Public)
        {
            constructor = ordinal;
        }
    }
    if (!constructor)
    {
        error = "C++ field '" + field.name + "' of type '" + leafKey.substr(5) +
                "' has no accessible default constructor; give it an initializer (= new T(...))";
        return nullptr;
    }
    auto target = makeNode(ProjectOopHirNodeKind::FieldAddress, field.syntax, field.declaredTypeKey);
    target->memberOrdinal = fieldMemberOrdinal;
    target->children.push_back(makeNode(ProjectOopHirNodeKind::ThisValue, field.syntax,
                                        inheritanceModel_->typeKeyForOrdinal(field.declaringTypeOrdinal)));
    auto construction = makeNode(ProjectOopHirNodeKind::ValueConstruction, field.syntax, field.declaredTypeKey);
    if (isFixedArrayField)
    {
        construction->elementTypeKey = leafKey;
    }
    construction->targetTypeOrdinal = *type;
    construction->memberOrdinal = constructor;
    construction->argumentCount = 0;
    auto assignment = makeNode(ProjectOopHirNodeKind::Assignment, field.syntax, field.declaredTypeKey);
    assignment->operation = lexer::TokenKind::Equal;
    assignment->children.push_back(std::move(target));
    assignment->children.push_back(std::move(construction));
    return assignment;
}

void ProjectOopHirModel::appendInstanceFieldInitializers(std::size_t typeOrdinal,
                                                         std::vector<std::unique_ptr<ProjectOopHirNode>>& output,
                                                         std::string& error,
                                                         std::optional<std::size_t> callerMemberOrdinal)
{
    if (memberModel_ == nullptr)
    {
        error = "Stage 37 instance initializer lowering has no member model";
        return;
    }
    for (const std::size_t memberOrdinal : memberModel_->membersOfType(typeOrdinal))
    {
        if (memberOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& field = memberModel_->members()[memberOrdinal];
        // X2-06: a non-trivial C++ record field without an initializer is constructed by default. / Un campo
        //     record C++ no trivial sin inicializador se construye por defecto.
        if (isCppDefaultConstructedField(field))
        {
            auto construction = cppDefaultFieldConstruction(memberOrdinal, error);
            if (construction == nullptr)
            {
                return;
            }
            output.push_back(std::move(construction));
            continue;
        }
        if (field.kind != ClassMemberKind::Field || field.isStatic || field.syntax == nullptr ||
            field.syntax->first() == nullptr)
        {
            continue;
        }
        auto initializer = lowerInstanceFieldInitialization(memberOrdinal, callerMemberOrdinal, error);
        if (initializer == nullptr)
        {
            return;
        }
        output.push_back(std::move(initializer));
    }
}

std::vector<std::size_t>
ProjectOopHirModel::implicitInitializerTypes(std::size_t targetTypeOrdinal,
                                             std::optional<std::size_t> entryConstructorMemberOrdinal) const
{
    std::vector<std::size_t> reversePath;
    if (inheritanceModel_ == nullptr || memberModel_ == nullptr)
    {
        return reversePath;
    }

    std::optional<std::size_t> stopType;
    if (entryConstructorMemberOrdinal.has_value() && *entryConstructorMemberOrdinal < memberModel_->members().size())
    {
        stopType = memberModel_->members()[*entryConstructorMemberOrdinal].declaringTypeOrdinal;
    }

    std::optional<std::size_t> current = targetTypeOrdinal;
    while (current.has_value() && (!stopType.has_value() || *current != *stopType))
    {
        reversePath.push_back(*current);
        current = inheritanceModel_->baseTypeOrdinal(*current);
    }
    std::reverse(reversePath.begin(), reversePath.end());
    return reversePath;
}
} // namespace nativesharp::frontend

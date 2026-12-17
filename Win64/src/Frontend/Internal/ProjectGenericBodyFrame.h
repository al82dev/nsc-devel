#pragma once

#include "nativesharp/Frontend/ProjectGenericModel.h"

#include <string>

namespace nativesharp::frontend
{
struct ProjectGenericModel::BodyFrame final
{
    ast::AstNode* node;
    std::string namespaceName;
    std::string ownerName;
    GenericLookupScope scope;
};
} // namespace nativesharp::frontend

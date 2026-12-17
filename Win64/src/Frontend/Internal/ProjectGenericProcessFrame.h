#pragma once

#include "nativesharp/Frontend/ProjectGenericModel.h"

#include <string>

namespace nativesharp::frontend
{
struct ProjectGenericModel::ProcessFrame final
{
    ast::AstNode* node;
    std::string namespaceName;
    std::string ownerName;
    GenericLookupScope scope;
    bool insideTemplate;
    std::size_t overloadGroup = 0;
};
} // namespace nativesharp::frontend

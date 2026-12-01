#include "ComparableRecordIndex.h"

#include "ClangSessionSupport.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>

namespace nativesharp::interop::detail
{
// Listens to the AST of the context; false when it has another listener. Called with the mutex held.
bool ComparableRecordIndex::attach(clang::ASTContext& context)
{
    if (context.getASTMutationListener() == this)
    {
        return true;
    }
    if (context.getASTMutationListener() != nullptr)
    {
        return false;
    }
    // A new translation unit (a reparse): the names of the old one may belong to freed declarations.
    context.setASTMutationListener(this);
    context_ = &context;
    specializationNames_.clear();
    recordNames_.clear();
    recordsChanged();
    return true;
}

void ComparableRecordIndex::changed()
{
    ++generation_;
}

void ComparableRecordIndex::recordsChanged()
{
    stale_ = true;
    ++generation_;
}

std::optional<unsigned long long> ComparableRecordIndex::generation(clang::ASTContext& context)
{
    std::lock_guard lock(mutex_);
    if (!attach(context))
    {
        return std::nullopt;
    }
    return generation_.load();
}

std::vector<const clang::RecordDecl*> ComparableRecordIndex::find(clang::ASTContext& context, std::string_view name)
{
    std::lock_guard lock(mutex_);
    if (!attach(context))
    {
        std::set<const clang::TagDecl*> seen;
        std::vector<const clang::RecordDecl*> matches;
        findComparableRecords(*context.getTranslationUnitDecl(), name, seen, matches);
        return matches;
    }
    if (stale_)
    {
        stale_ = false;
        records_.clear();
        std::set<const clang::TagDecl*> seen;
        collect(*context_->getTranslationUnitDecl(), seen);
    }
    const auto found = records_.find(std::string(name));
    if (found == records_.end())
    {
        return {};
    }
    return found->second;
}

void ComparableRecordIndex::CompletedTagDefinition(const clang::TagDecl*)
{
    recordsChanged();
}

void ComparableRecordIndex::AddedVisibleDecl(const clang::DeclContext*, const clang::Decl*)
{
    changed();
}

void ComparableRecordIndex::AddedCXXImplicitMember(const clang::CXXRecordDecl*, const clang::Decl*)
{
    changed();
}

void ComparableRecordIndex::AddedCXXTemplateSpecialization(const clang::ClassTemplateDecl*,
                                                           const clang::ClassTemplateSpecializationDecl*)
{
    recordsChanged();
}

void ComparableRecordIndex::AddedCXXTemplateSpecialization(const clang::VarTemplateDecl*,
                                                           const clang::VarTemplateSpecializationDecl*)
{
    changed();
}

void ComparableRecordIndex::AddedCXXTemplateSpecialization(const clang::FunctionTemplateDecl*,
                                                           const clang::FunctionDecl*)
{
    changed();
}

void ComparableRecordIndex::ResolvedExceptionSpec(const clang::FunctionDecl*)
{
    changed();
}

void ComparableRecordIndex::DeducedReturnType(const clang::FunctionDecl*, clang::QualType)
{
    changed();
}

void ComparableRecordIndex::CompletedImplicitDefinition(const clang::FunctionDecl*)
{
    changed();
}

void ComparableRecordIndex::FunctionDefinitionInstantiated(const clang::FunctionDecl*)
{
    changed();
}

void ComparableRecordIndex::DefaultArgumentInstantiated(const clang::ParmVarDecl*)
{
    changed();
}

const std::optional<std::string>& ComparableRecordIndex::specializationName(
    const clang::ClassTemplateSpecializationDecl& declaration)
{
    const auto found = specializationNames_.find(&declaration);
    if (found != specializationNames_.end())
    {
        return found->second;
    }
    std::optional<std::string> name;
    if (cppSpecializationName(declaration))
    {
        name = cppSpecializationQualifiedName(declaration);
    }
    return specializationNames_.emplace(&declaration, std::move(name)).first->second;
}

const std::string& ComparableRecordIndex::recordName(const clang::RecordDecl& record)
{
    const auto found = recordNames_.find(&record);
    if (found != recordNames_.end())
    {
        return found->second;
    }
    return recordNames_.emplace(&record, record.getQualifiedNameAsString()).first->second;
}

// The same walk as findComparableRecords, for every name at once: a record is found under its qualified name and a
// named specialization under the qualified name of its members, each once and in the order of the walk.
void ComparableRecordIndex::collect(const clang::DeclContext& context, std::set<const clang::TagDecl*>& seen)
{
    for (const auto* declaration : context.decls())
    {
        if (const auto* space = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            if (!space->isAnonymousNamespace())
            {
                collect(*space, seen);
            }
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collect(*linkage, seen);
            continue;
        }
        if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
        {
            for (const auto* specialization : classTemplate->specializations())
            {
                if (!specialization->isCompleteDefinition())
                {
                    continue;
                }
                if (specialization->isInvalidDecl())
                {
                    continue;
                }
                const std::optional<std::string>& name = specializationName(*specialization);
                if (!name)
                {
                    continue;
                }
                if (seen.insert(specialization->getCanonicalDecl()).second)
                {
                    records_[*name].push_back(specialization->getDefinition());
                }
                collect(*specialization, seen);
            }
        }
        const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration);
        if (record == nullptr || record->isImplicit() || record->isDependentContext())
        {
            continue;
        }
        if (llvm::isa<clang::ClassTemplateSpecializationDecl>(record))
        {
            continue;
        }
        if (!seen.insert(record->getCanonicalDecl()).second)
        {
            continue;
        }
        if (const auto* definition = record->getDefinition())
        {
            record = definition;
        }
        if (record->isCompleteDefinition())
        {
            records_[recordName(*record)].push_back(record);
            collect(*record, seen);
        }
    }
}

void findComparableRecords(const clang::DeclContext& context, std::string_view name,
                           std::set<const clang::TagDecl*>& seen,
                           std::vector<const clang::RecordDecl*>& matches)
{
    for (const auto* declaration : context.decls())
    {
        if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            if (!ns->isAnonymousNamespace()) findComparableRecords(*ns, name, seen, matches);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            findComparableRecords(*linkage, name, seen, matches);
            continue;
        }
        // T13-004: a specialization is found by the qualified name Clang gives its members.
        // T13-004: una especializacion se encuentra por el nombre calificado que Clang da a sus miembros.
        if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
            for (const auto* specialization : classTemplate->specializations())
            {
                if (!specialization->isCompleteDefinition() || specialization->isInvalidDecl() ||
                    !cppSpecializationName(*specialization)) continue;
                if (cppSpecializationQualifiedName(*specialization) == name &&
                    seen.insert(specialization->getCanonicalDecl()).second)
                    matches.push_back(specialization->getDefinition());
                // T19-036: the records nested in a named specialization. / Los records anidados en ella.
                findComparableRecords(*specialization, name, seen, matches);
            }
        const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration);
        if (!record || record->isImplicit() || record->isDependentContext() ||
            llvm::isa<clang::ClassTemplateSpecializationDecl>(record) ||
            !seen.insert(record->getCanonicalDecl()).second) continue;
        if (const auto* definition = record->getDefinition()) record = definition;
        if (record->isCompleteDefinition() && record->getQualifiedNameAsString() == name)
            matches.push_back(record);
        if (record->isCompleteDefinition()) findComparableRecords(*record, name, seen, matches);
    }
}
}

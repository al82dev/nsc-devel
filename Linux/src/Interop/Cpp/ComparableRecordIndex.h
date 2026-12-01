#pragma once

#include <clang/AST/ASTMutationListener.h>

#include <atomic>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace clang
{
class ASTContext;
class DeclContext;
class RecordDecl;
class TagDecl;
}

namespace nativesharp::interop::detail
{
// The complete records of a translation unit by the qualified name a session compares them with: records by their
// qualified name, class template specializations at namespace scope by the qualified name Clang gives their members.
// A lookup walks the translation unit once and answers later lookups from the index until Clang completes a record
// or adds a specialization (the index listens to the AST), so a session with large headers does not walk and print
// every declaration again for each record it asks about.
class ComparableRecordIndex final : public clang::ASTMutationListener
{
public:
    std::vector<const clang::RecordDecl*> find(clang::ASTContext& context, std::string_view name);
    // A number that changes whenever Clang changes the AST of the context (instantiates, completes or declares
    // something), so a result computed from the AST can be kept while it stays the same; nullopt when the AST has
    // another listener and changes cannot be observed.
    std::optional<unsigned long long> generation(clang::ASTContext& context);

    void CompletedTagDefinition(const clang::TagDecl* tag) override;
    void AddedVisibleDecl(const clang::DeclContext* context, const clang::Decl* declaration) override;
    void AddedCXXImplicitMember(const clang::CXXRecordDecl* record, const clang::Decl* member) override;
    void AddedCXXTemplateSpecialization(const clang::ClassTemplateDecl* primary,
                                        const clang::ClassTemplateSpecializationDecl* specialization) override;
    void AddedCXXTemplateSpecialization(const clang::VarTemplateDecl* primary,
                                        const clang::VarTemplateSpecializationDecl* specialization) override;
    void AddedCXXTemplateSpecialization(const clang::FunctionTemplateDecl* primary,
                                        const clang::FunctionDecl* specialization) override;
    void ResolvedExceptionSpec(const clang::FunctionDecl* function) override;
    void DeducedReturnType(const clang::FunctionDecl* function, clang::QualType type) override;
    void CompletedImplicitDefinition(const clang::FunctionDecl* function) override;
    void FunctionDefinitionInstantiated(const clang::FunctionDecl* function) override;
    void DefaultArgumentInstantiated(const clang::ParmVarDecl* parameter) override;

private:
    bool attach(clang::ASTContext& context);
    void changed();
    void recordsChanged();
    void collect(const clang::DeclContext& context, std::set<const clang::TagDecl*>& seen);
    const std::optional<std::string>& specializationName(const clang::ClassTemplateSpecializationDecl& declaration);
    const std::string& recordName(const clang::RecordDecl& record);

    std::mutex mutex_;
    std::atomic<bool> stale_ = true;
    std::atomic<unsigned long long> generation_ = 0;
    clang::ASTContext* context_ = nullptr;
    std::unordered_map<std::string, std::vector<const clang::RecordDecl*>> records_;
    std::unordered_map<const clang::Decl*, std::optional<std::string>> specializationNames_;
    std::unordered_map<const clang::Decl*, std::string> recordNames_;
};

// The records of the context named `name`, found by walking it (a context whose AST has another listener).
void findComparableRecords(const clang::DeclContext& context, std::string_view name,
                           std::set<const clang::TagDecl*>& seen, std::vector<const clang::RecordDecl*>& matches);
}

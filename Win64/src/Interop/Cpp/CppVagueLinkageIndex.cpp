#include "CppVagueLinkageIndex.h"

#include "../../Basic/PhaseCounters.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/Mangle.h>
#include <clang/Basic/Diagnostic.h>
#include <llvm/IR/Module.h>

#include <set>

namespace nativesharp::interop
{
namespace
{
enum Part : int
{
    PartVague,
    PartTopLevel,
    PartNamed,
    PartLinkage,
    PartMemberVisit,
    PartMangled,
    PartFunctionTemplates
};
} // namespace

const char* CppVagueLinkageIndex::probe(const clang::ASTContext& context)
{
    return static_cast<const char*>(context.Allocate(1, 1));
}

void CppVagueLinkageIndex::clearParts()
{
    vague_.reset();
    topLevel_.reset();
    named_.reset();
    linkage_.reset();
    memberVisit_.reset();
    mangled_.reset();
    functionTemplates_.reset();
}

bool CppVagueLinkageIndex::refresh(clang::ASTContext& context, std::uint64_t generation)
{
    const char* current = probe(context);
    Key next;
    next.context = &context;
    next.generation = generation;
    next.errors = context.getDiagnostics().getNumErrors();
    next.totalMemory = context.getASTAllocatedMemory();
    next.probe = current;
    const bool same = key_ && key_->context == next.context && key_->generation == next.generation &&
                      key_->errors == next.errors && key_->totalMemory == next.totalMemory && key_->probe != nullptr &&
                      current == key_->probe + 1;
    if (!same)
    {
        clearParts();
        basic::PhaseCounters::add("cpp.vague-index.rebuild");
    }
    else
    {
        basic::PhaseCounters::add("cpp.vague-index.reuse");
    }
    context_ = &context;
    key_ = next;
    return same;
}

void CppVagueLinkageIndex::settleAfterBuild(const char* before, int keptPart)
{
    const char* after = probe(*context_);
    if (after != before + 1)
    {
        // The build itself allocated in the AST (a lazily loaded declaration list): the parts built before it
        // may no longer match, so only the part just built is kept.
        if (keptPart != PartVague)
        {
            vague_.reset();
        }
        if (keptPart != PartTopLevel)
        {
            topLevel_.reset();
        }
        if (keptPart != PartNamed)
        {
            named_.reset();
        }
        if (keptPart != PartLinkage)
        {
            linkage_.reset();
        }
        if (keptPart != PartMemberVisit)
        {
            memberVisit_.reset();
        }
        if (keptPart != PartMangled)
        {
            mangled_.reset();
        }
        if (keptPart != PartFunctionTemplates)
        {
            functionTemplates_.reset();
        }
    }
    if (key_)
    {
        key_->probe = after;
        key_->errors = context_->getDiagnostics().getNumErrors();
        key_->totalMemory = context_->getASTAllocatedMemory();
    }
}

// EN: AB0 S4 (T092). The walk of offerVagueLinkageDefinitions (ClangSession.cpp), moved here unchanged: the same
//     scopes, the same depth limit and the same selection rules, without the declarations the caller already
//     handed to its generator (the caller skips those).
const std::vector<clang::Decl*>& CppVagueLinkageIndex::vagueLinkageDefinitions()
{
    static const std::vector<clang::Decl*> none;
    if (!context_)
    {
        return none;
    }
    if (vague_)
    {
        return *vague_;
    }
    const char* before = probe(*context_);
    std::vector<clang::Decl*> closure;
    std::set<const clang::Decl*> offered;
    const auto offer = [&](const clang::FunctionDecl* function)
    {
        const auto* definition = function ? function->getDefinition() : nullptr;
        if (!definition || !definition->doesThisDeclarationHaveABody() || definition->isDependentContext() ||
            definition->isDeleted() || definition->isInvalidDecl() || definition->hasAttr<clang::DLLImportAttr>() ||
            definition->getTemplatedKind() == clang::FunctionDecl::TK_FunctionTemplate)
        {
            return;
        }
        if ((definition->isInlined() || !definition->isExternallyVisible() || definition->isTemplateInstantiation()) &&
            offered.insert(definition).second)
        {
            closure.push_back(const_cast<clang::FunctionDecl*>(definition));
        }
    };
    // TV1: A static data member of a class template specialization (an implicit instantiation) or
    //     an inline variable that an adapter reaches is offered too; Clang defers it and emits the
    //     definition only when a body uses it, as T15-014 does for the inline definitions.
    const auto offerVariable = [&](const clang::VarDecl* variable)
    {
        if (!variable->isThisDeclarationADefinition() || variable->isTemplated() ||
            variable->getType()->isDependentType() || variable->isInvalidDecl() ||
            variable->hasAttr<clang::DLLImportAttr>() || variable->isLocalVarDeclOrParm())
        {
            return;
        }
        if ((variable->isInline() || variable->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation) &&
            offered.insert(variable).second)
        {
            closure.push_back(const_cast<clang::VarDecl*>(variable));
        }
    };
    std::function<void(const clang::DeclContext&, std::size_t)> walk =
        [&](const clang::DeclContext& scope, std::size_t depth)
    {
        if (depth > 64)
        {
            return;
        }
        for (const auto* declaration : scope.decls())
        {
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
            {
                offer(function);
            }
            else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
            {
                offerVariable(variable);
            }
            else if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
            {
                for (const auto* specialization : functionTemplate->specializations())
                {
                    offer(specialization);
                }
            }
            else if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
            {
                for (const auto* specialization : classTemplate->specializations())
                {
                    if (specialization->hasDefinition())
                    {
                        walk(*specialization, depth + 1);
                    }
                }
            }
            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
                     record && record->hasDefinition() && !record->isDependentContext())
            {
                walk(*record, depth + 1);
            }
            else if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                     llvm::isa<clang::ExportDecl>(declaration))
            {
                walk(*llvm::cast<clang::DeclContext>(declaration), depth + 1);
            }
        }
    };
    basic::PhaseCounters::add("cpp.tu-walk"); // AB0 S0 (T023): one walk over the translation unit.
    walk(*context_->getTranslationUnitDecl(), 0);
    vague_ = std::move(closure);
    settleAfterBuild(before, PartVague);
    return *vague_;
}

const std::vector<clang::Decl*>& CppVagueLinkageIndex::topLevelDeclarations()
{
    static const std::vector<clang::Decl*> none;
    if (!context_)
    {
        return none;
    }
    if (topLevel_)
    {
        return *topLevel_;
    }
    const char* before = probe(*context_);
    std::vector<clang::Decl*> declarations;
    basic::PhaseCounters::add("cpp.tu-walk"); // AB0 S0 (T023): one walk over the translation unit.
    for (auto* declaration : context_->getTranslationUnitDecl()->decls())
    {
        declarations.push_back(declaration);
    }
    topLevel_ = std::move(declarations);
    settleAfterBuild(before, PartTopLevel);
    return *topLevel_;
}

std::span<clang::Decl* const> CppVagueLinkageIndex::topLevelNamed(std::string_view name)
{
    if (!context_)
    {
        return {};
    }
    if (!named_)
    {
        // The named map is derived from the top-level list; both describe the same state.
        const auto& declarations = topLevelDeclarations();
        const char* before = probe(*context_);
        std::unordered_map<std::string, std::vector<clang::Decl*>> byName;
        for (auto* declaration : declarations)
        {
            if (const auto* named = llvm::dyn_cast<clang::NamedDecl>(declaration))
            {
                byName[named->getNameAsString()].push_back(declaration);
            }
        }
        named_ = std::move(byName);
        settleAfterBuild(before, PartNamed);
    }
    const auto found = named_->find(std::string(name));
    if (found == named_->end())
    {
        return {};
    }
    return found->second;
}

const std::vector<CppVagueLinkageIndex::LinkageEntry>& CppVagueLinkageIndex::topLevelAndLinkageFunctions()
{
    static const std::vector<LinkageEntry> none;
    if (!context_)
    {
        return none;
    }
    if (linkage_)
    {
        return *linkage_;
    }
    const char* before = probe(*context_);
    std::vector<LinkageEntry> entries;
    basic::PhaseCounters::add("cpp.tu-walk"); // AB0 S0 (T023): one walk over the translation unit.
    for (auto* declaration : context_->getTranslationUnitDecl()->decls())
    {
        if (llvm::isa<clang::FunctionDecl>(declaration))
        {
            entries.push_back({declaration, false});
        }
        const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration);
        if (!linkage)
        {
            continue;
        }
        for (auto* inner : linkage->decls())
        {
            if (llvm::isa<clang::FunctionDecl>(inner))
            {
                entries.push_back({inner, true});
            }
        }
    }
    linkage_ = std::move(entries);
    settleAfterBuild(before, PartLinkage);
    return *linkage_;
}

const std::vector<const clang::Decl*>& CppVagueLinkageIndex::memberClosureVisitSequence()
{
    static const std::vector<const clang::Decl*> none;
    if (!context_)
    {
        return none;
    }
    if (memberVisit_)
    {
        return *memberVisit_;
    }
    const char* before = probe(*context_);
    std::vector<const clang::Decl*> sequence;
    // The walk of the T15-014 closure in emitCppMemberThunkImpl (ClangSession.cpp), unchanged; `visit` stands for
    // its `offer`.
    const auto visit = [&](const clang::Decl* declaration)
    {
        sequence.push_back(declaration);
    };
    std::function<void(const clang::DeclContext&)> walk = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            visit(declaration);
            if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
            {
                for (const auto* specialization : functionTemplate->specializations())
                {
                    visit(specialization);
                }
            }
            if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
            {
                for (const auto* specialization : classTemplate->specializations())
                {
                    if (specialization->isCompleteDefinition() && !specialization->isInvalidDecl())
                    {
                        walk(*specialization);
                    }
                }
            }
            if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                llvm::isa<clang::ExportDecl>(declaration))
            {
                walk(*llvm::cast<clang::DeclContext>(declaration));
            }
            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
            {
                if (record->isThisDeclarationADefinition() && !record->isDependentContext())
                {
                    walk(*record);
                }
            }
        }
    };
    basic::PhaseCounters::add("cpp.tu-walk"); // AB0 S0 (T023): one walk over the translation unit.
    walk(*context_->getTranslationUnitDecl());
    memberVisit_ = std::move(sequence);
    settleAfterBuild(before, PartMemberVisit);
    return *memberVisit_;
}

// AB0 T201: the X2 walk of emitCppInlineModuleLocked (ClangSession.cpp) without its per-specialization work: the
//     same scopes in the same order, keeping each function template it meets.
const std::vector<const clang::Decl*>& CppVagueLinkageIndex::namespaceFunctionTemplates()
{
    static const std::vector<const clang::Decl*> none;
    if (!context_)
    {
        return none;
    }
    if (functionTemplates_)
    {
        return *functionTemplates_;
    }
    const char* before = probe(*context_);
    std::vector<const clang::Decl*> templates;
    std::function<void(const clang::DeclContext&)> walk = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            if (llvm::isa<clang::FunctionTemplateDecl>(declaration))
            {
                templates.push_back(declaration);
            }
            else if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                     llvm::isa<clang::ExportDecl>(declaration))
            {
                walk(*llvm::cast<clang::DeclContext>(declaration));
            }
        }
    };
    basic::PhaseCounters::add("cpp.tu-walk"); // AB0 S0 (T023): one walk over the translation unit.
    walk(*context_->getTranslationUnitDecl());
    functionTemplates_ = std::move(templates);
    settleAfterBuild(before, PartFunctionTemplates);
    return *functionTemplates_;
}

// AB0 S4b (T101): every mangling of every deferred definition (constructors and destructors have several),
// built once per index state with clang::ASTNameGenerator; the first definition wins a shared name.
clang::Decl* CppVagueLinkageIndex::findByMangledName(std::string_view mangled)
{
    if (!context_)
    {
        return nullptr;
    }
    if (!mangled_)
    {
        const auto& definitions = vagueLinkageDefinitions();
        const char* before = probe(*context_);
        std::unordered_map<std::string, clang::Decl*> byName;
        clang::ASTNameGenerator names(*context_);
        for (auto* definition : definitions)
        {
            auto manglings = names.getAllManglings(definition);
            if (manglings.empty())
            {
                manglings.push_back(names.getName(definition));
            }
            for (auto& name : manglings)
            {
                if (!name.empty())
                {
                    byName.emplace(std::move(name), definition);
                }
            }
        }
        mangled_ = std::move(byName);
        settleAfterBuild(before, PartMangled);
    }
    const auto found = mangled_->find(std::string(mangled));
    return found == mangled_->end() ? nullptr : found->second;
}

// AB0 S4b (T102): the fixed point. Each round emits with a new generator (through `emit`) and looks in the
// module for what it declares and does not define; a deferred definition of this index with that name joins the
// offered set. The loop ends when a round adds nothing, after `maxRounds`, or when `emit` fails.
std::unique_ptr<llvm::Module> CppVagueLinkageIndex::emitReachableFixedPoint(
    std::vector<clang::Decl*> requested,
    const std::function<std::unique_ptr<llvm::Module>(const std::vector<clang::Decl*>&)>& emit, std::size_t maxRounds)
{
    std::set<const clang::Decl*> offered(requested.begin(), requested.end());
    std::unique_ptr<llvm::Module> module;
    for (std::size_t round = 0; round < maxRounds; ++round)
    {
        module = emit(requested);
        if (!module)
        {
            return nullptr;
        }
        basic::PhaseCounters::add("cpp.vague-index.fixed-point-rounds");
        bool added = false;
        const auto consider = [&](llvm::StringRef name)
        {
            if (auto* definition = findByMangledName(std::string_view(name.data(), name.size()));
                definition && offered.insert(definition).second)
            {
                requested.push_back(definition);
                added = true;
            }
        };
        for (const auto& function : *module)
        {
            if (function.isDeclaration() && !function.isIntrinsic())
            {
                consider(function.getName());
            }
        }
        for (const auto& global : module->globals())
        {
            if (global.isDeclaration())
            {
                consider(global.getName());
            }
        }
        if (!added)
        {
            break;
        }
    }
    return module;
}
} // namespace nativesharp::interop

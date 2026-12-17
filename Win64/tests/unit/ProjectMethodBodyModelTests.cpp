#include "nativesharp/AST/AstArena.h"
#include "nativesharp/AST/AstDumper.h"
#include "nativesharp/Diagnostics/Diagnostic.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "nativesharp/Frontend/ProjectMethodBodyModelDumper.h"
#include "nativesharp/Lexer/Lexer.h"
#include "nativesharp/Parser/Parser.h"
#include "nativesharp/Source/SourceManager.h"
#include "../../src/Frontend/Bodies/CppFlexiblePointerAlignment.h"

#include "../support/TestContext.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using nativesharp::diagnostics::DiagnosticId;
using nativesharp::frontend::MethodCallResolutionKind;
using nativesharp::frontend::MethodNameBindingKind;
using nativesharp::frontend::MethodScopeKind;
using nativesharp::frontend::MethodShadowingKind;
using nativesharp::frontend::ProjectCallableAnalysisStatistics;
using nativesharp::frontend::ProjectCompilation;
using nativesharp::tests::TestContext;

void writeFile(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << text;
}

void writeProject(const std::filesystem::path& directory, std::string_view name)
{
    const std::string text = "<Project><PropertyGroup><Name>" + std::string(name) +
                             "</Name></PropertyGroup><ItemGroup><Compile Include=\"**/*.ns\" /></ItemGroup></Project>";
    writeFile(directory / (std::string(name) + ".nsproj"), text);
}

std::size_t diagnosticCount(const ProjectCompilation& compilation, DiagnosticId id)
{
    std::size_t count = 0;
    for (const nativesharp::diagnostics::Diagnostic& diagnostic : compilation.diagnostics().diagnostics())
    {
        if (diagnostic.id() == id)
        {
            ++count;
        }
    }
    return count;
}

bool hasBindingKind(const nativesharp::frontend::ProjectMethodBodyModel& model, MethodNameBindingKind kind,
                    std::string_view name = {})
{
    return std::ranges::any_of(model.nameBindings(),
                               [kind, name](const nativesharp::frontend::MethodNameBinding& binding)
                               {
                                   return binding.kind == kind && (name.empty() || binding.name == name);
                               });
}

bool hasShadowingKind(const nativesharp::frontend::ProjectMethodBodyModel& model, MethodShadowingKind kind)
{
    return std::ranges::any_of(model.shadowingEvents(),
                               [kind](const nativesharp::frontend::MethodShadowingEvent& event)
                               {
                                   return event.kind == kind;
                               });
}

void testPrimaryModel(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "PrimaryModel";
    writeProject(directory, "PrimaryModel");
    writeFile(directory / "A.ns", "namespace Demo;\n"
                                  "public partial class Counter {\n"
                                  "  int Value;\n"
                                  "  public int Add(int delta) { return this.Value + delta; }\n"
                                  "  public float Add(float delta) { return 0.0f; }\n"
                                  "}\n");
    writeFile(directory / "B.ns", "namespace Demo;\n"
                                  "public partial class Counter {\n"
                                  "  public int Run(int Value) {\n"
                                  "    int total = Add(Value);\n"
                                  "    { int Value = 1; total = this.Add(Value); }\n"
                                  "    int answer = Add(total);\n"
                                  "    return answer;\n"
                                  "  }\n"
                                  "}\n");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "PrimaryModel.nsproj", error);
    tests.expect(ok, "primary cross-file method-body model binds successfully"); // 1
    tests.expect(error.empty(), "primary fixture has no project loader error");  // 2
    tests.expect(compilation.nameLookup() != nullptr && compilation.memberModel() != nullptr &&
                     compilation.methodBodyModel() != nullptr,
                 "method-body compilation preserves prerequisite models"); // 3
    if (compilation.methodBodyModel() == nullptr || compilation.memberModel() == nullptr ||
        compilation.nameLookup() == nullptr)
    {
        return;
    }

    const auto& model = *compilation.methodBodyModel();
    tests.expect(model.scopes().size() == 4, "three method roots plus one nested block create four scopes");        // 4
    tests.expect(model.locals().size() == 3, "primary fixture contains three stable local symbols");                // 5
    tests.expect(model.nameBindings().size() == 12, "primary fixture produces deterministic twelve name bindings"); // 6
    tests.expect(model.calls().size() == 3, "primary fixture contains three instance method calls");                // 7
    tests.expect(model.shadowingEvents().size() == 2, "primary fixture records two shadowing events");              // 8
    tests.expect(hasShadowingKind(model, MethodShadowingKind::ParameterShadowsMember),
                 "parameter Value shadows the field Value"); // 9
    tests.expect(hasShadowingKind(model, MethodShadowingKind::LocalShadowsParameter),
                 "nested local Value shadows parameter Value"); // 10
    tests.expect(std::ranges::all_of(model.calls(),
                                     [](const nativesharp::frontend::MethodCallBinding& call)
                                     {
                                         return call.resolution == MethodCallResolutionKind::Resolved &&
                                                call.selectedMemberOrdinal.has_value();
                                     }),
                 "all three calls resolve to a concrete overload"); // 11
    tests.expect(hasBindingKind(model, MethodNameBindingKind::ImplicitMethodGroup, "Add"),
                 "unqualified Add binds as implicit instance method group"); // 12
    tests.expect(hasBindingKind(model, MethodNameBindingKind::ExplicitThisMethodGroup, "Add"),
                 "this.Add binds as explicit-this method group"); // 13

    std::ostringstream dump;
    nativesharp::frontend::ProjectMethodBodyModelDumper().dump(model, *compilation.memberModel(),
                                                               *compilation.nameLookup(), dump);
    tests.expect(dump.str().find("conversion=identity rank=0") != std::string::npos,
                 "method-body dump exposes selected argument conversion facts"); // 14

    tests.expect(!model.expressionTypes().empty(),
                 "primary fixture records expression type bindings"); // 15
    if (!model.expressionTypes().empty())
    {
        const auto& latest = model.expressionTypes().back();
        tests.expect(model.expressionTypeBinding(latest.syntax, latest.methodMemberOrdinal) == &latest,
                     "expression type lookup returns the newest exact callable binding"); // 16
    }
    const auto& latestCall = model.calls().back();
    tests.expect(model.callBinding(latestCall.syntax, latestCall.callerMethodMemberOrdinal) == &latestCall,
                 "call lookup returns the newest exact callable binding"); // 17
    const auto& latestName = model.nameBindings().back();
    tests.expect(model.nameBinding(latestName.syntax, latestName.methodMemberOrdinal) == &latestName,
                 "name lookup returns the newest exact callable binding"); // 18
}

void testScopeRules(TestContext& tests, const std::filesystem::path& root)
{
    {
        const std::filesystem::path directory = root / "NestedShadow";
        writeProject(directory, "NestedShadow");
        writeFile(directory / "Main.ns",
                  "class ScopeBox { int Run(int value) { { int value = 1; return value; } } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "NestedShadow.nsproj", error);
        tests.expect(ok, "nested local may shadow a parameter in a child scope"); // 15
        tests.expect(compilation.methodBodyModel() != nullptr &&
                         hasShadowingKind(*compilation.methodBodyModel(), MethodShadowingKind::LocalShadowsParameter),
                     "nested parameter shadow is recorded explicitly"); // 16
    }

    {
        const std::filesystem::path directory = root / "RootRedeclaration";
        writeProject(directory, "RootRedeclaration");
        writeFile(directory / "Main.ns", "class ScopeBox { int Run(int value) { int value = 1; return value; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "RootRedeclaration.nsproj", error);
        tests.expect(!ok, "outer method block shares root scope with parameters"); // 17
        tests.expect(diagnosticCount(compilation, DiagnosticId::DuplicateSymbol) == 1,
                     "parameter/local same-scope redeclaration emits DuplicateSymbol"); // 18
        tests.expect(diagnosticCount(compilation, DiagnosticId::PreviousDeclaration) == 1,
                     "same-scope redeclaration points to previous parameter"); // 19
    }

    {
        const std::filesystem::path directory = root / "DuplicateLocals";
        writeProject(directory, "DuplicateLocals");
        writeFile(directory / "Main.ns",
                  "class ScopeBox { int Run() { int value = 1; int value = 2; return value; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "DuplicateLocals.nsproj", error);
        tests.expect(!ok, "duplicate locals in one scope are rejected"); // 20
        tests.expect(diagnosticCount(compilation, DiagnosticId::DuplicateSymbol) == 1,
                     "duplicate locals emit one DuplicateSymbol"); // 21
    }

    {
        const std::filesystem::path directory = root / "ForScope";
        writeProject(directory, "ForScope");
        writeFile(directory / "Main.ns",
                  "class ScopeBox { int Run() { for (int i = 0; i < 1; i = i + 1) { int x = i; } return 0; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ForScope.nsproj", error);
        tests.expect(ok, "for initializer and body bind inside dedicated scopes"); // 22
        tests.expect(compilation.methodBodyModel() != nullptr &&
                         std::ranges::any_of(compilation.methodBodyModel()->scopes(),
                                             [](const nativesharp::frontend::MethodScope& scope)
                                             {
                                                 return scope.kind == MethodScopeKind::For;
                                             }),
                     "for statement creates a MethodScopeKind::For scope"); // 23
    }

    {
        const std::filesystem::path directory = root / "ForLifetime";
        writeProject(directory, "ForLifetime");
        writeFile(directory / "Main.ns",
                  "class ScopeBox { int Run() { for (int i = 0; i < 1; i = i + 1) { } return i; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ForLifetime.nsproj", error);
        tests.expect(!ok, "for initializer local is not visible after the for statement"); // 24
        tests.expect(diagnosticCount(compilation, DiagnosticId::UnknownIdentifier) == 1,
                     "use of for local after loop emits UnknownIdentifier"); // 25
    }
}

void testOverloadResolution(TestContext& tests, const std::filesystem::path& root)
{
    {
        const std::filesystem::path directory = root / "PromotionRanking";
        writeProject(directory, "PromotionRanking");
        writeFile(directory / "Main.ns", "class Picker { int Pick(int x) { return x; } int Pick(long x) { return 0; } "
                                         "int Run(char c) { return Pick(c); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "PromotionRanking.nsproj", error);
        tests.expect(ok, "integral promotion overload fixture binds"); // 26
        tests.expect(compilation.methodBodyModel() != nullptr && compilation.methodBodyModel()->calls().size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions.size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions[0].kind ==
                             nativesharp::frontend::ProjectConversionKind::IntegralPromotion,
                     "char chooses Pick(int) by integral-promotion rank"); // 27
    }

    {
        const std::filesystem::path directory = root / "ConstantRanking";
        writeProject(directory, "ConstantRanking");
        writeFile(directory / "Main.ns", "class Picker { int Pick(byte x) { return x; } int Pick(long x) { return 0; } "
                                         "int Run() { return Pick(1); } int RunNegative() { return Pick(-1); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ConstantRanking.nsproj", error);
        tests.expect(ok && compilation.methodBodyModel() != nullptr &&
                         compilation.methodBodyModel()->calls().size() == 2,
                     "constant-integer overload fixture binds positive and negative calls"); // 28
        tests.expect(compilation.methodBodyModel() != nullptr && compilation.methodBodyModel()->calls().size() == 2 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions.size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions[0].kind ==
                             nativesharp::frontend::ProjectConversionKind::ConstantInteger &&
                         compilation.methodBodyModel()->calls()[1].selectedConversions.size() == 1 &&
                         compilation.methodBodyModel()->calls()[1].selectedConversions[0].kind ==
                             nativesharp::frontend::ProjectConversionKind::Numeric,
                     "positive literal narrows when representable while unary-minus call widens to long"); // 29
    }

    {
        const std::filesystem::path directory = root / "SingleAmbiguous";
        writeProject(directory, "SingleAmbiguous");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(long x) { return 1; } int Pick(ulong x) { return 2; } "
                  "int Run(uint x) { return Pick(x); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "SingleAmbiguous.nsproj", error);
        tests.expect(!ok, "equally ranked single-argument overloads are ambiguous"); // 30
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidCall) == 1,
                     "ambiguous overload emits InvalidCall"); // 31
        tests.expect(compilation.methodBodyModel() != nullptr && compilation.methodBodyModel()->calls().size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].resolution == MethodCallResolutionKind::Ambiguous,
                     "ambiguous call remains represented in semantic model"); // 32
    }

    {
        const std::filesystem::path directory = root / "Dominance";
        writeProject(directory, "Dominance");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int a, int b) { return 1; } int Pick(long a, long b) { return 2; } "
                  "int Run(int a, int b) { return Pick(a, b); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "Dominance.nsproj", error);
        tests.expect(ok, "multiargument strict-dominance fixture binds"); // 33
        tests.expect(compilation.methodBodyModel() != nullptr && compilation.methodBodyModel()->calls().size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions.size() == 2 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions[0].rank == 0 &&
                         compilation.methodBodyModel()->calls()[0].selectedConversions[1].rank == 0,
                     "identity/identity candidate dominates numeric/numeric candidate"); // 34
    }

    {
        const std::filesystem::path directory = root / "TradeoffAmbiguous";
        writeProject(directory, "TradeoffAmbiguous");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int a, long b) { return 1; } int Pick(long a, int b) { return 2; } "
                  "int Run(int a, int b) { return Pick(a, b); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "TradeoffAmbiguous.nsproj", error);
        tests.expect(!ok, "crossed per-argument conversion tradeoff remains ambiguous"); // 35
        tests.expect(compilation.methodBodyModel() != nullptr && compilation.methodBodyModel()->calls().size() == 1 &&
                         compilation.methodBodyModel()->calls()[0].resolution == MethodCallResolutionKind::Ambiguous,
                     "dominance algorithm does not sum conversion ranks"); // 36
    }

    {
        const std::filesystem::path directory = root / "NoViable";
        writeProject(directory, "NoViable");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int x) { return x; } int Run() { return Pick(true); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "NoViable.nsproj", error);
        tests.expect(!ok, "call with incompatible argument type is rejected"); // 37
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidConversion) == 1,
                     "matching arity with no viable conversion emits InvalidConversion"); // 38
    }

    {
        const std::filesystem::path directory = root / "InvalidArity";
        writeProject(directory, "InvalidArity");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int x) { return x; } int Run() { return Pick(1, 2); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "InvalidArity.nsproj", error);
        tests.expect(!ok, "call with unsupported arity is rejected"); // 39
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidArgumentCount) == 1,
                     "no matching arity emits InvalidArgumentCount"); // 40
    }
}

void testDiagnosticsAndContexts(TestContext& tests, const std::filesystem::path& root)
{
    {
        const std::filesystem::path directory = root / "ShadowedMethod";
        writeProject(directory, "ShadowedMethod");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int x) { return x; } int Run() { int Pick = 0; return Pick(1); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ShadowedMethod.nsproj", error);
        tests.expect(!ok, "local name shadows method group before call resolution"); // 41
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidCall) == 1,
                     "calling shadowing local emits InvalidCall"); // 42
    }

    {
        const std::filesystem::path directory = root / "InvalidArgumentCascade";
        writeProject(directory, "InvalidArgumentCascade");
        writeFile(directory / "Main.ns",
                  "class Picker { int Pick(int x) { return x; } int Run() { return Pick(Missing); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "InvalidArgumentCascade.nsproj", error);
        tests.expect(!ok, "unknown call argument is rejected"); // 43
        tests.expect(diagnosticCount(compilation, DiagnosticId::UnknownIdentifier) == 1 &&
                         diagnosticCount(compilation, DiagnosticId::InvalidConversion) == 0,
                     "invalid argument suppresses derived overload conversion diagnostic"); // 44
    }

    {
        const std::filesystem::path directory = root / "UnknownCalleeCascade";
        writeProject(directory, "UnknownCalleeCascade");
        writeFile(directory / "Main.ns", "class Picker { int Run() { return Missing(1); } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "UnknownCalleeCascade.nsproj", error);
        tests.expect(!ok, "unknown callee is rejected"); // 45
        tests.expect(diagnosticCount(compilation, DiagnosticId::UnknownIdentifier) == 1 &&
                         diagnosticCount(compilation, DiagnosticId::InvalidCall) == 0,
                     "unknown callee suppresses generic secondary InvalidCall"); // 46
    }

    {
        const std::filesystem::path directory = root / "ValidWidening";
        writeProject(directory, "ValidWidening");
        writeFile(directory / "Main.ns", "class Box { double Run() { int x = 1; double d = x; return d; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ValidWidening.nsproj", error);
        tests.expect(ok, "local initializer and return allow valid numeric widening"); // 47
    }

    {
        const std::filesystem::path directory = root / "InvalidInitializer";
        writeProject(directory, "InvalidInitializer");
        writeFile(directory / "Main.ns", "class Box { float Run() { float x = 1.0; return x; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "InvalidInitializer.nsproj", error);
        tests.expect(!ok, "double literal cannot initialize float implicitly"); // 48
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidConversion) == 1,
                     "invalid local initializer emits InvalidConversion"); // 49
    }

    {
        const std::filesystem::path directory = root / "InvalidCondition";
        writeProject(directory, "InvalidCondition");
        writeFile(directory / "Main.ns", "class Box { int Run() { if (1) { return 1; } return 0; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "InvalidCondition.nsproj", error);
        tests.expect(!ok, "integer condition is rejected in instance method body"); // 50
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidCondition) == 1,
                     "non-bool condition emits InvalidCondition"); // 51
    }

    {
        const std::filesystem::path directory = root / "InvalidReturn";
        writeProject(directory, "InvalidReturn");
        writeFile(directory / "Main.ns", "class Box { float Run() { return 1.0; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "InvalidReturn.nsproj", error);
        tests.expect(!ok, "double return expression cannot implicitly narrow to float"); // 52
        tests.expect(diagnosticCount(compilation, DiagnosticId::InvalidConversion) == 1,
                     "invalid return conversion emits InvalidConversion"); // 53
    }

    {
        const std::filesystem::path directory = root / "ThisBypassesShadowing";
        writeProject(directory, "ThisBypassesShadowing");
        writeFile(directory / "Main.ns",
                  "class Box { int Value; int Run(int Value) { return this.Value + Value; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "ThisBypassesShadowing.nsproj", error);
        tests.expect(
            ok && compilation.methodBodyModel() != nullptr &&
                hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::ExplicitThisField, "Value") &&
                hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::Parameter, "Value"),
            "explicit this.Value bypasses lexical parameter shadowing"); // 54
    }

    {
        const std::filesystem::path directory = root / "NullClassReference";
        writeProject(directory, "NullClassReference");
        writeFile(directory / "Main.ns",
                  "class Node { int Use(Node value) { return 0; } Node Maybe() { Node local = null; "
                  "int ignored = Use(null); return null; } }\n");
        ProjectCompilation compilation;
        std::string error;
        const bool ok = compilation.compileProjectMethodBodies(directory / "NullClassReference.nsproj", error);
        tests.expect(ok,
                     "null converts to class references for local initialization, method arguments, and returns"); // 55
    }
}

void testLongLogicalChains(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "LongLogicalChains";
    writeProject(directory, "LongLogicalChains");

    std::string conjunction = "value";
    std::string disjunction = "value";
    for (std::size_t index = 0; index < 128; ++index)
    {
        conjunction += " && value";
        disjunction += " || value";
    }
    writeFile(directory / "Main.ns", "class Chain { bool All(bool value) { return " + conjunction +
                                         "; } bool Any(bool value) { return " + disjunction + "; } }\n");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "LongLogicalChains.nsproj", error);
    tests.expect(ok && error.empty() && !compilation.diagnostics().hasErrors(),
                 "long logical chains bind without exhausting the host stack");
}

void testDeepNestedValueExpression(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "DeepNestedValueExpression";
    writeProject(directory, "DeepNestedValueExpression");

    std::string expression = "value";
    for (std::size_t index = 0; index < 40; ++index)
    {
        expression = "Permute(" + expression + " + 1.0f)";
    }
    writeFile(directory / "Main.ns", "class NestedValue {\n"
                                     "  static float Permute(float value) { return value; }\n"
                                     "  static float Evaluate(float value) { return " +
                                         expression +
                                         "; }\n"
                                         "}\n");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedValueExpression.nsproj", error);
    tests.expect(ok && error.empty() && !compilation.diagnostics().hasErrors(),
                 "deep nested call and binary expressions bind through the heap-backed worklist");
}

void testDeepNestedBlocks(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 1024;
    const std::filesystem::path directory = root / "DeepNestedBlocks";
    writeProject(directory, "DeepNestedBlocks");

    std::string source = "class DeepBlocks { int Run() { ";
    source.reserve(source.size() + depth * 4U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "{ ";
    }
    source += "int value = 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return 0; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedBlocks.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "1024 nested lexical blocks bind through heap-backed statement frames");
    tests.expect(compilation.methodBodyModel() != nullptr &&
                     compilation.methodBodyModel()->scopes().size() == depth + 1U,
                 "deep lexical traversal preserves every nested block scope");
}

void testDeepElseIfChain(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 512;
    const std::filesystem::path directory = root / "DeepElseIfChain";
    writeProject(directory, "DeepElseIfChain");

    std::string source = "class DeepElseIf { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        if (index != 0)
        {
            source += "else ";
        }
        source += "if (value == " + std::to_string(index) + ") { return value; } ";
    }
    source += "else { return value; } } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepElseIfChain.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "512 else-if branches bind through iterative branch joins");
}

void testDeepNestedControlBodies(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedControlBodies";
    writeProject(directory, "DeepNestedControlBodies");

    std::string source = "class DeepControl { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "if (value >= 0) { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedControlBodies.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested control bodies preserve method-body flow without host-stack failure");
}

void testDeepNestedLoops(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedLoops";
    writeProject(directory, "DeepNestedLoops");

    std::string source = "class DeepLoops { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "while (value > 0) { ";
    }
    source += "value = 0; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedLoops.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested while bodies bind without host-stack failure");
}

void testDeepNestedDoWhileLoops(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 512;
    const std::filesystem::path directory = root / "DeepNestedDoWhileLoops";
    writeProject(directory, "DeepNestedDoWhileLoops");

    std::string source = "class DeepDoWhile { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "do { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} while (false); ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedDoWhileLoops.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "512 nested do-while bodies bind without host-stack failure");
}

void testDeepNestedForLoops(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 128;
    const std::filesystem::path directory = root / "DeepNestedForLoops";
    writeProject(directory, "DeepNestedForLoops");

    std::string source = "class DeepFor { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "for (int counter" + std::to_string(index) + " = 0; counter" + std::to_string(index) +
                  " < 1; counter" + std::to_string(index) + " = counter" + std::to_string(index) + " + 1) { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedForLoops.nsproj", error);
    std::string detail = error;
    if (!compilation.diagnostics().diagnostics().empty())
    {
        detail += compilation.diagnostics().diagnostics().front().message();
    }
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "128 nested for bodies bind without host-stack failure: " + detail);
}

std::string makeDeepMixedR04BSource(std::size_t depth)
{
    std::string source = "class DeepMixed { int Run(int value) { ";
    source.reserve(source.size() + depth * 28U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        switch (index % 4U)
        {
        case 0:
            source += "if (value >= 0) { ";
            break;
        case 1:
            source += "while (value > 0) { ";
            break;
        case 2:
            source += "do { ";
            break;
        default:
            source += "for (;;) { ";
            break;
        }
    }
    source += "value = 0; ";
    for (std::size_t index = depth; index > 0; --index)
    {
        source += (index - 1U) % 4U == 2U ? "} while (false); " : "} ";
    }
    source += "return value; } }\n";
    return source;
}

void testDeepMixedR04BParser(TestContext& tests)
{
    constexpr std::size_t depth = 4096;
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepMixedR04BParser.ns", makeDeepMixedR04BSource(depth));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "4096 mixed if/while/do/for bodies parse through heap-backed continuations");
}

void testMixedR04BAstShape(TestContext& tests)
{
    constexpr std::string_view source = R"ns(
class Shape {
    int Run() {
        if (true) while (false) { }
        else do { for (;;) { } } while (false);
        return 0;
    }
}
)ns";
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("MixedR04BAstShape.ns", std::string(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    std::ostringstream dump;
    nativesharp::ast::AstDumper{}.dump(root, dump);
    const std::string tree = dump.str();
    const std::size_t ifPosition = tree.find("IfStatement");
    const std::size_t whilePosition = tree.find("WhileStatement", ifPosition);
    const std::size_t doPosition = tree.find("DoWhileStatement", whilePosition);
    const std::size_t forPosition = tree.find("ForStatement", doPosition);
    tests.expect(root != nullptr && !diagnostics.hasErrors() && ifPosition < whilePosition &&
                     whilePosition < doPosition && doPosition < forPosition,
                 "mixed embedded if/while/do/for retain their ordered AST node shape");
}

void testDeepMixedR04BControl(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 1024;
    const std::filesystem::path directory = root / "DeepMixedR04BControl";
    writeProject(directory, "DeepMixedR04BControl");
    const std::string source = makeDeepMixedR04BSource(depth);
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepMixedR04BControl.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "1024 mixed if/while/do/for bodies bind without host-stack failure");
}

void testDeepNestedForeachLoops(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedForeachLoops";
    writeProject(directory, "DeepNestedForeachLoops");

    std::string source = "class DeepForeach { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "foreach (int item" + std::to_string(index) + " in 0..1) { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedForeachLoops.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested foreach bodies bind without host-stack failure");
}

void testDeepNestedUsingStatements(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedUsingStatements";
    writeProject(directory, "DeepNestedUsingStatements");

    std::string source = "namespace NativeSharp.Core { public interface IDisposable { void Dispose(); } } "
                         "class Resource : NativeSharp.Core.IDisposable { public void Dispose() { } } "
                         "class DeepUsing { void Run(Resource input) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "using (Resource resource" + std::to_string(index) + " = input) { ";
    }
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "} }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedUsingStatements.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested using bodies bind without host-stack failure");
}

void testDeepNestedSwitchStatements(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedSwitchStatements";
    writeProject(directory, "DeepNestedSwitchStatements");

    std::string source = "class DeepSwitch { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "switch (value) { case 0: ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "break; default: break; } ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedSwitchStatements.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested switch statements bind without host-stack failure");
}

void testDeepNestedSwitchParser(TestContext& tests)
{
    constexpr std::size_t depth = 4096;
    std::string source = "class DeepSwitchParser { int Run(int value) { ";
    source.reserve(source.size() + depth * 54U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "switch (value) { case 0: ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "break; default: break; } ";
    }
    source += "return value; } }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepNestedSwitchParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "4096 nested switch sections parse through heap-backed continuations");
}

void testDeepNestedMatchParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class DeepMatchParser { int Run(int value) { ";
    source.reserve(source.size() + depth * 28U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "match (value) { _ => { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} } ";
    }
    source += "return value; } }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepNestedMatchParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "1024 nested statement match arms parse through heap-backed continuations");
}

void testMatchStatementLoweringShape(TestContext& tests)
{
    const std::string source = R"ns(
class MatchShape {
    int Run(int value) {
        match (value) { A => { First(); }, _ => { Second(); } }
        return value;
    }
}
)ns";
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("MatchStatementShape.ns", source);
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    std::ostringstream dump;
    nativesharp::ast::AstDumper{}.dump(root, dump);
    const std::string tree = dump.str();
    tests.expect(root != nullptr && !diagnostics.hasErrors() && tree.find("$__nsc_match_0") != std::string::npos &&
                     tree.find("match-coverage:v1:A;*") != std::string::npos &&
                     tree.find("First") < tree.find("Second"),
                 "statement match retains temporary, coverage, and source-ordered arm lowering");
}

void testMatchStatementDiagnosticOrder(TestContext& tests)
{
    const std::string source = R"ns(
class MatchDiagnostics {
    int Run(int value) {
        match (value) { _ => { }, A => { } }
        match (value) { }
        match (value) { A => value; }
        return value;
    }
}
)ns";
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("MatchDiagnostics.ns", source);
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    const auto& items = diagnostics.diagnostics();
    tests.expect(root != nullptr && items.size() == 3U &&
                     items[0].message() == "match arm is unreachable after a catch-all wildcard or binding arm" &&
                     items[1].message() == "a match statement requires at least one arm" &&
                     items[2].message() == "a match arm requires a block body",
                 "statement match preserves unreachable, empty, and missing-body diagnostic order");
}

void testDeepNestedTryCatchParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    const auto parses = [](std::string name, std::string source)
    {
        nativesharp::source::SourceManager sources;
        const nativesharp::FileId fileId = sources.addBuffer(std::move(name), std::move(source));
        const nativesharp::source::SourceFile* file = sources.getFile(fileId);
        nativesharp::diagnostics::DiagnosticEngine diagnostics;
        nativesharp::lexer::Lexer lexer(*file, diagnostics);
        const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
        nativesharp::ast::AstArena arena;
        nativesharp::parser::Parser parser(tokens, arena, diagnostics);
        return parser.parseCompilationUnit() != nullptr && !diagnostics.hasErrors();
    };

    std::string tryFinally = "class DeepTryParser { int Run(int value) { ";
    tryFinally.reserve(tryFinally.size() + depth * 20U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        tryFinally += "try { ";
    }
    tryFinally += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        tryFinally += "} finally { } ";
    }
    tryFinally += "return value; } }\n";

    std::string catches = "class DeepCatchParser { int Run(int value) { ";
    catches.reserve(catches.size() + depth * 16U + 64U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        catches += "try { } catch { ";
    }
    catches += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        catches += "} ";
    }
    catches += "return value; } }\n";

    tests.expect(parses("DeepTryParser.ns", std::move(tryFinally)) && parses("DeepCatchParser.ns", std::move(catches)),
                 "1024 nested try/finally and catch bodies parse through heap-backed continuations");
}

void testTryCatchFinallyParserContracts(TestContext& tests)
{
    const std::string source = R"ns(
class TryShape {
    void Run() {
        try { First(); }
        catch (int one) when (one != 0) { Second(); }
        catch { Third(); }
        finally { Fourth(); }
    }
}
)ns";
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("TryShape.ns", source);
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();

    const nativesharp::ast::AstNode* tryNode = nullptr;
    std::vector<const nativesharp::ast::AstNode*> pending{root};
    while (!pending.empty())
    {
        const nativesharp::ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::TryStatement)
        {
            tryNode = node;
            break;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    tests.expect(tryNode != nullptr && tryNode->first() != nullptr && tryNode->second() != nullptr &&
                     tryNode->children().size() == 2U &&
                     tryNode->children()[0]->kind() == nativesharp::ast::AstNodeKind::CatchClause &&
                     tryNode->children()[0]->typeSyntax() != nullptr &&
                     tryNode->children()[0]->typeSyntax()->baseName() == "int" &&
                     tryNode->children()[0]->text() == "one" && tryNode->children()[0]->second() != nullptr &&
                     tryNode->children()[1]->flag() && !diagnostics.hasErrors(),
                 "try migration preserves protected/finally slots, catch order, declaration, filter, and catch-all");

    nativesharp::source::SourceManager invalidSources;
    const nativesharp::FileId invalidId =
        invalidSources.addBuffer("TryMissingHandler.ns", "class Missing { void Run() { try { Work(); } } }");
    const nativesharp::source::SourceFile* invalidFile = invalidSources.getFile(invalidId);
    nativesharp::diagnostics::DiagnosticEngine invalidDiagnostics;
    nativesharp::lexer::Lexer invalidLexer(*invalidFile, invalidDiagnostics);
    const std::vector<nativesharp::lexer::Token> invalidTokens = invalidLexer.lexAll();
    nativesharp::ast::AstArena invalidArena;
    nativesharp::parser::Parser invalidParser(invalidTokens, invalidArena, invalidDiagnostics);
    const nativesharp::ast::AstNode* invalidRoot = invalidParser.parseCompilationUnit();
    const auto& invalidItems = invalidDiagnostics.diagnostics();
    tests.expect(invalidRoot != nullptr && invalidItems.size() == 1U &&
                     invalidItems[0].id() == DiagnosticId::ExpectedToken &&
                     invalidItems[0].message() == "expected 'catch' or 'finally' after try block",
                 "try migration preserves the exact missing-handler diagnostic and recovery");
}

void testDeepNestedUsingParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class Resource { } class DeepUsingParser { void Run(Resource input) { ";
    source.reserve(source.size() + depth * 48U + 32U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "using (Resource item" + std::to_string(index) + " = input) { ";
    }
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "} }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepUsingParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    std::size_t usingCount = 0;
    std::vector<const nativesharp::ast::AstNode*> pending{root};
    while (!pending.empty())
    {
        const nativesharp::ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::UsingStatement)
        {
            ++usingCount;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    tests.expect(root != nullptr && usingCount == depth && !diagnostics.hasErrors(),
                 "1024 nested using bodies preserve every node through heap-backed continuations");
}

void testUsingParserRecoveryContract(TestContext& tests)
{
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer(
        "MalformedUsing.ns", "class MalformedUsing { int Run() { using (int resource Open()) {} return 3; } }");
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    const nativesharp::ast::AstNode* following = nullptr;
    std::vector<const nativesharp::ast::AstNode*> pending{root};
    while (!pending.empty())
    {
        const nativesharp::ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::ReturnStatement)
        {
            following = node;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    tests.expect(root != nullptr && diagnostics.hasErrors() && following != nullptr,
                 "malformed using recovery preserves the following return statement");
}

void testDeepNestedDeferParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class DeepDeferParser { void Run() { ";
    source.reserve(source.size() + depth * 12U + 16U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "defer [] { ";
    }
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "} }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepDeferParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    std::size_t deferCount = 0;
    std::vector<const nativesharp::ast::AstNode*> pending{root};
    while (!pending.empty())
    {
        const nativesharp::ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->auxiliaryText() == "defer-lowered")
        {
            ++deferCount;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    tests.expect(root != nullptr && deferCount == depth && !diagnostics.hasErrors(),
                 "1024 nested defer bodies preserve every lowering through heap-backed continuations");
}

void testDeferParserContracts(TestContext& tests)
{
    const auto parse = [](std::string name, std::string source, nativesharp::source::SourceManager& sources,
                          nativesharp::diagnostics::DiagnosticEngine& diagnostics, nativesharp::ast::AstArena& arena)
    {
        const nativesharp::FileId fileId = sources.addBuffer(std::move(name), std::move(source));
        const nativesharp::source::SourceFile* file = sources.getFile(fileId);
        nativesharp::lexer::Lexer lexer(*file, diagnostics);
        const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
        nativesharp::parser::Parser parser(tokens, arena, diagnostics);
        return parser.parseCompilationUnit();
    };

    nativesharp::source::SourceManager shapeSources;
    nativesharp::diagnostics::DiagnosticEngine shapeDiagnostics;
    nativesharp::ast::AstArena shapeArena;
    const nativesharp::ast::AstNode* shapeRoot = parse("DeferShape.ns",
                                                       "class DeferShape { void Run(int first, int second) { "
                                                       "defer [ref first, move second] { first = second; } Work(); } }",
                                                       shapeSources, shapeDiagnostics, shapeArena);
    const nativesharp::ast::AstNode* lowered = nullptr;
    bool outerMoveCapture = false;
    std::vector<const nativesharp::ast::AstNode*> shapePending{shapeRoot};
    while (!shapePending.empty())
    {
        const nativesharp::ast::AstNode* node = shapePending.back();
        shapePending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->auxiliaryText() == "defer-lowered")
        {
            lowered = node;
        }
        if (node->auxiliaryText() == "local:defer-value-capture" && node->text().starts_with("__nsc_defer_capture_"))
        {
            outerMoveCapture = true;
        }
        shapePending.push_back(node->first());
        shapePending.push_back(node->second());
        shapePending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            shapePending.push_back(child);
        }
    }
    const nativesharp::ast::AstNode* cleanup = lowered != nullptr ? lowered->second() : nullptr;
    const nativesharp::ast::AstNode* boundary =
        cleanup != nullptr && !cleanup->children().empty() ? cleanup->children().back() : nullptr;
    tests.expect(outerMoveCapture && lowered != nullptr && cleanup != nullptr && cleanup->children().size() == 3U &&
                     cleanup->children()[0]->text() == "first" &&
                     cleanup->children()[0]->auxiliaryText() == "local:ref" &&
                     cleanup->children()[1]->text() == "second" &&
                     cleanup->children()[1]->auxiliaryText() == "local:defer-value-capture" && boundary != nullptr &&
                     boundary->text() == "first,second" && !shapeDiagnostics.hasErrors(),
                 "defer migration preserves ref/move captures, source order, and capture boundary");

    nativesharp::source::SourceManager lifoSources;
    nativesharp::diagnostics::DiagnosticEngine lifoDiagnostics;
    nativesharp::ast::AstArena lifoArena;
    const nativesharp::ast::AstNode* lifoRoot = parse("DeferLifo.ns",
                                                      "class DeferLifo { void Run() { defer [] { First(); } "
                                                      "defer [] { Second(); } Work(); } }",
                                                      lifoSources, lifoDiagnostics, lifoArena);
    bool nestedLifo = false;
    std::vector<const nativesharp::ast::AstNode*> lifoPending{lifoRoot};
    while (!lifoPending.empty())
    {
        const nativesharp::ast::AstNode* node = lifoPending.back();
        lifoPending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->auxiliaryText() == "defer-lowered" && node->first() != nullptr &&
            node->first()->children().size() == 1U && node->first()->children()[0]->auxiliaryText() == "defer-lowered")
        {
            const nativesharp::ast::AstNode* inner = node->first()->children()[0];
            nestedLifo = inner->first() != nullptr && inner->first()->children().size() == 1U;
        }
        lifoPending.push_back(node->first());
        lifoPending.push_back(node->second());
        lifoPending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            lifoPending.push_back(child);
        }
    }
    tests.expect(nestedLifo && !lifoDiagnostics.hasErrors(),
                 "consecutive defer statements retain nested protected regions in LIFO order");

    nativesharp::source::SourceManager scopeSources;
    nativesharp::diagnostics::DiagnosticEngine scopeDiagnostics;
    nativesharp::ast::AstArena scopeArena;
    const nativesharp::ast::AstNode* scopeRoot =
        parse("DeferScope.ns", "class DeferScope { void Run() { { defer [] { Inner(); } Work(); } After(); } }",
              scopeSources, scopeDiagnostics, scopeArena);
    bool lexicalBoundary = false;
    std::vector<const nativesharp::ast::AstNode*> scopePending{scopeRoot};
    while (!scopePending.empty())
    {
        const nativesharp::ast::AstNode* node = scopePending.back();
        scopePending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::BlockStatement && node->children().size() == 2U &&
            node->children()[0]->kind() == nativesharp::ast::AstNodeKind::BlockStatement &&
            node->children()[0]->children().size() == 1U &&
            node->children()[0]->children()[0]->auxiliaryText() == "defer-lowered" &&
            node->children()[1]->kind() == nativesharp::ast::AstNodeKind::ExpressionStatement)
        {
            lexicalBoundary = true;
        }
        scopePending.push_back(node->first());
        scopePending.push_back(node->second());
        scopePending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            scopePending.push_back(child);
        }
    }
    tests.expect(lexicalBoundary && !scopeDiagnostics.hasErrors(),
                 "nested defer protects only the statements in its lexical block");

    nativesharp::source::SourceManager recoverySources;
    nativesharp::diagnostics::DiagnosticEngine recoveryDiagnostics;
    nativesharp::ast::AstArena recoveryArena;
    const nativesharp::ast::AstNode* recoveryRoot =
        parse("DeferRecovery.ns", "class DeferRecovery { int Run() { defer [ref] { Cleanup(); } return 7; } }",
              recoverySources, recoveryDiagnostics, recoveryArena);
    bool recoveredReturn = false;
    std::vector<const nativesharp::ast::AstNode*> recoveryPending{recoveryRoot};
    while (!recoveryPending.empty())
    {
        const nativesharp::ast::AstNode* node = recoveryPending.back();
        recoveryPending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::ReturnStatement)
        {
            recoveredReturn = true;
        }
        recoveryPending.push_back(node->first());
        recoveryPending.push_back(node->second());
        recoveryPending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            recoveryPending.push_back(child);
        }
    }
    tests.expect(recoveredReturn && recoveryDiagnostics.hasErrors(),
                 "malformed defer capture preserves the following return and parser progress");
}

void testDeepMixedStructuredForeachParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class DeepMixedParser { void Run() { ";
    source.reserve(source.size() + depth * 30U + 16U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        if ((index & 1U) == 0U)
        {
            source += "if (true) { ";
        }
        else
        {
            source += "foreach (int item" + std::to_string(index) + " in 0..1) { ";
        }
    }
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "} }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepMixedParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "1024 alternating ordinary-if and foreach bodies parse without cross-machine recursion");
}

void testDeepMixedStructuredConditionalPatternParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class DeepConditionalPatternParser { void Run(int source) { ";
    source.reserve(source.size() + depth * 34U + 16U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        if ((index & 1U) == 0U)
        {
            source += "if (true) { ";
        }
        else
        {
            source += "if (let var item" + std::to_string(index) + " = source) { ";
        }
    }
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "} }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepConditionalPatternParser.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "1024 alternating ordinary-if and condition-pattern bodies parse without recursion");
}

void testConditionalPatternParserContracts(TestContext& tests)
{
    const std::string source = R"ns(
class ConditionalPatternShape {
    void Run(int source) {
        if (let var first = source) { Use(first); }
        else if (let var second = source) { Use(second); }
        while (let var current = source) { break; }
        let var final = source else { return; };
    }
}
)ns";
    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("ConditionalPatternShape.ns", source);
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();

    std::size_t conditionalTemporaries = 0;
    std::size_t inlineLetElseBindings = 0;
    std::size_t loweredWhile = 0;
    std::vector<const nativesharp::ast::AstNode*> pending{root};
    while (!pending.empty())
    {
        const nativesharp::ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::VariableDeclarationStatement &&
            node->text().starts_with("$__nsc_conditional_pattern_") && !node->text().ends_with("_matched"))
        {
            ++conditionalTemporaries;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::VariableDeclarationStatement && node->text() == "final")
        {
            ++inlineLetElseBindings;
        }
        if (node->kind() == nativesharp::ast::AstNodeKind::WhileStatement)
        {
            ++loweredWhile;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const nativesharp::ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    tests.expect(root != nullptr && !diagnostics.hasErrors(), "condition-pattern forms parse without diagnostics");
    tests.expect(conditionalTemporaries == 4U, "condition-pattern forms preserve one source temporary per form");
    tests.expect(inlineLetElseBindings == 1U, "condition-pattern let-else preserves its flattened binding");
    tests.expect(loweredWhile == 1U, "condition-pattern while preserves its lowered loop shape");
}

void testDeepLetElseDivergenceParser(TestContext& tests)
{
    constexpr std::size_t depth = 16384;
    std::string source = "class DeepLetElse { void Run(int source) { "
                         "let var value = source else { ";
    source.reserve(source.size() + depth * 36U + 32U);
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "if (true) { ";
    }
    source += "return; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} else { return; } ";
    }
    source += "}; } }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepLetElse.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "16384 nested divergent if branches validate let-else without host recursion");
}

void testDeepMixedAllStructuredStatementsParser(TestContext& tests)
{
    constexpr std::size_t depth = 1024;
    std::string source = "class DeepAllStatements { void Run(int source) { ";
    std::vector<std::string> closers;
    closers.reserve(depth);
    for (std::size_t index = 0; index < depth; ++index)
    {
        switch (index % 8U)
        {
        case 0U:
            source += "if (true) { ";
            closers.emplace_back("} ");
            break;
        case 1U:
            source += "foreach (int item" + std::to_string(index) + " in 0..1) { ";
            closers.emplace_back("} ");
            break;
        case 2U:
            source += "try { ";
            closers.emplace_back("} finally { } ");
            break;
        case 3U:
            source += "using (int resource" + std::to_string(index) + " = source) { ";
            closers.emplace_back("} ");
            break;
        case 4U:
            source += "defer [] { ";
            closers.emplace_back("} ");
            break;
        case 5U:
            source += "switch (source) { default: ";
            closers.emplace_back("break; } ");
            break;
        case 6U:
            source += "match (source) { _ => { ";
            closers.emplace_back("} } ");
            break;
        default:
            source += "while (true) { ";
            closers.emplace_back("} ");
            break;
        }
    }
    for (auto closer = closers.rbegin(); closer != closers.rend(); ++closer)
    {
        source += *closer;
    }
    source += "} }\n";

    nativesharp::source::SourceManager sources;
    const nativesharp::FileId fileId = sources.addBuffer("DeepAllStatements.ns", std::move(source));
    const nativesharp::source::SourceFile* file = sources.getFile(fileId);
    nativesharp::diagnostics::DiagnosticEngine diagnostics;
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    const std::vector<nativesharp::lexer::Token> tokens = lexer.lexAll();
    nativesharp::ast::AstArena arena;
    nativesharp::parser::Parser parser(tokens, arena, diagnostics);
    const nativesharp::ast::AstNode* root = parser.parseCompilationUnit();
    tests.expect(root != nullptr && !diagnostics.hasErrors(),
                 "1024 mixed structured statements share one continuation stack without recursion");
}

void testDeepNestedTryFinallyStatements(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedTryFinallyStatements";
    writeProject(directory, "DeepNestedTryFinallyStatements");

    std::string source = "class DeepTry { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "try { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} finally { } ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedTryFinallyStatements.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested try/finally statements bind without host-stack failure");
}

void testDeepNestedCatchBodies(TestContext& tests, const std::filesystem::path& root)
{
    constexpr std::size_t depth = 256;
    const std::filesystem::path directory = root / "DeepNestedCatchBodies";
    writeProject(directory, "DeepNestedCatchBodies");

    std::string source = "class DeepCatch { int Run(int value) { ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "try { } catch { ";
    }
    source += "value = value + 1; ";
    for (std::size_t index = 0; index < depth; ++index)
    {
        source += "} ";
    }
    source += "return value; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DeepNestedCatchBodies.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "256 nested catch bodies bind without host-stack failure");
}

void testQualifiedStaticTypeRoots(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path alpha = root / "QualifiedAlpha";
    const std::filesystem::path beta = root / "QualifiedBeta";
    const std::filesystem::path app = root / "QualifiedApp";
    writeProject(alpha, "QualifiedAlpha");
    writeProject(beta, "QualifiedBeta");
    writeFile(alpha / "Api.ns", "namespace SharedAlpha {\n"
                                "  public struct Color {\n"
                                "    public static int Number = 7;\n"
                                "    public static int Value() { return 5; }\n"
                                "    public static int Code { get { return 8; } }\n"
                                "  }\n"
                                "  public enum Mode { C = 6 }\n"
                                "}\n");
    writeFile(beta / "Api.ns", "namespace SharedBeta {\n"
                               "  public class Color { public static int Value() { return 6; } }\n"
                               "}\n");
    writeFile(app / "QualifiedApp.nsproj",
              "<Project><PropertyGroup><Name>QualifiedApp</Name></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\" />"
              "<ProjectReference Include=\"../QualifiedAlpha/QualifiedAlpha.nsproj\" />"
              "<ProjectReference Include=\"../QualifiedBeta/QualifiedBeta.nsproj\" />"
              "</ItemGroup></Project>");
    writeFile(app / "Main.ns", "using AlphaColor = SharedAlpha.Color;\n"
                               "using A = SharedAlpha;\n"
                               "namespace QualifiedApp {\n"
                               "  public class Child { public int Value() { return 1; } }\n"
                               "  public class Holder { public Child Child; }\n"
                               "  public class Transform { public int Position; }\n"
                               "  public class Camera {\n"
                               "    public Transform Transform;\n"
                               "    public int Read() { return Transform.Position; }\n"
                               "  }\n"
                               "  public class Program {\n"
                               "    public static int Instance(Holder object) { return object.Child.Value(); }\n"
                               "    public static int Main() {\n"
                               "      return SharedAlpha.Color.Value() + SharedBeta.Color.Value() +\n"
                               "        AlphaColor.Value() + A.Color.Value() + SharedAlpha.Color.Number +\n"
                               "        SharedAlpha.Color.Code + (int)SharedAlpha.Mode.C;\n"
                               "    }\n"
                               "  }\n"
                               "}\n");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectOopMir(app / "QualifiedApp.nsproj", error);
    tests.expect(ok && error.empty() && !compilation.diagnostics().hasErrors(),
                 "qualified types, namespace aliases, and type aliases bind as static receivers");
    tests.expect(
        compilation.methodBodyModel() != nullptr &&
            hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::TypeReference, "SharedAlpha.Color") &&
            hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::TypeReference, "AlphaColor") &&
            hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::TypeReference, "A.Color") &&
            hasBindingKind(*compilation.methodBodyModel(), MethodNameBindingKind::ExplicitObjectMethodGroup, "Value"),
        "qualified static roots do not change an ordinary object.Child.Value() access");

    const std::filesystem::path ambiguous = root / "QualifiedAmbiguous";
    writeFile(ambiguous / "QualifiedAmbiguous.nsproj",
              "<Project><PropertyGroup><Name>QualifiedAmbiguous</Name></PropertyGroup><ItemGroup>"
              "<Compile Include=\"**/*.ns\" />"
              "<ProjectReference Include=\"../QualifiedAlpha/QualifiedAlpha.nsproj\" />"
              "<ProjectReference Include=\"../QualifiedBeta/QualifiedBeta.nsproj\" />"
              "</ItemGroup></Project>");
    writeFile(ambiguous / "Main.ns", "using SharedAlpha; using SharedBeta; namespace QualifiedAmbiguous;\n"
                                     "public class Program { public static int Main() { return Color.Value(); } }\n");

    ProjectCompilation ambiguousCompilation;
    error.clear();
    const bool ambiguousOk =
        ambiguousCompilation.compileProjectMethodBodies(ambiguous / "QualifiedAmbiguous.nsproj", error);
    tests.expect(!ambiguousOk && diagnosticCount(ambiguousCompilation, DiagnosticId::AmbiguousTypeName) == 1 &&
                     diagnosticCount(ambiguousCompilation, DiagnosticId::UnknownIdentifier) == 0,
                 "an unqualified static receiver from two imported namespaces reports deterministic ambiguity");
}

void testDenseOwnershipSnapshots(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "DenseOwnershipSnapshots";
    writeProject(directory, "DenseOwnershipSnapshots");
    writeFile(directory / "Main.ns", "class Flow { int Run(bool condition) { int value = 0; "
                                     "if (condition) { value = 1; } else { value = 2; } return value; } }\n");

    ProjectCompilation compilation;
    std::string error;
    const bool ok = compilation.compileProjectMethodBodies(directory / "DenseOwnershipSnapshots.nsproj", error);
    tests.expect(ok && error.empty() && compilation.methodBodyModel() != nullptr,
                 "branch flow compiles with dense ownership snapshots");
    if (compilation.methodBodyModel() == nullptr)
    {
        return;
    }

    const auto& statistics = compilation.methodBodyModel()->ownershipFlowStatistics();
    tests.expect(statistics.snapshotsCaptured > 0 && statistics.snapshotsRestored > 0 && statistics.joinsComputed > 0 &&
                     statistics.denseLocalSlotsCaptured > 0,
                 "directed branch analysis exercises dense capture, restore and join paths "
                 "(capture=" +
                     std::to_string(statistics.snapshotsCaptured) +
                     ", restore=" + std::to_string(statistics.snapshotsRestored) +
                     ", join=" + std::to_string(statistics.joinsComputed) +
                     ", local-slots=" + std::to_string(statistics.denseLocalSlotsCaptured) + ")");
    tests.expect(statistics.legacyOrdinalHashEntriesCopied == 0, "ownership snapshots copy no ordinal hash entries");
}

std::string dumpMethodBodies(const ProjectCompilation& compilation)
{
    if (compilation.methodBodyModel() == nullptr || compilation.memberModel() == nullptr ||
        compilation.nameLookup() == nullptr)
    {
        return {};
    }
    std::ostringstream output;
    nativesharp::frontend::ProjectMethodBodyModelDumper{}.dump(
        *compilation.methodBodyModel(), *compilation.memberModel(), *compilation.nameLookup(), output);
    return output.str();
}

bool diagnosticsEqual(const ProjectCompilation& left, const ProjectCompilation& right)
{
    const auto& leftItems = left.diagnostics().diagnostics();
    const auto& rightItems = right.diagnostics().diagnostics();
    if (leftItems.size() != rightItems.size())
    {
        return false;
    }
    for (std::size_t index = 0; index < leftItems.size(); ++index)
    {
        if (leftItems[index].id() != rightItems[index].id() ||
            leftItems[index].severity() != rightItems[index].severity() ||
            leftItems[index].location() != rightItems[index].location() ||
            leftItems[index].message() != rightItems[index].message())
        {
            return false;
        }
    }
    return true;
}

bool semanticStatisticsEqual(const ProjectCallableAnalysisStatistics& left,
                             const ProjectCallableAnalysisStatistics& right)
{
    return left.callablesQueued == right.callablesQueued && left.callablesAnalyzed == right.callablesAnalyzed &&
           left.callablesSkipped == right.callablesSkipped && left.callablesReused == right.callablesReused &&
           left.shardsCreated == right.shardsCreated && left.resultsMerged == right.resultsMerged &&
           left.wavesReduced == right.wavesReduced && left.discoveriesPublished == right.discoveriesPublished &&
           left.maximumWaveWidth == right.maximumWaveWidth;
}

std::size_t countWavePhases(const std::vector<std::string>& phases, std::string_view suffix)
{
    return static_cast<std::size_t>(std::ranges::count_if(phases,
                                                          [suffix](const std::string& phase)
                                                          {
                                                              return phase.starts_with("method-bodies-wave-") &&
                                                                     phase.ends_with(suffix);
                                                          }));
}

void testDeterministicCallableWaves(TestContext& tests, const std::filesystem::path& root)
{
    const std::filesystem::path directory = root / "DeterministicCallableWaves";
    writeProject(directory, "DeterministicCallableWaves");
    std::string source = "class Wave { public static int Identity<T>(T value) { return 1; } ";
    for (std::size_t index = 0; index < 24; ++index)
    {
        source += "public static int M" + std::to_string(index) + "() { return Identity<int>(" + std::to_string(index) +
                  "); } ";
    }
    source += "public static int Run() { int total = 0; ";
    for (std::size_t index = 0; index < 24; ++index)
    {
        source += "total = total + M" + std::to_string(index) + "(); ";
    }
    source += "return total; } }\n";
    writeFile(directory / "Main.ns", source);

    ProjectCompilation serial;
    ProjectCompilation dual;
    ProjectCompilation wide;
    serial.setCompilationJobs(1);
    dual.setCompilationJobs(2);
    wide.setCompilationJobs(12);
    std::vector<std::string> dualPhases;
    dual.setPhaseTimingSink(
        [&](std::string_view phase, std::chrono::nanoseconds)
        {
            dualPhases.emplace_back(phase);
        });
    std::string serialError;
    std::string dualError;
    std::string wideError;
    const std::filesystem::path project = directory / "DeterministicCallableWaves.nsproj";
    const bool serialOk = serial.compileProjectMethodBodies(project, serialError);
    const bool dualOk = dual.compileProjectMethodBodies(project, dualError);
    const bool wideOk = wide.compileProjectMethodBodies(project, wideError);

    tests.expect(serialOk && dualOk && wideOk, "j1, j2 and j12 complete the same callable-wave fixture");
    tests.expect(serialError == dualError && dualError == wideError,
                 "j1, j2 and j12 preserve the execution error contract");
    tests.expect(diagnosticsEqual(serial, dual) && diagnosticsEqual(dual, wide),
                 "j1, j2 and j12 preserve exact diagnostics");
    tests.expect(dumpMethodBodies(serial) == dumpMethodBodies(dual) && dumpMethodBodies(dual) == dumpMethodBodies(wide),
                 "j1, j2 and j12 preserve the exact method-body dump");
    if (serial.methodBodyModel() == nullptr || dual.methodBodyModel() == nullptr || wide.methodBodyModel() == nullptr)
    {
        return;
    }
    const auto& serialStats = serial.methodBodyModel()->callableAnalysisStatistics();
    const auto& dualStats = dual.methodBodyModel()->callableAnalysisStatistics();
    const auto& wideStats = wide.methodBodyModel()->callableAnalysisStatistics();
    tests.expect(serialStats.wavesReduced >= 2 && serialStats.resultsMerged == serialStats.shardsCreated,
                 "generic discovery creates complete deterministic waves");
    tests.expect(serialStats.callablesAnalyzed == dualStats.callablesAnalyzed &&
                     dualStats.callablesAnalyzed == wideStats.callablesAnalyzed &&
                     serialStats.resultsMerged == dualStats.resultsMerged &&
                     dualStats.resultsMerged == wideStats.resultsMerged,
                 "parallel job counts preserve analyzed and merged callable cardinality");
    tests.expect(semanticStatisticsEqual(serialStats, dualStats) && semanticStatisticsEqual(dualStats, wideStats),
                 "parallel job counts preserve every semantic analysis counter");
    tests.expect(serialStats.requestedWorkers == 1 && dualStats.requestedWorkers == 2 &&
                     wideStats.requestedWorkers == 12 && serialStats.parallelWaves == 0 &&
                     dualStats.parallelWaves > 0 && wideStats.parallelWaves > 0,
                 "wave topology records the requested job budget and actual parallel waves");
    tests.expect(countWavePhases(dualPhases, "-analysis") == dualStats.wavesReduced &&
                     countWavePhases(dualPhases, "-merge") == dualStats.wavesReduced &&
                     countWavePhases(dualPhases, "-wait") == dualStats.parallelWaves,
                 "timing mode emits analysis, merge and parallel wait telemetry per wave");
}

void testCppFlexiblePointerAlignment(TestContext& tests)
{
    using nativesharp::frontend::method_body_detail::cppFlexiblePointerKnownAlignment;
    using nativesharp::frontend::method_body_detail::cppVolatilePointerArithmeticAlignment;
    tests.expect(cppVolatilePointerArithmeticAlignment(true, 8, "builtin:int") == 4 &&
                     cppVolatilePointerArithmeticAlignment(true, 2, "builtin:int") == 2,
                 "C volatile pointer arithmetic preserves only alignment common to source and stride");
    tests.expect(cppVolatilePointerArithmeticAlignment(false, 8, "builtin:int") == 1 &&
                     cppVolatilePointerArithmeticAlignment(true, 8, "type:unknown") == 1 &&
                     cppVolatilePointerArithmeticAlignment(true, 0, "builtin:int") == 1,
                 "native pointers and unknown C strides retain conservative alignment");
    tests.expect(cppFlexiblePointerKnownAlignment(true, 8, 4, 4) == 4,
                 "aligned receiver and field preserve the proven field alignment");
    tests.expect(cppFlexiblePointerKnownAlignment(true, 1, 4, 4) == 1,
                 "unknown receiver alignment is not strengthened by the field layout");
    tests.expect(cppFlexiblePointerKnownAlignment(true, 8, 8, 4) == 4, "field offset limits pointer alignment");
    tests.expect(cppFlexiblePointerKnownAlignment(true, 8, 4, 0) == 4,
                 "zero offset preserves the receiver alignment up to the field guarantee");
    tests.expect(cppFlexiblePointerKnownAlignment(false, 8, 4, 4) == 1 &&
                     cppFlexiblePointerKnownAlignment(true, 8, std::nullopt, 4) == 1 &&
                     cppFlexiblePointerKnownAlignment(true, 8, 4, std::nullopt) == 1,
                 "unknown field facts and value receivers stay conservatively aligned");
}
} // namespace

int main()
{
    TestContext tests;
    testCppFlexiblePointerAlignment(tests);
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "nativesharp_stage27_project_method_body_tests";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    testPrimaryModel(tests, root);
    testScopeRules(tests, root);
    testOverloadResolution(tests, root);
    testDiagnosticsAndContexts(tests, root);
    testLongLogicalChains(tests, root);
    testDeepNestedValueExpression(tests, root);
    testDeepNestedBlocks(tests, root);
    testDeepElseIfChain(tests, root);
    testDeepNestedControlBodies(tests, root);
    testDeepNestedLoops(tests, root);
    testDeepNestedDoWhileLoops(tests, root);
    testDeepNestedForLoops(tests, root);
    testDeepMixedR04BParser(tests);
    testMixedR04BAstShape(tests);
    testDeepMixedR04BControl(tests, root);
    testDeepNestedForeachLoops(tests, root);
    testDeepNestedUsingStatements(tests, root);
    testDeepNestedSwitchStatements(tests, root);
    testDeepNestedSwitchParser(tests);
    testDeepNestedMatchParser(tests);
    testMatchStatementLoweringShape(tests);
    testMatchStatementDiagnosticOrder(tests);
    testDeepNestedTryCatchParser(tests);
    testTryCatchFinallyParserContracts(tests);
    testDeepNestedUsingParser(tests);
    testUsingParserRecoveryContract(tests);
    testDeepNestedDeferParser(tests);
    testDeferParserContracts(tests);
    testDeepMixedStructuredForeachParser(tests);
    testDeepMixedStructuredConditionalPatternParser(tests);
    testConditionalPatternParserContracts(tests);
    testDeepLetElseDivergenceParser(tests);
    testDeepMixedAllStructuredStatementsParser(tests);
    testDeepNestedTryFinallyStatements(tests, root);
    testDeepNestedCatchBodies(tests, root);
    testQualifiedStaticTypeRoots(tests, root);
    testDenseOwnershipSnapshots(tests, root);
    testDeterministicCallableWaves(tests, root);

    std::filesystem::remove_all(root, error);
    return tests.result();
}

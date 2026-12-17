#include "nativesharp/Interop/CppClangSessionFactory.h"
#include "nativesharp/Interop/CppInteropSession.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include <iostream>
#include <fstream>
#include <memory>
#include <variant>

using namespace nativesharp::interop;

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4)
    {
        return 1;
    }
    CppSessionOptions options;
    options.language = CppLanguageMode::Cpp;
    options.languageStandard = "c++20";
    options.targetTriple = "x86_64-pc-windows-msvc";
    options.driverReferencePath = "clang.exe";
    options.resourceDirectory = argv[1];
    options.workingDirectory = argv[2];
    options.input = CppBufferInput{"record-operations.cpp", R"cpp(
        struct Plain { int x; };
        struct DeletedCopy { DeletedCopy(const DeletedCopy&) = delete; int x; };
        struct Both { Both(Both&) = default; Both(const Both&) = delete; int x; };
        struct Ambiguous { Ambiguous(const Ambiguous&, int = 0); Ambiguous(const Ambiguous&, long = 0); };
        struct PrivateCopy { private: PrivateCopy(const PrivateCopy&) = default; public: int x; };
        struct PrivateDtor { private: ~PrivateDtor() = default; public: int x; };
        struct DeletedDtor { ~DeletedDtor() = delete; int x; };
        struct PrivateDefault { private: PrivateDefault() = default; public: int x; };
        struct DeletedDefault { DeletedDefault() = delete; int x; };
        struct DeletedAssign { int x; DeletedAssign& operator=(const DeletedAssign&) = delete; };
        struct PrivateAssign { int x; private: PrivateAssign& operator=(const PrivateAssign&) = default; };
        struct Incomplete;
        namespace EhProbe { struct Value { int v; }; class Object {}; }
    )cpp"};
    CppSessionOptions noRttiOptions = options;
    noRttiOptions.rtti = false;
    CppSessionOptions noExceptionsOptions = options;
    noExceptionsOptions.exceptions = false;
    CppClangSessionFactory factory;
    auto opened = factory.open(std::move(options), {});
    if (const auto* failure = std::get_if<CppSessionOpenFailure>(&opened))
    {
        std::cerr << "session: " << failure->message << '\n';
        return 2;
    }
    auto session = std::move(std::get<std::unique_ptr<CppInteropSession>>(opened));
    if (!session)
    {
        return 3;
    }
    using Status = CppSpecialMemberSelectionStatus;
    const auto selected = [](const CppSpecialMemberSelection& s, CppAccess access)
    {
        return s.status == Status::Selected && s.access == access && s.isDeleted == false && s.isTrivial == true;
    };
    const auto plain = session->recordValueOperations("Plain");
    if (!plain || !selected(plain->copyFromConst, CppAccess::Public) ||
        !selected(plain->copyFromMutable, CppAccess::Public) || !selected(plain->destructor, CppAccess::Public) ||
        !selected(plain->defaultConstructor, CppAccess::Public) ||
        !selected(plain->assignFromConst, CppAccess::Public) || !selected(plain->assignFromMutable, CppAccess::Public))
    {
        return 4;
    }
    const auto deleted = session->recordValueOperations("DeletedCopy");
    if (!deleted || deleted->copyFromConst.status != Status::MissingOrDeleted ||
        deleted->copyFromConst.isDeleted != true)
    {
        return 5;
    }
    const auto both = session->recordValueOperations("Both");
    if (!both || both->copyFromConst.status != Status::MissingOrDeleted ||
        !selected(both->copyFromMutable, CppAccess::Public))
    {
        return 6;
    }
    const auto ambiguous = session->recordValueOperations("Ambiguous");
    if (!ambiguous || ambiguous->copyFromConst.status != Status::Ambiguous || ambiguous->copyFromConst.access ||
        ambiguous->copyFromConst.isDeleted || ambiguous->copyFromConst.isTrivial)
    {
        return 12;
    }
    const auto privateCopy = session->recordValueOperations("PrivateCopy");
    if (!privateCopy || !selected(privateCopy->copyFromConst, CppAccess::Private))
    {
        return 7;
    }
    const auto privateDtor = session->recordValueOperations("PrivateDtor");
    if (!privateDtor || !selected(privateDtor->destructor, CppAccess::Private))
    {
        return 8;
    }
    const auto deletedDtor = session->recordValueOperations("DeletedDtor");
    if (!deletedDtor || deletedDtor->destructor.status != Status::MissingOrDeleted ||
        deletedDtor->destructor.isDeleted != true)
    {
        return 9;
    }
    const auto privateDefault = session->recordValueOperations("PrivateDefault");
    if (!privateDefault || !selected(privateDefault->defaultConstructor, CppAccess::Private))
    {
        return 15;
    }
    const auto deletedDefault = session->recordValueOperations("DeletedDefault");
    if (!deletedDefault || deletedDefault->defaultConstructor.status != Status::MissingOrDeleted ||
        deletedDefault->defaultConstructor.isDeleted != true)
    {
        return 16;
    }
    const auto deletedAssign = session->recordValueOperations("DeletedAssign");
    if (!deletedAssign || deletedAssign->assignFromConst.status != Status::MissingOrDeleted ||
        deletedAssign->assignFromConst.isDeleted != true)
    {
        return 17;
    }
    const auto privateAssign = session->recordValueOperations("PrivateAssign");
    if (!privateAssign || !selected(privateAssign->assignFromConst, CppAccess::Private))
    {
        return 18;
    }
    if (session->recordValueOperations("Incomplete") || session->recordValueOperations("Missing"))
    {
        return 10;
    }
    const auto records = session->recordsSnapshot();
    std::string valueUsr;
    std::string objectUsr;
    std::string incompleteUsr;
    if (!records)
    {
        return 19;
    }
    for (const auto& record : *records)
    {
        if (!record.clangUsr)
        {
            continue;
        }
        if (record.qualifiedName == "EhProbe::Value")
        {
            valueUsr = *record.clangUsr;
        }
        if (record.qualifiedName == "EhProbe::Object")
        {
            objectUsr = *record.clangUsr;
        }
        if (record.qualifiedName == "Incomplete")
        {
            incompleteUsr = *record.clangUsr;
        }
    }
    if (valueUsr.empty() || objectUsr.empty() || incompleteUsr.empty())
    {
        return 19;
    }
    const auto value = session->cppExceptionTypeDescriptor(valueUsr);
    const auto object = session->cppExceptionTypeDescriptor(objectUsr);
    if (!value || *value != "??_R0?AUValue@EhProbe@@@8" || !object || *object != "??_R0?AVObject@EhProbe@@@8" ||
        session->cppExceptionTypeDescriptor(incompleteUsr) || session->cppExceptionTypeDescriptor("missing-usr"))
    {
        return 20;
    }
    const auto anchor = cppExceptionDescriptorThunkSymbol(valueUsr);
    std::vector<std::string> emitted;
    const auto modules = session->emitCppMemberThunkIR({anchor}, emitted);
    if (emitted.size() != 1 || emitted.front() != anchor || modules.empty())
    {
        return 21;
    }
    bool descriptorEmitted = false;
    for (const auto& module : modules)
    {
        if (module.find(*value) != std::string::npos &&
            module.find("@" + anchor + " = weak_odr alias") != std::string::npos &&
            module.find("define weak_odr dso_local void @" + anchor + "(") == std::string::npos)
        {
            descriptorEmitted = true;
        }
    }
    if (!descriptorEmitted)
    {
        return 22;
    }
    if (argc == 4)
    {
        std::ofstream output(argv[3], std::ios::binary);
        if (!output || !(output << modules.front()))
        {
            return 27;
        }
    }
    if (!session->close().succeeded || session->recordValueOperations("Plain") ||
        session->cppExceptionTypeDescriptor(valueUsr))
    {
        return 11;
    }
    auto noRttiOpened = factory.open(std::move(noRttiOptions), {});
    if (!std::holds_alternative<std::unique_ptr<CppInteropSession>>(noRttiOpened))
    {
        return 23;
    }
    auto noRttiSession = std::move(std::get<std::unique_ptr<CppInteropSession>>(noRttiOpened));
    if (!noRttiSession)
    {
        return 23;
    }
    std::vector<std::string> noRttiEmitted;
    const auto noRttiModules = noRttiSession->emitCppMemberThunkIR({anchor}, noRttiEmitted);
    if (noRttiEmitted.size() != 1 || noRttiModules.empty() || noRttiModules.front().find(*value) == std::string::npos ||
        !noRttiSession->close().succeeded)
    {
        return 24;
    }
    auto noExceptionsOpened = factory.open(std::move(noExceptionsOptions), {});
    if (!std::holds_alternative<std::unique_ptr<CppInteropSession>>(noExceptionsOpened))
    {
        return 25;
    }
    auto noExceptionsSession = std::move(std::get<std::unique_ptr<CppInteropSession>>(noExceptionsOpened));
    if (!noExceptionsSession)
    {
        return 25;
    }
    std::vector<std::string> noExceptionsEmitted;
    const auto noExceptionsModules = noExceptionsSession->emitCppMemberThunkIR({anchor}, noExceptionsEmitted);
    const auto failures = noExceptionsSession->cppInstantiationFailures();
    bool foundFailure = false;
    for (const auto& failure : failures)
    {
        if (failure.symbol == anchor && !failure.diagnostics.empty())
        {
            foundFailure = true;
        }
    }
    if (!noExceptionsModules.empty() || !noExceptionsEmitted.empty() || !foundFailure ||
        !noExceptionsSession->close().succeeded)
    {
        return 26;
    }
    CppSessionOptions cOptions;
    cOptions.language = CppLanguageMode::C;
    cOptions.languageStandard = "c11";
    cOptions.targetTriple = "x86_64-pc-windows-msvc";
    cOptions.driverReferencePath = "clang.exe";
    cOptions.resourceDirectory = argv[1];
    cOptions.workingDirectory = argv[2];
    cOptions.input = CppBufferInput{"record-operations.c", "struct Plain { int x; };"};
    auto cOpened = factory.open(std::move(cOptions), {});
    if (!std::holds_alternative<std::unique_ptr<CppInteropSession>>(cOpened))
    {
        return 13;
    }
    auto cSession = std::move(std::get<std::unique_ptr<CppInteropSession>>(cOpened));
    if (!cSession || cSession->recordValueOperations("Plain") || !cSession->close().succeeded)
    {
        return 14;
    }
    return 0;
}

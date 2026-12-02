#include "nativesharp/Frontend/FrontendCompilation.h"
#include "nativesharp/Platform/Linux/LLVM/ElfObjectVerifier.h"
#include "nativesharp/LLVM/LlvmLowerer.h"
#include "nativesharp/LLVM/LlvmModule.h"
#include "nativesharp/LLVM/LlvmTargetMachine.h"
#include "nativesharp/Passes/OptimizationModule.h"
#include "nativesharp/Sema/SemanticAnalyzer.h"

#include "../support/TestContext.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

namespace
{
using nativesharp::frontend::FrontendCompilation;
using nativesharp::llvm_backend::ElfObjectVerifier;
using nativesharp::llvm_backend::LlvmCodeGenFileType;
using nativesharp::llvm_backend::LlvmLowerer;
using nativesharp::llvm_backend::LlvmModule;
using nativesharp::llvm_backend::LlvmTargetMachine;

std::unique_ptr<LlvmModule> compileAndLower(
    std::string_view source,
    FrontendCompilation& compilation,
    std::unique_ptr<LlvmLowerer>& lowerer)
{
    if (!compilation.compileBuffer(
            std::filesystem::path("llvm_codegen_test.ns"),
            std::string(source),
            false))
    {
        return nullptr;
    }
    if (compilation.semanticAnalyzer() == nullptr || compilation.optimizationModule() == nullptr)
    {
        return nullptr;
    }

    lowerer = std::make_unique<LlvmLowerer>(compilation.semanticAnalyzer()->globalSymbols());
    return lowerer->lower(compilation.optimizationModule());
}

std::string readText(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(stream),
        std::istreambuf_iterator<char>());
}

void writeBytes(const std::filesystem::path& path, const std::string& bytes)
{
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
}

int main()
{
    using nativesharp::tests::TestContext;
    TestContext tests;

    std::string targetError;
    std::unique_ptr<LlvmTargetMachine> targetMachine = LlvmTargetMachine::createDefaultX64(targetError);
    tests.expect(targetMachine != nullptr, "x86-64 Linux LLVM target machine is available");
    tests.expect(targetError.empty(), "target-machine creation keeps the diagnostic empty on success");
    if (targetMachine != nullptr)
    {
        tests.expect(targetMachine->triple() == "x86_64-unknown-linux-gnu",
            "target machine uses the NativeSharp x86-64 Linux triple");
        tests.expect(targetMachine->dataLayout().find("e-m:e") == 0,
            "target-machine data layout reports little-endian ELF mangling");
        tests.expect(targetMachine->dataLayout().find("i64:64") != std::string::npos,
            "target-machine data layout keeps 64-bit integer alignment");
    }

    FrontendCompilation compilation;
    std::unique_ptr<LlvmLowerer> lowerer;
    std::unique_ptr<LlvmModule> module = compileAndLower(
        "int Add(int a, int b) { return a + b; } int Main() { return Add(20, 22); }",
        compilation,
        lowerer);
    tests.expect(module != nullptr, "code-generation fixture lowers to verified LLVM input");

    const std::filesystem::path objectPath =
        std::filesystem::temp_directory_path() / "nativesharp_codegen_test.obj";
    const std::filesystem::path assemblyPath =
        std::filesystem::temp_directory_path() / "nativesharp_codegen_test.asm";
    std::error_code cleanupError;
    std::filesystem::remove(objectPath, cleanupError);
    std::filesystem::remove(assemblyPath, cleanupError);

    if (targetMachine != nullptr && module != nullptr)
    {
        std::string emissionError;
        tests.expect(targetMachine->emit(*module, objectPath, LlvmCodeGenFileType::Object, emissionError),
            "TargetMachine emits an ELF object file");
        tests.expect(emissionError.empty(), "successful object emission keeps diagnostic empty");
        tests.expect(std::filesystem::exists(objectPath) && std::filesystem::file_size(objectPath) > 64,
            "emitted object exists and is larger than an ELF file header");

        ElfObjectVerifier verifier;
        tests.expect(verifier.verify(objectPath), "NativeSharp ELF verifier accepts emitted object");
        tests.expect(verifier.info().machine == 62,
            "emitted ELF object declares EM_X86_64");
        tests.expect(verifier.info().sectionCount > 0, "emitted ELF object contains sections");
        // Linux: removed the check that a COFF object has no PE optional header; ELF has none, and the ELF
        // verifier above already accepts only a relocatable (ET_REL) object.

        emissionError.clear();
        tests.expect(targetMachine->emit(*module, assemblyPath, LlvmCodeGenFileType::Assembly, emissionError),
            "TargetMachine emits textual x86-64 assembly");
        tests.expect(emissionError.empty(), "successful assembly emission keeps diagnostic empty");
        const std::string assembly = readText(assemblyPath);
        tests.expect(assembly.find("\t.text") != std::string::npos,
            "assembly output contains a text section");
        tests.expect(assembly.find("Main:") != std::string::npos,
            "assembly output contains the NativeSharp Main symbol");
        tests.expect(assembly.find("Add:") != std::string::npos,
            "assembly output contains the NativeSharp Add symbol");
        tests.expect(assembly.find("retq") != std::string::npos,
            "assembly output contains x86-64 return instructions");

        const std::filesystem::path missingDirectory =
            std::filesystem::temp_directory_path() / "nativesharp_missing_codegen_dir" / "bad.obj";
        std::filesystem::remove_all(missingDirectory.parent_path(), cleanupError);
        emissionError.clear();
        tests.expect(!targetMachine->emit(*module, missingDirectory, LlvmCodeGenFileType::Object, emissionError),
            "object emission rejects an output path inside a missing directory");
        tests.expect(!emissionError.empty(), "failed target emission reports an LLVM diagnostic");
    }

    {
        ElfObjectVerifier verifier;
        const std::filesystem::path tinyPath =
            std::filesystem::temp_directory_path() / "nativesharp_tiny_codegen_test.obj";
        writeBytes(tinyPath, "tiny");
        tests.expect(!verifier.verify(tinyPath), "ELF verifier rejects a truncated object");
        tests.expect(verifier.error().find("smaller than its header") != std::string::npos,
            "truncated-object rejection identifies the missing ELF header");
        std::filesystem::remove(tinyPath, cleanupError);
    }

    {
        ElfObjectVerifier verifier;
        const std::filesystem::path wrongMachinePath =
            std::filesystem::temp_directory_path() / "nativesharp_wrong_machine.obj";
        // A 64-bit little-endian relocatable ELF header whose machine is i386 (3), not x86-64 (62).
        std::string header(64, '\0');
        header[0] = static_cast<char>(0x7f);
        header[1] = 'E';
        header[2] = 'L';
        header[3] = 'F';
        header[4] = static_cast<char>(2);
        header[5] = static_cast<char>(1);
        header[6] = static_cast<char>(1);
        header[16] = static_cast<char>(1);
        header[18] = static_cast<char>(3);
        writeBytes(wrongMachinePath, header);
        tests.expect(!verifier.verify(wrongMachinePath), "ELF verifier rejects a non-x86-64 machine type");
        tests.expect(verifier.error().find("x86-64") != std::string::npos,
            "wrong-machine rejection names the required architecture");
        std::filesystem::remove(wrongMachinePath, cleanupError);
    }

    std::filesystem::remove(objectPath, cleanupError);
    std::filesystem::remove(assemblyPath, cleanupError);

    return tests.result();
}

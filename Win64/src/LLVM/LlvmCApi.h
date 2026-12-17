#pragma once

#include "LLVMTailCallKind.h"
#include "LLVMModuleFlagBehavior.h"
#include "LLVMDWARFSourceLanguage.h"
#include "LLVMDWARFEmissionKind.h"
#include "LLVMChecksumKind.h"
#include "LLVMDIFlags.h"
#include "LLVMIntPredicate.h"
#include "LLVMRealPredicate.h"
#include "LLVMDenormalModeKind.h"
#include "LLVMAtomicRMWBinOp.h"
#include "LLVMAtomicOrdering.h"
#include "LLVMCodeGenOptLevel.h"
#include "LLVMRelocMode.h"
#include "LLVMCodeModel.h"
#include "LLVMCodeGenFileType.h"
#include "LLVMVerifierFailureAction.h"
#include "LLVMLinkage.h"
#include "LLVMComdatSelectionKind.h"
#include "LLVMInlineAsmDialect.h"
#include "LLVMFastMathFlags.h"
#include "LLVMTypeKind.h"

#include <cstddef>
#include <cstdint>

namespace nativesharp::llvm_api
{
extern "C"
{
    struct LLVMOpaqueContext;
    struct LLVMOpaqueModule;
    struct LLVMOpaqueMemoryBuffer;
    struct LLVMOpaqueType;
    struct LLVMOpaqueValue;
    struct LLVMOpaqueBasicBlock;
    struct LLVMOpaqueBuilder;
    struct LLVMOpaqueTarget;
    struct LLVMOpaqueTargetMachine;
    struct LLVMOpaqueTargetData;
    struct LLVMOpaqueError;
    struct LLVMOpaquePassBuilderOptions;
    struct LLVMOpaqueOperandBundle;
    struct LLVMOpaqueMetadata;
    struct LLVMOpaqueDIBuilder;
    struct LLVMOpaqueDbgRecord;
    struct LLVMComdat;
    struct LLVMOpaqueUse;

    using LLVMContextRef = LLVMOpaqueContext*;
    using LLVMModuleRef = LLVMOpaqueModule*;
    using LLVMMemoryBufferRef = LLVMOpaqueMemoryBuffer*;
    using LLVMTypeRef = LLVMOpaqueType*;
    using LLVMValueRef = LLVMOpaqueValue*;
    using LLVMBasicBlockRef = LLVMOpaqueBasicBlock*;
    using LLVMBuilderRef = LLVMOpaqueBuilder*;
    using LLVMTargetRef = LLVMOpaqueTarget*;
    using LLVMTargetMachineRef = LLVMOpaqueTargetMachine*;
    using LLVMTargetDataRef = LLVMOpaqueTargetData*;
    using LLVMErrorRef = LLVMOpaqueError*;
    using LLVMPassBuilderOptionsRef = LLVMOpaquePassBuilderOptions*;
    using LLVMOperandBundleRef = LLVMOpaqueOperandBundle*;
    using LLVMMetadataRef = LLVMOpaqueMetadata*;
    using LLVMDIBuilderRef = LLVMOpaqueDIBuilder*;
    using LLVMDbgRecordRef = LLVMOpaqueDbgRecord*;
    using LLVMComdatRef = LLVMComdat*;
    using LLVMUseRef = LLVMOpaqueUse*;
    using LLVMBool = int;

    // llvm-c/Core.h LLVMCallConv::LLVMX86VectorCallCallConv.
    inline constexpr unsigned LLVMX86VectorCallCallConv = 80;
    inline constexpr unsigned LLVMX86RegCallCallConv = 92;
    inline constexpr unsigned LLVMPreserveMostCallConv = 14;
    inline constexpr unsigned LLVMPreserveAllCallConv = 15;
    // llvm/IR/CallingConv.h CallingConv::PreserveNone (not exposed by llvm-c/Core.h).
    inline constexpr unsigned LLVMPreserveNoneCallConv = 21;
    // llvm-c/Core.h LLVMCallConv::LLVMX8664SysVCallConv.
    inline constexpr unsigned LLVMX8664SysVCallConv = 78;

    constexpr unsigned LLVMDWARFTagClassType = 0x02;
    constexpr unsigned LLVMDWARFTagReferenceType = 0x10;
    constexpr unsigned LLVMDWARFTagStructureType = 0x13;

    using LLVMDWARFTypeEncoding = unsigned;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingAddress = 0x01;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingBoolean = 0x02;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingFloat = 0x04;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingSigned = 0x05;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingSignedChar = 0x06;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingUnsigned = 0x07;
    constexpr LLVMDWARFTypeEncoding LLVMDWARFTypeEncodingUnsignedChar = 0x08;

    // Values are fixed by llvm-c/Core.h and llvm-c/Analysis.h.

    // Stage 54.2 "Atomics" -- values fixed by llvm-c/Core.h, same "hand-maintained subset, exact
    // upstream numeric values" discipline as LLVMIntPredicate/LLVMRealPredicate above. Only the
    // members this compiler actually emits are listed (LLVMAtomicRMWBinOpXchg for Interlocked.
    // Exchange, LLVMAtomicRMWBinOpAdd for Interlocked.Increment/Decrement/Add -- Decrement is
    // implemented as Add with a negated operand, no separate Sub variant needed) -- omitting the
    // rest (And/Or/Xor/Max/Min/floating-point variants/UIncWrap/UUSubCond/etc.) does not change
    // their real enumerator values, since C enums are numbered in declaration order starting at 0
    // and every earlier member is still present here in the same order.

    // Stage 54.2 "Atomics" -- values fixed by llvm-c/Core.h. Only SequentiallyConsistent is used
    // (the strongest, simplest-to-reason-about ordering -- C#'s System.Threading.Interlocked
    // documented contract is itself full sequential consistency, so this is not a place to economize
    // with a weaker ordering), but every earlier enumerator is listed in its real declared order so
    // the numeric value fixed below (7) is correct.

    // Exact values from llvm-c/Core.h. NativeSharp only needs external (the default), internal and
    // private today; spelling the numeric values explicitly avoids recreating unrelated linkage modes
    // merely to keep their upstream ordinals.

    LLVMComdatRef LLVMGetOrInsertComdat(LLVMModuleRef module, const char* name);
    void LLVMSetComdat(LLVMValueRef value, LLVMComdatRef comdat);
    void LLVMSetComdatSelectionKind(LLVMComdatRef comdat, LLVMComdatSelectionKind kind);

    LLVMContextRef LLVMContextCreate();
    void LLVMContextDispose(LLVMContextRef context);
    LLVMMemoryBufferRef LLVMCreateMemoryBufferWithMemoryRangeCopy(const char* inputData, std::size_t inputDataLength,
                                                                  const char* bufferName);
    void LLVMDisposeMemoryBuffer(LLVMMemoryBufferRef memoryBuffer);
    LLVMBool LLVMParseBitcodeInContext2(LLVMContextRef context, LLVMMemoryBufferRef memoryBuffer,
                                        LLVMModuleRef* outModule);
    LLVMBool LLVMParseIRInContext(LLVMContextRef context, LLVMMemoryBufferRef buffer, LLVMModuleRef* module,
                                  char** message);
    LLVMModuleRef LLVMModuleCreateWithNameInContext(const char* moduleId, LLVMContextRef context);
    void LLVMDisposeModule(LLVMModuleRef module);
    void LLVMSetTarget(LLVMModuleRef module, const char* triple);
    void LLVMSetDataLayout(LLVMModuleRef module, const char* dataLayout);
    void LLVMAddModuleFlag(LLVMModuleRef module, LLVMModuleFlagBehavior behavior, const char* key,
                           std::size_t keyLength, LLVMMetadataRef value);
    char* LLVMPrintModuleToString(LLVMModuleRef module);
    void LLVMDisposeMessage(char* message);
    // NSC-LIMIT-005. El triple y el data layout SEGUN EL MODULO, no segun el TargetMachine: entre uno
    // y otro corre `configureModuleForTarget`, y lo que hay que registrar es lo que la API C tenia
    // delante cuando decidio. Las dos cadenas pertenecen al modulo: no se liberan.
    const char* LLVMGetTarget(LLVMModuleRef module);
    const char* LLVMGetDataLayoutStr(LLVMModuleRef module);
    // La version de la biblioteca CARGADA, que no tiene por que ser contra la que se compilo.
    void LLVMGetVersion(unsigned* major, unsigned* minor, unsigned* patch);
    // NSC-LIMIT-005 -- LA SONDA QUE COMPRUEBA POR DONDE HABLA LLVM.
    //
    // `LLVMDumpType` escribe por el `errs()` de LA BIBLIOTECA. Es la unica forma de saber si la salida
    // de error de LLVM llega a nuestra captura: una marca escrita por NOSOTROS solo demuestra que
    // nuestro propio descriptor esta desviado, y en Windows la DLL de LLVM puede tener otro. Se elige
    // un TIPO y no un modulo porque imprime tres bytes --«i32»-- y no tiene ningun efecto.
    LLVMContextRef LLVMGetModuleContext(LLVMModuleRef module);
    LLVMMetadataRef LLVMValueAsMetadata(LLVMValueRef value);
    unsigned LLVMGetMDKindIDInContext(LLVMContextRef context, const char* name, unsigned nameLength);
    void LLVMGlobalSetMetadata(LLVMValueRef global, unsigned kind, LLVMMetadataRef metadata);
    void LLVMDumpType(LLVMTypeRef type);
    LLVMBool LLVMVerifyModule(LLVMModuleRef module, LLVMVerifierFailureAction action, char** outMessage);

    unsigned LLVMDebugMetadataVersion();
    LLVMDIBuilderRef LLVMCreateDIBuilder(LLVMModuleRef module);
    void LLVMDisposeDIBuilder(LLVMDIBuilderRef builder);
    void LLVMDIBuilderFinalize(LLVMDIBuilderRef builder);
    LLVMMetadataRef LLVMDIBuilderCreateCompileUnit(
        LLVMDIBuilderRef builder, LLVMDWARFSourceLanguage language, LLVMMetadataRef file, const char* producer,
        std::size_t producerLength, LLVMBool optimized, const char* flags, std::size_t flagsLength,
        unsigned runtimeVersion, const char* splitName, std::size_t splitNameLength, LLVMDWARFEmissionKind kind,
        unsigned dwoId, LLVMBool splitDebugInlining, LLVMBool debugInfoForProfiling, const char* sysRoot,
        std::size_t sysRootLength, const char* sdk, std::size_t sdkLength);
    LLVMMetadataRef LLVMDIBuilderCreateFile(LLVMDIBuilderRef builder, const char* filename, std::size_t filenameLength,
                                            const char* directory, std::size_t directoryLength);
    LLVMMetadataRef LLVMDIBuilderCreateFileWithChecksum(LLVMDIBuilderRef builder, const char* filename,
                                                        std::size_t filenameLength, const char* directory,
                                                        std::size_t directoryLength, LLVMChecksumKind checksumKind,
                                                        const char* checksum, std::size_t checksumLength,
                                                        const char* source, std::size_t sourceLength);
    LLVMMetadataRef LLVMDIBuilderCreateSubroutineType(LLVMDIBuilderRef builder, LLVMMetadataRef file,
                                                      LLVMMetadataRef* parameterTypes, unsigned parameterTypeCount,
                                                      LLVMDIFlags flags);
    LLVMMetadataRef LLVMDIBuilderCreateFunction(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                std::size_t nameLength, const char* linkageName,
                                                std::size_t linkageNameLength, LLVMMetadataRef file, unsigned line,
                                                LLVMMetadataRef type, LLVMBool localToUnit, LLVMBool definition,
                                                unsigned scopeLine, LLVMDIFlags flags, LLVMBool optimized);
    LLVMMetadataRef LLVMDIBuilderCreateReferenceType(LLVMDIBuilderRef builder, unsigned tag, LLVMMetadataRef type);
    LLVMMetadataRef LLVMDIBuilderCreateGlobalVariableExpression(LLVMDIBuilderRef builder, LLVMMetadataRef scope,
                                                                const char* name, std::size_t nameLength,
                                                                const char* linkageName, std::size_t linkageNameLength,
                                                                LLVMMetadataRef file, unsigned line,
                                                                LLVMMetadataRef type, LLVMBool localToUnit,
                                                                LLVMMetadataRef expression, LLVMMetadataRef declaration,
                                                                std::uint32_t alignInBits);
    LLVMMetadataRef LLVMDIBuilderCreateLexicalBlockFile(LLVMDIBuilderRef builder, LLVMMetadataRef scope,
                                                        LLVMMetadataRef file, unsigned discriminator);
    LLVMMetadataRef LLVMDIBuilderCreateLexicalBlock(LLVMDIBuilderRef builder, LLVMMetadataRef scope,
                                                    LLVMMetadataRef file, unsigned line, unsigned column);
    LLVMMetadataRef LLVMDIBuilderCreateDebugLocation(LLVMContextRef context, unsigned line, unsigned column,
                                                     LLVMMetadataRef scope, LLVMMetadataRef inlinedAt);
    LLVMMetadataRef LLVMDIBuilderCreateUnspecifiedType(LLVMDIBuilderRef builder, const char* name,
                                                       std::size_t nameLength);
    LLVMMetadataRef LLVMDIBuilderCreateBasicType(LLVMDIBuilderRef builder, const char* name, std::size_t nameLength,
                                                 std::uint64_t sizeInBits, LLVMDWARFTypeEncoding encoding,
                                                 LLVMDIFlags flags);
    LLVMMetadataRef LLVMDIBuilderCreatePointerType(LLVMDIBuilderRef builder, LLVMMetadataRef pointeeType,
                                                   std::uint64_t sizeInBits, std::uint32_t alignInBits,
                                                   unsigned addressSpace, const char* name, std::size_t nameLength);
    LLVMMetadataRef LLVMDIBuilderCreateEnumerator(LLVMDIBuilderRef builder, const char* name, std::size_t nameLength,
                                                  std::int64_t value, LLVMBool isUnsigned);
    LLVMMetadataRef LLVMDIBuilderCreateEnumerationType(LLVMDIBuilderRef builder, LLVMMetadataRef scope,
                                                       const char* name, std::size_t nameLength, LLVMMetadataRef file,
                                                       unsigned line, std::uint64_t sizeInBits,
                                                       std::uint32_t alignInBits, LLVMMetadataRef* elements,
                                                       unsigned elementCount, LLVMMetadataRef classType);
    LLVMMetadataRef LLVMDIBuilderCreateUnionType(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                 std::size_t nameLength, LLVMMetadataRef file, unsigned line,
                                                 std::uint64_t sizeInBits, std::uint32_t alignInBits, LLVMDIFlags flags,
                                                 LLVMMetadataRef* elements, unsigned elementCount,
                                                 unsigned runtimeLanguage, const char* uniqueId,
                                                 std::size_t uniqueIdLength);
    // ES: Tamaño y alineación de un tipo de depuración (arreglos fijos en OopLlvmDebugInfo.cpp).
    // EN: Size and alignment of a debug type (fixed arrays in OopLlvmDebugInfo.cpp).
    std::uint64_t LLVMDITypeGetSizeInBits(LLVMMetadataRef type);
    std::uint32_t LLVMDITypeGetAlignInBits(LLVMMetadataRef type);
    LLVMMetadataRef LLVMDIBuilderGetOrCreateSubrange(LLVMDIBuilderRef builder, std::int64_t lowerBound,
                                                     std::int64_t count);
    LLVMMetadataRef LLVMDIBuilderCreateArrayType(LLVMDIBuilderRef builder, std::uint64_t sizeInBits,
                                                 std::uint32_t alignInBits, LLVMMetadataRef elementType,
                                                 LLVMMetadataRef* subscripts, unsigned subscriptCount);
    LLVMMetadataRef LLVMDIBuilderCreateVectorType(LLVMDIBuilderRef builder, std::uint64_t sizeInBits,
                                                  std::uint32_t alignInBits, LLVMMetadataRef elementType,
                                                  LLVMMetadataRef* subscripts, unsigned subscriptCount);
    LLVMMetadataRef LLVMDIBuilderCreateClassType(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                 std::size_t nameLength, LLVMMetadataRef file, unsigned line,
                                                 std::uint64_t sizeInBits, std::uint32_t alignInBits,
                                                 std::uint64_t offsetInBits, LLVMDIFlags flags,
                                                 LLVMMetadataRef derivedFrom, LLVMMetadataRef* elements,
                                                 unsigned elementCount, LLVMMetadataRef vtableHolder,
                                                 LLVMMetadataRef templateParameters, const char* uniqueId,
                                                 std::size_t uniqueIdLength);
    LLVMMetadataRef LLVMDIBuilderCreateInheritance(LLVMDIBuilderRef builder, LLVMMetadataRef type,
                                                   LLVMMetadataRef baseType, std::uint64_t baseOffset,
                                                   std::uint32_t virtualBasePointerOffset, LLVMDIFlags flags);
    LLVMMetadataRef LLVMDIBuilderCreateStructType(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                  std::size_t nameLength, LLVMMetadataRef file, unsigned line,
                                                  std::uint64_t sizeInBits, std::uint32_t alignInBits,
                                                  LLVMDIFlags flags, LLVMMetadataRef derivedFrom,
                                                  LLVMMetadataRef* elements, unsigned elementCount,
                                                  unsigned runtimeLanguage, LLVMMetadataRef vtableHolder,
                                                  const char* uniqueId, std::size_t uniqueIdLength);
    LLVMMetadataRef LLVMDIBuilderCreateMemberType(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                  std::size_t nameLength, LLVMMetadataRef file, unsigned line,
                                                  std::uint64_t sizeInBits, std::uint32_t alignInBits,
                                                  std::uint64_t offsetInBits, LLVMDIFlags flags, LLVMMetadataRef type);
    LLVMMetadataRef LLVMDIBuilderCreateReplaceableCompositeType(
        LLVMDIBuilderRef builder, unsigned tag, const char* name, std::size_t nameLength, LLVMMetadataRef scope,
        LLVMMetadataRef file, unsigned line, unsigned runtimeLanguage, std::uint64_t sizeInBits,
        std::uint32_t alignInBits, LLVMDIFlags flags, const char* uniqueId, std::size_t uniqueIdLength);
    LLVMMetadataRef LLVMDIBuilderCreateExpression(LLVMDIBuilderRef builder, std::uint64_t* addressOperations,
                                                  std::size_t addressOperationCount);
    LLVMMetadataRef LLVMDIBuilderCreateAutoVariable(LLVMDIBuilderRef builder, LLVMMetadataRef scope, const char* name,
                                                    std::size_t nameLength, LLVMMetadataRef file, unsigned line,
                                                    LLVMMetadataRef type, LLVMBool alwaysPreserve, LLVMDIFlags flags,
                                                    std::uint32_t alignInBits);
    LLVMMetadataRef LLVMDIBuilderCreateParameterVariable(LLVMDIBuilderRef builder, LLVMMetadataRef scope,
                                                         const char* name, std::size_t nameLength,
                                                         unsigned argumentNumber, LLVMMetadataRef file, unsigned line,
                                                         LLVMMetadataRef type, LLVMBool alwaysPreserve,
                                                         LLVMDIFlags flags);
    LLVMDbgRecordRef LLVMDIBuilderInsertDeclareRecordAtEnd(LLVMDIBuilderRef builder, LLVMValueRef storage,
                                                           LLVMMetadataRef variable, LLVMMetadataRef expression,
                                                           LLVMMetadataRef location, LLVMBasicBlockRef block);
    LLVMDbgRecordRef LLVMDIBuilderInsertDbgValueRecordAtEnd(LLVMDIBuilderRef builder, LLVMValueRef value,
                                                            LLVMMetadataRef variable, LLVMMetadataRef expression,
                                                            LLVMMetadataRef location, LLVMBasicBlockRef block);
    void LLVMMetadataReplaceAllUsesWith(LLVMMetadataRef temporaryTarget, LLVMMetadataRef replacement);
    void LLVMSetSubprogram(LLVMValueRef function, LLVMMetadataRef subprogram);
    void LLVMSetIsNewDbgInfoFormat(LLVMModuleRef module, LLVMBool useNewFormat);
    LLVMMetadataRef LLVMGetCurrentDebugLocation2(LLVMBuilderRef builder);
    void LLVMSetCurrentDebugLocation2(LLVMBuilderRef builder, LLVMMetadataRef location);

    void LLVMInitializeX86TargetInfo();
    void LLVMInitializeX86Target();
    void LLVMInitializeX86TargetMC();
    void LLVMInitializeX86AsmParser();
    void LLVMInitializeX86AsmPrinter();
    // ES: Desensamblador de LLVM (llvm-c/Disassembler.h). CodeViewProcedureRanges lo usa para conocer las fronteras
    // de instruccion de cada funcion y ubicar su ultimo epilogo.
    // EN: LLVM's disassembler (llvm-c/Disassembler.h). CodeViewProcedureRanges uses it to know each function's
    // instruction boundaries and locate its last epilogue.
    void LLVMInitializeX86Disassembler();
    using LLVMDisasmContextRef = void*;
    using LLVMOpInfoCallback = int (*)(void* disassemblerInfo, std::uint64_t pc, std::uint64_t offset,
                                       std::uint64_t operandSize, std::uint64_t instructionSize, int tagType,
                                       void* tagBuffer);
    using LLVMSymbolLookupCallback = const char* (*)(void* disassemblerInfo, std::uint64_t referenceValue,
                                                     std::uint64_t* referenceType, std::uint64_t referencePc,
                                                     const char** referenceName);
    LLVMDisasmContextRef LLVMCreateDisasm(const char* tripleName, void* disassemblerInfo, int tagType,
                                          LLVMOpInfoCallback getOperandInfo, LLVMSymbolLookupCallback symbolLookup);
    std::size_t LLVMDisasmInstruction(LLVMDisasmContextRef context, std::uint8_t* bytes, std::uint64_t byteCount,
                                      std::uint64_t pc, char* outputString, std::size_t outputStringSize);
    void LLVMDisasmDispose(LLVMDisasmContextRef context);
    void LLVMInitializeAArch64TargetInfo();
    void LLVMInitializeAArch64Target();
    void LLVMInitializeAArch64TargetMC();
    void LLVMInitializeAArch64AsmParser();
    void LLVMInitializeAArch64AsmPrinter();
    LLVMBool LLVMGetTargetFromTriple(const char* triple, LLVMTargetRef* target, char** errorMessage);
    LLVMTargetMachineRef LLVMCreateTargetMachine(LLVMTargetRef target, const char* triple, const char* cpu,
                                                 const char* features, LLVMCodeGenOptLevel level, LLVMRelocMode reloc,
                                                 LLVMCodeModel codeModel);
    void LLVMDisposeTargetMachine(LLVMTargetMachineRef targetMachine);
    LLVMTargetDataRef LLVMCreateTargetDataLayout(LLVMTargetMachineRef targetMachine);
    char* LLVMCopyStringRepOfTargetData(LLVMTargetDataRef targetData);
    void LLVMDisposeTargetData(LLVMTargetDataRef targetData);
    void LLVMSetModuleDataLayout(LLVMModuleRef module, LLVMTargetDataRef targetData);
    // L-062: the ABI size of a va_arg type decides whether Windows x64 passed it by reference.
    LLVMTargetDataRef LLVMGetModuleDataLayout(LLVMModuleRef module);
    unsigned long long LLVMABISizeOfType(LLVMTargetDataRef targetData, LLVMTypeRef type);
    LLVMBool LLVMTargetMachineEmitToFile(LLVMTargetMachineRef targetMachine, LLVMModuleRef module, char* filename,
                                         LLVMCodeGenFileType fileType, char** errorMessage);

    LLVMPassBuilderOptionsRef LLVMCreatePassBuilderOptions();
    void LLVMPassBuilderOptionsSetVerifyEach(LLVMPassBuilderOptionsRef options, LLVMBool verifyEach);
    // NSC-LIMIT-005. El registro de pases del new pass manager, y el unico camino a «que se estaba
    // ejecutando» que no exige la API C++ de LLVM.
    //
    // LA API C NO ACEPTA UN SINK: LLVM lo escribe por la salida de error del PROCESO --`llvm::dbgs()`--
    // y no hay entrada C para redirigirlo. Por eso LlvmOptimizer captura el descriptor 2 alrededor de
    // la llamada en vez de pedirle a LLVM que le entregue el texto.
    void LLVMPassBuilderOptionsSetDebugLogging(LLVMPassBuilderOptionsRef options, LLVMBool debugLogging);
    void LLVMDisposePassBuilderOptions(LLVMPassBuilderOptionsRef options);
    LLVMErrorRef LLVMRunPasses(LLVMModuleRef module, const char* passes, LLVMTargetMachineRef targetMachine,
                               LLVMPassBuilderOptionsRef options);
    // Bug B-001 (EH+RAII reuse-after-catch crash, see BUGS_ENCONTRADOS/
    // bug_try_catch_reuso_objeto_tras_catch.md and 30_..._eh_raii_mem2reg_fix.md) fix support --
    // LLVMRunPassesOnFunction runs a textual pass pipeline against ONE function instead of the
    // whole module, letting LlvmOptimizer::optimize scope the "mem2reg" legalization pass to only
    // the functions that actually declare a Windows SEH personality (LLVMHasPersonalityFn), instead
    // of promoting every -O0 local in the whole program -- see that function's own header comment
    // for why a module-wide mem2reg-at-O0 would be the wrong fix.
    // LEGALIZACION SEH DE B-001 RETIRADA / B-001 SEH LEGALIZATION RETIRED.
    // ES: La legalizacion se retiro (commit "Retire the -O0 mem2reg legalization of functions with a catch") y
    // ya nadie llama a LLVMRunPassesOnFunction, asi que su declaracion se quito; el comentario de arriba queda como
    // historia.
    // EN: The legalization was retired (commit "Retire the -O0 mem2reg legalization of functions with a catch")
    // and nothing calls LLVMRunPassesOnFunction anymore, so its declaration was removed; the comment above stays
    // as history.
    char* LLVMGetErrorMessage(LLVMErrorRef error);
    void LLVMDisposeErrorMessage(char* errorMessage);
    LLVMValueRef LLVMGetFirstFunction(LLVMModuleRef module);
    LLVMValueRef LLVMGetNextFunction(LLVMValueRef function);
    // Locales visibles en el depurador a -O0: la legalizacion SEH de B-001 solo debe tocar funciones
    // con un `catch` real. Estos tres simbolos recorren los bloques de una funcion y reconocen su
    // `catchswitch`. / Debugger-visible locals at -O0: the B-001 SEH legalization must only touch
    // functions with a real `catch`. These three symbols walk a function's blocks and recognize its
    // `catchswitch`.
    // ES: Con la legalizacion retirada, LLVMGetFirstBasicBlock, LLVMGetNextBasicBlock, LLVMIsACatchSwitchInst y
    // LLVMHasPersonalityFn ya no se usan y se quitaron. LLVMIsDeclaration sigue en uso (LlvmNativeSanitizer).
    // EN: With the legalization retired, LLVMGetFirstBasicBlock, LLVMGetNextBasicBlock, LLVMIsACatchSwitchInst and
    // LLVMHasPersonalityFn are no longer used and were removed. LLVMIsDeclaration is still used
    // (LlvmNativeSanitizer).
    LLVMBool LLVMIsDeclaration(LLVMValueRef global);
    // EN: legalizeWinEhCatchSwitchPhiUses (Internal/WinEhCatchSwitchPhiLegalization.cpp) finds the functions with a
    //     Windows EH personality, their `catchswitch` blocks and the EH-pad phis that use a catchswitch phi, and
    //     rewrites those phi entries. These symbols walk uses and EH pads and set one phi operand.
    // ES: legalizeWinEhCatchSwitchPhiUses (Internal/WinEhCatchSwitchPhiLegalization.cpp) busca las funciones con
    //     personalidad EH de Windows, sus bloques `catchswitch` y las phis de bloques EH que usan una phi de
    //     catchswitch, y reescribe esas entradas. Estos simbolos recorren usos y bloques EH y fijan un operando.
    LLVMBool LLVMHasPersonalityFn(LLVMValueRef function);
    LLVMValueRef LLVMIsACatchSwitchInst(LLVMValueRef value);
    LLVMValueRef LLVMIsACatchPadInst(LLVMValueRef value);
    unsigned LLVMGetNumArgOperands(LLVMValueRef instruction);
    LLVMValueRef LLVMIsAFuncletPadInst(LLVMValueRef value);
    LLVMValueRef LLVMIsALandingPadInst(LLVMValueRef value);
    LLVMUseRef LLVMGetFirstUse(LLVMValueRef value);
    LLVMUseRef LLVMGetNextUse(LLVMUseRef use);
    LLVMValueRef LLVMGetUser(LLVMUseRef use);
    void LLVMSetOperand(LLVMValueRef user, unsigned index, LLVMValueRef value);
    LLVMBasicBlockRef LLVMGetInstructionParent(LLVMValueRef instruction);

    LLVMTypeRef LLVMVoidTypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMInt1TypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMInt8TypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMInt16TypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMInt32TypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMInt64TypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMIntTypeInContext(LLVMContextRef context, unsigned numBits);
    LLVMTypeRef LLVMHalfTypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMFloatTypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMDoubleTypeInContext(LLVMContextRef context);
    LLVMTypeRef LLVMVectorType(LLVMTypeRef elementType, unsigned elementCount);
    LLVMTypeRef LLVMPointerTypeInContext(LLVMContextRef context, unsigned addressSpace);
    LLVMTypeRef LLVMArrayType2(LLVMTypeRef elementType, std::uint64_t elementCount);
    LLVMTypeRef LLVMStructCreateNamed(LLVMContextRef context, const char* name);
    LLVMTypeRef LLVMStructTypeInContext(LLVMContextRef context, LLVMTypeRef* elementTypes, unsigned elementCount,
                                        LLVMBool packed);
    void LLVMStructSetBody(LLVMTypeRef structType, LLVMTypeRef* elementTypes, unsigned elementCount, LLVMBool packed);
    LLVMTypeRef LLVMFunctionType(LLVMTypeRef returnType, LLVMTypeRef* parameterTypes, unsigned parameterCount,
                                 LLVMBool variadic);
    // T19-036: llvm-c/Core.h, LLVM 23; reshape a declared import type for its vector positions.
    LLVMTypeRef LLVMGetReturnType(LLVMTypeRef functionType);
    unsigned LLVMCountParamTypes(LLVMTypeRef functionType);
    void LLVMGetParamTypes(LLVMTypeRef functionType, LLVMTypeRef* destination);
    LLVMBool LLVMIsFunctionVarArg(LLVMTypeRef functionType);

    LLVMValueRef LLVMConstInt(LLVMTypeRef integerType, unsigned long long value, LLVMBool signExtend);
    // NS304-T15-F07: wide integer constants (the 96/128-bit decimal coefficient and scale). This was
    // missing from the manual wrapper; it is a standard LLVM-C entry.
    LLVMValueRef LLVMConstIntOfArbitraryPrecision(LLVMTypeRef integerType, unsigned wordCount,
                                                  const std::uint64_t* words);
    LLVMValueRef LLVMConstReal(LLVMTypeRef realType, double value);
    LLVMValueRef LLVMConstNull(LLVMTypeRef type);
    LLVMValueRef LLVMConstArray2(LLVMTypeRef elementType, LLVMValueRef* constantValues, std::uint64_t length);
    LLVMValueRef LLVMConstNamedStruct(LLVMTypeRef structType, LLVMValueRef* constantValues, unsigned count);
    LLVMValueRef LLVMConstStringInContext2(LLVMContextRef context, const char* value, std::size_t length,
                                           LLVMBool dontNullTerminate);
    LLVMValueRef LLVMConstInBoundsGEP2(LLVMTypeRef type, LLVMValueRef constantValue, LLVMValueRef* constantIndices,
                                       unsigned indexCount);
    LLVMValueRef LLVMGetUndef(LLVMTypeRef type);
    LLVMValueRef LLVMConstVector(LLVMValueRef* scalarConstantValues, unsigned size);
    LLVMTypeRef LLVMTypeOf(LLVMValueRef value);
    LLVMValueRef LLVMSizeOf(LLVMTypeRef type);
    LLVMTypeKind LLVMGetTypeKind(LLVMTypeRef type);
    unsigned LLVMGetIntTypeWidth(LLVMTypeRef integerType);

    LLVMValueRef LLVMAddGlobal(LLVMModuleRef module, LLVMTypeRef type, const char* name);
    void LLVMSetInitializer(LLVMValueRef global, LLVMValueRef constantValue);
    void LLVMSetGlobalConstant(LLVMValueRef global, LLVMBool isConstant);
    LLVMValueRef LLVMAddFunction(LLVMModuleRef module, const char* name, LLVMTypeRef functionType);
    LLVMValueRef LLVMGetNamedFunction(LLVMModuleRef module, const char* name);
    LLVMTypeRef LLVMGlobalGetValueType(LLVMValueRef global);
    // L-103: the globals of a named section and the rewrite of an existing one, which the TLS callback
    // entry of the image needs: the pointer goes in `.CRT$XLB`, and pinning it in `llvm.used` means
    // reading the list the module may already have, deleting it and defining it again with one more
    // entry. `LLVMGetNamedGlobal` is the name-based lookup, not the alias or ifunc one.
    LLVMValueRef LLVMGetNamedGlobal(LLVMModuleRef module, const char* name);
    LLVMValueRef LLVMGetInitializer(LLVMValueRef global);
    void LLVMDeleteGlobal(LLVMValueRef global);
    void LLVMSetSection(LLVMValueRef global, const char* section);
    // MM1: llvm-c/Core.h aliases (a C++ mirror method defined by a NativeSharp method). / Alias de llvm-c/Core.h.
    LLVMValueRef LLVMAddAlias2(LLVMModuleRef module, LLVMTypeRef valueType, unsigned addressSpace, LLVMValueRef aliasee,
                               const char* name);
    LLVMValueRef LLVMGetNamedGlobalAlias(LLVMModuleRef module, const char* name, std::size_t nameLength);
    unsigned LLVMLookupIntrinsicID(const char* name, std::size_t nameLength);
    LLVMValueRef LLVMGetIntrinsicDeclaration(LLVMModuleRef module, unsigned id, LLVMTypeRef* overloadTypes,
                                             std::size_t overloadCount);
    LLVMMetadataRef LLVMMDStringInContext2(LLVMContextRef context, const char* text, std::size_t textLength);
    LLVMValueRef LLVMMetadataAsValue(LLVMContextRef context, LLVMMetadataRef metadata);
    void LLVMSetFunctionCallConv(LLVMValueRef function, unsigned callingConvention);
    void LLVMSetLinkage(LLVMValueRef global, LLVMLinkage linkage);

    // llvm-c/Core.h LLVMDLLStorageClass, LLVM 23.
    enum LLVMDLLStorageClass
    {
        LLVMDefaultStorageClass = 0,
        LLVMDLLImportStorageClass = 1,
        LLVMDLLExportStorageClass = 2
    };

    void LLVMSetDLLStorageClass(LLVMValueRef global, LLVMDLLStorageClass storageClass);
    void LLVMSetThreadLocal(LLVMValueRef global, LLVMBool isThreadLocal);
    LLVMValueRef LLVMGetParam(LLVMValueRef function, unsigned index);
    void LLVMSetValueName2(LLVMValueRef value, const char* name, std::size_t nameLength);
    const char* LLVMGetValueName2(LLVMValueRef value, std::size_t* nameLength);
    void LLVMSetPersonalityFn(LLVMValueRef function, LLVMValueRef personality);
    LLVMValueRef LLVMGetPersonalityFn(LLVMValueRef function);

    // Function-attribute API (llvm-c/Core.h) -- used to mark every emitted function `uwtable`, the
    // way every real front end (clang included) does for any Windows x64 target. See
    // BUGS_ENCONTRADOS/bug_try_catch_reuso_objeto_tras_catch.md: without it, a function with more
    // than one exception-handling region (more than one catchswitch/cleanuppad reachable from a
    // shared, outer RAII cleanup) can crash at runtime even along a path that touches neither region,
    // because the backend is not told it must always materialize a complete unwind table for the
    // whole function.
    struct LLVMOpaqueAttributeRef;
    using LLVMAttributeRef = LLVMOpaqueAttributeRef*;
    using LLVMAttributeIndex = unsigned;
    unsigned LLVMGetEnumAttributeKindForName(const char* name, std::size_t sLen);
    LLVMAttributeRef LLVMCreateEnumAttribute(LLVMContextRef context, unsigned kindId, std::uint64_t value);
    LLVMAttributeRef LLVMCreateDenormalFPEnvAttribute(LLVMContextRef context, LLVMDenormalModeKind defaultModeOutput,
                                                      LLVMDenormalModeKind defaultModeInput,
                                                      LLVMDenormalModeKind floatModeOutput,
                                                      LLVMDenormalModeKind floatModeInput);
    void LLVMAddAttributeAtIndex(LLVMValueRef function, LLVMAttributeIndex index, LLVMAttributeRef attribute);

    // Stage 56-prep (Win64 aggregate ABI): indirect struct returns are expressed exactly the way
    // clang expresses them for x86_64-pc-windows-msvc -- a leading pointer parameter carrying
    // `sret(<type>) noalias align <n>`. `sret` is a TYPE attribute (it names the pointee), so the
    // enum-only constructor above cannot build it; this is llvm-c/Core.h's dedicated constructor.
    // LLVMAddCallSiteAttribute is the call-site twin of LLVMAddAttributeAtIndex: the ABI contract
    // must be stated on BOTH the definition and every call, matching what clang emits.
    LLVMAttributeRef LLVMCreateTypeAttribute(LLVMContextRef context, unsigned kindId, LLVMTypeRef typeRef);
    void LLVMAddCallSiteAttribute(LLVMValueRef call, LLVMAttributeIndex index, LLVMAttributeRef attribute);

    // Win64 aggregate ABI support machinery:
    //  - LLVMSetAlignment: an alloca of the `[N x i8]` struct carrier defaults to align 1, but every
    //    member access through it does naturally-aligned typed loads/stores -- the slot itself must
    //    carry the struct layout's real alignment.
    //  - entry-block navigation: caller-side argument copies and sret result slots are materialized
    //    as allocas HOISTED into the function's entry block (the way clang does), because an alloca
    //    emitted at the call site would re-allocate on every loop iteration and grow the stack
    //    without bound.
    void LLVMSetAlignment(LLVMValueRef value, unsigned bytes);
    // LKF-436: reads the alignment a load or store claims, so a packed field can lower it.
    // LKF-436: lee la alineación que declara una carga o escritura, para que un campo empaquetado la baje.
    unsigned LLVMGetAlignment(LLVMValueRef value);
    // Item 308. Marks a load/store as an observable volatile access. This affects optimization only;
    // atomic ordering and synchronization remain separate APIs and contracts.
    void LLVMSetVolatile(LLVMValueRef memoryAccessInstruction, LLVMBool isVolatile);

    void LLVMSetFastMathFlags(LLVMValueRef floatingPointInstruction, LLVMFastMathFlags flags);
    LLVMBool LLVMCanValueUseFastMathFlags(LLVMValueRef instruction);

    LLVMBasicBlockRef LLVMGetEntryBasicBlock(LLVMValueRef function);
    // ES: Orden de bloques en el orden de emisión (OopLlvmImplementation::enterBlock).
    // EN: Block order in emission order (OopLlvmImplementation::enterBlock).
    LLVMBasicBlockRef LLVMGetLastBasicBlock(LLVMValueRef function);
    LLVMValueRef LLVMGetBasicBlockParent(LLVMBasicBlockRef block);
    void LLVMMoveBasicBlockAfter(LLVMBasicBlockRef block, LLVMBasicBlockRef movePosition);
    LLVMValueRef LLVMGetFirstInstruction(LLVMBasicBlockRef block);
    void LLVMPositionBuilderBefore(LLVMBuilderRef builder, LLVMValueRef instruction);

    LLVMBasicBlockRef LLVMAppendBasicBlockInContext(LLVMContextRef context, LLVMValueRef function, const char* name);
    LLVMBuilderRef LLVMCreateBuilderInContext(LLVMContextRef context);
    void LLVMDisposeBuilder(LLVMBuilderRef builder);
    void LLVMPositionBuilderAtEnd(LLVMBuilderRef builder, LLVMBasicBlockRef block);
    LLVMBasicBlockRef LLVMGetInsertBlock(LLVMBuilderRef builder);
    LLVMValueRef LLVMGetBasicBlockTerminator(LLVMBasicBlockRef block);
    // EN: Freeze DEC-05: LlvmModuleInspector walks blocks, edges, instructions and phis of the
    //     generated module (and clones it for the SSA form). LLVMGetFirstBasicBlock and
    //     LLVMGetNextBasicBlock return for this read-only use.
    // ES: Congelamiento DEC-05: LlvmModuleInspector recorre bloques, aristas, instrucciones y phis del
    //     modulo generado (y lo clona para la forma SSA). LLVMGetFirstBasicBlock y LLVMGetNextBasicBlock
    //     vuelven para este uso de solo lectura.
    LLVMBasicBlockRef LLVMGetFirstBasicBlock(LLVMValueRef function);
    LLVMBasicBlockRef LLVMGetNextBasicBlock(LLVMBasicBlockRef block);
    const char* LLVMGetBasicBlockName(LLVMBasicBlockRef block);
    unsigned LLVMGetNumSuccessors(LLVMValueRef terminator);
    LLVMBasicBlockRef LLVMGetSuccessor(LLVMValueRef terminator, unsigned index);
    LLVMValueRef LLVMGetNextInstruction(LLVMValueRef instruction);
    int LLVMGetNumOperands(LLVMValueRef value);
    LLVMValueRef LLVMGetOperand(LLVMValueRef value, unsigned index);
    LLVMValueRef LLVMIsAPHINode(LLVMValueRef value);
    LLVMValueRef LLVMIsAAllocaInst(LLVMValueRef value);
    unsigned LLVMCountIncoming(LLVMValueRef phi);
    LLVMValueRef LLVMGetIncomingValue(LLVMValueRef phi, unsigned index);
    LLVMBasicBlockRef LLVMGetIncomingBlock(LLVMValueRef phi, unsigned index);
    LLVMModuleRef LLVMCloneModule(LLVMModuleRef module);

    LLVMValueRef LLVMBuildAlloca(LLVMBuilderRef builder, LLVMTypeRef type, const char* name);
    LLVMValueRef LLVMBuildArrayAlloca(LLVMBuilderRef builder, LLVMTypeRef type, LLVMValueRef count, const char* name);
    LLVMValueRef LLVMBuildLoad2(LLVMBuilderRef builder, LLVMTypeRef type, LLVMValueRef pointer, const char* name);
    LLVMValueRef LLVMBuildStore(LLVMBuilderRef builder, LLVMValueRef value, LLVMValueRef pointer);

    LLVMValueRef LLVMBuildNeg(LLVMBuilderRef builder, LLVMValueRef value, const char* name);
    LLVMValueRef LLVMBuildFNeg(LLVMBuilderRef builder, LLVMValueRef value, const char* name);
    LLVMValueRef LLVMBuildNot(LLVMBuilderRef builder, LLVMValueRef value, const char* name);
    LLVMValueRef LLVMBuildAdd(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildSub(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildMul(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildSDiv(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildUDiv(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildSRem(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildURem(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildAnd(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildOr(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildXor(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildShl(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildLShr(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildAShr(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFAdd(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFSub(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFMul(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFDiv(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFRem(LLVMBuilderRef builder, LLVMValueRef left, LLVMValueRef right, const char* name);

    LLVMValueRef LLVMBuildICmp(LLVMBuilderRef builder, LLVMIntPredicate predicate, LLVMValueRef left,
                               LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildFCmp(LLVMBuilderRef builder, LLVMRealPredicate predicate, LLVMValueRef left,
                               LLVMValueRef right, const char* name);

    // SHR-022. Ampliacion deliberada de la frontera enumerada con LLVM: un simbolo mas, para elegir
    // entre dos constantes sin abrir un bloque basico. La alternativa era aritmetica sobre el modo
    // (`-11 - ((mode >> 1) & 1)`), que no habria anadido simbolos pero esconde la intencion.
    LLVMValueRef LLVMBuildSelect(LLVMBuilderRef builder, LLVMValueRef condition, LLVMValueRef whenTrue,
                                 LLVMValueRef whenFalse, const char* name);

    LLVMValueRef LLVMBuildTrunc(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                const char* name);
    LLVMValueRef LLVMBuildSExt(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                               const char* name);
    LLVMValueRef LLVMBuildZExt(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                               const char* name);
    LLVMValueRef LLVMBuildShuffleVector(LLVMBuilderRef builder, LLVMValueRef first, LLVMValueRef second,
                                        LLVMValueRef mask, const char* name);
    LLVMValueRef LLVMBuildBitCast(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                  const char* name);
    LLVMValueRef LLVMBuildFPTrunc(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                  const char* name);
    LLVMValueRef LLVMBuildFPExt(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                const char* name);
    LLVMValueRef LLVMBuildFPToSI(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                 const char* name);
    LLVMValueRef LLVMBuildFPToUI(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                 const char* name);
    LLVMValueRef LLVMBuildSIToFP(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                 const char* name);
    LLVMValueRef LLVMBuildUIToFP(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                 const char* name);
    LLVMValueRef LLVMBuildPtrToInt(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                   const char* name);
    LLVMValueRef LLVMBuildIntToPtr(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                   const char* name);
    LLVMValueRef LLVMBuildPointerCast(LLVMBuilderRef builder, LLVMValueRef value, LLVMTypeRef destinationType,
                                      const char* name);

    LLVMValueRef LLVMBuildGEP2(LLVMBuilderRef builder, LLVMTypeRef elementType, LLVMValueRef pointer,
                               LLVMValueRef* indices, unsigned indexCount, const char* name);
    LLVMValueRef LLVMBuildStructGEP2(LLVMBuilderRef builder, LLVMTypeRef structType, LLVMValueRef pointer,
                                     unsigned fieldIndex, const char* name);
    LLVMValueRef LLVMBuildPtrDiff2(LLVMBuilderRef builder, LLVMTypeRef elementType, LLVMValueRef left,
                                   LLVMValueRef right, const char* name);
    LLVMValueRef LLVMBuildExtractValue(LLVMBuilderRef builder, LLVMValueRef aggregate, unsigned index,
                                       const char* name);
    LLVMValueRef LLVMBuildInsertValue(LLVMBuilderRef builder, LLVMValueRef aggregate, LLVMValueRef element,
                                      unsigned index, const char* name);
    LLVMValueRef LLVMBuildExtractElement(LLVMBuilderRef builder, LLVMValueRef vector, LLVMValueRef index,
                                         const char* name);

    // Stage 54.2 "Atomics". LLVMBuildAtomicRMW emits a real hardware atomic read-modify-write
    // instruction (lowers to `lock xadd`/`lock xchg` on x86-64) -- used for Interlocked.Increment/
    // Decrement/Add/Exchange. LLVMBuildAtomicCmpXchg emits a real hardware compare-and-swap (lowers
    // to `lock cmpxchg`) -- used for Interlocked.CompareExchange; its result is a `{T, i1}` aggregate
    // (the loaded old value, plus whether the swap happened), so the runtime wrapper extracts index 0
    // via LLVMBuildExtractValue above to get the old-value result C#'s CompareExchange contract wants
    // (NativeSharp's Interlocked.CompareExchange never needs the success flag -- callers compare the
    // returned old value against their own comparand exactly the way C#'s does).
    LLVMValueRef LLVMBuildAtomicRMW(LLVMBuilderRef builder, LLVMAtomicRMWBinOp op, LLVMValueRef pointer,
                                    LLVMValueRef value, LLVMAtomicOrdering ordering, LLVMBool singleThread);
    LLVMValueRef LLVMBuildAtomicCmpXchg(LLVMBuilderRef builder, LLVMValueRef pointer, LLVMValueRef compare,
                                        LLVMValueRef newValue, LLVMAtomicOrdering successOrdering,
                                        LLVMAtomicOrdering failureOrdering, LLVMBool singleThread);
    // Item 307. `singleThread == 0` is a hardware/thread fence; `singleThread != 0` emits LLVM
    // `syncscope("singlethread")`, which constrains compiler motion without imposing inter-thread
    // hardware ordering.
    LLVMValueRef LLVMBuildFence(LLVMBuilderRef builder, LLVMAtomicOrdering ordering, LLVMBool singleThread,
                                const char* name);
    // Stage 54.3 "Mutex" -- LLVMSetOrdering upgrades an ordinary (non-atomic) LLVMBuildLoad2/
    // LLVMBuildStore instruction into an atomic one with the given memory ordering, WITHOUT using
    // LLVMBuildAtomicRMW/LLVMBuildAtomicCmpXchg (there is no "plain atomic load"/"plain atomic store"
    // builder in the LLVM C API -- an ordinary load/store instruction IS the atomic load/store, once
    // its ordering is set to something other than LLVMAtomicOrderingNotAtomic). Used by
    // ProjectOopLlvmLowerer.cpp's type-initializer ("cctor") guard, fixing a genuine data race: the
    // guard used to be a plain non-atomic load-compare-branch-store, letting two threads that reach a
    // class's very first static-field access at the same time BOTH observe "not yet initialized" and
    // BOTH run the initializer concurrently. See defineTypeInitializers's own comment for the full
    // double-checked-locking fix this enables.
    void LLVMSetOrdering(LLVMValueRef memoryAccessInstruction, LLVMAtomicOrdering ordering);

    LLVMValueRef LLVMBuildMalloc(LLVMBuilderRef builder, LLVMTypeRef type, const char* name);
    LLVMValueRef LLVMBuildArrayMalloc(LLVMBuilderRef builder, LLVMTypeRef type, LLVMValueRef count, const char* name);
    LLVMValueRef LLVMBuildFree(LLVMBuilderRef builder, LLVMValueRef pointer);
    LLVMValueRef LLVMBuildGlobalStringPtr(LLVMBuilderRef builder, const char* value, const char* name);

    LLVMValueRef LLVMBuildCall2(LLVMBuilderRef builder, LLVMTypeRef functionType, LLVMValueRef function,
                                LLVMValueRef* arguments, unsigned argumentCount, const char* name);
    LLVMValueRef LLVMIsACallInst(LLVMValueRef value);
    void LLVMSetTailCallKind(LLVMValueRef call, LLVMTailCallKind kind);
    void LLVMSetInstructionCallConv(LLVMValueRef instruction, unsigned callingConvention);
    LLVMValueRef LLVMGetInlineAsm(LLVMTypeRef functionType, char* assembly, std::size_t assemblyLength,
                                  char* constraints, std::size_t constraintsLength, LLVMBool hasSideEffects,
                                  LLVMBool alignStack, LLVMInlineAsmDialect dialect, LLVMBool canThrow);
    LLVMOperandBundleRef LLVMCreateOperandBundle(const char* tag, std::size_t tagLength, LLVMValueRef* arguments,
                                                 unsigned argumentCount);
    void LLVMDisposeOperandBundle(LLVMOperandBundleRef bundle);
    LLVMValueRef LLVMBuildCallWithOperandBundles(LLVMBuilderRef builder, LLVMTypeRef functionType,
                                                 LLVMValueRef function, LLVMValueRef* arguments, unsigned argumentCount,
                                                 LLVMOperandBundleRef* bundles, unsigned bundleCount, const char* name);
    LLVMValueRef LLVMBuildInvoke2(LLVMBuilderRef builder, LLVMTypeRef functionType, LLVMValueRef function,
                                  LLVMValueRef* arguments, unsigned argumentCount, LLVMBasicBlockRef normalBlock,
                                  LLVMBasicBlockRef unwindBlock, const char* name);
    LLVMValueRef LLVMBuildInvokeWithOperandBundles(LLVMBuilderRef builder, LLVMTypeRef functionType,
                                                   LLVMValueRef function, LLVMValueRef* arguments,
                                                   unsigned argumentCount, LLVMBasicBlockRef normalBlock,
                                                   LLVMBasicBlockRef unwindBlock, LLVMOperandBundleRef* bundles,
                                                   unsigned bundleCount, const char* name);
    LLVMValueRef LLVMBuildCatchSwitch(LLVMBuilderRef builder, LLVMValueRef parentPad, LLVMBasicBlockRef unwindBlock,
                                      unsigned handlerCount, const char* name);
    void LLVMAddHandler(LLVMValueRef catchSwitch, LLVMBasicBlockRef handlerBlock);
    LLVMValueRef LLVMBuildCatchPad(LLVMBuilderRef builder, LLVMValueRef catchSwitch, LLVMValueRef* arguments,
                                   unsigned argumentCount, const char* name);
    LLVMValueRef LLVMBuildCatchRet(LLVMBuilderRef builder, LLVMValueRef catchPad, LLVMBasicBlockRef targetBlock);
    LLVMValueRef LLVMBuildCleanupPad(LLVMBuilderRef builder, LLVMValueRef parentPad, LLVMValueRef* arguments,
                                     unsigned argumentCount, const char* name);
    LLVMValueRef LLVMBuildCleanupRet(LLVMBuilderRef builder, LLVMValueRef cleanupPad, LLVMBasicBlockRef unwindBlock);
    LLVMValueRef LLVMBuildPhi(LLVMBuilderRef builder, LLVMTypeRef type, const char* name);
    void LLVMAddIncoming(LLVMValueRef phi, LLVMValueRef* incomingValues, LLVMBasicBlockRef* incomingBlocks,
                         unsigned incomingCount);
    LLVMValueRef LLVMBuildBr(LLVMBuilderRef builder, LLVMBasicBlockRef target);
    LLVMValueRef LLVMBuildCondBr(LLVMBuilderRef builder, LLVMValueRef condition, LLVMBasicBlockRef trueBlock,
                                 LLVMBasicBlockRef falseBlock);
    // `switch`. `caseCount` is only a CAPACITY HINT for LLVM's operand reservation -- the cases are
    // whatever LLVMAddCase adds afterwards, so a wrong hint costs a reallocation, never correctness.
    // `defaultBlock` is mandatory: a switch with no `default` section passes the block that follows the
    // switch, which is exactly "an unmatched value skips the statement".
    LLVMValueRef LLVMBuildSwitch(LLVMBuilderRef builder, LLVMValueRef value, LLVMBasicBlockRef defaultBlock,
                                 unsigned caseCount);
    void LLVMAddCase(LLVMValueRef switchInstruction, LLVMValueRef onValue, LLVMBasicBlockRef target);
    LLVMValueRef LLVMBuildRet(LLVMBuilderRef builder, LLVMValueRef value);
    LLVMValueRef LLVMBuildRetVoid(LLVMBuilderRef builder);
    LLVMValueRef LLVMBuildUnreachable(LLVMBuilderRef builder);
}
} // namespace nativesharp::llvm_api

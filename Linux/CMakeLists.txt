cmake_minimum_required(VERSION 3.25)

cmake_policy(SET CMP0091 NEW)

project(
    NativeSharp
    VERSION 1.0.0
    DESCRIPTION "NativeSharp compiler"
    LANGUAGES C CXX)

# NativeSharp is distributed as a standalone Windows x64 compiler. Keep the Microsoft C/C++
# runtime inside every binary built by this project; in particular, nsc.exe must not require the
# VC++ Redistributable on the destination machine. The qualified LLVM 23 static libraries use the
# release static CRT even in developer configurations, so Debug keeps iterator ABI 0 as well.

option(NSC_ENABLE_CPP_INTEROP "Enable integration with Clang for C and C++ interoperability" OFF)
option(NSC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
# EN: NSLink and NSAsm, the linker and the assembler of NativeSharp products. The Linux compiler links ELF
#     executables with LLD inside nsc; these settings keep the external tools configurable for when they are used.
# ES: NSLink y NSAsm, el enlazador y el ensamblador de los productos NativeSharp. El compilador de Linux enlaza los
#     ejecutables ELF con LLD dentro de nsc; estas opciones dejan configurables las herramientas externas.
set(NSC_NSLINK_EXECUTABLE "" CACHE FILEPATH
    "NSLink executable used by generated NativeSharp build products")
set(NSC_NSLINK_ROOT "" CACHE PATH
    "NSLink source or installation root used to locate nslink.exe")
if(NSC_NSLINK_EXECUTABLE STREQUAL "" AND DEFINED ENV{NSC_LINKER})
    set(NSC_NSLINK_EXECUTABLE "$ENV{NSC_LINKER}" CACHE FILEPATH
        "NSLink executable used by generated NativeSharp build products" FORCE)
endif()
if(NSC_NSLINK_EXECUTABLE STREQUAL "" AND DEFINED ENV{NSLINK_EXE})
    set(NSC_NSLINK_EXECUTABLE "$ENV{NSLINK_EXE}" CACHE FILEPATH
        "NSLink executable used by generated NativeSharp build products" FORCE)
endif()
if(NSC_NSLINK_ROOT STREQUAL "" AND DEFINED ENV{NSLINK_ROOT})
    set(NSC_NSLINK_ROOT "$ENV{NSLINK_ROOT}" CACHE PATH
        "NSLink source or installation root used to locate nslink.exe" FORCE)
endif()
if(NSC_NSLINK_EXECUTABLE STREQUAL "")
    get_filename_component(NSC_WORKSPACE_ROOT "${CMAKE_SOURCE_DIR}" DIRECTORY)
    set(NSC_NSLINK_SEARCH_ROOTS "${NSC_WORKSPACE_ROOT}/nslink-devel")
    if(NOT NSC_NSLINK_ROOT STREQUAL "")
        list(PREPEND NSC_NSLINK_SEARCH_ROOTS "${NSC_NSLINK_ROOT}")
    endif()
    set(NSC_NSLINK_SEARCH_HINTS "")
    foreach(NSC_NSLINK_SEARCH_ROOT IN LISTS NSC_NSLINK_SEARCH_ROOTS)
        list(APPEND NSC_NSLINK_SEARCH_HINTS
            "${NSC_NSLINK_SEARCH_ROOT}"
            "${NSC_NSLINK_SEARCH_ROOT}/bin/release"
            "${NSC_NSLINK_SEARCH_ROOT}/bin/debug"
            "${NSC_NSLINK_SEARCH_ROOT}/build-release/bin"
            "${NSC_NSLINK_SEARCH_ROOT}/build-debug/bin")
    endforeach()
    find_program(NSC_NSLINK_EXECUTABLE NAMES nslink HINTS ${NSC_NSLINK_SEARCH_HINTS})
endif()
set(NSC_NSASM_EXECUTABLE "" CACHE FILEPATH
    "NSAsm executable, the assembler of NativeSharp products")
# EN: The Linux compiler: its default target is linux-x64 and it builds only the Linux platform box in
#     src/Platform/Linux.
# ES: El compilador de Linux: su destino por defecto es linux-x64 y solo compila la caja de Linux en
#     src/Platform/Linux.
set(NSC_DEFAULT_TARGET "linux-x64")
set(NSC_PLATFORM_BOX "Linux")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlatformLinux.cmake")
# EN: Common code still reads COFF objects and archives (Windows runtime library, DLL names of C/C++ import
#     libraries), so their readers stay in the build until that code is removed.
# ES: El codigo comun aun lee objetos y archivos COFF (biblioteca de runtime de Windows, nombres DLL de import
#     libraries C/C++), asi que sus lectores siguen en el build hasta que se quite ese codigo.
list(APPEND NSC_PLATFORM_LINKER_SOURCES src/Linker/CoffArchiveVerifier.cpp)
set(NSC_HOST_LINKAGE "STATIC" CACHE STRING
    "LLVM linkage for nsc.exe: STATIC (distributable) or DYNAMIC (development only)")
set_property(CACHE NSC_HOST_LINKAGE PROPERTY STRINGS STATIC DYNAMIC)
string(TOUPPER "${NSC_HOST_LINKAGE}" NSC_HOST_LINKAGE)
if(NOT NSC_HOST_LINKAGE MATCHES "^(STATIC|DYNAMIC)$")
    message(FATAL_ERROR "NSC_HOST_LINKAGE must be STATIC or DYNAMIC")
endif()
set(NSC_HOST_OPTIMIZATION "O2" CACHE STRING
    "Optimization used to build the native nsc.exe host: O0, O1, O2 or O3")
set_property(CACHE NSC_HOST_OPTIMIZATION PROPERTY STRINGS O0 O1 O2 O3)
string(TOUPPER "${NSC_HOST_OPTIMIZATION}" NSC_HOST_OPTIMIZATION)
if(NOT NSC_HOST_OPTIMIZATION MATCHES "^O[0-3]$")
    message(FATAL_ERROR "NSC_HOST_OPTIMIZATION must be O0, O1, O2 or O3")
endif()
set(NSC_BUILD_ID_OVERRIDE "" CACHE STRING
    "Fixed 16-digit lowercase hexadecimal build id; reserved for reproducibility gates")
if(NOT NSC_BUILD_ID_OVERRIDE STREQUAL "")
    string(LENGTH "${NSC_BUILD_ID_OVERRIDE}" NSC_BUILD_ID_OVERRIDE_LENGTH)
    if(NOT NSC_BUILD_ID_OVERRIDE_LENGTH EQUAL 16 OR
       NOT NSC_BUILD_ID_OVERRIDE MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR
            "NSC_BUILD_ID_OVERRIDE must contain exactly 16 lowercase hexadecimal digits")
    endif()
endif()
set(NSC_BUILD_ID_OVERRIDE_ARGUMENT)
if(NOT NSC_BUILD_ID_OVERRIDE STREQUAL "")
    set(NSC_BUILD_ID_OVERRIDE_ARGUMENT
        "-DNSC_BUILD_ID_OVERRIDE=${NSC_BUILD_ID_OVERRIDE}")
endif()

# CC1-000 / version de build. La version compatible es estable; la identidad visible cambia en
# CADA construccion real de nsc, incluso en un build incremental que no vuelve a configurar CMake.
# `nsc_build_identity` es un target siempre desactualizado y nsc_basic depende de el. Solo
# Version.cpp incluye el header generado: asi no existe una carrera con los muchos tests que
# incluyen Version.h y tampoco se obliga a recompilar todo el frontend por cambiar un string.
set(NSC_COMPILER_RELEASE_VERSION "${PROJECT_VERSION}")
set(NSC_COMPILER_VERSION_BASE "${NSC_COMPILER_RELEASE_VERSION}")
set(NSC_GENERATED_BASIC_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/nativesharp/Basic")
set(NSC_GENERATED_BUILD_ID_HEADER "${NSC_GENERATED_BASIC_DIR}/BuildId.h")
set(NSC_BUILD_ID_GENERATOR "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateBuildIdentity.cmake")
set(NSC_BUILD_ID_TEMPLATE "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Basic/BuildId.h.in")
file(MAKE_DIRECTORY "${NSC_GENERATED_BASIC_DIR}")

# La copia inicial permite que el primer analisis de dependencias encuentre el header. El target
# de build lo reemplaza justo antes de compilar nsc_driver y esa segunda identidad es la que queda
# dentro del ejecutable.
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_OUTPUT=${NSC_GENERATED_BUILD_ID_HEADER}"
        "-DNSC_TEMPLATE=${NSC_BUILD_ID_TEMPLATE}"
        "-DNSC_VERSION_BASE=${NSC_COMPILER_VERSION_BASE}"
        ${NSC_BUILD_ID_OVERRIDE_ARGUMENT}
        -P "${NSC_BUILD_ID_GENERATOR}"
    RESULT_VARIABLE NSC_INITIAL_BUILD_ID_RESULT)
if(NOT NSC_INITIAL_BUILD_ID_RESULT EQUAL 0)
    message(FATAL_ERROR "No se pudo generar la identidad inicial de nsc")
endif()

add_custom_target(nsc_build_identity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_OUTPUT=${NSC_GENERATED_BUILD_ID_HEADER}"
        "-DNSC_TEMPLATE=${NSC_BUILD_ID_TEMPLATE}"
        "-DNSC_VERSION_BASE=${NSC_COMPILER_VERSION_BASE}"
        ${NSC_BUILD_ID_OVERRIDE_ARGUMENT}
        -P "${NSC_BUILD_ID_GENERATOR}"
    BYPRODUCTS "${NSC_GENERATED_BUILD_ID_HEADER}"
    COMMENT "Generando version unica para esta construccion de nsc"
    VERBATIM)

include_directories("${CMAKE_CURRENT_BINARY_DIR}/generated")
message(STATUS
    "NativeSharp compiler line: ${NSC_COMPILER_RELEASE_VERSION}; "
    "stable identity: ${NSC_COMPILER_VERSION_BASE}+build.<timestamp>.<id>")

# NSC305-C06. Object-cache compatibility is not the identity of one nsc.exe build. The executable
# id intentionally changes on every construction, while this digest changes only when the source
# boundary capable of changing MIR, LLVM lowering, target policy or COFF emission changes. The
# object key still adds LLVM version, target, policy, optimization/debug mode and exact MIR/IR.
set(NSC_CODEGEN_IDENTITY_TEMPLATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/LLVM/CodegenIdentity.h.in")
set(NSC_GENERATED_CODEGEN_IDENTITY_HEADER
    "${CMAKE_CURRENT_BINARY_DIR}/generated/nativesharp/LLVM/CodegenIdentity.h")
file(GLOB_RECURSE NSC_CODEGEN_IDENTITY_INPUTS CONFIGURE_DEPENDS LIST_DIRECTORIES false
    "${CMAKE_CURRENT_SOURCE_DIR}/src/AST/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/AST/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Language/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Language/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Frontend/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Frontend/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Target/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Target/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/LLVM/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/LLVM/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Runtime/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Runtime/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Linker/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Linker/*"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/*")
list(SORT NSC_CODEGEN_IDENTITY_INPUTS)
# CONFIGURE_DEPENDS above only notices added or removed files. Editing one of these inputs must
# also re-run configure; otherwise the identity keeps the old digest and the artifact cache accepts
# objects produced by the previous code.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${NSC_CODEGEN_IDENTITY_INPUTS})
set(NSC_CODEGEN_IDENTITY_MATERIAL "NSC-CODEGEN-CACHE-IDENTITY 1\n")
foreach(NSC_CODEGEN_IDENTITY_INPUT IN LISTS NSC_CODEGEN_IDENTITY_INPUTS)
    file(SHA256 "${NSC_CODEGEN_IDENTITY_INPUT}" NSC_CODEGEN_IDENTITY_INPUT_SHA256)
    file(RELATIVE_PATH NSC_CODEGEN_IDENTITY_RELATIVE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${NSC_CODEGEN_IDENTITY_INPUT}")
    file(TO_CMAKE_PATH "${NSC_CODEGEN_IDENTITY_RELATIVE}" NSC_CODEGEN_IDENTITY_RELATIVE)
    string(APPEND NSC_CODEGEN_IDENTITY_MATERIAL
        "${NSC_CODEGEN_IDENTITY_RELATIVE} ${NSC_CODEGEN_IDENTITY_INPUT_SHA256}\n")
endforeach()
string(SHA256 NSC_CODEGEN_CACHE_IDENTITY "${NSC_CODEGEN_IDENTITY_MATERIAL}")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/nativesharp/LLVM")
configure_file(
    "${NSC_CODEGEN_IDENTITY_TEMPLATE}"
    "${NSC_GENERATED_CODEGEN_IDENTITY_HEADER}"
    @ONLY)
message(STATUS "NativeSharp codegen cache identity: ${NSC_CODEGEN_CACHE_IDENTITY}")

# Organizacion explicita de la salida del build, dentro de ${CMAKE_BINARY_DIR} (el directorio
# que le pasas a "cmake -B"), no en otro lado y no por accidente de donde CMake decida ponerla
# por defecto:
#
#   build/bin/    -- nsc (el compilador). Unico ejecutable "de producto" de este proyecto.
#   build/lib/    -- las librerias estaticas internas (incluidas nsc_basic, nsc_compilation,
#                    nsc_target, nsc_frontend, nsc_language_service, backend y driver) -- .a en
#                    Linux/macOS, .lib en Windows/MSVC. Estas variables tambien cubren
#                    CMAKE_LIBRARY_OUTPUT_DIRECTORY (.so/.dll si alguna vez se agrega una
#                    libreria compartida) e IMPORTED_IMPLIB en Windows.
#
# CMAKE_ARCHIVE_OUTPUT_DIRECTORY / CMAKE_LIBRARY_OUTPUT_DIRECTORY se fijan UNA sola vez aqui,
# antes de cualquier add_library(), y aplican a todas sin excepcion -- no hay split como con los
# ejecutables porque aqui no hace falta separar "producto" de "test", todas son librerias
# internas del propio compilador.
#
# CMAKE_RUNTIME_OUTPUT_DIRECTORY (ejecutables) SI cambia de valor una segunda vez mas abajo,
# justo antes del primer add_executable() de test (ver el bloque "if(NSC_BUILD_TESTS)"), porque
# ahi si hace falta separar nsc de los tests. CMake lee el valor ACTUAL de cada variable
# "*_OUTPUT_DIRECTORY" en el momento de declarar cada add_executable()/add_library() -- por eso
# alcanza con reasignarlas por bloque, sin tocar ninguna de las decenas de llamadas a
# add_executable/add_library/nsc_add_unit_test que vienen despues.
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

function(nsc_enable_warnings target_name)
    target_compile_options(${target_name} PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow)
    if(NSC_WARNINGS_AS_ERRORS)
        target_compile_options(${target_name} PRIVATE -Werror)
    endif()
endfunction()

# EN: Services of the host that runs nsc, chosen by the host and not by the target (HostSystem.h).
# ES: Servicios del host que ejecuta nsc, elegidos por el host y no por el destino (HostSystem.h).
set(NSC_HOST_SYSTEM_SOURCE src/Basic/Host/Posix/HostSystem.cpp)
add_library(nsc_basic STATIC
    src/Basic/ArtifactTransaction.cpp
    src/Basic/Version.cpp
    ${NSC_HOST_SYSTEM_SOURCE})

target_include_directories(nsc_basic PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_features(nsc_basic PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_basic)
add_dependencies(nsc_basic nsc_build_identity)

add_library(nsc_compilation STATIC
    src/Language/AbiSemantics.cpp
    src/Language/AggregateSemantics.cpp
    src/Language/CallableSemantics.cpp
    src/Language/CheckedLayoutArithmetic.cpp
    src/Language/CompatibilitySemantics.cpp
    src/Language/CrossModuleLifetime.cpp
    src/Language/CoroutineSemantics.cpp
    src/Language/ErrorSemantics.cpp
    src/Language/MetaprogrammingSemantics.cpp
    src/Language/ModuleSemantics.cpp
    src/Language/NumericSemantics.cpp
    src/Language/Internal/BuiltinStaticInterpolationHandler.cpp
    src/Language/ExpressionErgonomics.cpp
    src/Language/GenericSemantics.cpp
    src/Language/IterationSemantics.cpp
    src/Language/IntegrationQuality.cpp
    src/Language/MemoryModel.cpp
    src/Language/LanguageSurface.cpp
    src/Language/OwnershipSemantics.cpp
    src/Language/ReleaseSemantics.cpp
    src/Language/SmartPointerSemantics.cpp
    src/Language/SumTypeSemantics.cpp
    src/Language/TraitSemantics.cpp
    src/Driver/CompilationJobPolicy.cpp
    src/Driver/CompilationWorkerPool.cpp
    src/Driver/CompilationGraphScheduler.cpp
    src/Compilation/SimpleXmlParser.cpp
    src/Compilation/SdkManifest.cpp
    src/Compilation/GlobPattern.cpp
    src/Compilation/Project.cpp
    src/Compilation/ProjectSourceSet.cpp
    src/Compilation/ImplicitProjectRegistry.cpp
    src/Compilation/ProjectLoader.cpp
    src/Compilation/PrecompiledProductSidecarPath.cpp
    src/Compilation/ProjectDumper.cpp
    src/Compilation/VerifiedLibraryMetadataCache.cpp
    src/Compilation/LibraryMetadataRepositoryEntry.cpp
    src/Compilation/LibraryMetadataRepository.cpp
    src/Compilation/CompilationBundleCache.cpp
    src/Compilation/CompilationInputManifest.cpp
    src/Compilation/FileDigestCache.cpp
    src/Compilation/ProjectGraph.cpp
    src/Compilation/ProjectGraphLoader.cpp
    src/Compilation/ProjectGraphDumper.cpp
    src/Compilation/TypeIdentity.cpp
    src/Compilation/PartialTypeAggregator.cpp)

target_include_directories(nsc_compilation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# EN: The library metadata repository, its verified cache and the bundle cache use the compiler
#     build identity and transactional file writes from nsc_basic; ProjectCompilation (nsc_frontend)
#     owns a CompilationGraphScheduler, which lives here next to CompilationWorkerPool. Without
#     these, every test that links nsc_frontend without nsc_driver failed to link (audit
#     2026-10-22, H13).
# ES: El repositorio de metadata, su cache verificada y la cache de bundles usan la identidad de
#     build y las escrituras transaccionales de nsc_basic; ProjectCompilation (nsc_frontend) tiene
#     un CompilationGraphScheduler, que vive aqui junto a CompilationWorkerPool. Sin esto, toda
#     prueba que enlazaba nsc_frontend sin nsc_driver no enlazaba (auditoria 2026-10-22, H13).
# EN: The project loader keeps the Compile items of the default target (TargetInfo::DefaultX64).
# ES: El cargador de proyectos conserva los elementos Compile del destino por defecto (TargetInfo::DefaultX64).
target_link_libraries(nsc_compilation PUBLIC nsc_basic nsc_target)
target_compile_features(nsc_compilation PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_compilation)

add_library(nsc_target STATIC
    src/Target/TargetInfo.cpp
    src/Target/TargetDataLayout.cpp
    src/Target/BitFieldAccessUnits.cpp
    ${NSC_PLATFORM_TARGET_SOURCES})

target_include_directories(nsc_target PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(nsc_target PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_target)

add_library(nsc_frontend STATIC
    src/Frontend/CppDiagnosticAdapter.cpp
    src/Basic/Sha256.cpp
    src/Source/SourceFile.cpp
    src/Source/SourceAccessRecording.cpp
    src/Source/SourceManager.cpp
    src/Diagnostics/Diagnostic.cpp
    src/Diagnostics/DiagnosticEngine.cpp
    src/Diagnostics/DiagnosticRenderer.cpp
    src/Lexer/Token.cpp
    src/Lexer/TokenKind.cpp
    src/Lexer/TokenDumper.cpp
    src/Lexer/Lexer.cpp
    src/AST/AstArena.cpp
    src/AST/AstNode.cpp
    src/AST/AstNodeKind.cpp
    src/AST/TypeSyntax.cpp
    src/AST/AstDumper.cpp
    src/Parser/Parser.cpp
    src/Parser/ParserContinuationCoordinator.cpp
    src/Parser/ParserContext.cpp
    src/Parser/DeclarationParser.cpp
    src/Parser/MemberParser.cpp
    src/Parser/TypeParser.cpp
    src/Parser/StatementParser.cpp
    src/Parser/ExpressionParser.cpp
    src/Parser/PatternParser.cpp
    src/Parser/GenericSyntaxParser.cpp
    src/Parser/AttributeParser.cpp
    src/Parser/KnownGenericTypeScope.cpp
    src/Parser/Internal/ConditionDeclarationBinding.cpp
    src/Parser/Internal/ExpressionIterationMachine.cpp
    src/Parser/Internal/ExpressionParsingSupport.cpp
    src/Parser/Internal/MatchExpressionPatternAnalyzer.cpp
    src/Parser/Internal/PatternAlternativeExpander.cpp
    src/Parser/Internal/PatternIterationParser.cpp
    src/Parser/Internal/PostfixIterationMachine.cpp
    src/Parser/Internal/StructuredControlParser.cpp
    src/Parser/Internal/ParseContinuation/ControlFlow.cpp
    src/Parser/Internal/ParseContinuation/Exceptions.cpp
    src/Parser/Internal/ParseContinuation/Expressions.cpp
    src/Parser/Internal/ParseContinuation/Scopes.cpp
    src/Parser/Internal/ParseContinuation/Statements.cpp
    src/Sema/Semantic/Constants.cpp
    src/Sema/Semantic/Declarations.cpp
    src/Sema/Semantic/Expressions.cpp
    src/Sema/Semantic/Statements.cpp
    src/Sema/Semantic/Types.cpp
    src/Sema/OwnershipKind.cpp
    src/Sema/TypeKind.cpp
    src/Sema/Type.cpp
    src/Sema/TypeContext.cpp
    src/Sema/SymbolKind.cpp
    src/Sema/Symbol.cpp
    src/Sema/Scope.cpp
    src/Sema/ConstantValue.cpp
    src/Sema/ConversionKind.cpp
    src/Sema/SemanticModel.cpp
    src/Sema/SymbolDumper.cpp
    src/Sema/SemanticAnalyzer.cpp
    src/Sema/SemanticDumper.cpp
    src/HIR/HirNodeKind.cpp
    src/HIR/HirNode.cpp
    src/HIR/HirArena.cpp
    src/HIR/HirBuilder.cpp
    src/HIR/HirDumper.cpp
    src/HIR/HirVerifier.cpp
    src/MIR/MirOpcode.cpp
    src/MIR/MirValue.cpp
    src/MIR/MirInstruction.cpp
    src/MIR/MirBlock.cpp
    src/MIR/MirGlobal.cpp
    src/MIR/MirFunction.cpp
    src/MIR/MirModule.cpp
    src/MIR/MirArena.cpp
    src/MIR/MirBuilder.cpp
    src/MIR/MirDumper.cpp
    src/MIR/MirVerifier.cpp
    src/CFG/CfgEdgeKind.cpp
    src/CFG/CfgEdge.cpp
    src/CFG/CfgNode.cpp
    src/CFG/CfgFunction.cpp
    src/CFG/CfgModule.cpp
    src/CFG/CfgArena.cpp
    src/CFG/CfgTraversal.cpp
    src/CFG/CfgBuilder.cpp
    src/CFG/CfgDumper.cpp
    src/CFG/CfgVerifier.cpp
    src/Dominance/DominatorTreeNode.cpp
    src/Dominance/DominatorTree.cpp
    src/Dominance/DominanceFrontier.cpp
    src/Dominance/DominanceFunction.cpp
    src/Dominance/DominanceModule.cpp
    src/Dominance/DominanceArena.cpp
    src/Dominance/DominanceBuilder.cpp
    src/Dominance/DominanceDumper.cpp
    src/Dominance/DominanceVerifier.cpp
    src/SSA/SsaFunction.cpp
    src/SSA/SsaModule.cpp
    src/SSA/SsaArena.cpp
    src/SSA/SsaPromotability.cpp
    src/SSA/SsaBuilder.cpp
    src/SSA/SsaDumper.cpp
    src/SSA/SsaVerifier.cpp
    src/Passes/PreservedAnalyses.cpp
    src/Passes/PassRequirements.cpp
    src/Passes/PassContext.cpp
    src/Passes/OptimizationModule.cpp
    src/Passes/OptimizationArena.cpp
    src/Passes/OptimizationBuilder.cpp
    src/Passes/AnalysisManager.cpp
    src/Passes/MirEffectClassifier.cpp
    src/Passes/MirRewriter.cpp
    src/Passes/ConstantFolder.cpp
    src/Passes/OptimizationVerifier.cpp
    src/Passes/PhiSimplificationPass.cpp
    src/Passes/CopyPropagationPass.cpp
    src/Passes/ConstantPropagationPass.cpp
    src/Passes/DeadCodeEliminationPass.cpp
    src/Passes/SimplifyControlFlowPass.cpp
    src/Passes/PassManager.cpp
    src/Passes/OptimizationDumper.cpp
    src/Passes/PassPipelineDumper.cpp
    src/Frontend/FrontendCompilation.cpp
    src/Frontend/CompilationStage.cpp
    src/Frontend/StageBoundaryVerifier.cpp
    src/Frontend/EnumUnderlyingType.cpp
    src/Frontend/Internal/IntegerExpression.cpp
    src/Frontend/Internal/ComptimeFunctionEvaluator.cpp
    src/Frontend/Internal/ProjectPhaseTimer.cpp
    src/Frontend/Internal/IndexShadowMismatch.cpp
    src/Frontend/Internal/SpecializationWaveTimer.cpp
    src/Frontend/Internal/EnumConstResolver.cpp
    src/Frontend/Cache/CacheEntryStore.cpp
    src/Frontend/Cache/CachePayloadReader.cpp
    src/Frontend/Cache/CachePayloadWriter.cpp
    src/Frontend/Internal/CloneDepthGuard.cpp
    src/Frontend/Internal/EnumInitializerResolver.cpp
    src/Frontend/ComptimeEngine.cpp
    src/Frontend/MacroExpansionEngine.cpp
    src/Frontend/PrecompiledSyntaxNodeIndex.cpp
    src/Frontend/Snapshot/ClassMemberSnapshotCodec.cpp
    src/Frontend/Snapshot/MemberSnapshotCapture.cpp
    src/Frontend/Snapshot/ModelReferenceSnapshotCodec.cpp
    src/Frontend/Snapshot/NameSnapshotCapture.cpp
    src/Frontend/Snapshot/NamespaceMemberSnapshotCapture.cpp
    src/Frontend/Snapshot/NamespaceMemberSnapshotCodec.cpp
    src/Frontend/Snapshot/PrecompiledSnapshotReader.cpp
    src/Frontend/Snapshot/PrecompiledSnapshotValidation.cpp
    src/Frontend/Snapshot/PrecompiledSnapshotWriter.cpp
    src/Frontend/Snapshot/SnapshotCodecSupport.cpp
    src/Frontend/Snapshot/SnapshotTypeEligibility.cpp
    src/Frontend/Snapshot/TypeModelSnapshotCapture.cpp
    src/Frontend/ProjectSyntaxUnit.cpp
    src/Frontend/NamespaceSymbol.cpp
    src/Frontend/QualifiedNameLadder.cpp
    src/Frontend/ProjectGenericConstraintModel.cpp
    src/Frontend/ProjectGenericModel.cpp
    src/Frontend/Generics/GenericModelSupport.cpp
    src/Frontend/Generics/Support/TemplateClassification.cpp
    src/Frontend/Generics/Support/TemplateSpelling.cpp
    src/Frontend/Generics/Support/ConstGenericArguments.cpp
    src/Frontend/Generics/Support/GenericPatterns.cpp
    src/Frontend/Generics/TraitImplementationMerger.cpp
    src/Frontend/Generics/AssociatedItemCollector.cpp
    src/Frontend/Generics/TypeAliasExpander.cpp
    src/Frontend/Generics/Cache/TemplateCatalogCodec.cpp
    src/Frontend/Generics/Cache/TemplateCacheBridge.cpp
    src/Frontend/Generics/TemplateCollector.cpp
    src/Frontend/Generics/GenericLambdaSpecializer.cpp
    src/Frontend/Generics/GenericNodeProcessor.cpp
    src/Frontend/Generics/TypeDemandScheduler.cpp
    src/Frontend/Generics/GenericTypeInference.cpp
    src/Frontend/Generics/GenericCallInference.cpp
    src/Frontend/Generics/TemplateResolver.cpp
    src/Frontend/Generics/SpecializationExecutor.cpp
    src/Frontend/Generics/GenericCloner.cpp
    src/Frontend/Generics/TypeSpellingAndVisibility.cpp
    src/Frontend/Generics/TemplateDependencyCollector.cpp
    src/Frontend/GenericTelemetry.cpp
    src/Frontend/ProjectGenericModelDumper.cpp
    src/Frontend/TemplateParseCache.cpp
    src/Frontend/Cache/SyntaxProductCacheCodec.cpp
    src/Frontend/ProjectOpaqueResultModel.cpp
    src/Frontend/ProjectNameLookup.cpp
    src/Frontend/NameLookup/ProjectSetup.cpp
    src/Frontend/NameLookup/SnapshotInstallation.cpp
    src/Frontend/NameLookup/SnapshotDeclarations.cpp
    src/Frontend/NameLookup/QualifiedNamespaces.cpp
    src/Frontend/NameLookup/QualifiedTypeNames.cpp
    src/Frontend/NameLookup/ExpressionNames.cpp
    src/Frontend/NameLookup/CandidateCollection.cpp
    src/Frontend/NameLookup/NameDiagnostics.cpp
    src/Frontend/NameLookup/TypePredeclarations.cpp
    src/Frontend/NameLookup/TypeAggregation.cpp
    src/Frontend/NameLookup/Reexports.cpp
    src/Frontend/NameLookup/SyntaxBinding.cpp
    src/Frontend/NameLookup/BuiltinTypeValidation.cpp
    src/Frontend/NameLookup/TypeResolutionDiagnostics.cpp
    src/Frontend/NameLookup/TypeVisibility.cpp
    src/Frontend/ProjectNameLookupDumper.cpp
    src/Frontend/PrecompiledMemberIdentityIndex.cpp
    src/Frontend/ProjectMemberModel.cpp
    src/Frontend/MemberModel/AnonymousMemberPromotion.cpp
    src/Frontend/MemberModel/BuildAndDeclaration.cpp
    src/Frontend/MemberModel/BuildSupport.cpp
    src/Frontend/MemberModel/CallableMembers.cpp
    src/Frontend/MemberModel/EnumMemberCollection.cpp
    src/Frontend/MemberModel/MemberBodyScan.cpp
    src/Frontend/MemberModel/MemberCollection.cpp
    src/Frontend/MemberModel/MemberInitialization.cpp
    src/Frontend/MemberModel/OwnershipQueries.cpp
    src/Frontend/MemberModel/SnapshotMembers.cpp
    src/Frontend/MemberModel/TypeIdentity.cpp
    src/Frontend/ProjectNamespaceFunctionModel.cpp
    src/Frontend/ProjectNamespaceFunctionSnapshots.cpp
    src/Frontend/ProjectMemberModelDumper.cpp
    src/Frontend/ProjectInheritanceModel.cpp
    src/Frontend/ProjectInheritanceSnapshots.cpp
    src/Frontend/ProjectInheritanceModelDumper.cpp
    src/Frontend/ProjectInterfaceModel.cpp
    src/Frontend/ProjectInterfaceSnapshots.cpp
    src/Frontend/ProjectInterfaceModelDumper.cpp
    src/Frontend/ProjectMemberAccessibility.cpp
    src/Frontend/ProjectVirtualDispatchModel.cpp
    src/Frontend/ProjectVirtualDispatchSnapshots.cpp
    src/Frontend/ProjectVirtualDispatchModelDumper.cpp
    src/Frontend/ProjectDestructionModel.cpp
    src/Frontend/ProjectDestructionSnapshots.cpp
    src/Frontend/ProjectDestructionModelDumper.cpp
    src/Frontend/ProjectTypeConversion.cpp
    src/Frontend/ProjectIntegerEvaluator.cpp
    src/Frontend/ProjectConversionClassifier.cpp
    src/Frontend/ProjectCallableBindingIndex.cpp
    src/Frontend/ProjectCallableAnalysisContext.cpp
    src/Frontend/ProjectCallableAnalysisResult.cpp
    src/Frontend/ProjectCallableResultMerger.cpp
    src/Frontend/ProjectCallableWaveReducer.cpp
    src/Frontend/ProjectCallableWaveScheduler.cpp
    src/Frontend/Bodies/MethodBodyBuildCoordinator.cpp
    src/Frontend/Bodies/BodyScopeAndFlow.cpp
    src/Frontend/Bodies/ExpressionAnalyzer.cpp
    src/Frontend/Bodies/CallAnalyzer.cpp
    src/Frontend/Bodies/MemberAccessAnalyzer.cpp
    src/Frontend/Bodies/AssignmentAnalyzer.cpp
    src/Frontend/Bodies/ConstructionAnalyzer.cpp
    src/Frontend/Bodies/PatternAnalyzer.cpp
    src/Frontend/Bodies/OwnershipAnalyzer.cpp
    src/Frontend/Bodies/EscapeAnalyzer.cpp
    src/Frontend/Bodies/ClassReceiverEffectAnalysis.cpp
    src/Frontend/Bodies/StorageViewCallInference.cpp
    src/Frontend/Bodies/ArrayReferenceLatePathProof.cpp
    src/Frontend/Bodies/ArrayReferenceFieldEffects.cpp
    src/Frontend/Bodies/StatementAnalyzer.cpp
    src/Frontend/Bodies/CarrierResolver.cpp
    src/Frontend/Bodies/ConstantExpressionClassifier.cpp
    src/Frontend/Bodies/ConversionAndPassKindChecks.cpp
    src/Frontend/Bodies/DefiniteAssignmentAnalyzer.cpp
    src/Frontend/Bodies/ExpressionAnalysisSupport.cpp
    src/Frontend/Bodies/IdentifierAnalyzer.cpp
    src/Frontend/Bodies/LambdaDelegateBinder.cpp
    src/Frontend/Bodies/LoopExpressionAnalyzer.cpp
    src/Frontend/Bodies/MethodBodyBindingRecorder.cpp
    src/Frontend/Bodies/MethodBodyCallableLifecycle.cpp
    src/Frontend/Bodies/DeclaredErrorAnalysis.cpp
    src/Frontend/Bodies/MethodBodyInternals.cpp
    src/Frontend/Bodies/MethodBodyKindNames.cpp
    src/Frontend/Bodies/MethodBodyTypeQueries.cpp
    src/Frontend/Bodies/OperatorExpressionAnalyzer.cpp
    src/Frontend/Bodies/OverloadCandidateRanking.cpp
    src/Frontend/Bodies/TypeKeyPredicates.cpp
    src/Frontend/Bodies/ExpressionCore/AccessAndCallExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/CollectionExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/ConstructionAndLifetimeExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/ConversionExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/ExpressionDispatch.cpp
    src/Frontend/Bodies/ExpressionCore/IndexAndRangeExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/MoveExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/OperatorAndConditionalExpressions.cpp
    src/Frontend/Bodies/ExpressionCore/PrimaryExpressions.cpp
    src/Frontend/Bodies/Support/IntegralConstantArithmetic.cpp
    src/Frontend/Bodies/Support/OperatorClassification.cpp
    src/Frontend/Bodies/Support/OwnershipArgumentClassification.cpp
    src/Frontend/Bodies/Support/OwnershipFlowSnapshotQueries.cpp
    src/Frontend/Internal/Stage37ConstantValue.cpp
    src/Frontend/ProjectMethodBodyModel.cpp
    src/Frontend/ProjectReferenceEscapeEvaluator.cpp
    src/Frontend/ProjectMethodBodyModelDumper.cpp
    src/Frontend/ProjectConstructionModel.cpp
    src/Frontend/ProjectConstructionSnapshots.cpp
    src/Frontend/ConstructionModel/ImplicitDefaultConstructors.cpp
    src/Frontend/ConstructionModel/ConstructorInitializers.cpp
    src/Frontend/ConstructionModel/ConstructionBinding.cpp
    src/Frontend/ConstructionModel/ConstructorCandidateEvaluation.cpp
    src/Frontend/ConstructionModel/ConstructionAccessibility.cpp
    src/Frontend/ProjectConstructionModelDumper.cpp
    src/Frontend/ProjectObjectLayoutModel.cpp
    src/Frontend/ProjectObjectLayoutSnapshots.cpp
    src/Frontend/ProjectObjectLayoutModelDumper.cpp
    src/Frontend/ProjectMetaprogrammingModel.cpp
    src/Frontend/HIR/HirBuildCoordinator.cpp
    src/Frontend/HIR/HirAggregateLowering.cpp
    src/Frontend/HIR/HirAsyncLowering.cpp
    src/Frontend/HIR/HirCallLowering.cpp
    src/Frontend/HIR/HirConversion.cpp
    src/Frontend/HIR/HirExpressionMachine.cpp
    src/Frontend/HIR/HirExceptionAndCleanup.cpp
    src/Frontend/HIR/HirFunctionLowerer.cpp
    src/Frontend/HIR/HirModelFacade.cpp
    src/Frontend/HIR/HirStatementMachine.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirAggregateCrossFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirAssignmentFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCallFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirChildSyntaxSelection.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionAccessFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionAssignmentFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionConstructionFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionCoreCallFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionSimpleFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionStatementFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionTerminalFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCompletionValueFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirConstructionFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirCoreCallFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirDeclarationFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirExpressionClassifier.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirExpressionScheduler.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirExpressionScheduling.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationAccessFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationAssignmentFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationCallFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationCoreFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationPrimaryFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirInitializationValueFrames.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirLoopBlockFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirLoopFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirMatchFrameLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirNameExpressionLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirStatementContinuationLowering.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirStatementFrameInitialization.cpp
    src/Frontend/HIR/ExpressionStatementMachine/HirSwitchFrameLowering.cpp
    src/Frontend/HIR/HirLoweringSupport.cpp
    src/Frontend/MIR/Internal/MirNodeMachine.cpp
    src/Frontend/MIR/MirCache.cpp
    src/Frontend/MIR/HirCacheIdentity.cpp
    src/Frontend/MIR/MirNodeKindNames.cpp
    src/HIR/Internal/IterativeHirLowering.cpp
    src/LLVM/Internal/IdentityWriter.cpp
    src/Frontend/HIR/HirBindingIndex.cpp
    src/Frontend/ProjectOopHirModelDumper.cpp
    src/Frontend/MIR/MirBuildCoordinator.cpp
    src/Frontend/MIR/MirConstantEvaluator.cpp
    src/Frontend/MIR/MirFunctionLowerer.cpp
    src/Frontend/MIR/MirVerifier.cpp
    src/Frontend/MIR/MirNodeMachine.cpp
    src/Frontend/MIR/MirNodeOwnership.cpp
    src/Frontend/MIR/MirLayoutImporter.cpp
    src/Frontend/ProjectCostExplorer.cpp
    src/Frontend/ProjectOopMirModelDumper.cpp
    src/Frontend/ProjectCompilation.cpp
    src/Frontend/ProjectCompilationSnapshots.cpp
    src/Frontend/ProjectCompilationIndexes.cpp
    src/Frontend/ProjectCompilationLifetime.cpp
    src/Frontend/ProjectCompilationDumper.cpp)

target_include_directories(nsc_frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_frontend PUBLIC nsc_target nsc_compilation)
target_compile_features(nsc_frontend PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_frontend)

add_library(nsc_precompiled STATIC
    src/Interop/Cpp/CppBinaryDependencies.cpp
    src/Compilation/PrecompiledProductCache.cpp
    src/Compilation/PrecompiledProductSidecarCodec.cpp
    src/Compilation/PrecompiledSemanticSnapshotCodec.cpp
    src/Compilation/PrecompiledProjectPreparation.cpp
    src/Compilation/PrecompiledSurfaceDemandCollection.cpp
    src/Compilation/PrecompiledSurfaceReachability.cpp
    src/Driver/PrecompiledSurface/ContractMaterialization.cpp
    src/Driver/PrecompiledSurface/MetadataSourceMapping.cpp
    src/Driver/PrecompiledSurface/PathKeyCaseFolding.cpp
    src/Driver/PrecompiledSurface/PrecompiledSourceGeneration.cpp
    src/Driver/PrecompiledSurface/PrecompiledSurfaceAdapters.cpp
    src/Driver/PublicSurfaceBuilder.cpp
    src/Driver/PublicSurfaceEmitter.cpp
    src/Interop/Internal/ByteReader.cpp
    src/Interop/Internal/ByteWriter.cpp
    src/Interop/Internal/CppCRecordMetadataCodec.cpp
    src/Interop/LibraryMetadata.cpp
    src/Interop/LibraryMetadataCodec.cpp
    src/Interop/LibraryMetadataConstruction.cpp
    src/Interop/LibraryMetadataPayload.cpp
    src/Interop/LibraryMetadataVerification.cpp
    src/Interop/LibraryMetadataMerger.cpp)
target_include_directories(nsc_precompiled PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_precompiled PUBLIC nsc_frontend PRIVATE nsc_basic)
# EN: nsc_frontend loads precompiled semantic snapshots (ProjectCompilationSnapshots.cpp calls
#     PrecompiledSemanticSnapshotCodec::decode), so a target that links only nsc_frontend also needs
#     nsc_precompiled. Both are static libraries; CMake repeats them to resolve the cycle.
# ES: nsc_frontend carga instantaneas semanticas precompiladas (ProjectCompilationSnapshots.cpp llama a
#     PrecompiledSemanticSnapshotCodec::decode), asi que un destino que solo enlaza nsc_frontend tambien
#     necesita nsc_precompiled. Las dos son estaticas; CMake las repite para resolver el ciclo.
target_link_libraries(nsc_frontend PUBLIC nsc_precompiled)
target_compile_features(nsc_precompiled PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_precompiled)

add_library(nsc_language_service STATIC
    src/LanguageService/LanguageService.cpp
    src/LanguageService/Internal/Implementation.cpp
    src/LanguageService/Internal/MemberCompletionAnalysis.cpp
    src/LanguageService/Internal/MemberCompletionResolver.cpp
    src/LanguageService/ProtocolTypes.cpp)

target_include_directories(nsc_language_service PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_language_service PUBLIC nsc_frontend PRIVATE nsc_basic nsc_precompiled)
target_compile_features(nsc_language_service PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_language_service)

# Build-tree contract consumed by the separate A:\nsc-lsp repository. The language server links
# the facade statically; only nsc-lsp.exe is installed in the final NativeSharp distribution.
set_target_properties(nsc_language_service PROPERTIES EXPORT_NAME LanguageService)
set_target_properties(nsc_precompiled PROPERTIES EXPORT_NAME Precompiled)
set_target_properties(nsc_frontend PROPERTIES EXPORT_NAME Frontend)
set_target_properties(nsc_target PROPERTIES EXPORT_NAME Target)
set_target_properties(nsc_compilation PROPERTIES EXPORT_NAME Compilation)
set_target_properties(nsc_basic PROPERTIES EXPORT_NAME Basic)
export(TARGETS
    nsc_language_service
    nsc_precompiled
    nsc_frontend
    nsc_target
    nsc_compilation
    nsc_basic
    NAMESPACE NativeSharp::
    FILE "${CMAKE_CURRENT_BINARY_DIR}/NativeSharpLanguageServiceTargets.cmake")

# Delivery 18: LLVM is a real backend dependency. The distributed Windows compiler links the
# qualified LLVM component archives and their compression dependencies statically; LLVM-C.dll is
# deliberately not a supported fallback there.

# ES: La familia de LLVM contra la que se compila nsc. Se acepta cualquier version menor o de parche
# de esta version mayor (23.0, 23.1, ...). Pasar a otra familia de LLVM es cambiar este valor.
# EN: The LLVM release family nsc is built against. Any minor or patch release of this major version is
# accepted (23.0, 23.1, ...). Moving to another LLVM family is a deliberate change of this value.
set(NSC_LLVM_MAJOR_VERSION "23" CACHE STRING
    "LLVM major version (release family) that nsc is built against")
if(NOT NSC_LLVM_MAJOR_VERSION MATCHES "^[0-9]+$")
    message(FATAL_ERROR "NSC_LLVM_MAJOR_VERSION must be an LLVM major version number, such as 23")
endif()
find_package(LLVM CONFIG QUIET)
set(NSC_LLVM_LINK_LIBRARIES)
if(LLVM_FOUND)
    # Bug B-008 (audit "LLVM minimum version mismatch"): this used to declare LLVM 19 as the
    # minimum, which stopped being true the moment src/LLVM/LlvmOptimizer.cpp started calling
    # LLVMRunPassesOnFunction for the bug B-001 fix. That entry point does NOT exist in LLVM 19's
    # C API -- verified directly against the real llvm-19-dev package's
    # llvm-c/Transforms/PassBuilder.h, which declares only the module-level LLVMRunPasses; it first
    # appears in LLVM 20. With the old declaration, configuring against a genuine LLVM 19 passed
    # here and then failed later at compile time with an unresolved symbol, which is exactly the
    # kind of contract break a version gate exists to prevent.
    #
    # ES: La legalizacion SEH de -O0 se retiro y LlvmOptimizer.cpp ya no llama a
    # LLVMRunPassesOnFunction, asi que esa funcion ya no es la razon de este control. Ahora se revisa
    # la familia de LLVM que indica NSC_LLVM_MAJOR_VERSION: se acepta cualquier version de esa
    # version mayor y se rechaza cualquier otra.
    # EN: The -O0 SEH legalization was retired, and LlvmOptimizer.cpp no longer calls
    # LLVMRunPassesOnFunction, so that entry point is no longer the reason for this gate. The gate now
    # checks the LLVM release family named by NSC_LLVM_MAJOR_VERSION: every release of that major
    # version is accepted, and any other major version is rejected.
    if(NOT LLVM_VERSION_MAJOR STREQUAL NSC_LLVM_MAJOR_VERSION)
        message(FATAL_ERROR
            "NativeSharp requires the LLVM ${NSC_LLVM_MAJOR_VERSION}.x release family "
            "(NSC_LLVM_MAJOR_VERSION=${NSC_LLVM_MAJOR_VERSION}); "
            "found LLVM ${LLVM_PACKAGE_VERSION}")
    endif()
    if(NSC_ENABLE_CPP_INTEROP)
        if(NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
            message(FATAL_ERROR
                "C/C++ interoperability requires NSC_HOST_LINKAGE=STATIC; "
                "dynamic host linkage has not been validated with Clang")
        endif()
        if(NOT LLVM_PACKAGE_VERSION VERSION_EQUAL "23.1.0")
            message(FATAL_ERROR
                "C/C++ interoperability requires LLVM 23.1.0; found ${LLVM_PACKAGE_VERSION}")
        endif()
        file(REAL_PATH "${LLVM_INSTALL_PREFIX}" NSC_CPP_LLVM_PREFIX)
        find_package(Clang 23.1.0 EXACT CONFIG REQUIRED)
        file(REAL_PATH "${CLANG_INSTALL_PREFIX}" NSC_CPP_CLANG_PREFIX)
        if(NOT NSC_CPP_LLVM_PREFIX STREQUAL NSC_CPP_CLANG_PREFIX)
            message(FATAL_ERROR
                "C/C++ interoperability requires Clang and LLVM from the same installation; "
                "LLVM: ${NSC_CPP_LLVM_PREFIX}; Clang: ${NSC_CPP_CLANG_PREFIX}")
        endif()
        add_library(nsc_cpp_interop STATIC src/Interop/Cpp/ClangSession.cpp src/Interop/Cpp/ClangAbiPlan.cpp src/Interop/Cpp/CppProjectSessions.cpp
            src/Interop/Cpp/ClangInvocationBuilder.cpp src/Interop/Cpp/ClangDiagnosticConsumer.cpp
            src/Interop/Cpp/ClangSessionAction.cpp src/Interop/Cpp/ClangCancellationFileSystem.cpp
            src/Interop/Cpp/CppSessionConfigurationIdentity.cpp
            src/Interop/Cpp/CppScalarTypeMapping.cpp src/Interop/Cpp/CppSemanticFunction.cpp src/Interop/Cpp/CppSemanticRecord.cpp
            src/Interop/Cpp/CppSemanticInventory.cpp src/Interop/Cpp/CppSemanticFunctionGroups.cpp
            src/Interop/Cpp/CppNamespaceInventory.cpp src/Interop/Cpp/ComparableRecordIndex.cpp
            src/Interop/Cpp/CppSpecializationNames.cpp src/Interop/Cpp/ClangThreadLocalAccess.cpp)
        target_include_directories(nsc_cpp_interop PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_include_directories(nsc_cpp_interop SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
        target_link_libraries(nsc_cpp_interop PRIVATE nsc_compilation clangTooling clangCodeGen clangUnifiedSymbolResolution)
        # LLVM and Clang built without RTTI provide no type information. Outside MSVC, the sources that
        # derive from their classes are compiled without RTTI too, so they do not reference it.
        if(NOT LLVM_ENABLE_RTTI)
            set_source_files_properties(src/Interop/Cpp/ClangCancellationFileSystem.cpp
                src/Interop/Cpp/ClangDiagnosticConsumer.cpp src/Interop/Cpp/ClangSessionAction.cpp
                src/Interop/Cpp/ComparableRecordIndex.cpp
                PROPERTIES COMPILE_OPTIONS "-fno-rtti")
        endif()
        # EN: CppCRecordMetadataCodec.cpp (nsc_precompiled) calls cppCInlineLinkSymbol and
        #     projectCppCxxEnumConstant, defined in CppSemanticInventory.cpp of this library. The library is
        #     not exported, so the dependency is limited to the build tree.
        # ES: CppCRecordMetadataCodec.cpp (nsc_precompiled) llama a cppCInlineLinkSymbol y
        #     projectCppCxxEnumConstant, definidas en CppSemanticInventory.cpp de esta biblioteca. La
        #     biblioteca no se exporta, asi que la dependencia se limita al arbol de construccion.
        target_link_libraries(nsc_precompiled PUBLIC $<BUILD_LOCAL_INTERFACE:nsc_cpp_interop>)
        target_compile_features(nsc_cpp_interop PUBLIC cxx_std_20)
        nsc_enable_warnings(nsc_cpp_interop)
    endif()
    message(STATUS
        "NativeSharp LLVM backend: LLVM ${LLVM_PACKAGE_VERSION} static components via LLVMConfig.cmake")
    explicit_map_components_to_libraries(
        NSC_LLVM_COMPONENT_LIBS
        core
        analysis
        support
        target
        nativecodegen
        passes
        lto
        X86
        X86Disassembler
        MCDisassembler
        AArch64)
    list(APPEND NSC_LLVM_LINK_LIBRARIES ${NSC_LLVM_COMPONENT_LIBS})
else()
    if(NSC_ENABLE_CPP_INTEROP)
        message(FATAL_ERROR
            "C/C++ interoperability requires the LLVM 23.1.0 CMake package")
    endif()
    find_library(
        NSC_LLVM_MONOLITHIC_LIBRARY
        # Bug B-008: LLVM-19 deliberately dropped from this list -- see the version gate above for
        # why 20 is now the real minimum. This fallback path has no LLVM_PACKAGE_VERSION to test,
        # so not naming the too-old soname is the only gate available here.
        NAMES LLVM LLVM-24 LLVM-23 LLVM-22 LLVM-21 LLVM-20
        REQUIRED)
    message(STATUS "NativeSharp LLVM backend: monolithic runtime ${NSC_LLVM_MONOLITHIC_LIBRARY}")
    list(APPEND NSC_LLVM_LINK_LIBRARIES ${NSC_LLVM_MONOLITHIC_LIBRARY})
endif()

add_library(nsc_llvm STATIC
    src/LLVM/CompilationArtifactCache.cpp
    src/LLVM/DebugInformationKind.cpp
    src/LLVM/FloatingPointMode.cpp
    src/LLVM/Internal/ArtifactCacheFilesystemPath.cpp
    src/LLVM/Internal/CacheEntryLock.cpp
    src/LLVM/Internal/CachePruneIndex.cpp
    src/LLVM/Internal/CachePruneMeasurement.cpp
    src/LLVM/Internal/CachePruneRecordTable.cpp
    src/LLVM/Internal/CodeUnitProgress.cpp
    src/LLVM/Internal/ColdLlvmTrace.cpp
    src/LLVM/Internal/ColdLlvmTraceScope.cpp
    src/LLVM/Internal/Implementation.cpp
    src/LLVM/Internal/ImplementationExpressions.cpp
    src/LLVM/Internal/ImplementationStatements.cpp
    src/LLVM/Internal/ImplementationTypes.cpp
    src/LLVM/Internal/MatchValuePop.cpp
    src/LLVM/Internal/OopLlvmImplementation.cpp
    src/LLVM/Internal/PhaseClock.cpp
    src/LLVM/Internal/ScopedDebugLocation.cpp
    src/LLVM/Internal/ScopedDebugScope.cpp
    src/LLVM/Internal/StandardErrorCapture.cpp
    src/LLVM/Internal/LandingPadCompletion.cpp
    src/LLVM/Internal/X64InstructionWalker.cpp
    src/LLVM/LlvmDebugPrefixMap.cpp
    src/LLVM/CppLifetimeObjectEmitter.cpp
    src/LLVM/LlvmModule.cpp
    src/LLVM/LlvmModuleInspection.cpp
    src/LLVM/LlvmTypeClassification.cpp
    src/LLVM/LlvmTypeLayout.cpp
    src/LLVM/LinkTimeOptimizationMode.cpp
    src/LLVM/LlvmNativeSanitizer.cpp
    src/LLVM/LlvmVersion.cpp
    src/LLVM/LlvmOptimizationLevel.cpp
    src/LLVM/LlvmOptimizationObservation.cpp
    src/LLVM/LlvmProcessTrace.cpp
    src/LLVM/LlvmOptimizer.cpp
    src/LLVM/LlvmLowerer.cpp
    src/LLVM/Lowering/OopLlvmAggregatesAndStrings.cpp
    src/LLVM/Lowering/OopLlvmArraysAndStores.cpp
    src/LLVM/Lowering/OopLlvmCalls.cpp
    src/LLVM/Lowering/OopLlvmCleanup.cpp
    src/LLVM/Lowering/OopLlvmClosuresDelegatesEvents.cpp
    src/LLVM/Lowering/OopLlvmConditionalsAndNullAware.cpp
    src/LLVM/Lowering/OopLlvmConstruction.cpp
    src/LLVM/Lowering/OopLlvmControlFlow.cpp
    src/LLVM/Lowering/OopLlvmCoroutines.cpp
    src/LLVM/Lowering/OopLlvmDebugInfo.cpp
    src/LLVM/Lowering/OopLlvmDeclarations.cpp
    src/LLVM/Lowering/OopLlvmExpressionDispatch.cpp
    src/LLVM/Lowering/OopLlvmExpressionLeaves.cpp
    src/LLVM/Lowering/OopLlvmExpressionMachine.cpp
    src/LLVM/Lowering/OopLlvmFieldsAndConversions.cpp
    src/LLVM/Lowering/OopLlvmFunctionDefinition.cpp
    src/LLVM/Lowering/OopLlvmInlineAssembly.cpp
    src/LLVM/Lowering/OopLlvmOperators.cpp
    src/LLVM/Lowering/OopLlvmRuntimeDebugTrace.cpp
    src/LLVM/Lowering/OopLlvmRuntimeDeclarations.cpp
    src/LLVM/Lowering/OopLlvmStatements.cpp
    src/LLVM/Lowering/OopLlvmStaticLocals.cpp
    src/LLVM/Lowering/OopLlvmExceptionDispatch.cpp
    src/LLVM/Lowering/OopLlvmStaticState.cpp
    src/LLVM/Lowering/OopLlvmStructuredExits.cpp
    src/LLVM/Lowering/OopLlvmThunksAndWrappers.cpp
    src/LLVM/Lowering/OopLlvmSysVAbi.cpp
    src/LLVM/Lowering/OopLlvmTypesAbiAttributes.cpp
    src/LLVM/Lowering/Support/AtomicOrdering.cpp
    src/LLVM/Lowering/Support/DebugInfoEmission.cpp
    src/LLVM/Lowering/Support/DispatchGlobals.cpp
    src/LLVM/Lowering/Support/LlvmTypeMapping.cpp
    src/LLVM/Lowering/Support/NumericHelpers.cpp
    src/LLVM/ProjectOopCodePartition.cpp
    src/LLVM/ProjectOopFunctionAnalysis.cpp
    src/LLVM/ProjectOopFunctionReachability.cpp
    src/LLVM/ProjectOopMirCacheIdentity.cpp
    src/LLVM/ProjectOopObjectGenerator.cpp
    src/LLVM/ProjectOopObjectInspection.cpp
    src/LLVM/ProjectOopLlvmLowerer.cpp
    src/LLVM/SignedDivisionCorrection.cpp
    src/LLVM/LlvmTargetMachine.cpp
    src/LLVM/Internal/SourceDependencyIndex.cpp
    src/LLVM/Internal/ThinLtoBackend.cpp
    src/LLVM/ThinLtoLibrarySidecarCodec.cpp
    ${NSC_PLATFORM_LLVM_SOURCES})
# ThinLtoBackend.cpp is the only file that uses LLVM's C++ API (llvm::lto); it is compiled without RTTI
# like the LLVM libraries it links. ThinLtoBackend.cpp es el unico archivo con la API C++ de LLVM; se
# compila sin RTTI, igual que las bibliotecas de LLVM que enlaza.
set_source_files_properties(src/LLVM/Internal/ThinLtoBackend.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
set_source_files_properties(src/LLVM/Internal/LandingPadCompletion.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
if(NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
    set_source_files_properties(src/LLVM/Internal/ThinLtoBackend.cpp PROPERTIES
        COMPILE_DEFINITIONS NSC_THINLTO_UNAVAILABLE=1)
endif()

target_include_directories(nsc_llvm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(LLVM_FOUND)
    target_include_directories(nsc_llvm SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
endif()
target_link_libraries(nsc_llvm PUBLIC nsc_frontend nsc_target PRIVATE ${NSC_LLVM_LINK_LIBRARIES})
target_compile_features(nsc_llvm PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_llvm)

add_library(nsc_runtime STATIC
    src/Runtime/RuntimeAbiContract.cpp
    src/Runtime/RuntimeCapabilityReport.cpp)

target_include_directories(nsc_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_runtime PUBLIC nsc_llvm)
target_compile_features(nsc_runtime PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_runtime)

add_library(nsc_linker STATIC
    src/Linker/LldLinker.cpp
    ${NSC_PLATFORM_LINKER_SOURCES}
    src/Linker/Internal/LinkToolIdentity.cpp
    src/Linker/Internal/ScopedTemporaryDirectory.cpp
    src/Linker/Internal/TemporaryFiles.cpp
    src/Linker/PeExecutableVerifier.cpp
    src/Linker/PdbVerifier.cpp)

target_include_directories(nsc_linker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_linker PUBLIC nsc_runtime nsc_llvm)
target_compile_definitions(nsc_linker PRIVATE
    NSC_DEFAULT_WINDOWS_RUNTIME_LIBRARY="${CMAKE_INSTALL_PREFIX}/lib/nativesharp/runtime/NativeSharp.Runtime.Win32.lib"
    NSC_DEFAULT_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY="${CMAKE_INSTALL_PREFIX}/sdk/win64/import-libraries")
target_compile_features(nsc_linker PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_linker)


add_library(nsc_driver STATIC
    src/Driver/ArtifactPublisher.cpp
    src/Driver/BreakingChangeLedger.cpp
    src/Driver/CompilationProfile.cpp
    src/Driver/CompilationTelemetry.cpp
    src/Driver/CompilationInputManifestFactory.cpp
    src/Driver/CompilerActionDispatcher.cpp
    src/Driver/CompilerConsole.cpp
    src/Driver/CompilerInvocation.cpp
    src/Driver/CompilerOptionParser.cpp
    src/Driver/CompilerSession.cpp
    src/Driver/CompatibilityPolicy.cpp
    src/Driver/DiagnosticBundle.cpp
    src/Driver/DeprecationPolicy.cpp
    src/Driver/FinalBaselineContract.cpp
    src/Driver/ExecutableMigrationGuide.cpp
    src/Driver/Driver.cpp
    src/Driver/DriverArtifactGeneration.cpp
    ${NSC_PLATFORM_DRIVER_SOURCES}
    src/Driver/DriverExecution.cpp
    src/Driver/DriverHelp.cpp
    src/Driver/DriverImplicitProject.cpp
    src/Driver/DriverLibraryCommands.cpp
    src/Driver/DriverProjectActions.cpp
    src/Driver/InstallationManifest.cpp
    src/Driver/InstallationVerifier.cpp
    src/Driver/Internal/CommandOutput.cpp
    src/Driver/Internal/DriverExecutionScope.cpp
    src/Driver/Internal/DriverPhaseTimer.cpp
    src/Driver/Internal/EnvironmentOverride.cpp
    src/Driver/Internal/Json.cpp
    src/Driver/Internal/JsonParser.cpp
    src/Driver/Internal/ProgressJsonForwardingBuffer.cpp
    src/Driver/Internal/ProjectCommandSupport.cpp
    src/Driver/Internal/TemporaryFile.cpp
    src/Driver/LibraryReferenceValidation.cpp
    src/Driver/MigrationBaseline.cpp
    src/Driver/MigrationAnalyzer.cpp
    src/Driver/MigrationCompatibilityMatrix.cpp
    src/Driver/MigrationGuide.cpp
    src/Driver/NumericContract.cpp
    src/Driver/PackageLifecycle.cpp
    src/Driver/PrecompiledModuleConfiguration.cpp
    src/Driver/PrecompiledSnapshotPublication.cpp
    src/Driver/ProjectCommands.cpp
    src/Driver/PromotionAct.cpp
    src/Driver/ReleaseCandidateFreeze.cpp
    src/Driver/DriverPathSupport.cpp
    src/Driver/ThinLtoLibraryLinking.cpp
    src/Driver/ToolchainContract.cpp
    src/Interop/CHeaderGenerator.cpp
    src/Interop/LibraryCapabilityAudit.cpp
    src/Interop/LibraryAbiReport.cpp
    src/Interop/LibraryApiDiff.cpp)

target_include_directories(nsc_driver PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_driver PUBLIC nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target nsc_basic nsc_precompiled)
if(NSC_ENABLE_CPP_INTEROP)
    target_link_libraries(nsc_driver PRIVATE nsc_cpp_interop)
    target_compile_definitions(nsc_driver PRIVATE NSC_ENABLE_CPP_INTEROP=1)
    # EN: The Clang that C and C++ references use when --cpp-clang-root is not given: the configured toolchain.
    # ES: El Clang que usan las referencias C y C++ sin --cpp-clang-root: el toolchain configurado.
    get_filename_component(_nsc_cpp_clang_bin "${CMAKE_C_COMPILER}" DIRECTORY)
    get_filename_component(_nsc_cpp_clang_root "${_nsc_cpp_clang_bin}" DIRECTORY)
    set(NSC_DEFAULT_CPP_CLANG_ROOT "${_nsc_cpp_clang_root}" CACHE PATH
        "Clang root of C and C++ references when --cpp-clang-root is not given")
    target_compile_definitions(nsc_driver PRIVATE NSC_DEFAULT_CPP_CLANG_ROOT="${NSC_DEFAULT_CPP_CLANG_ROOT}")
endif()
target_compile_features(nsc_driver PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_driver)

# nsc cae en build/bin/ -- CMAKE_RUNTIME_OUTPUT_DIRECTORY ya quedo en ${CMAKE_BINARY_DIR}/bin
# desde el bloque de arriba (justo despues de los option()), asi que no hace falta reasignarla
# aqui; solo cambia de nuevo mas abajo, justo antes del primer add_executable() de test.
# EN: Targets of the platform box (runtime, linkers) that need the common libraries defined above.
# ES: Targets de la caja de plataforma (runtime, enlazadores) que necesitan las bibliotecas comunes de arriba.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlatformLinuxTargets.cmake")

add_executable(nsc
    src/nsc/Internal/TeeBuffer.cpp
    src/nsc/main.cpp)
target_link_libraries(nsc PRIVATE nsc_driver)
target_compile_features(nsc PRIVATE cxx_std_20)
nsc_enable_warnings(nsc)


# E9 / Stage 66. El manifiesto instalado lo escribe EL nsc que se acaba de enlazar. Asi CMake no
# mantiene una segunda copia de versiones ABI y un paquete no puede afirmar una identidad distinta
# de la que el compilador realmente verifica. El build id deliberadamente no forma parte del
# contrato: identifica una construccion, pero no cambia compatibilidad.
set(NSC_TOOLCHAIN_CONTRACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpToolchain.contract")
set(NSC_COMPATIBILITY_POLICY
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpCompatibility.policy")
set(NSC_MIGRATION_BASELINE
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpMigration.baseline")
set(NSC_BREAKING_CHANGE_LEDGER
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpBreakingChanges.ledger")
set(NSC_MIGRATION_GUIDE
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpMigration.guide")
set(NSC_RELEASE_CANDIDATE_FREEZE
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpRC.freeze")
set(NSC_FINAL_COMPATIBILITY_MATRIX
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpCompatibility.matrix")
set(NSC_FINAL_BASELINE_CONTRACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpFinalBaseline.contract")
set(NSC_PROMOTION_ACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpPromotion.act")
set(NSC_RUNTIME_ABI_CONTRACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpRuntime.abi")
set(NSC_CONCURRENCY_CONTRACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpConcurrency.contract")
set(NSC_NUMERIC_CONTRACT
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpNumeric.contract")
add_custom_command(TARGET nsc POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND $<TARGET_FILE:nsc> --write-toolchain-contract "${NSC_TOOLCHAIN_CONTRACT}"
    COMMAND $<TARGET_FILE:nsc> --write-compatibility-policy "${NSC_COMPATIBILITY_POLICY}"
    COMMAND $<TARGET_FILE:nsc> --write-migration-baseline "${NSC_MIGRATION_BASELINE}"
    COMMAND $<TARGET_FILE:nsc> --write-breaking-change-ledger "${NSC_BREAKING_CHANGE_LEDGER}"
    COMMAND $<TARGET_FILE:nsc> --write-migration-guide "${NSC_MIGRATION_GUIDE}"
    COMMAND $<TARGET_FILE:nsc> --write-release-candidate-freeze "${NSC_RELEASE_CANDIDATE_FREEZE}"
    COMMAND $<TARGET_FILE:nsc> --write-compatibility-matrix "${NSC_FINAL_COMPATIBILITY_MATRIX}"
    COMMAND $<TARGET_FILE:nsc> --write-final-baseline-contract "${NSC_FINAL_BASELINE_CONTRACT}"
    COMMAND $<TARGET_FILE:nsc> --write-promotion-act "${NSC_PROMOTION_ACT}"
    COMMAND $<TARGET_FILE:nsc> --write-runtime-abi-contract "${NSC_RUNTIME_ABI_CONTRACT}"
    COMMAND $<TARGET_FILE:nsc> --write-concurrency-contract "${NSC_CONCURRENCY_CONTRACT}"
    COMMAND $<TARGET_FILE:nsc> --write-numeric-contract "${NSC_NUMERIC_CONTRACT}"
    BYPRODUCTS "${NSC_TOOLCHAIN_CONTRACT}"
               "${NSC_COMPATIBILITY_POLICY}"
               "${NSC_MIGRATION_BASELINE}"
               "${NSC_BREAKING_CHANGE_LEDGER}"
               "${NSC_MIGRATION_GUIDE}"
               "${NSC_RELEASE_CANDIDATE_FREEZE}"
               "${NSC_FINAL_COMPATIBILITY_MATRIX}"
               "${NSC_FINAL_BASELINE_CONTRACT}"
               "${NSC_PROMOTION_ACT}"
               "${NSC_RUNTIME_ABI_CONTRACT}"
               "${NSC_CONCURRENCY_CONTRACT}"
               "${NSC_NUMERIC_CONTRACT}"
    COMMENT "Generando contrato reproducible del toolchain NativeSharp"
    VERBATIM)

# E9 / Stage 64. Esta lista describe el payload esperado por la version que se esta construyendo.
# No se obtiene enumerando el prefijo despues de instalar: hacerlo asi legitimaria como actuales
# los residuos de una version anterior. Las rutas se ordenan y normalizan al configurar; CMake
# vuelve a configurarse si cambia el arbol publico distribuido. La documentacion y las
# especificaciones se publican por separado y no forman parte del paquete ejecutable de NSC.
#
# Core.IO y Core.Diagnostics siguen disponibles dentro del arbol del compilador para sus pruebas
# internas y el self-host historico, pero ya no forman parte de la stdlib modular distribuida de
# NativeSharp. Mantener el inventario explicito impide volver a publicarlos accidentalmente.
#
# ES: NativeSharp.Win32.Compiler tampoco se distribuye: usa NativeSharp.Core.IO y NativeSharp.Core.Diagnostics,
# asi que en la distribucion no compilaba ("referenced project does not exist"). Como ellos, sigue en el arbol
# del compilador para el self-host y sus pruebas.
# EN: NativeSharp.Win32.Compiler is not distributed either: it uses NativeSharp.Core.IO and
# NativeSharp.Core.Diagnostics, so it did not compile in the distribution ("referenced project does not
# exist"). Like them, it stays in the compiler tree for the self-host and its tests.
set(NSC_LIBRARIES_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../nativesharp-libraries" CACHE PATH
    "NativeSharp Libraries source checkout used by directed integration fixtures")
set(NSC_DISTRIBUTION_LIBRARY_DIRECTORIES
    NativeSharp.LLVM.C)
set(NSC_INSTALLATION_LIBRARY_FILES)
foreach(_nsc_library_directory IN LISTS NSC_DISTRIBUTION_LIBRARY_DIRECTORIES)
    file(GLOB_RECURSE _nsc_library_files
        CONFIGURE_DEPENDS
        LIST_DIRECTORIES false
        RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/lib"
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/${_nsc_library_directory}/*.ns"
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/${_nsc_library_directory}/*.nsproj"
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/${_nsc_library_directory}/*.nsproducts")
    # EN: obj/ holds the build's artifact cache (the builder bootstrap compiles
    #     NativeSharp.Core in place); its .nsproducts are build products, not
    #     distribution files. Listing them made the installed manifest require a cache
    #     entry (2026-10-24).
    # ES: obj/ guarda el cache de artefactos del build (el bootstrap del builder compila
    #     NativeSharp.Core en su lugar); sus .nsproducts son productos de build, no
    #     archivos de la distribucion. Listarlos hacia que el manifiesto instalado exigiera
    #     una entrada del cache (2026-10-24).
    list(FILTER _nsc_library_files EXCLUDE REGEX "(^|/)obj/")
    list(APPEND NSC_INSTALLATION_LIBRARY_FILES ${_nsc_library_files})
endforeach()
set(NSC_INSTALLATION_EXPECTED_PATHS
    "bin/nsc"
    "share/nativesharp/runtime/NativeSharpRuntime.abi"
    "share/nativesharp/runtime/NativeSharpConcurrency.contract"
    "share/nativesharp/runtime/NativeSharpNumeric.contract"
    "share/nativesharp/toolchain/NativeSharpInstallation.files"
    "share/nativesharp/toolchain/NativeSharpCompatibility.policy"
    "share/nativesharp/toolchain/NativeSharpMigration.baseline"
    "share/nativesharp/toolchain/NativeSharpBreakingChanges.ledger"
    "share/nativesharp/toolchain/NativeSharpMigration.guide"
    "share/nativesharp/toolchain/NativeSharpRC.freeze"
    "share/nativesharp/toolchain/NativeSharpCompatibility.matrix"
    "share/nativesharp/toolchain/NativeSharpFinalBaseline.contract"
    "share/nativesharp/toolchain/NativeSharpPromotion.act"
    "share/nativesharp/toolchain/NativeSharpToolchain.contract")
foreach(_nsc_install_file IN LISTS NSC_INSTALLATION_LIBRARY_FILES)
    list(APPEND NSC_INSTALLATION_EXPECTED_PATHS "lib/${_nsc_install_file}")
endforeach()
list(SORT NSC_INSTALLATION_EXPECTED_PATHS)
set(NSC_INSTALLATION_FILE_LIST
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharpInstallation.files")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(WRITE "${NSC_INSTALLATION_FILE_LIST}" "NSFILES 1\n")
foreach(_nsc_install_path IN LISTS NSC_INSTALLATION_EXPECTED_PATHS)
    file(APPEND "${NSC_INSTALLATION_FILE_LIST}" "${_nsc_install_path}\n")
endforeach()

# "--deploy": instala el compilador ya construido en la ruta de instalacion elegida (p. ej.
# C:\native-sharp), junto con la stdlib modular de NativeSharp y las bibliotecas internas que
# forman parte de la distribucion. Desde 1.0, nsc tambien produce y consume bibliotecas
# precompiladas mediante LibraryReference (.lib + .nsmeta y, para SharedLibrary, .dll); este
# install conserva los modulos distribuidos como fuente hasta que su empaquetado oficial migre a
# esos productos -- ver
# claude/05_metodo_de_trabajo_y_archivo_historico.md, "Convencion: el zip incremental siempre
# incluye lib/ completo" para el porque. Por eso esas fuentes necesitan viajar junto al ejecutable, no solo
# el .exe solo, para que un proyecto pueda referenciarlas sin tener el repo entero al lado.
#
# Uso, DESPUES de un build normal (cmake -B build -S . ... && cmake --build build --config
# Release -j):
#   cmake --install build --config Release --prefix C:\native-sharp
#
# Deja <prefix>\bin\nsc.exe y <prefix>\lib\NativeSharp.Core\..., <prefix>\lib\
# NativeSharp.Core.Threading\..., etc. -- exactamente la forma que ya esperan como fallback fijo
# los build.bat de examples/tutorial_NN_*/ con sus rutas configuradas.
#
# RPATH (solo relevante en Linux/macOS -- PE/COFF de Windows no tiene concepto de RPATH, MSVC
# resuelve DLLs por orden de busqueda/PATH, asi que este bloque entero es un no-op ahi): por
# defecto `cmake --install` intenta REESCRIBIR el RPATH del binario instalado (de la ruta de
# build a otra cosa), y en este sandbox esa reescritura choca con un quirk de CMake al comparar
# el RPATH que arma en base a LLVM_LIBRARY_DIRS contra el que el linker realmente grabo en el
# binario. Se le pide a CMake CONSERVAR el mismo RPATH que ya usa el binario de build (apunta a
# LLVM_LIBRARY_DIRS, la carpeta que `find_package(LLVM CONFIG)` ya resolvio arriba, sea cual sea
# en la maquina que compile) en vez de reescribirlo -- ademas de evitar el quirk, es lo correcto:
# el binario instalado en Linux/macOS sigue necesitando encontrar la misma libLLVM del sistema.
set_target_properties(nsc PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "${LLVM_LIBRARY_DIRS}")
install(TARGETS nsc RUNTIME DESTINATION bin)
# EN: The same exclusion as the manifest above: obj/ is the build's artifact cache.
# ES: La misma exclusion que el manifiesto de arriba: obj/ es el cache de artefactos del build.
foreach(_nsc_library_directory IN LISTS NSC_DISTRIBUTION_LIBRARY_DIRECTORIES)
    install(DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/${_nsc_library_directory}"
        DESTINATION lib
        FILES_MATCHING
        PATTERN "*.ns"
        PATTERN "*.nsproj"
        PATTERN "*.nsproducts"
        PATTERN "obj" EXCLUDE)
endforeach()
install(FILES "${NSC_TOOLCHAIN_CONTRACT}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_COMPATIBILITY_POLICY}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_MIGRATION_BASELINE}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_BREAKING_CHANGE_LEDGER}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_MIGRATION_GUIDE}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_RELEASE_CANDIDATE_FREEZE}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_FINAL_COMPATIBILITY_MATRIX}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_FINAL_BASELINE_CONTRACT}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_PROMOTION_ACT}" DESTINATION share/nativesharp/toolchain)
install(FILES "${NSC_RUNTIME_ABI_CONTRACT}" DESTINATION share/nativesharp/runtime)
install(FILES "${NSC_CONCURRENCY_CONTRACT}" DESTINATION share/nativesharp/runtime)
install(FILES "${NSC_NUMERIC_CONTRACT}" DESTINATION share/nativesharp/runtime)
install(FILES "${NSC_INSTALLATION_FILE_LIST}" DESTINATION share/nativesharp/toolchain)



# EN: Tests of the Linux compiler (Linux/tests), registered with CTest: ctest --test-dir <build folder>.
# ES: Pruebas del compilador de Linux (Linux/tests), registradas en CTest: ctest --test-dir <carpeta de build>.
option(NSC_LINUX_TESTS "Register the tests of Linux/tests with CTest" ON)
if(NSC_LINUX_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

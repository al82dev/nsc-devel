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
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0>)
endif()

option(NSC_BUILD_TESTS "Build NativeSharp frontend tests" ON)
option(NSC_ENABLE_CONSOLIDATED_TESTS "Build the opt-in consolidated C++ test executable" OFF)
option(NSC_ENABLE_CPP_INTEROP "Enable integration with Clang for C and C++ interoperability" OFF)
option(NSC_CPP_INTEROP_SESSION_TESTS "Build the isolated Clang session tests" OFF)
option(NSC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(NSC_NSLINK_EXECUTABLE "C:/native-sharp/bin/nslink.exe" CACHE FILEPATH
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
if(NOT NSC_NSLINK_EXECUTABLE OR NOT EXISTS "${NSC_NSLINK_EXECUTABLE}")
    message(FATAL_ERROR
        "NSLink is required to build NativeSharp-generated products; set "
        "NSC_NSLINK_EXECUTABLE to nslink.exe or NSC_NSLINK_ROOT to its root")
endif()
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
if(MSVC)
    if(NSC_HOST_OPTIMIZATION STREQUAL "O0")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/Od>)
    elseif(NSC_HOST_OPTIMIZATION STREQUAL "O1" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # clang-cl maps /O1 to -Os (size); /clang: forwards the real -O1 level.
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/clang:-O1>)
    elseif(NSC_HOST_OPTIMIZATION STREQUAL "O1")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/O1>)
    elseif(NSC_HOST_OPTIMIZATION STREQUAL "O2")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/O2>)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # clang-cl ignores a bare -O3 (unused-argument warning, an error under /WX); /clang: forwards it.
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/clang:-O3>)
    else()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/Ox>)
    endif()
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
    "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Linker/*")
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
#   build/tests/  -- los ~95 ejecutables de test (solo si NSC_BUILD_TESTS=ON, el default).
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
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive-)
        if(NSC_WARNINGS_AS_ERRORS)
            target_compile_options(${target_name} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wshadow)
        if(NSC_WARNINGS_AS_ERRORS)
            target_compile_options(${target_name} PRIVATE -Werror)
        endif()
    endif()
endfunction()

add_library(nsc_basic STATIC
    src/Basic/ArtifactTransaction.cpp
    src/Basic/DiagnosticTrace.cpp
    src/Basic/HeapIntegrityCheck.cpp
    src/Basic/PhaseCounters.cpp
    src/Basic/PhaseTraceLog.cpp
    src/Basic/Version.cpp)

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
target_link_libraries(nsc_compilation PUBLIC nsc_basic)
target_compile_features(nsc_compilation PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_compilation)

add_library(nsc_target STATIC
    src/Target/TargetInfo.cpp
    src/Target/TargetDataLayout.cpp)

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
    src/Parser/GotoLowering.cpp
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
    src/Frontend/CppReferenceDemandScanner.cpp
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
    src/Frontend/Cache/SourceSyntaxCache.cpp
    src/Frontend/Cache/FunctionProducts.cpp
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
    src/Frontend/CppMemberProjectionCache.cpp
    src/Frontend/ProjectCompilationIndexes.cpp
    src/Frontend/ProjectCompilationLifetime.cpp
    src/Frontend/ProjectCompilationDumper.cpp
    src/Frontend/CppProviderMemo.cpp)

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
if(WIN32)
    set(NSC_VS2026_RUNTIME_ROOT "A:/vc2026-runtime" CACHE PATH
        "Pinned local copy of the Visual Studio 2026 static x64 runtime")
    set(NSC_VS2026_CRT_RELEASE_DIR "${NSC_VS2026_RUNTIME_ROOT}/lib/x64/release")
    set(NSC_VS2026_CRT_DEBUG_DIR "${NSC_VS2026_RUNTIME_ROOT}/lib/x64/debug")
    foreach(runtime_file IN ITEMS libcmt.lib libcpmt.lib libvcruntime.lib oldnames.lib
            legacy_stdio_definitions.lib iso_stdio_wide_specifiers.lib delayimp.lib aligned_new.lib)
        if(NOT EXISTS "${NSC_VS2026_CRT_RELEASE_DIR}/${runtime_file}")
            message(FATAL_ERROR
                "Pinned Visual Studio 2026 Release runtime is incomplete: "
                "${NSC_VS2026_CRT_RELEASE_DIR}/${runtime_file}")
        endif()
    endforeach()
    foreach(runtime_file IN ITEMS libcmtd.lib libcpmtd.lib libvcruntimed.lib oldnames.lib
            legacy_stdio_definitions.lib iso_stdio_wide_specifiers.lib delayimp.lib aligned_new.lib)
        if(NOT EXISTS "${NSC_VS2026_CRT_DEBUG_DIR}/${runtime_file}")
            message(FATAL_ERROR
                "Pinned Visual Studio 2026 Debug runtime is incomplete: "
                "${NSC_VS2026_CRT_DEBUG_DIR}/${runtime_file}")
        endif()
    endforeach()
    # LLVM's qualified static archives use the Release static CRT. Keep nsc.exe on /MT for every
    # configuration, including developer Debug builds, and retain the copied Debug set for tools
    # that are built entirely with /MTd.
    set(NSC_VS2026_CRT_LIBRARY_DIR "${NSC_VS2026_CRT_RELEASE_DIR}")
    message(STATUS
        "NativeSharp host runtime: Visual Studio 2026 static x64 (${NSC_VS2026_CRT_LIBRARY_DIR})")

    # DIA belongs exclusively to the native compiler build. No test discovers or loads Visual
    # Studio. LLVM's static PDB component still needs diaguids.lib while nsc.exe is linked.
    if(NOT MSVC_DIA_SDK_DIR)
        find_program(NSC_VSWHERE
            NAMES vswhere
            HINTS "C:/Program Files (x86)/Microsoft Visual Studio/Installer")
        if(NSC_VSWHERE)
            execute_process(
                COMMAND "${NSC_VSWHERE}" -latest -products * -version "[18.0,19.0)"
                    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64
                    -property installationPath
                OUTPUT_VARIABLE NSC_VS2026_ROOT
                OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(EXISTS "${NSC_VS2026_ROOT}/DIA SDK")
                set(MSVC_DIA_SDK_DIR "${NSC_VS2026_ROOT}/DIA SDK" CACHE PATH
                    "Visual Studio 2026 DIA SDK used only while building nsc.exe")
            endif()
        endif()
    endif()
endif()

if(WIN32)
    if(NSC_HOST_LINKAGE STREQUAL "STATIC")
        include(cmake/NativeSharpLlvmStaticDependencies.cmake)
    endif()
    # build-clang can come from the former LLVM-C.dll configuration. Merely dropping the old
    # command-line option does not clear CMake cache entries, so make the Windows static-only
    # contract authoritative even when an existing build tree is reused.
    set(CMAKE_DISABLE_FIND_PACKAGE_LLVM FALSE CACHE BOOL
        "NativeSharp requires LLVM's static CMake package on Windows" FORCE)
    unset(NSC_LLVM_MONOLITHIC_LIBRARY CACHE)
    # LLVMConfig probes optional system packages even though the Windows distribution does not
    # ship them. zlib/zstd are the pinned targets above, and none of NSC's selected components
    # references LibXml2. Disable machine-dependent discovery so configuration neither warns nor
    # silently changes the final link when one of those packages happens to be installed.
    set(CMAKE_DISABLE_FIND_PACKAGE_ZLIB TRUE)
    set(CMAKE_DISABLE_FIND_PACKAGE_zstd TRUE)
    set(CMAKE_DISABLE_FIND_PACKAGE_LibXml2 TRUE)
endif()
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
            src/Interop/Cpp/CppLibraryReferenceInput.cpp
            src/Interop/Cpp/ClangSessionAction.cpp src/Interop/Cpp/ClangCancellationFileSystem.cpp
            src/Interop/Cpp/CppSessionConfigurationIdentity.cpp
            src/Interop/Cpp/CppHeaderCacheKey.cpp src/Interop/Cpp/CppHeaderIndexWriter.cpp
            src/Interop/Cpp/CppHeaderIndexReader.cpp
            src/Interop/Cpp/CppIncrementalTemplateCache.cpp src/Interop/Cpp/IndexedCppSession.cpp
            src/Interop/Cpp/CppCachedSessionFactory.cpp
            src/Interop/Cpp/CppInteropProjectCache.cpp
            src/Interop/Cpp/CppBasePrecompiledHeader.cpp
            src/Interop/Cpp/CppVagueLinkageIndex.cpp
            src/Interop/Cpp/CppPathTokens.cpp
            src/Interop/Cpp/CppScalarTypeMapping.cpp src/Interop/Cpp/CppSemanticFunction.cpp src/Interop/Cpp/CppSemanticRecord.cpp
            src/Interop/Cpp/CppSemanticInventory.cpp src/Interop/Cpp/CppSemanticFunctionGroups.cpp
            src/Interop/Cpp/CppNamespaceInventory.cpp
            src/Interop/Cpp/LlvmSmallVectorBaseInstantiation.cpp)
        target_include_directories(nsc_cpp_interop PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_include_directories(nsc_cpp_interop SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
        target_link_libraries(nsc_cpp_interop PRIVATE nsc_compilation clangTooling clangCodeGen clangUnifiedSymbolResolution)
        # LLVM and Clang built without RTTI provide no type information. Outside MSVC, the sources that
        # derive from their classes are compiled without RTTI too, so they do not reference it.
        if(NOT MSVC AND NOT LLVM_ENABLE_RTTI)
            set_source_files_properties(src/Interop/Cpp/ClangCancellationFileSystem.cpp
                src/Interop/Cpp/ClangDiagnosticConsumer.cpp src/Interop/Cpp/ClangSessionAction.cpp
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
        if(NSC_CPP_INTEROP_SESSION_TESTS)
            get_filename_component(NSC_CPP_INTEROP_TEST_ROOT_DEFAULT "${CMAKE_BINARY_DIR}" DIRECTORY)
            set(NSC_CPP_INTEROP_TEST_ROOT "${NSC_CPP_INTEROP_TEST_ROOT_DEFAULT}" CACHE PATH
                "Root containing the C/C++ interop test fixtures and temporary files")
            add_executable(nsc_cpp_session_tests tests/unit/CppClangSessionTests.cpp)
            target_include_directories(nsc_cpp_session_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
            target_link_libraries(nsc_cpp_session_tests PRIVATE nsc_cpp_interop nsc_frontend nsc_precompiled)
            target_compile_features(nsc_cpp_session_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_session_tests)
            # T08-002: targeted identity checks of imported C declarations (new file, new target).
            add_executable(nsc_cpp_c_identity_tests tests/unit/CppCIdentityTests.cpp)
            target_include_directories(nsc_cpp_c_identity_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
            target_link_libraries(nsc_cpp_c_identity_tests PRIVATE nsc_cpp_interop nsc_frontend nsc_precompiled)
            target_compile_features(nsc_cpp_c_identity_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_c_identity_tests)
            add_executable(nsc_cpp_abi_probe_tests tests/unit/CppClangAbiProbeTests.cpp)
            target_include_directories(nsc_cpp_abi_probe_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
            target_link_libraries(nsc_cpp_abi_probe_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_abi_probe_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_abi_probe_tests)
            add_executable(nsc_cpp_record_value_traits_tests tests/unit/CppRecordValueTraitsTests.cpp)
            target_link_libraries(nsc_cpp_record_value_traits_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_record_value_traits_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_record_value_traits_tests)
            add_executable(nsc_cpp_record_value_operations_tests tests/unit/CppRecordValueOperationsTests.cpp)
            target_link_libraries(nsc_cpp_record_value_operations_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_record_value_operations_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_record_value_operations_tests)
            add_executable(nsc_cpp_record_value_observation_tests tests/unit/CppRecordValueObservationTests.cpp)
            target_link_libraries(nsc_cpp_record_value_observation_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_record_value_observation_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_record_value_observation_tests)
            add_executable(nsc_cpp_regcall_record_plan_tests tests/unit/CppRegcallRecordPlanTests.cpp)
            target_include_directories(nsc_cpp_regcall_record_plan_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
            target_link_libraries(nsc_cpp_regcall_record_plan_tests PRIVATE nsc_cpp_interop nsc_basic clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_regcall_record_plan_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_regcall_record_plan_tests)
            add_executable(nsc_cpp_variadic_pointer_probe_tests tests/unit/CppClangVariadicPointerProbeTests.cpp)
            target_include_directories(nsc_cpp_variadic_pointer_probe_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
            target_link_libraries(nsc_cpp_variadic_pointer_probe_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_variadic_pointer_probe_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_variadic_pointer_probe_tests)
            add_executable(nsc_cpp_variadic_pointer_reconcile_tests tests/unit/CppClangVariadicPointerReconcileTests.cpp)
            target_link_libraries(nsc_cpp_variadic_pointer_reconcile_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_variadic_pointer_reconcile_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_variadic_pointer_reconcile_tests)
            add_executable(nsc_cpp_variadic_pointer_graph_tests tests/unit/CppClangVariadicPointerGraphTests.cpp)
            target_link_libraries(nsc_cpp_variadic_pointer_graph_tests PRIVATE nsc_cpp_interop clangTooling clangCodeGen)
            target_compile_features(nsc_cpp_variadic_pointer_graph_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_variadic_pointer_graph_tests)
            add_executable(nsc_cpp_c_anonymous_identity_tests tests/unit/CppCAnonymousIdentityTests.cpp)
            target_link_libraries(nsc_cpp_c_anonymous_identity_tests PRIVATE nsc_cpp_interop nsc_frontend nsc_precompiled)
            target_compile_features(nsc_cpp_c_anonymous_identity_tests PRIVATE cxx_std_20)
            nsc_enable_warnings(nsc_cpp_c_anonymous_identity_tests)
            # The interop gate needs these two syntax-cache checks even when the
            # full NSC test suite is disabled. Avoid defining them twice when it is enabled.
            if(NOT NSC_BUILD_TESTS)
                foreach(_nsc_syntax_test IN ITEMS precompiled_syntax_node_index syntax_tree_serialization_equivalence)
                    if(_nsc_syntax_test STREQUAL "precompiled_syntax_node_index")
                        set(_nsc_syntax_source tests/unit/PrecompiledSyntaxNodeIndexTests.cpp)
                    else()
                        set(_nsc_syntax_source tests/unit/SyntaxTreeSerializationEquivalenceTests.cpp)
                    endif()
                    add_executable(nsc_${_nsc_syntax_test}_tests ${_nsc_syntax_source})
                    target_link_libraries(nsc_${_nsc_syntax_test}_tests PRIVATE nsc_frontend nsc_compilation nsc_target)
                    target_compile_features(nsc_${_nsc_syntax_test}_tests PRIVATE cxx_std_20)
                    target_compile_definitions(nsc_${_nsc_syntax_test}_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
                    nsc_enable_warnings(nsc_${_nsc_syntax_test}_tests)
                endforeach()
            endif()
            enable_testing()
            add_test(NAME nsc.cpp-interop.record-value-traits COMMAND nsc_cpp_record_value_traits_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.record-value-traits PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.record-value-operations COMMAND nsc_cpp_record_value_operations_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.record-value-operations PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.record-value-observation COMMAND nsc_cpp_record_value_observation_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.record-value-observation PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.regcall-record-plan COMMAND nsc_cpp_regcall_record_plan_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.regcall-record-plan PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.clang-abi-probe COMMAND nsc_cpp_abi_probe_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.clang-abi-probe PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.clang-variadic-pointer-probe COMMAND nsc_cpp_variadic_pointer_probe_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.clang-variadic-pointer-probe PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.clang-variadic-pointer-reconcile COMMAND nsc_cpp_variadic_pointer_reconcile_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.clang-variadic-pointer-reconcile PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.clang-variadic-pointer-graph COMMAND nsc_cpp_variadic_pointer_graph_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}")
            set_tests_properties(nsc.cpp-interop.clang-variadic-pointer-graph PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.session COMMAND nsc_cpp_session_tests
                "${CLANG_INSTALL_PREFIX}/lib/clang/23" "${NSC_CPP_INTEROP_TEST_ROOT}"
                "${CLANG_INSTALL_PREFIX}/bin/clang${CMAKE_EXECUTABLE_SUFFIX}")
            set_tests_properties(nsc.cpp-interop.session PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
            add_test(NAME nsc.cpp-interop.incompatible-clang
                COMMAND "${CMAKE_COMMAND}"
                    "-DNSC_EXPECTED_CLANG_VERSION=${LLVM_PACKAGE_VERSION}"
                    "-DNSC_TEST_BINARY_DIR=${CMAKE_BINARY_DIR}/cpp-incompatible-clang"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/nativesharp-interop/pruebas-version-clang/verify.cmake")
            set_tests_properties(nsc.cpp-interop.incompatible-clang PROPERTIES
                ENVIRONMENT "TMP=${NSC_CPP_INTEROP_TEST_ROOT};TEMP=${NSC_CPP_INTEROP_TEST_ROOT}")
        endif()
    endif()
    if(WIN32 AND NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
        find_library(NSC_LLVM_C_IMPORT_LIBRARY
            NAMES LLVM-C
            HINTS ${LLVM_LIBRARY_DIRS}
            REQUIRED)
        find_file(NSC_LLVM_C_RUNTIME
            NAMES LLVM-C.dll
            HINTS "${LLVM_TOOLS_BINARY_DIR}"
            REQUIRED)
        message(STATUS
            "NativeSharp LLVM backend: LLVM ${LLVM_PACKAGE_VERSION} dynamic development host")
        list(APPEND NSC_LLVM_LINK_LIBRARIES "${NSC_LLVM_C_IMPORT_LIBRARY}")
    else()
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
    endif()
else()
    if(NSC_ENABLE_CPP_INTEROP)
        message(FATAL_ERROR
            "C/C++ interoperability requires the LLVM 23.1.0 CMake package")
    endif()
    if(WIN32)
        message(FATAL_ERROR
            "NativeSharp requires the LLVM ${NSC_LLVM_MAJOR_VERSION} CMake package and its static "
            "component libraries; "
            "the monolithic LLVM-C.dll/import-library fallback is forbidden on Windows")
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
    src/LLVM/Internal/CodeViewProcedureRanges.cpp
    src/LLVM/Internal/CoffObjectFile.cpp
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
    src/LLVM/Internal/WinEhCatchSwitchPhiLegalization.cpp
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
    src/LLVM/Lowering/OopLlvmGeneiSection.cpp
    src/LLVM/Lowering/OopLlvmInlineAssembly.cpp
    src/LLVM/Lowering/OopLlvmOperators.cpp
    src/LLVM/Lowering/OopLlvmRuntimeDebugTrace.cpp
    src/LLVM/Lowering/OopLlvmRuntimeDeclarations.cpp
    src/LLVM/Lowering/OopLlvmStatements.cpp
    src/LLVM/Lowering/OopLlvmStaticLocals.cpp
    src/LLVM/Lowering/OopLlvmStaticState.cpp
    src/LLVM/Lowering/OopLlvmStructuredExits.cpp
    src/LLVM/Lowering/OopLlvmThunksAndWrappers.cpp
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
    src/LLVM/CoffObjectVerifier.cpp)
# ThinLtoBackend.cpp is the only file that uses LLVM's C++ API (llvm::lto); it is compiled without RTTI
# like the LLVM libraries it links. ThinLtoBackend.cpp es el unico archivo con la API C++ de LLVM; se
# compila sin RTTI, igual que las bibliotecas de LLVM que enlaza.
if(MSVC)
    set_source_files_properties(src/LLVM/Internal/ThinLtoBackend.cpp PROPERTIES COMPILE_OPTIONS "/GR-")
else()
    set_source_files_properties(src/LLVM/Internal/ThinLtoBackend.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()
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
    src/Runtime/RuntimeCapabilityReport.cpp
    src/Runtime/WindowsRuntimeBuilder.cpp)

target_include_directories(nsc_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_runtime PUBLIC nsc_llvm)
target_compile_features(nsc_runtime PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_runtime)

add_library(nsc_linker STATIC
    src/Linker/LldLinker.cpp
    src/Linker/CoffArchiveVerifier.cpp
    src/Linker/Internal/LinkToolIdentity.cpp
    src/Linker/Internal/ScopedTemporaryDirectory.cpp
    src/Linker/Internal/TemporaryFiles.cpp
    src/Linker/PeExecutableVerifier.cpp
    src/Linker/ExternalImportValidation.cpp
    src/Linker/PdbVerifier.cpp
    src/Linker/WindowsExecutableBuilder.cpp
    src/Linker/WindowsLibraryBuilder.cpp
    src/Linker/UnicodeDllLoader.cpp
    src/Linker/WindowsRuntimeLibrary.cpp
    src/Linker/WindowsRuntimeImports.cpp)

target_include_directories(nsc_linker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nsc_linker PUBLIC nsc_runtime nsc_llvm)
target_compile_definitions(nsc_linker PRIVATE
    NSC_DEFAULT_WINDOWS_RUNTIME_LIBRARY="${CMAKE_INSTALL_PREFIX}/lib/nativesharp/runtime/NativeSharp.Runtime.Win32.lib"
    NSC_DEFAULT_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY="${CMAKE_INSTALL_PREFIX}/sdk/win64/import-libraries")
target_compile_features(nsc_linker PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_linker)

if(WIN32)
    add_executable(nsc_windows_runtime_imports
        src/Linker/GenerateWindowsRuntimeImports.cpp)
    target_link_libraries(nsc_windows_runtime_imports PRIVATE nsc_linker)
    target_link_options(nsc_windows_runtime_imports PRIVATE
        "/libpath:${NSC_VS2026_CRT_LIBRARY_DIR}")
    target_compile_features(nsc_windows_runtime_imports PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_windows_runtime_imports)

    set(NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY
        "${CMAKE_CURRENT_BINARY_DIR}/sdk/win64/import-libraries")
    set(NSC_WINDOWS_RUNTIME_IMPORT_LIBRARIES
        "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}/KERNEL32.import.lib"
        "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}/KERNELBASE.import.lib"
        "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}/SHELL32.import.lib"
        "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}/UCRTBASE.import.lib")
    add_custom_command(
        OUTPUT ${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARIES}
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}"
            $<TARGET_FILE:nsc_windows_runtime_imports>
            "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        DEPENDS nsc_windows_runtime_imports
        COMMENT "Generating canonical NativeSharp Windows import libraries"
        VERBATIM)
    add_custom_target(nsc_windows_runtime_import_libraries ALL
        DEPENDS ${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARIES})
endif()

add_library(nsc_driver STATIC
    src/Driver/ArtifactPublisher.cpp
    src/Driver/BreakingChangeLedger.cpp
    src/Driver/CompilationProfile.cpp
    src/Driver/CompilationTelemetry.cpp
    src/Driver/CompilationInputManifestFactory.cpp
    src/Driver/CompilerActionDispatcher.cpp
    src/Driver/CppIndexDump.cpp
    src/Driver/CompilerConsole.cpp
    src/Driver/CrashDiagnostics.cpp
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
    src/Driver/RuntimeClosurePackaging.cpp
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
    if(NSC_CPP_INTEROP_SESSION_TESTS)
        target_link_libraries(nsc_cpp_session_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_abi_probe_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_record_value_traits_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_record_value_operations_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_record_value_observation_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_regcall_record_plan_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_variadic_pointer_probe_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_variadic_pointer_reconcile_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_variadic_pointer_graph_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_c_identity_tests PRIVATE nsc_driver)
        target_link_libraries(nsc_cpp_c_anonymous_identity_tests PRIVATE nsc_driver)
    endif()
endif()
target_compile_features(nsc_driver PUBLIC cxx_std_20)
nsc_enable_warnings(nsc_driver)

# nsc cae en build/bin/ -- CMAKE_RUNTIME_OUTPUT_DIRECTORY ya quedo en ${CMAKE_BINARY_DIR}/bin
# desde el bloque de arriba (justo despues de los option()), asi que no hace falta reasignarla
# aqui; solo cambia de nuevo mas abajo, justo antes del primer add_executable() de test.
add_executable(nsc
    src/nsc/Internal/TeeBuffer.cpp
    src/nsc/main.cpp)
target_link_libraries(nsc PRIVATE nsc_driver)
if(WIN32)
    add_dependencies(nsc nsc_windows_runtime_import_libraries)
    target_link_options(nsc PRIVATE "/libpath:${NSC_VS2026_CRT_LIBRARY_DIR}")
endif()
target_compile_features(nsc PRIVATE cxx_std_20)
nsc_enable_warnings(nsc)
if(MSVC)
    # PE/COFF otherwise records the wall-clock link timestamp. /Brepro replaces that incidental
    # value with deterministic content-derived data; ordinary builds still differ because their
    # explicit NativeSharp build identity is intentionally unique.
    target_link_options(nsc PRIVATE /Brepro)
    # EN: LKF-457: semantic analysis, HIR, MIR and LLVM lowering walk the tree of an expression
    #     recursively in places, and the default 1 MiB thread stack overflowed (0xC00000FD) on a
    #     generated expression of 5000 terms. The compilation workers are std::thread instances,
    #     which take the reserve of the executable, so nsc reserves 128 MiB per thread. Only the
    #     pages a deep tree touches are committed.
    # ES: LKF-457: el análisis semántico, HIR, MIR y el lowering LLVM recorren en algunos puntos el
    #     árbol de una expresión de forma recursiva, y la pila de 1 MiB por hilo se desbordaba
    #     (0xC00000FD) con una expresión generada de 5000 términos. Los workers de compilación son
    #     std::thread, que toman la reserva del ejecutable, así que nsc reserva 128 MiB por hilo. Solo
    #     se confirman las páginas que toca un árbol profundo.
    target_link_options(nsc PRIVATE /STACK:134217728)
endif()

if(WIN32)
    find_program(NSC_LLVM_READOBJ
        NAMES llvm-readobj
        HINTS "${LLVM_TOOLS_BINARY_DIR}"
        REQUIRED)
    if(NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
        add_custom_command(TARGET nsc POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${NSC_LLVM_C_RUNTIME}" "$<TARGET_FILE_DIR:nsc>/LLVM-C.dll"
            COMMAND "${CMAKE_COMMAND}"
                "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
                "-DLLVM_READOBJ=${NSC_LLVM_READOBJ}"
                -DNSC_ALLOW_LLVM_C=TRUE
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpStaticHostRuntime.cmake"
            COMMENT "Preparando nsc.exe dinamico de desarrollo con runtime MSVC estatico"
            VERBATIM)
    else()
        add_custom_command(TARGET nsc POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_FILE_DIR:nsc>/LLVM-C.dll"
            COMMAND "${CMAKE_COMMAND}"
                "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
                "-DLLVM_READOBJ=${NSC_LLVM_READOBJ}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpStaticHostRuntime.cmake"
            COMMENT "Verificando que nsc.exe no dependa de LLVM-C ni del runtime dinamico de MSVC"
            VERBATIM)
    endif()
endif()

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
set(NSC_WINDOWS_RUNTIME_LIBRARY
    "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharp.Runtime.Win32.lib")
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
    COMMAND "${CMAKE_COMMAND}" -E env
        "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}"
        $<TARGET_FILE:nsc> --write-windows-runtime-library "${NSC_WINDOWS_RUNTIME_LIBRARY}"
    # El nsc recien construido resuelve su biblioteca de runtime en <ejecutable>/../lib/nativesharp/runtime y,
    # si no esta, cae en NSC_DEFAULT_WINDOWS_RUNTIME_LIBRARY, que apunta al prefijo de instalacion. En un arbol
    # de desarrollo eso significa enlazar contra el runtime de la instalacion anterior, con el ABI de entonces:
    # el compilador de hoy emite llamadas a simbolos que esa biblioteca no tiene y la verificacion las rechaza.
    # La copia deja junto al ejecutable la biblioteca que el mismo acaba de generar.
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "$<TARGET_FILE_DIR:nsc>/../lib/nativesharp/runtime"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "$<TARGET_FILE_DIR:nsc>/../lib/nativesharp/runtime/NativeSharp.Runtime.Win32.lib"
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
               "${NSC_WINDOWS_RUNTIME_LIBRARY}"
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
set(NSC_LIBRARIES_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../nativesharp-libraries" CACHE PATH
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
    "bin/nsc.exe"
    "sdk/win64/nativesharp-runtime.nsimports"
    "lib/nativesharp/runtime/NativeSharp.Runtime.Win32.lib"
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
if(WIN32 AND NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
    list(APPEND NSC_INSTALLATION_EXPECTED_PATHS "bin/LLVM-C.dll")
endif()
if(WIN32)
    list(APPEND NSC_INSTALLATION_EXPECTED_PATHS
        "sdk/win64/import-libraries/KERNEL32.import.lib"
        "sdk/win64/import-libraries/KERNELBASE.import.lib"
        "sdk/win64/import-libraries/SHELL32.import.lib"
        "sdk/win64/import-libraries/UCRTBASE.import.lib")
endif()
foreach(_nsc_install_file IN LISTS NSC_INSTALLATION_LIBRARY_FILES)
    list(APPEND NSC_INSTALLATION_EXPECTED_PATHS "lib/${_nsc_install_file}")
endforeach()
# EN: AB0 I3 (T138, T139). The C/C++ interop needs only Clang's resource headers (stddef.h, stdarg.h, the
#     intrinsics): Clang itself is linked into nsc. They are installed as <prefix>/lib/clang/<major>/include, so the
#     default --cpp-clang-root is the installation itself (CompilerSession). On the build machine they come from
#     the Clang installation nsc is linked against (NSC_CPP_CLANG_PREFIX, from find_package(Clang 23.1.0 EXACT)
#     above): the headers always match the Clang inside nsc, and no fixed path such as C:\clang-llvm is named.
#     Every file is listed in the installation inventory, as the other installed trees are.
# ES: AB0 I3 (T138, T139). Las cabeceras de recursos de Clang se instalan en <prefijo>/lib/clang/<mayor>/include,
#     tomadas de la instalacion de Clang contra la que se enlaza nsc.
set(NSC_CLANG_RESOURCE_INCLUDE_SOURCE)
if(NSC_ENABLE_CPP_INTEROP AND DEFINED NSC_CPP_CLANG_PREFIX)
    set(NSC_CLANG_RESOURCE_INCLUDE_SOURCE "${NSC_CPP_CLANG_PREFIX}/lib/clang/${LLVM_VERSION_MAJOR}/include")
    if(NOT IS_DIRECTORY "${NSC_CLANG_RESOURCE_INCLUDE_SOURCE}")
        message(FATAL_ERROR
            "C/C++ interoperability installs Clang's resource headers, but "
            "${NSC_CLANG_RESOURCE_INCLUDE_SOURCE} does not exist")
    endif()
    file(GLOB_RECURSE _nsc_clang_resource_files
        CONFIGURE_DEPENDS
        LIST_DIRECTORIES false
        RELATIVE "${NSC_CLANG_RESOURCE_INCLUDE_SOURCE}"
        "${NSC_CLANG_RESOURCE_INCLUDE_SOURCE}/*")
    foreach(_nsc_clang_resource_file IN LISTS _nsc_clang_resource_files)
        list(APPEND NSC_INSTALLATION_EXPECTED_PATHS
            "lib/clang/${LLVM_VERSION_MAJOR}/include/${_nsc_clang_resource_file}")
    endforeach()
endif()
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
if(NOT WIN32)
    set_target_properties(nsc PROPERTIES
        BUILD_WITH_INSTALL_RPATH TRUE
        INSTALL_RPATH "${LLVM_LIBRARY_DIRS}")
endif()
install(TARGETS nsc RUNTIME DESTINATION bin)
if(WIN32 AND NSC_HOST_LINKAGE STREQUAL "DYNAMIC")
    install(FILES "${NSC_LLVM_C_RUNTIME}" DESTINATION bin)
endif()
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
# EN: AB0 I3 (T138): Clang's resource headers (see NSC_CLANG_RESOURCE_INCLUDE_SOURCE above).
# ES: AB0 I3 (T138): las cabeceras de recursos de Clang.
if(NSC_CLANG_RESOURCE_INCLUDE_SOURCE)
    install(DIRECTORY "${NSC_CLANG_RESOURCE_INCLUDE_SOURCE}/"
        DESTINATION "lib/clang/${LLVM_VERSION_MAJOR}/include")
endif()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/sdk/win64/nativesharp-runtime.nsimports"
    DESTINATION sdk/win64)
if(WIN32)
    install(FILES ${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARIES}
        DESTINATION sdk/win64/import-libraries)
endif()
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
install(FILES "${NSC_WINDOWS_RUNTIME_LIBRARY}" DESTINATION lib/nativesharp/runtime)
install(FILES "${NSC_INSTALLATION_FILE_LIST}" DESTINATION share/nativesharp/toolchain)
if(WIN32)
    # La verificacion corre al FINAL: no basta que CMake haya intentado copiar los archivos. El
    # nsc ya instalado valida el contrato y la superficie minima desde el prefijo efectivo, incluido
    # uno reemplazado mediante `cmake --install --prefix`.
    install(SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyInstalledNativeSharp.cmake")
endif()

option(NSC_TEST_INFRASTRUCTURE_V2
    "Build only the consolidated unit executable and the manifest/suite harnesses" OFF)
set(NSC_TEST_SUITE_PREFIX "" CACHE PATH
    "A: prefix providing the NativeSharp libraries used by isolated O0 tests")
set(NSC_TEST_JOBS "1" CACHE STRING
    "Maximum parallel manifest cases used by the consolidated O0 harness")

# =====================================================================================
# NSC_TEST_COMPILER -- EL COMPILADOR QUE MIDE CTEST.
#
# El valor por defecto es el compilador oficial instalado. Los arboles de build, fixtures y
# evidencia viven en A:, pero CTest siempre mide las herramientas publicadas en C:\native-sharp.
#
# Una corrida de certificacion que necesite medir deliberadamente otro artefacto puede pasar
# `-DNSC_TEST_COMPILER=<ruta>`. Ese override es explicito y se valida al configurar; nunca se
# selecciona una instalacion externa de forma silenciosa.
# =====================================================================================
if(NOT NSC_TEST_INFRASTRUCTURE_V2)
    set(NSC_TEST_COMPILER "C:/native-sharp/bin/nsc.exe" CACHE FILEPATH
        "Ejecutable nsc oficial que mide ctest")
    message(STATUS "ctest mide el compilador: ${NSC_TEST_COMPILER}")
    if(NOT EXISTS "${NSC_TEST_COMPILER}")
        message(WARNING
            "NSC_TEST_COMPILER todavia no existe: ${NSC_TEST_COMPILER} -- los tests que lo "
            "invocan saldran `Not Run`; construya o corrija el override explicito")
    endif()
else()
    message(STATUS "ctest v2 mide exclusivamente el target nsc construido en este arbol")
endif()
set(NSC_BOOTSTRAP_LOCK "${CMAKE_CURRENT_SOURCE_DIR}/selfhost/bootstrap/bootstrap.lock" CACHE FILEPATH
    "Lock físico del bootstrap; nscbuilder usa una copia inmutable por corrida")

set(NSC_TEST_NSASM "" CACHE FILEPATH
    "Ejecutable NSAsm opcional para gates de integracion de codigo especializado")

if(NSC_BUILD_TESTS)
    enable_testing()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    if(NSC_TEST_INFRASTRUCTURE_V2)
        if(NOT IS_DIRECTORY "${NSC_TEST_SUITE_PREFIX}/bin" OR
           NOT IS_DIRECTORY "${NSC_TEST_SUITE_PREFIX}/lib")
            message(FATAL_ERROR
                "NSC_TEST_INFRASTRUCTURE_V2 requires NSC_TEST_SUITE_PREFIX with bin and lib")
        endif()
        if(NOT NSC_TEST_JOBS MATCHES "^[1-9][0-9]*$")
            message(FATAL_ERROR "NSC_TEST_JOBS must be a positive integer")
        endif()

        set(_nsc_test_path_entries)
        if(DEFINED ENV{SystemRoot})
            file(TO_CMAKE_PATH "$ENV{SystemRoot}" _nsc_test_system_root)
            list(APPEND _nsc_test_path_entries
                "${_nsc_test_system_root}/System32"
                "${_nsc_test_system_root}")
        endif()
        foreach(_nsc_test_tool IN ITEMS
                "${CMAKE_COMMAND}"
                "${CMAKE_MAKE_PROGRAM}"
                "${Python3_EXECUTABLE}"
                "${CMAKE_C_COMPILER}"
                "${CMAKE_CXX_COMPILER}"
                "${NSC_NSLINK_EXECUTABLE}")
            get_filename_component(_nsc_test_tool_directory "${_nsc_test_tool}" DIRECTORY)
            list(APPEND _nsc_test_path_entries "${_nsc_test_tool_directory}")
        endforeach()
        list(REMOVE_DUPLICATES _nsc_test_path_entries)
        list(JOIN _nsc_test_path_entries "\\;" _nsc_test_execution_path)
        set(NSC_TEST_V2_ENVIRONMENT
            "PATH=${_nsc_test_execution_path}"
            "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}"
            "NS_LIB_ROOT=${NSC_TEST_SUITE_PREFIX}/lib"
            "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}")

        set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
        add_subdirectory(tests/unit)

        add_test(
            NAME nsc.harness.cases-o0
            COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/harness/run_nsc_tests.py"
                --nsc "$<TARGET_FILE:nsc>"
                --nslink "${NSC_NSLINK_EXECUTABLE}"
                --library-root "${NSC_TEST_SUITE_PREFIX}/lib"
                --runtime-library "${NSC_WINDOWS_RUNTIME_LIBRARY}"
                --jobs "${NSC_TEST_JOBS}"
                --work-root "${CMAKE_BINARY_DIR}/harness-work"
                --results-root "${CMAKE_BINARY_DIR}/harness-results"
                --all)
        set_tests_properties(
            nsc.harness.cases-o0
            PROPERTIES
                ENVIRONMENT "${NSC_TEST_V2_ENVIRONMENT}")

        add_test(
            NAME nsc.harness.specialized-o0
            COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/harness/run_nsc_tests.py"
                --nsc "$<TARGET_FILE:nsc>"
                --nslink "${NSC_NSLINK_EXECUTABLE}"
                --build-dir "${CMAKE_BINARY_DIR}"
                --suite-prefix "${NSC_TEST_SUITE_PREFIX}"
                --jobs 1
                # SH44 deliberately adds a long path suffix.  Keep the v2 prefix
                # short so the fixture, rather than harness nesting, owns that
                # path-length budget on Windows.
                --work-root "${CMAKE_BINARY_DIR}/w"
                --results-root "${CMAKE_BINARY_DIR}/harness-results"
                --all-suites)
        set_tests_properties(
            nsc.harness.specialized-o0
            PROPERTIES
                ENVIRONMENT "${NSC_TEST_V2_ENVIRONMENT}"
                RUN_SERIAL TRUE)

        add_custom_target(pruebas DEPENDS nsc nsc_unit_tests)
        message(STATUS
            "test infrastructure v2: 1 consolidated executable, manifest harness and suite adapter")
    else()

    add_executable(
        nsc_language_t00_constitution_tests
        tests/unit/NativeSharpT00ConstitutionTests.cpp)
    target_link_libraries(
        nsc_language_t00_constitution_tests
        PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_language_t00_constitution_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t00_constitution_tests)
    add_test(NAME nsc.language.t00.constitution COMMAND nsc_language_t00_constitution_tests)

    add_executable(
        nsc_legacy_language_label_tests
        tests/unit/LegacyLanguageLabelTests.cpp)
    target_link_libraries(
        nsc_legacy_language_label_tests
        PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_legacy_language_label_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_legacy_language_label_tests)
    add_test(
        NAME nsc.compilation.legacy-language-label
        COMMAND nsc_legacy_language_label_tests)

    add_executable(
        nsc_precompiled_legacy_language_label_tests
        tests/unit/PrecompiledLegacyLanguageLabelTests.cpp)
    target_link_libraries(
        nsc_precompiled_legacy_language_label_tests
        PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
    target_compile_features(
        nsc_precompiled_legacy_language_label_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_legacy_language_label_tests)
    add_test(
        NAME nsc.compilation.precompiled-legacy-language-label
        COMMAND nsc_precompiled_legacy_language_label_tests)

    add_executable(
        nsc_implicit_legacy_language_semantics_tests
        tests/unit/ImplicitLegacyLanguageSemanticsTests.cpp)
    target_link_libraries(
        nsc_implicit_legacy_language_semantics_tests
        PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(
        nsc_implicit_legacy_language_semantics_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_implicit_legacy_language_semantics_tests)
    add_test(
        NAME nsc.compilation.implicit-legacy-language-semantics
        COMMAND nsc_implicit_legacy_language_semantics_tests)

    add_executable(
        nsc_implicit_language_feature_recognition_tests
        tests/unit/ImplicitLanguageFeatureRecognitionTests.cpp)
    target_link_libraries(
        nsc_implicit_language_feature_recognition_tests
        PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(
        nsc_implicit_language_feature_recognition_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_implicit_language_feature_recognition_tests)
    add_test(
        NAME nsc.compilation.implicit-language-feature-recognition
        COMMAND nsc_implicit_language_feature_recognition_tests)

    add_executable(
        nsc_language_t01_expression_tests
        tests/unit/NativeSharpT01ExpressionTests.cpp)
    target_link_libraries(
        nsc_language_t01_expression_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_language_t01_expression_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t01_expression_tests)
    add_test(NAME nsc.language.t01.expressions COMMAND nsc_language_t01_expression_tests)

    add_executable(
        nsc_language_t01_named_argument_tests
        tests/unit/NativeSharpT01NamedArgumentTests.cpp)
    target_link_libraries(
        nsc_language_t01_named_argument_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_named_argument_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_named_argument_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_named_argument_tests)
    add_test(
        NAME nsc.language.t01.named-arguments
        COMMAND nsc_language_t01_named_argument_tests)

    add_executable(
        nsc_language_t01_typed_parameter_pack_tests
        tests/unit/NativeSharpT01TypedParameterPackTests.cpp)
    target_link_libraries(
        nsc_language_t01_typed_parameter_pack_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_typed_parameter_pack_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_typed_parameter_pack_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_typed_parameter_pack_tests)
    add_test(
        NAME nsc.language.t01.typed-parameter-packs
        COMMAND nsc_language_t01_typed_parameter_pack_tests)

    add_executable(
        nsc_language_t01_null_aware_operator_tests
        tests/unit/NativeSharpT01NullAwareOperatorTests.cpp)
    target_link_libraries(
        nsc_language_t01_null_aware_operator_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_null_aware_operator_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_null_aware_operator_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_null_aware_operator_tests)
    add_test(
        NAME nsc.language.t01.null-aware-operators
        COMMAND nsc_language_t01_null_aware_operator_tests)

    add_executable(
        nsc_language_t01_range_index_tests
        tests/unit/NativeSharpT01RangeIndexTests.cpp)
    target_link_libraries(
        nsc_language_t01_range_index_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_range_index_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_range_index_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_range_index_tests)
    add_test(
        NAME nsc.language.t01.range-index
        COMMAND nsc_language_t01_range_index_tests)

    add_executable(
        nsc_language_t01_generalized_initializer_tests
        tests/unit/NativeSharpT01GeneralizedInitializerTests.cpp)
    target_link_libraries(
        nsc_language_t01_generalized_initializer_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_generalized_initializer_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_generalized_initializer_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_generalized_initializer_tests)
    add_test(
        NAME nsc.language.t01.generalized-initializers
        COMMAND nsc_language_t01_generalized_initializer_tests)

    add_executable(
        nsc_language_t01_static_interpolation_tests
        tests/unit/NativeSharpT01StaticInterpolationTests.cpp)
    target_link_libraries(
        nsc_language_t01_static_interpolation_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_static_interpolation_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_static_interpolation_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_static_interpolation_tests)
    add_test(
        NAME nsc.language.t01.static-interpolation
        COMMAND nsc_language_t01_static_interpolation_tests)

    add_executable(
        nsc_language_t01_with_expression_tests
        tests/unit/NativeSharpT01WithExpressionTests.cpp)
    target_link_libraries(
        nsc_language_t01_with_expression_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t01_with_expression_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t01_with_expression_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t01_with_expression_tests)
    add_test(
        NAME nsc.language.t01.with-expressions
        COMMAND nsc_language_t01_with_expression_tests)

    add_executable(
        nsc_language_t02_aggregate_tests
        tests/unit/NativeSharpT02AggregateTests.cpp)
    target_link_libraries(
        nsc_language_t02_aggregate_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_language_t02_aggregate_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t02_aggregate_tests)
    add_test(NAME nsc.language.t02.aggregates COMMAND nsc_language_t02_aggregate_tests)

    add_executable(
        nsc_language_t02_native_tuple_tests
        tests/unit/NativeSharpT02NativeTupleTests.cpp)
    target_link_libraries(
        nsc_language_t02_native_tuple_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_native_tuple_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_native_tuple_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_native_tuple_tests)
    add_test(
        NAME nsc.language.t02.native-tuples
        COMMAND nsc_language_t02_native_tuple_tests)

    add_executable(
        nsc_language_t02_tuple_literal_tests
        tests/unit/NativeSharpT02TupleLiteralTests.cpp)
    target_link_libraries(
        nsc_language_t02_tuple_literal_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_tuple_literal_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_tuple_literal_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_tuple_literal_tests)
    add_test(
        NAME nsc.language.t02.tuple-literals
        COMMAND nsc_language_t02_tuple_literal_tests)

    add_executable(
        nsc_language_t02_deconstruction_tests
        tests/unit/NativeSharpT02DeconstructionTests.cpp)
    target_link_libraries(
        nsc_language_t02_deconstruction_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_deconstruction_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_deconstruction_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_deconstruction_tests)
    add_test(
        NAME nsc.language.t02.deconstruction
        COMMAND nsc_language_t02_deconstruction_tests)

    add_executable(
        nsc_language_t02_native_record_tests
        tests/unit/NativeSharpT02NativeRecordTests.cpp)
    target_link_libraries(
        nsc_language_t02_native_record_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_native_record_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_native_record_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_native_record_tests)
    add_test(
        NAME nsc.language.t02.native-records
        COMMAND nsc_language_t02_native_record_tests)

    add_executable(
        nsc_language_t02_promoted_field_tests
        tests/unit/NativeSharpT02PromotedFieldTests.cpp)
    target_link_libraries(
        nsc_language_t02_promoted_field_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_promoted_field_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_promoted_field_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_promoted_field_tests)
    add_test(
        NAME nsc.language.t02.promoted-fields
        COMMAND nsc_language_t02_promoted_field_tests)

    add_executable(
        nsc_language_t02_aggregate_spread_tests
        tests/unit/NativeSharpT02AggregateSpreadTests.cpp)
    target_link_libraries(
        nsc_language_t02_aggregate_spread_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t02_aggregate_spread_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t02_aggregate_spread_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t02_aggregate_spread_tests)
    add_test(
        NAME nsc.language.t02.aggregate-spreads
        COMMAND nsc_language_t02_aggregate_spread_tests)

    add_executable(
        nsc_language_t29_procedural_ergonomics_tests
        tests/unit/NativeSharpT29ProceduralErgonomicsTests.cpp)
    target_link_libraries(nsc_language_t29_procedural_ergonomics_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t29_procedural_ergonomics_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t29_procedural_ergonomics_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_language_t29_procedural_ergonomics_tests)
    add_test(
        NAME nsc.language.t29.procedural-ergonomics
        COMMAND nsc_language_t29_procedural_ergonomics_tests)

    add_executable(
        nsc_language_t30_console_input_tests
        tests/unit/NativeSharpT30ConsoleInputTests.cpp)
    target_link_libraries(nsc_language_t30_console_input_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t30_console_input_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t30_console_input_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_t30_console_input_tests)
    add_test(
        NAME nsc.language.t30.console-input
        COMMAND nsc_language_t30_console_input_tests)

    add_executable(
        nsc_language_t31_array_borrow_tests
        tests/unit/NativeSharpT31ArrayBorrowTests.cpp)
    target_link_libraries(nsc_language_t31_array_borrow_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t31_array_borrow_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t31_array_borrow_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_t31_array_borrow_tests)
    add_test(
        NAME nsc.language.t31.array-borrow
        COMMAND nsc_language_t31_array_borrow_tests)

    add_executable(
        nsc_language_t32_range_array_tests
        tests/unit/NativeSharpT32RangeArrayTests.cpp)
    target_link_libraries(nsc_language_t32_range_array_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t32_range_array_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t32_range_array_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t32_range_array_tests)
    add_test(
        NAME nsc.language.t32.range-arrays
        COMMAND nsc_language_t32_range_array_tests)

    add_executable(
        nsc_language_t33_package_coherence_tests
        tests/unit/NativeSharpT33PackageCoherenceTests.cpp)
    target_link_libraries(nsc_language_t33_package_coherence_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t33_package_coherence_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t33_package_coherence_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_language_t33_package_coherence_tests)
    add_test(
        NAME nsc.language.t33.package-coherence
        COMMAND nsc_language_t33_package_coherence_tests)

    add_executable(
        nsc_language_t34_long_path_publication_tests
        tests/unit/NativeSharpT34LongPathPublicationTests.cpp)
    target_link_libraries(nsc_language_t34_long_path_publication_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t34_long_path_publication_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t34_long_path_publication_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t34_long_path_publication_tests)
    add_test(
        NAME nsc.language.t34.long-path-publication
        COMMAND nsc_language_t34_long_path_publication_tests)

    add_test(
        NAME nsc.language.t39.frontend-abi
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t39_frontend_abi"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t39-frontend-abi"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT39FrontendAbi.cmake")

    add_test(
        NAME nsc.language.t40.flow
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t40_flow"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t40-flow"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT40Flow.cmake")

    add_test(
        NAME nsc.language.t41.ownership
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t41_ownership"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t41-ownership"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT41Ownership.cmake")

    add_test(
        NAME nsc.language.t42.pointers-linkage
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t42_pointers_linkage"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t42-pointers-linkage"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT42PointersLinkage.cmake")

    add_test(
        NAME nsc.language.t43.callables-events
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t43_callables_events"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t43-callables-events"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT43CallablesEvents.cmake")

    add_test(
        NAME nsc.language.t44.metadata-closure
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t44_metadata_closure"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t44-metadata-closure"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT44MetadataClosure.cmake")

    add_executable(
        nsc_language_t49_language_surface_tests
        tests/unit/NativeSharpT49LanguageSurfaceTests.cpp)
    target_link_libraries(
        nsc_language_t49_language_surface_tests
        PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_language_t49_language_surface_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t49_language_surface_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t49_language_surface_tests)
    add_test(
        NAME nsc.language.t49.language-surface
        COMMAND nsc_language_t49_language_surface_tests)

    add_executable(
        nsc_language_t03_sum_type_tests
        tests/unit/NativeSharpT03SumTypeTests.cpp)
    target_link_libraries(
        nsc_language_t03_sum_type_tests
        PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t03_sum_type_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t03_sum_type_tests)
    add_test(NAME nsc.language.t03.sum-types COMMAND nsc_language_t03_sum_type_tests)

    add_executable(
        nsc_language_t03_tagged_variant_tests
        tests/unit/NativeSharpT03TaggedVariantTests.cpp)
    target_link_libraries(
        nsc_language_t03_tagged_variant_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_tagged_variant_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_tagged_variant_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_tagged_variant_tests)
    add_test(
        NAME nsc.language.t03.tagged-variants
        COMMAND nsc_language_t03_tagged_variant_tests)

    add_executable(
        nsc_language_t03_fundamental_pattern_tests
        tests/unit/NativeSharpT03FundamentalPatternTests.cpp)
    target_link_libraries(
        nsc_language_t03_fundamental_pattern_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_fundamental_pattern_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_fundamental_pattern_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_fundamental_pattern_tests)
    add_test(
        NAME nsc.language.t03.fundamental-patterns
        COMMAND nsc_language_t03_fundamental_pattern_tests)

    add_executable(
        nsc_language_t03_exhaustive_match_tests
        tests/unit/NativeSharpT03ExhaustiveMatchTests.cpp)
    target_link_libraries(
        nsc_language_t03_exhaustive_match_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_exhaustive_match_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_exhaustive_match_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_exhaustive_match_tests)
    add_test(
        NAME nsc.language.t03.exhaustive-match
        COMMAND nsc_language_t03_exhaustive_match_tests)

    add_executable(
        nsc_language_t03_conditional_pattern_tests
        tests/unit/NativeSharpT03ConditionalPatternTests.cpp)
    target_link_libraries(
        nsc_language_t03_conditional_pattern_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_conditional_pattern_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_conditional_pattern_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_conditional_pattern_tests)
    add_test(
        NAME nsc.language.t03.conditional-patterns
        COMMAND nsc_language_t03_conditional_pattern_tests)

    add_executable(
        nsc_language_t03_pattern_guard_tests
        tests/unit/NativeSharpT03PatternGuardTests.cpp)
    target_link_libraries(
        nsc_language_t03_pattern_guard_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_pattern_guard_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_pattern_guard_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_pattern_guard_tests)
    add_test(
        NAME nsc.language.t03.pattern-guards
        COMMAND nsc_language_t03_pattern_guard_tests)

    add_executable(
        nsc_language_t03_c_union_tests
        tests/unit/NativeSharpT03CUnionTests.cpp)
    target_link_libraries(
        nsc_language_t03_c_union_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t03_c_union_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t03_c_union_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t03_c_union_tests)
    add_test(
        NAME nsc.language.t03.c-unions
        COMMAND nsc_language_t03_c_union_tests)

    add_executable(
        nsc_language_t04_generic_tests
        tests/unit/NativeSharpT04GenericTests.cpp)
    target_link_libraries(nsc_language_t04_generic_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t04_generic_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t04_generic_tests)
    add_test(NAME nsc.language.t04.generics COMMAND nsc_language_t04_generic_tests)

    add_executable(
        nsc_language_t04_declarative_constraint_tests
        tests/unit/NativeSharpT04DeclarativeConstraintTests.cpp)
    target_link_libraries(
        nsc_language_t04_declarative_constraint_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_declarative_constraint_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_declarative_constraint_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_declarative_constraint_tests)
    add_test(
        NAME nsc.language.t04.declarative-constraints
        COMMAND nsc_language_t04_declarative_constraint_tests)

    add_executable(
        nsc_language_t04_const_generic_tests
        tests/unit/NativeSharpT04ConstGenericTests.cpp)
    target_link_libraries(
        nsc_language_t04_const_generic_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_const_generic_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_const_generic_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_const_generic_tests)
    add_test(
        NAME nsc.language.t04.const-generics
        COMMAND nsc_language_t04_const_generic_tests)

    add_executable(
        nsc_language_t04_generic_pack_tests
        tests/unit/NativeSharpT04GenericPackTests.cpp)
    target_link_libraries(
        nsc_language_t04_generic_pack_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_generic_pack_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_generic_pack_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_generic_pack_tests)
    add_test(
        NAME nsc.language.t04.generic-packs
        COMMAND nsc_language_t04_generic_pack_tests)

    add_executable(
        nsc_language_t04_bidirectional_inference_tests
        tests/unit/NativeSharpT04BidirectionalInferenceTests.cpp)
    target_link_libraries(
        nsc_language_t04_bidirectional_inference_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_bidirectional_inference_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_bidirectional_inference_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_bidirectional_inference_tests)
    add_test(
        NAME nsc.language.t04.bidirectional-inference
        COMMAND nsc_language_t04_bidirectional_inference_tests)

    add_executable(
        nsc_language_t04_type_alias_tests
        tests/unit/NativeSharpT04TypeAliasTests.cpp)
    target_link_libraries(
        nsc_language_t04_type_alias_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_type_alias_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_type_alias_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_type_alias_tests)
    add_test(
        NAME nsc.language.t04.type-aliases
        COMMAND nsc_language_t04_type_alias_tests)

    add_executable(
        nsc_language_t04_specialization_tests
        tests/unit/NativeSharpT04SpecializationTests.cpp)
    target_link_libraries(
        nsc_language_t04_specialization_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_specialization_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_specialization_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_specialization_tests)
    add_test(
        NAME nsc.language.t04.controlled-specialization
        COMMAND nsc_language_t04_specialization_tests)

    add_executable(
        nsc_language_t04_generic_resource_limit_tests
        tests/unit/NativeSharpT04GenericResourceLimitTests.cpp)
    target_link_libraries(
        nsc_language_t04_generic_resource_limit_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t04_generic_resource_limit_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t04_generic_resource_limit_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t04_generic_resource_limit_tests)
    add_test(
        NAME nsc.language.t04.generic-resource-limits
        COMMAND nsc_language_t04_generic_resource_limit_tests)

    add_executable(
        nsc_language_t05_trait_tests
        tests/unit/NativeSharpT05TraitTests.cpp)
    target_link_libraries(nsc_language_t05_trait_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t05_trait_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t05_trait_tests)
    add_test(NAME nsc.language.t05.traits COMMAND nsc_language_t05_trait_tests)

    add_executable(
        nsc_language_t05_trait_declaration_tests
        tests/unit/NativeSharpT05TraitDeclarationTests.cpp)
    target_link_libraries(
        nsc_language_t05_trait_declaration_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_trait_declaration_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_trait_declaration_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_trait_declaration_tests)
    add_test(
        NAME nsc.language.t05.trait-declarations
        COMMAND nsc_language_t05_trait_declaration_tests)

    add_executable(
        nsc_language_t05_impl_coherence_tests
        tests/unit/NativeSharpT05ImplCoherenceTests.cpp)
    target_link_libraries(
        nsc_language_t05_impl_coherence_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_impl_coherence_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_impl_coherence_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_impl_coherence_tests)
    add_test(
        NAME nsc.language.t05.impl-coherence
        COMMAND nsc_language_t05_impl_coherence_tests)

    add_executable(
        nsc_language_t05_associated_item_tests
        tests/unit/NativeSharpT05AssociatedItemTests.cpp)
    target_link_libraries(
        nsc_language_t05_associated_item_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_associated_item_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_associated_item_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_associated_item_tests)
    add_test(
        NAME nsc.language.t05.associated-items
        COMMAND nsc_language_t05_associated_item_tests)

    add_executable(
        nsc_language_t05_opaque_result_tests
        tests/unit/NativeSharpT05OpaqueResultTests.cpp)
    target_link_libraries(
        nsc_language_t05_opaque_result_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_opaque_result_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_opaque_result_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_opaque_result_tests)
    add_test(
        NAME nsc.language.t05.opaque-results
        COMMAND nsc_language_t05_opaque_result_tests)

    add_executable(
        nsc_language_t05_trait_object_tests
        tests/unit/NativeSharpT05TraitObjectTests.cpp)
    target_link_libraries(
        nsc_language_t05_trait_object_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_trait_object_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_trait_object_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_trait_object_tests)
    add_test(
        NAME nsc.language.t05.trait-objects
        COMMAND nsc_language_t05_trait_object_tests)

    add_executable(
        nsc_language_t05_extension_method_tests
        tests/unit/NativeSharpT05ExtensionMethodTests.cpp)
    target_link_libraries(
        nsc_language_t05_extension_method_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_extension_method_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_extension_method_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_extension_method_tests)
    add_test(
        NAME nsc.language.t05.extension-methods
        COMMAND nsc_language_t05_extension_method_tests)

    add_executable(
        nsc_language_t05_operator_trait_tests
        tests/unit/NativeSharpT05OperatorTraitTests.cpp)
    target_link_libraries(
        nsc_language_t05_operator_trait_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t05_operator_trait_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t05_operator_trait_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t05_operator_trait_tests)
    add_test(
        NAME nsc.language.t05.operator-traits
        COMMAND nsc_language_t05_operator_trait_tests)

    add_executable(
        nsc_length_prefixed_decoder_tests
        tests/unit/LengthPrefixedDecoderTests.cpp)
    target_link_libraries(nsc_length_prefixed_decoder_tests PRIVATE nsc_driver)
    target_compile_features(nsc_length_prefixed_decoder_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_length_prefixed_decoder_tests)
    add_test(NAME nsc.compiler.length-prefixed-decoders COMMAND nsc_length_prefixed_decoder_tests)
    set_tests_properties(nsc.compiler.length-prefixed-decoders PROPERTIES TIMEOUT 60)

    add_executable(
        nsc_language_t06_ownership_tests
        tests/unit/NativeSharpT06OwnershipTests.cpp)
    target_link_libraries(nsc_language_t06_ownership_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t06_ownership_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t06_ownership_tests)
    add_test(NAME nsc.language.t06.ownership COMMAND nsc_language_t06_ownership_tests)

    add_executable(
        nsc_language_t06_move_only_tests
        tests/unit/NativeSharpT06MoveOnlyTests.cpp)
    target_link_libraries(
        nsc_language_t06_move_only_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_move_only_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_move_only_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_move_only_tests)
    add_test(NAME nsc.language.t06.move-only-defaults COMMAND nsc_language_t06_move_only_tests)

    add_executable(
        nsc_language_t06_partial_move_tests
        tests/unit/NativeSharpT06PartialMoveTests.cpp)
    target_link_libraries(
        nsc_language_t06_partial_move_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_partial_move_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_partial_move_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_partial_move_tests)
    add_test(NAME nsc.language.t06.partial-moves COMMAND nsc_language_t06_partial_move_tests)

    add_executable(
        nsc_language_t06_reborrow_split_tests
        tests/unit/NativeSharpT06ReborrowSplitTests.cpp)
    target_link_libraries(
        nsc_language_t06_reborrow_split_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_reborrow_split_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_reborrow_split_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_reborrow_split_tests)
    add_test(NAME nsc.language.t06.reborrow-split COMMAND nsc_language_t06_reborrow_split_tests)

    add_executable(
        nsc_language_t06_lifetime_parameter_tests
        tests/unit/NativeSharpT06LifetimeParameterTests.cpp)
    target_link_libraries(
        nsc_language_t06_lifetime_parameter_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_lifetime_parameter_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_lifetime_parameter_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_lifetime_parameter_tests)
    add_test(NAME nsc.language.t06.lifetime-parameters COMMAND nsc_language_t06_lifetime_parameter_tests)

    add_executable(
        nsc_language_t06_deterministic_cleanup_tests
        tests/unit/NativeSharpT06DeterministicCleanupTests.cpp)
    target_link_libraries(
        nsc_language_t06_deterministic_cleanup_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_deterministic_cleanup_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_deterministic_cleanup_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_deterministic_cleanup_tests)
    add_test(NAME nsc.language.t06.deterministic-cleanup COMMAND nsc_language_t06_deterministic_cleanup_tests)

    add_executable(
        nsc_language_t06_pinning_tests
        tests/unit/NativeSharpT06PinningTests.cpp)
    target_link_libraries(
        nsc_language_t06_pinning_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_pinning_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_pinning_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_pinning_tests)
    add_test(NAME nsc.language.t06.pinning COMMAND nsc_language_t06_pinning_tests)

    add_executable(
        nsc_language_t06_escape_summary_tests
        tests/unit/NativeSharpT06EscapeSummaryTests.cpp)
    target_link_libraries(
        nsc_language_t06_escape_summary_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_escape_summary_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_escape_summary_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_escape_summary_tests)
    add_test(NAME nsc.language.t06.escape-summaries COMMAND nsc_language_t06_escape_summary_tests)

    add_executable(nsc_class_value_origins_tests tests/unit/ClassValueOriginsTests.cpp)
    target_link_libraries(nsc_class_value_origins_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
    target_include_directories(nsc_class_value_origins_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(nsc_class_value_origins_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_class_value_origins_tests)
    add_test(NAME nsc.class-value-origins COMMAND nsc_class_value_origins_tests)

    add_executable(nsc_view_producer_body_prototype_tests tests/unit/view_producer_body_prototype.cpp)
    target_link_libraries(nsc_view_producer_body_prototype_tests PRIVATE nsc_frontend nsc_target)
    target_include_directories(nsc_view_producer_body_prototype_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/Frontend/Bodies/Support")
    target_compile_features(nsc_view_producer_body_prototype_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_view_producer_body_prototype_tests)
    add_test(NAME nsc.view-producer-body-prototype COMMAND nsc_view_producer_body_prototype_tests)

    add_executable(nsc_view_provenance_summary_prototype_tests tests/unit/view_provenance_summary_prototype.cpp)
    target_link_libraries(nsc_view_provenance_summary_prototype_tests PRIVATE nsc_frontend nsc_target)
    target_include_directories(nsc_view_provenance_summary_prototype_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/Frontend/Bodies/Support")
    target_compile_features(nsc_view_provenance_summary_prototype_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_view_provenance_summary_prototype_tests)
    add_test(NAME nsc.view-provenance-summary-prototype COMMAND nsc_view_provenance_summary_prototype_tests)

    foreach(prototype_test IN ITEMS nsc_view_producer_body_prototype_tests nsc_view_provenance_summary_prototype_tests)
        if(MSVC)
            target_compile_options(${prototype_test} PRIVATE /UNDEBUG)
        else()
            target_compile_options(${prototype_test} PRIVATE -UNDEBUG)
        endif()
    endforeach()

    # Doc 20: array lifetime routes that carry a reference without naming its owner (borrowed alias,
    # element copy, call result), each with a valid control.
    add_executable(nsc_array_reference_alias_route_tests tests/unit/ArrayReferenceAliasRouteTests.cpp)
    target_link_libraries(nsc_array_reference_alias_route_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
    target_include_directories(nsc_array_reference_alias_route_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(nsc_array_reference_alias_route_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_array_reference_alias_route_tests)
    add_test(NAME nsc.main-fixes.array-reference-alias-routes COMMAND nsc_array_reference_alias_route_tests)

    add_executable(
        nsc_language_t06_drop_glue_tests
        tests/unit/NativeSharpT06DropGlueTests.cpp)
    target_link_libraries(
        nsc_language_t06_drop_glue_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t06_drop_glue_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t06_drop_glue_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t06_drop_glue_tests)
    add_test(NAME nsc.language.t06.drop-glue COMMAND nsc_language_t06_drop_glue_tests)

    add_executable(
        nsc_language_t07_error_tests
        tests/unit/NativeSharpT07ErrorTests.cpp)
    target_link_libraries(
        nsc_language_t07_error_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t07_error_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t07_error_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t07_error_tests nsc)
    nsc_enable_warnings(nsc_language_t07_error_tests)
    add_test(NAME nsc.language.t07.errors COMMAND nsc_language_t07_error_tests)

    add_executable(
        nsc_language_t08_callable_tests
        tests/unit/NativeSharpT08CallableTests.cpp)
    target_link_libraries(
        nsc_language_t08_callable_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t08_callable_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t08_callable_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t08_callable_tests nsc)
    nsc_enable_warnings(nsc_language_t08_callable_tests)
    add_test(NAME nsc.language.t08.callables COMMAND nsc_language_t08_callable_tests)

    add_executable(
        nsc_language_t08_generic_lambda_tests
        tests/unit/NativeSharpT08GenericLambdaTests.cpp)
    target_link_libraries(
        nsc_language_t08_generic_lambda_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t08_generic_lambda_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t08_generic_lambda_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t08_generic_lambda_tests nsc)
    nsc_enable_warnings(nsc_language_t08_generic_lambda_tests)
    add_test(NAME nsc.language.t08.generic-lambdas COMMAND nsc_language_t08_generic_lambda_tests)

    add_executable(
        nsc_language_t08_method_value_tests
        tests/unit/NativeSharpT08MethodValueTests.cpp)
    target_link_libraries(
        nsc_language_t08_method_value_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t08_method_value_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t08_method_value_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t08_method_value_tests nsc)
    nsc_enable_warnings(nsc_language_t08_method_value_tests)
    add_test(NAME nsc.language.t08.method-values COMMAND nsc_language_t08_method_value_tests)

    add_executable(
        nsc_language_t08_tail_call_tests
        tests/unit/NativeSharpT08TailCallTests.cpp)
    target_link_libraries(
        nsc_language_t08_tail_call_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t08_tail_call_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t08_tail_call_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t08_tail_call_tests nsc)
    nsc_enable_warnings(nsc_language_t08_tail_call_tests)
    add_test(NAME nsc.language.t08.tail-calls COMMAND nsc_language_t08_tail_call_tests)

    add_executable(
        nsc_language_t08_closure_capture_tests
        tests/unit/NativeSharpT08ClosureCaptureTests.cpp)
    target_link_libraries(
        nsc_language_t08_closure_capture_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t08_closure_capture_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t08_closure_capture_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t08_closure_capture_tests nsc)
    nsc_enable_warnings(nsc_language_t08_closure_capture_tests)
    add_test(NAME nsc.language.t08.explicit-captures COMMAND nsc_language_t08_closure_capture_tests)

    add_executable(
        nsc_language_t09_iteration_tests
        tests/unit/NativeSharpT09IterationTests.cpp)
    target_link_libraries(nsc_language_t09_iteration_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t09_iteration_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t09_iteration_tests)
    add_test(NAME nsc.language.t09.iteration COMMAND nsc_language_t09_iteration_tests)

    add_executable(
        nsc_language_t09_sync_generator_tests
        tests/unit/NativeSharpT09SynchronousGeneratorTests.cpp)
    target_link_libraries(nsc_language_t09_sync_generator_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t09_sync_generator_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t09_sync_generator_tests)
    add_test(NAME nsc.language.t09.sync-generators COMMAND nsc_language_t09_sync_generator_tests)

    add_executable(
        nsc_language_t09_range_evaluation_tests
        tests/unit/NativeSharpT09RangeEvaluationTests.cpp)
    target_link_libraries(nsc_language_t09_range_evaluation_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t09_range_evaluation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t09_range_evaluation_tests)
    add_test(NAME nsc.language.t09.range-evaluation COMMAND nsc_language_t09_range_evaluation_tests)

    add_executable(
        nsc_language_t09_foreach_protocol_tests
        tests/unit/NativeSharpT09ForeachProtocolTests.cpp)
    target_link_libraries(
        nsc_language_t09_foreach_protocol_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t09_foreach_protocol_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t09_foreach_protocol_tests
        PRIVATE
            NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t09_foreach_protocol_tests nsc)
    nsc_enable_warnings(nsc_language_t09_foreach_protocol_tests)
    add_test(
        NAME nsc.language.t09.foreach-protocol
        COMMAND nsc_language_t09_foreach_protocol_tests)

    add_executable(
        nsc_language_t09_lazy_range_tests
        tests/unit/NativeSharpT09LazyRangeTests.cpp)
    target_link_libraries(
        nsc_language_t09_lazy_range_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t09_lazy_range_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t09_lazy_range_tests
        PRIVATE
            NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t09_lazy_range_tests nsc)
    nsc_enable_warnings(nsc_language_t09_lazy_range_tests)
    add_test(
        NAME nsc.language.t09.lazy-ranges
        COMMAND nsc_language_t09_lazy_range_tests)

    add_executable(
        nsc_language_t09_comprehension_tests
        tests/unit/NativeSharpT09ComprehensionTests.cpp)
    target_link_libraries(
        nsc_language_t09_comprehension_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t09_comprehension_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t09_comprehension_tests
        PRIVATE
            NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t09_comprehension_tests nsc)
    nsc_enable_warnings(nsc_language_t09_comprehension_tests)
    add_test(
        NAME nsc.language.t09.comprehensions
        COMMAND nsc_language_t09_comprehension_tests)

    add_executable(
        nsc_language_t09_iteration_borrow_tests
        tests/unit/NativeSharpT09IterationBorrowTests.cpp)
    target_link_libraries(
        nsc_language_t09_iteration_borrow_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t09_iteration_borrow_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t09_iteration_borrow_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t09_iteration_borrow_tests nsc)
    nsc_enable_warnings(nsc_language_t09_iteration_borrow_tests)
    add_test(
        NAME nsc.language.t09.iteration-borrows
        COMMAND nsc_language_t09_iteration_borrow_tests)

    add_executable(
        nsc_language_t10_coroutine_tests
        tests/unit/NativeSharpT10CoroutineTests.cpp)
    target_link_libraries(nsc_language_t10_coroutine_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_coroutine_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_coroutine_tests)
    add_test(NAME nsc.language.t10.coroutines COMMAND nsc_language_t10_coroutine_tests)

    add_executable(
        nsc_language_t10_async_function_tests
        tests/unit/NativeSharpT10AsyncFunctionTests.cpp)
    target_link_libraries(nsc_language_t10_async_function_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_async_function_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_async_function_tests)
    add_test(NAME nsc.language.t10.async-functions COMMAND nsc_language_t10_async_function_tests)

    add_executable(
        nsc_language_t10_await_protocol_tests
        tests/unit/NativeSharpT10AwaitProtocolTests.cpp)
    target_link_libraries(nsc_language_t10_await_protocol_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_await_protocol_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_await_protocol_tests)
    add_test(NAME nsc.language.t10.await-protocol COMMAND nsc_language_t10_await_protocol_tests)

    add_executable(
        nsc_language_t10_cancellation_tests
        tests/unit/NativeSharpT10CancellationTests.cpp)
    target_link_libraries(nsc_language_t10_cancellation_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_cancellation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_cancellation_tests)
    add_test(NAME nsc.language.t10.cancellation COMMAND nsc_language_t10_cancellation_tests)

    add_executable(
        nsc_language_t10_async_generator_tests
        tests/unit/NativeSharpT10AsyncGeneratorTests.cpp)
    target_link_libraries(nsc_language_t10_async_generator_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_async_generator_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_async_generator_tests)
    add_test(NAME nsc.language.t10.async-generators COMMAND nsc_language_t10_async_generator_tests)

    add_executable(
        nsc_language_t10_send_sync_tests
        tests/unit/NativeSharpT10SendSyncTests.cpp)
    target_link_libraries(nsc_language_t10_send_sync_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_send_sync_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_send_sync_tests)
    add_test(NAME nsc.language.t10.send-sync COMMAND nsc_language_t10_send_sync_tests)

    add_executable(
        nsc_language_t10_task_scope_tests
        tests/unit/NativeSharpT10TaskScopeTests.cpp)
    target_link_libraries(nsc_language_t10_task_scope_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t10_task_scope_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t10_task_scope_tests)
    add_test(NAME nsc.language.t10.task-scopes COMMAND nsc_language_t10_task_scope_tests)

    add_executable(
        nsc_language_t14_numeric_literal_tests
        tests/unit/NativeSharpT14NumericLiteralTests.cpp)
    target_link_libraries(nsc_language_t14_numeric_literal_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_numeric_literal_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_numeric_literal_tests)
    add_test(NAME nsc.language.t14.numeric-literals COMMAND nsc_language_t14_numeric_literal_tests)

    add_executable(
        nsc_language_t14_overflow_policy_tests
        tests/unit/NativeSharpT14OverflowPolicyTests.cpp)
    target_link_libraries(nsc_language_t14_overflow_policy_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_overflow_policy_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_overflow_policy_tests)
    add_test(NAME nsc.language.t14.overflow-policy COMMAND nsc_language_t14_overflow_policy_tests)

    add_executable(
        nsc_language_t14_numeric_conversion_tests
        tests/unit/NativeSharpT14NumericConversionTests.cpp)
    target_link_libraries(nsc_language_t14_numeric_conversion_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_numeric_conversion_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_numeric_conversion_tests)
    add_test(NAME nsc.language.t14.numeric-conversions COMMAND nsc_language_t14_numeric_conversion_tests)

    add_executable(
        nsc_language_t14_strong_numeric_tests
        tests/unit/NativeSharpT14StrongNumericTests.cpp)
    target_link_libraries(nsc_language_t14_strong_numeric_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_strong_numeric_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_strong_numeric_tests)
    add_test(NAME nsc.language.t14.strong-numeric-newtypes COMMAND nsc_language_t14_strong_numeric_tests)

    add_executable(
        nsc_language_t14_consteval_tests
        tests/unit/NativeSharpT14ConstevalTests.cpp)
    target_link_libraries(nsc_language_t14_consteval_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_consteval_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_consteval_tests)
    add_test(NAME nsc.language.t14.consteval-unification COMMAND nsc_language_t14_consteval_tests)

    add_executable(
        nsc_language_t10_memory_model_tests
        tests/unit/NativeSharpT10MemoryModelTests.cpp)
    target_link_libraries(
        nsc_language_t10_memory_model_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t10_memory_model_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t10_memory_model_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t10_memory_model_tests nsc)
    nsc_enable_warnings(nsc_language_t10_memory_model_tests)
    add_test(NAME nsc.language.t10.memory-model COMMAND nsc_language_t10_memory_model_tests)

    add_executable(
        nsc_language_t10_reference_count_tests
        tests/unit/NativeSharpT10ReferenceCountTests.cpp)
    target_link_libraries(
        nsc_language_t10_reference_count_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t10_reference_count_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t10_reference_count_tests
        PRIVATE
            NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
            NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t10_reference_count_tests nsc)
    nsc_enable_warnings(nsc_language_t10_reference_count_tests)
    add_test(NAME nsc.language.t10.reference-counts COMMAND nsc_language_t10_reference_count_tests)

    add_executable(
        nsc_language_e032_e035_capability_tests
        tests/unit/NativeSharpE032E035CapabilityTests.cpp)
    target_link_libraries(nsc_language_e032_e035_capability_tests PRIVATE nsc_runtime)
    target_compile_features(nsc_language_e032_e035_capability_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_e032_e035_capability_tests)
    add_test(NAME nsc.language.e032-e035.runtime-capabilities COMMAND nsc_language_e032_e035_capability_tests)

    add_executable(
        nsc_language_t11_metaprogramming_tests
        tests/unit/NativeSharpT11MetaprogrammingTests.cpp)
    target_link_libraries(nsc_language_t11_metaprogramming_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t11_metaprogramming_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t11_metaprogramming_tests)
    add_test(NAME nsc.language.t11.metaprogramming COMMAND nsc_language_t11_metaprogramming_tests)

    add_executable(
        nsc_language_t11_f01_typed_introspection_tests
        tests/unit/NativeSharpT11TypedIntrospectionTests.cpp)
    target_link_libraries(nsc_language_t11_f01_typed_introspection_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f01_typed_introspection_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f01_typed_introspection_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f01_typed_introspection_tests)
    add_test(NAME nsc.language.t11.f01.typed-introspection
        COMMAND nsc_language_t11_f01_typed_introspection_tests)

    add_executable(
        nsc_language_t11_f02_user_attributes_tests
        tests/unit/NativeSharpT11UserAttributesTests.cpp)
    target_link_libraries(nsc_language_t11_f02_user_attributes_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f02_user_attributes_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f02_user_attributes_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f02_user_attributes_tests)
    add_test(NAME nsc.language.t11.f02.user-attributes
        COMMAND nsc_language_t11_f02_user_attributes_tests)

    add_executable(
        nsc_language_t11_f04_hygienic_macros_tests
        tests/unit/NativeSharpT11HygienicMacrosTests.cpp)
    target_link_libraries(nsc_language_t11_f04_hygienic_macros_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f04_hygienic_macros_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f04_hygienic_macros_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f04_hygienic_macros_tests)
    add_test(NAME nsc.language.t11.f04.hygienic-macros
        COMMAND nsc_language_t11_f04_hygienic_macros_tests)

    add_executable(
        nsc_language_t11_f03_derive_tests
        tests/unit/NativeSharpT11DeriveTests.cpp)
    target_link_libraries(nsc_language_t11_f03_derive_tests PRIVATE nsc_frontend nsc_precompiled)
    target_compile_features(nsc_language_t11_f03_derive_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f03_derive_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f03_derive_tests)
    add_test(NAME nsc.language.t11.f03.derive COMMAND nsc_language_t11_f03_derive_tests)

    add_executable(
        nsc_language_t11_f06_comptime_diagnostics_tests
        tests/unit/NativeSharpT11ComptimeDiagnosticsTests.cpp)
    target_link_libraries(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f06_comptime_diagnostics_tests)
    add_test(NAME nsc.language.t11.f06.comptime-diagnostics
        COMMAND nsc_language_t11_f06_comptime_diagnostics_tests)

    add_executable(
        nsc_language_t11_f05_comptime_capabilities_tests
        tests/unit/NativeSharpT11ComptimeCapabilitiesTests.cpp)
    target_link_libraries(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_f05_comptime_capabilities_tests)
    add_test(NAME nsc.language.t11.f05.comptime-capabilities
        COMMAND nsc_language_t11_f05_comptime_capabilities_tests)

    add_executable(
        nsc_language_t11_f07_comptime_budget_tests
        tests/unit/NativeSharpT11ComptimeBudgetTests.cpp)
    target_link_libraries(nsc_language_t11_f07_comptime_budget_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_f07_comptime_budget_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t11_f07_comptime_budget_tests)
    add_test(NAME nsc.language.t11.f07.comptime-budget
        COMMAND nsc_language_t11_f07_comptime_budget_tests)

    add_executable(
        nsc_language_t11_comptime_integration_tests
        tests/unit/NativeSharpT11ComptimeIntegrationTests.cpp)
    target_link_libraries(nsc_language_t11_comptime_integration_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_language_t11_comptime_integration_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t11_comptime_integration_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t11_comptime_integration_tests)
    add_test(NAME nsc.language.t11.comptime-integration COMMAND nsc_language_t11_comptime_integration_tests)

    add_executable(
        nsc_language_t12_module_tests
        tests/unit/NativeSharpT12ModuleTests.cpp)
    target_link_libraries(nsc_language_t12_module_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t12_module_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t12_module_tests)
    add_test(NAME nsc.language.t12.modules COMMAND nsc_language_t12_module_tests)

    add_executable(
        nsc_language_t12_semantic_module_tests
        tests/unit/NativeSharpT12SemanticModuleTests.cpp)
    target_link_libraries(
        nsc_language_t12_semantic_module_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_semantic_module_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_semantic_module_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_semantic_module_tests nsc)
    nsc_enable_warnings(nsc_language_t12_semantic_module_tests)
    add_test(NAME nsc.language.t12.semantic-modules COMMAND nsc_language_t12_semantic_module_tests)

    add_executable(
        nsc_language_t12_import_tests
        tests/unit/NativeSharpT12ImportTests.cpp)
    target_link_libraries(
        nsc_language_t12_import_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_import_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_import_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_import_tests nsc)
    nsc_enable_warnings(nsc_language_t12_import_tests)
    add_test(NAME nsc.language.t12.imports COMMAND nsc_language_t12_import_tests)

    add_executable(
        nsc_language_t12_visibility_tests
        tests/unit/NativeSharpT12VisibilityTests.cpp)
    target_link_libraries(
        nsc_language_t12_visibility_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_visibility_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_visibility_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_visibility_tests nsc)
    nsc_enable_warnings(nsc_language_t12_visibility_tests)
    add_test(NAME nsc.language.t12.visibility COMMAND nsc_language_t12_visibility_tests)

    add_executable(
        nsc_language_t12_reexport_tests
        tests/unit/NativeSharpT12ReexportTests.cpp)
    target_link_libraries(
        nsc_language_t12_reexport_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_reexport_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_reexport_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_reexport_tests nsc)
    nsc_enable_warnings(nsc_language_t12_reexport_tests)
    add_test(NAME nsc.language.t12.reexports COMMAND nsc_language_t12_reexport_tests)

    add_executable(
        nsc_language_t12_availability_tests
        tests/unit/NativeSharpT12AvailabilityTests.cpp)
    target_link_libraries(
        nsc_language_t12_availability_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_availability_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_availability_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_availability_tests nsc)
    nsc_enable_warnings(nsc_language_t12_availability_tests)
    add_test(NAME nsc.language.t12.availability COMMAND nsc_language_t12_availability_tests)

    add_executable(
        nsc_genei_foundation_tests
        tests/unit/NativeSharpGeneiFoundationTests.cpp)
    target_link_libraries(
        nsc_genei_foundation_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_genei_foundation_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_genei_foundation_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_genei_foundation_tests nsc)
    nsc_enable_warnings(nsc_genei_foundation_tests)
    add_test(NAME nsc.genei.foundation COMMAND nsc_genei_foundation_tests)

    add_executable(
        nsc_language_t12_api_fingerprint_tests
        tests/unit/NativeSharpT12ApiFingerprintTests.cpp)
    target_link_libraries(nsc_language_t12_api_fingerprint_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t12_api_fingerprint_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t12_api_fingerprint_tests)
    add_test(NAME nsc.language.t12.api-fingerprint COMMAND nsc_language_t12_api_fingerprint_tests)

    add_executable(
        nsc_language_t12_exported_generic_ownership_tests
        tests/unit/NativeSharpT12ExportedGenericOwnershipTests.cpp)
    target_link_libraries(
        nsc_language_t12_exported_generic_ownership_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_language_t12_exported_generic_ownership_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_language_t12_exported_generic_ownership_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_language_t12_exported_generic_ownership_tests nsc)
    nsc_enable_warnings(nsc_language_t12_exported_generic_ownership_tests)
    add_test(
        NAME nsc.language.t12.exported-generic-ownership
        COMMAND nsc_language_t12_exported_generic_ownership_tests)

    add_executable(
        nsc_language_t13_abi_tests
        tests/unit/NativeSharpT13AbiTests.cpp)
    target_link_libraries(nsc_language_t13_abi_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_abi_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t13_abi_tests)
    add_test(NAME nsc.language.t13.abi COMMAND nsc_language_t13_abi_tests)

    add_executable(
        nsc_language_t13_representation_tests
        tests/unit/NativeSharpT13RepresentationTests.cpp)
    target_link_libraries(nsc_language_t13_representation_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_representation_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_representation_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_representation_tests)
    add_test(NAME nsc.language.t13.representation COMMAND nsc_language_t13_representation_tests)

    add_executable(
        nsc_language_t13_bitfield_integer_tests
        tests/unit/NativeSharpT13BitFieldIntegerTests.cpp)
    target_link_libraries(nsc_language_t13_bitfield_integer_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_bitfield_integer_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_bitfield_integer_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_bitfield_integer_tests)
    add_test(NAME nsc.language.t13.bitfields-integers COMMAND nsc_language_t13_bitfield_integer_tests)

    add_executable(
        nsc_language_t13_calling_convention_tests
        tests/unit/NativeSharpT13CallingConventionTests.cpp)
    target_link_libraries(nsc_language_t13_calling_convention_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_calling_convention_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_calling_convention_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_calling_convention_tests)
    add_test(NAME nsc.language.t13.calling-conventions COMMAND nsc_language_t13_calling_convention_tests)

    add_executable(
        nsc_language_t13_unsafe_auditing_tests
        tests/unit/NativeSharpT13UnsafeAuditingTests.cpp)
    target_link_libraries(nsc_language_t13_unsafe_auditing_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_unsafe_auditing_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_unsafe_auditing_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_unsafe_auditing_tests)
    add_test(NAME nsc.language.t13.unsafe-auditing COMMAND nsc_language_t13_unsafe_auditing_tests)

    add_executable(
        nsc_language_t13_ffi_contract_tests
        tests/unit/NativeSharpT13FfiContractTests.cpp)
    target_link_libraries(nsc_language_t13_ffi_contract_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_ffi_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_ffi_contract_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_ffi_contract_tests)
    add_test(NAME nsc.language.t13.ffi-contracts COMMAND nsc_language_t13_ffi_contract_tests)

    add_executable(
        nsc_language_t13_portable_simd_tests
        tests/unit/NativeSharpT13PortableSimdTests.cpp)
    target_link_libraries(nsc_language_t13_portable_simd_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_portable_simd_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_portable_simd_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_portable_simd_tests)
    add_test(NAME nsc.language.t13.portable-simd COMMAND nsc_language_t13_portable_simd_tests)

    add_executable(
        nsc_language_t13_cross_module_lifetime_tests
        tests/unit/NativeSharpT13CrossModuleLifetimeTests.cpp)
    target_link_libraries(nsc_language_t13_cross_module_lifetime_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_cross_module_lifetime_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_cross_module_lifetime_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_cross_module_lifetime_tests)
    add_test(NAME nsc.language.t13.cross-module-lifetime COMMAND nsc_language_t13_cross_module_lifetime_tests)

    add_executable(
        nsc_language_t13_pointer_qualifier_tests
        tests/unit/NativeSharpT13PointerQualifierTests.cpp)
    target_link_libraries(nsc_language_t13_pointer_qualifier_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t13_pointer_qualifier_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t13_pointer_qualifier_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t13_pointer_qualifier_tests)
    add_test(NAME nsc.language.t13.pointer-qualifiers COMMAND nsc_language_t13_pointer_qualifier_tests)

    add_executable(
        nsc_language_e046_smart_pointer_tests
        tests/unit/NativeSharpE046SmartPointerTests.cpp)
    target_link_libraries(nsc_language_e046_smart_pointer_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_e046_smart_pointer_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_e046_smart_pointer_tests)
    add_test(NAME nsc.language.e046.smart-pointer-contract COMMAND nsc_language_e046_smart_pointer_tests)

    add_executable(nsc_json_number_parser_tests
        tests/unit/JsonNumberParserTests.cpp
        src/Driver/Internal/JsonParser.cpp)
    target_compile_features(nsc_json_number_parser_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_json_number_parser_tests)
    add_test(NAME nsc.driver.json-numbers COMMAND nsc_json_number_parser_tests)

    add_executable(nsc_json_unicode_parser_tests
        tests/unit/JsonUnicodeParserTests.cpp
        src/Driver/Internal/JsonParser.cpp)
    target_compile_features(nsc_json_unicode_parser_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_json_unicode_parser_tests)
    add_test(NAME nsc.driver.json-unicode COMMAND nsc_json_unicode_parser_tests)

    add_executable(nsc_telemetry_escape_tests
        tests/unit/CompilationTelemetryEscapeTests.cpp
        src/Driver/CompilationTelemetry.cpp)
    target_include_directories(nsc_telemetry_escape_tests PRIVATE include)
    target_compile_features(nsc_telemetry_escape_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_telemetry_escape_tests)
    add_test(NAME nsc.driver.telemetry-escape COMMAND nsc_telemetry_escape_tests)

    add_test(NAME nsc.driver.owned-string-parameter-delete
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/owned_string_parameter_delete.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.driver.owned-string-parameter-delete PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.stackalloc-void-pointer
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/stackalloc_void_pointer.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.stackalloc-void-pointer PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.view-readonly-members
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_readonly_members.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.view-readonly-members PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.decimal-zero-literal-scale
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_zero_literal_scale.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.decimal-zero-literal-scale PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.decimal-value-layout
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_value_layout.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.decimal-value-layout PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    # Example 39 (user ++ and --): these directed tests existed but were not registered, so the
    # battery never ran them. They take only the compiler; the *_throw* and multi-alias variants
    # also need a Core library and its metadata and stay outside this list.
    add_test(NAME nsc.compiler.operator-increment-decrement
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_decrement.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-decrement PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.operator-increment-binary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_binary.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-binary PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.operator-increment-owned
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-owned PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.operator-increment-owned-binary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_binary.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-owned-binary PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.operator-increment-owned-field
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_field.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-owned-field PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.operator-increment-owned-field-alias
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_field_alias.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.operator-increment-owned-field-alias PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    # Example 74 (static field queries): source and binary regressions, also unregistered until now.
    add_test(NAME nsc.compiler.static-field-source-fields
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_field_source_fields.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.static-field-source-fields PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.compiler.static-field-binary-fields
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_field_binary_fields.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.static-field-binary-fields PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.out-parameter-paths
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/out_parameter_paths.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.out-parameter-paths PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    set_property(TEST nsc.compiler.view-readonly-members nsc.compiler.out-parameter-paths APPEND PROPERTY ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.compiler.scope-cleanup-counters
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/scope_cleanup_counters.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.scope-cleanup-counters PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.nsmeta-magic-label
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nsmeta_magic_label.py" $<TARGET_FILE:nsc>)

    add_test(NAME nsc.compiler.missing-return-paths
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/missing_return_paths.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.missing-return-paths PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.pass-kind-overloads
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pass_kind_overloads.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.pass-kind-overloads PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.constructor-default-value-field-failure
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_default_value_field_failure.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.constructor-default-value-field-failure PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.frame-pointer-delete-delegate-rules
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/frame_pointer_delete_delegate_rules.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.frame-pointer-delete-delegate-rules PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.array-and-stack-limits
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_and_stack_limits.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.array-and-stack-limits PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.historical-language-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/historical_language_boundaries.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.historical-language-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.generic-delegate-array-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_delegate_array_boundaries.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.generic-delegate-array-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.library-antecedent-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/library_antecedent_boundaries.py" $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.library-antecedent-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.owner-reassignment-borrow-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/owner_reassignment_borrow_boundaries.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.owner-reassignment-borrow-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.construction-exception-placement-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/construction_exception_placement_boundaries.py" $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.construction-exception-placement-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.runtime.unicode-file-paths
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unicode_file_paths.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.runtime.unicode-file-paths PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.large-argument-lists
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/large_argument_lists.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.large-argument-lists PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.checked-integer-overflow
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_integer_overflow.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.checked-integer-overflow PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.declaration-surface-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/declaration_surface_boundaries.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.declaration-surface-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.assignment-and-call-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_and_call_boundaries.py" $<TARGET_FILE:nsc>
                "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.assignment-and-call-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.callable-iteration-and-place-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/callable_iteration_and_place_boundaries.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.callable-iteration-and-place-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.generic-member-and-macro-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_member_and_macro_boundaries.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.generic-member-and-macro-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.lowering-and-dispatch-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lowering_and_dispatch_boundaries.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.lowering-and-dispatch-boundaries PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.llvm-lowering-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/llvm_lowering_boundaries.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.llvm-lowering-boundaries PROPERTIES TIMEOUT 1800 ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.frontend-restrictions-boundaries
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/frontend_restrictions_boundaries.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.frontend-restrictions-boundaries PROPERTIES TIMEOUT 1800 ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.ownership-control-contracts
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ownership_control_contracts.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.ownership-control-contracts PROPERTIES TIMEOUT 1800 ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.generic-clone-and-asm-contracts
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_clone_and_asm_contracts.py"
                $<TARGET_FILE:nsc> "${NSC_LIBRARIES_SOURCE_ROOT}")
    set_tests_properties(nsc.compiler.generic-clone-and-asm-contracts PROPERTIES TIMEOUT 1800 ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.compiler.sizeof-closed-generic
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sizeof_closed_generic.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.compiler.sizeof-closed-generic PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.driver.floating-to-integer-range
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/floating_to_integer_range.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.driver.floating-to-integer-range PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(NAME nsc.driver.metadata-description
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/metadata_description.py" $<TARGET_FILE:nsc>)
    add_test(NAME nsc.driver.metadata-abi-roundtrip
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/metadata_abi_roundtrip.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.driver.metadata-abi-roundtrip PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.driver.main-arguments
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/main_arguments.py" $<TARGET_FILE:nsc>)
    set_tests_properties(nsc.driver.main-arguments PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_executable(
        nsc_language_t14_numeric_tests
        tests/unit/NativeSharpT14NumericTests.cpp)
    target_link_libraries(nsc_language_t14_numeric_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t14_numeric_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t14_numeric_tests)
    add_test(NAME nsc.language.t14.numeric COMMAND nsc_language_t14_numeric_tests)

    add_executable(
        nsc_language_t14_floating_point_semantics_tests
        tests/unit/NativeSharpT14FloatingPointSemanticsTests.cpp)
    target_link_libraries(nsc_language_t14_floating_point_semantics_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t14_floating_point_semantics_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t14_floating_point_semantics_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t14_floating_point_semantics_tests)
    add_test(NAME nsc.language.t14.floating-point-semantics
        COMMAND nsc_language_t14_floating_point_semantics_tests)

    add_executable(
        nsc_language_t14_numeric_contract_tests
        tests/unit/NativeSharpT14NumericContractTests.cpp)
    target_link_libraries(nsc_language_t14_numeric_contract_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t14_numeric_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_t14_numeric_contract_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_t14_numeric_contract_tests)
    add_test(NAME nsc.language.t14.numeric-contract COMMAND nsc_language_t14_numeric_contract_tests)

    add_executable(
        nsc_language_e012_e031_library_surface_tests
        tests/unit/NativeSharpE012E031LibrarySurfaceTests.cpp)
    target_link_libraries(nsc_language_e012_e031_library_surface_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_e012_e031_library_surface_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_e012_e031_library_surface_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_language_e012_e031_library_surface_tests)
    add_test(NAME nsc.language.e012-e031.library-surface COMMAND nsc_language_e012_e031_library_surface_tests)

    add_executable(
        nsc_language_e036_e044_scientific_surface_tests
        tests/unit/NativeSharpE036E044ScientificSurfaceTests.cpp)
    target_link_libraries(nsc_language_e036_e044_scientific_surface_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_e036_e044_scientific_surface_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_e036_e044_scientific_surface_tests)
    add_test(NAME nsc.language.e036-e044.scientific-surface
        COMMAND nsc_language_e036_e044_scientific_surface_tests)

    add_executable(
        nsc_language_p08_p10_explain_tests
        tests/unit/NativeSharpP08P10ExplainTests.cpp)
    target_link_libraries(nsc_language_p08_p10_explain_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_p08_p10_explain_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_p08_p10_explain_tests)
    add_test(NAME nsc.language.p08-p10.explain COMMAND nsc_language_p08_p10_explain_tests)

    add_executable(
        nsc_language_t15_integration_tests
        tests/unit/NativeSharpT15IntegrationTests.cpp)
    target_link_libraries(nsc_language_t15_integration_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_integration_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_integration_tests)
    add_test(NAME nsc.language.t15.integration COMMAND nsc_language_t15_integration_tests)

    add_executable(
        nsc_language_t15_interaction_matrix_tests
        tests/unit/NativeSharpT15InteractionMatrixTests.cpp)
    target_link_libraries(nsc_language_t15_interaction_matrix_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_interaction_matrix_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_interaction_matrix_tests)
    add_test(NAME nsc.language.t15.interaction-matrix COMMAND nsc_language_t15_interaction_matrix_tests)

    add_executable(
        nsc_language_t15_whole_program_corpus_tests
        tests/unit/NativeSharpT15WholeProgramCorpusTests.cpp)
    target_link_libraries(nsc_language_t15_whole_program_corpus_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_whole_program_corpus_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_whole_program_corpus_tests)
    add_test(NAME nsc.language.t15.whole-program-corpus COMMAND nsc_language_t15_whole_program_corpus_tests)

    add_executable(
        nsc_language_t15_performance_budget_tests
        tests/unit/NativeSharpT15PerformanceBudgetTests.cpp)
    target_link_libraries(nsc_language_t15_performance_budget_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_performance_budget_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_performance_budget_tests)
    add_test(NAME nsc.language.t15.performance-budgets COMMAND nsc_language_t15_performance_budget_tests)

    add_executable(
        nsc_language_t15_diagnostic_quality_tests
        tests/unit/NativeSharpT15DiagnosticQualityTests.cpp)
    target_link_libraries(nsc_language_t15_diagnostic_quality_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_diagnostic_quality_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_diagnostic_quality_tests)
    add_test(NAME nsc.language.t15.diagnostic-quality COMMAND nsc_language_t15_diagnostic_quality_tests)

    add_executable(
        nsc_language_t15_debug_semantics_tests
        tests/unit/NativeSharpT15DebugSemanticsTests.cpp)
    target_link_libraries(nsc_language_t15_debug_semantics_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_debug_semantics_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_debug_semantics_tests)
    add_test(NAME nsc.language.t15.debug-semantics COMMAND nsc_language_t15_debug_semantics_tests)

    add_executable(
        nsc_language_t15_zero_cost_audit_tests
        tests/unit/NativeSharpT15ZeroCostAuditTests.cpp)
    target_link_libraries(nsc_language_t15_zero_cost_audit_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t15_zero_cost_audit_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t15_zero_cost_audit_tests)
    add_test(NAME nsc.language.t15.zero-cost-audit COMMAND nsc_language_t15_zero_cost_audit_tests)

    add_executable(
        nsc_language_t16_compatibility_tests
        tests/unit/NativeSharpT16CompatibilityTests.cpp)
    target_link_libraries(nsc_language_t16_compatibility_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t16_compatibility_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t16_compatibility_tests)
    add_test(NAME nsc.language.t16.compatibility COMMAND nsc_language_t16_compatibility_tests)

    add_executable(
        nsc_language_t16_legacy_compat_tests
        tests/unit/NativeSharpT16LegacyCompatTests.cpp)
    target_link_libraries(nsc_language_t16_legacy_compat_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t16_legacy_compat_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t16_legacy_compat_tests)
    add_test(NAME nsc.language.t16.legacy-compat COMMAND nsc_language_t16_legacy_compat_tests)

    add_executable(
        nsc_language_t16_migration_tests
        tests/unit/NativeSharpT16MigrationTests.cpp)
    target_link_libraries(nsc_language_t16_migration_tests PRIVATE nsc_driver)
    target_compile_features(nsc_language_t16_migration_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t16_migration_tests)
    add_test(NAME nsc.language.t16.migration COMMAND nsc_language_t16_migration_tests)

    add_executable(
        nsc_language_t17_release_tests
        tests/unit/NativeSharpT17ReleaseTests.cpp)
    target_link_libraries(nsc_language_t17_release_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_release_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_release_tests)
    add_test(NAME nsc.language.t17.release-contract COMMAND nsc_language_t17_release_tests)

    add_executable(
        nsc_language_t17_syntax_freeze_tests
        tests/unit/NativeSharpT17SyntaxFreezeTests.cpp)
    target_link_libraries(nsc_language_t17_syntax_freeze_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_syntax_freeze_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_syntax_freeze_tests)
    add_test(NAME nsc.language.t17.syntax-freeze COMMAND nsc_language_t17_syntax_freeze_tests)

    add_executable(
        nsc_language_t17_semantic_freeze_tests
        tests/unit/NativeSharpT17SemanticFreezeTests.cpp)
    target_link_libraries(nsc_language_t17_semantic_freeze_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_semantic_freeze_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_semantic_freeze_tests)
    add_test(NAME nsc.language.t17.semantic-freeze COMMAND nsc_language_t17_semantic_freeze_tests)

    add_executable(
        nsc_language_t17_win64_abi_freeze_tests
        tests/unit/NativeSharpT17Win64AbiFreezeTests.cpp)
    target_link_libraries(nsc_language_t17_win64_abi_freeze_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_win64_abi_freeze_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_win64_abi_freeze_tests)
    add_test(NAME nsc.language.t17.win64-abi-freeze COMMAND nsc_language_t17_win64_abi_freeze_tests)

    add_executable(
        nsc_language_t17_conformance_rc_tests
        tests/unit/NativeSharpT17ConformanceRcTests.cpp)
    target_link_libraries(nsc_language_t17_conformance_rc_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_conformance_rc_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_conformance_rc_tests)
    add_test(NAME nsc.language.t17.conformance-rc COMMAND nsc_language_t17_conformance_rc_tests)

    add_executable(
        nsc_language_t17_bilingual_spec_audit_tests
        tests/unit/NativeSharpT17BilingualSpecAuditTests.cpp)
    target_link_libraries(nsc_language_t17_bilingual_spec_audit_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_bilingual_spec_audit_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_bilingual_spec_audit_tests)
    add_test(NAME nsc.language.t17.bilingual-spec-audit COMMAND nsc_language_t17_bilingual_spec_audit_tests)

    add_executable(
        nsc_language_t17_release_candidates_tests
        tests/unit/NativeSharpT17ReleaseCandidatesTests.cpp)
    target_link_libraries(nsc_language_t17_release_candidates_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_release_candidates_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_release_candidates_tests)
    add_test(NAME nsc.language.t17.release-candidates COMMAND nsc_language_t17_release_candidates_tests)

    add_executable(
        nsc_language_t17_official_promotion_tests
        tests/unit/NativeSharpT17OfficialPromotionTests.cpp)
    target_link_libraries(nsc_language_t17_official_promotion_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_language_t17_official_promotion_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_t17_official_promotion_tests)
    add_test(NAME nsc.language.t17.official-promotion COMMAND nsc_language_t17_official_promotion_tests)

    add_test(
        NAME nsc.language.t00.conformance-harness
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/ns_conformance.py" --self-test)

    add_test(
        NAME nsc.language.t00.conformance-compiler
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/ns_conformance.py"
            --compiler "${NSC_TEST_COMPILER}"
            --work-root "${CMAKE_CURRENT_BINARY_DIR}/ns3-conformance-t00"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance/t00/language-project.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance/t00/language-mir.json")

    add_test(
        NAME nsc.selfhost.bootstrap-profile-contract
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/selfhost/test_bootstrap_profile.py")
    set_tests_properties(
        nsc.selfhost.bootstrap-profile-contract
        PROPERTIES ENVIRONMENT
            "PYTHONDONTWRITEBYTECODE=1;PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.selfhost.bootstrap-profile-positive
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-profile"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapProfile.cmake")
    set_tests_properties(nsc.selfhost.bootstrap-profile-positive PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.compiler-host-workload
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-host-workload"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCompilerHostWorkload.cmake")
    set_tests_properties(nsc.selfhost.compiler-host-workload PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.llvm-c-bridge
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-llvm-c-bridge"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLlvmCBridge.cmake")
    set_tests_properties(nsc.selfhost.llvm-c-bridge PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.llvm-backend
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-llvm-backend"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLlvmBackend.cmake")
    set_tests_properties(nsc.selfhost.llvm-backend PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.project-driver
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-project-driver"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpProjectDriver.cmake")
    set_tests_properties(nsc.selfhost.project-driver PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.first-generation
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-first-generation"
            "-DLIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFirstGeneration.cmake")
    set_tests_properties(nsc.selfhost.first-generation PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.image-replay-retired
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-image-replay-retired"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpImageReplayRetired.cmake")
    set_tests_properties(nsc.selfhost.image-replay-retired PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-derived-backend
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-derived-backend"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceDerivedBackend.cmake")
    set_tests_properties(nsc.selfhost.source-derived-backend PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-functions
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-functions"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceFunctions.cmake")
    set_tests_properties(nsc.selfhost.source-functions PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-control-flow
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-control-flow"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceControlFlow.cmake")
    set_tests_properties(nsc.selfhost.source-control-flow PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-loop-control
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-loop-control"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceLoopControl.cmake")
    set_tests_properties(nsc.selfhost.source-loop-control PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-bool-void
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-bool-void"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceBoolVoid.cmake")
    set_tests_properties(nsc.selfhost.source-bool-void PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-expressions
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-expressions"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceExpressions.cmake")
    set_tests_properties(nsc.selfhost.source-expressions PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-integer-widths
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-integer-widths"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceIntegerWidths.cmake")
    set_tests_properties(nsc.selfhost.source-integer-widths PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-pointers
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-pointers"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourcePointers.cmake")
    set_tests_properties(nsc.selfhost.source-pointers PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-floating-scalars
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-floating-scalars"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceFloatingScalars.cmake")
    set_tests_properties(nsc.selfhost.source-floating-scalars PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.source-graph
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-graph"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceGraph.cmake")
    set_tests_properties(nsc.selfhost.source-graph PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.module-set
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-module-set"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpModuleSet.cmake")
    set_tests_properties(nsc.selfhost.module-set PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.backend-general
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-backend-general"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBackendGeneral.cmake")
    set_tests_properties(nsc.selfhost.backend-general PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.program-ir
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-program-ir"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpProgramIr.cmake")
    set_tests_properties(nsc.selfhost.program-ir PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.backend-general)

    add_test(
        NAME nsc.selfhost.data-layout
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-data-layout"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDataLayout.cmake")
    set_tests_properties(nsc.selfhost.data-layout PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.program-ir)

    add_test(
        NAME nsc.selfhost.object-model
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-object-model"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpObjectModel.cmake")
    set_tests_properties(nsc.selfhost.object-model PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.data-layout)

    add_test(
        NAME nsc.selfhost.native-text
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-native-text"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpNativeText.cmake")
    set_tests_properties(nsc.selfhost.native-text PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.object-model)

    add_test(
        NAME nsc.selfhost.arrays-memory
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-arrays-memory"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpArraysMemory.cmake")
    set_tests_properties(nsc.selfhost.arrays-memory PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.native-text)

    add_test(
        NAME nsc.selfhost.interop-base
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-interop-base"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInteropBase.cmake")
    set_tests_properties(nsc.selfhost.interop-base PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.arrays-memory)

    add_test(
        NAME nsc.selfhost.generics-aot
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-generics-aot"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpGenericsAot.cmake")
    set_tests_properties(nsc.selfhost.generics-aot PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.interop-base)

    add_test(NAME nsc.selfhost.ownership-cleanup COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-ownership-cleanup"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpOwnershipCleanup.cmake")
    set_tests_properties(nsc.selfhost.ownership-cleanup PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.generics-aot)

    add_test(NAME nsc.selfhost.callable-graph COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-callable-graph"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCallableGraph.cmake")
    set_tests_properties(nsc.selfhost.callable-graph PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.ownership-cleanup)

    add_test(NAME nsc.selfhost.bootstrap-surface COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-bootstrap-surface"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapSurface.cmake")
    set_tests_properties(nsc.selfhost.bootstrap-surface PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.callable-graph)

    add_test(NAME nsc.selfhost.eh-regions COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-eh-regions"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpEhRegions.cmake")
    set_tests_properties(nsc.selfhost.eh-regions PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.bootstrap-surface)

    add_test(NAME nsc.selfhost.driver-products COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-driver-products"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDriverProducts.cmake")
    set_tests_properties(nsc.selfhost.driver-products PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.eh-regions)

    add_test(NAME nsc.selfhost.bootstrap-dependencies COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-bootstrap-dependencies"
        "-DLIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapDependencies.cmake")
    set_tests_properties(nsc.selfhost.bootstrap-dependencies PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.driver-products)

    add_test(NAME nsc.selfhost.self-hosted-generation COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSelfHostedGeneration.cmake")
    set_tests_properties(nsc.selfhost.self-hosted-generation PROPERTIES
        RUN_SERIAL FALSE PROCESSORS 4 COST 1035
        DEPENDS nsc.selfhost.bootstrap-dependencies)

    add_test(NAME nsc.selfhost.functional-equivalence COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh42"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFunctionalEquivalence.cmake")
    set_tests_properties(nsc.selfhost.functional-equivalence PROPERTIES
        RUN_SERIAL FALSE PROCESSORS 4 COST 273
        DEPENDS nsc.selfhost.self-hosted-generation)

    add_test(NAME nsc.selfhost.repeated-fixed-point COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh43"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRepeatedFixedPoint.cmake")
    set_tests_properties(nsc.selfhost.repeated-fixed-point PROPERTIES
        RUN_SERIAL FALSE PROCESSORS 4 COST 849
        DEPENDS nsc.selfhost.self-hosted-generation)

    add_test(NAME nsc.selfhost.cross-machine-determinism COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh44"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCrossMachineDeterminism.cmake")
    set_tests_properties(nsc.selfhost.cross-machine-determinism PROPERTIES
        RUN_SERIAL FALSE PROCESSORS 4 COST 1010
        DEPENDS nsc.selfhost.self-hosted-generation)

    add_test(NAME nsc.selfhost.low-level-parity COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh45"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLowLevelParity.cmake")
    set_tests_properties(nsc.selfhost.low-level-parity PROPERTIES RUN_SERIAL TRUE
        DEPENDS "nsc.selfhost.functional-equivalence;nsc.selfhost.repeated-fixed-point;nsc.selfhost.cross-machine-determinism")

    add_test(NAME nsc.selfhost.interop-parity COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh46"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInteropParity.cmake")
    set_tests_properties(nsc.selfhost.interop-parity PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.low-level-parity)

    set(_nsc_sh48_dependencies
        nsc.selfhost.self-hosted-generation
        nsc.selfhost.interop-parity)
    if(NSC_TEST_NSASM AND EXISTS "${NSC_TEST_NSASM}")
        add_test(NAME nsc.selfhost.specialized-code COMMAND "${CMAKE_COMMAND}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh47"
            "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
            "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            "-DNSASM_EXECUTABLE=${NSC_TEST_NSASM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSpecializedCode.cmake")
        set_tests_properties(nsc.selfhost.specialized-code PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.interop-parity)
        list(APPEND _nsc_sh48_dependencies nsc.selfhost.specialized-code)
    else()
        message(STATUS "NSAsm integration gate SH47 is disabled; set NSC_TEST_NSASM to test the external assembler")
    endif()

    add_test(NAME nsc.selfhost.runtime-library COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh48"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DRUNTIME_ABI=${NSC_RUNTIME_ABI_CONTRACT}"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRuntimeLibrary.cmake")
    set_tests_properties(nsc.selfhost.runtime-library PROPERTIES
        RUN_SERIAL TRUE DEPENDS "${_nsc_sh48_dependencies}")

    add_test(NAME nsc.selfhost.advanced-toolchain COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh49"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAdvancedToolchain.cmake")
    set_tests_properties(nsc.selfhost.advanced-toolchain PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.runtime-library)

    add_test(NAME nsc.selfhost.performance COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh50"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpPerformance.cmake")
    set_tests_properties(nsc.selfhost.performance PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.advanced-toolchain)

    add_test(NAME nsc.selfhost.developer-experience COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh51"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDeveloperExperience.cmake")
    set_tests_properties(nsc.selfhost.developer-experience PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.performance)

    add_test(NAME nsc.selfhost.robustness-final COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh52"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRobustnessFinal.cmake")
    set_tests_properties(nsc.selfhost.robustness-final PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.developer-experience)

    add_test(NAME nsc.selfhost.distribution-final COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DBOOTSTRAP_COMPILER=${NSC_TEST_COMPILER}"
        "-DCMAKE_EXECUTABLE=${CMAKE_COMMAND}"
        "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh53"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDistributionFinal.cmake")
    set_tests_properties(nsc.selfhost.distribution-final PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.robustness-final)

    add_test(NAME nsc.selfhost.final-certification COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh54"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFinalCertification.cmake")
    set_tests_properties(nsc.selfhost.final-certification PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.distribution-final)

    add_test(
        NAME nsc.selfhost.promotion-readiness
        COMMAND "${CMAKE_COMMAND}" "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-promotion-readiness"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpPromotionReadiness.cmake")
    set_tests_properties(nsc.selfhost.promotion-readiness PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.low-level-parity)

    add_test(
        NAME nsc.selfhost.tanda16-closure
        COMMAND "${CMAKE_COMMAND}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-tanda16-closure"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSelfHostClosure.cmake")
    set_tests_properties(nsc.selfhost.tanda16-closure PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.nsc-next-skeleton
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-nsc-next-skeleton"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpNextSkeleton.cmake")
    set_tests_properties(nsc.selfhost.nsc-next-skeleton PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.frontend
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-frontend"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFrontend.cmake")
    set_tests_properties(nsc.selfhost.frontend PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.selfhost.semantics
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-semantics"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSemantics.cmake")
    set_tests_properties(nsc.selfhost.semantics PROPERTIES RUN_SERIAL TRUE)

    add_test(NAME nsc.selfhost.sbyte-type COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sbyte-type"
        "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=nslink.exe"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySelfhostSByteType.cmake")

    add_test(
        NAME nsc.selfhost.ir
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-ir"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpIr.cmake")
    set_tests_properties(nsc.selfhost.ir PROPERTIES RUN_SERIAL TRUE)

    # A partir de aqui, todo add_executable() (via la funcion nsc_add_unit_test o directo) cae
    # en build/tests/ en vez de build/bin/ -- ver comentario arriba.
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)

    function(nsc_add_unit_test target_name source_file test_name)
        add_executable(${target_name} ${source_file})
        target_link_libraries(${target_name} PRIVATE nsc_frontend nsc_target)
        target_compile_features(${target_name} PRIVATE cxx_std_20)
        nsc_enable_warnings(${target_name})
        add_test(NAME ${test_name} COMMAND ${target_name})
    endfunction()

    if(NSC_ENABLE_CONSOLIDATED_TESTS)
        add_subdirectory(tests/unit)
    endif()

    add_executable(
        nsc_language_service_identity_tests
        tests/unit/LanguageServiceIdentityTests.cpp)
    target_link_libraries(nsc_language_service_identity_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_identity_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_service_identity_tests)
    add_test(NAME nsc.language-service.identity COMMAND nsc_language_service_identity_tests)

    add_executable(
        nsc_language_service_document_tests
        tests/unit/LanguageServiceDocumentTests.cpp)
    target_link_libraries(nsc_language_service_document_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_document_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_service_document_tests PRIVATE
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_service_document_tests)
    add_test(NAME nsc.language-service.documents COMMAND nsc_language_service_document_tests)

    add_executable(
        nsc_language_service_protocol_types_tests
        tests/unit/LanguageServiceProtocolTypesTests.cpp)
    target_link_libraries(nsc_language_service_protocol_types_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_protocol_types_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_service_protocol_types_tests)
    add_test(NAME nsc.language-service.protocol-types COMMAND nsc_language_service_protocol_types_tests)

    add_executable(
        nsc_language_service_snapshot_tests
        tests/unit/LanguageServiceSnapshotTests.cpp)
    target_link_libraries(nsc_language_service_snapshot_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_snapshot_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_service_snapshot_tests PRIVATE
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_service_snapshot_tests)
    add_test(NAME nsc.language-service.snapshots COMMAND nsc_language_service_snapshot_tests)

    add_executable(
        nsc_language_service_symbol_tests
        tests/unit/LanguageServiceSymbolTests.cpp)
    target_link_libraries(nsc_language_service_symbol_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_symbol_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_service_symbol_tests PRIVATE
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_service_symbol_tests)
    add_test(NAME nsc.language-service.symbols COMMAND nsc_language_service_symbol_tests)

    add_executable(
        nsc_language_service_advanced_query_tests
        tests/unit/LanguageServiceAdvancedQueryTests.cpp)
    target_link_libraries(nsc_language_service_advanced_query_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_advanced_query_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_language_service_advanced_query_tests PRIVATE
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_language_service_advanced_query_tests)
    add_test(NAME nsc.language-service.advanced-queries COMMAND nsc_language_service_advanced_query_tests)

    add_executable(
        nsc_language_service_formatting_tests
        tests/unit/LanguageServiceFormattingTests.cpp)
    target_link_libraries(nsc_language_service_formatting_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_formatting_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_service_formatting_tests)
    add_test(NAME nsc.language-service.formatting COMMAND nsc_language_service_formatting_tests)

    add_executable(
        nsc_language_service_code_action_tests
        tests/unit/LanguageServiceCodeActionTests.cpp)
    target_link_libraries(nsc_language_service_code_action_tests PRIVATE nsc_language_service)
    target_compile_features(nsc_language_service_code_action_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_language_service_code_action_tests)
    add_test(NAME nsc.language-service.code-actions COMMAND nsc_language_service_code_action_tests)

    add_executable(nsc_target_data_layout_tests tests/unit/TargetDataLayoutTests.cpp)
    target_link_libraries(nsc_target_data_layout_tests PRIVATE nsc_target)
    target_compile_features(nsc_target_data_layout_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_target_data_layout_tests)
    add_test(NAME nsc.target-data-layout COMMAND nsc_target_data_layout_tests)

    add_executable(nsc_compilation_model_tests tests/unit/CompilationModelTests.cpp)
    target_link_libraries(nsc_compilation_model_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_compilation_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compilation_model_tests)
    add_test(NAME nsc.compilation-model COMMAND nsc_compilation_model_tests)

    add_executable(nsc_project_loader_tests tests/unit/ProjectLoaderTests.cpp)
    target_link_libraries(nsc_project_loader_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_project_loader_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_loader_tests)
    add_test(NAME nsc.project-loader COMMAND nsc_project_loader_tests)

    add_executable(nsc_project_graph_tests tests/unit/ProjectGraphTests.cpp)
    target_link_libraries(nsc_project_graph_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_project_graph_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_graph_tests)
    add_test(NAME nsc.project-graph COMMAND nsc_project_graph_tests)

    add_executable(nsc_project_compilation_tests tests/unit/ProjectCompilationTests.cpp)
    target_link_libraries(nsc_project_compilation_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_compilation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_compilation_tests)
    add_test(NAME nsc.project-compilation COMMAND nsc_project_compilation_tests)

    add_executable(nsc_project_name_lookup_tests tests/unit/ProjectNameLookupTests.cpp)
    target_link_libraries(nsc_project_name_lookup_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_name_lookup_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_name_lookup_tests)
    add_test(NAME nsc.project-name-lookup COMMAND nsc_project_name_lookup_tests)

    add_executable(nsc_namespace_function_model_tests tests/unit/NamespaceFunctionModelTests.cpp)
    target_link_libraries(nsc_namespace_function_model_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_model_tests)
    add_test(NAME nsc.namespace-function-model COMMAND nsc_namespace_function_model_tests)

    add_executable(nsc_namespace_function_signature_tests tests/unit/NamespaceFunctionSignatureTests.cpp)
    target_link_libraries(nsc_namespace_function_signature_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_signature_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_signature_tests)
    add_test(NAME nsc.namespace-function-signatures COMMAND nsc_namespace_function_signature_tests)

    add_executable(nsc_namespace_function_lookup_tests tests/unit/NamespaceFunctionLookupTests.cpp)
    target_link_libraries(nsc_namespace_function_lookup_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_lookup_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_lookup_tests)
    add_test(NAME nsc.namespace-function-lookup COMMAND nsc_namespace_function_lookup_tests)

    add_executable(nsc_namespace_function_identity_tests tests/unit/NamespaceFunctionIdentityTests.cpp)
    target_link_libraries(nsc_namespace_function_identity_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_identity_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_identity_tests)
    add_test(NAME nsc.namespace-function-identity COMMAND nsc_namespace_function_identity_tests)

    add_executable(nsc_namespace_function_body_tests tests/unit/NamespaceFunctionBodyTests.cpp)
    target_link_libraries(nsc_namespace_function_body_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_body_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_body_tests)
    add_test(NAME nsc.namespace-function-bodies COMMAND nsc_namespace_function_body_tests)

    add_executable(nsc_namespace_function_hir_tests tests/unit/NamespaceFunctionHirTests.cpp)
    target_link_libraries(nsc_namespace_function_hir_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_hir_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_hir_tests)
    add_test(NAME nsc.namespace-function-hir COMMAND nsc_namespace_function_hir_tests)

    add_executable(nsc_namespace_function_mir_tests tests/unit/NamespaceFunctionMirTests.cpp)
    target_link_libraries(nsc_namespace_function_mir_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_mir_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_mir_tests)
    add_test(NAME nsc.namespace-function-mir COMMAND nsc_namespace_function_mir_tests)

    add_executable(nsc_namespace_function_llvm_tests tests/unit/NamespaceFunctionLlvmTests.cpp)
    target_link_libraries(nsc_namespace_function_llvm_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_precompiled)
    target_compile_features(nsc_namespace_function_llvm_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_llvm_tests)
    add_test(NAME nsc.namespace-function-llvm COMMAND nsc_namespace_function_llvm_tests)

    add_executable(nsc_namespace_function_entry_tests tests/unit/NamespaceFunctionEntryPointTests.cpp)
    target_link_libraries(nsc_namespace_function_entry_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_namespace_function_entry_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_entry_tests)
    add_test(NAME nsc.namespace-function-entry COMMAND nsc_namespace_function_entry_tests)
    add_executable(nsc_namespace_state_model_tests tests/unit/NamespaceStateModelTests.cpp)
    target_link_libraries(nsc_namespace_state_model_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target nsc_compilation)
    target_compile_features(nsc_namespace_state_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_state_model_tests)
    add_test(NAME nsc.namespace-state-model COMMAND nsc_namespace_state_model_tests)

    add_executable(nsc_namespace_function_metadata_tests tests/unit/NamespaceFunctionMetadataTests.cpp)
    target_link_libraries(nsc_namespace_function_metadata_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_namespace_function_metadata_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_metadata_tests)
    add_test(NAME nsc.namespace-function-metadata COMMAND nsc_namespace_function_metadata_tests)

    add_executable(nsc_namespace_function_c_abi_tests tests/unit/NamespaceFunctionCAbiTests.cpp)
    target_link_libraries(nsc_namespace_function_c_abi_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_namespace_function_c_abi_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_c_abi_tests)
    add_test(NAME nsc.namespace-function-c-abi COMMAND nsc_namespace_function_c_abi_tests)

    add_executable(nsc_namespace_function_generic_tests tests/unit/NamespaceFunctionGenericTests.cpp)
    target_link_libraries(nsc_namespace_function_generic_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_namespace_function_generic_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_namespace_function_generic_tests)
    add_test(NAME nsc.namespace-function-generics COMMAND nsc_namespace_function_generic_tests)

    nsc_add_unit_test(nsc_source_manager_tests tests/unit/SourceManagerTests.cpp nsc.source-manager)
    nsc_add_unit_test(nsc_diagnostic_tests tests/unit/DiagnosticTests.cpp nsc.diagnostics)
    nsc_add_unit_test(nsc_lexer_tests tests/unit/LexerTests.cpp nsc.lexer)
    nsc_add_unit_test(nsc_parser_tests tests/unit/ParserTests.cpp nsc.parser)
    nsc_add_unit_test(
        nsc_integrated_assembly_grammar_tests
        tests/unit/IntegratedAssemblyGrammarTests.cpp
        nsc.integrated-assembly.grammar)
    add_executable(
        nsc_integrated_assembly_mir_tests
        tests/unit/IntegratedAssemblyMirTests.cpp)
    target_link_libraries(
        nsc_integrated_assembly_mir_tests PRIVATE nsc_llvm nsc_frontend nsc_compilation)
    target_compile_features(nsc_integrated_assembly_mir_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_integrated_assembly_mir_tests)
    add_test(NAME nsc.integrated-assembly.mir COMMAND nsc_integrated_assembly_mir_tests)
    nsc_add_unit_test(nsc_namespace_syntax_tests tests/unit/NamespaceSyntaxTests.cpp nsc.namespace-syntax)
    nsc_add_unit_test(nsc_class_declaration_tests tests/unit/ClassDeclarationTests.cpp nsc.class-declarations)
    nsc_add_unit_test(nsc_class_member_syntax_tests tests/unit/ClassMemberSyntaxTests.cpp nsc.class-member-syntax)
    nsc_add_unit_test(nsc_constructor_syntax_tests tests/unit/ConstructorSyntaxTests.cpp nsc.constructor-syntax)
    nsc_add_unit_test(
        nsc_item317_placement_construction_syntax_tests
        tests/unit/Item317PlacementConstructionSyntaxTests.cpp
        nsc.item317.placement-construction-syntax)
    add_executable(
        nsc_item318_placement_construction_lowering_tests
        tests/unit/Item318PlacementConstructionLoweringTests.cpp)
    target_link_libraries(nsc_item318_placement_construction_lowering_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item318_placement_construction_lowering_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item318_placement_construction_lowering_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item318_placement_construction_lowering_tests)
    add_test(
        NAME nsc.item318.placement-construction-lowering
        COMMAND nsc_item318_placement_construction_lowering_tests)
    add_executable(
        nsc_item319_explicit_object_destruction_tests
        tests/unit/Item319ExplicitObjectDestructionTests.cpp)
    target_link_libraries(nsc_item319_explicit_object_destruction_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item319_explicit_object_destruction_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item319_explicit_object_destruction_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item319_explicit_object_destruction_tests)
    add_test(
        NAME nsc.item319.explicit-object-destruction
        COMMAND nsc_item319_explicit_object_destruction_tests)
    add_executable(
        nsc_item320_object_storage_ownership_tests
        tests/unit/Item320ObjectStorageOwnershipTests.cpp)
    target_link_libraries(nsc_item320_object_storage_ownership_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item320_object_storage_ownership_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item320_object_storage_ownership_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item320_object_storage_ownership_tests)
    add_test(
        NAME nsc.item320.object-storage-ownership
        COMMAND nsc_item320_object_storage_ownership_tests)
    add_executable(
        nsc_item321_noheap_context_tests
        tests/unit/Item321NoHeapContextTests.cpp)
    target_link_libraries(nsc_item321_noheap_context_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item321_noheap_context_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item321_noheap_context_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item321_noheap_context_tests)
    add_test(
        NAME nsc.item321.noheap-context
        COMMAND nsc_item321_noheap_context_tests)
    add_executable(
        nsc_item322_noheap_propagation_tests
        tests/unit/Item322NoHeapPropagationTests.cpp)
    target_link_libraries(nsc_item322_noheap_propagation_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item322_noheap_propagation_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item322_noheap_propagation_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item322_noheap_propagation_tests)
    add_test(
        NAME nsc.item322.noheap-propagation
        COMMAND nsc_item322_noheap_propagation_tests)
    add_executable(
        nsc_operator_in_missing_evidence_tests
        tests/unit/OperatorInMissingEvidenceTests.cpp)
    target_link_libraries(nsc_operator_in_missing_evidence_tests PRIVATE nsc_driver)
    target_compile_features(nsc_operator_in_missing_evidence_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_operator_in_missing_evidence_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_operator_in_missing_evidence_tests)
    add_test(
        NAME nsc.compiler.operator-in-missing-evidence
        COMMAND nsc_operator_in_missing_evidence_tests)
    add_executable(
        nsc_item323_stack_class_escape_analysis_tests
        tests/unit/Item323StackClassEscapeAnalysisTests.cpp)
    target_link_libraries(nsc_item323_stack_class_escape_analysis_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item323_stack_class_escape_analysis_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item323_stack_class_escape_analysis_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item323_stack_class_escape_analysis_tests)
    add_test(
        NAME nsc.item323.stack-class-escape-analysis
        COMMAND nsc_item323_stack_class_escape_analysis_tests)
    add_executable(
        nsc_item324_anonymous_struct_tests
        tests/unit/Item324AnonymousStructTests.cpp)
    target_link_libraries(nsc_item324_anonymous_struct_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item324_anonymous_struct_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item324_anonymous_struct_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item324_anonymous_struct_tests)
    add_test(
        NAME nsc.item324.anonymous-struct
        COMMAND nsc_item324_anonymous_struct_tests)
    add_executable(
        nsc_item325_anonymous_union_tests
        tests/unit/Item325AnonymousUnionTests.cpp)
    target_link_libraries(nsc_item325_anonymous_union_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item325_anonymous_union_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item325_anonymous_union_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item325_anonymous_union_tests)
    add_test(
        NAME nsc.item325.anonymous-union
        COMMAND nsc_item325_anonymous_union_tests)
    add_executable(
        nsc_item326_anonymous_member_promotion_tests
        tests/unit/Item326AnonymousMemberPromotionTests.cpp)
    target_link_libraries(nsc_item326_anonymous_member_promotion_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item326_anonymous_member_promotion_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item326_anonymous_member_promotion_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item326_anonymous_member_promotion_tests)
    add_test(
        NAME nsc.item326.anonymous-member-promotion
        COMMAND nsc_item326_anonymous_member_promotion_tests)
    add_executable(
        nsc_item327_bitfield_syntax_tests
        tests/unit/Item327BitFieldSyntaxTests.cpp)
    target_link_libraries(nsc_item327_bitfield_syntax_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item327_bitfield_syntax_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item327_bitfield_syntax_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item327_bitfield_syntax_tests)
    add_test(
        NAME nsc.item327.bitfield-syntax
        COMMAND nsc_item327_bitfield_syntax_tests)
    add_executable(
        nsc_item328_msvc_bitfield_layout_tests
        tests/unit/Item328MsvcBitFieldLayoutTests.cpp)
    target_link_libraries(nsc_item328_msvc_bitfield_layout_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item328_msvc_bitfield_layout_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item328_msvc_bitfield_layout_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item328_msvc_bitfield_layout_tests)
    add_test(
        NAME nsc.item328.msvc-bitfield-layout
        COMMAND nsc_item328_msvc_bitfield_layout_tests)
    add_executable(
        nsc_item329_bitfield_access_tests
        tests/unit/Item329BitFieldAccessTests.cpp)
    target_link_libraries(nsc_item329_bitfield_access_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item329_bitfield_access_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item329_bitfield_access_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item329_bitfield_access_tests)
    add_test(
        NAME nsc.item329.bitfield-access
        COMMAND nsc_item329_bitfield_access_tests)
    add_executable(
        nsc_item330_volatile_bitfield_tests
        tests/unit/Item330VolatileBitFieldTests.cpp)
    target_link_libraries(nsc_item330_volatile_bitfield_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item330_volatile_bitfield_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item330_volatile_bitfield_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item330_volatile_bitfield_tests)
    add_test(
        NAME nsc.item330.volatile-bitfields
        COMMAND nsc_item330_volatile_bitfield_tests)
    add_executable(
        nsc_item331_variadic_c_declaration_tests
        tests/unit/Item331VariadicCDeclarationTests.cpp)
    target_link_libraries(nsc_item331_variadic_c_declaration_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item331_variadic_c_declaration_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item331_variadic_c_declaration_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item331_variadic_c_declaration_tests)
    add_test(
        NAME nsc.item331.variadic-c-declarations
        COMMAND nsc_item331_variadic_c_declaration_tests)
    add_executable(
        nsc_item332_c_vararg_promotion_tests
        tests/unit/Item332CVarargPromotionTests.cpp)
    target_link_libraries(nsc_item332_c_vararg_promotion_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item332_c_vararg_promotion_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item332_c_vararg_promotion_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item332_c_vararg_promotion_tests)
    add_test(
        NAME nsc.item332.c-vararg-promotions
        COMMAND nsc_item332_c_vararg_promotion_tests)
    add_executable(
        nsc_item334_declarative_sdk_format_tests
        tests/unit/Item334DeclarativeSdkFormatTests.cpp)
    target_link_libraries(nsc_item334_declarative_sdk_format_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_item334_declarative_sdk_format_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item334_declarative_sdk_format_tests)
    add_test(
        NAME nsc.item334.declarative-sdk-format
        COMMAND nsc_item334_declarative_sdk_format_tests)
    add_executable(
        nsc_item335_sdk_mapping_tests
        tests/unit/Item335SdkMappingTests.cpp)
    target_link_libraries(nsc_item335_sdk_mapping_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_item335_sdk_mapping_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item335_sdk_mapping_tests)
    add_test(
        NAME nsc.item335.sdk-mapping
        COMMAND nsc_item335_sdk_mapping_tests)
    add_executable(
        nsc_item336_sdk_target_selection_tests
        tests/unit/Item336SdkTargetSelectionTests.cpp)
    target_link_libraries(nsc_item336_sdk_target_selection_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_item336_sdk_target_selection_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item336_sdk_target_selection_tests)
    add_test(
        NAME nsc.item336.sdk-target-selection
        COMMAND nsc_item336_sdk_target_selection_tests)
    add_executable(
        nsc_item337_sdk_diagnostics_tests
        tests/unit/Item337SdkDiagnosticsTests.cpp)
    target_link_libraries(nsc_item337_sdk_diagnostics_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_item337_sdk_diagnostics_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item337_sdk_diagnostics_tests)
    add_test(
        NAME nsc.item337.sdk-diagnostics
        COMMAND nsc_item337_sdk_diagnostics_tests)
    add_executable(
        nsc_item338_raw_com_vtable_tests
        tests/unit/Item338RawComVtableTests.cpp)
    target_link_libraries(nsc_item338_raw_com_vtable_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item338_raw_com_vtable_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item338_raw_com_vtable_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item338_raw_com_vtable_tests)
    add_test(
        NAME nsc.item338.raw-com-vtable
        COMMAND nsc_item338_raw_com_vtable_tests)
    add_executable(
        nsc_item339_com_vtable_production_tests
        tests/unit/Item339ComVtableProductionTests.cpp)
    target_link_libraries(nsc_item339_com_vtable_production_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item339_com_vtable_production_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item339_com_vtable_production_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item339_com_vtable_production_tests)
    add_test(
        NAME nsc.item339.com-vtable-production
        COMMAND nsc_item339_com_vtable_production_tests)
    add_executable(
        nsc_item340_com_function_pointer_tests
        tests/unit/Item340ComFunctionPointerTests.cpp)
    target_link_libraries(nsc_item340_com_function_pointer_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item340_com_function_pointer_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item340_com_function_pointer_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item340_com_function_pointer_tests)
    add_test(
        NAME nsc.item340.com-function-pointers
        COMMAND nsc_item340_com_function_pointer_tests)
    add_executable(
        nsc_item341_exception_safe_com_thunk_tests
        tests/unit/Item341ExceptionSafeComThunkTests.cpp)
    target_link_libraries(nsc_item341_exception_safe_com_thunk_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item341_exception_safe_com_thunk_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item341_exception_safe_com_thunk_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item341_exception_safe_com_thunk_tests)
    add_test(
        NAME nsc.item341.exception-safe-com-thunk
        COMMAND nsc_item341_exception_safe_com_thunk_tests)
    add_executable(
        nsc_item342_aggregate_abi_matrix_tests
        tests/unit/Item342AggregateAbiMatrixTests.cpp)
    target_link_libraries(nsc_item342_aggregate_abi_matrix_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item342_aggregate_abi_matrix_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item342_aggregate_abi_matrix_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item342_aggregate_abi_matrix_tests)
    add_test(
        NAME nsc.item342.aggregate-abi-matrix
        COMMAND nsc_item342_aggregate_abi_matrix_tests)
    add_executable(
        nsc_item343_callback_output_parameter_tests
        tests/unit/Item343CallbackOutputParameterTests.cpp)
    target_link_libraries(nsc_item343_callback_output_parameter_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item343_callback_output_parameter_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item343_callback_output_parameter_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item343_callback_output_parameter_tests)
    add_test(
        NAME nsc.item343.callback-output-parameters
        COMMAND nsc_item343_callback_output_parameter_tests)
    add_executable(
        nsc_item344_vectorcall_tests
        tests/unit/Item344VectorCallTests.cpp)
    target_link_libraries(nsc_item344_vectorcall_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item344_vectorcall_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item344_vectorcall_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item344_vectorcall_tests)
    add_test(NAME nsc.item344.vectorcall COMMAND nsc_item344_vectorcall_tests)
    add_executable(
        nsc_item345_vectorcall_hva_tests
        tests/unit/Item345VectorCallHvaTests.cpp)
    target_link_libraries(nsc_item345_vectorcall_hva_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item345_vectorcall_hva_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item345_vectorcall_hva_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item345_vectorcall_hva_tests)
    add_test(NAME nsc.item345.vectorcall-hva COMMAND nsc_item345_vectorcall_hva_tests)
    add_executable(
        nsc_item346_consumer_target_tests
        tests/unit/Item346ConsumerTargetTests.cpp)
    target_link_libraries(nsc_item346_consumer_target_tests PRIVATE
        nsc_frontend nsc_llvm nsc_target)
    target_compile_features(nsc_item346_consumer_target_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item346_consumer_target_tests)
    add_test(NAME nsc.item346.consumer-target COMMAND nsc_item346_consumer_target_tests)
    add_executable(
        nsc_item347_integer_vector_128_tests
        tests/unit/Item347IntegerVector128Tests.cpp)
    target_link_libraries(nsc_item347_integer_vector_128_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item347_integer_vector_128_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item347_integer_vector_128_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item347_integer_vector_128_tests)
    add_test(
        NAME nsc.item347.integer-vector-128
        COMMAND nsc_item347_integer_vector_128_tests)
    add_executable(
        nsc_item348_floating_vector_256_tests
        tests/unit/Item348FloatingVector256Tests.cpp)
    target_link_libraries(nsc_item348_floating_vector_256_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item348_floating_vector_256_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item348_floating_vector_256_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item348_floating_vector_256_tests)
    add_test(
        NAME nsc.item348.floating-vector-256
        COMMAND nsc_item348_floating_vector_256_tests)
    add_executable(
        nsc_item349_integer_vector_256_tests
        tests/unit/Item349IntegerVector256Tests.cpp)
    target_link_libraries(nsc_item349_integer_vector_256_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item349_integer_vector_256_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item349_integer_vector_256_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item349_integer_vector_256_tests)
    add_test(
        NAME nsc.item349.integer-vector-256
        COMMAND nsc_item349_integer_vector_256_tests)
    add_executable(
        nsc_item350_aligned_simd_memory_tests
        tests/unit/Item350AlignedSimdMemoryTests.cpp)
    target_link_libraries(nsc_item350_aligned_simd_memory_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item350_aligned_simd_memory_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item350_aligned_simd_memory_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item350_aligned_simd_memory_tests)
    add_test(
        NAME nsc.item350.aligned-simd-memory
        COMMAND nsc_item350_aligned_simd_memory_tests)
    add_executable(
        nsc_item351_unaligned_simd_memory_tests
        tests/unit/Item351UnalignedSimdMemoryTests.cpp)
    target_link_libraries(nsc_item351_unaligned_simd_memory_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item351_unaligned_simd_memory_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item351_unaligned_simd_memory_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item351_unaligned_simd_memory_tests)
    add_test(
        NAME nsc.item351.unaligned-simd-memory
        COMMAND nsc_item351_unaligned_simd_memory_tests)
    add_executable(
        nsc_item352_compact_float_vector_tests
        tests/unit/Item352CompactFloatVectorTests.cpp)
    target_link_libraries(nsc_item352_compact_float_vector_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item352_compact_float_vector_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item352_compact_float_vector_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item352_compact_float_vector_tests)
    add_test(NAME nsc.item352.compact-float-vector COMMAND nsc_item352_compact_float_vector_tests)
    add_executable(
        nsc_item353_native_matrix_tests
        tests/unit/Item353NativeMatrixTests.cpp)
    target_link_libraries(nsc_item353_native_matrix_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item353_native_matrix_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item353_native_matrix_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item353_native_matrix_tests)
    add_test(NAME nsc.item353.native-matrix COMMAND nsc_item353_native_matrix_tests)
    add_executable(nsc_item354_half_precision_tests tests/unit/Item354HalfPrecisionTests.cpp)
    target_link_libraries(nsc_item354_half_precision_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item354_half_precision_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item354_half_precision_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item354_half_precision_tests)
    add_test(NAME nsc.item354.half-precision COMMAND nsc_item354_half_precision_tests)
    add_executable(nsc_item355_packed_gpu_format_tests tests/unit/Item355PackedGpuFormatTests.cpp)
    target_link_libraries(nsc_item355_packed_gpu_format_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item355_packed_gpu_format_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item355_packed_gpu_format_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item355_packed_gpu_format_tests)
    add_test(NAME nsc.item355.packed-gpu-format COMMAND nsc_item355_packed_gpu_format_tests)
    add_executable(nsc_item356_simd_shuffle_tests tests/unit/Item356SimdShuffleTests.cpp)
    target_link_libraries(nsc_item356_simd_shuffle_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item356_simd_shuffle_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item356_simd_shuffle_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item356_simd_shuffle_tests)
    add_test(NAME nsc.item356.simd-shuffle COMMAND nsc_item356_simd_shuffle_tests)
    add_executable(nsc_item357_vector_math_tests tests/unit/Item357VectorMathTests.cpp)
    target_link_libraries(nsc_item357_vector_math_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item357_vector_math_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item357_vector_math_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item357_vector_math_tests)
    add_test(NAME nsc.item357.vector-math COMMAND nsc_item357_vector_math_tests)
    add_executable(nsc_item358_vector_root_fma_tests tests/unit/Item358VectorRootFmaTests.cpp)
    target_link_libraries(nsc_item358_vector_root_fma_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item358_vector_root_fma_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item358_vector_root_fma_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item358_vector_root_fma_tests)
    add_test(NAME nsc.item358.vector-root-fma COMMAND nsc_item358_vector_root_fma_tests)
    add_executable(nsc_item359_bit_count_intrinsic_tests tests/unit/Item359BitCountIntrinsicTests.cpp)
    target_link_libraries(nsc_item359_bit_count_intrinsic_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item359_bit_count_intrinsic_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item359_bit_count_intrinsic_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item359_bit_count_intrinsic_tests)
    add_test(NAME nsc.item359.bit-count-intrinsic COMMAND nsc_item359_bit_count_intrinsic_tests)
    add_executable(nsc_item360_rotate_byte_swap_tests tests/unit/Item360RotateByteSwapTests.cpp)
    target_link_libraries(nsc_item360_rotate_byte_swap_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item360_rotate_byte_swap_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item360_rotate_byte_swap_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item360_rotate_byte_swap_tests)
    add_test(NAME nsc.item360.rotate-byte-swap COMMAND nsc_item360_rotate_byte_swap_tests)
    add_executable(nsc_item361_prefetch_pause_tests tests/unit/Item361PrefetchPauseTests.cpp)
    target_link_libraries(nsc_item361_prefetch_pause_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item361_prefetch_pause_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item361_prefetch_pause_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item361_prefetch_pause_tests)
    add_test(NAME nsc.item361.prefetch-pause COMMAND nsc_item361_prefetch_pause_tests)
    add_executable(nsc_item362_cpu_timestamp_tests tests/unit/Item362CpuTimestampTests.cpp)
    target_link_libraries(nsc_item362_cpu_timestamp_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item362_cpu_timestamp_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item362_cpu_timestamp_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item362_cpu_timestamp_tests)
    add_test(NAME nsc.item362.cpu-timestamp COMMAND nsc_item362_cpu_timestamp_tests)

    foreach(nsc_numeric_test IN ITEMS
        nsc_item347_integer_vector_128_tests nsc_item348_floating_vector_256_tests
        nsc_item349_integer_vector_256_tests nsc_item350_aligned_simd_memory_tests
        nsc_item351_unaligned_simd_memory_tests nsc_item352_compact_float_vector_tests
        nsc_item353_native_matrix_tests nsc_item354_half_precision_tests
        nsc_item355_packed_gpu_format_tests nsc_item356_simd_shuffle_tests
        nsc_item357_vector_math_tests nsc_item358_vector_root_fma_tests
        nsc_item359_bit_count_intrinsic_tests nsc_item360_rotate_byte_swap_tests
        nsc_item361_prefetch_pause_tests nsc_item362_cpu_timestamp_tests)
        target_compile_definitions(${nsc_numeric_test} PRIVATE NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    endforeach()

    add_executable(nsc_item363_cpu_feature_selection_tests tests/unit/Item363CpuFeatureSelectionTests.cpp)
    target_link_libraries(nsc_item363_cpu_feature_selection_tests PRIVATE nsc_llvm nsc_target)
    target_compile_features(nsc_item363_cpu_feature_selection_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item363_cpu_feature_selection_tests)
    add_test(NAME nsc.item363.cpu-feature-selection COMMAND nsc_item363_cpu_feature_selection_tests)

    add_executable(nsc_item364_floating_point_mode_tests tests/unit/Item364FloatingPointModeTests.cpp)
    target_link_libraries(nsc_item364_floating_point_mode_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item364_floating_point_mode_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item364_floating_point_mode_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item364_floating_point_mode_tests)
    add_test(NAME nsc.item364.floating-point-modes COMMAND nsc_item364_floating_point_mode_tests)

    add_executable(nsc_item365_fma_contract_policy_tests tests/unit/Item365FmaContractPolicyTests.cpp)
    target_link_libraries(nsc_item365_fma_contract_policy_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item365_fma_contract_policy_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item365_fma_contract_policy_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item365_fma_contract_policy_tests)
    add_test(NAME nsc.item365.fma-contract-policy COMMAND nsc_item365_fma_contract_policy_tests)

    add_executable(nsc_item366_rounding_control_tests tests/unit/Item366RoundingControlTests.cpp)
    target_link_libraries(nsc_item366_rounding_control_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item366_rounding_control_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item366_rounding_control_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item366_rounding_control_tests)
    add_test(NAME nsc.item366.rounding-control COMMAND nsc_item366_rounding_control_tests)

    add_executable(nsc_item367_denormal_control_tests tests/unit/Item367DenormalControlTests.cpp)
    target_link_libraries(nsc_item367_denormal_control_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item367_denormal_control_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item367_denormal_control_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_item367_denormal_control_tests)
    add_test(NAME nsc.item367.denormal-control COMMAND nsc_item367_denormal_control_tests)

    add_executable(nsc_item368_thread_fp_state_tests tests/unit/Item368ThreadFloatingPointStateTests.cpp)
    target_link_libraries(nsc_item368_thread_fp_state_tests PRIVATE nsc_llvm)
    target_compile_features(nsc_item368_thread_fp_state_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item368_thread_fp_state_tests)
    add_test(NAME nsc.item368.thread-fp-state COMMAND nsc_item368_thread_fp_state_tests)

    add_executable(nsc_item369_deterministic_math_tests tests/unit/Item369DeterministicMathTests.cpp)
    target_link_libraries(nsc_item369_deterministic_math_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item369_deterministic_math_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item369_deterministic_math_tests PRIVATE NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_item369_deterministic_math_tests)
    add_test(NAME nsc.item369.deterministic-math COMMAND nsc_item369_deterministic_math_tests)

    add_executable(nsc_item370_named_cross_process_sync_tests
        tests/unit/Item370NamedCrossProcessSynchronizationTests.cpp)
    target_link_libraries(nsc_item370_named_cross_process_sync_tests PRIVATE nsc_driver nsc_runtime)
    target_compile_features(nsc_item370_named_cross_process_sync_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item370_named_cross_process_sync_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item370_named_cross_process_sync_tests)
    add_test(NAME nsc.item370.named-cross-process-sync
        COMMAND nsc_item370_named_cross_process_sync_tests)

    add_executable(nsc_item371_native_thread_pool_tests
        tests/unit/Item371NativeThreadPoolTests.cpp)
    target_link_libraries(nsc_item371_native_thread_pool_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item371_native_thread_pool_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item371_native_thread_pool_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item371_native_thread_pool_tests)
    add_test(NAME nsc.item371.native-thread-pool COMMAND nsc_item371_native_thread_pool_tests)

    add_executable(nsc_item372_typed_jobs_tests tests/unit/Item372TypedJobsTests.cpp)
    target_link_libraries(nsc_item372_typed_jobs_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item372_typed_jobs_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item372_typed_jobs_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item372_typed_jobs_tests)
    add_test(NAME nsc.item372.typed-jobs COMMAND nsc_item372_typed_jobs_tests)

    add_executable(nsc_item373_job_dependencies_cancellation_tests
        tests/unit/Item373JobDependenciesCancellationTests.cpp)
    target_link_libraries(nsc_item373_job_dependencies_cancellation_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item373_job_dependencies_cancellation_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item373_job_dependencies_cancellation_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item373_job_dependencies_cancellation_tests)
    add_test(NAME nsc.item373.job-dependencies-cancellation
        COMMAND nsc_item373_job_dependencies_cancellation_tests)

    add_executable(nsc_item374_per_worker_queues_tests
        tests/unit/Item374PerWorkerQueuesTests.cpp)
    target_link_libraries(nsc_item374_per_worker_queues_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item374_per_worker_queues_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item374_per_worker_queues_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item374_per_worker_queues_tests)
    add_test(NAME nsc.item374.per-worker-queues COMMAND nsc_item374_per_worker_queues_tests)

    add_executable(nsc_item375_work_stealing_tests tests/unit/Item375WorkStealingTests.cpp)
    target_link_libraries(nsc_item375_work_stealing_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item375_work_stealing_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item375_work_stealing_tests PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item375_work_stealing_tests)
    add_test(NAME nsc.item375.work-stealing COMMAND nsc_item375_work_stealing_tests)

    add_executable(nsc_item376_worker_fp_initialization_tests
        tests/unit/Item376WorkerFloatingPointInitializationTests.cpp)
    target_link_libraries(nsc_item376_worker_fp_initialization_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item376_worker_fp_initialization_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item376_worker_fp_initialization_tests)
    add_test(NAME nsc.item376.worker-fp-initialization
        COMMAND nsc_item376_worker_fp_initialization_tests)

    add_executable(nsc_comptime_function_calls_tests tests/unit/ComptimeFunctionCallsTests.cpp)
    target_link_libraries(nsc_comptime_function_calls_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_comptime_function_calls_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_comptime_function_calls_tests)
    add_test(NAME nsc.comptime-function-calls COMMAND nsc_comptime_function_calls_tests)

    add_executable(nsc_comptime_function_contract_verification_tests
        tests/unit/ComptimeFunctionContractVerificationTests.cpp)
    target_link_libraries(nsc_comptime_function_contract_verification_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_comptime_function_contract_verification_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_comptime_function_contract_verification_tests)
    add_test(NAME nsc.comptime-function-contract-verification
        COMMAND nsc_comptime_function_contract_verification_tests)

    add_executable(nsc_item385_comptime_core_tests tests/unit/Item385ComptimeCoreTests.cpp)
    target_link_libraries(nsc_item385_comptime_core_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_item385_comptime_core_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item385_comptime_core_tests)
    add_test(NAME nsc.item385.comptime-core COMMAND nsc_item385_comptime_core_tests)

    add_executable(nsc_item386_comptime_sandbox_tests tests/unit/Item386ComptimeSandboxTests.cpp)
    target_link_libraries(nsc_item386_comptime_sandbox_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_item386_comptime_sandbox_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item386_comptime_sandbox_tests)
    add_test(NAME nsc.item386.comptime-sandbox COMMAND nsc_item386_comptime_sandbox_tests)

    add_executable(nsc_item387_comptime_cache_tests tests/unit/Item387ComptimeCacheTests.cpp)
    target_link_libraries(nsc_item387_comptime_cache_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_item387_comptime_cache_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item387_comptime_cache_tests)
    add_test(NAME nsc.item387.comptime-cache COMMAND nsc_item387_comptime_cache_tests)

    add_executable(nsc_item388_comptime_reproducibility_tests
        tests/unit/Item388ComptimeReproducibilityTests.cpp)
    target_link_libraries(nsc_item388_comptime_reproducibility_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_item388_comptime_reproducibility_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item388_comptime_reproducibility_tests)
    add_test(NAME nsc.item388.comptime-reproducibility
        COMMAND nsc_item388_comptime_reproducibility_tests)

    add_executable(nsc_partial_class_aggregation_tests tests/unit/PartialClassAggregationTests.cpp)
    target_link_libraries(nsc_partial_class_aggregation_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_partial_class_aggregation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_partial_class_aggregation_tests)
    add_test(NAME nsc.partial-class-aggregation COMMAND nsc_partial_class_aggregation_tests)

    add_executable(nsc_project_member_model_tests tests/unit/ProjectMemberModelTests.cpp)
    target_link_libraries(nsc_project_member_model_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_member_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_member_model_tests)
    add_test(NAME nsc.project-member-model COMMAND nsc_project_member_model_tests)

    add_executable(
        nsc_project_member_ownership_cache_tests
        tests/unit/ProjectMemberOwnershipCacheTests.cpp)
    target_link_libraries(
        nsc_project_member_ownership_cache_tests
        PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_member_ownership_cache_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_member_ownership_cache_tests)
    add_test(
        NAME nsc.project-member-ownership-cache
        COMMAND nsc_project_member_ownership_cache_tests)

    add_executable(
        nsc_project_member_type_worklist_tests
        tests/unit/ProjectMemberTypeWorklistTests.cpp)
    target_link_libraries(
        nsc_project_member_type_worklist_tests
        PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_member_type_worklist_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_member_type_worklist_tests)
    add_test(
        NAME nsc.project-member-type-worklists
        COMMAND nsc_project_member_type_worklist_tests)

    nsc_add_unit_test(
        nsc_project_type_conversion_tests
        tests/unit/ProjectTypeConversionTests.cpp
        nsc.project-type-conversion)

    add_executable(nsc_project_method_body_model_tests tests/unit/ProjectMethodBodyModelTests.cpp)
    target_link_libraries(nsc_project_method_body_model_tests PRIVATE nsc_frontend nsc_precompiled nsc_compilation)
    target_compile_features(nsc_project_method_body_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_method_body_model_tests)
    add_test(NAME nsc.project-method-body-model COMMAND nsc_project_method_body_model_tests)

    add_executable(
        nsc_project_callable_analysis_result_tests
        tests/unit/ProjectCallableAnalysisResultTests.cpp)
    target_link_libraries(nsc_project_callable_analysis_result_tests PRIVATE
        nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_callable_analysis_result_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_analysis_result_tests)
    add_test(
        NAME nsc.project-callable-analysis-result
        COMMAND nsc_project_callable_analysis_result_tests)

    add_executable(
        nsc_project_callable_wave_reducer_tests
        tests/unit/ProjectCallableWaveReducerTests.cpp)
    target_link_libraries(nsc_project_callable_wave_reducer_tests PRIVATE
        nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_callable_wave_reducer_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_wave_reducer_tests)
    add_test(
        NAME nsc.project-callable-wave-reducer
        COMMAND nsc_project_callable_wave_reducer_tests)

    add_executable(
        nsc_project_callable_result_merger_ordinal_tests
        tests/unit/ProjectCallableResultMergerOrdinalTests.cpp)
    target_link_libraries(nsc_project_callable_result_merger_ordinal_tests PRIVATE
        nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_callable_result_merger_ordinal_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_result_merger_ordinal_tests)
    add_test(
        NAME nsc.project-callable-result-merger-ordinals
        COMMAND nsc_project_callable_result_merger_ordinal_tests)

    add_executable(
        nsc_project_callable_wave_scheduler_tests
        tests/unit/ProjectCallableWaveSchedulerTests.cpp)
    target_link_libraries(nsc_project_callable_wave_scheduler_tests PRIVATE
        nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_callable_wave_scheduler_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_wave_scheduler_tests)
    add_test(
        NAME nsc.project-callable-wave-scheduler
        COMMAND nsc_project_callable_wave_scheduler_tests)

    add_executable(
        nsc_project_callable_binding_index_tests
        tests/unit/ProjectCallableBindingIndexTests.cpp)
    target_link_libraries(nsc_project_callable_binding_index_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_callable_binding_index_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_binding_index_tests)
    add_test(
        NAME nsc.project-callable-binding-index
        COMMAND nsc_project_callable_binding_index_tests)

    add_executable(nsc_project_construction_model_tests tests/unit/ProjectConstructionModelTests.cpp)
    target_link_libraries(nsc_project_construction_model_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_construction_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_construction_model_tests)
    add_test(NAME nsc.project-construction-model COMMAND nsc_project_construction_model_tests)

    add_executable(nsc_project_object_layout_model_tests tests/unit/ProjectObjectLayoutModelTests.cpp)
    target_link_libraries(nsc_project_object_layout_model_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_project_object_layout_model_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_object_layout_model_tests)
    add_test(NAME nsc.project-object-layout-model COMMAND nsc_project_object_layout_model_tests)

    add_executable(nsc_project_oop_lowering_tests tests/unit/ProjectOopLoweringTests.cpp)
    target_link_libraries(nsc_project_oop_lowering_tests PRIVATE nsc_linker nsc_llvm nsc_frontend nsc_precompiled nsc_target)
    target_compile_features(nsc_project_oop_lowering_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_oop_lowering_tests)
    add_test(NAME nsc.project-oop-lowering COMMAND nsc_project_oop_lowering_tests)

    add_executable(nsc_project_oop_address_sanitizer_tests tests/unit/ProjectOopAddressSanitizerTests.cpp)
    target_link_libraries(nsc_project_oop_address_sanitizer_tests PRIVATE nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target nsc_precompiled)
    target_compile_features(nsc_project_oop_address_sanitizer_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_oop_address_sanitizer_tests)
    add_test(NAME nsc.project-oop-address-sanitizer COMMAND nsc_project_oop_address_sanitizer_tests)
    add_test(NAME nsc.driver-address-sanitizer
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/address_sanitizer_driver.py" "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.driver-address-sanitizer PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.driver-address-sanitizer-heap-example
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/address_sanitizer_heap.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_heap_out_of_bounds")
    set_tests_properties(nsc.driver-address-sanitizer-heap-example PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.driver-address-sanitizer-incompatible-heap
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_incompatible_heap.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.driver-address-sanitizer-incompatible-heap PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.driver-address-sanitizer-throwing-array-release
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_throwing_array_release.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.driver-address-sanitizer-throwing-array-release PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.builder-address-sanitizer-integrated-runtime
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/address_sanitizer_integrated_runtime.py"
                $<TARGET_FILE:nsc_project_oop_address_sanitizer_tests>)
    set_tests_properties(nsc.builder-address-sanitizer-integrated-runtime PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.driver-address-sanitizer-readline-growth
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_readline_growth_observe.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.driver-address-sanitizer-readline-growth PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(nsc_macro_a_oop_tests tests/unit/MacroAOopTests.cpp)
    target_link_libraries(nsc_macro_a_oop_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_macro_a_oop_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_macro_a_oop_tests)
    add_test(NAME nsc.macro-a-oop COMMAND nsc_macro_a_oop_tests)

    add_executable(nsc_stage37_static_initialization_tests tests/unit/Stage37StaticInitializationTests.cpp)
    target_link_libraries(nsc_stage37_static_initialization_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage37_static_initialization_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage37_static_initialization_tests)
    add_test(NAME nsc.stage37.static-initialization COMMAND nsc_stage37_static_initialization_tests)

    add_executable(nsc_static_assert_tests tests/unit/StaticAssertTests.cpp)
    target_link_libraries(nsc_static_assert_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_static_assert_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_static_assert_tests)
    add_test(NAME nsc.language.static-assert COMMAND nsc_static_assert_tests)

    add_executable(nsc_offsetof_tests tests/unit/OffsetofTests.cpp)
    target_link_libraries(nsc_offsetof_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_offsetof_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_offsetof_tests)
    add_test(NAME nsc.language.offsetof COMMAND nsc_offsetof_tests)

    add_executable(nsc_fixed_multidimensional_array_tests tests/unit/FixedMultidimensionalArrayTests.cpp)
    target_link_libraries(nsc_fixed_multidimensional_array_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
    target_compile_features(nsc_fixed_multidimensional_array_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_fixed_multidimensional_array_tests)
    add_test(NAME nsc.language.fixed-multidimensional-arrays COMMAND nsc_fixed_multidimensional_array_tests)

    add_executable(nsc_multidimensional_index_tests tests/unit/MultidimensionalIndexTests.cpp)
    target_link_libraries(nsc_multidimensional_index_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_multidimensional_index_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_multidimensional_index_tests)
    add_test(NAME nsc.language.multidimensional-indexing COMMAND nsc_multidimensional_index_tests)

    add_executable(nsc_variable_length_array_tests tests/unit/VariableLengthArrayTests.cpp)
    target_link_libraries(nsc_variable_length_array_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_variable_length_array_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_variable_length_array_tests)
    add_test(NAME nsc.language.variable-length-arrays COMMAND nsc_variable_length_array_tests)

    add_executable(nsc_explicit_field_alignment_tests tests/unit/ExplicitFieldAlignmentTests.cpp)
    target_link_libraries(nsc_explicit_field_alignment_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_explicit_field_alignment_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_explicit_field_alignment_tests)
    add_test(NAME nsc.language.explicit-field-alignment COMMAND nsc_explicit_field_alignment_tests)

    add_executable(nsc_flexible_array_tests tests/unit/FlexibleArrayTests.cpp)
    target_link_libraries(nsc_flexible_array_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_flexible_array_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_flexible_array_tests)
    add_test(NAME nsc.language.flexible-arrays COMMAND nsc_flexible_array_tests)

    add_executable(nsc_readonly_struct_tests tests/unit/ReadonlyStructTests.cpp)
    target_link_libraries(nsc_readonly_struct_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_readonly_struct_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_readonly_struct_tests)
    add_test(NAME nsc.language.readonly-structs COMMAND nsc_readonly_struct_tests)

    add_executable(nsc_readonly_receiver_tests tests/unit/ReadonlyReceiverTests.cpp)
    target_link_libraries(nsc_readonly_receiver_tests PRIVATE nsc_frontend nsc_compilation)
    target_compile_features(nsc_readonly_receiver_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_readonly_receiver_tests)
    add_test(NAME nsc.language.readonly-receivers COMMAND nsc_readonly_receiver_tests)

    add_executable(nsc_generic_alias_tests tests/unit/GenericAliasTests.cpp)
    target_link_libraries(nsc_generic_alias_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
    target_compile_features(nsc_generic_alias_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_generic_alias_tests)
    add_test(NAME nsc.language.generic-aliases COMMAND nsc_generic_alias_tests)

    add_executable(nsc_generic_inference_tests tests/unit/GenericInferenceTests.cpp)
    target_link_libraries(nsc_generic_inference_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
    target_compile_features(nsc_generic_inference_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_generic_inference_tests)
    add_test(NAME nsc.language.generic-inference COMMAND nsc_generic_inference_tests)

    add_executable(nsc_inlining_policy_tests tests/unit/InliningPolicyTests.cpp)
    target_link_libraries(nsc_inlining_policy_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_inlining_policy_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_inlining_policy_tests)
    add_test(NAME nsc.language.inlining-policy COMMAND nsc_inlining_policy_tests)

    add_executable(nsc_inlining_modifier_tests tests/unit/InliningModifierTests.cpp)
    target_link_libraries(nsc_inlining_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_inlining_modifier_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_inlining_modifier_tests)
    add_test(NAME nsc.language.inline-modifier COMMAND nsc_inlining_modifier_tests)

    add_executable(nsc_forceinline_modifier_tests tests/unit/ForceInlineModifierTests.cpp)
    target_link_libraries(nsc_forceinline_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_forceinline_modifier_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_forceinline_modifier_tests)
    add_test(NAME nsc.language.forceinline-modifier COMMAND nsc_forceinline_modifier_tests)

    add_executable(nsc_noinline_modifier_tests tests/unit/NoInlineModifierTests.cpp)
    target_link_libraries(nsc_noinline_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_noinline_modifier_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_noinline_modifier_tests)
    add_test(NAME nsc.language.noinline-modifier COMMAND nsc_noinline_modifier_tests)

    add_executable(nsc_generic_inlining_tests tests/unit/GenericInliningTests.cpp)
    target_link_libraries(nsc_generic_inlining_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_precompiled)
    target_compile_features(nsc_generic_inlining_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_generic_inlining_tests)
    add_test(NAME nsc.language.generic-inlining COMMAND nsc_generic_inlining_tests)

    add_executable(nsc_struct_interface_inlining_tests tests/unit/StructInterfaceInliningTests.cpp)
    target_link_libraries(nsc_struct_interface_inlining_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_struct_interface_inlining_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_struct_interface_inlining_tests)
    add_test(NAME nsc.language.struct-interface-inlining COMMAND nsc_struct_interface_inlining_tests)

    add_executable(nsc_cross_library_inlining_tests tests/unit/CrossLibraryInliningTests.cpp)
    target_link_libraries(nsc_cross_library_inlining_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_cross_library_inlining_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_cross_library_inlining_tests)
    add_test(NAME nsc.language.cross-library-inlining COMMAND nsc_cross_library_inlining_tests)

    add_executable(nsc_stage35_recovery_tests tests/unit/Stage35RecoveryTests.cpp)
    target_link_libraries(nsc_stage35_recovery_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage35_recovery_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage35_recovery_tests)
    add_test(NAME nsc.stage35.recovery COMMAND nsc_stage35_recovery_tests)

    add_executable(nsc_stage36_recovery_tests tests/unit/Stage36RecoveryTests.cpp)
    target_link_libraries(nsc_stage36_recovery_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage36_recovery_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage36_recovery_tests)
    add_test(NAME nsc.stage36.recovery COMMAND nsc_stage36_recovery_tests)

    add_executable(nsc_stage38_properties_indexers_operators_tests
        tests/unit/Stage38PropertiesIndexersOperatorsTests.cpp)
    target_link_libraries(nsc_stage38_properties_indexers_operators_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage38_properties_indexers_operators_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage38_properties_indexers_operators_tests)
    add_test(NAME nsc.stage38.properties-indexers-operators
        COMMAND nsc_stage38_properties_indexers_operators_tests)

    add_executable(nsc_stage39_rtti_casts_tests tests/unit/Stage39RttiCastsTests.cpp)
    target_link_libraries(nsc_stage39_rtti_casts_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage39_rtti_casts_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage39_rtti_casts_tests)
    add_test(NAME nsc.stage39.rtti-casts COMMAND nsc_stage39_rtti_casts_tests)

    add_executable(nsc_stage40_struct_value_abi_tests tests/unit/Stage40StructValueAbiTests.cpp)
    target_link_libraries(nsc_stage40_struct_value_abi_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage40_struct_value_abi_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage40_struct_value_abi_tests)
    add_test(NAME nsc.stage40.struct-value-abi COMMAND nsc_stage40_struct_value_abi_tests)

    add_executable(nsc_stage41_arrays_strings_core_tests tests/unit/Stage41ArraysStringsCoreTests.cpp)
    target_link_libraries(nsc_stage41_arrays_strings_core_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
    target_compile_features(nsc_stage41_arrays_strings_core_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage41_arrays_strings_core_tests)
    add_test(NAME nsc.stage41.arrays-strings-core COMMAND nsc_stage41_arrays_strings_core_tests)

    add_executable(nsc_stage42_delegates_events_tests tests/unit/Stage42DelegatesEventsTests.cpp)
    target_link_libraries(nsc_stage42_delegates_events_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
    target_compile_features(nsc_stage42_delegates_events_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage42_delegates_events_tests)
    add_test(NAME nsc.stage42.delegates-events COMMAND nsc_stage42_delegates_events_tests)

    add_executable(nsc_stage43_lambdas_closures_tests tests/unit/Stage43LambdasClosuresTests.cpp)
    target_link_libraries(nsc_stage43_lambdas_closures_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
    target_compile_features(nsc_stage43_lambdas_closures_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage43_lambdas_closures_tests)
    add_test(NAME nsc.stage43.lambdas-closures COMMAND nsc_stage43_lambdas_closures_tests)

    add_executable(nsc_stage67_e11_lambda_execution_tests tests/unit/Stage67E11LambdaExecutionTests.cpp)
    target_link_libraries(nsc_stage67_e11_lambda_execution_tests PRIVATE
        nsc_driver nsc_linker nsc_llvm nsc_frontend nsc_target nsc_runtime)
    target_compile_features(nsc_stage67_e11_lambda_execution_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage67_e11_lambda_execution_tests)
    add_test(NAME nsc.stage67.e11-lambda-execution COMMAND nsc_stage67_e11_lambda_execution_tests)

    add_executable(nsc_stage44_generics_monomorphization_tests tests/unit/Stage44GenericsMonomorphizationTests.cpp)
    target_link_libraries(nsc_stage44_generics_monomorphization_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
    target_compile_features(nsc_stage44_generics_monomorphization_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage44_generics_monomorphization_tests)
    add_test(NAME nsc.stage44.generics-monomorphization COMMAND nsc_stage44_generics_monomorphization_tests)

    add_executable(nsc_stage45_exceptions_syntax_tests tests/unit/Stage45ExceptionsSyntaxTests.cpp)
    target_link_libraries(nsc_stage45_exceptions_syntax_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_exceptions_syntax_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_exceptions_syntax_tests)
    add_test(NAME nsc.stage45.exceptions-syntax COMMAND nsc_stage45_exceptions_syntax_tests)

    add_executable(nsc_stage45_exception_sema_tests tests/unit/Stage45ExceptionSemaTests.cpp)
    target_link_libraries(nsc_stage45_exception_sema_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_exception_sema_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_exception_sema_tests)
    add_test(NAME nsc.stage45.exception-sema COMMAND nsc_stage45_exception_sema_tests)

    add_executable(nsc_stage45_cleanup_scope_tests tests/unit/Stage45CleanupScopeTests.cpp)
    target_link_libraries(nsc_stage45_cleanup_scope_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_cleanup_scope_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_cleanup_scope_tests)
    add_test(NAME nsc.stage45.cleanup-scopes COMMAND nsc_stage45_cleanup_scope_tests)

    add_executable(nsc_stage45_finally_flow_tests tests/unit/Stage45FinallyFlowTests.cpp)
    target_link_libraries(nsc_stage45_finally_flow_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_finally_flow_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_finally_flow_tests)
    add_test(NAME nsc.stage45.finally-flow COMMAND nsc_stage45_finally_flow_tests)

    add_executable(nsc_stage45_using_disposable_tests tests/unit/Stage45UsingDisposableTests.cpp)
    target_link_libraries(nsc_stage45_using_disposable_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_using_disposable_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_using_disposable_tests)
    add_test(NAME nsc.stage45.using-disposable COMMAND nsc_stage45_using_disposable_tests)

    add_executable(nsc_stage45_hir_exceptional_cfg_tests tests/unit/Stage45HirExceptionalCfgTests.cpp)
    target_link_libraries(nsc_stage45_hir_exceptional_cfg_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_hir_exceptional_cfg_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_hir_exceptional_cfg_tests)
    add_test(NAME nsc.stage45.hir-exceptional-cfg COMMAND nsc_stage45_hir_exceptional_cfg_tests)

    add_executable(nsc_stage45_mir_exceptional_cfg_tests tests/unit/Stage45MirExceptionalCfgTests.cpp)
    target_link_libraries(nsc_stage45_mir_exceptional_cfg_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime)
    target_compile_features(nsc_stage45_mir_exceptional_cfg_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_mir_exceptional_cfg_tests)
    add_test(NAME nsc.stage45.mir-exceptional-cfg COMMAND nsc_stage45_mir_exceptional_cfg_tests)

    add_executable(nsc_stage45_native_exception_runtime_tests tests/unit/Stage45NativeExceptionRuntimeTests.cpp)
    target_link_libraries(nsc_stage45_native_exception_runtime_tests PRIVATE nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_native_exception_runtime_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_native_exception_runtime_tests)
    add_test(NAME nsc.stage45.native-exception-runtime COMMAND nsc_stage45_native_exception_runtime_tests)

    add_executable(nsc_stage45_llvm_win64_eh_basic_tests tests/unit/Stage45LlvmWin64EhBasicTests.cpp)
    target_link_libraries(nsc_stage45_llvm_win64_eh_basic_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_llvm_win64_eh_basic_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_llvm_win64_eh_basic_tests)
    add_test(NAME nsc.stage45.llvm-win64-eh-basic COMMAND nsc_stage45_llvm_win64_eh_basic_tests)

    add_executable(nsc_stage45_llvm_cleanup_funclet_tests tests/unit/Stage45LlvmCleanupFuncletTests.cpp)
    target_link_libraries(nsc_stage45_llvm_cleanup_funclet_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_llvm_cleanup_funclet_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_llvm_cleanup_funclet_tests)
    add_test(NAME nsc.stage45.llvm-cleanup-funclets COMMAND nsc_stage45_llvm_cleanup_funclet_tests)

    add_executable(nsc_stage45_typed_catch_rtti_tests tests/unit/Stage45TypedCatchRttiTests.cpp)
    target_link_libraries(nsc_stage45_typed_catch_rtti_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_typed_catch_rtti_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_typed_catch_rtti_tests)
    add_test(NAME nsc.stage45.typed-catch-rtti COMMAND nsc_stage45_typed_catch_rtti_tests)

    add_executable(nsc_stage45_linker_pe_eh_tests tests/unit/Stage45LinkerPeEhTests.cpp)
    target_link_libraries(nsc_stage45_linker_pe_eh_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_linker_pe_eh_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_linker_pe_eh_tests)
    add_test(NAME nsc.stage45.linker-pe-eh COMMAND nsc_stage45_linker_pe_eh_tests)

    add_executable(nsc_main_arguments_entry_fixture tests/unit/MainArgumentsEntryFixture.cpp)
    target_link_libraries(nsc_main_arguments_entry_fixture PRIVATE nsc_runtime nsc_llvm nsc_target)
    target_compile_features(nsc_main_arguments_entry_fixture PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_main_arguments_entry_fixture)
    add_test(NAME nsc.driver.main-arguments-allocation-cleanup
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/main_arguments_allocation_cleanup.py"
            $<TARGET_FILE:nsc_main_arguments_entry_fixture>)

    # Bug B-001 fix regression suite (EH+RAII reuse-after-catch SIGSEGV/access-violation) --
    # see Stage45_10EhRaiiReuseAfterCatchTests.cpp's own header comment for the full root cause.
    add_executable(nsc_stage45_10_eh_raii_reuse_after_catch_tests tests/unit/Stage45_10EhRaiiReuseAfterCatchTests.cpp)
    target_link_libraries(nsc_stage45_10_eh_raii_reuse_after_catch_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_10_eh_raii_reuse_after_catch_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_10_eh_raii_reuse_after_catch_tests)
    add_test(NAME nsc.stage45-10.eh-raii-reuse-after-catch COMMAND nsc_stage45_10_eh_raii_reuse_after_catch_tests)

    # Cleanup EXECUTION suite -- every scope-exit obligation on an exceptional path (`finally`,
    # `using`/Dispose, `owned` parameter, `raii`, rethrow) verified by RUNNING a real PE and
    # COUNTING how many times each cleanup body actually ran, at -O0 and -O2. Exists because an
    # audit found only 27 of 112 unit-test files execute anything; see this file's own header for
    # which shape-only assertions elsewhere it supplies the missing half of.
    add_executable(nsc_stage45_11_eh_cleanup_execution_tests tests/unit/Stage45_11EhCleanupExecutionTests.cpp)
    target_link_libraries(nsc_stage45_11_eh_cleanup_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage45_11_eh_cleanup_execution_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage45_11_eh_cleanup_execution_tests)
    add_test(NAME nsc.stage45-11.eh-cleanup-execution COMMAND nsc_stage45_11_eh_cleanup_execution_tests)

    # Main-fixes item 1 (doc 19): a catch body that leaves by an exception (rethrow, new throw, throwing
    # call) destroys the enclosing locals once and in order, frame and heap, at -O0 and -O2. Runs the
    # executables natively on Windows. Guards the WinEHPrepare workaround in
    # src/LLVM/Internal/WinEhCatchSwitchPhiLegalization.cpp.
    add_executable(nsc_wineh_catch_exit_cleanup_tests tests/unit/WinEhCatchExitCleanupTests.cpp)
    target_link_libraries(nsc_wineh_catch_exit_cleanup_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_wineh_catch_exit_cleanup_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_wineh_catch_exit_cleanup_tests)
    add_test(NAME nsc.main-fixes.wineh-catch-exit-cleanup COMMAND nsc_wineh_catch_exit_cleanup_tests)

    # Bloque 1 (Ownership soundness) -- ownership EXECUTION suite. Verifies every ownership
    # obligation by RUNNING a real PE and COUNTING destructions at -O0 and -O2, plus the negative
    # half (programs that must be rejected). Exists because Stage 50's ownership work was covered
    # exclusively by IR-shape assertions, which cannot tell whether an owner is ever destroyed;
    # probing by execution found four shipping defects. See the file's own header.
    add_executable(nsc_stage50_11_ownership_execution_tests tests/unit/Stage50_11OwnershipExecutionTests.cpp)
    target_link_libraries(nsc_stage50_11_ownership_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_11_ownership_execution_tests PRIVATE cxx_std_20)
    # Bloque 1 owning-slot closure: the owned-string overwrite scenario references the real
    # NativeSharp.Core project (String.Copy is the owned-returning allocation a string slot needs
    # once literals -- constant globals -- are rejected as owning-store RHS).
    target_compile_definitions(nsc_stage50_11_ownership_execution_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage50_11_ownership_execution_tests)
    add_test(NAME nsc.stage50-11.ownership-execution COMMAND nsc_stage50_11_ownership_execution_tests)

    # Stage 40.2 -- Win64 aggregate ABI (indirect struct passing/sret), verified by real
    # execution under Wine at -O0 and -O2. Ground truth: clang for x86_64-pc-windows-msvc.
    add_executable(nsc_stage40_2_aggregate_abi_execution_tests tests/unit/Stage40_2AggregateAbiExecutionTests.cpp)
    target_link_libraries(nsc_stage40_2_aggregate_abi_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage40_2_aggregate_abi_execution_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage40_2_aggregate_abi_execution_tests)
    add_test(NAME nsc.stage40-2.aggregate-abi-execution COMMAND nsc_stage40_2_aggregate_abi_execution_tests)

    # Entrega 228 -- primera familia SIMD publica, inspeccionada en LLVM a O0.
    add_executable(nsc_stage68_simd_tests tests/unit/Stage68SimdTests.cpp)
    target_link_libraries(nsc_stage68_simd_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage68_simd_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage68_simd_tests)
    add_test(NAME nsc.stage68.simd COMMAND nsc_stage68_simd_tests)

    # Stage 55.x -- Interop Foundation: generic FFI imports (dynamic + static-resolved),
    # --link-lib, OOP-pipeline pointers, extern C delegate creation, and the cross-host
    # certification (clang MSVC-ABI host exchanging structs with and calling back into a
    # NativeSharp static library, executing under Wine).
    add_executable(nsc_stage55x_interop_foundation_tests tests/unit/Stage55XInteropFoundationTests.cpp)
    target_link_libraries(nsc_stage55x_interop_foundation_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage55x_interop_foundation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage55x_interop_foundation_tests)
    add_test(NAME nsc.stage55x.interop-foundation COMMAND nsc_stage55x_interop_foundation_tests)

    # Stage 56 / C1 "Interop completion" -- the three gaps Stage 55.x left named in the compiler
    # roadmap: the function-pointer round trip (nint/void* <-> extern C function pointer, function
    # pointer returns, explicit reinterpretation between foreign signatures), import identity as
    # the triple (library, symbol, signature), and the callback exception boundary. Needs
    # NSC_SOURCE_DIR because it also compiles the tests/interop_contract/ fixtures from the source
    # tree, not only its own inline sources.
    add_executable(nsc_stage56_c1_interop_completion_tests tests/unit/Stage56C1InteropCompletionTests.cpp)
    target_link_libraries(nsc_stage56_c1_interop_completion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_c1_interop_completion_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_c1_interop_completion_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_c1_interop_completion_tests)
    add_test(NAME nsc.stage56.c1-interop-completion COMMAND nsc_stage56_c1_interop_completion_tests)

    # Stage 56 / C2-C3-C4 "Language completion" -- C aggregate completeness (fixed arrays, union,
    # pack/align/explicit offsets), FFI aliases, and ref/out/in. Needs NSC_SOURCE_DIR: besides its
    # own inline sources it compiles the tests/interop_contract/ fixtures and the packaged example
    # straight out of the source tree, and it drives clang over the generated host header so an
    # independent toolchain certifies every layout number.
    add_executable(nsc_stage56_c2c4_language_completion_tests tests/unit/Stage56C2C4LanguageCompletionTests.cpp)
    target_link_libraries(nsc_stage56_c2c4_language_completion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_c2c4_language_completion_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_c2c4_language_completion_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_c2c4_language_completion_tests)
    add_test(NAME nsc.stage56.c2c4-language-completion COMMAND nsc_stage56_c2c4_language_completion_tests)

    # Stage 56 / C6 "Struct members" -- constructors, properties, indexers and operators on
    # structs, plus the two members that stay refused (destructors and virtual) with diagnostics
    # that say why. Needs NSC_SOURCE_DIR: it compiles the tests/interop_contract/ math fixture and
    # the packaged example from the source tree, and drives clang over the generated host header
    # to certify that none of these members changed the struct's layout or ABI.
    add_executable(nsc_stage56_c6_struct_members_tests tests/unit/Stage56C6StructMembersTests.cpp)
    target_link_libraries(nsc_stage56_c6_struct_members_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_c6_struct_members_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_c6_struct_members_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_c6_struct_members_tests)
    add_test(NAME nsc.stage56.c6-struct-members COMMAND nsc_stage56_c6_struct_members_tests)

    # Stage 56 / C7 -- definite assignment and the aggregate initializer. Closes the largest
    # silent-wrong-answer hole the language had (a local declared without an initializer used to
    # be an alloca and nothing else) with two halves: defined zero storage in the backend, and a
    # path-sensitive MUST-analysis in the front end. Checks IR shape, real executables at -O0 and
    # -O2, the exact set of programs the analysis rejects, and -- twice -- that -O2 folds the whole
    # body to a constant return, which is what proves the defaulting stores cost nothing.
    add_executable(nsc_stage56_c7_definite_assignment_tests tests/unit/Stage56C7DefiniteAssignmentTests.cpp)
    target_link_libraries(nsc_stage56_c7_definite_assignment_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_c7_definite_assignment_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_c7_definite_assignment_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_c7_definite_assignment_tests)
    add_test(NAME nsc.stage56.c7-definite-assignment COMMAND nsc_stage56_c7_definite_assignment_tests)

    # Stage 56 / C8 -- the type root. NativeSharp.Core.Object as the real base of every class
    # (ToString/Equals/GetHashCode, virtual, with the runtime type name carried in the class
    # descriptor), the same three synthesized for structs and resolved statically, and NO boxing
    # anywhere. Checks IR shape, real executables, the -O2 fold of the struct half, the exact set
    # of programs the design refuses, and that a project without the root in view is untouched.
    add_executable(nsc_stage56_c8_type_root_tests tests/unit/Stage56C8TypeRootTests.cpp)
    target_link_libraries(nsc_stage56_c8_type_root_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_c8_type_root_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_c8_type_root_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_c8_type_root_tests)
    add_test(NAME nsc.stage56.c8-type-root COMMAND nsc_stage56_c8_type_root_tests)

    add_executable(nsc_stage56_bugfix_tests tests/unit/Stage56BugFixTests.cpp)
    target_link_libraries(nsc_stage56_bugfix_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage56_bugfix_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage56_bugfix_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage56_bugfix_tests)
    add_test(NAME nsc.stage56.bugfix COMMAND nsc_stage56_bugfix_tests)

    add_executable(nsc_stage57_language_tests tests/unit/Stage57LanguageTests.cpp)
    target_link_libraries(nsc_stage57_language_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage57_language_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage57_language_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage57_language_tests)
    add_test(NAME nsc.stage57.language COMMAND nsc_stage57_language_tests)

    # Stage 60 / 1.0-E7 -- normative language contract. This does not pretend that prose proves
    # semantics. It verifies the traceability property E7 adds: every normative clause has one
    # implementation location and one executable evidence location, every referenced file exists,
    # the identifiers are unique in both directions, and the installed specification is wired into
    # the package. The existing focused suites remain the semantic evidence named by the map.
    add_executable(nsc_stage60_language_contract_tests tests/unit/Stage60LanguageContractTests.cpp)
    target_compile_features(nsc_stage60_language_contract_tests PRIVATE cxx_std_20)
    target_include_directories(nsc_stage60_language_contract_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_definitions(nsc_stage60_language_contract_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage60_language_contract_tests)
    add_test(NAME nsc.stage60.language-contract COMMAND nsc_stage60_language_contract_tests)

    # Stage 61 / 1.0-E8 -- compiler hardening. Exercises the diagnostic budget, executable crash
    # boundary, the loaded LLVM 23.x gate, its public inspection command, and the traceability of
    # the compiler contract. This suite links the real driver and LLVM runtime on purpose.
    add_executable(nsc_stage61_compiler_hardening_tests tests/unit/Stage61CompilerHardeningTests.cpp)
    target_link_libraries(
        nsc_stage61_compiler_hardening_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage61_compiler_hardening_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_stage61_compiler_hardening_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage61_compiler_hardening_tests)
    add_test(NAME nsc.stage61.compiler-hardening COMMAND nsc_stage61_compiler_hardening_tests)

    # Stage 62 / 1.0-E9 -- contrato reproducible del toolchain. Prueba el formato canonico, su
    # escritura e instalacion, el verificador estricto y las tres superficies publicas del driver.
    add_executable(nsc_stage62_toolchain_contract_tests tests/unit/Stage62ToolchainContractTests.cpp)
    target_link_libraries(
        nsc_stage62_toolchain_contract_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage62_toolchain_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_stage62_toolchain_contract_tests
        PRIVATE
            NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            NSC_TOOLCHAIN_CONTRACT_PATH="${NSC_TOOLCHAIN_CONTRACT}")
    add_dependencies(nsc_stage62_toolchain_contract_tests nsc)
    nsc_enable_warnings(nsc_stage62_toolchain_contract_tests)
    add_test(NAME nsc.stage62.toolchain-contract COMMAND nsc_stage62_toolchain_contract_tests)

    # Stage 63 / 1.0-E9 -- la instalacion se valida como producto completo. Los casos negativos
    # prueban cada familia del layout y el comando publico que ejecuta CMake al final del install.
    add_executable(nsc_stage63_installation_verifier_tests tests/unit/Stage63InstallationVerifierTests.cpp)
    target_link_libraries(
        nsc_stage63_installation_verifier_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage63_installation_verifier_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_stage63_installation_verifier_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage63_installation_verifier_tests)
    add_test(NAME nsc.stage63.installation-verifier COMMAND nsc_stage63_installation_verifier_tests)

    # Stage 64 / 1.0-E9 -- inventario criptografico de la instalacion. Comparte la autoridad
    # SHA-256 usada por NSMETA, prueba el formato determinista y demuestra rechazo de bytes
    # alterados, archivos faltantes, residuos inesperados y entradas malformadas.
    add_executable(
        nsc_stage64_installation_manifest_tests
        tests/unit/Stage64InstallationManifestTests.cpp)
    target_link_libraries(
        nsc_stage64_installation_manifest_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage64_installation_manifest_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_stage64_installation_manifest_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage64_installation_manifest_tests)
    add_test(
        NAME nsc.stage64.installation-manifest
        COMMAND nsc_stage64_installation_manifest_tests)

    # Stage 66 / megaentrega unica E9+E10. Stage 65 queda absorbido en esta fotografia final:
    # compara dos instalaciones, produce planes autenticados de actualizacion/retiro y congela
    # la politica de compatibilidad publica en un artefacto instalado y verificable.
    add_executable(
        nsc_stage66_e9_e10_release_contract_tests
        tests/unit/Stage66E9E10ReleaseContractTests.cpp)
    target_link_libraries(
        nsc_stage66_e9_e10_release_contract_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(
        nsc_stage66_e9_e10_release_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_stage66_e9_e10_release_contract_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage66_e9_e10_release_contract_tests)
    add_test(
        NAME nsc.stage66.e9-e10-release-contract
        COMMAND nsc_stage66_e9_e10_release_contract_tests)

    # Delivery 234 -- a canonical 1.x contract snapshot makes every future 2.0
    # break explicit and machine-checkable before implementation or promotion.
    add_executable(
        nsc_stage69_migration_baseline_tests
        tests/unit/Stage69MigrationBaselineTests.cpp)
    target_link_libraries(
        nsc_stage69_migration_baseline_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage69_migration_baseline_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage69_migration_baseline_tests)
    add_test(
        NAME nsc.stage69.migration-baseline
        COMMAND nsc_stage69_migration_baseline_tests)

    # ---------------------------------------------------------------------------------------
    # Milestone CC1 -- Compiler Correctness & Semantic Consolidation.
    # Ver MILESTONE_1_TASKS.md para el registro de defectos y el estado de cada tarea.
    # ---------------------------------------------------------------------------------------

    # CC1-000/CC1-001: identidad del build. Solo necesita el header generado, sin frontend.
    nsc_add_unit_test(
        nsc_cc1_build_identity_tests
        tests/unit/Cc1BuildIdentityTests.cpp
        nsc.version.identity)
    target_link_libraries(nsc_cc1_build_identity_tests PRIVATE nsc_driver)

    # CC1-102/CC1-103/CC1-104: el evaluador entero tipado compartido. Unit test puro.
    nsc_add_unit_test(
        nsc_cc1_integer_evaluator_tests
        tests/unit/Cc1IntegerEvaluatorTests.cpp
        nsc.cc1.integer-evaluator)

    # CC1-002: la suite de fixtures del milestone -- positivas de ejecucion y negativas de
    # diagnostico. Necesita el driver completo porque compila y enlaza proyectos reales.
    add_executable(nsc_cc1_correctness_tests tests/unit/Cc1CorrectnessTests.cpp)
    target_link_libraries(nsc_cc1_correctness_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_cc1_correctness_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_cc1_correctness_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_cc1_correctness_tests)

    # UNA PRUEBA DE ctest POR FIXTURE -- 2026-09-03.
    #
    # POR QUE. En la corrida del 2026-09-03, `ctest -j 16` tardo 274.47 s de reloj y esta suite
    # tardo 273.97 s de esos: el reloj de ctest ERA esta prueba, con las otras quince CPU paradas.
    # Compilaba y ejecutaba treinta y seis fixtures EN SERIE dentro de un solo proceso. Repartidas,
    # el techo pasa a ser la siguiente prueba mas lenta (nsc.stage56.c8-type-root, 90.8 s).
    #
    # Y el segundo motivo, que no es velocidad: un rojo decia `nsc.cc1.correctness` y habia que
    # abrir el log para saber QUE fixture fallo. Ahora lo dice el nombre de la prueba.
    #
    # LA LISTA SE LEE DEL PROPIO .cpp, no se escribe aqui. Escribirla seria la quinta copia de una
    # lista en este proyecto, y las cuatro anteriores costaron un documento cada una: la tabla de
    # imports (docs 102/103), las tablas de enteros (112), las cadenas del HIR (106) y las dos
    # tablas de casos (115). Anadir una fixture sigue siendo UNA linea, en el .cpp, como siempre.
    #
    # DOS FORMAS DE QUEDARSE OBSOLETA, Y LAS DOS ESTAN CERRADAS ABAJO:
    #
    #   1. La lista se lee en tiempo de CONFIGURE. Sin declarar el .cpp como dependencia del
    #      configure, anadir una fixture y compilar NO registraria su prueba -- la corrida saldria
    #      verde midiendo una fixture menos, que es la peor forma de fallar que tiene una suite.
    #      CMAKE_CONFIGURE_DEPENDS lo arregla: tocar el fichero vuelve a correr el configure.
    #   2. El umbral era `LESS 30`, un numero escrito a mano cuando habia treinta y seis fixtures.
    #      Un suelo fijo ENVEJECE: con treinta y ocho en el arbol, un regex roto que reconociera
    #      treinta y una pasaria el guardia y se perderian siete sin decir nada.
    #
    # EL GUARDIA COMPARA CONTRA EL DIRECTORIO, que es la unica fuente de verdad que no se puede
    # olvidar de actualizar: TODA carpeta de tests/cc1 con un .nsproj tiene que tener su prueba
    # registrada. Esto no envejece, y ademas caza el fallo que de verdad ocurrio dos veces el
    # 2026-09-03 -- una fixture escrita y nunca inscrita (c37), que no es un regex roto sino un
    # olvido, y que un suelo numerico no habria detectado jamas.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/Cc1CorrectnessTests.cpp")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/Cc1CorrectnessTests.cpp" _cc1_source)
    string(REGEX MATCHALL "checkFixture\\([^;]*;" _cc1_calls "${_cc1_source}")
    set(_cc1_labels "")
    foreach(_cc1_call IN LISTS _cc1_calls)
        if(_cc1_call MATCHES "\"(cc1-[a-z0-9-]+)\"")
            list(APPEND _cc1_labels "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _cc1_labels)
    list(LENGTH _cc1_labels _cc1_count)

    # `c38_enum_ancho/c38_enum_ancho.nsproj` -> `cc1-c38-enum-ancho`.
    #
    # CONFIGURE_DEPENDS NO ES OPCIONAL AQUI. Un `file(GLOB)` normal se evalua UNA VEZ, en el
    # configure, y despues nada vuelve a mirar el directorio: crear una fixture nueva no despertaria
    # al guardia hasta que otra cosa provocara un reconfigure. O sea que el guardia escrito para
    # cazar "una fixture escrita y nunca inscrita" no habria visto precisamente el caso recien
    # escrito -- que es el unico momento en que ese olvido ocurre. Con CONFIGURE_DEPENDS, cmake
    # comprueba el glob en cada build y vuelve a configurar si cambio.
    file(GLOB _cc1_projects CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/cc1/*/*.nsproj")
    set(_cc1_missing "")
    set(_cc1_fixture_count 0)
    foreach(_cc1_project IN LISTS _cc1_projects)
        get_filename_component(_cc1_dir "${_cc1_project}" DIRECTORY)
        get_filename_component(_cc1_dir "${_cc1_dir}" NAME)
        string(REPLACE "_" "-" _cc1_dir "${_cc1_dir}")
        math(EXPR _cc1_fixture_count "${_cc1_fixture_count} + 1")
        if(NOT "cc1-${_cc1_dir}" IN_LIST _cc1_labels)
            list(APPEND _cc1_missing "cc1-${_cc1_dir}")
        endif()
    endforeach()
    if(_cc1_missing)
        message(FATAL_ERROR
            "tests/cc1 tiene fixtures que Cc1CorrectnessTests.cpp no registra: ${_cc1_missing}. "
            "Una fixture escrita y no inscrita no mide nada, y la corrida sale verde igual")
    endif()
    if(_cc1_count LESS _cc1_fixture_count)
        # Si el regex deja de encontrar las llamadas --porque alguien cambio la forma de
        # checkFixture-- esto NO puede quedarse en silencio registrando tres pruebas: seria una
        # corrida verde que mide una decima parte. Se para el configure.
        message(FATAL_ERROR
            "Cc1CorrectnessTests.cpp: solo se reconocieron ${_cc1_count} etiquetas para "
            "${_cc1_fixture_count} fixtures en el arbol; el patron de checkFixture cambio y esta "
            "lista dejaria de medir el corpus entero")
    endif()
    foreach(_cc1_label IN LISTS _cc1_labels)
        add_test(NAME nsc.cc1.correctness.${_cc1_label}
                 COMMAND nsc_cc1_correctness_tests ${_cc1_label})
    endforeach()
    # Y las comprobaciones de IR, que no compilan fixtures del arbol.
    add_test(NAME nsc.cc1.correctness COMMAND nsc_cc1_correctness_tests --rest)

    # NSC-NEW-002 -- 2026-11-14. These tests run the Driver linked into nsc_cc1_correctness_tests,
    # not nsc.exe, and ctest does not build. After `--target nsc` the compiler libraries were new
    # and the test executable was from 2026-11-08: 52 of 71 fixtures failed with diagnostics the
    # current compiler no longer emits. Their names are built in a loop, so the scan at the end of
    # this file cannot see them; they require the guard of their executable here.
    foreach(_cc1_label IN LISTS _cc1_labels)
        set_property(TEST nsc.cc1.correctness.${_cc1_label} APPEND PROPERTY
                     FIXTURES_REQUIRED nsc_binary_current_nsc_cc1_correctness_tests)
    endforeach()
    set_property(TEST nsc.cc1.correctness APPEND PROPERTY
                 FIXTURES_REQUIRED nsc_binary_current_nsc_cc1_correctness_tests)

    add_executable(nsc_stage46_native_libraries_tests tests/unit/Stage46NativeLibrariesTests.cpp)
    target_link_libraries(nsc_stage46_native_libraries_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage46_native_libraries_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage46_native_libraries_tests PRIVATE
        NSC_TEST_NSC_EXECUTABLE="${NSC_TEST_COMPILER}")
    nsc_enable_warnings(nsc_stage46_native_libraries_tests)
    add_test(NAME nsc.stage46.native-libraries COMMAND nsc_stage46_native_libraries_tests)

    add_executable(nsc_stage48_2_external_template_type_qualification_tests
        tests/unit/Stage48_2ExternalTemplateTypeQualificationTests.cpp)
    target_link_libraries(nsc_stage48_2_external_template_type_qualification_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_2_external_template_type_qualification_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage48_2_external_template_type_qualification_tests)
    add_test(
        NAME nsc.stage48-2.external-template-type-qualification
        COMMAND nsc_stage48_2_external_template_type_qualification_tests)

    add_executable(nsc_stage48_2_cross_module_callable_identity_tests
        tests/unit/Stage48_2CrossModuleCallableIdentityTests.cpp)
    target_link_libraries(nsc_stage48_2_cross_module_callable_identity_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_2_cross_module_callable_identity_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage48_2_cross_module_callable_identity_tests)
    add_test(
        NAME nsc.stage48-2.cross-module-callable-identity
        COMMAND nsc_stage48_2_cross_module_callable_identity_tests)

    add_executable(nsc_stage46_1_dll_cross_linker_matrix_tests
        tests/unit/Stage46_1DllCrossLinkerMatrixTests.cpp)
    target_link_libraries(nsc_stage46_1_dll_cross_linker_matrix_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage46_1_dll_cross_linker_matrix_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage46_1_dll_cross_linker_matrix_tests)
    add_test(NAME nsc.stage46-1.dll-cross-linker-matrix
        COMMAND nsc_stage46_1_dll_cross_linker_matrix_tests)

    # Host-contract tests launch the GNU-style Clang drivers, not the clang-cl driver used to
    # build nsc itself. Resolve them at configure time so the hermetic baseline can clear PATH
    # without turning ABI tests into environment-dependent command-name lookups.
    find_program(NSC_TEST_CLANG_EXECUTABLE
        NAMES clang clang.exe
        HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin"
        REQUIRED)
    find_program(NSC_TEST_CLANGXX_EXECUTABLE
        NAMES clang++ clang++.exe
        HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin"
        REQUIRED)

    add_executable(nsc_stage47_host_c_abi_tests tests/unit/Stage47HostCAbiTests.cpp)
    target_link_libraries(nsc_stage47_host_c_abi_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage47_host_c_abi_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage47_host_c_abi_tests PRIVATE
        NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}"
        NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
    nsc_enable_warnings(nsc_stage47_host_c_abi_tests)
    add_test(NAME nsc.stage47.host-c-abi COMMAND nsc_stage47_host_c_abi_tests)

    add_executable(nsc_stage48_1_c_header_tests tests/unit/Stage48_1CHeaderGeneratorTests.cpp)
    target_link_libraries(nsc_stage48_1_c_header_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_1_c_header_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage48_1_c_header_tests PRIVATE
        NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}"
        NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
    nsc_enable_warnings(nsc_stage48_1_c_header_tests)
    add_test(NAME nsc.stage48_1.c-header COMMAND nsc_stage48_1_c_header_tests)

    add_executable(nsc_stage48_2_library_metadata_tests tests/unit/Stage48_2LibraryMetadataTests.cpp)
    target_link_libraries(nsc_stage48_2_library_metadata_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_2_library_metadata_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage48_2_library_metadata_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage48_2_library_metadata_tests)
    add_test(NAME nsc.stage48_2.library-metadata COMMAND nsc_stage48_2_library_metadata_tests)
    set_tests_properties(nsc.stage48_2.library-metadata PROPERTIES
        ENVIRONMENT "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}")

    add_executable(
        nsc_library_metadata_header_tolerance_tests
        tests/unit/LibraryMetadataHeaderToleranceTests.cpp)
    target_link_libraries(
        nsc_library_metadata_header_tolerance_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_library_metadata_header_tolerance_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_library_metadata_header_tolerance_tests)
    add_test(
        NAME nsc.library-metadata-header-tolerance
        COMMAND nsc_library_metadata_header_tolerance_tests)

    add_executable(nsc_library_metadata_merger_tests tests/unit/LibraryMetadataMergerTests.cpp)
    target_link_libraries(nsc_library_metadata_merger_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_library_metadata_merger_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_library_metadata_merger_tests)
    add_test(NAME nsc.library-metadata-merger COMMAND nsc_library_metadata_merger_tests)

    add_executable(nsc_stage48_3_c_host_tests tests/unit/Stage48_3CHostIntegrationTests.cpp)
    target_link_libraries(nsc_stage48_3_c_host_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_3_c_host_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage48_3_c_host_tests PRIVATE
        NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}")
    nsc_enable_warnings(nsc_stage48_3_c_host_tests)
    add_test(NAME nsc.stage48_3.c-host COMMAND nsc_stage48_3_c_host_tests)

    add_executable(nsc_stage48_4_cpp_host_tests tests/unit/Stage48_4CppHostIntegrationTests.cpp)
    target_link_libraries(nsc_stage48_4_cpp_host_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage48_4_cpp_host_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage48_4_cpp_host_tests PRIVATE
        NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
    nsc_enable_warnings(nsc_stage48_4_cpp_host_tests)
    add_test(NAME nsc.stage48_4.cpp-host COMMAND nsc_stage48_4_cpp_host_tests)

    add_executable(nsc_stage49_raii_move_tests tests/unit/Stage49RaiiMoveSemanticsTests.cpp)
    target_link_libraries(nsc_stage49_raii_move_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage49_raii_move_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage49_raii_move_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage49_raii_move_tests)
    add_test(NAME nsc.stage49.raii-move COMMAND nsc_stage49_raii_move_tests)

    add_executable(nsc_async_yield_ownership_binding_tests tests/unit/AsyncYieldOwnershipBindingTests.cpp)
    target_link_libraries(nsc_async_yield_ownership_binding_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_async_yield_ownership_binding_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_async_yield_ownership_binding_tests)
    add_test(NAME nsc.compiler.async-yield-ownership-binding COMMAND nsc_async_yield_ownership_binding_tests)
    set_tests_properties(nsc.compiler.async-yield-ownership-binding PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(nsc_async_yield_cross_process_cache_tests tests/unit/AsyncYieldCrossProcessCacheTests.cpp)
    target_link_libraries(nsc_async_yield_cross_process_cache_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_async_yield_cross_process_cache_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_async_yield_cross_process_cache_tests)

    add_executable(nsc_stage50_1_ownership_syntax_tests tests/unit/Stage50_1OwnershipSyntaxTests.cpp)
    target_link_libraries(nsc_stage50_1_ownership_syntax_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_1_ownership_syntax_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_1_ownership_syntax_tests)
    add_test(NAME nsc.stage50_1.ownership-syntax COMMAND nsc_stage50_1_ownership_syntax_tests)

    add_executable(nsc_stage50_2_ownership_type_system_tests tests/unit/Stage50_2OwnershipTypeSystemTests.cpp)
    target_link_libraries(nsc_stage50_2_ownership_type_system_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_2_ownership_type_system_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_2_ownership_type_system_tests)
    add_test(NAME nsc.stage50_2.ownership-type-system COMMAND nsc_stage50_2_ownership_type_system_tests)

    add_executable(nsc_stage50_3_owned_parameters_returns_tests tests/unit/Stage50_3OwnedParametersReturnsTests.cpp)
    target_link_libraries(nsc_stage50_3_owned_parameters_returns_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_3_owned_parameters_returns_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_3_owned_parameters_returns_tests)
    add_test(NAME nsc.stage50_3.owned-parameters-returns COMMAND nsc_stage50_3_owned_parameters_returns_tests)

    add_executable(nsc_stage50_4_borrowed_parameters_tests tests/unit/Stage50_4BorrowedParametersTests.cpp)
    target_link_libraries(nsc_stage50_4_borrowed_parameters_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_4_borrowed_parameters_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_4_borrowed_parameters_tests)
    add_test(NAME nsc.stage50_4.borrowed-parameters COMMAND nsc_stage50_4_borrowed_parameters_tests)

    add_executable(nsc_stage50_5_local_borrows_lifetimes_tests tests/unit/Stage50_5LocalBorrowsLifetimesTests.cpp)
    target_link_libraries(nsc_stage50_5_local_borrows_lifetimes_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_5_local_borrows_lifetimes_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_5_local_borrows_lifetimes_tests)
    add_test(NAME nsc.stage50_5.local-borrows-lifetimes COMMAND nsc_stage50_5_local_borrows_lifetimes_tests)

    add_executable(nsc_stage50_6_ownership_control_flow_tests tests/unit/Stage50_6OwnershipControlFlowTests.cpp)
    target_link_libraries(nsc_stage50_6_ownership_control_flow_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_6_ownership_control_flow_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_6_ownership_control_flow_tests)
    add_test(NAME nsc.stage50_6.ownership-control-flow COMMAND nsc_stage50_6_ownership_control_flow_tests)

    add_executable(nsc_stage50_7_borrow_escape_analysis_tests tests/unit/Stage50_7BorrowEscapeAnalysisTests.cpp)
    target_link_libraries(nsc_stage50_7_borrow_escape_analysis_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
    target_compile_features(nsc_stage50_7_borrow_escape_analysis_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_7_borrow_escape_analysis_tests)
    add_test(NAME nsc.stage50_7.borrow-escape-analysis COMMAND nsc_stage50_7_borrow_escape_analysis_tests)

    # Bloque 3 / SHR-013 -- "vistas y tiempo de vida". Es el hermano del 50.7 de arriba y va
    # pegado a el a proposito: los dos miden la MISMA propiedad --que nada prestado sobreviva a su
    # origen-- por dos caminos distintos. Alli el prestamo lo dice el calificativo `borrowed`
    # sobre un tipo por referencia; aqui lo dice el TIPO de un valor por valor, que es justo lo
    # que la comprobacion de 50.7 no podia ver.
    add_executable(nsc_stage58_view_lifetimes_tests tests/unit/Stage58ViewLifetimesTests.cpp)
    target_link_libraries(nsc_stage58_view_lifetimes_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage58_view_lifetimes_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage58_view_lifetimes_tests)
    add_test(NAME nsc.stage58.view-lifetimes COMMAND nsc_stage58_view_lifetimes_tests)
    add_test(NAME nsc.compiler.view-receiver-lifetime
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
    add_test(NAME nsc.compiler.borrowed-field-return
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_field_return.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
    add_test(NAME nsc.sdk.atomic-shared-counts
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_reference_counts.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.sdk.shared-object-destroy
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_object_destroy.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns")
    add_test(NAME nsc.sdk.shared-control-storage
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_control_storage.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.compiler.shared-value-view-lifetime
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_value_view_lifetime.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.value-receiver-view-escape
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_receiver_view_escape.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.default-receiver-view-escape
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/default_receiver_view_escape.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.borrowed-view-class-result
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_view_class_result.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
    add_test(NAME nsc.compiler.binary-view-ref-out
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_view_ref_out.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.binary-view-ref-out PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.thread-safety-nested-fields
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/thread_safety_nested_fields.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.shared-local-control
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_control.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
    add_test(NAME nsc.compiler.readonly-pattern-loan
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/readonly_pattern_loan.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.borrowed-tuple-capture-boundary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_tuple_capture_boundary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.borrowed-tuple-capture-boundary PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.borrowed-call-owner-return
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_call_owner_return.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.borrowed-call-owner-return PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.borrowed-lambda-owned-view
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_lambda_owned_view.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.borrowed-lambda-owned-view PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.borrowed-lambda-delegate-ref-out
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_lambda_delegate_ref_out.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.borrowed-lambda-delegate-ref-out PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.lambda-move-capture-reuse
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lambda_move_capture_reuse.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.lambda-move-capture-reuse PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.lambda-delegate-delete-view
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lambda_delegate_delete_view.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.lambda-delegate-delete-view PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.fnonce-shared-environment
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_shared_environment.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.fnonce-direct-parameter
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_direct_parameter.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.fnonce-conditional-call
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_conditional_call.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.fnonce-conditional-distinct
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_conditional_distinct.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.fnonce-ref-replacement
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_ref_replacement.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.fnonce-namespace-parameter
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_namespace_parameter.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.namespace-lambda-capture
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_lambda_capture.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.namespace-lambda-codeview
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_lambda_debug_metadata.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.namespace-lambda-codeview PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.readonly-borrowed-array
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/readonly_borrowed_array.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
    add_test(NAME nsc.sdk.shared-atomic-upgrade-race
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_upgrade_race.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.sdk.shared-local-reentrant-weak-count
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_reentrant_weak_count.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns")
    add_test(NAME nsc.sdk.shared-atomic-reentrant-weak-count
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_reentrant_weak_count.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
    add_test(NAME nsc.compiler.async-generator-parameter-address
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_parameter_address.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.async-example88-deferred-cancel
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_example88_deferred_cancel.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-example88-deferred-cancel PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.tuple-value-drop
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_value_drop.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.simd-mask-report-original
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/simd_mask_report_original.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.simd-mask-report-original PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.shared-static-semantics
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_semantics.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.shared-static-producer-lifetime
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_producer_lifetime.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.shared-static-producer-lifetime PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-destructor-weak-binary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_binary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-destructor-weak-binary PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-owned-field-destructor-binary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_owned_field_destructor_binary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-owned-field-destructor-binary PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-dispatch-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_dispatch_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-dispatch-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-coalescing-field-result
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_field_result.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-coalescing-field-result PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-coalescing-store-result
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_store_result.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-coalescing-store-result PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-coalescing-store-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_store_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-coalescing-store-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-coalescing-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-coalescing-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-conditional-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_conditional_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-conditional-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-binary-accessors
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_accessors.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-binary-accessors PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-getter-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_getter_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-getter-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-publication-emission
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_publication_emission.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-publication-emission PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-binary-argument
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_argument.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-binary-argument PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-receiver-binary-instance
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_instance.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-receiver-binary-instance PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.precompiled-new-constraint-visibility
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/precompiled_new_constraint_visibility.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.precompiled-new-constraint-visibility PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.sdk.shared-destructor-weak-cleanup
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_cleanup.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
    add_test(NAME nsc.sdk.shared-destructor-weak-cleanup-asan
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_cleanup.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
    set_tests_properties(nsc.sdk.shared-destructor-weak-cleanup-asan PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT "NSC_SHARED_CLEANUP_ASAN=1")
    add_test(NAME nsc.sdk.shared-atomic-last-weak
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_last_weak.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.sdk.shared-arc-public-last-weak
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_public_last_weak.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-arc-public-last-weak PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.sdk.shared-atomic-control-concurrency
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_control_concurrency.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.sdk.shared-internal-handles
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_handles.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
    add_test(NAME nsc.sdk.shared-implicit-constructor-cleanup
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_implicit_constructor_cleanup.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
    add_test(NAME nsc.sdk.shared-implicit-constructor-cleanup-asan
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_implicit_constructor_cleanup.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
    set_tests_properties(nsc.sdk.shared-implicit-constructor-cleanup-asan PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT "NSC_SHARED_CONSTRUCTOR_CLEANUP_ASAN=1")
    add_test(NAME nsc.sdk.shared-static-init-cleanup
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_init_cleanup.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
    add_test(NAME nsc.sdk.shared-default-identity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_default_identity.py"
                "${NSC_TEST_COMPILER}")
    if(WIN32)
        add_test(NAME nsc.sdk.binary-tuple-primitive-roundtrip
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_tuple_primitive_roundtrip.py"
                    "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_BINARY_DIR}/binary-tuple-primitive-roundtrip")
        add_test(NAME nsc.sdk.binary-value-drop
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_value_drop.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.compiler.sealed-override-dispatch
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sealed_override_dispatch.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.compiler.sealed-override-dispatch-binary
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sealed_override_dispatch_binary.py"
                    "${NSC_TEST_COMPILER}")
    endif()
    add_test(NAME nsc.sdk.shared-weak-readonly-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_weak_readonly_binary.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core")
    add_test(NAME nsc.sdk.namespace-tuple-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_tuple_binary.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.namespace-weakarc-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_weakarc_binary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.namespace-weakarc-binary PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.sdk.shared-tuple-return-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_return_binary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-tuple-return-binary PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.sdk.shared-tuple-move-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_binary.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.shared-tuple-move-partial-binary
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_partial_binary.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-tuple-move-partial-binary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-tuple-move-analysis
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_analysis.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.shared-tuple-move-call
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_call.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.shared-tuple-move-call-binary
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_call_binary.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.async-finally-pending-exception
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_finally_pending_exception.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-finally-pending-exception PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.async-generator-finally-exception
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_finally_exception.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-generator-finally-exception PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.compiler.async-nested-cancel-cleanup
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_nested_cancel_cleanup.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-nested-cancel-cleanup PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.async-cancel-drop-cleanup
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_cancel_drop_cleanup.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-cancel-drop-cleanup PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.async-cancel-finally-regressions
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_cancel_finally_regressions.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-cancel-finally-regressions PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.delegated-value-field-proven
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/delegated_value_field_proven.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.delegated-value-field-proven PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.shared-reassign-throwing-drop
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_reassign_throwing_drop.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.shared-reassign-throwing-drop PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.async-finally-frame-regression
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_finally_frame_regression.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.compiler.async-finally-frame-regression PROPERTIES
        SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-tuple-discard
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_discard.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-tuple-discard PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.sdk.shared-tuple-discard-conditional
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_discard_conditional.py"
                "${NSC_TEST_COMPILER}")
    set_tests_properties(nsc.sdk.shared-tuple-discard-conditional PROPERTIES SKIP_RETURN_CODE 77)
    set_tests_properties(nsc.sdk.shared-tuple-move-binary nsc.sdk.shared-tuple-move-partial-binary
        nsc.sdk.shared-tuple-move-analysis nsc.sdk.shared-tuple-move-call
        nsc.sdk.shared-tuple-move-call-binary PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME nsc.sdk.shared-view-output-lifetime
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_view_output_lifetime.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.sdk.shared-readonly-borrow
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_readonly_borrow.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.sdk.shared-public-pointers
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_pointers.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedView.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/Rc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/WeakRc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/Arc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/WeakArc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedPointers.ns")
    add_test(NAME nsc.sdk.shared-nontrivial-base-throw
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_nontrivial_base_throw.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedView.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/Rc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/WeakRc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/Arc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/WeakArc.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedPointers.ns")
    add_test(NAME nsc.sdk.shared-public-atomic-race
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-public-weak-clone-race
        COMMAND "${CMAKE_COMMAND}" -E env NSC_SHARED_RACE_WEAK_CLONE=1
                "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-public-last-strong-weak
        COMMAND "${CMAKE_COMMAND}" -E env NSC_SHARED_RACE_LAST_STRONG=1
                "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-public-counter-limits
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_counter_limits.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-public-counter-race
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_counter_race.py"
                "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(TEST nsc.sdk.shared-public-atomic-race nsc.sdk.shared-public-weak-clone-race
        nsc.sdk.shared-public-last-strong-weak nsc.sdk.shared-public-counter-limits
        nsc.sdk.shared-public-counter-race APPEND PROPERTY ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}"
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}")
    add_test(NAME nsc.sdk.shared-static-project-reference
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_storage.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}")
    add_test(NAME nsc.sdk.shared-static-binary-reference
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_binary.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.compiler.constructor-throwing-base-cleanup
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_throwing_base_cleanup.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.generics.declaration-imports
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_declaration_imports.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.generics.declaration-import-cache
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_declaration_import_cache.py"
                "${NSC_TEST_COMPILER}")
    if(WIN32)
        add_test(NAME nsc.generics.type-lexical-resolution
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_lexical_resolution.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.type-lexical-projects
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_lexical_projects.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.type-declaration-import-cache
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_declaration_import_cache.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.type-declaration-import-binary
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_declaration_import_binary.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-matrix
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_matrix.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-reachability
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_reachability.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-indexer
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_indexer.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-inference
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_inference.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.compiler.operator-in-temporary
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary.py"
                    "${NSC_TEST_COMPILER}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary_fixture")
        set_tests_properties(nsc.compiler.operator-in-temporary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.compiler.operator-in-temporary-lifetime
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary_lifetime.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.compiler.operator-in-temporary-lifetime PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.compiler.operator-in-legacy-escape
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_legacy_escape.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.compiler.operator-in-legacy-escape PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.compiler.destructor-throw-owned-field
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/destructor_throw_owned_field.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.compiler.destructor-throw-owned-field PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.sdk.shared-destructor-throw-fields
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_throw_fields.py"
                    "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core")
        set_tests_properties(nsc.sdk.shared-destructor-throw-fields PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.generics.owner-method-binary
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_binary.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-producer-trait
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_producer_trait.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-field-split
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_field_split.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-field-project-ref
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_field_project_ref.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.owner-method-nested-alias-binary
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_nested_alias_binary.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.nested-namespace-alias-visibility
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_alias_visibility.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.generics.nested-namespace-alias-visibility PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.generics.dependent-constraints
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dependent_generic_constraints.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.binary-struct-trait-conformance
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_struct_trait_conformance.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.concurrency.conditional-traits
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_traits.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.concurrency.conditional-traits-split
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_traits.py"
                    "${NSC_TEST_COMPILER}" --split-impl)
        add_test(NAME nsc.concurrency.conditional-trait-coherence
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_trait_coherence.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.concurrency.conditional-capture
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_capture.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.concurrency.arc-constraints
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_thread_constraints.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.concurrency.arc-capture
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_thread_capture.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.concurrency.conditional-capture nsc.concurrency.arc-capture nsc.concurrency.arc-constraints PROPERTIES
            ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
        add_test(NAME nsc.generics.tuple-metadata-specialization
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_metadata_specialization.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.tuple-borrow-escape-summary
            COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_borrow_escape_summary.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.generics.tuple-borrow-escape-summary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        add_test(NAME nsc.generics.binary-alias-isolation
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_library_alias_isolation.py"
                    "${NSC_TEST_COMPILER}")
        add_test(NAME nsc.generics.binary-unused-namespace
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_library_alias_isolation.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.generics.binary-unused-namespace PROPERTIES
            ENVIRONMENT "NSC_ALIAS_PUBLIC_HELPERS=1;NSC_ALIAS_UNUSED_IMPORT=1")
        add_test(NAME nsc.generics.binary-private-template-method
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_internal_owner_metadata.py"
                    "${NSC_TEST_COMPILER}")
        set_tests_properties(nsc.generics.binary-private-template-method PROPERTIES
            ENVIRONMENT "NSC_METADATA_PRIVATE_METHOD_CASE=1")
        add_test(NAME nsc.generics.binary-internal-type-dependency
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_internal_dependency_binary.py"
                    "${NSC_TEST_COMPILER}")
    endif()
    add_test(NAME nsc.generics.selected-body-constraints
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_selected_body_constraints.py"
                "${NSC_TEST_COMPILER}")
    add_test(NAME nsc.sdk.sort-with-alias
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sort_with_alias.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Collections.Generic/NativeSharp.Core.Collections.Generic.nsproj")
    add_test(NAME nsc.sdk.shared-throwing-factory
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_throwing_factory.py"
                "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
                "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns")
    set_property(TEST
        nsc.sdk.atomic-shared-counts nsc.sdk.shared-object-destroy nsc.sdk.shared-control-storage
        nsc.sdk.shared-local-control nsc.compiler.readonly-borrowed-array nsc.sdk.shared-atomic-upgrade-race
        nsc.sdk.shared-local-reentrant-weak-count nsc.sdk.shared-atomic-reentrant-weak-count
        nsc.sdk.shared-destructor-weak-cleanup nsc.sdk.shared-destructor-weak-cleanup-asan
        nsc.sdk.shared-atomic-last-weak nsc.sdk.shared-atomic-control-concurrency nsc.sdk.shared-internal-handles
        nsc.sdk.shared-implicit-constructor-cleanup nsc.sdk.shared-implicit-constructor-cleanup-asan
        nsc.sdk.shared-static-init-cleanup nsc.sdk.shared-public-pointers nsc.sdk.shared-nontrivial-base-throw
        nsc.sdk.shared-throwing-factory nsc.sdk.sort-with-alias APPEND PROPERTY ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}")

    # ID 131 -- miembros estaticos de un tipo generico CERRADO (`Caja<int>.Make(7)`). Va pegado a
    # la prueba del Bloque 3 a proposito: el hueco se descubrio implementandolo, y se rodeo alli
    # metiendo las factorias en clases no genericas. Esta prueba mide el arreglo Y, sobre todo,
    # que la desambiguacion entre "menor que" y "lista de argumentos de tipo" siga distinguiendo
    # las dos -- que es por donde un cambio en esto se lleva por delante la aritmetica de
    # comparaciones sin que nadie lo note.
    add_executable(nsc_stage59_closed_generic_member_tests tests/unit/Stage59ClosedGenericMemberTests.cpp)
    target_link_libraries(nsc_stage59_closed_generic_member_tests PRIVATE nsc_frontend nsc_target)
    target_compile_features(nsc_stage59_closed_generic_member_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage59_closed_generic_member_tests)
    add_test(NAME nsc.stage59.closed-generic-member COMMAND nsc_stage59_closed_generic_member_tests)

    add_executable(nsc_stage50_8_ownership_ir_lowering_tests tests/unit/Stage50_8OwnershipIrLoweringTests.cpp)
    target_link_libraries(nsc_stage50_8_ownership_ir_lowering_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_8_ownership_ir_lowering_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_8_ownership_ir_lowering_tests)
    add_test(NAME nsc.stage50_8.ownership-ir-lowering COMMAND nsc_stage50_8_ownership_ir_lowering_tests)

    add_executable(nsc_stage50_9_metadata_host_compatibility_tests tests/unit/Stage50_9MetadataHostCompatibilityTests.cpp)
    target_link_libraries(nsc_stage50_9_metadata_host_compatibility_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_9_metadata_host_compatibility_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage50_9_metadata_host_compatibility_tests)
    add_test(NAME nsc.stage50_9.metadata-host-compatibility COMMAND nsc_stage50_9_metadata_host_compatibility_tests)

    add_executable(nsc_stage50_10_ownership_examples_documentation_tests tests/unit/Stage50_10OwnershipExamplesDocumentationTests.cpp)
    target_link_libraries(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage50_10_ownership_examples_documentation_tests)
    add_test(NAME nsc.stage50_10.ownership-examples-documentation COMMAND nsc_stage50_10_ownership_examples_documentation_tests)

    add_executable(nsc_stage51_complete_string_tests tests/unit/Stage51CompleteStringTests.cpp)
    target_link_libraries(nsc_stage51_complete_string_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage51_complete_string_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage51_complete_string_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage51_complete_string_tests)
    add_test(NAME nsc.stage51.complete-string COMMAND nsc_stage51_complete_string_tests)

    add_executable(nsc_stage51_enum_oop_support_tests tests/unit/Stage51EnumOopSupportTests.cpp)
    target_link_libraries(nsc_stage51_enum_oop_support_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage51_enum_oop_support_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage51_enum_oop_support_tests)
    add_test(NAME nsc.stage51.enum-oop-support COMMAND nsc_stage51_enum_oop_support_tests)

    add_executable(nsc_stage52_generic_collections_compiler_fixes_tests tests/unit/Stage52GenericCollectionsCompilerFixesTests.cpp)
    target_link_libraries(nsc_stage52_generic_collections_compiler_fixes_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_generic_collections_compiler_fixes_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage52_generic_collections_compiler_fixes_tests)
    add_test(NAME nsc.stage52.generic-collections-compiler-fixes COMMAND nsc_stage52_generic_collections_compiler_fixes_tests)

    add_executable(nsc_stage52_1_generic_collections_additions_tests tests/unit/Stage52_1GenericCollectionsAdditionsTests.cpp)
    target_link_libraries(nsc_stage52_1_generic_collections_additions_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_1_generic_collections_additions_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage52_1_generic_collections_additions_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage52_1_generic_collections_additions_tests)
    add_test(NAME nsc.stage52-1.generic-collections-additions COMMAND nsc_stage52_1_generic_collections_additions_tests)

    add_executable(nsc_stage52_2_var_keyword_tests tests/unit/Stage52_2VarKeywordTests.cpp)
    target_link_libraries(nsc_stage52_2_var_keyword_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_2_var_keyword_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_stage52_2_var_keyword_tests)
    add_test(NAME nsc.stage52-2.var-keyword COMMAND nsc_stage52_2_var_keyword_tests)

    add_executable(nsc_stage52_3_foreach_tests tests/unit/Stage52_3ForeachTests.cpp)
    target_link_libraries(nsc_stage52_3_foreach_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_3_foreach_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage52_3_foreach_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage52_3_foreach_tests)
    add_test(NAME nsc.stage52-3.foreach COMMAND nsc_stage52_3_foreach_tests)

    # Stage 52.4: owned-parameter cleanup correctness, verified through REAL EXECUTION (Wine when
    # available, gracefully skipped otherwise) -- not just structural COFF/PE checks. Closure
    # checklist P0 item 3 (owned int + nested call regression) plus the newly found and fixed
    # owned-reference-into-owned-array-without-move() double-free across the whole collections
    # library. See the file's own header comment for the full story.
    add_executable(nsc_stage52_4_owned_cleanup_runtime_tests tests/unit/Stage52_4OwnedCleanupRuntimeTests.cpp)
    target_link_libraries(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage52_4_owned_cleanup_runtime_tests)
    add_test(NAME nsc.stage52-4.owned-cleanup-runtime COMMAND nsc_stage52_4_owned_cleanup_runtime_tests)

    # Stage 52.5: the four P0 semantic gaps + P1.1 compatibility gap found by Alberto's dedicated
    # foreach technical review (STAGE52X_FOREACH_REVISION_TECNICA_Y_FALTANTES.md), sent after both
    # the 52.x foreach feature and the 52.4 owned-cleanup closure round had already been
    # delivered: temporary-name hygiene ($-prefix), an owned-returning collection source, the
    # foreach element's read-only-ness, `const` no longer being silently accepted/discarded, and
    # `Current` becoming a property instead of a method. See the file's own header comment.
    add_executable(nsc_stage52_5_foreach_semantic_gaps_tests tests/unit/Stage52_5ForeachSemanticGapsTests.cpp)
    target_link_libraries(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage52_5_foreach_semantic_gaps_tests)
    add_test(NAME nsc.stage52-5.foreach-semantic-gaps COMMAND nsc_stage52_5_foreach_semantic_gaps_tests)

    # Stage 52.6: P1.2 of the same review -- GetEnumerator()/foreach extended to Queue<T>,
    # Stack<T>, LinkedList<T>, HashSet<T>, SortedSet<T>, PriorityQueue<TElement,TPriority>, plus
    # the deliberate Dictionary<TKey,TValue>/SortedDictionary<TKey,TValue>/SortedList<TKey,TValue>
    # non-implementation (documented ABI landmine) and its Keys()/Values() alternative.
    add_executable(nsc_stage52_6_foreach_collections_enumerators_tests tests/unit/Stage52_6ForeachCollectionsEnumeratorsTests.cpp)
    target_link_libraries(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage52_6_foreach_collections_enumerators_tests)
    add_test(NAME nsc.stage52-6.foreach-collections-enumerators COMMAND nsc_stage52_6_foreach_collections_enumerators_tests)

    # Stage 53.1 "Time" -- NativeSharp.Core.Diagnostics.NativeClock's three raw core operations
    # (QueryPerformanceCounter/QueryPerformanceFrequency/GetSystemTimeAsFileTime), plus
    # TimeSpan/DateTime/Stopwatch built on top of them in ordinary NativeSharp. Verified through
    # REAL EXECUTION (Wine when available, gracefully skipped otherwise), same discipline as
    # Stage 52.4/52.5/52.6: structural COFF/PE checks alone would not have caught, for example, a
    # wrong FILETIME/Ticks epoch-offset sign or a swapped QueryPerformanceCounter/Frequency call.
    add_executable(nsc_stage53_1_time_tests tests/unit/Stage53_1TimeTests.cpp)
    target_link_libraries(nsc_stage53_1_time_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_1_time_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_1_time_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_1_time_tests)
    add_test(NAME nsc.stage53-1.time COMMAND nsc_stage53_1_time_tests)

    # Stage 53.2 "Environment", ronda 1 (TickCount64/ProcessorCount/Exit) -- same discipline:
    # structural checks plus REAL EXECUTION under Wine, where the final runtime check IS
    # Environment.Exit(0) itself (see examples/project_stage53_2/Main.ns).
    add_executable(nsc_stage53_2_environment_tests tests/unit/Stage53_2EnvironmentTests.cpp)
    target_link_libraries(nsc_stage53_2_environment_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_2_environment_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_2_environment_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_2_environment_tests)
    add_test(NAME nsc.stage53-2.environment COMMAND nsc_stage53_2_environment_tests)

    # Stage 53.2b "Environment (variables)" (GetEnvironmentVariable/SetEnvironmentVariable) --
    # same discipline, but this file tests BOTH O0 and O2: this round's real bug (a hand-rolled
    # copy loop getting idiom-recognized into an @llvm.memcpy call at O2, which the linker's
    # ucrtbase.dll import scan did not know about) only manifested at O2, so testing only O0
    # would not have caught it. See tests/unit/Stage53_2bEnvironmentVariablesTests.cpp.
    add_executable(nsc_stage53_2b_environment_variables_tests tests/unit/Stage53_2bEnvironmentVariablesTests.cpp)
    target_link_libraries(nsc_stage53_2b_environment_variables_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_2b_environment_variables_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_2b_environment_variables_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_2b_environment_variables_tests)
    add_test(NAME nsc.stage53-2b.environment-variables COMMAND nsc_stage53_2b_environment_variables_tests)

    # Stage 53.3 "Filesystem/Paths", ronda 1 (Path pure NativeSharp + File.Exists/Delete +
    # Directory.Exists/CreateDirectory) -- same O0+O2 discipline as 53.2b (these four core
    # operations reuse buildNullTerminatedCopy, the exact helper whose loop the O2 memcpy bug
    # came from), plus real filesystem side effects verified from BOTH inside the NativeSharp
    # program (via File.Exists/Directory.Exists) AND independently from the Linux side (via
    # std::filesystem after the Wine run completes). See
    # tests/unit/Stage53_3FilesystemPathsTests.cpp for the full rationale.
    add_executable(nsc_stage53_3_filesystem_paths_tests tests/unit/Stage53_3FilesystemPathsTests.cpp)
    target_link_libraries(nsc_stage53_3_filesystem_paths_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_3_filesystem_paths_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_3_filesystem_paths_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_3_filesystem_paths_tests)
    add_test(NAME nsc.stage53-3.filesystem-paths COMMAND nsc_stage53_3_filesystem_paths_tests)

    # Stage 53.3b "Filesystem/Paths (contenido de archivo)" -- File.ReadAllText/WriteAllText/
    # AppendAllText, the piece Stage 53.3's first round deliberately deferred (CreateFileA +
    # GetFileSizeEx + ReadFile/WriteFile + CloseHandle, a longer Win32 sequence than any single-
    # call operation Stage 53 used before). Same O0+O2 discipline, same dedicated-working-
    # directory pattern Stage 53.3's own test introduced. See
    # tests/unit/Stage53_3bFilesystemPathsContentTests.cpp for the full rationale.
    add_executable(nsc_stage53_3b_filesystem_paths_content_tests tests/unit/Stage53_3bFilesystemPathsContentTests.cpp)
    target_link_libraries(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_3b_filesystem_paths_content_tests)
    add_test(NAME nsc.stage53-3b.filesystem-paths-content COMMAND nsc_stage53_3b_filesystem_paths_content_tests)

    # Stage 53.4 "Filesystem/Paths (cierre)": Directory.Delete (calco de File.Delete) y
    # Path.GetFullPath (primera operacion nucleo de Path, dos llamadas Win32 igual que
    # Environment.GetEnvironmentVariable). Same O0+O2 discipline, same dedicated-working-
    # directory pattern every filesystem-touching Stage 53 round has used since 53.3. See
    # tests/unit/Stage53_4FilesystemPathsCierreTests.cpp for the full rationale.
    add_executable(nsc_stage53_4_filesystem_paths_cierre_tests tests/unit/Stage53_4FilesystemPathsCierreTests.cpp)
    target_link_libraries(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_4_filesystem_paths_cierre_tests)
    add_test(NAME nsc.stage53-4.filesystem-paths-cierre COMMAND nsc_stage53_4_filesystem_paths_cierre_tests)

    # Stage 53.5 "Command-line arguments" -- Environment.GetCommandLineArgCount/GetCommandLineArgs
    # (GetCommandLineW + CommandLineToArgvW from SHELL32.dll + WideCharToMultiByte + LocalFree --
    # the only *W/UTF-16 Win32 calls in this entire runtime). Same O0+O2 discipline as every prior
    # Stage 53 round, and the SAME std::system()-based Wine-invocation helper every prior round
    # used (no raw POSIX process APIs -- this test file, like the whole project, compiles on both
    # this Linux/Wine sandbox and Alberto's Windows/clang-cl toolchain), just with each argument
    # wrapped in POSIX single quotes before being concatenated, so the exhaustive quoting/escaping
    # test matrix reaches Wine byte-exact instead of being mangled by naive shell concatenation.
    # See tests/unit/Stage53_5CommandLineArgsTests.cpp for the full rationale.
    add_executable(nsc_stage53_5_command_line_args_tests tests/unit/Stage53_5CommandLineArgsTests.cpp)
    target_link_libraries(nsc_stage53_5_command_line_args_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_5_command_line_args_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_5_command_line_args_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_5_command_line_args_tests)
    add_test(NAME nsc.stage53-5.command-line-args COMMAND nsc_stage53_5_command_line_args_tests)

    # Stage 53.6 "Enumeracion de directorios" -- Directory.GetFileCount/GetFiles/GetDirectoryCount/
    # GetDirectories (FindFirstFileW/FindNextFileW/FindClose, preserving UTF-8 paths through the
    # runtime -- see src/Runtime/WindowsRuntimeBuilder.cpp). Arreglo de dos pasadas, un solo par de
    # funciones C++ compartidas parametrizadas por un booleano `wantDirectories` que decide en
    # tiempo de generacion de codigo que filtro de atributo emitir. Same O0+O2 discipline as every
    # prior Stage 53 round, and the same portable std::system()-based Wine-invocation helper (no
    # raw POSIX process APIs). See tests/unit/Stage53_6DirectoryEnumerationTests.cpp for the full
    # rationale. This closes Stage 53.
    add_executable(nsc_stage53_6_directory_enumeration_tests tests/unit/Stage53_6DirectoryEnumerationTests.cpp)
    target_link_libraries(nsc_stage53_6_directory_enumeration_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage53_6_directory_enumeration_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage53_6_directory_enumeration_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage53_6_directory_enumeration_tests)
    add_test(NAME nsc.stage53-6.directory-enumeration COMMAND nsc_stage53_6_directory_enumeration_tests)

    # Stage 54.1 "Threads" -- NativeSharp.Core.Threading.Thread, RAII sobre CreateThread/
    # WaitForSingleObject/CloseHandle, con auto-Join() en el destructor. Primera core operation
    # cuyo handle de Win32 sobrevive entre llamadas NativeSharp separadas. Rigor extra explicito
    # de Alberto para Stage 54 (ver claude/05_metodo_de_trabajo_y_archivo_historico.md): el
    # ejemplo empaquetado corre bajo Wine varias veces por nivel de optimizacion (no una sola vez
    # como cada ronda de Stage 53), exigiendo exit code 0 sin crash en CADA corrida. See
    # tests/unit/Stage54_1ThreadsTests.cpp for the full rationale.
    add_executable(nsc_stage54_1_threads_tests tests/unit/Stage54_1ThreadsTests.cpp)
    target_link_libraries(nsc_stage54_1_threads_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage54_1_threads_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage54_1_threads_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage54_1_threads_tests)
    add_test(NAME nsc.stage54-1.threads COMMAND nsc_stage54_1_threads_tests)

    # Stage 54.2 "Atomics" -- same extra rigor as Stage 54.1 (see tests/unit/Stage54_2AtomicsTests.cpp
    # for the full rationale, including the two design pivots this stage required).
    add_executable(nsc_stage54_2_atomics_tests tests/unit/Stage54_2AtomicsTests.cpp)
    target_link_libraries(nsc_stage54_2_atomics_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage54_2_atomics_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage54_2_atomics_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage54_2_atomics_tests)
    add_test(NAME nsc.stage54-2.atomics COMMAND nsc_stage54_2_atomics_tests)

    # NativeSharp item 308: field-level volatile memory for MMIO. This focused O0 test
    # deliberately proves that volatile accesses are emitted without acquiring atomic/fence
    # semantics; synchronization remains the responsibility of the Stage 54.2 primitives.
    add_executable(nsc_item308_volatile_mmio_tests tests/unit/Item308VolatileMmioTests.cpp)
    target_link_libraries(nsc_item308_volatile_mmio_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item308_volatile_mmio_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item308_volatile_mmio_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item308_volatile_mmio_tests)
    add_test(NAME nsc.item308.volatile-mmio COMMAND nsc_item308_volatile_mmio_tests)

    # Stage 54.3 "Mutex" -- same extra rigor as Stage 54.1/54.2, PLUS dedicated regression coverage

    # NativeSharp item 309: the existing AtomicInt64 implementation predates this roadmap.
    # This focused O0 target certifies full-width boundaries, native i64 instructions, alignment,
    # return contracts, and the absence of an external libatomic fallback.
    add_executable(nsc_item309_atomic_int64_tests tests/unit/Item309AtomicInt64Tests.cpp)
    target_link_libraries(nsc_item309_atomic_int64_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item309_atomic_int64_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item309_atomic_int64_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item309_atomic_int64_tests)
    add_test(NAME nsc.item309.atomic-int64 COMMAND nsc_item309_atomic_int64_tests)

    # NativeSharp item 310: native pointer-sized atomics over non-owning void* values.
    add_executable(nsc_item310_atomic_pointer_tests tests/unit/Item310AtomicPointerTests.cpp)
    target_link_libraries(nsc_item310_atomic_pointer_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item310_atomic_pointer_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item310_atomic_pointer_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item310_atomic_pointer_tests)
    add_test(NAME nsc.item310.atomic-pointer COMMAND nsc_item310_atomic_pointer_tests)

    # NativeSharp item 311: public static Interlocked operations over true ref locations.
    add_executable(nsc_item311_interlocked_api_tests tests/unit/Item311InterlockedApiTests.cpp)
    target_link_libraries(nsc_item311_interlocked_api_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item311_interlocked_api_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item311_interlocked_api_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item311_interlocked_api_tests)
    add_test(NAME nsc.item311.interlocked-api COMMAND nsc_item311_interlocked_api_tests)

    # NativeSharp item 312: exact-type mutable aliases with reference-local storage.
    add_executable(nsc_item312_reference_locals_tests tests/unit/Item312ReferenceLocalsTests.cpp)
    target_link_libraries(nsc_item312_reference_locals_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item312_reference_locals_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item312_reference_locals_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item312_reference_locals_tests)
    add_test(NAME nsc.item312.reference-locals COMMAND nsc_item312_reference_locals_tests)

    # NativeSharp item 313: address-preserving ref returns and ref-return call lvalues.
    add_executable(nsc_item313_reference_returns_tests tests/unit/Item313ReferenceReturnsTests.cpp)
    target_link_libraries(nsc_item313_reference_returns_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item313_reference_returns_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item313_reference_returns_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item313_reference_returns_tests)
    add_test(NAME nsc.item313.reference-returns COMMAND nsc_item313_reference_returns_tests)

    # NativeSharp item 314: get-only ref indexers preserve address identity through direct,
    # virtual, interface, and precompiled-library calls.
    add_executable(nsc_item314_reference_indexers_tests tests/unit/Item314ReferenceIndexersTests.cpp)
    target_link_libraries(nsc_item314_reference_indexers_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item314_reference_indexers_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item314_reference_indexers_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item314_reference_indexers_tests)
    add_test(NAME nsc.item314.reference-indexers COMMAND nsc_item314_reference_indexers_tests)

    # NativeSharp item 315: one reference-origin analysis closes transitive frame escapes
    # through aliases, value aggregates, index expressions, and ref-return forwarding calls.
    add_executable(nsc_item315_unified_escape_analysis_tests tests/unit/Item315UnifiedEscapeAnalysisTests.cpp)
    target_link_libraries(nsc_item315_unified_escape_analysis_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item315_unified_escape_analysis_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item315_unified_escape_analysis_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item315_unified_escape_analysis_tests)
    add_test(NAME nsc.item315.unified-escape-analysis COMMAND nsc_item315_unified_escape_analysis_tests)

    # NativeSharp item 316: reference aliases retain a maximum valid lexical region and every
    # declaration/return is checked against it.
    add_executable(nsc_item316_reference_lifetime_analysis_tests tests/unit/Item316ReferenceLifetimeAnalysisTests.cpp)
    target_link_libraries(nsc_item316_reference_lifetime_analysis_tests PRIVATE nsc_driver)
    target_compile_features(nsc_item316_reference_lifetime_analysis_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_item316_reference_lifetime_analysis_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_item316_reference_lifetime_analysis_tests)
    add_test(NAME nsc.item316.reference-lifetime-analysis COMMAND nsc_item316_reference_lifetime_analysis_tests)
    # for the two pre-existing, compiler-wide cctor-guard bugs this round found and fixed (a
    # cross-thread TOCTOU race and a same-thread self-deadlock introduced by that race's fix -- see
    # tests/unit/Stage54_3MutexTests.cpp's header comment for the full rationale).
    add_executable(nsc_stage54_3_mutex_tests tests/unit/Stage54_3MutexTests.cpp)
    target_link_libraries(nsc_stage54_3_mutex_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage54_3_mutex_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage54_3_mutex_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage54_3_mutex_tests)
    add_test(NAME nsc.stage54-3.mutex COMMAND nsc_stage54_3_mutex_tests)

    # Stage 54.4 "Condition Variables" -- same extra rigor as Stage 54.1/54.2/54.3, PLUS two
    # dedicated regression fixtures (PulseAll() broadcast-vs-single-wake, and Wait(timeout) genuine
    # expiration) -- see tests/unit/Stage54_4MonitorTests.cpp's header comment for the full rationale.
    add_executable(nsc_stage54_4_monitor_tests tests/unit/Stage54_4MonitorTests.cpp)
    target_link_libraries(nsc_stage54_4_monitor_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage54_4_monitor_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage54_4_monitor_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage54_4_monitor_tests)
    add_test(NAME nsc.stage54-4.monitor COMMAND nsc_stage54_4_monitor_tests)

    # Stage 54.5 "Otras primitivas de sincronizacion" -- same extra rigor, PLUS a dedicated
    # regression fixture for Semaphore's real concurrency limit (see
    # tests/unit/Stage54_5SyncPrimitivesTests.cpp's header comment for the full rationale).
    add_executable(nsc_stage54_5_sync_primitives_tests tests/unit/Stage54_5SyncPrimitivesTests.cpp)
    target_link_libraries(nsc_stage54_5_sync_primitives_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage54_5_sync_primitives_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage54_5_sync_primitives_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_stage54_5_sync_primitives_tests)
    add_test(NAME nsc.stage54-5.sync-primitives COMMAND nsc_stage54_5_sync_primitives_tests)

    # Stage 55.1 "Process" -- same extra rigor as Stage 53/54 (see
    # tests/unit/Stage55_1ProcessTests.cpp's header comment for the full rationale).
    add_executable(nsc_stage55_1_process_tests tests/unit/Stage55_1ProcessTests.cpp)
    target_link_libraries(nsc_stage55_1_process_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage55_1_process_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage55_1_process_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage55_1_process_tests)
    add_test(NAME nsc.stage55-1.process COMMAND nsc_stage55_1_process_tests)

    # Stage 55.2 "Hardware / System Info" -- same extra rigor as Stage 53/54 (see
    # tests/unit/Stage55_2HardwareTests.cpp's header comment for the full rationale).
    add_executable(nsc_stage55_2_hardware_tests tests/unit/Stage55_2HardwareTests.cpp)
    target_link_libraries(nsc_stage55_2_hardware_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage55_2_hardware_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage55_2_hardware_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage55_2_hardware_tests)
    add_test(NAME nsc.stage55-2.hardware COMMAND nsc_stage55_2_hardware_tests)

    # Stage 55.3 "Diagnostics" -- same extra rigor as Stage 53/54 (see
    # tests/unit/Stage55_3DiagnosticsTests.cpp's header comment for the full rationale).
    add_executable(nsc_stage55_3_diagnostics_tests tests/unit/Stage55_3DiagnosticsTests.cpp)
    target_link_libraries(nsc_stage55_3_diagnostics_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_stage55_3_diagnostics_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_stage55_3_diagnostics_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_stage55_3_diagnostics_tests)
    add_test(NAME nsc.stage55-3.diagnostics COMMAND nsc_stage55_3_diagnostics_tests)

    # Pre-Stage-56 "utilidades basicas" round (Alberto, 2026-08-29) -- same extra rigor as
    # Stage 53/54/55 (see tests/unit/PreStage56UtilitiesTests.cpp's header comment for the full
    # rationale).
    add_executable(nsc_prestage56_utilities_tests tests/unit/PreStage56UtilitiesTests.cpp)
    target_link_libraries(nsc_prestage56_utilities_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_prestage56_utilities_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_prestage56_utilities_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_prestage56_utilities_tests)
    add_test(NAME nsc.prestage56.utilities COMMAND nsc_prestage56_utilities_tests)

    nsc_add_unit_test(nsc_semantic_tests tests/unit/SemanticTests.cpp nsc.semantics)
    nsc_add_unit_test(nsc_hir_tests tests/unit/HirTests.cpp nsc.hir)
    nsc_add_unit_test(nsc_hir_verifier_tests tests/unit/HirVerifierTests.cpp nsc.hir-verifier)
    nsc_add_unit_test(nsc_mir_tests tests/unit/MirTests.cpp nsc.mir)
    nsc_add_unit_test(nsc_mir_verifier_tests tests/unit/MirVerifierTests.cpp nsc.mir-verifier)
    nsc_add_unit_test(nsc_cfg_tests tests/unit/CfgTests.cpp nsc.cfg)
    nsc_add_unit_test(nsc_cfg_verifier_tests tests/unit/CfgVerifierTests.cpp nsc.cfg-verifier)
    nsc_add_unit_test(nsc_dominance_tests tests/unit/DominanceTests.cpp nsc.dominance)
    nsc_add_unit_test(
        nsc_dominance_verifier_tests
        tests/unit/DominanceVerifierTests.cpp
        nsc.dominance-verifier)
    nsc_add_unit_test(nsc_ssa_tests tests/unit/SsaTests.cpp nsc.ssa)
    nsc_add_unit_test(
        nsc_ssa_verifier_tests
        tests/unit/SsaVerifierTests.cpp
        nsc.ssa-verifier)
    nsc_add_unit_test(
        nsc_optimization_passes_tests
        tests/unit/OptimizationPassesTests.cpp
        nsc.optimization-passes)
    nsc_add_unit_test(
        nsc_constant_folder_tests
        tests/unit/ConstantFolderTests.cpp
        nsc.constant-folder)
    nsc_add_unit_test(
        nsc_pass_manager_tests
        tests/unit/PassManagerTests.cpp
        nsc.pass-manager)
    nsc_add_unit_test(
        nsc_optimization_verifier_tests
        tests/unit/OptimizationVerifierTests.cpp
        nsc.optimization-verifier)
    nsc_add_unit_test(
        nsc_item394_stage_boundary_verifier_tests
        tests/unit/Item394StageBoundaryVerifierTests.cpp
        nsc.item394.stage-boundary-verifiers)
    add_executable(nsc_item395_mir_layout_abi_tests tests/unit/Item395MirLayoutAbiTests.cpp)
    target_link_libraries(nsc_item395_mir_layout_abi_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item395_mir_layout_abi_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item395_mir_layout_abi_tests)
    add_test(NAME nsc.item395.mir-layout-abi COMMAND nsc_item395_mir_layout_abi_tests)
    add_executable(nsc_item396_mir_ownership_cleanup_tests tests/unit/Item396MirOwnershipCleanupTests.cpp)
    target_link_libraries(nsc_item396_mir_ownership_cleanup_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item396_mir_ownership_cleanup_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item396_mir_ownership_cleanup_tests)
    add_test(NAME nsc.item396.mir-ownership-cleanup COMMAND nsc_item396_mir_ownership_cleanup_tests)
    add_executable(nsc_item397_mir_exception_flow_tests tests/unit/Item397MirExceptionFlowTests.cpp)
    target_link_libraries(nsc_item397_mir_exception_flow_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item397_mir_exception_flow_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item397_mir_exception_flow_tests)
    add_test(NAME nsc.item397.mir-exception-flow COMMAND nsc_item397_mir_exception_flow_tests)
    add_executable(nsc_item398_mir_generics_interfaces_tests tests/unit/Item398MirGenericsInterfacesTests.cpp)
    target_link_libraries(nsc_item398_mir_generics_interfaces_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item398_mir_generics_interfaces_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item398_mir_generics_interfaces_tests)
    add_test(NAME nsc.item398.mir-generics-interfaces COMMAND nsc_item398_mir_generics_interfaces_tests)
    add_executable(nsc_item399_llvm_backend_encapsulation_tests tests/unit/Item399LlvmBackendEncapsulationTests.cpp)
    target_link_libraries(nsc_item399_llvm_backend_encapsulation_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item399_llvm_backend_encapsulation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item399_llvm_backend_encapsulation_tests)
    add_test(NAME nsc.item399.llvm-backend-encapsulation COMMAND nsc_item399_llvm_backend_encapsulation_tests)
    nsc_add_unit_test(
        nsc_frontend_robustness_tests
        tests/unit/FrontendRobustnessTests.cpp
        nsc.frontend-robustness)

    add_executable(nsc_llvm_lowering_tests tests/unit/LlvmLoweringTests.cpp)
    target_link_libraries(nsc_llvm_lowering_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_llvm_lowering_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_llvm_lowering_tests)
    add_test(NAME nsc.llvm-lowering COMMAND nsc_llvm_lowering_tests)

    add_executable(nsc_llvm_codegen_tests tests/unit/LlvmCodeGenerationTests.cpp)
    target_link_libraries(nsc_llvm_codegen_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_llvm_codegen_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_llvm_codegen_tests)
    add_test(NAME nsc.llvm-codegen COMMAND nsc_llvm_codegen_tests)

    add_executable(nsc_compilation_artifact_cache_tests tests/unit/CompilationArtifactCacheTests.cpp)
    target_link_libraries(nsc_compilation_artifact_cache_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_compilation_artifact_cache_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compilation_artifact_cache_tests)
    add_test(NAME nsc.compilation-artifact-cache COMMAND nsc_compilation_artifact_cache_tests)

    add_executable(nsc_compilation_artifact_cache_driver_tests tests/unit/CompilationArtifactCacheDriverTests.cpp)
    target_link_libraries(nsc_compilation_artifact_cache_driver_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_compilation_artifact_cache_driver_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compilation_artifact_cache_driver_tests)
    add_test(NAME nsc.compilation-artifact-cache-driver COMMAND nsc_compilation_artifact_cache_driver_tests)

    add_executable(nsc_compilation_profile_tests tests/unit/CompilationProfileTests.cpp)
    target_link_libraries(nsc_compilation_profile_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_compilation_profile_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_compilation_profile_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_compilation_profile_tests)
    add_test(NAME nsc.compilation-profile COMMAND nsc_compilation_profile_tests)

    add_executable(nsc_llvm_optimization_tests tests/unit/LlvmOptimizationTests.cpp)
    target_link_libraries(nsc_llvm_optimization_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_llvm_optimization_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_llvm_optimization_tests)
    add_test(NAME nsc.llvm-optimization COMMAND nsc_llvm_optimization_tests)

    add_executable(nsc_item389_native_sanitizer_tests tests/unit/Item389NativeSanitizerTests.cpp)
    target_link_libraries(nsc_item389_native_sanitizer_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item389_native_sanitizer_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item389_native_sanitizer_tests)
    add_test(NAME nsc.item389-native-sanitizer COMMAND nsc_item389_native_sanitizer_tests)

    add_executable(nsc_item390_lto_tests tests/unit/Item390LtoTests.cpp)
    target_link_libraries(nsc_item390_lto_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item390_lto_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item390_lto_tests)
    add_test(NAME nsc.item390-lto COMMAND nsc_item390_lto_tests)

    add_executable(nsc_item391_thinlto_tests tests/unit/Item391ThinLtoTests.cpp)
    target_link_libraries(nsc_item391_thinlto_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item391_thinlto_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item391_thinlto_tests)
    add_test(NAME nsc.item391-thinlto COMMAND nsc_item391_thinlto_tests)

    add_executable(nsc_item392_incremental_link_tests tests/unit/Item392IncrementalLinkTests.cpp)
    target_link_libraries(nsc_item392_incremental_link_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item392_incremental_link_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item392_incremental_link_tests)
    add_test(NAME nsc.item392-incremental-link COMMAND nsc_item392_incremental_link_tests)

    add_executable(nsc_freeze30_contract_tests tests/unit/Freeze30ContractTests.cpp)
    target_link_libraries(nsc_freeze30_contract_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_freeze30_contract_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_freeze30_contract_tests PRIVATE
        NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_freeze30_contract_tests)
    add_test(NAME nsc.freeze30-contracts COMMAND nsc_freeze30_contract_tests)

    add_executable(nsc_item393_compatibility_matrix_tests tests/unit/Item393CompatibilityMatrixTests.cpp)
    target_link_libraries(nsc_item393_compatibility_matrix_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item393_compatibility_matrix_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item393_compatibility_matrix_tests)
    add_test(NAME nsc.item393-compatibility-matrix COMMAND nsc_item393_compatibility_matrix_tests)

    add_executable(nsc_item402_breaking_change_ledger_tests tests/unit/Item402BreakingChangeLedgerTests.cpp)
    target_link_libraries(nsc_item402_breaking_change_ledger_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item402_breaking_change_ledger_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item402_breaking_change_ledger_tests)
    add_test(NAME nsc.item402.breaking-change-ledger COMMAND nsc_item402_breaking_change_ledger_tests)

    add_executable(nsc_item403_migration_guide_tests tests/unit/Item403MigrationGuideTests.cpp)
    target_link_libraries(nsc_item403_migration_guide_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item403_migration_guide_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item403_migration_guide_tests)
    add_test(NAME nsc.item403.migration-guide COMMAND nsc_item403_migration_guide_tests)

    add_executable(nsc_item404_release_candidate_freeze_tests tests/unit/Item404ReleaseCandidateFreezeTests.cpp)
    target_link_libraries(nsc_item404_release_candidate_freeze_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item404_release_candidate_freeze_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item404_release_candidate_freeze_tests)
    add_test(NAME nsc.item404.release-candidate-freeze COMMAND nsc_item404_release_candidate_freeze_tests)

    add_executable(nsc_item405_final_compatibility_tests tests/unit/Item405FinalCompatibilityCertificationTests.cpp)
    target_link_libraries(nsc_item405_final_compatibility_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item405_final_compatibility_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item405_final_compatibility_tests)
    add_test(NAME nsc.item405.final-compatibility COMMAND nsc_item405_final_compatibility_tests)

    add_executable(nsc_item406_final_baseline_contract_tests tests/unit/Item406FinalBaselineContractTests.cpp)
    target_link_libraries(nsc_item406_final_baseline_contract_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item406_final_baseline_contract_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item406_final_baseline_contract_tests)
    add_test(NAME nsc.item406.final-baseline-contract COMMAND nsc_item406_final_baseline_contract_tests)

    add_executable(nsc_item407_official_promotion_tests tests/unit/Item407OfficialPromotionTests.cpp)
    target_link_libraries(nsc_item407_official_promotion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item407_official_promotion_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item407_official_promotion_tests)
    add_test(NAME nsc.item407.official-promotion COMMAND nsc_item407_official_promotion_tests)

    add_executable(nsc_windows_runtime_tests tests/unit/WindowsRuntimeTests.cpp)
    target_link_libraries(nsc_windows_runtime_tests PRIVATE nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_windows_runtime_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_windows_runtime_tests)
    add_test(NAME nsc.windows-runtime COMMAND nsc_windows_runtime_tests)

    add_executable(nsc_item400_runtime_abi_contract_tests tests/unit/Item400RuntimeAbiContractTests.cpp)
    target_link_libraries(nsc_item400_runtime_abi_contract_tests PRIVATE nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item400_runtime_abi_contract_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item400_runtime_abi_contract_tests)
    add_test(NAME nsc.item400.runtime-abi-contract COMMAND nsc_item400_runtime_abi_contract_tests)

    add_executable(nsc_item401_independent_windows_runtime_tests tests/unit/Item401IndependentWindowsRuntimeTests.cpp)
    target_link_libraries(nsc_item401_independent_windows_runtime_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_item401_independent_windows_runtime_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_item401_independent_windows_runtime_tests)
    add_test(NAME nsc.item401.independent-windows-runtime COMMAND nsc_item401_independent_windows_runtime_tests)

    add_executable(nsc_windows_linker_tests tests/unit/WindowsLinkerTests.cpp)
    target_link_libraries(nsc_windows_linker_tests PRIVATE nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
    target_compile_features(nsc_windows_linker_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_windows_linker_tests)
    add_test(NAME nsc.windows-linker COMMAND nsc_windows_linker_tests)

    add_executable(nsc_driver_tests tests/unit/DriverTests.cpp)
    target_link_libraries(nsc_driver_tests PRIVATE nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_driver_tests PRIVATE cxx_std_20)
    if(FALSE) # INSTRUMENTATION CODE: support for the disabled generics trace test.
        target_compile_definitions(nsc_driver_tests PRIVATE
            NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    nsc_enable_warnings(nsc_driver_tests)
    add_test(NAME nsc.driver COMMAND nsc_driver_tests)

    add_executable(nsc_artifact_publisher_tests
        tests/unit/ArtifactPublisherTests.cpp)
    target_include_directories(nsc_artifact_publisher_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Driver)
    target_link_libraries(nsc_artifact_publisher_tests PRIVATE nsc_driver)
    target_compile_features(nsc_artifact_publisher_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_artifact_publisher_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_artifact_publisher_tests)
    add_test(NAME nsc.artifact-publisher
        COMMAND nsc_artifact_publisher_tests)

    add_executable(nsc_public_surface_emitter_tests
        tests/unit/PublicSurfaceEmitterTests.cpp)
    target_include_directories(nsc_public_surface_emitter_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Driver)
    target_link_libraries(nsc_public_surface_emitter_tests PRIVATE
        nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_public_surface_emitter_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_public_surface_emitter_tests)
    add_test(NAME nsc.public-surface-emitter
        COMMAND nsc_public_surface_emitter_tests)

    add_executable(nsc_simd_metadata_source_mapping_tests
        tests/unit/SimdMetadataSourceMappingTests.cpp)
    target_link_libraries(nsc_simd_metadata_source_mapping_tests PRIVATE
        nsc_precompiled nsc_frontend nsc_target)
    target_compile_features(nsc_simd_metadata_source_mapping_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_simd_metadata_source_mapping_tests)
    add_test(NAME nsc.simd-metadata-source-mapping
        COMMAND nsc_simd_metadata_source_mapping_tests)

    add_executable(nsc_project_callable_wave_driver_tests
        tests/unit/ProjectCallableWaveDriverTests.cpp)
    target_link_libraries(nsc_project_callable_wave_driver_tests PRIVATE
        nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_project_callable_wave_driver_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_callable_wave_driver_tests)
    add_test(NAME nsc.project-callable-wave-driver
        COMMAND nsc_project_callable_wave_driver_tests)

    add_executable(nsc_callable_wave_performance_probe
        tests/performance/CallableWavePerformanceProbe.cpp)
    target_link_libraries(nsc_callable_wave_performance_probe PRIVATE
        nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_callable_wave_performance_probe PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_callable_wave_performance_probe)

    add_executable(nsc_compilation_telemetry_tests tests/unit/CompilationTelemetryTests.cpp)
    target_link_libraries(nsc_compilation_telemetry_tests PRIVATE nsc_driver)
    target_compile_features(nsc_compilation_telemetry_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_compilation_telemetry_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_compilation_telemetry_tests)
    add_test(NAME nsc.compilation-telemetry COMMAND nsc_compilation_telemetry_tests)

    add_executable(nsc_project_load_session_tests tests/unit/ProjectLoadSessionTests.cpp)
    target_link_libraries(nsc_project_load_session_tests PRIVATE nsc_compilation)
    target_compile_features(nsc_project_load_session_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_project_load_session_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    nsc_enable_warnings(nsc_project_load_session_tests)
    add_test(NAME nsc.project-load-session COMMAND nsc_project_load_session_tests)

    add_executable(
        nsc_precompiled_member_identity_index_tests
        tests/unit/PrecompiledMemberIdentityIndexTests.cpp)
    target_link_libraries(nsc_precompiled_member_identity_index_tests PRIVATE nsc_frontend)
    target_compile_features(nsc_precompiled_member_identity_index_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_member_identity_index_tests)
    add_test(
        NAME nsc.precompiled-member-identity-index
        COMMAND nsc_precompiled_member_identity_index_tests)

    add_executable(
        nsc_syntax_tree_serialization_equivalence_tests
        tests/unit/SyntaxTreeSerializationEquivalenceTests.cpp)
    target_link_libraries(
        nsc_syntax_tree_serialization_equivalence_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_syntax_tree_serialization_equivalence_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_syntax_tree_serialization_equivalence_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    nsc_enable_warnings(nsc_syntax_tree_serialization_equivalence_tests)
    add_test(
        NAME nsc.syntax-tree-serialization-equivalence
        COMMAND nsc_syntax_tree_serialization_equivalence_tests)

    add_executable(
        nsc_precompiled_product_sidecar_snapshot_tests
        tests/unit/PrecompiledProductSidecarSnapshotTests.cpp)
    target_link_libraries(
        nsc_precompiled_product_sidecar_snapshot_tests
        PRIVATE nsc_precompiled nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_precompiled_product_sidecar_snapshot_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_product_sidecar_snapshot_tests)
    add_test(
        NAME nsc.precompiled-product-sidecar-snapshot
        COMMAND nsc_precompiled_product_sidecar_snapshot_tests)

    add_executable(
        nsc_precompiled_semantic_snapshot_codec_tests
        tests/unit/PrecompiledSemanticSnapshotCodecTests.cpp)
    target_link_libraries(
        nsc_precompiled_semantic_snapshot_codec_tests
        PRIVATE nsc_precompiled nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_precompiled_semantic_snapshot_codec_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_semantic_snapshot_codec_tests)
    add_test(
        NAME nsc.precompiled-semantic-snapshot-codec
        COMMAND nsc_precompiled_semantic_snapshot_codec_tests)

    add_executable(
        nsc_precompiled_syntax_node_index_tests
        tests/unit/PrecompiledSyntaxNodeIndexTests.cpp)
    target_link_libraries(
        nsc_precompiled_syntax_node_index_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_precompiled_syntax_node_index_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_precompiled_syntax_node_index_tests
        PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_enable_warnings(nsc_precompiled_syntax_node_index_tests)
    add_test(
        NAME nsc.precompiled-syntax-node-index
        COMMAND nsc_precompiled_syntax_node_index_tests)

    add_executable(
        nsc_precompiled_snapshot_reference_tests
        tests/unit/PrecompiledSnapshotReferenceTests.cpp)
    target_link_libraries(
        nsc_precompiled_snapshot_reference_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_precompiled_snapshot_reference_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_snapshot_reference_tests)
    add_test(
        NAME nsc.precompiled-snapshot-reference
        COMMAND nsc_precompiled_snapshot_reference_tests)

    add_executable(
        nsc_precompiled_snapshot_validation_tests
        tests/unit/PrecompiledSnapshotValidationTests.cpp)
    target_link_libraries(
        nsc_precompiled_snapshot_validation_tests
        PRIVATE nsc_frontend nsc_compilation nsc_target)
    target_compile_features(nsc_precompiled_snapshot_validation_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_precompiled_snapshot_validation_tests)
    add_test(
        NAME nsc.precompiled-snapshot-validation
        COMMAND nsc_precompiled_snapshot_validation_tests)

    add_executable(
        nsc_precompiled_snapshot_equivalence_tests
        tests/unit/PrecompiledSnapshotEquivalenceTests.cpp)
    target_link_libraries(
        nsc_precompiled_snapshot_equivalence_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_precompiled nsc_frontend nsc_target)
    target_compile_features(nsc_precompiled_snapshot_equivalence_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_precompiled_snapshot_equivalence_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_precompiled_snapshot_equivalence_tests nsc)
    nsc_enable_warnings(nsc_precompiled_snapshot_equivalence_tests)
    add_test(
        NAME nsc.precompiled-snapshot-equivalence
        COMMAND nsc_precompiled_snapshot_equivalence_tests)

    add_executable(
        nsc_precompiled_snapshot_fallback_tests
        tests/unit/PrecompiledSnapshotFallbackTests.cpp)
    target_link_libraries(
        nsc_precompiled_snapshot_fallback_tests
        PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_precompiled nsc_frontend nsc_target)
    target_compile_features(nsc_precompiled_snapshot_fallback_tests PRIVATE cxx_std_20)
    target_compile_definitions(
        nsc_precompiled_snapshot_fallback_tests
        PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(nsc_precompiled_snapshot_fallback_tests nsc)
    nsc_enable_warnings(nsc_precompiled_snapshot_fallback_tests)
    add_test(
        NAME nsc.precompiled-snapshot-fallback
        COMMAND nsc_precompiled_snapshot_fallback_tests)

    add_executable(
        nsc_compiler_identity_command_tests
        tests/unit/CompilerIdentityCommandTests.cpp)
    target_link_libraries(nsc_compiler_identity_command_tests PRIVATE nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_compiler_identity_command_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compiler_identity_command_tests)
    add_test(NAME nsc.compiler-identity-command COMMAND nsc_compiler_identity_command_tests)

    add_executable(nsc_project_commands_tests tests/unit/ProjectCommandsTests.cpp)
    target_link_libraries(nsc_project_commands_tests PRIVATE nsc_driver nsc_frontend nsc_target)
    target_compile_features(nsc_project_commands_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_project_commands_tests)
    add_test(NAME nsc.project-commands COMMAND nsc_project_commands_tests)

    add_executable(nsc_compilation_worker_pool_tests tests/unit/CompilationWorkerPoolTests.cpp)
    target_link_libraries(nsc_compilation_worker_pool_tests PRIVATE nsc_driver)
    target_compile_features(nsc_compilation_worker_pool_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compilation_worker_pool_tests)
    add_test(NAME nsc.compilation-worker-pool COMMAND nsc_compilation_worker_pool_tests)

    add_executable(nsc_compilation_graph_scheduler_tests tests/unit/CompilationGraphSchedulerTests.cpp)
    target_link_libraries(nsc_compilation_graph_scheduler_tests PRIVATE nsc_driver)
    target_compile_features(nsc_compilation_graph_scheduler_tests PRIVATE cxx_std_20)
    nsc_enable_warnings(nsc_compilation_graph_scheduler_tests)
    add_test(NAME nsc.compilation-graph-scheduler COMMAND nsc_compilation_graph_scheduler_tests)

    find_program(NSC_LLVM_PDBUTIL_EXECUTABLE
        NAMES llvm-pdbutil
        HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin"
        REQUIRED)
    find_program(NSC_LLVM_READOBJ_EXECUTABLE
        NAMES llvm-readobj
        HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin"
        REQUIRED)
    find_program(NSC_LLVM_OBJDUMP_EXECUTABLE
        NAMES llvm-objdump
        HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin"
        REQUIRED)
    # EN: Integration scripts that arrived without a registration (LKF-135/214/219/223/224/230/232/233/236/237/
    #     245/264/265/267). The self-hosted ones build selfhost/nsc first; the others get a fresh work dir.
    # ES: Scripts de integracion que llegaron sin registro (LKF-135/214/219/223/224/230/232/233/236/237/
    #     245/264/265/267). Los autoalojados construyen primero selfhost/nsc; los demas reciben un
    #     directorio de trabajo nuevo.
    find_program(NSC_LLD_LINK_EXECUTABLE NAMES lld-link HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin")
    find_program(NSC_LLVM_LIB_EXECUTABLE NAMES llvm-lib HINTS "${LLVM_TOOLS_BINARY_DIR}" "C:/clang-llvm/bin")
    get_filename_component(NSC_LLD_LINK_DIRECTORY "${NSC_LLD_LINK_EXECUTABLE}" DIRECTORY)
    foreach(_nsc_selfhost_case IN ITEMS
            "file-directory-exists=selfhost_file_directory_exists=link"
            "cast-lookahead=selfhost_cast_lookahead=link"
            "raw-literals=selfhost_raw_literals=link"
            "raw-comptime=selfhost_raw_comptime=link"
            "source-graph-overlap=selfhost_source_graph_overlap=plain"
            "module-set-problems=selfhost_module_set_problems=plain"
            "unresolved-identifiers=selfhost_unresolved_identifiers=plain"
            "source-info-json=selfhost_source_info_json=plain"
            "metadata-content=selfhost_metadata_content=plain"
            )
        string(REPLACE "=" ";" _nsc_selfhost_parts "${_nsc_selfhost_case}")
        list(GET _nsc_selfhost_parts 0 _nsc_selfhost_name)
        list(GET _nsc_selfhost_parts 1 _nsc_selfhost_script)
        list(GET _nsc_selfhost_parts 2 _nsc_selfhost_kind)
        set(_nsc_selfhost_arguments "")
        if(_nsc_selfhost_kind STREQUAL "link")
            set(_nsc_selfhost_arguments
                "${NSC_WINDOWS_RUNTIME_LIBRARY}|${CMAKE_CURRENT_BINARY_DIR}/sdk/win64/import-libraries")
        endif()
        add_test(NAME nsc.selfhost.${_nsc_selfhost_name} COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-${_nsc_selfhost_name}"
            "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/${_nsc_selfhost_script}.py"
            "-DSCRIPT_ARGUMENTS=${_nsc_selfhost_arguments}"
            "-DLLD_LINK_DIRECTORY=${NSC_LLD_LINK_DIRECTORY}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunSelfhostCompilerTest.cmake")
        set_tests_properties(nsc.selfhost.${_nsc_selfhost_name} PROPERTIES RUN_SERIAL TRUE ENVIRONMENT
            "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    endforeach()
    # EN: Integration scripts that were in tests/integration without registration. Each runs from the
    #     source root through RunIntegrationScript.cmake; @WORK@ is a fresh directory per test. The
    #     scripts that consume binary SDK libraries require the nsc_integration_libraries fixture,
    #     which builds NativeSharp.Core and Collections.Generic once. Scripts that reproduce an open
    #     defect are listed in docs/fixes/pruebas-de-integracion-registradas.md, not here.
    # ES: Scripts de integracion que estaban en tests/integration sin registrar. Cada uno corre
    #     desde la raiz de fuentes con RunIntegrationScript.cmake; @WORK@ es un directorio nuevo por
    #     prueba. Los que consumen bibliotecas binarias del SDK requieren el fixture
    #     nsc_integration_libraries, que compila NativeSharp.Core y Collections.Generic una vez. Los
    #     que reproducen un defecto abierto se listan en docs/fixes/pruebas-de-integracion-registradas.md.
    set(NSC_INTEGRATION_LIBRARIES "${CMAKE_CURRENT_BINARY_DIR}/integration-libraries")
    set(NSC_REFERENCE_EXAMPLES "A:/native-sharp-reference/code-examples" CACHE PATH
        "Reference code examples used by the original-source integration scripts")
    # EN: The ASan gates need the clang_rt.asan_dynamic runtime that a Clang installation ships with its
    #     compiler-rt, and not every Clang carries one: the Clang beside LLVM_DIR may have no compiler-rt
    #     while another Clang does. NSC_TEST_ASAN_CLANG, the test Clang and the Clang on PATH are searched in
    #     that order, the Clang that owns the runtime is kept with it, and when none provides one the gates
    #     are left without a runtime. A missing compiler-rt must not fail the configuration: taking the last
    #     element of the empty list did exactly that, and the BuildSystem root-graph contract configures this
    #     tree from a clean cache and requires it to finish.
    # ES: Las pruebas de ASan necesitan el runtime clang_rt.asan_dynamic que una instalacion de Clang trae con
    #     su compiler-rt, y no todo Clang lo trae: el Clang junto a LLVM_DIR puede no tener compiler-rt y otro
    #     si. Se buscan en orden NSC_TEST_ASAN_CLANG, el Clang de pruebas y el del PATH, se guarda junto al
    #     runtime el Clang que lo trae y, si ninguno lo tiene, las pruebas quedan sin runtime. Que falte
    #     compiler-rt no debe tumbar la configuracion: tomar el ultimo elemento de la lista vacia hacia justo
    #     eso, y el contrato del grafo raiz de BuildSystem configura este arbol desde cache limpia y exige
    #     que termine.
    set(NSC_TEST_ASAN_CLANG "" CACHE FILEPATH
        "Clang whose compiler-rt provides the ASan runtime; empty searches the test Clang and PATH")
    find_program(NSC_TEST_PATH_CLANG_EXECUTABLE NAMES clang clang.exe)
    set(NSC_TEST_ASAN_RUNTIME "")
    set(NSC_TEST_ASAN_CLANG_EXECUTABLE "")
    foreach(_nsc_asan_clang IN ITEMS "${NSC_TEST_ASAN_CLANG}" "${NSC_TEST_CLANG_EXECUTABLE}"
            "${NSC_TEST_PATH_CLANG_EXECUTABLE}")
        if(NSC_TEST_ASAN_RUNTIME OR NOT _nsc_asan_clang)
            continue()
        endif()
        get_filename_component(_nsc_asan_clang_directory "${_nsc_asan_clang}" DIRECTORY)
        file(GLOB _nsc_test_asan_runtimes
            "${_nsc_asan_clang_directory}/../lib/clang/*/lib/windows/clang_rt.asan_dynamic-x86_64.dll")
        if(_nsc_test_asan_runtimes)
            list(SORT _nsc_test_asan_runtimes)
            list(GET _nsc_test_asan_runtimes -1 NSC_TEST_ASAN_RUNTIME)
            set(NSC_TEST_ASAN_CLANG_EXECUTABLE "${_nsc_asan_clang}")
        endif()
    endforeach()
    if(NSC_TEST_ASAN_RUNTIME)
        message(STATUS "NativeSharp ASan gates: ${NSC_TEST_ASAN_CLANG_EXECUTABLE} with ${NSC_TEST_ASAN_RUNTIME}")
    else()
        set(NSC_TEST_ASAN_CLANG_EXECUTABLE "${NSC_TEST_CLANG_EXECUTABLE}")
        message(STATUS "NativeSharp ASan gates: no compiler-rt runtime beside the test Clang or the one on "
            "PATH; they have none. Set NSC_TEST_ASAN_CLANG to a Clang that ships compiler-rt.")
    endif()
    add_test(NAME nsc.fixture.integration-libraries COMMAND "${CMAKE_COMMAND}"
        "-DCOMPILER=$<TARGET_FILE:nsc>"
        "-DLIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}"
        "-DOUTPUT_DIR=${NSC_INTEGRATION_LIBRARIES}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildIntegrationLibraries.cmake")
    set(_nsc_integration_fixture_environment
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        "NSC_LINKER=nslink.exe")
    set_tests_properties(nsc.fixture.integration-libraries PROPERTIES
        FIXTURES_SETUP nsc_integration_libraries ENVIRONMENT "${_nsc_integration_fixture_environment}")
    function(nsc_add_integration_script name)
        cmake_parse_arguments(ARG "PRECREATE;LIBRARIES" "" "ARGUMENTS;ENVIRONMENT" ${ARGN})
        string(REPLACE "_" "-" test "${name}")
        list(JOIN ARG_ARGUMENTS "|" arguments)
        set(precreate OFF)
        if(ARG_PRECREATE)
            set(precreate ON)
        endif()
        add_test(NAME nsc.integration.${test} COMMAND "${CMAKE_COMMAND}"
            "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
            "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/${name}.py"
            "-DSCRIPT_ARGUMENTS=${arguments}"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration-${test}"
            "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DPRECREATE=${precreate}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunIntegrationScript.cmake")
        set(environment
            "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
            "NSC_LINKER=nslink.exe" ${ARG_ENVIRONMENT})
        set_tests_properties(nsc.integration.${test} PROPERTIES ENVIRONMENT "${environment}" TIMEOUT 1800)
        if(ARG_LIBRARIES)
            set_tests_properties(nsc.integration.${test} PROPERTIES FIXTURES_REQUIRED nsc_integration_libraries)
        endif()
    endfunction()
    nsc_add_integration_script(standard_package_resolution PRECREATE ARGUMENTS
        "--compiler" "$<TARGET_FILE:nsc>" "--libraries" "${NSC_LIBRARIES_SOURCE_ROOT}"
        "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--linker" "${NSC_NSLINK_EXECUTABLE}"
        "--imports" "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}" "--work-dir" "@WORK@")
    nsc_add_integration_script(precompiled_receiver_lifetime PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(book_ownership_and_errors PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(asan_heap_realloc_preserve PRECREATE ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>"
        "--clang" "${NSC_TEST_ASAN_CLANG_EXECUTABLE}" "--asan-runtime" "${NSC_TEST_ASAN_RUNTIME}"
        "--temp-root" "@WORK@")
    nsc_add_integration_script(asan_runtime_path_validation ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_TEST_ASAN_CLANG_EXECUTABLE}" "${NSC_TEST_ASAN_RUNTIME}")
    nsc_add_integration_script(async_call_suspending_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_await_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_finally_await_exception ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_finally_continuation ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_moved_value_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(async_cancel_reference_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_scalar_types ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_value_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_cancel_wrapper_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_catch_owner_continuation LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_child_error_suspending_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_constructor_finally_exception LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(async_direct_throw_suspending_cleanup ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    # NSC-NEW-024/025: a throwing call or try/catch inside a finally. / NSC-NEW-024/025: una llamada que
    # lanza o un try/catch dentro de un finally.
    nsc_add_integration_script(async_finally_exception_replacement ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(metadata_surface_values ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(shared_async_finally_owner ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(async_finally_constructor_unwind ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_finally_continuation LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_finally_outer_owner LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_future_factory LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_future_factory_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_future_factory_errors LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(async_namespace_reference_items ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_nested_future_binary ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_nested_future_source ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_poll_call_cleanup_nonsuspending ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_poll_call_exception ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_poll_external_consumer ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(async_poll_foreign_exception ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_WINDOWS_RUNTIME_LIBRARY}" "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}" "@WORK@")
    nsc_add_integration_script(async_poll_replacement_trap ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@"
        "${NSC_WINDOWS_RUNTIME_LIBRARY}" "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}")
    nsc_add_integration_script(async_yield_cross_process_cache ARGUMENTS
        "$<TARGET_FILE:nsc_async_yield_cross_process_cache_tests>" "@WORK@")
    nsc_add_integration_script(async_yield_mixed_cancellation ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(binary_shared_view_tuple LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(binary_template_bindings LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(binary_throwing_constructor_contract LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(binary_view_in_input LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_owner_field LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_owner_field_in LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_owner_in LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_owner_reference LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_receiver_output LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_ref_input LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(binary_view_ref_output LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_bound_delegate_alias LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_bound_delegate_output LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_tuple_ref_output LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_direct_parameter LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_in_input LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_owned_parameter LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_owner_field LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_owner_in LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_owner_reference LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_receiver_output LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_ref_input LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(borrowed_view_ref_parameter LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(checked_i128_long ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(checked_i128_small ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(checked_wide_integer_casts ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(comptime_calls LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(decimal_array_layout ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
    nsc_add_integration_script(decimal_literal_wide ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
    nsc_add_integration_script(delegated_two_fields_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(for_unreachable_update ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(foreign_finally_owner ARGUMENTS "$<TARGET_FILE:nsc>" "${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}")
    nsc_add_integration_script(generic_delegate_return_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(generic_dependent_constraint LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(generic_struct_trait_impl LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(large_static_call ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(list_findall_binary ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--libraries"
        "${NSC_LIBRARIES_SOURCE_ROOT}" "--work-dir" "@WORK@")
    nsc_add_integration_script(list_findall_effects ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--libraries"
        "${NSC_LIBRARIES_SOURCE_ROOT}" "--work-dir" "@WORK@")
    nsc_add_integration_script(list_findall_mutation ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
    nsc_add_integration_script(operator_accessor_reevaluation LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_computed_receiver_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    if(EXISTS "${NSC_REFERENCE_EXAMPLES}/chapter-16/70_generic_vector_and_matrix/expected-errors/temporary_in_operator")
        nsc_add_integration_script(operator_in_temporary_binary ARGUMENTS "$<TARGET_FILE:nsc>"
            "${NSC_REFERENCE_EXAMPLES}/chapter-16/70_generic_vector_and_matrix/expected-errors/temporary_in_operator")
    endif()
    nsc_add_integration_script(operator_in_temporary_class LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_in_temporary_static_escape LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_in_temporary_view LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_increment_owned_field_alias_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_increment_owned_field_alias_throw_binary LIBRARIES ARGUMENTS
        "$<TARGET_FILE:nsc>" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(operator_increment_owned_field_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_increment_owned_field_multi_alias_throw_binary LIBRARIES ARGUMENTS
        "$<TARGET_FILE:nsc>" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(operator_increment_owned_field_throw LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(operator_increment_owned_field_throw_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(operator_original_39_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(operator_original_70_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(project_external_sources LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(provenance_counterfeit_probe PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(provenance_nontrivial_probe PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(provenance_real_producer_probe PRECREATE LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(random_wide_range ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--libraries"
        "${NSC_LIBRARIES_SOURCE_ROOT}" "--work-dir" "@WORK@")
    nsc_add_integration_script(ref_field_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(run73_original ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(send_mutable_reference LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_arc_binary_upgrade_race LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(shared_arc_conditional_cache LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(shared_arc_conditional_readonly LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_arc_conditional_static_payload LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_arc_thread_runtime LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(shared_arc_upgrade_release_race LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(shared_async_catch_drop LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(shared_binary_field_constructor_failure LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(shared_binary_owner_constructor_failure LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(shared_binary_owner_empty_constructor LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta")
    nsc_add_integration_script(shared_binary_pattern_field LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_binary_public_pointers LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_binary_throwing_direct LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(shared_count_during_view LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_field_method_borrow LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(return_move_with_view LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(storage_preserving_callee LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(foreign_import_bridge_escape ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(generic_array_element_delete ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(read_only_argument_route ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(module_qualified_generic_argument ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(unknown_call_uses_before_escape ARGUMENTS "$<TARGET_FILE:nsc>")
    nsc_add_integration_script(shared_nested_binary ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" "${NSC_LIBRARIES_SOURCE_ROOT}" ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}")
    nsc_add_integration_script(shared_public_constructor_asan ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" ENVIRONMENT
        "NSC_TEST_ASAN_CLANG=${NSC_TEST_ASAN_CLANG_EXECUTABLE}"
        "NSC_TEST_ASAN_RUNTIME=${NSC_TEST_ASAN_RUNTIME}"
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(shared_readonly_clone_binary ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" "${NSC_LIBRARIES_SOURCE_ROOT}" ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}"
        "NSC_LINKER=${NSC_NSLINK_EXECUTABLE}")
    nsc_add_integration_script(shared_reentrant_survivor_throw_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_reentrant_upgrade_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_reentrant_weak_clone_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_reentrant_weak_survivor_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_static_real_sdk LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_throwing_branch_else LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(shared_throwing_conditional_fields LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
    nsc_add_integration_script(shared_throwing_delegation_base LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(shared_throwing_destructor_fields_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_throwing_four_fields_original LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "${NSC_WINDOWS_RUNTIME_LIBRARY}" "${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}" "@WORK@")
    nsc_add_integration_script(shared_throwing_imported_base LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(shared_throwing_nested_constructor_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(shared_throwing_value_field_proven LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(shared_weakcount_during_view LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_LIBRARIES_SOURCE_ROOT}")
    nsc_add_integration_script(simd_aggregate_iterator_layout LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta"
        "@WORK@")
    nsc_add_integration_script(simd_mask_complete_matrix LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(simd_mask_conversion LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(simd_mask_float_unsigned LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(simd_mask_index LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(simd_mask_select LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(simd_tuple_binary_roundtrip ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    if(EXISTS "${NSC_REFERENCE_EXAMPLES}/chapter-23/100_stl_algorithm_and_spans/expected-errors/sort_with/Program.ns")
        nsc_add_integration_script(sort_with_binary_original PRECREATE LIBRARIES ARGUMENTS "--compiler"
            "$<TARGET_FILE:nsc>" "--original"
            "${NSC_REFERENCE_EXAMPLES}/chapter-23/100_stl_algorithm_and_spans/expected-errors/sort_with/Program.ns"
            "--core-library" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "--core-metadata"
            "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta" "--collections-library"
            "${NSC_INTEGRATION_LIBRARIES}/Generic.lib" "--collections-metadata"
            "${NSC_INTEGRATION_LIBRARIES}/Generic.nsmeta" "--temp-root" "@WORK@" "--mode" "both" "--asan-clang"
            "${NSC_TEST_ASAN_CLANG_EXECUTABLE}" "--asan-runtime" "${NSC_TEST_ASAN_RUNTIME}")
    endif()
    nsc_add_integration_script(sort_with_binary_semantics PRECREATE LIBRARIES ARGUMENTS "--compiler"
        "$<TARGET_FILE:nsc>" "--original" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sort_with_alias.py"
        "--core-library" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "--core-metadata"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta" "--collections-library"
        "${NSC_INTEGRATION_LIBRARIES}/Generic.lib" "--collections-metadata"
        "${NSC_INTEGRATION_LIBRARIES}/Generic.nsmeta" "--temp-root" "@WORK@" "--mode" "both" "--asan-clang"
        "${NSC_TEST_ASAN_CLANG_EXECUTABLE}" "--asan-runtime" "${NSC_TEST_ASAN_RUNTIME}")
    nsc_add_integration_script(static_ref_readonly_aggregate_alias ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(static_ref_readonly_class_alias ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
    nsc_add_integration_script(string_builder_snapshot ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
        "${NSC_NSLINK_EXECUTABLE}" "--runtime" "${NSC_WINDOWS_RUNTIME_LIBRARY}" "--libraries"
        "${NSC_LIBRARIES_SOURCE_ROOT}" "--work-dir" "@WORK@")
    nsc_add_integration_script(struct_trait_impl_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(sync_yield_break_cleanup LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(thread_array_capture LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(thread_inherited_safety LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(thread_tuple_capture LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
    nsc_add_integration_script(tuple_await_cancel LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(tuple_await_replay LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(tuple_field_layout_dependencies LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(tuple_inline_view_lifetime_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(tuple_partial_initialization LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_delegate_loop_outputs LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_event_loop_outputs LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_namespace_loop_outputs LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_output_parameter_alias LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_output_ref_field LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_output_ref_field_borrowed_parameter LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
        ENVIRONMENT "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib"
        "NSC_VIEW_TEST_EXECUTE_VALID=1" "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_output_ref_field_parameter LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_output_struct_field LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_ref_owner_replacement LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")
    nsc_add_integration_script(view_shadow_identity_vistas LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>" ENVIRONMENT
        "NSC_TEST_CORE_BINARY=${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "NSC_VIEW_TEST_EXECUTE_VALID=1"
        "NSC_TEST_TEMP_ROOT=${CMAKE_CURRENT_BINARY_DIR}")

    add_test(NAME nsc.selfhost.comptime-line-mapping
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selfhost_comptime_line_mapping.py"
            "${NSC_TEST_COMPILER}" "${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/NativeSharp.Core.nsproj"
            "${CMAKE_CURRENT_SOURCE_DIR}/selfhost/nsc/Source/ComptimeProcessor.ns")
    set_tests_properties(nsc.selfhost.comptime-line-mapping PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.thinlto-project-warning COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/thinlto_project_warning.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}|--linker|${NSC_NSLINK_EXECUTABLE}|--runtime|${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-thinlto-project-warning"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.thinlto-project-warning PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.package-restore-backup-cleanup COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_restore_backup_cleanup.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-restore-backup-cleanup"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.package-restore-backup-cleanup PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.package-restore-failed-rollback COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_restore_failed_rollback.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-restore-failed-rollback"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.package-restore-failed-rollback PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.package-restore-changed-source COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_restore_changed_source.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-restore-changed-source"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.package-restore-changed-source PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.content-failed-rollback COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/content_failed_rollback.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}|--linker|${NSC_NSLINK_EXECUTABLE}|--runtime|${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-content-failed-rollback"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.content-failed-rollback PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")
    add_test(NAME nsc.sdk.package-mixed-runtime COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_mixed_runtime.py"
        "-DSCRIPT_ARGUMENTS=--compiler|${NSC_TEST_COMPILER}|--linker|${NSC_NSLINK_EXECUTABLE}|--librarian|${NSC_LLVM_LIB_EXECUTABLE}|--runtime|${NSC_WINDOWS_RUNTIME_LIBRARY}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-mixed-runtime"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
    set_tests_properties(nsc.sdk.package-mixed-runtime PROPERTIES ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY};NSC_LINKER=nslink.exe")

    add_test(
        NAME nsc.debug.codeview-pdb
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
            "-DDEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_pdb/DebugPdb.nsproj"
            "-DDEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-artifact-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugArtifacts.cmake")

    add_test(
        NAME nsc.debug.extreme-o0
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
            "-DDEBUG_EXTREME_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_pdb_extreme"
            "-DDEBUG_CORE_PROJECT=${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core/NativeSharp.Core.nsproj"
            "-DDEBUG_DIAGNOSTICS_PROJECT=${NSC_LIBRARIES_SOURCE_ROOT}/stdlib/NativeSharp.Core.Diagnostics/NativeSharp.Core.Diagnostics.nsproj"
            "-DDEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-extreme-o0-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpExtremeDebugO0.cmake")

    add_test(
        NAME nsc.language.t36-debug-scopes
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            "-DDEBUG_T36_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_scopes_t36/DebugScopesT36.nsproj"
            "-DDEBUG_T36_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-scopes-t36-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugScopesT36.cmake")

    add_test(
        NAME nsc.language.t37-debug-values
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
            "-DLLVM_OBJDUMP=${NSC_LLVM_OBJDUMP_EXECUTABLE}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            "-DRUNTIME_LIBRARY=${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharp.Runtime.Win32.lib"
            "-DNSIMPORTS_FILE=${CMAKE_CURRENT_SOURCE_DIR}/sdk/win64/nativesharp-runtime.nsimports"
            "-DDEBUG_T37_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_values_t37/DebugValuesT37.nsproj"
            "-DDEBUG_T37_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-values-t37-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugValuesT37.cmake")

    add_test(
        NAME nsc.debug.inline-stepping-o0
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DINLINE_DEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/inline_debug/InlineDebug.nsproj"
            "-DINLINE_DEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/inline-debug-o0-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInlineDebugO0.cmake")

    add_test(
        NAME nsc.debug.assembly-stepping-o0
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
            "-DASSEMBLY_DEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asm_debug/AssemblyDebug.nsproj"
            "-DASSEMBLY_DEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/assembly-debug-o0-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAssemblyDebugO0.cmake")

    add_test(
        NAME nsc.assembly.abi-c-cpp-o0
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DCLANG_C=${NSC_TEST_CLANG_EXECUTABLE}"
            "-DCLANG_CXX=${NSC_TEST_CLANGXX_EXECUTABLE}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            "-DASSEMBLY_ABI_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asm_abi"
            "-DASSEMBLY_ABI_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/assembly-abi-o0-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAssemblyAbiO0.cmake")
    # Windows occasionally reports an incorrect child exit status for this freestanding host
    # while many process-heavy CTests run concurrently. The product itself remains correct and
    # repeated isolated runs are stable, so keep the strict 42 check and isolate only this test.
    set_tests_properties(nsc.assembly.abi-c-cpp-o0 PROPERTIES RUN_SERIAL TRUE)

    add_test(
        NAME nsc.item333.win64-vararg-abi
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DCLANG_C=${NSC_TEST_CLANG_EXECUTABLE}"
            "-DCLANG_CXX=${NSC_TEST_CLANGXX_EXECUTABLE}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            "-DVARARG_ABI_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/item333_vararg_abi"
            "-DVARARG_ABI_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/item333-vararg-abi-test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpWin64VarargAbi.cmake")

    # CC1-000: este regex comprueba el banner visible del compilador instalado. La version del
    # compilador viene de project() y el stage exacto se extrae de Version.h para conservar fuentes
    # de verdad unicas sin aceptar una instalacion atrasada. nsc.version.identity comprueba por
    # separado la version SemVer completa y las constantes enlazadas en este build.
    #
    # `[0-9a-f]` y no `.*` a proposito: un @NSC_BUILD_ID@ sin sustituir dejaria la linea vacia, y un
    # `.*` la aceptaria igual.
    file(
        STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/nativesharp/Basic/Version.h"
        NSC_COMPILER_STAGE_DECLARATION
        REGEX "kCompilerStage = \"[0-9]+\"")
    string(
        REGEX REPLACE ".*\"([0-9]+)\".*" "\\1"
        NSC_EXPECTED_COMPILER_STAGE "${NSC_COMPILER_STAGE_DECLARATION}")
    if(NOT NSC_EXPECTED_COMPILER_STAGE MATCHES "^[0-9]+$")
        message(FATAL_ERROR "No se pudo leer kCompilerStage desde Version.h")
    endif()

    add_test(NAME nsc.version COMMAND "${NSC_TEST_COMPILER}" --version)
    set_tests_properties(
        nsc.version
        PROPERTIES PASS_REGULAR_EXPRESSION
            "NativeSharp Compiler ${NSC_COMPILER_RELEASE_VERSION} [(]nsc[)].*Build hash: [0-9a-f][0-9a-f]+")

    add_test(
        NAME nsc.stage25.project-names
        COMMAND "${NSC_TEST_COMPILER}" --check-project-names
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage25/App/App.nsproj)
    set_tests_properties(
        nsc.stage25.project-names
        PROPERTIES PASS_REGULAR_EXPRESSION "project name lookup check: ok")

    add_test(
        NAME nsc.stage26.project-members
        COMMAND "${NSC_TEST_COMPILER}" --check-project-members
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage26/App/App.nsproj)
    set_tests_properties(
        nsc.stage26.project-members
        PROPERTIES PASS_REGULAR_EXPRESSION "project member binding check: ok")


    add_test(
        NAME nsc.stage27.project-method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --check-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage27/App/Stage27App.nsproj)
    set_tests_properties(
        nsc.stage27.project-method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

    add_test(
        NAME nsc.stage28.project-constructions
        COMMAND "${NSC_TEST_COMPILER}" --check-project-constructions
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage28/App/Stage28App.nsproj)
    set_tests_properties(
        nsc.stage28.project-constructions
        PROPERTIES PASS_REGULAR_EXPRESSION "project construction semantic check: ok")

    add_test(
        NAME nsc.stage29.project-layouts
        COMMAND "${NSC_TEST_COMPILER}" --check-project-layouts
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage29/App/Stage29App.nsproj)
    set_tests_properties(
        nsc.stage29.project-layouts
        PROPERTIES PASS_REGULAR_EXPRESSION "project object layout check: ok")

    add_test(
        NAME nsc.stage30.project-oop-llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage30/App/Stage30App.nsproj)
    set_tests_properties(
        nsc.stage30.project-oop-llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE30_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage30_example.obj)
    add_test(
        NAME nsc.stage30.project-oop-object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage30/App/Stage30App.nsproj
            -O2 -o ${NSC_STAGE30_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage30.project-oop-object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage31.generalized-receivers
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage31/App/Stage31App.nsproj)
    set_tests_properties(
        nsc.stage31.generalized-receivers
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    add_test(
        NAME nsc.stage31.receiver-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage31/App/Stage31App.nsproj)
    set_tests_properties(
        nsc.stage31.receiver-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "receiver=explicit-object")

    add_test(
        NAME nsc.stage32.inheritance-graph
        COMMAND "${NSC_TEST_COMPILER}" --check-project-inheritance
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage32/App/Stage32App.nsproj)
    set_tests_properties(
        nsc.stage32.inheritance-graph
        PROPERTIES PASS_REGULAR_EXPRESSION "project inheritance check: ok.*4 classes.*3 base edges")

    add_test(
        NAME nsc.stage33.constructor-chaining
        COMMAND "${NSC_TEST_COMPILER}" --check-project-constructions
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage33/App/Stage33App.nsproj)
    set_tests_properties(
        nsc.stage33.constructor-chaining
        PROPERTIES PASS_REGULAR_EXPRESSION "project construction semantic check: ok")

    add_test(
        NAME nsc.stage33.inheritance-layout
        COMMAND "${NSC_TEST_COMPILER}" --check-project-layouts
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage33/App/Stage33App.nsproj)
    set_tests_properties(
        nsc.stage33.inheritance-layout
        PROPERTIES PASS_REGULAR_EXPRESSION "project object layout check: ok")

    add_test(
        NAME nsc.stage33.inheritance-llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage33/App/Stage33App.nsproj)
    set_tests_properties(
        nsc.stage33.inheritance-llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    add_test(
        NAME nsc.stage34.virtual-dispatch
        COMMAND "${NSC_TEST_COMPILER}" --check-project-virtual-dispatch
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage34/App/Stage34App.nsproj)
    set_tests_properties(
        nsc.stage34.virtual-dispatch
        PROPERTIES PASS_REGULAR_EXPRESSION "project virtual dispatch check: ok.*2 virtual methods")

    add_test(
        NAME nsc.stage34.virtual-llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage34/App/Stage34App.nsproj)
    set_tests_properties(
        nsc.stage34.virtual-llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE34_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage34_virtual_example.obj)
    add_test(
        NAME nsc.stage34.virtual-object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage34/App/Stage34App.nsproj
            -O2 -o ${NSC_STAGE34_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage34.virtual-object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage37.method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --check-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage37/App/Stage37App.nsproj)
    set_tests_properties(
        nsc.stage37.method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

    add_test(
        NAME nsc.stage37.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage37/App/Stage37App.nsproj)
    set_tests_properties(
        nsc.stage37.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "abi=.*static,p0:builtin:int")

    add_test(
        NAME nsc.stage37.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage37/App/Stage37App.nsproj)
    set_tests_properties(
        nsc.stage37.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE37_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage37_static_example.obj)
    add_test(
        NAME nsc.stage37.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage37/App/Stage37App.nsproj
            -O2 -o ${NSC_STAGE37_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage37.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage35-recovery.destruction
        COMMAND "${NSC_TEST_COMPILER}" --check-project-destruction
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage35-recovery.destruction
        PROPERTIES PASS_REGULAR_EXPRESSION "project destruction semantic check: ok")

    add_test(
        NAME nsc.stage35-recovery.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage35-recovery.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "destruction=dynamic-descriptor")

    add_test(
        NAME nsc.stage35-recovery.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage35-recovery.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE35_RECOVERY_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage35_recovery_example.obj)
    add_test(
        NAME nsc.stage35-recovery.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj
            -O2 -o ${NSC_STAGE35_RECOVERY_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage35-recovery.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    set(NSC_DICTIONARY_STRING_UPDATE_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dictionary_string_update/DictionaryStringUpdate.nsproj")
    add_test(
        NAME nsc.sdk.dictionary-string-update
        COMMAND cmake
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DICTIONARY_STRING_UPDATE_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/dictionary-string-update"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
    set_tests_properties(nsc.sdk.dictionary-string-update PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.sdk.dictionary-string-lifetime
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dictionary_string_lifetime/DictionaryStringLifetime.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/dictionary-string-lifetime"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
    set_tests_properties(nsc.sdk.dictionary-string-lifetime PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.sdk.sorted-list-string-lifetime
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sorted_list_string_lifetime/SortedListStringLifetime.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/sorted-list-string-lifetime"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
    set_tests_properties(nsc.sdk.sorted-list-string-lifetime PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY}")

    set(NSC_DETERMINISTIC_MATH_BOUNDARIES_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/deterministic_math_boundaries/DeterministicMathBoundaries.nsproj")
    add_test(
        NAME nsc.sdk.deterministic-math-boundaries
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DETERMINISTIC_MATH_BOUNDARIES_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/deterministic-math-boundaries"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDeterministicMathBoundaries.cmake")
    set_tests_properties(nsc.sdk.deterministic-math-boundaries PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    set(NSC_OPERATOR_IN_AGGREGATE_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate/OperatorInAggregate.nsproj")
    add_test(
        NAME nsc.compiler.operator-in-aggregate
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_OPERATOR_IN_AGGREGATE_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/operator-in-aggregate"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyOperatorInAggregate.cmake")
    add_test(NAME nsc.compiler.operator-in-aggregate-binary
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate_binary.py"
            "${NSC_TEST_COMPILER}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate/PairIn.ns")

    set(NSC_DECIMAL_STACKALLOC_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_stackalloc/DecimalStackalloc.nsproj")
    add_test(
        NAME nsc.compiler.decimal-stackalloc
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DECIMAL_STACKALLOC_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-stackalloc"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalStackalloc.cmake")

    set(NSC_DECIMAL_FIXED_ARRAY_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_fixed_array/DecimalFixedArray.nsproj")
    add_test(
        NAME nsc.compiler.decimal-fixed-array
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DECIMAL_FIXED_ARRAY_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-fixed-array"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalFixedArray.cmake")

    set(NSC_DECIMAL_GENERIC_ARRAY_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_generic_array/DecimalGenericArray.nsproj")
    add_test(
        NAME nsc.compiler.decimal-generic-array
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DECIMAL_GENERIC_ARRAY_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-generic-array"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

    add_test(
        NAME nsc.compiler.decimal-scaled-equality
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_scaled_equality/DecimalScaledEquality.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-scaled-equality"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

    add_test(
        NAME nsc.compiler.decimal-ordering
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_ordering/DecimalOrdering.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-ordering"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-ordering PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-ordering-bits
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_ordering_bits/DecimalOrderingBits.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-ordering-bits"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-ordering-bits PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-to-integer-wide
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_to_integer_wide/DecimalToIntegerWide.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-to-integer-wide"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

    add_test(
        NAME nsc.compiler.decimal-to-floating-wide
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_to_floating_wide/DecimalToFloatingWide.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-to-floating-wide"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

    add_test(
        NAME nsc.compiler.floating-to-decimal-wide
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_float_conversion.py"
            --compiler "${NSC_TEST_COMPILER}"
            --linker nslink.exe
            --runtime "${NSC_WINDOWS_RUNTIME_LIBRARY}"
            --work-dir "${CMAKE_CURRENT_BINARY_DIR}/floating-to-decimal-wide")

    set(NSC_GLOBAL_LAMBDA_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/global_lambda/GlobalLambda.nsproj")
    add_test(
        NAME nsc.compiler.global-lambda
        COMMAND cmake
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_GLOBAL_LAMBDA_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/global-lambda"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGlobalLambda.cmake")
    set_tests_properties(nsc.compiler.global-lambda PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    set(NSC_DECIMAL_LITERAL_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_literal_exactness/DecimalLiteralExactness.nsproj")
    add_test(
        NAME nsc.compiler.decimal-literal-exactness
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_DECIMAL_LITERAL_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-literal-exactness"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalLiteralExactness.cmake")

    set(NSC_SATURATING_INT_ADD_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_add/SaturatingIntAdd.nsproj")
    add_test(
        NAME nsc.compiler.saturating-int-add
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_SATURATING_INT_ADD_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-add"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntAdd.cmake")

    add_test(
        NAME nsc.compiler.saturating-int-sub
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_sub/SaturatingIntSub.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-sub"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntSub.cmake")

    add_test(
        NAME nsc.compiler.saturating-int-mul
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_mul/SaturatingIntMul.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-mul"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntMul.cmake")

    add_test(
        NAME nsc.compiler.saturating-int-div
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_div"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-div"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntDiv.cmake")

    add_test(
        NAME nsc.compiler.saturating-int-neg
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_neg/SaturatingIntNeg.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-neg"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntNeg.cmake")

    set(NSC_SATURATING_NARROW_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_narrow/SaturatingNarrow.nsproj")
    add_test(
        NAME nsc.compiler.saturating-narrow
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_SATURATING_NARROW_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-narrow"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingNarrow.cmake")

    set(NSC_SIGNED_I128_DIVISION_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_division/SignedI128Division.nsproj")
    add_test(
        NAME nsc.compiler.signed-i128-division
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_SIGNED_I128_DIVISION_PROJECT}"
            "-DZERO_PROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_division/Zero.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-division"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySignedI128Division.cmake")

    add_test(
        NAME nsc.compiler.signed-i128-divisor-edge
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_divisor_observe"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-divisor-edge"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyI128Divisor.cmake")
    set_tests_properties(nsc.compiler.signed-i128-divisor-edge PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.signed-i128-remainder
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_remainder_observe"
            "-DSMALL_FIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_small_remainder_control"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-remainder"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyI128Remainder.cmake")
    set_tests_properties(nsc.compiler.signed-i128-remainder PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.unsigned-i128-division
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unsigned_i128_division"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/unsigned-i128-division"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyUnsignedI128Division.cmake")
    set_tests_properties(nsc.compiler.unsigned-i128-division PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.unsigned-i128-remainder
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unsigned_i128_remainder"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/unsigned-i128-remainder"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyUnsignedI128Division.cmake")
    set_tests_properties(nsc.compiler.unsigned-i128-remainder PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-signed-add-sub
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_signed_add_sub/Probe.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-signed-add-sub"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-signed-add-sub PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-saturating-scalezero
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_saturating_scalezero/Probe.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-saturating-scalezero"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-saturating-scalezero PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-wide-add-sub
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_wide_add_sub/Probe.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-wide-add-sub"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-wide-add-sub PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-exact-scale-reduction
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_exact_scale_reduction/Probe.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-exact-scale-reduction"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
    set_tests_properties(nsc.compiler.decimal-exact-scale-reduction PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-zero-scale-checked
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_zero_scale_checked"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-zero-scale-checked"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalZeroScaleChecked.cmake")
    set_tests_properties(nsc.compiler.decimal-zero-scale-checked PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-reduced-zero-checked
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_reduced_zero_checked"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-reduced-zero-checked"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalZeroScaleChecked.cmake")
    set_tests_properties(nsc.compiler.decimal-reduced-zero-checked PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-inexact-checked
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_inexact_checked"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-inexact-checked"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalInexactChecked.cmake")
    set_tests_properties(nsc.compiler.decimal-inexact-checked PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-saturating-inexact
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_saturating_inexact"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-saturating-inexact"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalSaturatingInexact.cmake")
    set_tests_properties(nsc.compiler.decimal-saturating-inexact PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.decimal-multiply-divide
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_mul_div_observe"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-multiply-divide"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalMulDivObserve.cmake")
    set_tests_properties(nsc.compiler.decimal-multiply-divide PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.checked-i128-add
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_add"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-add"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Add.cmake")

    add_test(
        NAME nsc.compiler.checked-i128-sub
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_sub"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-sub"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Sub.cmake")

    add_test(
        NAME nsc.compiler.checked-i128-mul
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_mul"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-mul"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Mul.cmake")

    add_test(
        NAME nsc.compiler.checked-i128-div
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_div"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-div"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Div.cmake")

    add_test(
        NAME nsc.compiler.checked-i128-cast-int
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_cast"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-cast-int"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Cast.cmake")

    add_test(
        NAME nsc.compiler.checked-i128-neg
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_neg"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-neg"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Neg.cmake")

    add_test(
        NAME nsc.compiler.struct-trait-impl
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/struct_trait_impl"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/struct-trait-impl"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyStructTraitImpl.cmake")

    set(NSC_GENERIC_DELEGATE_RETURN_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_delegate_return/GenericDelegateReturn.nsproj")
    add_test(
        NAME nsc.compiler.generic-delegate-return
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_GENERIC_DELEGATE_RETURN_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/generic-delegate-return"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGenericDelegateReturn.cmake")

    add_test(
        NAME nsc.compiler.generic-nested-namespace-alias
        COMMAND cmake
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_nested_namespace_alias/Probe.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/generic-nested-namespace-alias"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=nslink.exe"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGenericNestedNamespaceAlias.cmake")
    set_tests_properties(nsc.compiler.generic-nested-namespace-alias PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(
        NAME nsc.compiler.derive-ignore-equality
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derive_ignore_equality/DeriveIgnoreEquality.nsproj"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/derive-ignore-equality"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDeriveIgnoreEquality.cmake")

    set(NSC_FIXED_MATRIX_CONST_FORWARD_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/FixedMatrixConstForward.nsproj")
    set(NSC_FIXED_MATRIX_INVALID_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/InvalidConst.nsproj")
    set(NSC_FIXED_MATRIX_INVALID_OPEN_PROJECT
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/InvalidOpenType.nsproj")
    add_test(
        NAME nsc.compiler.fixed-matrix-const-forward
        COMMAND "${CMAKE_COMMAND}"
            "-DNSC_EXECUTABLE=${NSC_TEST_COMPILER}"
            "-DPROJECT_FILE=${NSC_FIXED_MATRIX_CONST_FORWARD_PROJECT}"
            "-DINVALID_PROJECT_FILE=${NSC_FIXED_MATRIX_INVALID_PROJECT}"
            "-DINVALID_OPEN_PROJECT_FILE=${NSC_FIXED_MATRIX_INVALID_OPEN_PROJECT}"
            "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/fixed-matrix-const-forward"
            "-DRUNTIME_LIBRARY=${NSC_WINDOWS_RUNTIME_LIBRARY}"
            "-DNSLINK_EXECUTABLE=${NSC_NSLINK_EXECUTABLE}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyFixedMatrixConstForward.cmake")

    # NSC-LIMIT-007. La entrada de driver de la fase de constraints, ejercitada de verdad.
    #
    # Una fase sin prueba de ctest solo existe para quien lee el codigo: la revision encontro que
    # `--check-project-generic-constraints` no la tenia, y de paso que la bandera no era una fase
    # sino un alias de la de cuerpos. Las dos cosas se arreglaron; esto es lo que sostiene la
    # segunda, porque la fixture c44 tiene cuerpos --y si la bandera volviera a arrastrarlos, un
    # fallo de cuerpos se veria aqui como un fallo de constraints.
    add_test(
        NAME nsc.cc1.generic-constraints
        COMMAND "${NSC_TEST_COMPILER}" --check-project-generic-constraints
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/cc1/c44_constraints_genericos/c44_constraints_genericos.nsproj)
    set_tests_properties(
        nsc.cc1.generic-constraints
        PROPERTIES PASS_REGULAR_EXPRESSION "project generic constraint check: ok \\(0 violations\\)")

    add_test(
        NAME nsc.stage36-recovery.interfaces
        COMMAND "${NSC_TEST_COMPILER}" --check-project-interfaces
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage36-recovery.interfaces
        PROPERTIES PASS_REGULAR_EXPRESSION "project interface semantic check: ok")

    add_test(
        NAME nsc.stage36-recovery.interface-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-interfaces
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage36-recovery.interface-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "interface type:Stage36RecoveryApp::Stage36.Demo.IAdvanced")

    add_test(
        NAME nsc.stage36-recovery.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage36-recovery.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "interface-instance-call")

    add_test(
        NAME nsc.stage36-recovery.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
    set_tests_properties(
        nsc.stage36-recovery.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE36_RECOVERY_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage36_recovery_example.obj)
    add_test(
        NAME nsc.stage36-recovery.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj
            -O2 -o ${NSC_STAGE36_RECOVERY_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage36-recovery.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(NAME nsc.visibility.internal-static-type
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/internal_static_type_visibility.py"
            "${NSC_TEST_COMPILER}")

    add_test(
        NAME nsc.stage38.method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --check-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage38/App/Stage38App.nsproj)
    set_tests_properties(
        nsc.stage38.method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

    add_test(
        NAME nsc.stage38.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage38/App/Stage38App.nsproj)
    set_tests_properties(
        nsc.stage38.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "op_Addition")

    add_test(
        NAME nsc.stage38.interface-dispatch
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage38/App/Stage38App.nsproj)
    set_tests_properties(
        nsc.stage38.interface-dispatch
        PROPERTIES PASS_REGULAR_EXPRESSION "interface-instance-call")

    add_test(
        NAME nsc.stage38.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage38/App/Stage38App.nsproj)
    set_tests_properties(
        nsc.stage38.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE38_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage38_example.obj)
    add_test(
        NAME nsc.stage38.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage38/App/Stage38App.nsproj
            -O2 -o ${NSC_STAGE38_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage38.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage39.method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage39/App/Stage39App.nsproj)
    set_tests_properties(
        nsc.stage39.method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "runtime-type-bindings=")

    add_test(
        NAME nsc.stage39.hir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-hir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage39/App/Stage39App.nsproj)
    set_tests_properties(
        nsc.stage39.hir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "runtime-type-test")

    add_test(
        NAME nsc.stage39.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage39/App/Stage39App.nsproj)
    set_tests_properties(
        nsc.stage39.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "checked-reference-cast")

    add_test(
        NAME nsc.stage39.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage39/App/Stage39App.nsproj)
    set_tests_properties(
        nsc.stage39.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE39_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage39_example.obj)
    add_test(
        NAME nsc.stage39.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage39/App/Stage39App.nsproj
            -O2 -o ${NSC_STAGE39_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage39.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage40.members
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-members
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj)
    set_tests_properties(
        nsc.stage40.members
        PROPERTIES PASS_REGULAR_EXPRESSION "kind=struct")

    add_test(
        NAME nsc.stage40.layouts
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-layouts
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj)
    set_tests_properties(
        nsc.stage40.layouts
        PROPERTIES PASS_REGULAR_EXPRESSION "struct-values=3")

    add_test(
        NAME nsc.stage40.hir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-hir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj)
    set_tests_properties(
        nsc.stage40.hir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "local-address")

    add_test(
        NAME nsc.stage40.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj)
    set_tests_properties(
        nsc.stage40.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "abi=win64-direct")

    add_test(
        NAME nsc.stage40.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj)
    set_tests_properties(
        nsc.stage40.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE40_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage40_example.obj)
    add_test(
        NAME nsc.stage40.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage40/App/Stage40App.nsproj
            -O2 -o ${NSC_STAGE40_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage40.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage42.method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage42/App/Stage42App.nsproj)
    set_tests_properties(
        nsc.stage42.method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "delegate-bindings=6.*event-bindings=3")

    add_test(
        NAME nsc.stage42.hir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-hir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage42/App/Stage42App.nsproj)
    set_tests_properties(
        nsc.stage42.hir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "delegate-create.*event-invoke")

    add_test(
        NAME nsc.stage42.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage42/App/Stage42App.nsproj)
    set_tests_properties(
        nsc.stage42.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "delegate-invoke.*event-remove")

    add_test(
        NAME nsc.stage42.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage42/App/Stage42App.nsproj)
    set_tests_properties(
        nsc.stage42.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE42_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage42_example.obj)
    add_test(
        NAME nsc.stage42.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage42/App/Stage42App.nsproj
            -O2 -o ${NSC_STAGE42_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage42.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage43.method-bodies
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-method-bodies
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage43/App/Stage43App.nsproj)
    set_tests_properties(
        nsc.stage43.method-bodies
        PROPERTIES PASS_REGULAR_EXPRESSION "lambda-bindings=10.*captures=2")

    add_test(
        NAME nsc.stage43.hir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-hir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage43/App/Stage43App.nsproj)
    set_tests_properties(
        nsc.stage43.hir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "lambda-create.*closure-capture-value")

    add_test(
        NAME nsc.stage43.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage43/App/Stage43App.nsproj)
    set_tests_properties(
        nsc.stage43.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "lambda-body captures=2.*closure-capture-load")

    add_test(
        NAME nsc.stage43.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage43/App/Stage43App.nsproj)
    set_tests_properties(
        nsc.stage43.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE43_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage43_example.obj)
    add_test(
        NAME nsc.stage43.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage43/App/Stage43App.nsproj
            -O2 -o ${NSC_STAGE43_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage43.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(
        NAME nsc.stage44.generics
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-generics
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage44/App/Stage44App.nsproj)
    set_tests_properties(
        nsc.stage44.generics
        PROPERTIES PASS_REGULAR_EXPRESSION "templates=5 specializations=7.*Identity__g1__long")

    add_test(
        NAME nsc.stage44.hir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-hir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage44/App/Stage44App.nsproj)
    set_tests_properties(
        nsc.stage44.hir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "generic-specialization=.*Identity``1<int>")

    add_test(
        NAME nsc.stage44.mir-dump
        COMMAND "${NSC_TEST_COMPILER}" --dump-project-oop-mir
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage44/App/Stage44App.nsproj)
    set_tests_properties(
        nsc.stage44.mir-dump
        PROPERTIES PASS_REGULAR_EXPRESSION "generic-specialization=.*Identity``1<long>")

    add_test(
        NAME nsc.stage44.llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-project-oop-llvm
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage44/App/Stage44App.nsproj)
    set_tests_properties(
        nsc.stage44.llvm
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

    set(NSC_STAGE44_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage44_example.obj)
    add_test(
        NAME nsc.stage44.object
        COMMAND "${NSC_TEST_COMPILER}" --emit-project-oop-obj
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/project_stage44/App/Stage44App.nsproj
            -O2 -o ${NSC_STAGE44_OBJECT} --verbose)
    set_tests_properties(
        nsc.stage44.object
        PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x8664")

    add_test(NAME nsc.target COMMAND "${NSC_TEST_COMPILER}" --print-target)
    add_test(NAME nsc.codegen-target COMMAND "${NSC_TEST_COMPILER}" --print-codegen)
    set_tests_properties(nsc.codegen-target PROPERTIES PASS_REGULAR_EXPRESSION "0x8664")

    add_test(NAME nsc.llvm-pipeline-o2 COMMAND "${NSC_TEST_COMPILER}" --print-llvm-pipeline -O2)
    set_tests_properties(nsc.llvm-pipeline-o2 PROPERTIES PASS_REGULAR_EXPRESSION "default<O2>")
    set_tests_properties(nsc.target PROPERTIES PASS_REGULAR_EXPRESSION "x86_64-pc-windows-msvc")

    add_test(NAME nsc.runtime-dump COMMAND "${NSC_TEST_COMPILER}" --dump-runtime-llvm)
    set_tests_properties(nsc.runtime-dump PROPERTIES PASS_REGULAR_EXPRESSION "define void @__nativesharp_start")

    add_test(NAME nsc.linker-info COMMAND "${NSC_TEST_COMPILER}" --print-linker)
    # --print-linker describes the selected PE/COFF toolchain. The executable may be lld-link or
    # NSLink, so the integration contract must validate the backend flavor instead of one provider.
    set_tests_properties(
        nsc.linker-info
        PROPERTIES PASS_REGULAR_EXPRESSION "flavor: Windows COFF/PE")

    set(NSC_INTEGRATION_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration)

    add_test(NAME nsc.integration.full COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    add_test(NAME nsc.integration.control-flow COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
    add_test(NAME nsc.integration.memory-types COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/memory_types.ns)
    add_test(NAME nsc.integration.hir-features COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
    add_test(NAME nsc.integration.mir-features COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
    add_test(NAME nsc.integration.cfg-features COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
    add_test(
        NAME nsc.integration.dominance-features
        COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
    add_test(
        NAME nsc.integration.ssa-features
        COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
    add_test(
        NAME nsc.integration.pass-features
        COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
    add_test(NAME nsc.integration.library-check COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/library_unit.ns)

    add_test(NAME nsc.invalid.program-missing-main COMMAND "${NSC_TEST_COMPILER}" ${NSC_INTEGRATION_DIR}/valid/library_unit.ns)
    set_tests_properties(nsc.invalid.program-missing-main PROPERTIES WILL_FAIL TRUE)

    add_test(NAME nsc.dump-tokens COMMAND "${NSC_TEST_COMPILER}" --dump-tokens ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.dump-tokens PROPERTIES PASS_REGULAR_EXPRESSION "KwExtern.*KwC")

    add_test(NAME nsc.dump-ast COMMAND "${NSC_TEST_COMPILER}" --dump-ast ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.dump-ast PROPERTIES PASS_REGULAR_EXPRESSION "CompilationUnit")

    add_test(NAME nsc.dump-symbols COMMAND "${NSC_TEST_COMPILER}" --dump-symbols ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.dump-symbols PROPERTIES PASS_REGULAR_EXPRESSION "module\\[1\\] full_frontend")

    add_test(NAME nsc.dump-sema COMMAND "${NSC_TEST_COMPILER}" --dump-sema ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(
        nsc.dump-sema
        PROPERTIES PASS_REGULAR_EXPRESSION "full_frontend::Native.GetCurrentProcessId")

    add_test(NAME nsc.dump-hir COMMAND "${NSC_TEST_COMPILER}" --dump-hir ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.dump-hir PROPERTIES PASS_REGULAR_EXPRESSION "__nsc_function_full_frontend.3A.3A__Main")

    add_test(NAME nsc.dump-hir-features COMMAND "${NSC_TEST_COMPILER}" --dump-hir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
    set_tests_properties(
        nsc.dump-hir-features
        PROPERTIES PASS_REGULAR_EXPRESSION "compound-store type=builtin:byte op=Plus")

    add_test(NAME nsc.verify-hir COMMAND "${NSC_TEST_COMPILER}" --verify-hir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
    set_tests_properties(nsc.verify-hir PROPERTIES PASS_REGULAR_EXPRESSION "project OOP HIR check: ok")

    add_test(NAME nsc.dump-mir COMMAND "${NSC_TEST_COMPILER}" --dump-mir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
    set_tests_properties(nsc.dump-mir PROPERTIES PASS_REGULAR_EXPRESSION "project.oop.mir")

    add_test(NAME nsc.verify-mir COMMAND "${NSC_TEST_COMPILER}" --verify-mir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
    set_tests_properties(nsc.verify-mir PROPERTIES PASS_REGULAR_EXPRESSION "project OOP MIR check: ok")

    add_test(NAME nsc.dump-mir-features COMMAND "${NSC_TEST_COMPILER}" --dump-mir ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
    set_tests_properties(
        nsc.dump-mir-features
        PROPERTIES PASS_REGULAR_EXPRESSION "raw-element-address type=builtin:int")

    add_test(NAME nsc.verify-mir-features COMMAND "${NSC_TEST_COMPILER}" --verify-mir ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
    set_tests_properties(nsc.verify-mir-features PROPERTIES PASS_REGULAR_EXPRESSION "project OOP MIR check: ok")

    add_test(NAME nsc.dump-cfg COMMAND "${NSC_TEST_COMPILER}" --dump-cfg ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
    set_tests_properties(nsc.dump-cfg PROPERTIES PASS_REGULAR_EXPRESSION "cfg.module")

    add_test(NAME nsc.verify-cfg COMMAND "${NSC_TEST_COMPILER}" --verify-cfg ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
    set_tests_properties(nsc.verify-cfg PROPERTIES PASS_REGULAR_EXPRESSION "CFG verification: ok")

    add_test(NAME nsc.dump-cfg-features COMMAND "${NSC_TEST_COMPILER}" --dump-cfg ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
    set_tests_properties(
        nsc.dump-cfg-features
        PROPERTIES PASS_REGULAR_EXPRESSION "cfg_features[$]3A[$]3A__Select[^@]*while[.]cond[.][0-9]+. preds=[[]bb0, bb[0-9]+")

    add_test(NAME nsc.verify-cfg-features COMMAND "${NSC_TEST_COMPILER}" --verify-cfg ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
    set_tests_properties(nsc.verify-cfg-features PROPERTIES PASS_REGULAR_EXPRESSION "CFG verification: ok")

    add_test(
        NAME nsc.dump-dominance
        COMMAND "${NSC_TEST_COMPILER}" --dump-dominance ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
    set_tests_properties(nsc.dump-dominance PROPERTIES PASS_REGULAR_EXPRESSION "dominance.module")

    add_test(
        NAME nsc.verify-dominance
        COMMAND "${NSC_TEST_COMPILER}" --verify-dominance ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
    set_tests_properties(
        nsc.verify-dominance
        PROPERTIES PASS_REGULAR_EXPRESSION "Dominance verification: ok")

    add_test(
        NAME nsc.dump-ssa
        COMMAND "${NSC_TEST_COMPILER}" --dump-ssa ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
    set_tests_properties(nsc.dump-ssa PROPERTIES PASS_REGULAR_EXPRESSION "ssa_features[$]3A[$]3A__Main phis=[1-9]")

    add_test(
        NAME nsc.verify-ssa
        COMMAND "${NSC_TEST_COMPILER}" --verify-ssa ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
    set_tests_properties(nsc.verify-ssa PROPERTIES PASS_REGULAR_EXPRESSION "SSA verification: ok")

    add_test(
        NAME nsc.dump-opt
        COMMAND "${NSC_TEST_COMPILER}" --dump-opt ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
    set_tests_properties(nsc.dump-opt PROPERTIES PASS_REGULAR_EXPRESSION "optimized.ssa.module")

    add_test(
        NAME nsc.verify-opt
        COMMAND "${NSC_TEST_COMPILER}" --verify-opt ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
    set_tests_properties(nsc.verify-opt PROPERTIES PASS_REGULAR_EXPRESSION "Optimization verification: ok")

    add_test(
        NAME nsc.dump-pass-pipeline
        COMMAND "${NSC_TEST_COMPILER}" --dump-pass-pipeline ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
    set_tests_properties(nsc.dump-pass-pipeline PROPERTIES PASS_REGULAR_EXPRESSION "pass.pipeline")

    add_test(
        NAME nsc.dump-llvm
        COMMAND "${NSC_TEST_COMPILER}" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.dump-llvm PROPERTIES PASS_REGULAR_EXPRESSION "target triple = \"x86_64-pc-windows-msvc\"")

    add_test(
        NAME nsc.verify-llvm
        COMMAND "${NSC_TEST_COMPILER}" --verify-llvm ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
    set_tests_properties(nsc.verify-llvm PROPERTIES PASS_REGULAR_EXPRESSION "LLVM verification: ok")

    add_test(
        NAME nsc.dump-llvm-opt-o2
        COMMAND "${NSC_TEST_COMPILER}" --dump-llvm-opt ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2)
    set_tests_properties(nsc.dump-llvm-opt-o2 PROPERTIES PASS_REGULAR_EXPRESSION "ret i32 40")

    add_test(
        NAME nsc.dump-llvm-raw-with-o2
        COMMAND "${NSC_TEST_COMPILER}" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2)
    set_tests_properties(
        nsc.dump-llvm-raw-with-o2
        PROPERTIES PASS_REGULAR_EXPRESSION "call i32 @.__nsc_function_llvm_optimization_features.3A.3A__Square")

    add_test(
        NAME nsc.verify-llvm-opt-o3
        COMMAND "${NSC_TEST_COMPILER}" --verify-llvm-opt ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns -O3)
    set_tests_properties(
        nsc.verify-llvm-opt-o3
        PROPERTIES PASS_REGULAR_EXPRESSION "LLVM optimization verification: ok")

    add_test(
        NAME nsc.dump-llvm-phi
        COMMAND "${NSC_TEST_COMPILER}" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
    set_tests_properties(nsc.dump-llvm-phi PROPERTIES PASS_REGULAR_EXPRESSION "phi i1")

    add_test(
        NAME nsc.verify-llvm-features
        COMMAND "${NSC_TEST_COMPILER}" --verify-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns)
    set_tests_properties(nsc.verify-llvm-features PROPERTIES PASS_REGULAR_EXPRESSION "LLVM verification: ok")

    add_test(
        NAME nsc.dump-llvm-traps
        COMMAND "${NSC_TEST_COMPILER}" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns)
    set_tests_properties(nsc.dump-llvm-traps PROPERTIES PASS_REGULAR_EXPRESSION "__nativesharp_trap")

    add_test(
        NAME nsc.emit-exe
        COMMAND "${NSC_TEST_COMPILER}" --emit-exe ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns
            -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage19_integration.exe)
    set_tests_properties(nsc.emit-exe PROPERTIES PASS_REGULAR_EXPRESSION "PE executable emission: ok")

    add_test(
        NAME nsc.emit-exe-o2
        COMMAND "${NSC_TEST_COMPILER}" --emit-exe ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2
            -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage20_o2.exe)
    set_tests_properties(nsc.emit-exe-o2 PROPERTIES PASS_REGULAR_EXPRESSION "optimization: O2")

    add_test(
        NAME nsc.invalid.optimization-level
        COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns -O4)
    set_tests_properties(nsc.invalid.optimization-level PROPERTIES WILL_FAIL TRUE)

    add_test(
        NAME nsc.invalid.unresolved-link
        COMMAND "${NSC_TEST_COMPILER}" --emit-exe ${NSC_INTEGRATION_DIR}/invalid/linker_unresolved_symbol.ns
            -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage19_unresolved.exe)
    set_tests_properties(nsc.invalid.unresolved-link PROPERTIES WILL_FAIL TRUE)

    add_test(NAME nsc.invalid.unknown COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/invalid/unknown_identifier.ns)
    set_tests_properties(nsc.invalid.unknown PROPERTIES WILL_FAIL TRUE)

    add_test(NAME nsc.invalid.bounds COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/invalid/bounds.ns)
    set_tests_properties(nsc.invalid.bounds PROPERTIES WILL_FAIL TRUE)

    add_test(NAME nsc.invalid.bool-condition COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/invalid/bool_condition.ns)
    set_tests_properties(nsc.invalid.bool-condition PROPERTIES WILL_FAIL TRUE)

    add_test(NAME nsc.invalid.missing-return COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/invalid/missing_return.ns)
    set_tests_properties(nsc.invalid.missing-return PROPERTIES WILL_FAIL TRUE)

    add_test(
        NAME nsc.invalid.llvm-reserved-runtime
        COMMAND "${NSC_TEST_COMPILER}" --check ${NSC_INTEGRATION_DIR}/invalid/llvm_reserved_runtime.ns)
    set_tests_properties(nsc.invalid.llvm-reserved-runtime PROPERTIES WILL_FAIL TRUE)

    # Snapshot loading in the frontend requires the codec in nsc_precompiled.
    # These test executables exercise that path and must link the provider.
    foreach(snapshot_test IN ITEMS
        nsc_explicit_field_alignment_tests
        nsc_flexible_array_tests
        nsc_forceinline_modifier_tests
        nsc_implicit_legacy_language_semantics_tests
        nsc_implicit_language_feature_recognition_tests
        nsc_inlining_modifier_tests
        nsc_integrated_assembly_mir_tests
        nsc_item395_mir_layout_abi_tests
        nsc_item396_mir_ownership_cleanup_tests
        nsc_item397_mir_exception_flow_tests
        nsc_item398_mir_generics_interfaces_tests
        nsc_item399_llvm_backend_encapsulation_tests
        nsc_macro_a_oop_tests
        nsc_multidimensional_index_tests
        nsc_namespace_function_body_tests
        nsc_namespace_function_entry_tests
        nsc_namespace_function_hir_tests
        nsc_namespace_function_identity_tests
        nsc_namespace_function_llvm_tests
        nsc_namespace_function_lookup_tests
        nsc_namespace_function_mir_tests
        nsc_namespace_function_model_tests
        nsc_namespace_function_signature_tests
        nsc_noinline_modifier_tests
        nsc_language_t11_comptime_integration_tests
        nsc_language_t11_f01_typed_introspection_tests
        nsc_language_t11_f02_user_attributes_tests
        nsc_language_t11_f04_hygienic_macros_tests
        nsc_language_t11_f05_comptime_capabilities_tests
        nsc_language_t11_f06_comptime_diagnostics_tests
        nsc_offsetof_tests
        nsc_partial_class_aggregation_tests
        nsc_project_callable_result_merger_ordinal_tests
        nsc_project_compilation_tests
        nsc_project_construction_model_tests
        nsc_project_member_model_tests
        nsc_project_member_ownership_cache_tests
        nsc_project_member_type_worklist_tests
        nsc_project_method_body_model_tests
        nsc_project_name_lookup_tests
        nsc_project_object_layout_model_tests
        nsc_project_oop_lowering_tests
        nsc_readonly_receiver_tests
        nsc_readonly_struct_tests
        nsc_stage35_recovery_tests
        nsc_stage36_recovery_tests
        nsc_stage37_static_initialization_tests
        nsc_stage38_properties_indexers_operators_tests
        nsc_stage39_rtti_casts_tests
        nsc_stage40_struct_value_abi_tests
        nsc_stage45_cleanup_scope_tests
        nsc_stage45_exception_sema_tests
        nsc_stage45_finally_flow_tests
        nsc_stage45_hir_exceptional_cfg_tests
        nsc_stage45_llvm_cleanup_funclet_tests
        nsc_stage45_llvm_win64_eh_basic_tests
        nsc_stage45_mir_exceptional_cfg_tests
        nsc_stage45_typed_catch_rtti_tests
        nsc_stage45_using_disposable_tests
        nsc_stage50_2_ownership_type_system_tests
        nsc_stage50_3_owned_parameters_returns_tests
        nsc_stage50_4_borrowed_parameters_tests
        nsc_stage50_5_local_borrows_lifetimes_tests
        nsc_stage50_6_ownership_control_flow_tests
        nsc_stage50_7_borrow_escape_analysis_tests
        nsc_stage58_view_lifetimes_tests
        nsc_stage59_closed_generic_member_tests
        nsc_static_assert_tests
        nsc_struct_interface_inlining_tests
        nsc_variable_length_array_tests
    )
        target_link_libraries(${snapshot_test} PRIVATE nsc_precompiled)
    endforeach()

    # =================================================================================
    # `pruebas` -- UN OBJETIVO CON TODOS LOS EJECUTABLES DE PRUEBA Y NINGUNO DEL COMPILADOR.
    #
    # POR QUE EXISTE. `cmake --build` sin `--target` construye TODO, y eso incluye `nsc`.
    # Para correr la batería contra NSC_TEST_COMPILER, reconstruir `nsc` es trabajo de más y,
    # peor, arriesga cambiar lo que se está midiendo. El runner Python genera el compilador
    # aparte; este objetivo es la otra mitad de esa separación.
    #
    # LA LISTA NO SE ESCRIBE A MANO. Son mas de cien ejecutables y crecen cada semana: una
    # lista escrita aqui envejeceria en silencio y un test nuevo dejaria de construirse sin
    # que nadie lo notara -- la misma forma de defecto que el guardia de fixtures existe para
    # cazar. Se toma del propio sistema de construccion y se filtra por tipo.
    get_property(_nsc_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    set(_nsc_pruebas "")
    foreach(_nsc_t IN LISTS _nsc_targets)
        get_target_property(_nsc_tipo ${_nsc_t} TYPE)
        if(_nsc_tipo STREQUAL "EXECUTABLE" AND NOT _nsc_t STREQUAL "nsc")
            list(APPEND _nsc_pruebas ${_nsc_t})
        endif()
    endforeach()
    list(LENGTH _nsc_pruebas _nsc_pruebas_n)
    if(_nsc_pruebas_n LESS 50)
        # Si el filtro deja de reconocerlos, esto NO puede quedarse en silencio construyendo
        # tres: seria una corrida verde que mide una fraccion. Se para el configure.
        message(FATAL_ERROR
            "el objetivo `pruebas` solo reconocio ${_nsc_pruebas_n} ejecutables; el filtro "
            "de BUILDSYSTEM_TARGETS cambio y dejaria de construir la mayoria de los tests")
    endif()
    add_custom_target(pruebas DEPENDS ${_nsc_pruebas})
    message(STATUS "objetivo `pruebas`: ${_nsc_pruebas_n} ejecutables, sin `nsc`")

    # =================================================================================
    # NSC-NEW-002 -- A TEST RUNS THE BINARY BUILT FROM THE CURRENT LIBRARIES, OR IT DOES NOT RUN.
    #
    # ctest does not build. Many suites link the compiler libraries into their own executable and
    # run the Driver in process, and the Python tests run nsc.exe. After a build of one target the
    # others keep the previous compiler, and their run reports that compiler's verdict as the
    # current one, in both directions. On 2026-11-14 nsc_cc1_correctness_tests and
    # nsc_language_t09_iteration_borrow_tests were from 2026-11-08 while the libraries were current.
    #
    # Every executable target here gets `nsc.binary-current.<target>`, which fails when one of the
    # static libraries it links (directly or through other project libraries) or one of its own
    # sources is newer than the executable. Each test that runs the target -- as its COMMAND or
    # through $<TARGET_FILE:...> -- requires that guard, so a stale binary turns its tests into
    # "Not Run" with the reason, instead of a result. Headers are not inputs here: a header change
    # rebuilds the libraries that include it, and those are.
    #
    # The test-to-target map is read from this file, as the cc1 fixture list is read from its .cpp:
    # writing it by hand would be a list of eight hundred tests that ages in silence.
    function(_nsc_binary_inputs target_name out_var)
        set(pending ${target_name})
        set(seen "")
        set(files "")
        get_target_property(sources ${target_name} SOURCES)
        get_target_property(source_dir ${target_name} SOURCE_DIR)
        foreach(source IN LISTS sources)
            if(source MATCHES "^\\$<")
                continue()
            endif()
            if(NOT IS_ABSOLUTE "${source}")
                set(source "${source_dir}/${source}")
            endif()
            if(EXISTS "${source}" AND NOT IS_DIRECTORY "${source}")
                list(APPEND files "${source}")
            endif()
        endforeach()
        while(pending)
            list(GET pending 0 current)
            list(REMOVE_AT pending 0)
            if(current IN_LIST seen)
                continue()
            endif()
            list(APPEND seen ${current})
            get_target_property(links ${current} LINK_LIBRARIES)
            if(NOT links)
                continue()
            endif()
            foreach(link IN LISTS links)
                if(NOT TARGET "${link}")
                    continue()
                endif()
                get_target_property(link_type ${link} TYPE)
                get_target_property(link_imported ${link} IMPORTED)
                if(NOT link_type STREQUAL "STATIC_LIBRARY" OR link_imported)
                    continue()
                endif()
                list(APPEND pending ${link})
                # nsc_basic holds src/Basic/Version.cpp, which nsc_build_identity regenerates on
                # every build, so the library is relinked by any build at all and its date says
                # nothing about the compiler. Its other sources stand for it instead.
                get_target_property(link_sources ${link} SOURCES)
                if(NOT "src/Basic/Version.cpp" IN_LIST link_sources)
                    list(APPEND files "$<TARGET_FILE:${link}>")
                    continue()
                endif()
                get_target_property(link_dir ${link} SOURCE_DIR)
                foreach(link_source IN LISTS link_sources)
                    if(NOT link_source STREQUAL "src/Basic/Version.cpp" AND
                       EXISTS "${link_dir}/${link_source}")
                        list(APPEND files "${link_dir}/${link_source}")
                    endif()
                endforeach()
            endforeach()
        endwhile()
        list(REMOVE_DUPLICATES files)
        set(${out_var} "${files}" PARENT_SCOPE)
    endfunction()

    set(_nsc_guarded "")
    foreach(_nsc_t IN LISTS _nsc_pruebas ITEMS nsc)
        _nsc_binary_inputs(${_nsc_t} _nsc_inputs)
        if(NOT _nsc_inputs)
            continue()
        endif()
        list(JOIN _nsc_inputs "|" _nsc_inputs)
        add_test(NAME nsc.binary-current.${_nsc_t}
                 COMMAND ${CMAKE_COMMAND}
                     "-DTEST_BINARY=$<TARGET_FILE:${_nsc_t}>"
                     "-DTEST_INPUTS=${_nsc_inputs}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyTestBinaryCurrent.cmake")
        set_tests_properties(nsc.binary-current.${_nsc_t} PROPERTIES
                             FIXTURES_SETUP nsc_binary_current_${_nsc_t})
        list(APPEND _nsc_guarded ${_nsc_t})
    endforeach()

    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt" _nsc_cmake_source)
    string(REGEX MATCHALL "add_test\\([ \t\r\n]*NAME[ \t\r\n]+[^ \t\r\n)]+[^)]*"
           _nsc_test_calls "${_nsc_cmake_source}")
    set(_nsc_guarded_tests 0)
    foreach(_nsc_call IN LISTS _nsc_test_calls)
        if(NOT _nsc_call MATCHES "NAME[ \t\r\n]+([^ \t\r\n)]+)")
            continue()
        endif()
        set(_nsc_test "${CMAKE_MATCH_1}")
        if(_nsc_test MATCHES "\\$" OR NOT TEST "${_nsc_test}")
            continue()
        endif()
        set(_nsc_runs "")
        if(_nsc_call MATCHES "COMMAND[ \t\r\n]+([A-Za-z0-9_]+)")
            list(APPEND _nsc_runs ${CMAKE_MATCH_1})
        endif()
        string(REGEX MATCHALL "\\$<TARGET_FILE:[A-Za-z0-9_]+>" _nsc_files "${_nsc_call}")
        foreach(_nsc_file IN LISTS _nsc_files)
            string(REGEX REPLACE "^\\$<TARGET_FILE:([A-Za-z0-9_]+)>$" "\\1" _nsc_file "${_nsc_file}")
            list(APPEND _nsc_runs ${_nsc_file})
        endforeach()
        list(REMOVE_DUPLICATES _nsc_runs)
        foreach(_nsc_run IN LISTS _nsc_runs)
            if(_nsc_run IN_LIST _nsc_guarded)
                set_property(TEST "${_nsc_test}" APPEND PROPERTY
                             FIXTURES_REQUIRED nsc_binary_current_${_nsc_run})
                math(EXPR _nsc_guarded_tests "${_nsc_guarded_tests} + 1")
            endif()
        endforeach()
    endforeach()
    list(LENGTH _nsc_guarded _nsc_guarded_n)
    if(_nsc_guarded_tests LESS 200)
        # The map is read with a regular expression. If it stops matching, the tests run again
        # without guards and nothing says so; the configure stops instead.
        message(FATAL_ERROR
            "binary-current guards: only ${_nsc_guarded_tests} tests were mapped to the "
            "${_nsc_guarded_n} guarded executables; the add_test scan no longer matches this file")
    endif()
    message(STATUS "binary-current guards: ${_nsc_guarded_n} executables, ${_nsc_guarded_tests} tests")
    endif()
endif()

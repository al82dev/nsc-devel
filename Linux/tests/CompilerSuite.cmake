# Linux copy of the compiler suite of the Windows tree (its CTest block of individual test executables, Python
# integration scripts and CMake verification scripts), for the parity measurement (docs/PARITY.md).
#
#   cmake --build <build folder> --target pruebas     (the test executables; they are not part of the default build)
#   ctest --test-dir <build folder> -C Parity -L parity
#
# Every test belongs to the Parity configuration and carries the label "parity", so the default ctest run and
# ctest -C Long are unchanged. The sources, fixtures and scripts are Linux copies in Linux/tests (unit/,
# integration/, interop_contract/, conformance/, performance/, ...), Linux/cmake and Linux/tools; the examples they
# build are copies in Linux/tests/examples. Tests of Windows mechanisms are not copied; docs/PARITY.md lists each one
# with its Linux destination. Every adaptation of a copied test is recorded there too.
#
# Included from Linux/CMakeLists.txt, so relative paths resolve against Linux/.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# The NativeSharp libraries of the Linux tree of the libraries checkout (stdlib/ and the packages).
set(NSC_SUITE_LIBRARIES_ROOT "${NSC_LIBRARIES_SOURCE_ROOT}/Linux")
# Linux programs embed the runtime (linux-runtime/*.bc in the build folder); there is no runtime archive and there are
# no import libraries. The tests that take them as arguments get the first runtime module and its folder; Linux nsc
# does not read the variables they forward (docs/PARITY.md, A3).
set(NSC_SUITE_RUNTIME_LIBRARY "${CMAKE_BINARY_DIR}/linux-runtime/LinuxRuntimeFoundation.bc")
set(NSC_SUITE_RUNTIME_IMPORT_DIRECTORY "${CMAKE_BINARY_DIR}/linux-runtime")
# The external linker the tests name: the Linux NSLink when one is configured, otherwise LLD of the Clang tree.
if(NSC_NSLINK_EXECUTABLE)
    set(NSC_SUITE_LINKER "${NSC_NSLINK_EXECUTABLE}")
else()
    get_filename_component(_nsc_suite_clang_folder "${CMAKE_C_COMPILER}" DIRECTORY)
    set(NSC_SUITE_LINKER "${_nsc_suite_clang_folder}/ld.lld")
    # The LLD that links nsc (--ld-path of the linker flags) runs on every machine that builds nsc; the one of the
    # Clang tree may need shared libraries the machine lacks.
    if(CMAKE_EXE_LINKER_FLAGS MATCHES "--ld-path=([^ ]+)")
        set(NSC_SUITE_LINKER "${CMAKE_MATCH_1}")
    endif()
endif()
set(NSC_TEST_NSASM "" CACHE FILEPATH "Optional NSAsm executable for the specialized code integration gate")
if(NOT DEFINED NSC_REFERENCE_EXAMPLES)
    set(NSC_REFERENCE_EXAMPLES "" CACHE PATH "Optional checkout of the book's reference code examples")
endif()
get_filename_component(_nsc_suite_llvm_tools "${CMAKE_C_COMPILER}" DIRECTORY)
if(NOT LLVM_TOOLS_BINARY_DIR)
    set(LLVM_TOOLS_BINARY_DIR "${_nsc_suite_llvm_tools}")
endif()
if(NOT CMAKE_LINKER)
    find_program(CMAKE_LINKER NAMES ld.lld HINTS "${LLVM_TOOLS_BINARY_DIR}")
endif()


add_executable(
    nsc_language_t00_constitution_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT00ConstitutionTests.cpp)
target_link_libraries(
    nsc_language_t00_constitution_tests
    PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_language_t00_constitution_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t00_constitution_tests)
add_test(NAME nsc.language.t00.constitution CONFIGURATIONS Parity COMMAND nsc_language_t00_constitution_tests)

add_executable(
    nsc_legacy_language_label_tests EXCLUDE_FROM_ALL
    tests/unit/LegacyLanguageLabelTests.cpp)
target_link_libraries(
    nsc_legacy_language_label_tests
    PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_legacy_language_label_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_legacy_language_label_tests)
add_test(
    NAME nsc.compilation.legacy-language-label CONFIGURATIONS Parity
    COMMAND nsc_legacy_language_label_tests)

add_executable(
    nsc_precompiled_legacy_language_label_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledLegacyLanguageLabelTests.cpp)
target_link_libraries(
    nsc_precompiled_legacy_language_label_tests
    PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
target_compile_features(
    nsc_precompiled_legacy_language_label_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_legacy_language_label_tests)
add_test(
    NAME nsc.compilation.precompiled-legacy-language-label CONFIGURATIONS Parity
    COMMAND nsc_precompiled_legacy_language_label_tests)

add_executable(
    nsc_implicit_legacy_language_semantics_tests EXCLUDE_FROM_ALL
    tests/unit/ImplicitLegacyLanguageSemanticsTests.cpp)
target_link_libraries(
    nsc_implicit_legacy_language_semantics_tests
    PRIVATE nsc_frontend nsc_compilation)
target_compile_features(
    nsc_implicit_legacy_language_semantics_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_implicit_legacy_language_semantics_tests)
add_test(
    NAME nsc.compilation.implicit-legacy-language-semantics CONFIGURATIONS Parity
    COMMAND nsc_implicit_legacy_language_semantics_tests)

add_executable(
    nsc_implicit_language_feature_recognition_tests EXCLUDE_FROM_ALL
    tests/unit/ImplicitLanguageFeatureRecognitionTests.cpp)
target_link_libraries(
    nsc_implicit_language_feature_recognition_tests
    PRIVATE nsc_frontend nsc_compilation)
target_compile_features(
    nsc_implicit_language_feature_recognition_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_implicit_language_feature_recognition_tests)
add_test(
    NAME nsc.compilation.implicit-language-feature-recognition CONFIGURATIONS Parity
    COMMAND nsc_implicit_language_feature_recognition_tests)

add_executable(
    nsc_language_t01_expression_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT01ExpressionTests.cpp)
target_link_libraries(
    nsc_language_t01_expression_tests
    PRIVATE nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_language_t01_expression_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t01_expression_tests)
add_test(NAME nsc.language.t01.expressions CONFIGURATIONS Parity COMMAND nsc_language_t01_expression_tests)

add_executable(
    nsc_language_t01_named_argument_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.named-arguments CONFIGURATIONS Parity
    COMMAND nsc_language_t01_named_argument_tests)

add_executable(
    nsc_language_t01_typed_parameter_pack_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.typed-parameter-packs CONFIGURATIONS Parity
    COMMAND nsc_language_t01_typed_parameter_pack_tests)

add_executable(
    nsc_language_t01_null_aware_operator_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.null-aware-operators CONFIGURATIONS Parity
    COMMAND nsc_language_t01_null_aware_operator_tests)

add_executable(
    nsc_language_t01_range_index_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.range-index CONFIGURATIONS Parity
    COMMAND nsc_language_t01_range_index_tests)

add_executable(
    nsc_language_t01_generalized_initializer_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.generalized-initializers CONFIGURATIONS Parity
    COMMAND nsc_language_t01_generalized_initializer_tests)

add_executable(
    nsc_language_t01_static_interpolation_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.static-interpolation CONFIGURATIONS Parity
    COMMAND nsc_language_t01_static_interpolation_tests)

add_executable(
    nsc_language_t01_with_expression_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t01.with-expressions CONFIGURATIONS Parity
    COMMAND nsc_language_t01_with_expression_tests)














add_executable(
    nsc_language_t02_tuple_literal_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.tuple-literals CONFIGURATIONS Parity
    COMMAND nsc_language_t02_tuple_literal_tests)

add_executable(
    nsc_language_t02_deconstruction_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.deconstruction CONFIGURATIONS Parity
    COMMAND nsc_language_t02_deconstruction_tests)

add_executable(
    nsc_language_t02_native_record_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.native-records CONFIGURATIONS Parity
    COMMAND nsc_language_t02_native_record_tests)

add_executable(
    nsc_language_t02_promoted_field_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.promoted-fields CONFIGURATIONS Parity
    COMMAND nsc_language_t02_promoted_field_tests)

add_executable(
    nsc_language_t02_aggregate_spread_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.aggregate-spreads CONFIGURATIONS Parity
    COMMAND nsc_language_t02_aggregate_spread_tests)

add_executable(
    nsc_language_t29_procedural_ergonomics_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT29ProceduralErgonomicsTests.cpp)
target_link_libraries(nsc_language_t29_procedural_ergonomics_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t29_procedural_ergonomics_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t29_procedural_ergonomics_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_language_t29_procedural_ergonomics_tests)
add_test(
    NAME nsc.language.t29.procedural-ergonomics CONFIGURATIONS Parity
    COMMAND nsc_language_t29_procedural_ergonomics_tests)








add_executable(
    nsc_language_t31_array_borrow_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT31ArrayBorrowTests.cpp)
target_link_libraries(nsc_language_t31_array_borrow_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t31_array_borrow_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t31_array_borrow_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_t31_array_borrow_tests)
add_test(
    NAME nsc.language.t31.array-borrow CONFIGURATIONS Parity
    COMMAND nsc_language_t31_array_borrow_tests)

add_executable(
    nsc_language_t32_range_array_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT32RangeArrayTests.cpp)
target_link_libraries(nsc_language_t32_range_array_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t32_range_array_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t32_range_array_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t32_range_array_tests)
add_test(
    NAME nsc.language.t32.range-arrays CONFIGURATIONS Parity
    COMMAND nsc_language_t32_range_array_tests)

add_executable(
    nsc_language_t33_package_coherence_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT33PackageCoherenceTests.cpp)
target_link_libraries(nsc_language_t33_package_coherence_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t33_package_coherence_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t33_package_coherence_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_language_t33_package_coherence_tests)
add_test(
    NAME nsc.language.t33.package-coherence CONFIGURATIONS Parity
    COMMAND nsc_language_t33_package_coherence_tests)








add_test(
    NAME nsc.language.t39.frontend-abi CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t39_frontend_abi"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t39-frontend-abi"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT39FrontendAbi.cmake")

add_test(
    NAME nsc.language.t40.flow CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t40_flow"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t40-flow"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT40Flow.cmake")

add_test(
    NAME nsc.language.t41.ownership CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t41_ownership"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t41-ownership"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT41Ownership.cmake")

add_test(
    NAME nsc.language.t42.pointers-linkage CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t42_pointers_linkage"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t42-pointers-linkage"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT42PointersLinkage.cmake")

add_test(
    NAME nsc.language.t43.callables-events CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t43_callables_events"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t43-callables-events"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT43CallablesEvents.cmake")

add_test(
    NAME nsc.language.t44.metadata-closure CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DFIXTURE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ns3_t44_metadata_closure"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ns3-t44-metadata-closure"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpT44MetadataClosure.cmake")

add_executable(
    nsc_language_t49_language_surface_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT49LanguageSurfaceTests.cpp)
target_link_libraries(
    nsc_language_t49_language_surface_tests
    PRIVATE nsc_driver nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_language_t49_language_surface_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t49_language_surface_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t49_language_surface_tests)
add_test(
    NAME nsc.language.t49.language-surface CONFIGURATIONS Parity
    COMMAND nsc_language_t49_language_surface_tests)

add_executable(
    nsc_language_t03_sum_type_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT03SumTypeTests.cpp)
target_link_libraries(
    nsc_language_t03_sum_type_tests
    PRIVATE nsc_compilation)
target_compile_features(nsc_language_t03_sum_type_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t03_sum_type_tests)
add_test(NAME nsc.language.t03.sum-types CONFIGURATIONS Parity COMMAND nsc_language_t03_sum_type_tests)

add_executable(
    nsc_language_t03_tagged_variant_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.tagged-variants CONFIGURATIONS Parity
    COMMAND nsc_language_t03_tagged_variant_tests)

add_executable(
    nsc_language_t03_fundamental_pattern_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.fundamental-patterns CONFIGURATIONS Parity
    COMMAND nsc_language_t03_fundamental_pattern_tests)

add_executable(
    nsc_language_t03_exhaustive_match_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.exhaustive-match CONFIGURATIONS Parity
    COMMAND nsc_language_t03_exhaustive_match_tests)

add_executable(
    nsc_language_t03_conditional_pattern_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.conditional-patterns CONFIGURATIONS Parity
    COMMAND nsc_language_t03_conditional_pattern_tests)

add_executable(
    nsc_language_t03_pattern_guard_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.pattern-guards CONFIGURATIONS Parity
    COMMAND nsc_language_t03_pattern_guard_tests)

add_executable(
    nsc_language_t03_c_union_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t03.c-unions CONFIGURATIONS Parity
    COMMAND nsc_language_t03_c_union_tests)

add_executable(
    nsc_language_t04_generic_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT04GenericTests.cpp)
target_link_libraries(nsc_language_t04_generic_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t04_generic_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t04_generic_tests)
add_test(NAME nsc.language.t04.generics CONFIGURATIONS Parity COMMAND nsc_language_t04_generic_tests)

add_executable(
    nsc_language_t04_declarative_constraint_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.declarative-constraints CONFIGURATIONS Parity
    COMMAND nsc_language_t04_declarative_constraint_tests)

add_executable(
    nsc_language_t04_const_generic_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.const-generics CONFIGURATIONS Parity
    COMMAND nsc_language_t04_const_generic_tests)

add_executable(
    nsc_language_t04_generic_pack_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.generic-packs CONFIGURATIONS Parity
    COMMAND nsc_language_t04_generic_pack_tests)

add_executable(
    nsc_language_t04_bidirectional_inference_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.bidirectional-inference CONFIGURATIONS Parity
    COMMAND nsc_language_t04_bidirectional_inference_tests)

add_executable(
    nsc_language_t04_type_alias_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.type-aliases CONFIGURATIONS Parity
    COMMAND nsc_language_t04_type_alias_tests)

add_executable(
    nsc_language_t04_specialization_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.controlled-specialization CONFIGURATIONS Parity
    COMMAND nsc_language_t04_specialization_tests)

add_executable(
    nsc_language_t04_generic_resource_limit_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t04.generic-resource-limits CONFIGURATIONS Parity
    COMMAND nsc_language_t04_generic_resource_limit_tests)

add_executable(
    nsc_language_t05_trait_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT05TraitTests.cpp)
target_link_libraries(nsc_language_t05_trait_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t05_trait_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t05_trait_tests)
add_test(NAME nsc.language.t05.traits CONFIGURATIONS Parity COMMAND nsc_language_t05_trait_tests)

add_executable(
    nsc_language_t05_trait_declaration_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.trait-declarations CONFIGURATIONS Parity
    COMMAND nsc_language_t05_trait_declaration_tests)

add_executable(
    nsc_language_t05_impl_coherence_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.impl-coherence CONFIGURATIONS Parity
    COMMAND nsc_language_t05_impl_coherence_tests)

add_executable(
    nsc_language_t05_associated_item_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.associated-items CONFIGURATIONS Parity
    COMMAND nsc_language_t05_associated_item_tests)

add_executable(
    nsc_language_t05_opaque_result_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.opaque-results CONFIGURATIONS Parity
    COMMAND nsc_language_t05_opaque_result_tests)

add_executable(
    nsc_language_t05_trait_object_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.trait-objects CONFIGURATIONS Parity
    COMMAND nsc_language_t05_trait_object_tests)

add_executable(
    nsc_language_t05_extension_method_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.extension-methods CONFIGURATIONS Parity
    COMMAND nsc_language_t05_extension_method_tests)

add_executable(
    nsc_language_t05_operator_trait_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t05.operator-traits CONFIGURATIONS Parity
    COMMAND nsc_language_t05_operator_trait_tests)

add_executable(
    nsc_length_prefixed_decoder_tests EXCLUDE_FROM_ALL
    tests/unit/LengthPrefixedDecoderTests.cpp)
target_link_libraries(nsc_length_prefixed_decoder_tests PRIVATE nsc_driver)
target_compile_features(nsc_length_prefixed_decoder_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_length_prefixed_decoder_tests)
add_test(NAME nsc.compiler.length-prefixed-decoders CONFIGURATIONS Parity COMMAND nsc_length_prefixed_decoder_tests)
set_tests_properties(nsc.compiler.length-prefixed-decoders PROPERTIES TIMEOUT 60)

add_executable(
    nsc_language_t06_ownership_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06OwnershipTests.cpp)
target_link_libraries(nsc_language_t06_ownership_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t06_ownership_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t06_ownership_tests)
add_test(NAME nsc.language.t06.ownership CONFIGURATIONS Parity COMMAND nsc_language_t06_ownership_tests)

add_executable(
    nsc_language_t06_move_only_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06MoveOnlyTests.cpp)
target_link_libraries(
    nsc_language_t06_move_only_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_move_only_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_move_only_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_move_only_tests)
add_test(NAME nsc.language.t06.move-only-defaults CONFIGURATIONS Parity COMMAND nsc_language_t06_move_only_tests)

add_executable(
    nsc_language_t06_partial_move_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06PartialMoveTests.cpp)
target_link_libraries(
    nsc_language_t06_partial_move_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_partial_move_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_partial_move_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_partial_move_tests)
add_test(NAME nsc.language.t06.partial-moves CONFIGURATIONS Parity COMMAND nsc_language_t06_partial_move_tests)

add_executable(
    nsc_language_t06_reborrow_split_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06ReborrowSplitTests.cpp)
target_link_libraries(
    nsc_language_t06_reborrow_split_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_reborrow_split_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_reborrow_split_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_reborrow_split_tests)
add_test(NAME nsc.language.t06.reborrow-split CONFIGURATIONS Parity COMMAND nsc_language_t06_reborrow_split_tests)

add_executable(
    nsc_language_t06_lifetime_parameter_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06LifetimeParameterTests.cpp)
target_link_libraries(
    nsc_language_t06_lifetime_parameter_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_lifetime_parameter_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_lifetime_parameter_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_lifetime_parameter_tests)
add_test(NAME nsc.language.t06.lifetime-parameters CONFIGURATIONS Parity COMMAND nsc_language_t06_lifetime_parameter_tests)

add_executable(
    nsc_language_t06_deterministic_cleanup_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06DeterministicCleanupTests.cpp)
target_link_libraries(
    nsc_language_t06_deterministic_cleanup_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_deterministic_cleanup_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_deterministic_cleanup_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_deterministic_cleanup_tests)
add_test(NAME nsc.language.t06.deterministic-cleanup CONFIGURATIONS Parity COMMAND nsc_language_t06_deterministic_cleanup_tests)

add_executable(
    nsc_language_t06_pinning_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06PinningTests.cpp)
target_link_libraries(
    nsc_language_t06_pinning_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_pinning_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_pinning_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_pinning_tests)
add_test(NAME nsc.language.t06.pinning CONFIGURATIONS Parity COMMAND nsc_language_t06_pinning_tests)

add_executable(
    nsc_language_t06_escape_summary_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06EscapeSummaryTests.cpp)
target_link_libraries(
    nsc_language_t06_escape_summary_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_escape_summary_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_escape_summary_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_escape_summary_tests)
add_test(NAME nsc.language.t06.escape-summaries CONFIGURATIONS Parity COMMAND nsc_language_t06_escape_summary_tests)

add_executable(nsc_class_value_origins_tests EXCLUDE_FROM_ALL tests/unit/ClassValueOriginsTests.cpp)
target_link_libraries(nsc_class_value_origins_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
target_include_directories(nsc_class_value_origins_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(nsc_class_value_origins_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_class_value_origins_tests)
add_test(NAME nsc.class-value-origins CONFIGURATIONS Parity COMMAND nsc_class_value_origins_tests)

add_executable(nsc_view_producer_body_prototype_tests EXCLUDE_FROM_ALL tests/unit/view_producer_body_prototype.cpp)
target_link_libraries(nsc_view_producer_body_prototype_tests PRIVATE nsc_frontend nsc_target)
target_include_directories(nsc_view_producer_body_prototype_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/Frontend/Bodies/Support")
target_compile_features(nsc_view_producer_body_prototype_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_view_producer_body_prototype_tests)
add_test(NAME nsc.view-producer-body-prototype CONFIGURATIONS Parity COMMAND nsc_view_producer_body_prototype_tests)

add_executable(nsc_view_provenance_summary_prototype_tests EXCLUDE_FROM_ALL tests/unit/view_provenance_summary_prototype.cpp)
target_link_libraries(nsc_view_provenance_summary_prototype_tests PRIVATE nsc_frontend nsc_target)
target_include_directories(nsc_view_provenance_summary_prototype_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src/Frontend/Bodies/Support")
target_compile_features(nsc_view_provenance_summary_prototype_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_view_provenance_summary_prototype_tests)
add_test(NAME nsc.view-provenance-summary-prototype CONFIGURATIONS Parity COMMAND nsc_view_provenance_summary_prototype_tests)

foreach(prototype_test IN ITEMS nsc_view_producer_body_prototype_tests nsc_view_provenance_summary_prototype_tests)
    if(MSVC)
        target_compile_options(${prototype_test} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${prototype_test} PRIVATE -UNDEBUG)
    endif()
endforeach()

# Doc 20: array lifetime routes that carry a reference without naming its owner (borrowed alias,
# element copy, call result), each with a valid control.
add_executable(nsc_array_reference_alias_route_tests EXCLUDE_FROM_ALL tests/unit/ArrayReferenceAliasRouteTests.cpp)
target_link_libraries(nsc_array_reference_alias_route_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
target_include_directories(nsc_array_reference_alias_route_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(nsc_array_reference_alias_route_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_array_reference_alias_route_tests)
add_test(NAME nsc.main-fixes.array-reference-alias-routes CONFIGURATIONS Parity COMMAND nsc_array_reference_alias_route_tests)

add_executable(
    nsc_language_t06_drop_glue_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT06DropGlueTests.cpp)
target_link_libraries(
    nsc_language_t06_drop_glue_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t06_drop_glue_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t06_drop_glue_tests
    PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t06_drop_glue_tests)
add_test(NAME nsc.language.t06.drop-glue CONFIGURATIONS Parity COMMAND nsc_language_t06_drop_glue_tests)

add_executable(
    nsc_language_t07_error_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t07.errors CONFIGURATIONS Parity COMMAND nsc_language_t07_error_tests)

add_executable(
    nsc_language_t08_callable_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t08.callables CONFIGURATIONS Parity COMMAND nsc_language_t08_callable_tests)

add_executable(
    nsc_language_t08_generic_lambda_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t08.generic-lambdas CONFIGURATIONS Parity COMMAND nsc_language_t08_generic_lambda_tests)

add_executable(
    nsc_language_t08_method_value_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t08.method-values CONFIGURATIONS Parity COMMAND nsc_language_t08_method_value_tests)

add_executable(
    nsc_language_t08_tail_call_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t08.tail-calls CONFIGURATIONS Parity COMMAND nsc_language_t08_tail_call_tests)

add_executable(
    nsc_language_t08_closure_capture_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t08.explicit-captures CONFIGURATIONS Parity COMMAND nsc_language_t08_closure_capture_tests)

add_executable(
    nsc_language_t09_iteration_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT09IterationTests.cpp)
target_link_libraries(nsc_language_t09_iteration_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t09_iteration_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t09_iteration_tests)
add_test(NAME nsc.language.t09.iteration CONFIGURATIONS Parity COMMAND nsc_language_t09_iteration_tests)

add_executable(
    nsc_language_t09_sync_generator_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT09SynchronousGeneratorTests.cpp)
target_link_libraries(nsc_language_t09_sync_generator_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t09_sync_generator_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t09_sync_generator_tests)
add_test(NAME nsc.language.t09.sync-generators CONFIGURATIONS Parity COMMAND nsc_language_t09_sync_generator_tests)

add_executable(
    nsc_language_t09_range_evaluation_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT09RangeEvaluationTests.cpp)
target_link_libraries(nsc_language_t09_range_evaluation_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t09_range_evaluation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t09_range_evaluation_tests)
add_test(NAME nsc.language.t09.range-evaluation CONFIGURATIONS Parity COMMAND nsc_language_t09_range_evaluation_tests)

add_executable(
    nsc_language_t09_foreach_protocol_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t09.foreach-protocol CONFIGURATIONS Parity
    COMMAND nsc_language_t09_foreach_protocol_tests)

add_executable(
    nsc_language_t09_lazy_range_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t09.lazy-ranges CONFIGURATIONS Parity
    COMMAND nsc_language_t09_lazy_range_tests)

add_executable(
    nsc_language_t09_comprehension_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t09.comprehensions CONFIGURATIONS Parity
    COMMAND nsc_language_t09_comprehension_tests)

add_executable(
    nsc_language_t09_iteration_borrow_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t09.iteration-borrows CONFIGURATIONS Parity
    COMMAND nsc_language_t09_iteration_borrow_tests)

add_executable(
    nsc_language_t10_coroutine_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10CoroutineTests.cpp)
target_link_libraries(nsc_language_t10_coroutine_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_coroutine_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_coroutine_tests)
add_test(NAME nsc.language.t10.coroutines CONFIGURATIONS Parity COMMAND nsc_language_t10_coroutine_tests)

add_executable(
    nsc_language_t10_async_function_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10AsyncFunctionTests.cpp)
target_link_libraries(nsc_language_t10_async_function_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_async_function_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_async_function_tests)
add_test(NAME nsc.language.t10.async-functions CONFIGURATIONS Parity COMMAND nsc_language_t10_async_function_tests)

add_executable(
    nsc_language_t10_await_protocol_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10AwaitProtocolTests.cpp)
target_link_libraries(nsc_language_t10_await_protocol_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_await_protocol_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_await_protocol_tests)
add_test(NAME nsc.language.t10.await-protocol CONFIGURATIONS Parity COMMAND nsc_language_t10_await_protocol_tests)

add_executable(
    nsc_language_t10_cancellation_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10CancellationTests.cpp)
target_link_libraries(nsc_language_t10_cancellation_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_cancellation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_cancellation_tests)
add_test(NAME nsc.language.t10.cancellation CONFIGURATIONS Parity COMMAND nsc_language_t10_cancellation_tests)

add_executable(
    nsc_language_t10_async_generator_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10AsyncGeneratorTests.cpp)
target_link_libraries(nsc_language_t10_async_generator_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_async_generator_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_async_generator_tests)
add_test(NAME nsc.language.t10.async-generators CONFIGURATIONS Parity COMMAND nsc_language_t10_async_generator_tests)

add_executable(
    nsc_language_t10_send_sync_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10SendSyncTests.cpp)
target_link_libraries(nsc_language_t10_send_sync_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_send_sync_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_send_sync_tests)
add_test(NAME nsc.language.t10.send-sync CONFIGURATIONS Parity COMMAND nsc_language_t10_send_sync_tests)

add_executable(
    nsc_language_t10_task_scope_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10TaskScopeTests.cpp)
target_link_libraries(nsc_language_t10_task_scope_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t10_task_scope_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t10_task_scope_tests)
add_test(NAME nsc.language.t10.task-scopes CONFIGURATIONS Parity COMMAND nsc_language_t10_task_scope_tests)

add_executable(
    nsc_language_t14_numeric_literal_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14NumericLiteralTests.cpp)
target_link_libraries(nsc_language_t14_numeric_literal_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_numeric_literal_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_numeric_literal_tests)
add_test(NAME nsc.language.t14.numeric-literals CONFIGURATIONS Parity COMMAND nsc_language_t14_numeric_literal_tests)

add_executable(
    nsc_language_t14_overflow_policy_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14OverflowPolicyTests.cpp)
target_link_libraries(nsc_language_t14_overflow_policy_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_overflow_policy_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_overflow_policy_tests)
add_test(NAME nsc.language.t14.overflow-policy CONFIGURATIONS Parity COMMAND nsc_language_t14_overflow_policy_tests)

add_executable(
    nsc_language_t14_numeric_conversion_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14NumericConversionTests.cpp)
target_link_libraries(nsc_language_t14_numeric_conversion_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_numeric_conversion_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_numeric_conversion_tests)
add_test(NAME nsc.language.t14.numeric-conversions CONFIGURATIONS Parity COMMAND nsc_language_t14_numeric_conversion_tests)

add_executable(
    nsc_language_t14_strong_numeric_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14StrongNumericTests.cpp)
target_link_libraries(nsc_language_t14_strong_numeric_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_strong_numeric_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_strong_numeric_tests)
add_test(NAME nsc.language.t14.strong-numeric-newtypes CONFIGURATIONS Parity COMMAND nsc_language_t14_strong_numeric_tests)

add_executable(
    nsc_language_t14_consteval_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14ConstevalTests.cpp)
target_link_libraries(nsc_language_t14_consteval_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_consteval_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_consteval_tests)
add_test(NAME nsc.language.t14.consteval-unification CONFIGURATIONS Parity COMMAND nsc_language_t14_consteval_tests)









add_executable(
    nsc_language_t10_reference_count_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT10ReferenceCountTests.cpp)
target_link_libraries(
    nsc_language_t10_reference_count_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_language_t10_reference_count_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_language_t10_reference_count_tests
    PRIVATE
        NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(nsc_language_t10_reference_count_tests nsc)
nsc_enable_warnings(nsc_language_t10_reference_count_tests)
add_test(NAME nsc.language.t10.reference-counts CONFIGURATIONS Parity COMMAND nsc_language_t10_reference_count_tests)

add_executable(
    nsc_language_e032_e035_capability_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpE032E035CapabilityTests.cpp)
target_link_libraries(nsc_language_e032_e035_capability_tests PRIVATE nsc_runtime)
target_compile_features(nsc_language_e032_e035_capability_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_e032_e035_capability_tests)
add_test(NAME nsc.language.e032-e035.runtime-capabilities CONFIGURATIONS Parity COMMAND nsc_language_e032_e035_capability_tests)

add_executable(
    nsc_language_t11_metaprogramming_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11MetaprogrammingTests.cpp)
target_link_libraries(nsc_language_t11_metaprogramming_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t11_metaprogramming_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t11_metaprogramming_tests)
add_test(NAME nsc.language.t11.metaprogramming CONFIGURATIONS Parity COMMAND nsc_language_t11_metaprogramming_tests)

add_executable(
    nsc_language_t11_f01_typed_introspection_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11TypedIntrospectionTests.cpp)
target_link_libraries(nsc_language_t11_f01_typed_introspection_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f01_typed_introspection_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f01_typed_introspection_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f01_typed_introspection_tests)
add_test(NAME nsc.language.t11.f01.typed-introspection CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f01_typed_introspection_tests)

add_executable(
    nsc_language_t11_f02_user_attributes_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11UserAttributesTests.cpp)
target_link_libraries(nsc_language_t11_f02_user_attributes_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f02_user_attributes_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f02_user_attributes_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f02_user_attributes_tests)
add_test(NAME nsc.language.t11.f02.user-attributes CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f02_user_attributes_tests)

add_executable(
    nsc_language_t11_f04_hygienic_macros_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11HygienicMacrosTests.cpp)
target_link_libraries(nsc_language_t11_f04_hygienic_macros_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f04_hygienic_macros_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f04_hygienic_macros_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f04_hygienic_macros_tests)
add_test(NAME nsc.language.t11.f04.hygienic-macros CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f04_hygienic_macros_tests)

add_executable(
    nsc_language_t11_f03_derive_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11DeriveTests.cpp)
target_link_libraries(nsc_language_t11_f03_derive_tests PRIVATE nsc_frontend nsc_precompiled)
target_compile_features(nsc_language_t11_f03_derive_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f03_derive_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f03_derive_tests)
add_test(NAME nsc.language.t11.f03.derive CONFIGURATIONS Parity COMMAND nsc_language_t11_f03_derive_tests)

add_executable(
    nsc_language_t11_f06_comptime_diagnostics_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11ComptimeDiagnosticsTests.cpp)
target_link_libraries(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f06_comptime_diagnostics_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f06_comptime_diagnostics_tests)
add_test(NAME nsc.language.t11.f06.comptime-diagnostics CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f06_comptime_diagnostics_tests)

add_executable(
    nsc_language_t11_f05_comptime_capabilities_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11ComptimeCapabilitiesTests.cpp)
target_link_libraries(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_f05_comptime_capabilities_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_f05_comptime_capabilities_tests)
add_test(NAME nsc.language.t11.f05.comptime-capabilities CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f05_comptime_capabilities_tests)

add_executable(
    nsc_language_t11_f07_comptime_budget_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11ComptimeBudgetTests.cpp)
target_link_libraries(nsc_language_t11_f07_comptime_budget_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_f07_comptime_budget_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t11_f07_comptime_budget_tests)
add_test(NAME nsc.language.t11.f07.comptime-budget CONFIGURATIONS Parity
    COMMAND nsc_language_t11_f07_comptime_budget_tests)

add_executable(
    nsc_language_t11_comptime_integration_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT11ComptimeIntegrationTests.cpp)
target_link_libraries(nsc_language_t11_comptime_integration_tests PRIVATE nsc_frontend)
target_compile_features(nsc_language_t11_comptime_integration_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t11_comptime_integration_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t11_comptime_integration_tests)
add_test(NAME nsc.language.t11.comptime-integration CONFIGURATIONS Parity COMMAND nsc_language_t11_comptime_integration_tests)

add_executable(
    nsc_language_t12_module_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT12ModuleTests.cpp)
target_link_libraries(nsc_language_t12_module_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t12_module_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t12_module_tests)
add_test(NAME nsc.language.t12.modules CONFIGURATIONS Parity COMMAND nsc_language_t12_module_tests)

add_executable(
    nsc_language_t12_semantic_module_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t12.semantic-modules CONFIGURATIONS Parity COMMAND nsc_language_t12_semantic_module_tests)

add_executable(
    nsc_language_t12_import_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t12.imports CONFIGURATIONS Parity COMMAND nsc_language_t12_import_tests)

add_executable(
    nsc_language_t12_visibility_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t12.visibility CONFIGURATIONS Parity COMMAND nsc_language_t12_visibility_tests)

add_executable(
    nsc_language_t12_reexport_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t12.reexports CONFIGURATIONS Parity COMMAND nsc_language_t12_reexport_tests)

add_executable(
    nsc_language_t12_availability_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t12.availability CONFIGURATIONS Parity COMMAND nsc_language_t12_availability_tests)

add_executable(
    nsc_language_t12_api_fingerprint_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT12ApiFingerprintTests.cpp)
target_link_libraries(nsc_language_t12_api_fingerprint_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t12_api_fingerprint_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t12_api_fingerprint_tests)
add_test(NAME nsc.language.t12.api-fingerprint CONFIGURATIONS Parity COMMAND nsc_language_t12_api_fingerprint_tests)

add_executable(
    nsc_language_t12_exported_generic_ownership_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t12.exported-generic-ownership CONFIGURATIONS Parity
    COMMAND nsc_language_t12_exported_generic_ownership_tests)







add_executable(
    nsc_language_t13_representation_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13RepresentationTests.cpp)
target_link_libraries(nsc_language_t13_representation_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_representation_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_representation_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_representation_tests)
add_test(NAME nsc.language.t13.representation CONFIGURATIONS Parity COMMAND nsc_language_t13_representation_tests)

add_executable(
    nsc_language_t13_bitfield_integer_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13BitFieldIntegerTests.cpp)
target_link_libraries(nsc_language_t13_bitfield_integer_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_bitfield_integer_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_bitfield_integer_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_bitfield_integer_tests)
add_test(NAME nsc.language.t13.bitfields-integers CONFIGURATIONS Parity COMMAND nsc_language_t13_bitfield_integer_tests)

add_executable(
    nsc_language_t13_calling_convention_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13CallingConventionTests.cpp)
target_link_libraries(nsc_language_t13_calling_convention_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_calling_convention_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_calling_convention_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_calling_convention_tests)
add_test(NAME nsc.language.t13.calling-conventions CONFIGURATIONS Parity COMMAND nsc_language_t13_calling_convention_tests)

add_executable(
    nsc_language_t13_unsafe_auditing_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13UnsafeAuditingTests.cpp)
target_link_libraries(nsc_language_t13_unsafe_auditing_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_unsafe_auditing_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_unsafe_auditing_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_unsafe_auditing_tests)
add_test(NAME nsc.language.t13.unsafe-auditing CONFIGURATIONS Parity COMMAND nsc_language_t13_unsafe_auditing_tests)

add_executable(
    nsc_language_t13_ffi_contract_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13FfiContractTests.cpp)
target_link_libraries(nsc_language_t13_ffi_contract_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_ffi_contract_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_ffi_contract_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_ffi_contract_tests)
add_test(NAME nsc.language.t13.ffi-contracts CONFIGURATIONS Parity COMMAND nsc_language_t13_ffi_contract_tests)

add_executable(
    nsc_language_t13_portable_simd_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13PortableSimdTests.cpp)
target_link_libraries(nsc_language_t13_portable_simd_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_portable_simd_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_portable_simd_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_portable_simd_tests)
add_test(NAME nsc.language.t13.portable-simd CONFIGURATIONS Parity COMMAND nsc_language_t13_portable_simd_tests)

add_executable(
    nsc_language_t13_cross_module_lifetime_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13CrossModuleLifetimeTests.cpp)
target_link_libraries(nsc_language_t13_cross_module_lifetime_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_cross_module_lifetime_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_cross_module_lifetime_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_cross_module_lifetime_tests)
add_test(NAME nsc.language.t13.cross-module-lifetime CONFIGURATIONS Parity COMMAND nsc_language_t13_cross_module_lifetime_tests)

add_executable(
    nsc_language_t13_pointer_qualifier_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13PointerQualifierTests.cpp)
target_link_libraries(nsc_language_t13_pointer_qualifier_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_pointer_qualifier_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t13_pointer_qualifier_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t13_pointer_qualifier_tests)
add_test(NAME nsc.language.t13.pointer-qualifiers CONFIGURATIONS Parity COMMAND nsc_language_t13_pointer_qualifier_tests)

add_executable(
    nsc_language_e046_smart_pointer_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpE046SmartPointerTests.cpp)
target_link_libraries(nsc_language_e046_smart_pointer_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_e046_smart_pointer_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_e046_smart_pointer_tests)
add_test(NAME nsc.language.e046.smart-pointer-contract CONFIGURATIONS Parity COMMAND nsc_language_e046_smart_pointer_tests)

add_executable(nsc_json_number_parser_tests EXCLUDE_FROM_ALL
    tests/unit/JsonNumberParserTests.cpp
    src/Driver/Internal/JsonParser.cpp)
target_compile_features(nsc_json_number_parser_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_json_number_parser_tests)
add_test(NAME nsc.driver.json-numbers CONFIGURATIONS Parity COMMAND nsc_json_number_parser_tests)

add_executable(nsc_json_unicode_parser_tests EXCLUDE_FROM_ALL
    tests/unit/JsonUnicodeParserTests.cpp
    src/Driver/Internal/JsonParser.cpp)
target_compile_features(nsc_json_unicode_parser_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_json_unicode_parser_tests)
add_test(NAME nsc.driver.json-unicode CONFIGURATIONS Parity COMMAND nsc_json_unicode_parser_tests)

add_executable(nsc_telemetry_escape_tests EXCLUDE_FROM_ALL
    tests/unit/CompilationTelemetryEscapeTests.cpp
    src/Driver/CompilationTelemetry.cpp)
target_include_directories(nsc_telemetry_escape_tests PRIVATE include)
target_compile_features(nsc_telemetry_escape_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_telemetry_escape_tests)
add_test(NAME nsc.driver.telemetry-escape CONFIGURATIONS Parity COMMAND nsc_telemetry_escape_tests)

add_test(NAME nsc.driver.owned-string-parameter-delete CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/owned_string_parameter_delete.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.driver.owned-string-parameter-delete PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.stackalloc-void-pointer CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/stackalloc_void_pointer.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.stackalloc-void-pointer PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.view-readonly-members CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_readonly_members.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.view-readonly-members PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.decimal-zero-literal-scale CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_zero_literal_scale.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.decimal-zero-literal-scale PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.decimal-value-layout CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_value_layout.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.decimal-value-layout PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

# Example 39 (user ++ and --): these directed tests existed but were not registered, so the
# battery never ran them. They take only the compiler; the *_throw* and multi-alias variants
# also need a Core library and its metadata and stay outside this list.
add_test(NAME nsc.compiler.operator-increment-decrement CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_decrement.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-decrement PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.operator-increment-binary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_binary.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-binary PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.operator-increment-owned CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-owned PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.operator-increment-owned-binary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_binary.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-owned-binary PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.operator-increment-owned-field CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_field.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-owned-field PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.operator-increment-owned-field-alias CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_increment_owned_field_alias.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.operator-increment-owned-field-alias PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

# Example 74 (static field queries): source and binary regressions, also unregistered until now.
add_test(NAME nsc.compiler.static-field-source-fields CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_field_source_fields.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.static-field-source-fields PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.compiler.static-field-binary-fields CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/static_field_binary_fields.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.static-field-binary-fields PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.out-parameter-paths CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/out_parameter_paths.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.out-parameter-paths PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
set_property(TEST nsc.compiler.view-readonly-members nsc.compiler.out-parameter-paths APPEND PROPERTY ENVIRONMENT
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.compiler.scope-cleanup-counters CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/scope_cleanup_counters.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.scope-cleanup-counters PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.nsmeta-magic-label CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/nsmeta_magic_label.py" $<TARGET_FILE:nsc>)

add_test(NAME nsc.compiler.missing-return-paths CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/missing_return_paths.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.missing-return-paths PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.pass-kind-overloads CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/pass_kind_overloads.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.pass-kind-overloads PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.constructor-default-value-field-failure CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_default_value_field_failure.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.constructor-default-value-field-failure PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.frame-pointer-delete-delegate-rules CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/frame_pointer_delete_delegate_rules.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.frame-pointer-delete-delegate-rules PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.array-and-stack-limits CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/array_and_stack_limits.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.array-and-stack-limits PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.historical-language-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/historical_language_boundaries.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.historical-language-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.generic-delegate-array-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_delegate_array_boundaries.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.generic-delegate-array-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.library-antecedent-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/library_antecedent_boundaries.py" $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.library-antecedent-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.owner-reassignment-borrow-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/owner_reassignment_borrow_boundaries.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.owner-reassignment-borrow-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.construction-exception-placement-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/construction_exception_placement_boundaries.py" $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.construction-exception-placement-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.runtime.unicode-file-paths CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unicode_file_paths.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.runtime.unicode-file-paths PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.large-argument-lists CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/large_argument_lists.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.large-argument-lists PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.checked-integer-overflow CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_integer_overflow.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.checked-integer-overflow PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.declaration-surface-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/declaration_surface_boundaries.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.declaration-surface-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.assignment-and-call-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/assignment_and_call_boundaries.py" $<TARGET_FILE:nsc>
            "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.assignment-and-call-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.callable-iteration-and-place-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/callable_iteration_and_place_boundaries.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.callable-iteration-and-place-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.generic-member-and-macro-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_member_and_macro_boundaries.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.generic-member-and-macro-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.lowering-and-dispatch-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lowering_and_dispatch_boundaries.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.lowering-and-dispatch-boundaries PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.llvm-lowering-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/llvm_lowering_boundaries.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.llvm-lowering-boundaries PROPERTIES TIMEOUT 1800 ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.frontend-restrictions-boundaries CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/frontend_restrictions_boundaries.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.frontend-restrictions-boundaries PROPERTIES TIMEOUT 1800 ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.ownership-control-contracts CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ownership_control_contracts.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.ownership-control-contracts PROPERTIES TIMEOUT 1800 ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.generic-clone-and-asm-contracts CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_clone_and_asm_contracts.py"
            $<TARGET_FILE:nsc> "${NSC_SUITE_LIBRARIES_ROOT}")
set_tests_properties(nsc.compiler.generic-clone-and-asm-contracts PROPERTIES TIMEOUT 1800 ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.compiler.sizeof-closed-generic CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sizeof_closed_generic.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.compiler.sizeof-closed-generic PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.driver.floating-to-integer-range CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/floating_to_integer_range.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.driver.floating-to-integer-range PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(NAME nsc.driver.metadata-description CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/metadata_description.py" $<TARGET_FILE:nsc>)
add_test(NAME nsc.driver.metadata-abi-roundtrip CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/metadata_abi_roundtrip.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.driver.metadata-abi-roundtrip PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.driver.main-arguments CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/main_arguments.py" $<TARGET_FILE:nsc>)
set_tests_properties(nsc.driver.main-arguments PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_executable(
    nsc_language_t14_numeric_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14NumericTests.cpp)
target_link_libraries(nsc_language_t14_numeric_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t14_numeric_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t14_numeric_tests)
add_test(NAME nsc.language.t14.numeric CONFIGURATIONS Parity COMMAND nsc_language_t14_numeric_tests)

add_executable(
    nsc_language_t14_floating_point_semantics_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14FloatingPointSemanticsTests.cpp)
target_link_libraries(nsc_language_t14_floating_point_semantics_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t14_floating_point_semantics_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t14_floating_point_semantics_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t14_floating_point_semantics_tests)
add_test(NAME nsc.language.t14.floating-point-semantics CONFIGURATIONS Parity
    COMMAND nsc_language_t14_floating_point_semantics_tests)

add_executable(
    nsc_language_t14_numeric_contract_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT14NumericContractTests.cpp)
target_link_libraries(nsc_language_t14_numeric_contract_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t14_numeric_contract_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t14_numeric_contract_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t14_numeric_contract_tests)
add_test(NAME nsc.language.t14.numeric-contract CONFIGURATIONS Parity COMMAND nsc_language_t14_numeric_contract_tests)

add_executable(
    nsc_language_e012_e031_library_surface_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpE012E031LibrarySurfaceTests.cpp)
target_link_libraries(nsc_language_e012_e031_library_surface_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_e012_e031_library_surface_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_e012_e031_library_surface_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_e012_e031_library_surface_tests)
add_test(NAME nsc.language.e012-e031.library-surface CONFIGURATIONS Parity COMMAND nsc_language_e012_e031_library_surface_tests)

add_executable(
    nsc_language_e036_e044_scientific_surface_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpE036E044ScientificSurfaceTests.cpp)
target_link_libraries(nsc_language_e036_e044_scientific_surface_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_e036_e044_scientific_surface_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_e036_e044_scientific_surface_tests)
add_test(NAME nsc.language.e036-e044.scientific-surface CONFIGURATIONS Parity
    COMMAND nsc_language_e036_e044_scientific_surface_tests)

add_executable(
    nsc_language_p08_p10_explain_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpP08P10ExplainTests.cpp)
target_link_libraries(nsc_language_p08_p10_explain_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_p08_p10_explain_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_p08_p10_explain_tests)
add_test(NAME nsc.language.p08-p10.explain CONFIGURATIONS Parity COMMAND nsc_language_p08_p10_explain_tests)

add_executable(
    nsc_language_t15_integration_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15IntegrationTests.cpp)
target_link_libraries(nsc_language_t15_integration_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_integration_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_integration_tests)
add_test(NAME nsc.language.t15.integration CONFIGURATIONS Parity COMMAND nsc_language_t15_integration_tests)

add_executable(
    nsc_language_t15_interaction_matrix_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15InteractionMatrixTests.cpp)
target_link_libraries(nsc_language_t15_interaction_matrix_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_interaction_matrix_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_interaction_matrix_tests)
add_test(NAME nsc.language.t15.interaction-matrix CONFIGURATIONS Parity COMMAND nsc_language_t15_interaction_matrix_tests)

add_executable(
    nsc_language_t15_whole_program_corpus_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15WholeProgramCorpusTests.cpp)
target_link_libraries(nsc_language_t15_whole_program_corpus_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_whole_program_corpus_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_whole_program_corpus_tests)
add_test(NAME nsc.language.t15.whole-program-corpus CONFIGURATIONS Parity COMMAND nsc_language_t15_whole_program_corpus_tests)

add_executable(
    nsc_language_t15_performance_budget_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15PerformanceBudgetTests.cpp)
target_link_libraries(nsc_language_t15_performance_budget_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_performance_budget_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_performance_budget_tests)
add_test(NAME nsc.language.t15.performance-budgets CONFIGURATIONS Parity COMMAND nsc_language_t15_performance_budget_tests)

add_executable(
    nsc_language_t15_diagnostic_quality_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15DiagnosticQualityTests.cpp)
target_link_libraries(nsc_language_t15_diagnostic_quality_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_diagnostic_quality_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_diagnostic_quality_tests)
add_test(NAME nsc.language.t15.diagnostic-quality CONFIGURATIONS Parity COMMAND nsc_language_t15_diagnostic_quality_tests)

add_executable(
    nsc_language_t15_debug_semantics_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15DebugSemanticsTests.cpp)
target_link_libraries(nsc_language_t15_debug_semantics_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_debug_semantics_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_debug_semantics_tests)
add_test(NAME nsc.language.t15.debug-semantics CONFIGURATIONS Parity COMMAND nsc_language_t15_debug_semantics_tests)

add_executable(
    nsc_language_t15_zero_cost_audit_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT15ZeroCostAuditTests.cpp)
target_link_libraries(nsc_language_t15_zero_cost_audit_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t15_zero_cost_audit_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t15_zero_cost_audit_tests)
add_test(NAME nsc.language.t15.zero-cost-audit CONFIGURATIONS Parity COMMAND nsc_language_t15_zero_cost_audit_tests)

add_executable(
    nsc_language_t16_compatibility_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT16CompatibilityTests.cpp)
target_link_libraries(nsc_language_t16_compatibility_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t16_compatibility_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t16_compatibility_tests)
add_test(NAME nsc.language.t16.compatibility CONFIGURATIONS Parity COMMAND nsc_language_t16_compatibility_tests)

add_executable(
    nsc_language_t16_legacy_compat_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT16LegacyCompatTests.cpp)
target_link_libraries(nsc_language_t16_legacy_compat_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t16_legacy_compat_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t16_legacy_compat_tests)
add_test(NAME nsc.language.t16.legacy-compat CONFIGURATIONS Parity COMMAND nsc_language_t16_legacy_compat_tests)

add_executable(
    nsc_language_t16_migration_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT16MigrationTests.cpp)
target_link_libraries(nsc_language_t16_migration_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t16_migration_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t16_migration_tests)
add_test(NAME nsc.language.t16.migration CONFIGURATIONS Parity COMMAND nsc_language_t16_migration_tests)

add_executable(
    nsc_language_t17_release_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17ReleaseTests.cpp)
target_link_libraries(nsc_language_t17_release_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_release_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_release_tests)
add_test(NAME nsc.language.t17.release-contract CONFIGURATIONS Parity COMMAND nsc_language_t17_release_tests)

add_executable(
    nsc_language_t17_syntax_freeze_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17SyntaxFreezeTests.cpp)
target_link_libraries(nsc_language_t17_syntax_freeze_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_syntax_freeze_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_syntax_freeze_tests)
add_test(NAME nsc.language.t17.syntax-freeze CONFIGURATIONS Parity COMMAND nsc_language_t17_syntax_freeze_tests)

add_executable(
    nsc_language_t17_semantic_freeze_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17SemanticFreezeTests.cpp)
target_link_libraries(nsc_language_t17_semantic_freeze_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_semantic_freeze_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_semantic_freeze_tests)
add_test(NAME nsc.language.t17.semantic-freeze CONFIGURATIONS Parity COMMAND nsc_language_t17_semantic_freeze_tests)

add_executable(
    nsc_language_t17_win64_abi_freeze_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17Win64AbiFreezeTests.cpp)
target_link_libraries(nsc_language_t17_win64_abi_freeze_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_win64_abi_freeze_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_win64_abi_freeze_tests)
add_test(NAME nsc.language.t17.win64-abi-freeze CONFIGURATIONS Parity COMMAND nsc_language_t17_win64_abi_freeze_tests)

add_executable(
    nsc_language_t17_conformance_rc_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17ConformanceRcTests.cpp)
target_link_libraries(nsc_language_t17_conformance_rc_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_conformance_rc_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_conformance_rc_tests)
add_test(NAME nsc.language.t17.conformance-rc CONFIGURATIONS Parity COMMAND nsc_language_t17_conformance_rc_tests)

add_executable(
    nsc_language_t17_bilingual_spec_audit_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17BilingualSpecAuditTests.cpp)
target_link_libraries(nsc_language_t17_bilingual_spec_audit_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_bilingual_spec_audit_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_bilingual_spec_audit_tests)
add_test(NAME nsc.language.t17.bilingual-spec-audit CONFIGURATIONS Parity COMMAND nsc_language_t17_bilingual_spec_audit_tests)

add_executable(
    nsc_language_t17_release_candidates_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17ReleaseCandidatesTests.cpp)
target_link_libraries(nsc_language_t17_release_candidates_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_release_candidates_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_release_candidates_tests)
add_test(NAME nsc.language.t17.release-candidates CONFIGURATIONS Parity COMMAND nsc_language_t17_release_candidates_tests)

add_executable(
    nsc_language_t17_official_promotion_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT17OfficialPromotionTests.cpp)
target_link_libraries(nsc_language_t17_official_promotion_tests PRIVATE nsc_compilation)
target_compile_features(nsc_language_t17_official_promotion_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t17_official_promotion_tests)
add_test(NAME nsc.language.t17.official-promotion CONFIGURATIONS Parity COMMAND nsc_language_t17_official_promotion_tests)

add_test(
    NAME nsc.language.t00.conformance-harness CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/ns_conformance.py" --self-test)

add_test(
    NAME nsc.language.t00.conformance-compiler CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/ns_conformance.py"
        --compiler "$<TARGET_FILE:nsc>"
        --work-root "${CMAKE_CURRENT_BINARY_DIR}/ns3-conformance-t00"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance/t00/language-project.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/conformance/t00/language-mir.json")

add_test(
    NAME nsc.selfhost.bootstrap-profile-contract CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/selfhost/test_bootstrap_profile.py")
set_tests_properties(
    nsc.selfhost.bootstrap-profile-contract
    PROPERTIES ENVIRONMENT
        "PYTHONDONTWRITEBYTECODE=1;PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.selfhost.bootstrap-profile-positive CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-profile"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapProfile.cmake")
set_tests_properties(nsc.selfhost.bootstrap-profile-positive PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.compiler-host-workload CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-host-workload"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCompilerHostWorkload.cmake")
set_tests_properties(nsc.selfhost.compiler-host-workload PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.llvm-c-bridge CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-llvm-c-bridge"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLlvmCBridge.cmake")
set_tests_properties(nsc.selfhost.llvm-c-bridge PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.llvm-backend CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-llvm-backend"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLlvmBackend.cmake")
set_tests_properties(nsc.selfhost.llvm-backend PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.project-driver CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-project-driver"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpProjectDriver.cmake")
set_tests_properties(nsc.selfhost.project-driver PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.first-generation CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-first-generation"
        "-DLIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFirstGeneration.cmake")
set_tests_properties(nsc.selfhost.first-generation PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.image-replay-retired CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-image-replay-retired"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpImageReplayRetired.cmake")
set_tests_properties(nsc.selfhost.image-replay-retired PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-derived-backend CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-derived-backend"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceDerivedBackend.cmake")
set_tests_properties(nsc.selfhost.source-derived-backend PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-functions CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-functions"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceFunctions.cmake")
set_tests_properties(nsc.selfhost.source-functions PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-control-flow CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-control-flow"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceControlFlow.cmake")
set_tests_properties(nsc.selfhost.source-control-flow PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-loop-control CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-loop-control"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceLoopControl.cmake")
set_tests_properties(nsc.selfhost.source-loop-control PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-bool-void CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-bool-void"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceBoolVoid.cmake")
set_tests_properties(nsc.selfhost.source-bool-void PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-expressions CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-expressions"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceExpressions.cmake")
set_tests_properties(nsc.selfhost.source-expressions PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-integer-widths CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-integer-widths"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceIntegerWidths.cmake")
set_tests_properties(nsc.selfhost.source-integer-widths PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-pointers CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-pointers"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourcePointers.cmake")
set_tests_properties(nsc.selfhost.source-pointers PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-floating-scalars CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-floating-scalars"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceFloatingScalars.cmake")
set_tests_properties(nsc.selfhost.source-floating-scalars PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.source-graph CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-source-graph"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSourceGraph.cmake")
set_tests_properties(nsc.selfhost.source-graph PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.module-set CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-module-set"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpModuleSet.cmake")
set_tests_properties(nsc.selfhost.module-set PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.backend-general CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-backend-general"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBackendGeneral.cmake")
set_tests_properties(nsc.selfhost.backend-general PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.program-ir CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-program-ir"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpProgramIr.cmake")
set_tests_properties(nsc.selfhost.program-ir PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.backend-general)

add_test(
    NAME nsc.selfhost.data-layout CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-data-layout"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDataLayout.cmake")
set_tests_properties(nsc.selfhost.data-layout PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.program-ir)

add_test(
    NAME nsc.selfhost.object-model CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-object-model"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpObjectModel.cmake")
set_tests_properties(nsc.selfhost.object-model PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.data-layout)

add_test(
    NAME nsc.selfhost.native-text CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-native-text"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpNativeText.cmake")
set_tests_properties(nsc.selfhost.native-text PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.object-model)

add_test(
    NAME nsc.selfhost.arrays-memory CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-arrays-memory"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpArraysMemory.cmake")
set_tests_properties(nsc.selfhost.arrays-memory PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.native-text)

add_test(
    NAME nsc.selfhost.interop-base CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-interop-base"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInteropBase.cmake")
set_tests_properties(nsc.selfhost.interop-base PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.arrays-memory)

add_test(
    NAME nsc.selfhost.generics-aot CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-generics-aot"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpGenericsAot.cmake")
set_tests_properties(nsc.selfhost.generics-aot PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.interop-base)

add_test(NAME nsc.selfhost.ownership-cleanup CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-ownership-cleanup"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpOwnershipCleanup.cmake")
set_tests_properties(nsc.selfhost.ownership-cleanup PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.generics-aot)

add_test(NAME nsc.selfhost.callable-graph CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-callable-graph"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCallableGraph.cmake")
set_tests_properties(nsc.selfhost.callable-graph PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.ownership-cleanup)

add_test(NAME nsc.selfhost.bootstrap-surface CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-bootstrap-surface"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapSurface.cmake")
set_tests_properties(nsc.selfhost.bootstrap-surface PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.callable-graph)

add_test(NAME nsc.selfhost.eh-regions CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-eh-regions"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpEhRegions.cmake")
set_tests_properties(nsc.selfhost.eh-regions PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.bootstrap-surface)

add_test(NAME nsc.selfhost.driver-products CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-driver-products"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDriverProducts.cmake")
set_tests_properties(nsc.selfhost.driver-products PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.eh-regions)

add_test(NAME nsc.selfhost.bootstrap-dependencies CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-bootstrap-dependencies"
    "-DLIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpBootstrapDependencies.cmake")
set_tests_properties(nsc.selfhost.bootstrap-dependencies PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.driver-products)

add_test(NAME nsc.selfhost.self-hosted-generation CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSelfHostedGeneration.cmake")
set_tests_properties(nsc.selfhost.self-hosted-generation PROPERTIES
    RUN_SERIAL FALSE PROCESSORS 4 COST 1035
    DEPENDS nsc.selfhost.bootstrap-dependencies)

add_test(NAME nsc.selfhost.functional-equivalence CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh42"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFunctionalEquivalence.cmake")
set_tests_properties(nsc.selfhost.functional-equivalence PROPERTIES
    RUN_SERIAL FALSE PROCESSORS 4 COST 273
    DEPENDS nsc.selfhost.self-hosted-generation)

add_test(NAME nsc.selfhost.repeated-fixed-point CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh43"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRepeatedFixedPoint.cmake")
set_tests_properties(nsc.selfhost.repeated-fixed-point PROPERTIES
    RUN_SERIAL FALSE PROCESSORS 4 COST 849
    DEPENDS nsc.selfhost.self-hosted-generation)

add_test(NAME nsc.selfhost.cross-machine-determinism CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh44"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpCrossMachineDeterminism.cmake")
set_tests_properties(nsc.selfhost.cross-machine-determinism PROPERTIES
    RUN_SERIAL FALSE PROCESSORS 4 COST 1010
    DEPENDS nsc.selfhost.self-hosted-generation)

add_test(NAME nsc.selfhost.low-level-parity CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh45"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpLowLevelParity.cmake")
set_tests_properties(nsc.selfhost.low-level-parity PROPERTIES RUN_SERIAL TRUE
    DEPENDS "nsc.selfhost.functional-equivalence;nsc.selfhost.repeated-fixed-point;nsc.selfhost.cross-machine-determinism")

add_test(NAME nsc.selfhost.interop-parity CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh46"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInteropParity.cmake")
set_tests_properties(nsc.selfhost.interop-parity PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.low-level-parity)

set(_nsc_sh48_dependencies
    nsc.selfhost.self-hosted-generation
    nsc.selfhost.interop-parity)
if(NSC_TEST_NSASM AND EXISTS "${NSC_TEST_NSASM}")
    add_test(NAME nsc.selfhost.specialized-code CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh47"
        "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
        "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        "-DNSASM_EXECUTABLE=${NSC_TEST_NSASM}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSpecializedCode.cmake")
    set_tests_properties(nsc.selfhost.specialized-code PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.interop-parity)
    list(APPEND _nsc_sh48_dependencies nsc.selfhost.specialized-code)
else()
    message(STATUS "NSAsm integration gate SH47 is disabled; set NSC_TEST_NSASM to test the external assembler")
endif()

add_test(NAME nsc.selfhost.runtime-library CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh48"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DRUNTIME_ABI=${NSC_RUNTIME_ABI_CONTRACT}"
    "-DLINKER_EXECUTABLE=${CMAKE_LINKER}" "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRuntimeLibrary.cmake")
set_tests_properties(nsc.selfhost.runtime-library PROPERTIES
    RUN_SERIAL TRUE DEPENDS "${_nsc_sh48_dependencies}")

add_test(NAME nsc.selfhost.advanced-toolchain CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh49"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAdvancedToolchain.cmake")
set_tests_properties(nsc.selfhost.advanced-toolchain PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.runtime-library)

add_test(NAME nsc.selfhost.performance CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh50"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpPerformance.cmake")
set_tests_properties(nsc.selfhost.performance PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.advanced-toolchain)

add_test(NAME nsc.selfhost.developer-experience CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh51"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDeveloperExperience.cmake")
set_tests_properties(nsc.selfhost.developer-experience PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.performance)

add_test(NAME nsc.selfhost.robustness-final CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh52"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpRobustnessFinal.cmake")
set_tests_properties(nsc.selfhost.robustness-final PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.developer-experience)

add_test(NAME nsc.selfhost.distribution-final CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DBOOTSTRAP_COMPILER=$<TARGET_FILE:nsc>"
    "-DCMAKE_EXECUTABLE=${CMAKE_COMMAND}"
    "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh53"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDistributionFinal.cmake")
set_tests_properties(nsc.selfhost.distribution-final PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.robustness-final)

add_test(NAME nsc.selfhost.final-certification CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh54"
    "-DSH41_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sh41"
    "-DCTEST_EXECUTABLE=${CMAKE_CTEST_COMMAND}" "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFinalCertification.cmake")
set_tests_properties(nsc.selfhost.final-certification PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.distribution-final)

add_test(
    NAME nsc.selfhost.promotion-readiness CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}" "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}" "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-promotion-readiness"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpPromotionReadiness.cmake")
set_tests_properties(nsc.selfhost.promotion-readiness PROPERTIES RUN_SERIAL TRUE DEPENDS nsc.selfhost.low-level-parity)

add_test(
    NAME nsc.selfhost.tanda16-closure CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}" "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-tanda16-closure"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSelfHostClosure.cmake")
set_tests_properties(nsc.selfhost.tanda16-closure PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.nsc-next-skeleton CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-nsc-next-skeleton"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpNextSkeleton.cmake")
set_tests_properties(nsc.selfhost.nsc-next-skeleton PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.frontend CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-frontend"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpFrontend.cmake")
set_tests_properties(nsc.selfhost.frontend PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.selfhost.semantics CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-semantics"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpSemantics.cmake")
set_tests_properties(nsc.selfhost.semantics PROPERTIES RUN_SERIAL TRUE)

add_test(NAME nsc.selfhost.sbyte-type CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
    "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-sbyte-type"
    "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySelfhostSByteType.cmake")

add_test(
    NAME nsc.selfhost.ir CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-ir"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpIr.cmake")
set_tests_properties(nsc.selfhost.ir PROPERTIES RUN_SERIAL TRUE)

# A partir de aqui, todo add_executable() (via la funcion nsc_add_unit_test o directo) cae
# en build/tests/ en vez de build/bin/ -- ver comentario arriba.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)

function(nsc_add_unit_test target_name source_file test_name)
    add_executable(${target_name} EXCLUDE_FROM_ALL ${source_file})
    target_link_libraries(${target_name} PRIVATE nsc_frontend nsc_target)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    nsc_enable_warnings(${target_name})
    add_test(NAME ${test_name} CONFIGURATIONS Parity COMMAND ${target_name})
endfunction()

if(NSC_ENABLE_CONSOLIDATED_TESTS)
    add_subdirectory(tests/unit)
endif()

add_executable(
    nsc_language_service_identity_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceIdentityTests.cpp)
target_link_libraries(nsc_language_service_identity_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_identity_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_service_identity_tests)
add_test(NAME nsc.language-service.identity CONFIGURATIONS Parity COMMAND nsc_language_service_identity_tests)

add_executable(
    nsc_language_service_document_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceDocumentTests.cpp)
target_link_libraries(nsc_language_service_document_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_document_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_service_document_tests PRIVATE
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_service_document_tests)
add_test(NAME nsc.language-service.documents CONFIGURATIONS Parity COMMAND nsc_language_service_document_tests)

add_executable(
    nsc_language_service_protocol_types_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceProtocolTypesTests.cpp)
target_link_libraries(nsc_language_service_protocol_types_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_protocol_types_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_service_protocol_types_tests)
add_test(NAME nsc.language-service.protocol-types CONFIGURATIONS Parity COMMAND nsc_language_service_protocol_types_tests)

add_executable(
    nsc_language_service_snapshot_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceSnapshotTests.cpp)
target_link_libraries(nsc_language_service_snapshot_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_snapshot_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_service_snapshot_tests PRIVATE
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_service_snapshot_tests)
add_test(NAME nsc.language-service.snapshots CONFIGURATIONS Parity COMMAND nsc_language_service_snapshot_tests)

add_executable(
    nsc_language_service_symbol_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceSymbolTests.cpp)
target_link_libraries(nsc_language_service_symbol_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_symbol_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_service_symbol_tests PRIVATE
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_service_symbol_tests)
add_test(NAME nsc.language-service.symbols CONFIGURATIONS Parity COMMAND nsc_language_service_symbol_tests)

add_executable(
    nsc_language_service_advanced_query_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceAdvancedQueryTests.cpp)
target_link_libraries(nsc_language_service_advanced_query_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_advanced_query_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_service_advanced_query_tests PRIVATE
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_service_advanced_query_tests)
add_test(NAME nsc.language-service.advanced-queries CONFIGURATIONS Parity COMMAND nsc_language_service_advanced_query_tests)

add_executable(
    nsc_language_service_formatting_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceFormattingTests.cpp)
target_link_libraries(nsc_language_service_formatting_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_formatting_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_service_formatting_tests)
add_test(NAME nsc.language-service.formatting CONFIGURATIONS Parity COMMAND nsc_language_service_formatting_tests)

add_executable(
    nsc_language_service_code_action_tests EXCLUDE_FROM_ALL
    tests/unit/LanguageServiceCodeActionTests.cpp)
target_link_libraries(nsc_language_service_code_action_tests PRIVATE nsc_language_service)
target_compile_features(nsc_language_service_code_action_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_service_code_action_tests)
add_test(NAME nsc.language-service.code-actions CONFIGURATIONS Parity COMMAND nsc_language_service_code_action_tests)

add_executable(nsc_target_data_layout_tests EXCLUDE_FROM_ALL tests/unit/TargetDataLayoutTests.cpp)
target_link_libraries(nsc_target_data_layout_tests PRIVATE nsc_target)
target_compile_features(nsc_target_data_layout_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_target_data_layout_tests)
add_test(NAME nsc.target-data-layout CONFIGURATIONS Parity COMMAND nsc_target_data_layout_tests)



















add_executable(nsc_project_compilation_tests EXCLUDE_FROM_ALL tests/unit/ProjectCompilationTests.cpp)
target_link_libraries(nsc_project_compilation_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_compilation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_compilation_tests)
add_test(NAME nsc.project-compilation CONFIGURATIONS Parity COMMAND nsc_project_compilation_tests)

add_executable(nsc_project_name_lookup_tests EXCLUDE_FROM_ALL tests/unit/ProjectNameLookupTests.cpp)
target_link_libraries(nsc_project_name_lookup_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_name_lookup_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_name_lookup_tests)
add_test(NAME nsc.project-name-lookup CONFIGURATIONS Parity COMMAND nsc_project_name_lookup_tests)

add_executable(nsc_namespace_function_model_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionModelTests.cpp)
target_link_libraries(nsc_namespace_function_model_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_model_tests)
add_test(NAME nsc.namespace-function-model CONFIGURATIONS Parity COMMAND nsc_namespace_function_model_tests)

add_executable(nsc_namespace_function_signature_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionSignatureTests.cpp)
target_link_libraries(nsc_namespace_function_signature_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_signature_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_signature_tests)
add_test(NAME nsc.namespace-function-signatures CONFIGURATIONS Parity COMMAND nsc_namespace_function_signature_tests)

add_executable(nsc_namespace_function_lookup_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionLookupTests.cpp)
target_link_libraries(nsc_namespace_function_lookup_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_lookup_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_lookup_tests)
add_test(NAME nsc.namespace-function-lookup CONFIGURATIONS Parity COMMAND nsc_namespace_function_lookup_tests)

add_executable(nsc_namespace_function_identity_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionIdentityTests.cpp)
target_link_libraries(nsc_namespace_function_identity_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_identity_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_identity_tests)
add_test(NAME nsc.namespace-function-identity CONFIGURATIONS Parity COMMAND nsc_namespace_function_identity_tests)

add_executable(nsc_namespace_function_body_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionBodyTests.cpp)
target_link_libraries(nsc_namespace_function_body_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_body_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_body_tests)
add_test(NAME nsc.namespace-function-bodies CONFIGURATIONS Parity COMMAND nsc_namespace_function_body_tests)

add_executable(nsc_namespace_function_hir_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionHirTests.cpp)
target_link_libraries(nsc_namespace_function_hir_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_hir_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_hir_tests)
add_test(NAME nsc.namespace-function-hir CONFIGURATIONS Parity COMMAND nsc_namespace_function_hir_tests)

add_executable(nsc_namespace_function_mir_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionMirTests.cpp)
target_link_libraries(nsc_namespace_function_mir_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_mir_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_mir_tests)
add_test(NAME nsc.namespace-function-mir CONFIGURATIONS Parity COMMAND nsc_namespace_function_mir_tests)







add_executable(nsc_namespace_function_entry_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionEntryPointTests.cpp)
target_link_libraries(nsc_namespace_function_entry_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_namespace_function_entry_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_entry_tests)
add_test(NAME nsc.namespace-function-entry CONFIGURATIONS Parity COMMAND nsc_namespace_function_entry_tests)
add_executable(nsc_namespace_state_model_tests EXCLUDE_FROM_ALL tests/unit/NamespaceStateModelTests.cpp)
target_link_libraries(nsc_namespace_state_model_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target nsc_compilation)
target_compile_features(nsc_namespace_state_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_state_model_tests)
add_test(NAME nsc.namespace-state-model CONFIGURATIONS Parity COMMAND nsc_namespace_state_model_tests)

add_executable(nsc_namespace_function_metadata_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionMetadataTests.cpp)
target_link_libraries(nsc_namespace_function_metadata_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_namespace_function_metadata_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_metadata_tests)
add_test(NAME nsc.namespace-function-metadata CONFIGURATIONS Parity COMMAND nsc_namespace_function_metadata_tests)

add_executable(nsc_namespace_function_c_abi_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionCAbiTests.cpp)
target_link_libraries(nsc_namespace_function_c_abi_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_namespace_function_c_abi_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_c_abi_tests)
add_test(NAME nsc.namespace-function-c-abi CONFIGURATIONS Parity COMMAND nsc_namespace_function_c_abi_tests)

add_executable(nsc_namespace_function_generic_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionGenericTests.cpp)
target_link_libraries(nsc_namespace_function_generic_tests PRIVATE nsc_driver nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_namespace_function_generic_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_generic_tests)
add_test(NAME nsc.namespace-function-generics CONFIGURATIONS Parity COMMAND nsc_namespace_function_generic_tests)

nsc_add_unit_test(nsc_source_manager_tests tests/unit/SourceManagerTests.cpp nsc.source-manager)
nsc_add_unit_test(nsc_diagnostic_tests tests/unit/DiagnosticTests.cpp nsc.diagnostics)
nsc_add_unit_test(nsc_lexer_tests tests/unit/LexerTests.cpp nsc.lexer)
nsc_add_unit_test(nsc_parser_tests tests/unit/ParserTests.cpp nsc.parser)
nsc_add_unit_test(
    nsc_integrated_assembly_grammar_tests
    tests/unit/IntegratedAssemblyGrammarTests.cpp
    nsc.integrated-assembly.grammar)
add_executable(
    nsc_integrated_assembly_mir_tests EXCLUDE_FROM_ALL
    tests/unit/IntegratedAssemblyMirTests.cpp)
target_link_libraries(
    nsc_integrated_assembly_mir_tests PRIVATE nsc_llvm nsc_frontend nsc_compilation)
target_compile_features(nsc_integrated_assembly_mir_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_integrated_assembly_mir_tests)
add_test(NAME nsc.integrated-assembly.mir CONFIGURATIONS Parity COMMAND nsc_integrated_assembly_mir_tests)
nsc_add_unit_test(nsc_namespace_syntax_tests tests/unit/NamespaceSyntaxTests.cpp nsc.namespace-syntax)
nsc_add_unit_test(nsc_class_declaration_tests tests/unit/ClassDeclarationTests.cpp nsc.class-declarations)
nsc_add_unit_test(nsc_class_member_syntax_tests tests/unit/ClassMemberSyntaxTests.cpp nsc.class-member-syntax)
nsc_add_unit_test(nsc_constructor_syntax_tests tests/unit/ConstructorSyntaxTests.cpp nsc.constructor-syntax)
nsc_add_unit_test(
    nsc_item317_placement_construction_syntax_tests
    tests/unit/Item317PlacementConstructionSyntaxTests.cpp
    nsc.item317.placement-construction-syntax)
add_executable(
    nsc_item318_placement_construction_lowering_tests EXCLUDE_FROM_ALL
    tests/unit/Item318PlacementConstructionLoweringTests.cpp)
target_link_libraries(nsc_item318_placement_construction_lowering_tests PRIVATE nsc_driver)
target_compile_features(nsc_item318_placement_construction_lowering_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item318_placement_construction_lowering_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item318_placement_construction_lowering_tests)
add_test(
    NAME nsc.item318.placement-construction-lowering CONFIGURATIONS Parity
    COMMAND nsc_item318_placement_construction_lowering_tests)
add_executable(
    nsc_item319_explicit_object_destruction_tests EXCLUDE_FROM_ALL
    tests/unit/Item319ExplicitObjectDestructionTests.cpp)
target_link_libraries(nsc_item319_explicit_object_destruction_tests PRIVATE nsc_driver)
target_compile_features(nsc_item319_explicit_object_destruction_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item319_explicit_object_destruction_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item319_explicit_object_destruction_tests)
add_test(
    NAME nsc.item319.explicit-object-destruction CONFIGURATIONS Parity
    COMMAND nsc_item319_explicit_object_destruction_tests)
add_executable(
    nsc_item320_object_storage_ownership_tests EXCLUDE_FROM_ALL
    tests/unit/Item320ObjectStorageOwnershipTests.cpp)
target_link_libraries(nsc_item320_object_storage_ownership_tests PRIVATE nsc_driver)
target_compile_features(nsc_item320_object_storage_ownership_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item320_object_storage_ownership_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item320_object_storage_ownership_tests)
add_test(
    NAME nsc.item320.object-storage-ownership CONFIGURATIONS Parity
    COMMAND nsc_item320_object_storage_ownership_tests)
add_executable(
    nsc_item321_noheap_context_tests EXCLUDE_FROM_ALL
    tests/unit/Item321NoHeapContextTests.cpp)
target_link_libraries(nsc_item321_noheap_context_tests PRIVATE nsc_driver)
target_compile_features(nsc_item321_noheap_context_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item321_noheap_context_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item321_noheap_context_tests)
add_test(
    NAME nsc.item321.noheap-context CONFIGURATIONS Parity
    COMMAND nsc_item321_noheap_context_tests)
add_executable(
    nsc_item322_noheap_propagation_tests EXCLUDE_FROM_ALL
    tests/unit/Item322NoHeapPropagationTests.cpp)
target_link_libraries(nsc_item322_noheap_propagation_tests PRIVATE nsc_driver)
target_compile_features(nsc_item322_noheap_propagation_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item322_noheap_propagation_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item322_noheap_propagation_tests)
add_test(
    NAME nsc.item322.noheap-propagation CONFIGURATIONS Parity
    COMMAND nsc_item322_noheap_propagation_tests)
add_executable(
    nsc_operator_in_missing_evidence_tests EXCLUDE_FROM_ALL
    tests/unit/OperatorInMissingEvidenceTests.cpp)
target_link_libraries(nsc_operator_in_missing_evidence_tests PRIVATE nsc_driver)
target_compile_features(nsc_operator_in_missing_evidence_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_operator_in_missing_evidence_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_operator_in_missing_evidence_tests)
add_test(
    NAME nsc.compiler.operator-in-missing-evidence CONFIGURATIONS Parity
    COMMAND nsc_operator_in_missing_evidence_tests)
add_executable(
    nsc_item323_stack_class_escape_analysis_tests EXCLUDE_FROM_ALL
    tests/unit/Item323StackClassEscapeAnalysisTests.cpp)
target_link_libraries(nsc_item323_stack_class_escape_analysis_tests PRIVATE nsc_driver)
target_compile_features(nsc_item323_stack_class_escape_analysis_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item323_stack_class_escape_analysis_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item323_stack_class_escape_analysis_tests)
add_test(
    NAME nsc.item323.stack-class-escape-analysis CONFIGURATIONS Parity
    COMMAND nsc_item323_stack_class_escape_analysis_tests)
add_executable(
    nsc_item324_anonymous_struct_tests EXCLUDE_FROM_ALL
    tests/unit/Item324AnonymousStructTests.cpp)
target_link_libraries(nsc_item324_anonymous_struct_tests PRIVATE nsc_driver)
target_compile_features(nsc_item324_anonymous_struct_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item324_anonymous_struct_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item324_anonymous_struct_tests)
add_test(
    NAME nsc.item324.anonymous-struct CONFIGURATIONS Parity
    COMMAND nsc_item324_anonymous_struct_tests)
add_executable(
    nsc_item325_anonymous_union_tests EXCLUDE_FROM_ALL
    tests/unit/Item325AnonymousUnionTests.cpp)
target_link_libraries(nsc_item325_anonymous_union_tests PRIVATE nsc_driver)
target_compile_features(nsc_item325_anonymous_union_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item325_anonymous_union_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item325_anonymous_union_tests)
add_test(
    NAME nsc.item325.anonymous-union CONFIGURATIONS Parity
    COMMAND nsc_item325_anonymous_union_tests)
add_executable(
    nsc_item326_anonymous_member_promotion_tests EXCLUDE_FROM_ALL
    tests/unit/Item326AnonymousMemberPromotionTests.cpp)
target_link_libraries(nsc_item326_anonymous_member_promotion_tests PRIVATE nsc_driver)
target_compile_features(nsc_item326_anonymous_member_promotion_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item326_anonymous_member_promotion_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item326_anonymous_member_promotion_tests)
add_test(
    NAME nsc.item326.anonymous-member-promotion CONFIGURATIONS Parity
    COMMAND nsc_item326_anonymous_member_promotion_tests)
add_executable(
    nsc_item327_bitfield_syntax_tests EXCLUDE_FROM_ALL
    tests/unit/Item327BitFieldSyntaxTests.cpp)
target_link_libraries(nsc_item327_bitfield_syntax_tests PRIVATE nsc_driver)
target_compile_features(nsc_item327_bitfield_syntax_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item327_bitfield_syntax_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item327_bitfield_syntax_tests)
add_test(
    NAME nsc.item327.bitfield-syntax CONFIGURATIONS Parity
    COMMAND nsc_item327_bitfield_syntax_tests)
add_executable(
    nsc_item328_msvc_bitfield_layout_tests EXCLUDE_FROM_ALL
    tests/unit/Item328MsvcBitFieldLayoutTests.cpp)
target_link_libraries(nsc_item328_msvc_bitfield_layout_tests PRIVATE nsc_driver)
target_compile_features(nsc_item328_msvc_bitfield_layout_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item328_msvc_bitfield_layout_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item328_msvc_bitfield_layout_tests)
add_test(
    NAME nsc.item328.msvc-bitfield-layout CONFIGURATIONS Parity
    COMMAND nsc_item328_msvc_bitfield_layout_tests)
add_executable(
    nsc_item329_bitfield_access_tests EXCLUDE_FROM_ALL
    tests/unit/Item329BitFieldAccessTests.cpp)
target_link_libraries(nsc_item329_bitfield_access_tests PRIVATE nsc_driver)
target_compile_features(nsc_item329_bitfield_access_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item329_bitfield_access_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item329_bitfield_access_tests)
add_test(
    NAME nsc.item329.bitfield-access CONFIGURATIONS Parity
    COMMAND nsc_item329_bitfield_access_tests)
add_executable(
    nsc_item330_volatile_bitfield_tests EXCLUDE_FROM_ALL
    tests/unit/Item330VolatileBitFieldTests.cpp)
target_link_libraries(nsc_item330_volatile_bitfield_tests PRIVATE nsc_driver)
target_compile_features(nsc_item330_volatile_bitfield_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item330_volatile_bitfield_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item330_volatile_bitfield_tests)
add_test(
    NAME nsc.item330.volatile-bitfields CONFIGURATIONS Parity
    COMMAND nsc_item330_volatile_bitfield_tests)
add_executable(
    nsc_item331_variadic_c_declaration_tests EXCLUDE_FROM_ALL
    tests/unit/Item331VariadicCDeclarationTests.cpp)
target_link_libraries(nsc_item331_variadic_c_declaration_tests PRIVATE nsc_driver)
target_compile_features(nsc_item331_variadic_c_declaration_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item331_variadic_c_declaration_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item331_variadic_c_declaration_tests)
add_test(
    NAME nsc.item331.variadic-c-declarations CONFIGURATIONS Parity
    COMMAND nsc_item331_variadic_c_declaration_tests)
add_executable(
    nsc_item332_c_vararg_promotion_tests EXCLUDE_FROM_ALL
    tests/unit/Item332CVarargPromotionTests.cpp)
target_link_libraries(nsc_item332_c_vararg_promotion_tests PRIVATE nsc_driver)
target_compile_features(nsc_item332_c_vararg_promotion_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item332_c_vararg_promotion_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item332_c_vararg_promotion_tests)
add_test(
    NAME nsc.item332.c-vararg-promotions CONFIGURATIONS Parity
    COMMAND nsc_item332_c_vararg_promotion_tests)
add_executable(
    nsc_item334_declarative_sdk_format_tests EXCLUDE_FROM_ALL
    tests/unit/Item334DeclarativeSdkFormatTests.cpp)
target_link_libraries(nsc_item334_declarative_sdk_format_tests PRIVATE nsc_compilation)
target_compile_features(nsc_item334_declarative_sdk_format_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item334_declarative_sdk_format_tests)
add_test(
    NAME nsc.item334.declarative-sdk-format CONFIGURATIONS Parity
    COMMAND nsc_item334_declarative_sdk_format_tests)
add_executable(
    nsc_item335_sdk_mapping_tests EXCLUDE_FROM_ALL
    tests/unit/Item335SdkMappingTests.cpp)
target_link_libraries(nsc_item335_sdk_mapping_tests PRIVATE nsc_compilation)
target_compile_features(nsc_item335_sdk_mapping_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item335_sdk_mapping_tests)
add_test(
    NAME nsc.item335.sdk-mapping CONFIGURATIONS Parity
    COMMAND nsc_item335_sdk_mapping_tests)
add_executable(
    nsc_item336_sdk_target_selection_tests EXCLUDE_FROM_ALL
    tests/unit/Item336SdkTargetSelectionTests.cpp)
target_link_libraries(nsc_item336_sdk_target_selection_tests PRIVATE nsc_compilation)
target_compile_features(nsc_item336_sdk_target_selection_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item336_sdk_target_selection_tests)
add_test(
    NAME nsc.item336.sdk-target-selection CONFIGURATIONS Parity
    COMMAND nsc_item336_sdk_target_selection_tests)
add_executable(
    nsc_item337_sdk_diagnostics_tests EXCLUDE_FROM_ALL
    tests/unit/Item337SdkDiagnosticsTests.cpp)
target_link_libraries(nsc_item337_sdk_diagnostics_tests PRIVATE nsc_compilation)
target_compile_features(nsc_item337_sdk_diagnostics_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item337_sdk_diagnostics_tests)
add_test(
    NAME nsc.item337.sdk-diagnostics CONFIGURATIONS Parity
    COMMAND nsc_item337_sdk_diagnostics_tests)
add_executable(
    nsc_item338_raw_com_vtable_tests EXCLUDE_FROM_ALL
    tests/unit/Item338RawComVtableTests.cpp)
target_link_libraries(nsc_item338_raw_com_vtable_tests PRIVATE nsc_driver)
target_compile_features(nsc_item338_raw_com_vtable_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item338_raw_com_vtable_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item338_raw_com_vtable_tests)
add_test(
    NAME nsc.item338.raw-com-vtable CONFIGURATIONS Parity
    COMMAND nsc_item338_raw_com_vtable_tests)
add_executable(
    nsc_item339_com_vtable_production_tests EXCLUDE_FROM_ALL
    tests/unit/Item339ComVtableProductionTests.cpp)
target_link_libraries(nsc_item339_com_vtable_production_tests PRIVATE nsc_driver)
target_compile_features(nsc_item339_com_vtable_production_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item339_com_vtable_production_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item339_com_vtable_production_tests)
add_test(
    NAME nsc.item339.com-vtable-production CONFIGURATIONS Parity
    COMMAND nsc_item339_com_vtable_production_tests)
add_executable(
    nsc_item340_com_function_pointer_tests EXCLUDE_FROM_ALL
    tests/unit/Item340ComFunctionPointerTests.cpp)
target_link_libraries(nsc_item340_com_function_pointer_tests PRIVATE nsc_driver)
target_compile_features(nsc_item340_com_function_pointer_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item340_com_function_pointer_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item340_com_function_pointer_tests)
add_test(
    NAME nsc.item340.com-function-pointers CONFIGURATIONS Parity
    COMMAND nsc_item340_com_function_pointer_tests)
add_executable(
    nsc_item341_exception_safe_com_thunk_tests EXCLUDE_FROM_ALL
    tests/unit/Item341ExceptionSafeComThunkTests.cpp)
target_link_libraries(nsc_item341_exception_safe_com_thunk_tests PRIVATE nsc_driver)
target_compile_features(nsc_item341_exception_safe_com_thunk_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item341_exception_safe_com_thunk_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item341_exception_safe_com_thunk_tests)
add_test(
    NAME nsc.item341.exception-safe-com-thunk CONFIGURATIONS Parity
    COMMAND nsc_item341_exception_safe_com_thunk_tests)
add_executable(
    nsc_item342_aggregate_abi_matrix_tests EXCLUDE_FROM_ALL
    tests/unit/Item342AggregateAbiMatrixTests.cpp)
target_link_libraries(nsc_item342_aggregate_abi_matrix_tests PRIVATE nsc_driver)
target_compile_features(nsc_item342_aggregate_abi_matrix_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item342_aggregate_abi_matrix_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item342_aggregate_abi_matrix_tests)
add_test(
    NAME nsc.item342.aggregate-abi-matrix CONFIGURATIONS Parity
    COMMAND nsc_item342_aggregate_abi_matrix_tests)
add_executable(
    nsc_item343_callback_output_parameter_tests EXCLUDE_FROM_ALL
    tests/unit/Item343CallbackOutputParameterTests.cpp)
target_link_libraries(nsc_item343_callback_output_parameter_tests PRIVATE nsc_driver)
target_compile_features(nsc_item343_callback_output_parameter_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item343_callback_output_parameter_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item343_callback_output_parameter_tests)
add_test(
    NAME nsc.item343.callback-output-parameters CONFIGURATIONS Parity
    COMMAND nsc_item343_callback_output_parameter_tests)
add_executable(
    nsc_item344_vectorcall_tests EXCLUDE_FROM_ALL
    tests/unit/Item344VectorCallTests.cpp)
target_link_libraries(nsc_item344_vectorcall_tests PRIVATE nsc_driver)
target_compile_features(nsc_item344_vectorcall_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item344_vectorcall_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item344_vectorcall_tests)
add_test(NAME nsc.item344.vectorcall CONFIGURATIONS Parity COMMAND nsc_item344_vectorcall_tests)
add_executable(
    nsc_item345_vectorcall_hva_tests EXCLUDE_FROM_ALL
    tests/unit/Item345VectorCallHvaTests.cpp)
target_link_libraries(nsc_item345_vectorcall_hva_tests PRIVATE nsc_driver)
target_compile_features(nsc_item345_vectorcall_hva_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item345_vectorcall_hva_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item345_vectorcall_hva_tests)
add_test(NAME nsc.item345.vectorcall-hva CONFIGURATIONS Parity COMMAND nsc_item345_vectorcall_hva_tests)





add_executable(
    nsc_item347_integer_vector_128_tests EXCLUDE_FROM_ALL
    tests/unit/Item347IntegerVector128Tests.cpp)
target_link_libraries(nsc_item347_integer_vector_128_tests PRIVATE nsc_driver)
target_compile_features(nsc_item347_integer_vector_128_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item347_integer_vector_128_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item347_integer_vector_128_tests)
add_test(
    NAME nsc.item347.integer-vector-128 CONFIGURATIONS Parity
    COMMAND nsc_item347_integer_vector_128_tests)
add_executable(
    nsc_item348_floating_vector_256_tests EXCLUDE_FROM_ALL
    tests/unit/Item348FloatingVector256Tests.cpp)
target_link_libraries(nsc_item348_floating_vector_256_tests PRIVATE nsc_driver)
target_compile_features(nsc_item348_floating_vector_256_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item348_floating_vector_256_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item348_floating_vector_256_tests)
add_test(
    NAME nsc.item348.floating-vector-256 CONFIGURATIONS Parity
    COMMAND nsc_item348_floating_vector_256_tests)
add_executable(
    nsc_item349_integer_vector_256_tests EXCLUDE_FROM_ALL
    tests/unit/Item349IntegerVector256Tests.cpp)
target_link_libraries(nsc_item349_integer_vector_256_tests PRIVATE nsc_driver)
target_compile_features(nsc_item349_integer_vector_256_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item349_integer_vector_256_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item349_integer_vector_256_tests)
add_test(
    NAME nsc.item349.integer-vector-256 CONFIGURATIONS Parity
    COMMAND nsc_item349_integer_vector_256_tests)
add_executable(
    nsc_item350_aligned_simd_memory_tests EXCLUDE_FROM_ALL
    tests/unit/Item350AlignedSimdMemoryTests.cpp)
target_link_libraries(nsc_item350_aligned_simd_memory_tests PRIVATE nsc_driver)
target_compile_features(nsc_item350_aligned_simd_memory_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item350_aligned_simd_memory_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item350_aligned_simd_memory_tests)
add_test(
    NAME nsc.item350.aligned-simd-memory CONFIGURATIONS Parity
    COMMAND nsc_item350_aligned_simd_memory_tests)
add_executable(
    nsc_item351_unaligned_simd_memory_tests EXCLUDE_FROM_ALL
    tests/unit/Item351UnalignedSimdMemoryTests.cpp)
target_link_libraries(nsc_item351_unaligned_simd_memory_tests PRIVATE nsc_driver)
target_compile_features(nsc_item351_unaligned_simd_memory_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item351_unaligned_simd_memory_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item351_unaligned_simd_memory_tests)
add_test(
    NAME nsc.item351.unaligned-simd-memory CONFIGURATIONS Parity
    COMMAND nsc_item351_unaligned_simd_memory_tests)
add_executable(
    nsc_item352_compact_float_vector_tests EXCLUDE_FROM_ALL
    tests/unit/Item352CompactFloatVectorTests.cpp)
target_link_libraries(nsc_item352_compact_float_vector_tests PRIVATE nsc_driver)
target_compile_features(nsc_item352_compact_float_vector_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item352_compact_float_vector_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item352_compact_float_vector_tests)
add_test(NAME nsc.item352.compact-float-vector CONFIGURATIONS Parity COMMAND nsc_item352_compact_float_vector_tests)
add_executable(
    nsc_item353_native_matrix_tests EXCLUDE_FROM_ALL
    tests/unit/Item353NativeMatrixTests.cpp)
target_link_libraries(nsc_item353_native_matrix_tests PRIVATE nsc_driver)
target_compile_features(nsc_item353_native_matrix_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item353_native_matrix_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item353_native_matrix_tests)
add_test(NAME nsc.item353.native-matrix CONFIGURATIONS Parity COMMAND nsc_item353_native_matrix_tests)
add_executable(nsc_item354_half_precision_tests EXCLUDE_FROM_ALL tests/unit/Item354HalfPrecisionTests.cpp)
target_link_libraries(nsc_item354_half_precision_tests PRIVATE nsc_driver)
target_compile_features(nsc_item354_half_precision_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item354_half_precision_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item354_half_precision_tests)
add_test(NAME nsc.item354.half-precision CONFIGURATIONS Parity COMMAND nsc_item354_half_precision_tests)
add_executable(nsc_item355_packed_gpu_format_tests EXCLUDE_FROM_ALL tests/unit/Item355PackedGpuFormatTests.cpp)
target_link_libraries(nsc_item355_packed_gpu_format_tests PRIVATE nsc_driver)
target_compile_features(nsc_item355_packed_gpu_format_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item355_packed_gpu_format_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item355_packed_gpu_format_tests)
add_test(NAME nsc.item355.packed-gpu-format CONFIGURATIONS Parity COMMAND nsc_item355_packed_gpu_format_tests)
add_executable(nsc_item356_simd_shuffle_tests EXCLUDE_FROM_ALL tests/unit/Item356SimdShuffleTests.cpp)
target_link_libraries(nsc_item356_simd_shuffle_tests PRIVATE nsc_driver)
target_compile_features(nsc_item356_simd_shuffle_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item356_simd_shuffle_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item356_simd_shuffle_tests)
add_test(NAME nsc.item356.simd-shuffle CONFIGURATIONS Parity COMMAND nsc_item356_simd_shuffle_tests)
add_executable(nsc_item357_vector_math_tests EXCLUDE_FROM_ALL tests/unit/Item357VectorMathTests.cpp)
target_link_libraries(nsc_item357_vector_math_tests PRIVATE nsc_driver)
target_compile_features(nsc_item357_vector_math_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item357_vector_math_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item357_vector_math_tests)
add_test(NAME nsc.item357.vector-math CONFIGURATIONS Parity COMMAND nsc_item357_vector_math_tests)
add_executable(nsc_item358_vector_root_fma_tests EXCLUDE_FROM_ALL tests/unit/Item358VectorRootFmaTests.cpp)
target_link_libraries(nsc_item358_vector_root_fma_tests PRIVATE nsc_driver)
target_compile_features(nsc_item358_vector_root_fma_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item358_vector_root_fma_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item358_vector_root_fma_tests)
add_test(NAME nsc.item358.vector-root-fma CONFIGURATIONS Parity COMMAND nsc_item358_vector_root_fma_tests)
add_executable(nsc_item359_bit_count_intrinsic_tests EXCLUDE_FROM_ALL tests/unit/Item359BitCountIntrinsicTests.cpp)
target_link_libraries(nsc_item359_bit_count_intrinsic_tests PRIVATE nsc_driver)
target_compile_features(nsc_item359_bit_count_intrinsic_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item359_bit_count_intrinsic_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item359_bit_count_intrinsic_tests)
add_test(NAME nsc.item359.bit-count-intrinsic CONFIGURATIONS Parity COMMAND nsc_item359_bit_count_intrinsic_tests)
add_executable(nsc_item360_rotate_byte_swap_tests EXCLUDE_FROM_ALL tests/unit/Item360RotateByteSwapTests.cpp)
target_link_libraries(nsc_item360_rotate_byte_swap_tests PRIVATE nsc_driver)
target_compile_features(nsc_item360_rotate_byte_swap_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item360_rotate_byte_swap_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item360_rotate_byte_swap_tests)
add_test(NAME nsc.item360.rotate-byte-swap CONFIGURATIONS Parity COMMAND nsc_item360_rotate_byte_swap_tests)
add_executable(nsc_item361_prefetch_pause_tests EXCLUDE_FROM_ALL tests/unit/Item361PrefetchPauseTests.cpp)
target_link_libraries(nsc_item361_prefetch_pause_tests PRIVATE nsc_driver)
target_compile_features(nsc_item361_prefetch_pause_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item361_prefetch_pause_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item361_prefetch_pause_tests)
add_test(NAME nsc.item361.prefetch-pause CONFIGURATIONS Parity COMMAND nsc_item361_prefetch_pause_tests)
add_executable(nsc_item362_cpu_timestamp_tests EXCLUDE_FROM_ALL tests/unit/Item362CpuTimestampTests.cpp)
target_link_libraries(nsc_item362_cpu_timestamp_tests PRIVATE nsc_driver)
target_compile_features(nsc_item362_cpu_timestamp_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item362_cpu_timestamp_tests PRIVATE NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item362_cpu_timestamp_tests)
add_test(NAME nsc.item362.cpu-timestamp CONFIGURATIONS Parity COMMAND nsc_item362_cpu_timestamp_tests)

foreach(nsc_numeric_test IN ITEMS
    nsc_item347_integer_vector_128_tests nsc_item348_floating_vector_256_tests
    nsc_item349_integer_vector_256_tests nsc_item350_aligned_simd_memory_tests
    nsc_item351_unaligned_simd_memory_tests nsc_item352_compact_float_vector_tests
    nsc_item353_native_matrix_tests nsc_item354_half_precision_tests
    nsc_item355_packed_gpu_format_tests nsc_item356_simd_shuffle_tests
    nsc_item357_vector_math_tests nsc_item358_vector_root_fma_tests
    nsc_item359_bit_count_intrinsic_tests nsc_item360_rotate_byte_swap_tests
    nsc_item361_prefetch_pause_tests nsc_item362_cpu_timestamp_tests)
    target_compile_definitions(${nsc_numeric_test} PRIVATE NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
endforeach()

add_executable(nsc_item363_cpu_feature_selection_tests EXCLUDE_FROM_ALL tests/unit/Item363CpuFeatureSelectionTests.cpp)
target_link_libraries(nsc_item363_cpu_feature_selection_tests PRIVATE nsc_llvm nsc_target)
target_compile_features(nsc_item363_cpu_feature_selection_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item363_cpu_feature_selection_tests)
add_test(NAME nsc.item363.cpu-feature-selection CONFIGURATIONS Parity COMMAND nsc_item363_cpu_feature_selection_tests)

add_executable(nsc_item364_floating_point_mode_tests EXCLUDE_FROM_ALL tests/unit/Item364FloatingPointModeTests.cpp)
target_link_libraries(nsc_item364_floating_point_mode_tests PRIVATE nsc_driver)
target_compile_features(nsc_item364_floating_point_mode_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item364_floating_point_mode_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item364_floating_point_mode_tests)
add_test(NAME nsc.item364.floating-point-modes CONFIGURATIONS Parity COMMAND nsc_item364_floating_point_mode_tests)

add_executable(nsc_item365_fma_contract_policy_tests EXCLUDE_FROM_ALL tests/unit/Item365FmaContractPolicyTests.cpp)
target_link_libraries(nsc_item365_fma_contract_policy_tests PRIVATE nsc_driver)
target_compile_features(nsc_item365_fma_contract_policy_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item365_fma_contract_policy_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item365_fma_contract_policy_tests)
add_test(NAME nsc.item365.fma-contract-policy CONFIGURATIONS Parity COMMAND nsc_item365_fma_contract_policy_tests)

add_executable(nsc_item366_rounding_control_tests EXCLUDE_FROM_ALL tests/unit/Item366RoundingControlTests.cpp)
target_link_libraries(nsc_item366_rounding_control_tests PRIVATE nsc_driver)
target_compile_features(nsc_item366_rounding_control_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item366_rounding_control_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item366_rounding_control_tests)
add_test(NAME nsc.item366.rounding-control CONFIGURATIONS Parity COMMAND nsc_item366_rounding_control_tests)

add_executable(nsc_item367_denormal_control_tests EXCLUDE_FROM_ALL tests/unit/Item367DenormalControlTests.cpp)
target_link_libraries(nsc_item367_denormal_control_tests PRIVATE nsc_driver)
target_compile_features(nsc_item367_denormal_control_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item367_denormal_control_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_item367_denormal_control_tests)
add_test(NAME nsc.item367.denormal-control CONFIGURATIONS Parity COMMAND nsc_item367_denormal_control_tests)

add_executable(nsc_item368_thread_fp_state_tests EXCLUDE_FROM_ALL tests/unit/Item368ThreadFloatingPointStateTests.cpp)
target_link_libraries(nsc_item368_thread_fp_state_tests PRIVATE nsc_llvm)
target_compile_features(nsc_item368_thread_fp_state_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item368_thread_fp_state_tests)
add_test(NAME nsc.item368.thread-fp-state CONFIGURATIONS Parity COMMAND nsc_item368_thread_fp_state_tests)

add_executable(nsc_item369_deterministic_math_tests EXCLUDE_FROM_ALL tests/unit/Item369DeterministicMathTests.cpp)
target_link_libraries(nsc_item369_deterministic_math_tests PRIVATE nsc_driver)
target_compile_features(nsc_item369_deterministic_math_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item369_deterministic_math_tests PRIVATE NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_item369_deterministic_math_tests)
add_test(NAME nsc.item369.deterministic-math CONFIGURATIONS Parity COMMAND nsc_item369_deterministic_math_tests)








add_executable(nsc_item371_native_thread_pool_tests EXCLUDE_FROM_ALL
    tests/unit/Item371NativeThreadPoolTests.cpp)
target_link_libraries(nsc_item371_native_thread_pool_tests PRIVATE nsc_driver)
target_compile_features(nsc_item371_native_thread_pool_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item371_native_thread_pool_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item371_native_thread_pool_tests)
add_test(NAME nsc.item371.native-thread-pool CONFIGURATIONS Parity COMMAND nsc_item371_native_thread_pool_tests)

add_executable(nsc_item372_typed_jobs_tests EXCLUDE_FROM_ALL tests/unit/Item372TypedJobsTests.cpp)
target_link_libraries(nsc_item372_typed_jobs_tests PRIVATE nsc_driver)
target_compile_features(nsc_item372_typed_jobs_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item372_typed_jobs_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item372_typed_jobs_tests)
add_test(NAME nsc.item372.typed-jobs CONFIGURATIONS Parity COMMAND nsc_item372_typed_jobs_tests)

add_executable(nsc_item373_job_dependencies_cancellation_tests EXCLUDE_FROM_ALL
    tests/unit/Item373JobDependenciesCancellationTests.cpp)
target_link_libraries(nsc_item373_job_dependencies_cancellation_tests PRIVATE nsc_driver)
target_compile_features(nsc_item373_job_dependencies_cancellation_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item373_job_dependencies_cancellation_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item373_job_dependencies_cancellation_tests)
add_test(NAME nsc.item373.job-dependencies-cancellation CONFIGURATIONS Parity
    COMMAND nsc_item373_job_dependencies_cancellation_tests)

add_executable(nsc_item374_per_worker_queues_tests EXCLUDE_FROM_ALL
    tests/unit/Item374PerWorkerQueuesTests.cpp)
target_link_libraries(nsc_item374_per_worker_queues_tests PRIVATE nsc_driver)
target_compile_features(nsc_item374_per_worker_queues_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item374_per_worker_queues_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item374_per_worker_queues_tests)
add_test(NAME nsc.item374.per-worker-queues CONFIGURATIONS Parity COMMAND nsc_item374_per_worker_queues_tests)

add_executable(nsc_item375_work_stealing_tests EXCLUDE_FROM_ALL tests/unit/Item375WorkStealingTests.cpp)
target_link_libraries(nsc_item375_work_stealing_tests PRIVATE nsc_driver)
target_compile_features(nsc_item375_work_stealing_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item375_work_stealing_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item375_work_stealing_tests)
add_test(NAME nsc.item375.work-stealing CONFIGURATIONS Parity COMMAND nsc_item375_work_stealing_tests)

add_executable(nsc_item376_worker_fp_initialization_tests EXCLUDE_FROM_ALL
    tests/unit/Item376WorkerFloatingPointInitializationTests.cpp)
target_link_libraries(nsc_item376_worker_fp_initialization_tests PRIVATE nsc_driver)
target_compile_features(nsc_item376_worker_fp_initialization_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item376_worker_fp_initialization_tests)
add_test(NAME nsc.item376.worker-fp-initialization CONFIGURATIONS Parity
    COMMAND nsc_item376_worker_fp_initialization_tests)

add_executable(nsc_comptime_function_calls_tests EXCLUDE_FROM_ALL tests/unit/ComptimeFunctionCallsTests.cpp)
target_link_libraries(nsc_comptime_function_calls_tests PRIVATE nsc_frontend)
target_compile_features(nsc_comptime_function_calls_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_comptime_function_calls_tests)
add_test(NAME nsc.comptime-function-calls CONFIGURATIONS Parity COMMAND nsc_comptime_function_calls_tests)

add_executable(nsc_comptime_function_contract_verification_tests EXCLUDE_FROM_ALL
    tests/unit/ComptimeFunctionContractVerificationTests.cpp)
target_link_libraries(nsc_comptime_function_contract_verification_tests PRIVATE nsc_frontend)
target_compile_features(nsc_comptime_function_contract_verification_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_comptime_function_contract_verification_tests)
add_test(NAME nsc.comptime-function-contract-verification CONFIGURATIONS Parity
    COMMAND nsc_comptime_function_contract_verification_tests)

add_executable(nsc_item385_comptime_core_tests EXCLUDE_FROM_ALL tests/unit/Item385ComptimeCoreTests.cpp)
target_link_libraries(nsc_item385_comptime_core_tests PRIVATE nsc_frontend)
target_compile_features(nsc_item385_comptime_core_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item385_comptime_core_tests)
add_test(NAME nsc.item385.comptime-core CONFIGURATIONS Parity COMMAND nsc_item385_comptime_core_tests)

add_executable(nsc_item386_comptime_sandbox_tests EXCLUDE_FROM_ALL tests/unit/Item386ComptimeSandboxTests.cpp)
target_link_libraries(nsc_item386_comptime_sandbox_tests PRIVATE nsc_frontend)
target_compile_features(nsc_item386_comptime_sandbox_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item386_comptime_sandbox_tests)
add_test(NAME nsc.item386.comptime-sandbox CONFIGURATIONS Parity COMMAND nsc_item386_comptime_sandbox_tests)

add_executable(nsc_item387_comptime_cache_tests EXCLUDE_FROM_ALL tests/unit/Item387ComptimeCacheTests.cpp)
target_link_libraries(nsc_item387_comptime_cache_tests PRIVATE nsc_frontend)
target_compile_features(nsc_item387_comptime_cache_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item387_comptime_cache_tests)
add_test(NAME nsc.item387.comptime-cache CONFIGURATIONS Parity COMMAND nsc_item387_comptime_cache_tests)

add_executable(nsc_item388_comptime_reproducibility_tests EXCLUDE_FROM_ALL
    tests/unit/Item388ComptimeReproducibilityTests.cpp)
target_link_libraries(nsc_item388_comptime_reproducibility_tests PRIVATE nsc_frontend)
target_compile_features(nsc_item388_comptime_reproducibility_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item388_comptime_reproducibility_tests)
add_test(NAME nsc.item388.comptime-reproducibility CONFIGURATIONS Parity
    COMMAND nsc_item388_comptime_reproducibility_tests)

add_executable(nsc_partial_class_aggregation_tests EXCLUDE_FROM_ALL tests/unit/PartialClassAggregationTests.cpp)
target_link_libraries(nsc_partial_class_aggregation_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_partial_class_aggregation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_partial_class_aggregation_tests)
add_test(NAME nsc.partial-class-aggregation CONFIGURATIONS Parity COMMAND nsc_partial_class_aggregation_tests)

add_executable(nsc_project_member_model_tests EXCLUDE_FROM_ALL tests/unit/ProjectMemberModelTests.cpp)
target_link_libraries(nsc_project_member_model_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_member_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_member_model_tests)
add_test(NAME nsc.project-member-model CONFIGURATIONS Parity COMMAND nsc_project_member_model_tests)

add_executable(
    nsc_project_member_ownership_cache_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectMemberOwnershipCacheTests.cpp)
target_link_libraries(
    nsc_project_member_ownership_cache_tests
    PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_member_ownership_cache_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_member_ownership_cache_tests)
add_test(
    NAME nsc.project-member-ownership-cache CONFIGURATIONS Parity
    COMMAND nsc_project_member_ownership_cache_tests)

add_executable(
    nsc_project_member_type_worklist_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectMemberTypeWorklistTests.cpp)
target_link_libraries(
    nsc_project_member_type_worklist_tests
    PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_member_type_worklist_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_member_type_worklist_tests)
add_test(
    NAME nsc.project-member-type-worklists CONFIGURATIONS Parity
    COMMAND nsc_project_member_type_worklist_tests)

nsc_add_unit_test(
    nsc_project_type_conversion_tests
    tests/unit/ProjectTypeConversionTests.cpp
    nsc.project-type-conversion)

add_executable(nsc_project_method_body_model_tests EXCLUDE_FROM_ALL tests/unit/ProjectMethodBodyModelTests.cpp)
target_link_libraries(nsc_project_method_body_model_tests PRIVATE nsc_frontend nsc_precompiled nsc_compilation)
target_compile_features(nsc_project_method_body_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_method_body_model_tests)
add_test(NAME nsc.project-method-body-model CONFIGURATIONS Parity COMMAND nsc_project_method_body_model_tests)

add_executable(
    nsc_project_callable_analysis_result_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableAnalysisResultTests.cpp)
target_link_libraries(nsc_project_callable_analysis_result_tests PRIVATE
    nsc_frontend nsc_compilation)
target_compile_features(nsc_project_callable_analysis_result_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_analysis_result_tests)
add_test(
    NAME nsc.project-callable-analysis-result CONFIGURATIONS Parity
    COMMAND nsc_project_callable_analysis_result_tests)

add_executable(
    nsc_project_callable_wave_reducer_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableWaveReducerTests.cpp)
target_link_libraries(nsc_project_callable_wave_reducer_tests PRIVATE
    nsc_frontend nsc_compilation)
target_compile_features(nsc_project_callable_wave_reducer_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_wave_reducer_tests)
add_test(
    NAME nsc.project-callable-wave-reducer CONFIGURATIONS Parity
    COMMAND nsc_project_callable_wave_reducer_tests)

add_executable(
    nsc_project_callable_result_merger_ordinal_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableResultMergerOrdinalTests.cpp)
target_link_libraries(nsc_project_callable_result_merger_ordinal_tests PRIVATE
    nsc_frontend nsc_compilation)
target_compile_features(nsc_project_callable_result_merger_ordinal_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_result_merger_ordinal_tests)
add_test(
    NAME nsc.project-callable-result-merger-ordinals CONFIGURATIONS Parity
    COMMAND nsc_project_callable_result_merger_ordinal_tests)

add_executable(
    nsc_project_callable_wave_scheduler_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableWaveSchedulerTests.cpp)
target_link_libraries(nsc_project_callable_wave_scheduler_tests PRIVATE
    nsc_frontend nsc_compilation)
target_compile_features(nsc_project_callable_wave_scheduler_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_wave_scheduler_tests)
add_test(
    NAME nsc.project-callable-wave-scheduler CONFIGURATIONS Parity
    COMMAND nsc_project_callable_wave_scheduler_tests)

add_executable(
    nsc_project_callable_binding_index_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableBindingIndexTests.cpp)
target_link_libraries(nsc_project_callable_binding_index_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_callable_binding_index_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_binding_index_tests)
add_test(
    NAME nsc.project-callable-binding-index CONFIGURATIONS Parity
    COMMAND nsc_project_callable_binding_index_tests)

add_executable(nsc_project_construction_model_tests EXCLUDE_FROM_ALL tests/unit/ProjectConstructionModelTests.cpp)
target_link_libraries(nsc_project_construction_model_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_construction_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_construction_model_tests)
add_test(NAME nsc.project-construction-model CONFIGURATIONS Parity COMMAND nsc_project_construction_model_tests)

add_executable(nsc_project_object_layout_model_tests EXCLUDE_FROM_ALL tests/unit/ProjectObjectLayoutModelTests.cpp)
target_link_libraries(nsc_project_object_layout_model_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_project_object_layout_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_object_layout_model_tests)
add_test(NAME nsc.project-object-layout-model CONFIGURATIONS Parity COMMAND nsc_project_object_layout_model_tests)












add_test(NAME nsc.driver-address-sanitizer CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/address_sanitizer_driver.py" "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.driver-address-sanitizer PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.driver-address-sanitizer-heap-example CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/address_sanitizer_heap.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_heap_out_of_bounds")
set_tests_properties(nsc.driver-address-sanitizer-heap-example PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.driver-address-sanitizer-incompatible-heap CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_incompatible_heap.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.driver-address-sanitizer-incompatible-heap PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.driver-address-sanitizer-throwing-array-release CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_throwing_array_release.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.driver-address-sanitizer-throwing-array-release PROPERTIES SKIP_RETURN_CODE 77)


add_test(NAME nsc.driver-address-sanitizer-readline-growth CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asan_readline_growth_observe.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.driver-address-sanitizer-readline-growth PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(nsc_macro_a_oop_tests EXCLUDE_FROM_ALL tests/unit/MacroAOopTests.cpp)
target_link_libraries(nsc_macro_a_oop_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_macro_a_oop_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_macro_a_oop_tests)
add_test(NAME nsc.macro-a-oop CONFIGURATIONS Parity COMMAND nsc_macro_a_oop_tests)

add_executable(nsc_stage37_static_initialization_tests EXCLUDE_FROM_ALL tests/unit/Stage37StaticInitializationTests.cpp)
target_link_libraries(nsc_stage37_static_initialization_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage37_static_initialization_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage37_static_initialization_tests)
add_test(NAME nsc.stage37.static-initialization CONFIGURATIONS Parity COMMAND nsc_stage37_static_initialization_tests)

add_executable(nsc_static_assert_tests EXCLUDE_FROM_ALL tests/unit/StaticAssertTests.cpp)
target_link_libraries(nsc_static_assert_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_static_assert_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_static_assert_tests)
add_test(NAME nsc.language.static-assert CONFIGURATIONS Parity COMMAND nsc_static_assert_tests)

add_executable(nsc_offsetof_tests EXCLUDE_FROM_ALL tests/unit/OffsetofTests.cpp)
target_link_libraries(nsc_offsetof_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_offsetof_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_offsetof_tests)
add_test(NAME nsc.language.offsetof CONFIGURATIONS Parity COMMAND nsc_offsetof_tests)

add_executable(nsc_fixed_multidimensional_array_tests EXCLUDE_FROM_ALL tests/unit/FixedMultidimensionalArrayTests.cpp)
target_link_libraries(nsc_fixed_multidimensional_array_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
target_compile_features(nsc_fixed_multidimensional_array_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_fixed_multidimensional_array_tests)
add_test(NAME nsc.language.fixed-multidimensional-arrays CONFIGURATIONS Parity COMMAND nsc_fixed_multidimensional_array_tests)

add_executable(nsc_multidimensional_index_tests EXCLUDE_FROM_ALL tests/unit/MultidimensionalIndexTests.cpp)
target_link_libraries(nsc_multidimensional_index_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_multidimensional_index_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_multidimensional_index_tests)
add_test(NAME nsc.language.multidimensional-indexing CONFIGURATIONS Parity COMMAND nsc_multidimensional_index_tests)

add_executable(nsc_variable_length_array_tests EXCLUDE_FROM_ALL tests/unit/VariableLengthArrayTests.cpp)
target_link_libraries(nsc_variable_length_array_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_variable_length_array_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_variable_length_array_tests)
add_test(NAME nsc.language.variable-length-arrays CONFIGURATIONS Parity COMMAND nsc_variable_length_array_tests)

add_executable(nsc_explicit_field_alignment_tests EXCLUDE_FROM_ALL tests/unit/ExplicitFieldAlignmentTests.cpp)
target_link_libraries(nsc_explicit_field_alignment_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_explicit_field_alignment_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_explicit_field_alignment_tests)
add_test(NAME nsc.language.explicit-field-alignment CONFIGURATIONS Parity COMMAND nsc_explicit_field_alignment_tests)

add_executable(nsc_flexible_array_tests EXCLUDE_FROM_ALL tests/unit/FlexibleArrayTests.cpp)
target_link_libraries(nsc_flexible_array_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_flexible_array_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_flexible_array_tests)
add_test(NAME nsc.language.flexible-arrays CONFIGURATIONS Parity COMMAND nsc_flexible_array_tests)

add_executable(nsc_readonly_struct_tests EXCLUDE_FROM_ALL tests/unit/ReadonlyStructTests.cpp)
target_link_libraries(nsc_readonly_struct_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_readonly_struct_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_readonly_struct_tests)
add_test(NAME nsc.language.readonly-structs CONFIGURATIONS Parity COMMAND nsc_readonly_struct_tests)

add_executable(nsc_readonly_receiver_tests EXCLUDE_FROM_ALL tests/unit/ReadonlyReceiverTests.cpp)
target_link_libraries(nsc_readonly_receiver_tests PRIVATE nsc_frontend nsc_compilation)
target_compile_features(nsc_readonly_receiver_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_readonly_receiver_tests)
add_test(NAME nsc.language.readonly-receivers CONFIGURATIONS Parity COMMAND nsc_readonly_receiver_tests)

add_executable(nsc_generic_alias_tests EXCLUDE_FROM_ALL tests/unit/GenericAliasTests.cpp)
target_link_libraries(nsc_generic_alias_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
target_compile_features(nsc_generic_alias_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_generic_alias_tests)
add_test(NAME nsc.language.generic-aliases CONFIGURATIONS Parity COMMAND nsc_generic_alias_tests)

add_executable(nsc_generic_inference_tests EXCLUDE_FROM_ALL tests/unit/GenericInferenceTests.cpp)
target_link_libraries(nsc_generic_inference_tests PRIVATE nsc_frontend nsc_compilation nsc_precompiled)
target_compile_features(nsc_generic_inference_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_generic_inference_tests)
add_test(NAME nsc.language.generic-inference CONFIGURATIONS Parity COMMAND nsc_generic_inference_tests)

add_executable(nsc_inlining_policy_tests EXCLUDE_FROM_ALL tests/unit/InliningPolicyTests.cpp)
target_link_libraries(nsc_inlining_policy_tests PRIVATE nsc_frontend)
target_compile_features(nsc_inlining_policy_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_inlining_policy_tests)
add_test(NAME nsc.language.inlining-policy CONFIGURATIONS Parity COMMAND nsc_inlining_policy_tests)

add_executable(nsc_inlining_modifier_tests EXCLUDE_FROM_ALL tests/unit/InliningModifierTests.cpp)
target_link_libraries(nsc_inlining_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_inlining_modifier_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_inlining_modifier_tests)
add_test(NAME nsc.language.inline-modifier CONFIGURATIONS Parity COMMAND nsc_inlining_modifier_tests)

add_executable(nsc_forceinline_modifier_tests EXCLUDE_FROM_ALL tests/unit/ForceInlineModifierTests.cpp)
target_link_libraries(nsc_forceinline_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_forceinline_modifier_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_forceinline_modifier_tests)
add_test(NAME nsc.language.forceinline-modifier CONFIGURATIONS Parity COMMAND nsc_forceinline_modifier_tests)

add_executable(nsc_noinline_modifier_tests EXCLUDE_FROM_ALL tests/unit/NoInlineModifierTests.cpp)
target_link_libraries(nsc_noinline_modifier_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_noinline_modifier_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_noinline_modifier_tests)
add_test(NAME nsc.language.noinline-modifier CONFIGURATIONS Parity COMMAND nsc_noinline_modifier_tests)

add_executable(nsc_generic_inlining_tests EXCLUDE_FROM_ALL tests/unit/GenericInliningTests.cpp)
target_link_libraries(nsc_generic_inlining_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_precompiled)
target_compile_features(nsc_generic_inlining_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_generic_inlining_tests)
add_test(NAME nsc.language.generic-inlining CONFIGURATIONS Parity COMMAND nsc_generic_inlining_tests)

add_executable(nsc_struct_interface_inlining_tests EXCLUDE_FROM_ALL tests/unit/StructInterfaceInliningTests.cpp)
target_link_libraries(nsc_struct_interface_inlining_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_struct_interface_inlining_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_struct_interface_inlining_tests)
add_test(NAME nsc.language.struct-interface-inlining CONFIGURATIONS Parity COMMAND nsc_struct_interface_inlining_tests)

add_executable(nsc_cross_library_inlining_tests EXCLUDE_FROM_ALL tests/unit/CrossLibraryInliningTests.cpp)
target_link_libraries(nsc_cross_library_inlining_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_cross_library_inlining_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_cross_library_inlining_tests)
add_test(NAME nsc.language.cross-library-inlining CONFIGURATIONS Parity COMMAND nsc_cross_library_inlining_tests)

add_executable(nsc_stage35_recovery_tests EXCLUDE_FROM_ALL tests/unit/Stage35RecoveryTests.cpp)
target_link_libraries(nsc_stage35_recovery_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage35_recovery_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage35_recovery_tests)
add_test(NAME nsc.stage35.recovery CONFIGURATIONS Parity COMMAND nsc_stage35_recovery_tests)

add_executable(nsc_stage36_recovery_tests EXCLUDE_FROM_ALL tests/unit/Stage36RecoveryTests.cpp)
target_link_libraries(nsc_stage36_recovery_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage36_recovery_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage36_recovery_tests)
add_test(NAME nsc.stage36.recovery CONFIGURATIONS Parity COMMAND nsc_stage36_recovery_tests)

add_executable(nsc_stage38_properties_indexers_operators_tests EXCLUDE_FROM_ALL
    tests/unit/Stage38PropertiesIndexersOperatorsTests.cpp)
target_link_libraries(nsc_stage38_properties_indexers_operators_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage38_properties_indexers_operators_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage38_properties_indexers_operators_tests)
add_test(NAME nsc.stage38.properties-indexers-operators CONFIGURATIONS Parity
    COMMAND nsc_stage38_properties_indexers_operators_tests)

add_executable(nsc_stage39_rtti_casts_tests EXCLUDE_FROM_ALL tests/unit/Stage39RttiCastsTests.cpp)
target_link_libraries(nsc_stage39_rtti_casts_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage39_rtti_casts_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage39_rtti_casts_tests)
add_test(NAME nsc.stage39.rtti-casts CONFIGURATIONS Parity COMMAND nsc_stage39_rtti_casts_tests)

add_executable(nsc_stage40_struct_value_abi_tests EXCLUDE_FROM_ALL tests/unit/Stage40StructValueAbiTests.cpp)
target_link_libraries(nsc_stage40_struct_value_abi_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage40_struct_value_abi_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage40_struct_value_abi_tests)
add_test(NAME nsc.stage40.struct-value-abi CONFIGURATIONS Parity COMMAND nsc_stage40_struct_value_abi_tests)







add_executable(nsc_stage42_delegates_events_tests EXCLUDE_FROM_ALL tests/unit/Stage42DelegatesEventsTests.cpp)
target_link_libraries(nsc_stage42_delegates_events_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
target_compile_features(nsc_stage42_delegates_events_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage42_delegates_events_tests)
add_test(NAME nsc.stage42.delegates-events CONFIGURATIONS Parity COMMAND nsc_stage42_delegates_events_tests)

add_executable(nsc_stage43_lambdas_closures_tests EXCLUDE_FROM_ALL tests/unit/Stage43LambdasClosuresTests.cpp)
target_link_libraries(nsc_stage43_lambdas_closures_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
target_compile_features(nsc_stage43_lambdas_closures_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage43_lambdas_closures_tests)
add_test(NAME nsc.stage43.lambdas-closures CONFIGURATIONS Parity COMMAND nsc_stage43_lambdas_closures_tests)

add_executable(nsc_stage67_e11_lambda_execution_tests EXCLUDE_FROM_ALL tests/unit/Stage67E11LambdaExecutionTests.cpp)
target_link_libraries(nsc_stage67_e11_lambda_execution_tests PRIVATE
    nsc_driver nsc_linker nsc_llvm nsc_frontend nsc_target nsc_runtime)
target_compile_features(nsc_stage67_e11_lambda_execution_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage67_e11_lambda_execution_tests)
add_test(NAME nsc.stage67.e11-lambda-execution CONFIGURATIONS Parity COMMAND nsc_stage67_e11_lambda_execution_tests)

add_executable(nsc_stage44_generics_monomorphization_tests EXCLUDE_FROM_ALL tests/unit/Stage44GenericsMonomorphizationTests.cpp)
target_link_libraries(nsc_stage44_generics_monomorphization_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
target_compile_features(nsc_stage44_generics_monomorphization_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage44_generics_monomorphization_tests)
add_test(NAME nsc.stage44.generics-monomorphization CONFIGURATIONS Parity COMMAND nsc_stage44_generics_monomorphization_tests)

add_executable(nsc_stage45_exceptions_syntax_tests EXCLUDE_FROM_ALL tests/unit/Stage45ExceptionsSyntaxTests.cpp)
target_link_libraries(nsc_stage45_exceptions_syntax_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_exceptions_syntax_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_exceptions_syntax_tests)
add_test(NAME nsc.stage45.exceptions-syntax CONFIGURATIONS Parity COMMAND nsc_stage45_exceptions_syntax_tests)

add_executable(nsc_stage45_exception_sema_tests EXCLUDE_FROM_ALL tests/unit/Stage45ExceptionSemaTests.cpp)
target_link_libraries(nsc_stage45_exception_sema_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_exception_sema_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_exception_sema_tests)
add_test(NAME nsc.stage45.exception-sema CONFIGURATIONS Parity COMMAND nsc_stage45_exception_sema_tests)

add_executable(nsc_stage45_cleanup_scope_tests EXCLUDE_FROM_ALL tests/unit/Stage45CleanupScopeTests.cpp)
target_link_libraries(nsc_stage45_cleanup_scope_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_cleanup_scope_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_cleanup_scope_tests)
add_test(NAME nsc.stage45.cleanup-scopes CONFIGURATIONS Parity COMMAND nsc_stage45_cleanup_scope_tests)

add_executable(nsc_stage45_finally_flow_tests EXCLUDE_FROM_ALL tests/unit/Stage45FinallyFlowTests.cpp)
target_link_libraries(nsc_stage45_finally_flow_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_finally_flow_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_finally_flow_tests)
add_test(NAME nsc.stage45.finally-flow CONFIGURATIONS Parity COMMAND nsc_stage45_finally_flow_tests)

add_executable(nsc_stage45_using_disposable_tests EXCLUDE_FROM_ALL tests/unit/Stage45UsingDisposableTests.cpp)
target_link_libraries(nsc_stage45_using_disposable_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_using_disposable_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_using_disposable_tests)
add_test(NAME nsc.stage45.using-disposable CONFIGURATIONS Parity COMMAND nsc_stage45_using_disposable_tests)

add_executable(nsc_stage45_hir_exceptional_cfg_tests EXCLUDE_FROM_ALL tests/unit/Stage45HirExceptionalCfgTests.cpp)
target_link_libraries(nsc_stage45_hir_exceptional_cfg_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage45_hir_exceptional_cfg_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_hir_exceptional_cfg_tests)
add_test(NAME nsc.stage45.hir-exceptional-cfg CONFIGURATIONS Parity COMMAND nsc_stage45_hir_exceptional_cfg_tests)

add_executable(nsc_stage45_mir_exceptional_cfg_tests EXCLUDE_FROM_ALL tests/unit/Stage45MirExceptionalCfgTests.cpp)
target_link_libraries(nsc_stage45_mir_exceptional_cfg_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime)
target_compile_features(nsc_stage45_mir_exceptional_cfg_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_mir_exceptional_cfg_tests)
add_test(NAME nsc.stage45.mir-exceptional-cfg CONFIGURATIONS Parity COMMAND nsc_stage45_mir_exceptional_cfg_tests)







add_executable(nsc_stage45_llvm_win64_eh_basic_tests EXCLUDE_FROM_ALL tests/unit/Stage45LlvmWin64EhBasicTests.cpp)
target_link_libraries(nsc_stage45_llvm_win64_eh_basic_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_llvm_win64_eh_basic_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_llvm_win64_eh_basic_tests)
add_test(NAME nsc.stage45.llvm-win64-eh-basic CONFIGURATIONS Parity COMMAND nsc_stage45_llvm_win64_eh_basic_tests)

add_executable(nsc_stage45_llvm_cleanup_funclet_tests EXCLUDE_FROM_ALL tests/unit/Stage45LlvmCleanupFuncletTests.cpp)
target_link_libraries(nsc_stage45_llvm_cleanup_funclet_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_llvm_cleanup_funclet_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_llvm_cleanup_funclet_tests)
add_test(NAME nsc.stage45.llvm-cleanup-funclets CONFIGURATIONS Parity COMMAND nsc_stage45_llvm_cleanup_funclet_tests)

add_executable(nsc_stage45_typed_catch_rtti_tests EXCLUDE_FROM_ALL tests/unit/Stage45TypedCatchRttiTests.cpp)
target_link_libraries(nsc_stage45_typed_catch_rtti_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_typed_catch_rtti_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_typed_catch_rtti_tests)
add_test(NAME nsc.stage45.typed-catch-rtti CONFIGURATIONS Parity COMMAND nsc_stage45_typed_catch_rtti_tests)













# Bug B-001 fix regression suite (EH+RAII reuse-after-catch SIGSEGV/access-violation) --
# see Stage45_10EhRaiiReuseAfterCatchTests.cpp's own header comment for the full root cause.
add_executable(nsc_stage45_10_eh_raii_reuse_after_catch_tests EXCLUDE_FROM_ALL tests/unit/Stage45_10EhRaiiReuseAfterCatchTests.cpp)
target_link_libraries(nsc_stage45_10_eh_raii_reuse_after_catch_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_10_eh_raii_reuse_after_catch_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_10_eh_raii_reuse_after_catch_tests)
add_test(NAME nsc.stage45-10.eh-raii-reuse-after-catch CONFIGURATIONS Parity COMMAND nsc_stage45_10_eh_raii_reuse_after_catch_tests)

# Cleanup EXECUTION suite -- every scope-exit obligation on an exceptional path (`finally`,
# `using`/Dispose, `owned` parameter, `raii`, rethrow) verified by RUNNING a real PE and
# COUNTING how many times each cleanup body actually ran, at -O0 and -O2. Exists because an
# audit found only 27 of 112 unit-test files execute anything; see this file's own header for
# which shape-only assertions elsewhere it supplies the missing half of.
add_executable(nsc_stage45_11_eh_cleanup_execution_tests EXCLUDE_FROM_ALL tests/unit/Stage45_11EhCleanupExecutionTests.cpp)
target_link_libraries(nsc_stage45_11_eh_cleanup_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_11_eh_cleanup_execution_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_11_eh_cleanup_execution_tests)
add_test(NAME nsc.stage45-11.eh-cleanup-execution CONFIGURATIONS Parity COMMAND nsc_stage45_11_eh_cleanup_execution_tests)

# Main-fixes item 1 (doc 19): a catch body that leaves by an exception (rethrow, new throw, throwing
# call) destroys the enclosing locals once and in order, frame and heap, at -O0 and -O2. Runs the
# executables natively on Windows. Guards the WinEHPrepare workaround in
# src/LLVM/Internal/WinEhCatchSwitchPhiLegalization.cpp.
add_executable(nsc_wineh_catch_exit_cleanup_tests EXCLUDE_FROM_ALL tests/unit/WinEhCatchExitCleanupTests.cpp)
target_link_libraries(nsc_wineh_catch_exit_cleanup_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_wineh_catch_exit_cleanup_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_wineh_catch_exit_cleanup_tests)
add_test(NAME nsc.main-fixes.wineh-catch-exit-cleanup CONFIGURATIONS Parity COMMAND nsc_wineh_catch_exit_cleanup_tests)

# Bloque 1 (Ownership soundness) -- ownership EXECUTION suite. Verifies every ownership
# obligation by RUNNING a real PE and COUNTING destructions at -O0 and -O2, plus the negative
# half (programs that must be rejected). Exists because Stage 50's ownership work was covered
# exclusively by IR-shape assertions, which cannot tell whether an owner is ever destroyed;
# probing by execution found four shipping defects. See the file's own header.
add_executable(nsc_stage50_11_ownership_execution_tests EXCLUDE_FROM_ALL tests/unit/Stage50_11OwnershipExecutionTests.cpp)
target_link_libraries(nsc_stage50_11_ownership_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage50_11_ownership_execution_tests PRIVATE cxx_std_20)
# Bloque 1 owning-slot closure: the owned-string overwrite scenario references the real
# NativeSharp.Core project (String.Copy is the owned-returning allocation a string slot needs
# once literals -- constant globals -- are rejected as owning-store RHS).
target_compile_definitions(nsc_stage50_11_ownership_execution_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage50_11_ownership_execution_tests)
add_test(NAME nsc.stage50-11.ownership-execution CONFIGURATIONS Parity COMMAND nsc_stage50_11_ownership_execution_tests)

# Stage 40.2 -- Win64 aggregate ABI (indirect struct passing/sret), verified by real
# execution under Wine at -O0 and -O2. Ground truth: clang for x86_64-pc-windows-msvc.
add_executable(nsc_stage40_2_aggregate_abi_execution_tests EXCLUDE_FROM_ALL tests/unit/Stage40_2AggregateAbiExecutionTests.cpp)
target_link_libraries(nsc_stage40_2_aggregate_abi_execution_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage40_2_aggregate_abi_execution_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage40_2_aggregate_abi_execution_tests)
add_test(NAME nsc.stage40-2.aggregate-abi-execution CONFIGURATIONS Parity COMMAND nsc_stage40_2_aggregate_abi_execution_tests)

# Entrega 228 -- primera familia SIMD publica, inspeccionada en LLVM a O0.
add_executable(nsc_stage68_simd_tests EXCLUDE_FROM_ALL tests/unit/Stage68SimdTests.cpp)
target_link_libraries(nsc_stage68_simd_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage68_simd_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage68_simd_tests)
add_test(NAME nsc.stage68.simd CONFIGURATIONS Parity COMMAND nsc_stage68_simd_tests)

# Stage 55.x -- Interop Foundation: generic FFI imports (dynamic + static-resolved),
# --link-lib, OOP-pipeline pointers, extern C delegate creation, and the cross-host
# certification (clang MSVC-ABI host exchanging structs with and calling back into a
# NativeSharp static library, executing under Wine).






# Stage 56 / C1 "Interop completion" -- the three gaps Stage 55.x left named in the compiler
# roadmap: the function-pointer round trip (nint/void* <-> extern C function pointer, function
# pointer returns, explicit reinterpretation between foreign signatures), import identity as
# the triple (library, symbol, signature), and the callback exception boundary. Needs
# NSC_SOURCE_DIR because it also compiles the tests/interop_contract/ fixtures from the source
# tree, not only its own inline sources.
add_executable(nsc_stage56_c1_interop_completion_tests EXCLUDE_FROM_ALL tests/unit/Stage56C1InteropCompletionTests.cpp)
target_link_libraries(nsc_stage56_c1_interop_completion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_c1_interop_completion_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_c1_interop_completion_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_c1_interop_completion_tests)
add_test(NAME nsc.stage56.c1-interop-completion CONFIGURATIONS Parity COMMAND nsc_stage56_c1_interop_completion_tests)

# Stage 56 / C2-C3-C4 "Language completion" -- C aggregate completeness (fixed arrays, union,
# pack/align/explicit offsets), FFI aliases, and ref/out/in. Needs NSC_SOURCE_DIR: besides its
# own inline sources it compiles the tests/interop_contract/ fixtures and the packaged example
# straight out of the source tree, and it drives clang over the generated host header so an
# independent toolchain certifies every layout number.
add_executable(nsc_stage56_c2c4_language_completion_tests EXCLUDE_FROM_ALL tests/unit/Stage56C2C4LanguageCompletionTests.cpp)
target_link_libraries(nsc_stage56_c2c4_language_completion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_c2c4_language_completion_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_c2c4_language_completion_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_c2c4_language_completion_tests)
add_test(NAME nsc.stage56.c2c4-language-completion CONFIGURATIONS Parity COMMAND nsc_stage56_c2c4_language_completion_tests)

# Stage 56 / C6 "Struct members" -- constructors, properties, indexers and operators on
# structs, plus the two members that stay refused (destructors and virtual) with diagnostics
# that say why. Needs NSC_SOURCE_DIR: it compiles the tests/interop_contract/ math fixture and
# the packaged example from the source tree, and drives clang over the generated host header
# to certify that none of these members changed the struct's layout or ABI.
add_executable(nsc_stage56_c6_struct_members_tests EXCLUDE_FROM_ALL tests/unit/Stage56C6StructMembersTests.cpp)
target_link_libraries(nsc_stage56_c6_struct_members_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_c6_struct_members_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_c6_struct_members_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_c6_struct_members_tests)
add_test(NAME nsc.stage56.c6-struct-members CONFIGURATIONS Parity COMMAND nsc_stage56_c6_struct_members_tests)

# Stage 56 / C7 -- definite assignment and the aggregate initializer. Closes the largest
# silent-wrong-answer hole the language had (a local declared without an initializer used to
# be an alloca and nothing else) with two halves: defined zero storage in the backend, and a
# path-sensitive MUST-analysis in the front end. Checks IR shape, real executables at -O0 and
# -O2, the exact set of programs the analysis rejects, and -- twice -- that -O2 folds the whole
# body to a constant return, which is what proves the defaulting stores cost nothing.
add_executable(nsc_stage56_c7_definite_assignment_tests EXCLUDE_FROM_ALL tests/unit/Stage56C7DefiniteAssignmentTests.cpp)
target_link_libraries(nsc_stage56_c7_definite_assignment_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_c7_definite_assignment_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_c7_definite_assignment_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_c7_definite_assignment_tests)
add_test(NAME nsc.stage56.c7-definite-assignment CONFIGURATIONS Parity COMMAND nsc_stage56_c7_definite_assignment_tests)

# Stage 56 / C8 -- the type root. NativeSharp.Core.Object as the real base of every class
# (ToString/Equals/GetHashCode, virtual, with the runtime type name carried in the class
# descriptor), the same three synthesized for structs and resolved statically, and NO boxing
# anywhere. Checks IR shape, real executables, the -O2 fold of the struct half, the exact set
# of programs the design refuses, and that a project without the root in view is untouched.
add_executable(nsc_stage56_c8_type_root_tests EXCLUDE_FROM_ALL tests/unit/Stage56C8TypeRootTests.cpp)
target_link_libraries(nsc_stage56_c8_type_root_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_c8_type_root_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_c8_type_root_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_c8_type_root_tests)
add_test(NAME nsc.stage56.c8-type-root CONFIGURATIONS Parity COMMAND nsc_stage56_c8_type_root_tests)

add_executable(nsc_stage56_bugfix_tests EXCLUDE_FROM_ALL tests/unit/Stage56BugFixTests.cpp)
target_link_libraries(nsc_stage56_bugfix_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage56_bugfix_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage56_bugfix_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage56_bugfix_tests)
add_test(NAME nsc.stage56.bugfix CONFIGURATIONS Parity COMMAND nsc_stage56_bugfix_tests)

add_executable(nsc_stage57_language_tests EXCLUDE_FROM_ALL tests/unit/Stage57LanguageTests.cpp)
target_link_libraries(nsc_stage57_language_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage57_language_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage57_language_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage57_language_tests)
add_test(NAME nsc.stage57.language CONFIGURATIONS Parity COMMAND nsc_stage57_language_tests)

# Stage 60 / 1.0-E7 -- normative language contract. This does not pretend that prose proves
# semantics. It verifies the traceability property E7 adds: every normative clause has one
# implementation location and one executable evidence location, every referenced file exists,
# the identifiers are unique in both directions, and the installed specification is wired into
# the package. The existing focused suites remain the semantic evidence named by the map.
add_executable(nsc_stage60_language_contract_tests EXCLUDE_FROM_ALL tests/unit/Stage60LanguageContractTests.cpp)
target_compile_features(nsc_stage60_language_contract_tests PRIVATE cxx_std_20)
target_include_directories(nsc_stage60_language_contract_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(nsc_stage60_language_contract_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage60_language_contract_tests)
add_test(NAME nsc.stage60.language-contract CONFIGURATIONS Parity COMMAND nsc_stage60_language_contract_tests)

# Stage 61 / 1.0-E8 -- compiler hardening. Exercises the diagnostic budget, executable crash
# boundary, the loaded LLVM 23.x gate, its public inspection command, and the traceability of
# the compiler contract. This suite links the real driver and LLVM runtime on purpose.
add_executable(nsc_stage61_compiler_hardening_tests EXCLUDE_FROM_ALL tests/unit/Stage61CompilerHardeningTests.cpp)
target_link_libraries(
    nsc_stage61_compiler_hardening_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage61_compiler_hardening_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_stage61_compiler_hardening_tests
    PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage61_compiler_hardening_tests)
add_test(NAME nsc.stage61.compiler-hardening CONFIGURATIONS Parity COMMAND nsc_stage61_compiler_hardening_tests)

# Stage 62 / 1.0-E9 -- contrato reproducible del toolchain. Prueba el formato canonico, su
# escritura e instalacion, el verificador estricto y las tres superficies publicas del driver.
add_executable(nsc_stage62_toolchain_contract_tests EXCLUDE_FROM_ALL tests/unit/Stage62ToolchainContractTests.cpp)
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
add_test(NAME nsc.stage62.toolchain-contract CONFIGURATIONS Parity COMMAND nsc_stage62_toolchain_contract_tests)

# Stage 63 / 1.0-E9 -- la instalacion se valida como producto completo. Los casos negativos
# prueban cada familia del layout y el comando publico que ejecuta CMake al final del install.
add_executable(nsc_stage63_installation_verifier_tests EXCLUDE_FROM_ALL tests/unit/Stage63InstallationVerifierTests.cpp)
target_link_libraries(
    nsc_stage63_installation_verifier_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage63_installation_verifier_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_stage63_installation_verifier_tests
    PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage63_installation_verifier_tests)
add_test(NAME nsc.stage63.installation-verifier CONFIGURATIONS Parity COMMAND nsc_stage63_installation_verifier_tests)

# Stage 64 / 1.0-E9 -- inventario criptografico de la instalacion. Comparte la autoridad
# SHA-256 usada por NSMETA, prueba el formato determinista y demuestra rechazo de bytes
# alterados, archivos faltantes, residuos inesperados y entradas malformadas.
add_executable(
    nsc_stage64_installation_manifest_tests EXCLUDE_FROM_ALL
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
    NAME nsc.stage64.installation-manifest CONFIGURATIONS Parity
    COMMAND nsc_stage64_installation_manifest_tests)

# Stage 66 / megaentrega unica E9+E10. Stage 65 queda absorbido en esta fotografia final:
# compara dos instalaciones, produce planes autenticados de actualizacion/retiro y congela
# la politica de compatibilidad publica en un artefacto instalado y verificable.
add_executable(
    nsc_stage66_e9_e10_release_contract_tests EXCLUDE_FROM_ALL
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
    NAME nsc.stage66.e9-e10-release-contract CONFIGURATIONS Parity
    COMMAND nsc_stage66_e9_e10_release_contract_tests)

# Delivery 234 -- a canonical 1.x contract snapshot makes every future 2.0
# break explicit and machine-checkable before implementation or promotion.
add_executable(
    nsc_stage69_migration_baseline_tests EXCLUDE_FROM_ALL
    tests/unit/Stage69MigrationBaselineTests.cpp)
target_link_libraries(
    nsc_stage69_migration_baseline_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage69_migration_baseline_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage69_migration_baseline_tests)
add_test(
    NAME nsc.stage69.migration-baseline CONFIGURATIONS Parity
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
add_executable(nsc_cc1_correctness_tests EXCLUDE_FROM_ALL tests/unit/Cc1CorrectnessTests.cpp)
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
    add_test(NAME nsc.cc1.correctness.${_cc1_label} CONFIGURATIONS Parity
             COMMAND nsc_cc1_correctness_tests ${_cc1_label})
endforeach()
# Y las comprobaciones de IR, que no compilan fixtures del arbol.
add_test(NAME nsc.cc1.correctness CONFIGURATIONS Parity COMMAND nsc_cc1_correctness_tests --rest)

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








add_executable(nsc_stage48_2_external_template_type_qualification_tests EXCLUDE_FROM_ALL
    tests/unit/Stage48_2ExternalTemplateTypeQualificationTests.cpp)
target_link_libraries(nsc_stage48_2_external_template_type_qualification_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_2_external_template_type_qualification_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage48_2_external_template_type_qualification_tests)
add_test(
    NAME nsc.stage48-2.external-template-type-qualification CONFIGURATIONS Parity
    COMMAND nsc_stage48_2_external_template_type_qualification_tests)

add_executable(nsc_stage48_2_cross_module_callable_identity_tests EXCLUDE_FROM_ALL
    tests/unit/Stage48_2CrossModuleCallableIdentityTests.cpp)
target_link_libraries(nsc_stage48_2_cross_module_callable_identity_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_2_cross_module_callable_identity_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage48_2_cross_module_callable_identity_tests)
add_test(
    NAME nsc.stage48-2.cross-module-callable-identity CONFIGURATIONS Parity
    COMMAND nsc_stage48_2_cross_module_callable_identity_tests)







# Host-contract tests launch the GNU-style Clang drivers, not the clang-cl driver used to
# build nsc itself. Resolve them at configure time so the hermetic baseline can clear PATH
# without turning ABI tests into environment-dependent command-name lookups.
find_program(NSC_TEST_CLANG_EXECUTABLE
    NAMES clang clang.exe
    HINTS "${LLVM_TOOLS_BINARY_DIR}"
    REQUIRED)
find_program(NSC_TEST_CLANGXX_EXECUTABLE
    NAMES clang++ clang++.exe
    HINTS "${LLVM_TOOLS_BINARY_DIR}"
    REQUIRED)















add_executable(nsc_stage48_2_library_metadata_tests EXCLUDE_FROM_ALL tests/unit/Stage48_2LibraryMetadataTests.cpp)
target_link_libraries(nsc_stage48_2_library_metadata_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_2_library_metadata_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage48_2_library_metadata_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage48_2_library_metadata_tests)
add_test(NAME nsc.stage48_2.library-metadata CONFIGURATIONS Parity COMMAND nsc_stage48_2_library_metadata_tests)
set_tests_properties(nsc.stage48_2.library-metadata PROPERTIES
    ENVIRONMENT "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}")

add_executable(
    nsc_library_metadata_header_tolerance_tests EXCLUDE_FROM_ALL
    tests/unit/LibraryMetadataHeaderToleranceTests.cpp)
target_link_libraries(
    nsc_library_metadata_header_tolerance_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_library_metadata_header_tolerance_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_library_metadata_header_tolerance_tests)
add_test(
    NAME nsc.library-metadata-header-tolerance CONFIGURATIONS Parity
    COMMAND nsc_library_metadata_header_tolerance_tests)

add_executable(nsc_library_metadata_merger_tests EXCLUDE_FROM_ALL tests/unit/LibraryMetadataMergerTests.cpp)
target_link_libraries(nsc_library_metadata_merger_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_library_metadata_merger_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_library_metadata_merger_tests)
add_test(NAME nsc.library-metadata-merger CONFIGURATIONS Parity COMMAND nsc_library_metadata_merger_tests)















add_executable(nsc_stage49_raii_move_tests EXCLUDE_FROM_ALL tests/unit/Stage49RaiiMoveSemanticsTests.cpp)
target_link_libraries(nsc_stage49_raii_move_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage49_raii_move_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage49_raii_move_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage49_raii_move_tests)
add_test(NAME nsc.stage49.raii-move CONFIGURATIONS Parity COMMAND nsc_stage49_raii_move_tests)

add_executable(nsc_async_yield_ownership_binding_tests EXCLUDE_FROM_ALL tests/unit/AsyncYieldOwnershipBindingTests.cpp)
target_link_libraries(nsc_async_yield_ownership_binding_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_async_yield_ownership_binding_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_async_yield_ownership_binding_tests)
add_test(NAME nsc.compiler.async-yield-ownership-binding CONFIGURATIONS Parity COMMAND nsc_async_yield_ownership_binding_tests)
set_tests_properties(nsc.compiler.async-yield-ownership-binding PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_executable(nsc_async_yield_cross_process_cache_tests EXCLUDE_FROM_ALL tests/unit/AsyncYieldCrossProcessCacheTests.cpp)
target_link_libraries(nsc_async_yield_cross_process_cache_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_async_yield_cross_process_cache_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_async_yield_cross_process_cache_tests)

add_executable(nsc_stage50_1_ownership_syntax_tests EXCLUDE_FROM_ALL tests/unit/Stage50_1OwnershipSyntaxTests.cpp)
target_link_libraries(nsc_stage50_1_ownership_syntax_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_1_ownership_syntax_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_1_ownership_syntax_tests)
add_test(NAME nsc.stage50_1.ownership-syntax CONFIGURATIONS Parity COMMAND nsc_stage50_1_ownership_syntax_tests)

add_executable(nsc_stage50_2_ownership_type_system_tests EXCLUDE_FROM_ALL tests/unit/Stage50_2OwnershipTypeSystemTests.cpp)
target_link_libraries(nsc_stage50_2_ownership_type_system_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_2_ownership_type_system_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_2_ownership_type_system_tests)
add_test(NAME nsc.stage50_2.ownership-type-system CONFIGURATIONS Parity COMMAND nsc_stage50_2_ownership_type_system_tests)

add_executable(nsc_stage50_3_owned_parameters_returns_tests EXCLUDE_FROM_ALL tests/unit/Stage50_3OwnedParametersReturnsTests.cpp)
target_link_libraries(nsc_stage50_3_owned_parameters_returns_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_3_owned_parameters_returns_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_3_owned_parameters_returns_tests)
add_test(NAME nsc.stage50_3.owned-parameters-returns CONFIGURATIONS Parity COMMAND nsc_stage50_3_owned_parameters_returns_tests)

add_executable(nsc_stage50_4_borrowed_parameters_tests EXCLUDE_FROM_ALL tests/unit/Stage50_4BorrowedParametersTests.cpp)
target_link_libraries(nsc_stage50_4_borrowed_parameters_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_4_borrowed_parameters_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_4_borrowed_parameters_tests)
add_test(NAME nsc.stage50_4.borrowed-parameters CONFIGURATIONS Parity COMMAND nsc_stage50_4_borrowed_parameters_tests)

add_executable(nsc_stage50_5_local_borrows_lifetimes_tests EXCLUDE_FROM_ALL tests/unit/Stage50_5LocalBorrowsLifetimesTests.cpp)
target_link_libraries(nsc_stage50_5_local_borrows_lifetimes_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_5_local_borrows_lifetimes_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_5_local_borrows_lifetimes_tests)
add_test(NAME nsc.stage50_5.local-borrows-lifetimes CONFIGURATIONS Parity COMMAND nsc_stage50_5_local_borrows_lifetimes_tests)

add_executable(nsc_stage50_6_ownership_control_flow_tests EXCLUDE_FROM_ALL tests/unit/Stage50_6OwnershipControlFlowTests.cpp)
target_link_libraries(nsc_stage50_6_ownership_control_flow_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage50_6_ownership_control_flow_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_6_ownership_control_flow_tests)
add_test(NAME nsc.stage50_6.ownership-control-flow CONFIGURATIONS Parity COMMAND nsc_stage50_6_ownership_control_flow_tests)

add_executable(nsc_stage50_7_borrow_escape_analysis_tests EXCLUDE_FROM_ALL tests/unit/Stage50_7BorrowEscapeAnalysisTests.cpp)
target_link_libraries(nsc_stage50_7_borrow_escape_analysis_tests PRIVATE nsc_frontend nsc_target nsc_precompiled)
target_compile_features(nsc_stage50_7_borrow_escape_analysis_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_7_borrow_escape_analysis_tests)
add_test(NAME nsc.stage50_7.borrow-escape-analysis CONFIGURATIONS Parity COMMAND nsc_stage50_7_borrow_escape_analysis_tests)

# Bloque 3 / SHR-013 -- "vistas y tiempo de vida". Es el hermano del 50.7 de arriba y va
# pegado a el a proposito: los dos miden la MISMA propiedad --que nada prestado sobreviva a su
# origen-- por dos caminos distintos. Alli el prestamo lo dice el calificativo `borrowed`
# sobre un tipo por referencia; aqui lo dice el TIPO de un valor por valor, que es justo lo
# que la comprobacion de 50.7 no podia ver.
add_executable(nsc_stage58_view_lifetimes_tests EXCLUDE_FROM_ALL tests/unit/Stage58ViewLifetimesTests.cpp)
target_link_libraries(nsc_stage58_view_lifetimes_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage58_view_lifetimes_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage58_view_lifetimes_tests)
add_test(NAME nsc.stage58.view-lifetimes CONFIGURATIONS Parity COMMAND nsc_stage58_view_lifetimes_tests)
add_test(NAME nsc.compiler.view-receiver-lifetime CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
add_test(NAME nsc.compiler.borrowed-field-return CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_field_return.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
add_test(NAME nsc.sdk.atomic-shared-counts CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_reference_counts.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.sdk.shared-object-destroy CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_object_destroy.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns")
add_test(NAME nsc.sdk.shared-control-storage CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_control_storage.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.compiler.shared-value-view-lifetime CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_value_view_lifetime.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.value-receiver-view-escape CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/value_receiver_view_escape.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.default-receiver-view-escape CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/default_receiver_view_escape.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.borrowed-view-class-result CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_view_class_result.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/view_receiver_lifetime/Main.ns")
add_test(NAME nsc.compiler.binary-view-ref-out CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_view_ref_out.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.binary-view-ref-out PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.thread-safety-nested-fields CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/thread_safety_nested_fields.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.shared-local-control CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_control.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
add_test(NAME nsc.compiler.readonly-pattern-loan CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/readonly_pattern_loan.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.borrowed-tuple-capture-boundary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_tuple_capture_boundary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.borrowed-tuple-capture-boundary PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.borrowed-call-owner-return CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_call_owner_return.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.borrowed-call-owner-return PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.borrowed-lambda-owned-view CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_lambda_owned_view.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.borrowed-lambda-owned-view PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.borrowed-lambda-delegate-ref-out CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/borrowed_lambda_delegate_ref_out.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.borrowed-lambda-delegate-ref-out PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.lambda-move-capture-reuse CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lambda_move_capture_reuse.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.lambda-move-capture-reuse PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.lambda-delegate-delete-view CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lambda_delegate_delete_view.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.lambda-delegate-delete-view PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.fnonce-shared-environment CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_shared_environment.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.fnonce-direct-parameter CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_direct_parameter.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.fnonce-conditional-call CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_conditional_call.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.fnonce-conditional-distinct CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_conditional_distinct.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.fnonce-ref-replacement CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_ref_replacement.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.fnonce-namespace-parameter CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fnonce_namespace_parameter.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.namespace-lambda-capture CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_lambda_capture.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.namespace-lambda-codeview CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_lambda_debug_metadata.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.namespace-lambda-codeview PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.readonly-borrowed-array CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/readonly_borrowed_array.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
add_test(NAME nsc.sdk.shared-atomic-upgrade-race CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_upgrade_race.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.sdk.shared-local-reentrant-weak-count CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_reentrant_weak_count.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns")
add_test(NAME nsc.sdk.shared-atomic-reentrant-weak-count CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_reentrant_weak_count.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
add_test(NAME nsc.compiler.async-generator-parameter-address CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_parameter_address.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.async-example88-deferred-cancel CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_example88_deferred_cancel.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-example88-deferred-cancel PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.tuple-value-drop CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_value_drop.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.simd-mask-report-original CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/simd_mask_report_original.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.simd-mask-report-original PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.shared-static-semantics CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_semantics.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.shared-static-producer-lifetime CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_producer_lifetime.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.shared-static-producer-lifetime PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-destructor-weak-binary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_binary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-destructor-weak-binary PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-owned-field-destructor-binary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_owned_field_destructor_binary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-owned-field-destructor-binary PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-dispatch-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_dispatch_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-dispatch-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-coalescing-field-result CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_field_result.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-coalescing-field-result PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-coalescing-store-result CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_store_result.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-coalescing-store-result PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-coalescing-store-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_store_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-coalescing-store-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-coalescing-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_coalescing_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-coalescing-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-conditional-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_conditional_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-conditional-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-binary-accessors CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_accessors.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-binary-accessors PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-getter-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_getter_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-getter-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-publication-emission CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_publication_emission.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-publication-emission PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-binary-argument CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_argument.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-binary-argument PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-receiver-binary-instance CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_receiver_binary_instance.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-receiver-binary-instance PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.precompiled-new-constraint-visibility CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/precompiled_new_constraint_visibility.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.precompiled-new-constraint-visibility PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.sdk.shared-destructor-weak-cleanup CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_cleanup.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
add_test(NAME nsc.sdk.shared-destructor-weak-cleanup-asan CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_weak_cleanup.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns")
set_tests_properties(nsc.sdk.shared-destructor-weak-cleanup-asan PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    ENVIRONMENT "NSC_SHARED_CLEANUP_ASAN=1")
add_test(NAME nsc.sdk.shared-atomic-last-weak CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_last_weak.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.sdk.shared-arc-public-last-weak CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_public_last_weak.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-arc-public-last-weak PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.sdk.shared-atomic-control-concurrency CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_atomic_control_concurrency.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.sdk.shared-internal-handles CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_local_handles.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Threading/Thread.ns")
add_test(NAME nsc.sdk.shared-implicit-constructor-cleanup CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_implicit_constructor_cleanup.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
add_test(NAME nsc.sdk.shared-implicit-constructor-cleanup-asan CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_implicit_constructor_cleanup.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
set_tests_properties(nsc.sdk.shared-implicit-constructor-cleanup-asan PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    ENVIRONMENT "NSC_SHARED_CONSTRUCTOR_CLEANUP_ASAN=1")
add_test(NAME nsc.sdk.shared-static-init-cleanup CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_init_cleanup.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns")
add_test(NAME nsc.sdk.shared-default-identity CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_default_identity.py"
            "$<TARGET_FILE:nsc>")
if(WIN32)
    add_test(NAME nsc.sdk.binary-tuple-primitive-roundtrip CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_tuple_primitive_roundtrip.py"
                "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_BINARY_DIR}/binary-tuple-primitive-roundtrip")
    add_test(NAME nsc.sdk.binary-value-drop CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_value_drop.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.compiler.sealed-override-dispatch CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sealed_override_dispatch.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.compiler.sealed-override-dispatch-binary CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sealed_override_dispatch_binary.py"
                "$<TARGET_FILE:nsc>")
endif()
add_test(NAME nsc.sdk.shared-weak-readonly-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_weak_readonly_binary.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core")
add_test(NAME nsc.sdk.namespace-tuple-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_tuple_binary.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.namespace-weakarc-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/namespace_weakarc_binary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.namespace-weakarc-binary PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.sdk.shared-tuple-return-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_return_binary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-tuple-return-binary PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.sdk.shared-tuple-move-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_binary.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.shared-tuple-move-partial-binary CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_partial_binary.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-tuple-move-partial-binary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-tuple-move-analysis CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_analysis.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.shared-tuple-move-call CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_call.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.shared-tuple-move-call-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_move_call_binary.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.async-finally-pending-exception CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_finally_pending_exception.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-finally-pending-exception PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.async-generator-finally-exception CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_generator_finally_exception.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-generator-finally-exception PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.compiler.async-nested-cancel-cleanup CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_nested_cancel_cleanup.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-nested-cancel-cleanup PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.async-cancel-drop-cleanup CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_cancel_drop_cleanup.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-cancel-drop-cleanup PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.async-cancel-finally-regressions CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_cancel_finally_regressions.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-cancel-finally-regressions PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.delegated-value-field-proven CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/delegated_value_field_proven.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.delegated-value-field-proven PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.shared-reassign-throwing-drop CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_reassign_throwing_drop.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.shared-reassign-throwing-drop PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.compiler.async-finally-frame-regression CONFIGURATIONS Parity
    COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/async_finally_frame_regression.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.compiler.async-finally-frame-regression PROPERTIES
    SKIP_RETURN_CODE 77 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-tuple-discard CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_discard.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-tuple-discard PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.sdk.shared-tuple-discard-conditional CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_tuple_discard_conditional.py"
            "$<TARGET_FILE:nsc>")
set_tests_properties(nsc.sdk.shared-tuple-discard-conditional PROPERTIES SKIP_RETURN_CODE 77)
set_tests_properties(nsc.sdk.shared-tuple-move-binary nsc.sdk.shared-tuple-move-partial-binary
    nsc.sdk.shared-tuple-move-analysis nsc.sdk.shared-tuple-move-call
    nsc.sdk.shared-tuple-move-call-binary PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME nsc.sdk.shared-view-output-lifetime CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_view_output_lifetime.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.sdk.shared-readonly-borrow CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_readonly_borrow.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.sdk.shared-public-pointers CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_pointers.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedView.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/Rc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/WeakRc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/Arc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/WeakArc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedPointers.ns")
add_test(NAME nsc.sdk.shared-nontrivial-base-throw CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_nontrivial_base_throw.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedReferenceCounts.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicControl.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedBorrow.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedLocalFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicHandle.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicWeak.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedAtomicFactory.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedView.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/Rc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/WeakRc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/Arc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/WeakArc.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedPointers.ns")
add_test(NAME nsc.sdk.shared-public-atomic-race CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-public-weak-clone-race CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}" -E env NSC_SHARED_RACE_WEAK_CLONE=1
            "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-public-last-strong-weak CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}" -E env NSC_SHARED_RACE_LAST_STRONG=1
            "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_atomic_race.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-public-counter-limits CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_counter_limits.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME nsc.sdk.shared-public-counter-race CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_public_counter_race.py"
            "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}")
set_property(TEST nsc.sdk.shared-public-atomic-race nsc.sdk.shared-public-weak-clone-race
    nsc.sdk.shared-public-last-strong-weak nsc.sdk.shared-public-counter-limits
    nsc.sdk.shared-public-counter-race APPEND PROPERTY ENVIRONMENT
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}"
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
    "NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.sdk.shared-static-project-reference CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_storage.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}")
add_test(NAME nsc.sdk.shared-static-binary-reference CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_static_binary.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.compiler.constructor-throwing-base-cleanup CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/constructor_throwing_base_cleanup.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.generics.declaration-imports CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_declaration_imports.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.generics.declaration-import-cache CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_declaration_import_cache.py"
            "$<TARGET_FILE:nsc>")
if(WIN32)
    add_test(NAME nsc.generics.type-lexical-resolution CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_lexical_resolution.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.type-lexical-projects CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_lexical_projects.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.type-declaration-import-cache CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_declaration_import_cache.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.type-declaration-import-binary CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_type_declaration_import_binary.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-matrix CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_matrix.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-reachability CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_reachability.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-indexer CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_indexer.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-inference CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_inference.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.compiler.operator-in-temporary CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary.py"
                "$<TARGET_FILE:nsc>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary_fixture")
    set_tests_properties(nsc.compiler.operator-in-temporary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.operator-in-temporary-lifetime CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_temporary_lifetime.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.compiler.operator-in-temporary-lifetime PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.operator-in-legacy-escape CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_legacy_escape.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.compiler.operator-in-legacy-escape PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.compiler.destructor-throw-owned-field CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/destructor_throw_owned_field.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.compiler.destructor-throw-owned-field PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.sdk.shared-destructor-throw-fields CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_destructor_throw_fields.py"
                "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core")
    set_tests_properties(nsc.sdk.shared-destructor-throw-fields PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.generics.owner-method-binary CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_binary.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-producer-trait CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_method_producer_trait.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-field-split CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_field_split.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-field-project-ref CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_field_project_ref.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.owner-method-nested-alias-binary CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_owner_nested_alias_binary.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.nested-namespace-alias-visibility CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_alias_visibility.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.generics.nested-namespace-alias-visibility PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.generics.dependent-constraints CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dependent_generic_constraints.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.binary-struct-trait-conformance CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/binary_struct_trait_conformance.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.concurrency.conditional-traits CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_traits.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.concurrency.conditional-traits-split CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_traits.py"
                "$<TARGET_FILE:nsc>" --split-impl)
    add_test(NAME nsc.concurrency.conditional-trait-coherence CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_trait_coherence.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.concurrency.conditional-capture CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/conditional_unsafe_thread_capture.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.concurrency.arc-constraints CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_thread_constraints.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.concurrency.arc-capture CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_arc_thread_capture.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.concurrency.conditional-capture nsc.concurrency.arc-capture nsc.concurrency.arc-constraints PROPERTIES
        ENVIRONMENT "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
    add_test(NAME nsc.generics.tuple-metadata-specialization CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_metadata_specialization.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.tuple-borrow-escape-summary CONFIGURATIONS Parity
        COMMAND python -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/tuple_borrow_escape_summary.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.generics.tuple-borrow-escape-summary PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME nsc.generics.binary-alias-isolation CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_library_alias_isolation.py"
                "$<TARGET_FILE:nsc>")
    add_test(NAME nsc.generics.binary-unused-namespace CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_library_alias_isolation.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.generics.binary-unused-namespace PROPERTIES
        ENVIRONMENT "NSC_ALIAS_PUBLIC_HELPERS=1;NSC_ALIAS_UNUSED_IMPORT=1")
    add_test(NAME nsc.generics.binary-private-template-method CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_internal_owner_metadata.py"
                "$<TARGET_FILE:nsc>")
    set_tests_properties(nsc.generics.binary-private-template-method PROPERTIES
        ENVIRONMENT "NSC_METADATA_PRIVATE_METHOD_CASE=1")
    add_test(NAME nsc.generics.binary-internal-type-dependency CONFIGURATIONS Parity
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_internal_dependency_binary.py"
                "$<TARGET_FILE:nsc>")
endif()
add_test(NAME nsc.generics.selected-body-constraints CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_selected_body_constraints.py"
            "$<TARGET_FILE:nsc>")
add_test(NAME nsc.sdk.sort-with-alias CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sort_with_alias.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Collections.Generic/NativeSharp.Core.Collections.Generic.nsproj")
add_test(NAME nsc.sdk.shared-throwing-factory CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/shared_throwing_factory.py"
            "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedStorage.ns"
            "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/SharedControlStorage.ns")
set_property(TEST
    nsc.sdk.atomic-shared-counts nsc.sdk.shared-object-destroy nsc.sdk.shared-control-storage
    nsc.sdk.shared-local-control nsc.compiler.readonly-borrowed-array nsc.sdk.shared-atomic-upgrade-race
    nsc.sdk.shared-local-reentrant-weak-count nsc.sdk.shared-atomic-reentrant-weak-count
    nsc.sdk.shared-destructor-weak-cleanup nsc.sdk.shared-destructor-weak-cleanup-asan
    nsc.sdk.shared-atomic-last-weak nsc.sdk.shared-atomic-control-concurrency nsc.sdk.shared-internal-handles
    nsc.sdk.shared-implicit-constructor-cleanup nsc.sdk.shared-implicit-constructor-cleanup-asan
    nsc.sdk.shared-static-init-cleanup nsc.sdk.shared-public-pointers nsc.sdk.shared-nontrivial-base-throw
    nsc.sdk.shared-throwing-factory nsc.sdk.sort-with-alias APPEND PROPERTY ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
    "NSC_LINKER=${NSC_SUITE_LINKER}")

# ID 131 -- miembros estaticos de un tipo generico CERRADO (`Caja<int>.Make(7)`). Va pegado a
# la prueba del Bloque 3 a proposito: el hueco se descubrio implementandolo, y se rodeo alli
# metiendo las factorias en clases no genericas. Esta prueba mide el arreglo Y, sobre todo,
# que la desambiguacion entre "menor que" y "lista de argumentos de tipo" siga distinguiendo
# las dos -- que es por donde un cambio en esto se lleva por delante la aritmetica de
# comparaciones sin que nadie lo note.
add_executable(nsc_stage59_closed_generic_member_tests EXCLUDE_FROM_ALL tests/unit/Stage59ClosedGenericMemberTests.cpp)
target_link_libraries(nsc_stage59_closed_generic_member_tests PRIVATE nsc_frontend nsc_target)
target_compile_features(nsc_stage59_closed_generic_member_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage59_closed_generic_member_tests)
add_test(NAME nsc.stage59.closed-generic-member CONFIGURATIONS Parity COMMAND nsc_stage59_closed_generic_member_tests)

add_executable(nsc_stage50_8_ownership_ir_lowering_tests EXCLUDE_FROM_ALL tests/unit/Stage50_8OwnershipIrLoweringTests.cpp)
target_link_libraries(nsc_stage50_8_ownership_ir_lowering_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage50_8_ownership_ir_lowering_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_8_ownership_ir_lowering_tests)
add_test(NAME nsc.stage50_8.ownership-ir-lowering CONFIGURATIONS Parity COMMAND nsc_stage50_8_ownership_ir_lowering_tests)

add_executable(nsc_stage50_9_metadata_host_compatibility_tests EXCLUDE_FROM_ALL tests/unit/Stage50_9MetadataHostCompatibilityTests.cpp)
target_link_libraries(nsc_stage50_9_metadata_host_compatibility_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage50_9_metadata_host_compatibility_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage50_9_metadata_host_compatibility_tests)
add_test(NAME nsc.stage50_9.metadata-host-compatibility CONFIGURATIONS Parity COMMAND nsc_stage50_9_metadata_host_compatibility_tests)

add_executable(nsc_stage50_10_ownership_examples_documentation_tests EXCLUDE_FROM_ALL tests/unit/Stage50_10OwnershipExamplesDocumentationTests.cpp)
target_link_libraries(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage50_10_ownership_examples_documentation_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage50_10_ownership_examples_documentation_tests)
add_test(NAME nsc.stage50_10.ownership-examples-documentation CONFIGURATIONS Parity COMMAND nsc_stage50_10_ownership_examples_documentation_tests)

add_executable(nsc_stage51_complete_string_tests EXCLUDE_FROM_ALL tests/unit/Stage51CompleteStringTests.cpp)
target_link_libraries(nsc_stage51_complete_string_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage51_complete_string_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage51_complete_string_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage51_complete_string_tests)
add_test(NAME nsc.stage51.complete-string CONFIGURATIONS Parity COMMAND nsc_stage51_complete_string_tests)

add_executable(nsc_stage51_enum_oop_support_tests EXCLUDE_FROM_ALL tests/unit/Stage51EnumOopSupportTests.cpp)
target_link_libraries(nsc_stage51_enum_oop_support_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage51_enum_oop_support_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage51_enum_oop_support_tests)
add_test(NAME nsc.stage51.enum-oop-support CONFIGURATIONS Parity COMMAND nsc_stage51_enum_oop_support_tests)

add_executable(nsc_stage52_generic_collections_compiler_fixes_tests EXCLUDE_FROM_ALL tests/unit/Stage52GenericCollectionsCompilerFixesTests.cpp)
target_link_libraries(nsc_stage52_generic_collections_compiler_fixes_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_generic_collections_compiler_fixes_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage52_generic_collections_compiler_fixes_tests)
add_test(NAME nsc.stage52.generic-collections-compiler-fixes CONFIGURATIONS Parity COMMAND nsc_stage52_generic_collections_compiler_fixes_tests)

add_executable(nsc_stage52_1_generic_collections_additions_tests EXCLUDE_FROM_ALL tests/unit/Stage52_1GenericCollectionsAdditionsTests.cpp)
target_link_libraries(nsc_stage52_1_generic_collections_additions_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_1_generic_collections_additions_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage52_1_generic_collections_additions_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage52_1_generic_collections_additions_tests)
add_test(NAME nsc.stage52-1.generic-collections-additions CONFIGURATIONS Parity COMMAND nsc_stage52_1_generic_collections_additions_tests)

add_executable(nsc_stage52_2_var_keyword_tests EXCLUDE_FROM_ALL tests/unit/Stage52_2VarKeywordTests.cpp)
target_link_libraries(nsc_stage52_2_var_keyword_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_2_var_keyword_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage52_2_var_keyword_tests)
add_test(NAME nsc.stage52-2.var-keyword CONFIGURATIONS Parity COMMAND nsc_stage52_2_var_keyword_tests)

add_executable(nsc_stage52_3_foreach_tests EXCLUDE_FROM_ALL tests/unit/Stage52_3ForeachTests.cpp)
target_link_libraries(nsc_stage52_3_foreach_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_3_foreach_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage52_3_foreach_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage52_3_foreach_tests)
add_test(NAME nsc.stage52-3.foreach CONFIGURATIONS Parity COMMAND nsc_stage52_3_foreach_tests)

# Stage 52.4: owned-parameter cleanup correctness, verified through REAL EXECUTION (Wine when
# available, gracefully skipped otherwise) -- not just structural COFF/PE checks. Closure
# checklist P0 item 3 (owned int + nested call regression) plus the newly found and fixed
# owned-reference-into-owned-array-without-move() double-free across the whole collections
# library. See the file's own header comment for the full story.
add_executable(nsc_stage52_4_owned_cleanup_runtime_tests EXCLUDE_FROM_ALL tests/unit/Stage52_4OwnedCleanupRuntimeTests.cpp)
target_link_libraries(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage52_4_owned_cleanup_runtime_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage52_4_owned_cleanup_runtime_tests)
add_test(NAME nsc.stage52-4.owned-cleanup-runtime CONFIGURATIONS Parity COMMAND nsc_stage52_4_owned_cleanup_runtime_tests)

# Stage 52.5: the four P0 semantic gaps + P1.1 compatibility gap found by Alberto's dedicated
# foreach technical review (STAGE52X_FOREACH_REVISION_TECNICA_Y_FALTANTES.md), sent after both
# the 52.x foreach feature and the 52.4 owned-cleanup closure round had already been
# delivered: temporary-name hygiene ($-prefix), an owned-returning collection source, the
# foreach element's read-only-ness, `const` no longer being silently accepted/discarded, and
# `Current` becoming a property instead of a method. See the file's own header comment.
add_executable(nsc_stage52_5_foreach_semantic_gaps_tests EXCLUDE_FROM_ALL tests/unit/Stage52_5ForeachSemanticGapsTests.cpp)
target_link_libraries(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage52_5_foreach_semantic_gaps_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage52_5_foreach_semantic_gaps_tests)
add_test(NAME nsc.stage52-5.foreach-semantic-gaps CONFIGURATIONS Parity COMMAND nsc_stage52_5_foreach_semantic_gaps_tests)

# Stage 52.6: P1.2 of the same review -- GetEnumerator()/foreach extended to Queue<T>,
# Stack<T>, LinkedList<T>, HashSet<T>, SortedSet<T>, PriorityQueue<TElement,TPriority>, plus
# the deliberate Dictionary<TKey,TValue>/SortedDictionary<TKey,TValue>/SortedList<TKey,TValue>
# non-implementation (documented ABI landmine) and its Keys()/Values() alternative.
add_executable(nsc_stage52_6_foreach_collections_enumerators_tests EXCLUDE_FROM_ALL tests/unit/Stage52_6ForeachCollectionsEnumeratorsTests.cpp)
target_link_libraries(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage52_6_foreach_collections_enumerators_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage52_6_foreach_collections_enumerators_tests)
add_test(NAME nsc.stage52-6.foreach-collections-enumerators CONFIGURATIONS Parity COMMAND nsc_stage52_6_foreach_collections_enumerators_tests)

# Stage 53.1 "Time" -- NativeSharp.Core.Diagnostics.NativeClock's three raw core operations
# (QueryPerformanceCounter/QueryPerformanceFrequency/GetSystemTimeAsFileTime), plus
# TimeSpan/DateTime/Stopwatch built on top of them in ordinary NativeSharp. Verified through
# REAL EXECUTION (Wine when available, gracefully skipped otherwise), same discipline as
# Stage 52.4/52.5/52.6: structural COFF/PE checks alone would not have caught, for example, a
# wrong FILETIME/Ticks epoch-offset sign or a swapped QueryPerformanceCounter/Frequency call.
add_executable(nsc_stage53_1_time_tests EXCLUDE_FROM_ALL tests/unit/Stage53_1TimeTests.cpp)
target_link_libraries(nsc_stage53_1_time_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_1_time_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_1_time_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_1_time_tests)
add_test(NAME nsc.stage53-1.time CONFIGURATIONS Parity COMMAND nsc_stage53_1_time_tests)

# Stage 53.2 "Environment", ronda 1 (TickCount64/ProcessorCount/Exit) -- same discipline:
# structural checks plus REAL EXECUTION under Wine, where the final runtime check IS
# Environment.Exit(0) itself (see examples/project_stage53_2/Main.ns).
add_executable(nsc_stage53_2_environment_tests EXCLUDE_FROM_ALL tests/unit/Stage53_2EnvironmentTests.cpp)
target_link_libraries(nsc_stage53_2_environment_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_2_environment_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_2_environment_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_2_environment_tests)
add_test(NAME nsc.stage53-2.environment CONFIGURATIONS Parity COMMAND nsc_stage53_2_environment_tests)

# Stage 53.2b "Environment (variables)" (GetEnvironmentVariable/SetEnvironmentVariable) --
# same discipline, but this file tests BOTH O0 and O2: this round's real bug (a hand-rolled
# copy loop getting idiom-recognized into an @llvm.memcpy call at O2, which the linker's
# ucrtbase.dll import scan did not know about) only manifested at O2, so testing only O0
# would not have caught it. See tests/unit/Stage53_2bEnvironmentVariablesTests.cpp.
add_executable(nsc_stage53_2b_environment_variables_tests EXCLUDE_FROM_ALL tests/unit/Stage53_2bEnvironmentVariablesTests.cpp)
target_link_libraries(nsc_stage53_2b_environment_variables_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_2b_environment_variables_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_2b_environment_variables_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_2b_environment_variables_tests)
add_test(NAME nsc.stage53-2b.environment-variables CONFIGURATIONS Parity COMMAND nsc_stage53_2b_environment_variables_tests)

# Stage 53.3 "Filesystem/Paths", ronda 1 (Path pure NativeSharp + File.Exists/Delete +
# Directory.Exists/CreateDirectory) -- same O0+O2 discipline as 53.2b (these four core
# operations reuse buildNullTerminatedCopy, the exact helper whose loop the O2 memcpy bug
# came from), plus real filesystem side effects verified from BOTH inside the NativeSharp
# program (via File.Exists/Directory.Exists) AND independently from the Linux side (via
# std::filesystem after the Wine run completes). See
# tests/unit/Stage53_3FilesystemPathsTests.cpp for the full rationale.
add_executable(nsc_stage53_3_filesystem_paths_tests EXCLUDE_FROM_ALL tests/unit/Stage53_3FilesystemPathsTests.cpp)
target_link_libraries(nsc_stage53_3_filesystem_paths_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_3_filesystem_paths_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_3_filesystem_paths_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_3_filesystem_paths_tests)
add_test(NAME nsc.stage53-3.filesystem-paths CONFIGURATIONS Parity COMMAND nsc_stage53_3_filesystem_paths_tests)

# Stage 53.3b "Filesystem/Paths (contenido de archivo)" -- File.ReadAllText/WriteAllText/
# AppendAllText, the piece Stage 53.3's first round deliberately deferred (CreateFileA +
# GetFileSizeEx + ReadFile/WriteFile + CloseHandle, a longer Win32 sequence than any single-
# call operation Stage 53 used before). Same O0+O2 discipline, same dedicated-working-
# directory pattern Stage 53.3's own test introduced. See
# tests/unit/Stage53_3bFilesystemPathsContentTests.cpp for the full rationale.
add_executable(nsc_stage53_3b_filesystem_paths_content_tests EXCLUDE_FROM_ALL tests/unit/Stage53_3bFilesystemPathsContentTests.cpp)
target_link_libraries(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_3b_filesystem_paths_content_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_3b_filesystem_paths_content_tests)
add_test(NAME nsc.stage53-3b.filesystem-paths-content CONFIGURATIONS Parity COMMAND nsc_stage53_3b_filesystem_paths_content_tests)

# Stage 53.4 "Filesystem/Paths (cierre)": Directory.Delete (calco de File.Delete) y
# Path.GetFullPath (primera operacion nucleo de Path, dos llamadas Win32 igual que
# Environment.GetEnvironmentVariable). Same O0+O2 discipline, same dedicated-working-
# directory pattern every filesystem-touching Stage 53 round has used since 53.3. See
# tests/unit/Stage53_4FilesystemPathsCierreTests.cpp for the full rationale.
add_executable(nsc_stage53_4_filesystem_paths_cierre_tests EXCLUDE_FROM_ALL tests/unit/Stage53_4FilesystemPathsCierreTests.cpp)
target_link_libraries(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_4_filesystem_paths_cierre_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_4_filesystem_paths_cierre_tests)
add_test(NAME nsc.stage53-4.filesystem-paths-cierre CONFIGURATIONS Parity COMMAND nsc_stage53_4_filesystem_paths_cierre_tests)

# Stage 53.5 "Command-line arguments" -- Environment.GetCommandLineArgCount/GetCommandLineArgs
# (GetCommandLineW + CommandLineToArgvW from SHELL32.dll + WideCharToMultiByte + LocalFree --
# the only *W/UTF-16 Win32 calls in this entire runtime). Same O0+O2 discipline as every prior
# Stage 53 round, and the SAME std::system()-based Wine-invocation helper every prior round
# used (no raw POSIX process APIs -- this test file, like the whole project, compiles on both
# this Linux/Wine sandbox and Alberto's Windows/clang-cl toolchain), just with each argument
# wrapped in POSIX single quotes before being concatenated, so the exhaustive quoting/escaping
# test matrix reaches Wine byte-exact instead of being mangled by naive shell concatenation.
# See tests/unit/Stage53_5CommandLineArgsTests.cpp for the full rationale.
add_executable(nsc_stage53_5_command_line_args_tests EXCLUDE_FROM_ALL tests/unit/Stage53_5CommandLineArgsTests.cpp)
target_link_libraries(nsc_stage53_5_command_line_args_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_5_command_line_args_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_5_command_line_args_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_5_command_line_args_tests)
add_test(NAME nsc.stage53-5.command-line-args CONFIGURATIONS Parity COMMAND nsc_stage53_5_command_line_args_tests)

# Stage 53.6 "Enumeracion de directorios" -- Directory.GetFileCount/GetFiles/GetDirectoryCount/
# GetDirectories (FindFirstFileW/FindNextFileW/FindClose, preserving UTF-8 paths through the
# runtime -- see src/Runtime/WindowsRuntimeBuilder.cpp). Arreglo de dos pasadas, un solo par de
# funciones C++ compartidas parametrizadas por un booleano `wantDirectories` que decide en
# tiempo de generacion de codigo que filtro de atributo emitir. Same O0+O2 discipline as every
# prior Stage 53 round, and the same portable std::system()-based Wine-invocation helper (no
# raw POSIX process APIs). See tests/unit/Stage53_6DirectoryEnumerationTests.cpp for the full
# rationale. This closes Stage 53.
add_executable(nsc_stage53_6_directory_enumeration_tests EXCLUDE_FROM_ALL tests/unit/Stage53_6DirectoryEnumerationTests.cpp)
target_link_libraries(nsc_stage53_6_directory_enumeration_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage53_6_directory_enumeration_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage53_6_directory_enumeration_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage53_6_directory_enumeration_tests)
add_test(NAME nsc.stage53-6.directory-enumeration CONFIGURATIONS Parity COMMAND nsc_stage53_6_directory_enumeration_tests)

# Stage 54.1 "Threads" -- NativeSharp.Core.Threading.Thread, RAII sobre CreateThread/
# WaitForSingleObject/CloseHandle, con auto-Join() en el destructor. Primera core operation
# cuyo handle de Win32 sobrevive entre llamadas NativeSharp separadas. Rigor extra explicito
# de Alberto para Stage 54 (ver claude/05_metodo_de_trabajo_y_archivo_historico.md): el
# ejemplo empaquetado corre bajo Wine varias veces por nivel de optimizacion (no una sola vez
# como cada ronda de Stage 53), exigiendo exit code 0 sin crash en CADA corrida. See
# tests/unit/Stage54_1ThreadsTests.cpp for the full rationale.
add_executable(nsc_stage54_1_threads_tests EXCLUDE_FROM_ALL tests/unit/Stage54_1ThreadsTests.cpp)
target_link_libraries(nsc_stage54_1_threads_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage54_1_threads_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage54_1_threads_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage54_1_threads_tests)
add_test(NAME nsc.stage54-1.threads CONFIGURATIONS Parity COMMAND nsc_stage54_1_threads_tests)

# Stage 54.2 "Atomics" -- same extra rigor as Stage 54.1 (see tests/unit/Stage54_2AtomicsTests.cpp
# for the full rationale, including the two design pivots this stage required).







# NativeSharp item 308: field-level volatile memory for MMIO. This focused O0 test
# deliberately proves that volatile accesses are emitted without acquiring atomic/fence
# semantics; synchronization remains the responsibility of the Stage 54.2 primitives.
add_executable(nsc_item308_volatile_mmio_tests EXCLUDE_FROM_ALL tests/unit/Item308VolatileMmioTests.cpp)
target_link_libraries(nsc_item308_volatile_mmio_tests PRIVATE nsc_driver)
target_compile_features(nsc_item308_volatile_mmio_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item308_volatile_mmio_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item308_volatile_mmio_tests)
add_test(NAME nsc.item308.volatile-mmio CONFIGURATIONS Parity COMMAND nsc_item308_volatile_mmio_tests)

# Stage 54.3 "Mutex" -- same extra rigor as Stage 54.1/54.2, PLUS dedicated regression coverage

# NativeSharp item 309: the existing AtomicInt64 implementation predates this roadmap.
# This focused O0 target certifies full-width boundaries, native i64 instructions, alignment,
# return contracts, and the absence of an external libatomic fallback.
add_executable(nsc_item309_atomic_int64_tests EXCLUDE_FROM_ALL tests/unit/Item309AtomicInt64Tests.cpp)
target_link_libraries(nsc_item309_atomic_int64_tests PRIVATE nsc_driver)
target_compile_features(nsc_item309_atomic_int64_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item309_atomic_int64_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item309_atomic_int64_tests)
add_test(NAME nsc.item309.atomic-int64 CONFIGURATIONS Parity COMMAND nsc_item309_atomic_int64_tests)

# NativeSharp item 310: native pointer-sized atomics over non-owning void* values.
add_executable(nsc_item310_atomic_pointer_tests EXCLUDE_FROM_ALL tests/unit/Item310AtomicPointerTests.cpp)
target_link_libraries(nsc_item310_atomic_pointer_tests PRIVATE nsc_driver)
target_compile_features(nsc_item310_atomic_pointer_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item310_atomic_pointer_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item310_atomic_pointer_tests)
add_test(NAME nsc.item310.atomic-pointer CONFIGURATIONS Parity COMMAND nsc_item310_atomic_pointer_tests)

# NativeSharp item 311: public static Interlocked operations over true ref locations.
add_executable(nsc_item311_interlocked_api_tests EXCLUDE_FROM_ALL tests/unit/Item311InterlockedApiTests.cpp)
target_link_libraries(nsc_item311_interlocked_api_tests PRIVATE nsc_driver)
target_compile_features(nsc_item311_interlocked_api_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item311_interlocked_api_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item311_interlocked_api_tests)
add_test(NAME nsc.item311.interlocked-api CONFIGURATIONS Parity COMMAND nsc_item311_interlocked_api_tests)

# NativeSharp item 312: exact-type mutable aliases with reference-local storage.
add_executable(nsc_item312_reference_locals_tests EXCLUDE_FROM_ALL tests/unit/Item312ReferenceLocalsTests.cpp)
target_link_libraries(nsc_item312_reference_locals_tests PRIVATE nsc_driver)
target_compile_features(nsc_item312_reference_locals_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item312_reference_locals_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item312_reference_locals_tests)
add_test(NAME nsc.item312.reference-locals CONFIGURATIONS Parity COMMAND nsc_item312_reference_locals_tests)

# NativeSharp item 313: address-preserving ref returns and ref-return call lvalues.
add_executable(nsc_item313_reference_returns_tests EXCLUDE_FROM_ALL tests/unit/Item313ReferenceReturnsTests.cpp)
target_link_libraries(nsc_item313_reference_returns_tests PRIVATE nsc_driver)
target_compile_features(nsc_item313_reference_returns_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item313_reference_returns_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item313_reference_returns_tests)
add_test(NAME nsc.item313.reference-returns CONFIGURATIONS Parity COMMAND nsc_item313_reference_returns_tests)

# NativeSharp item 314: get-only ref indexers preserve address identity through direct,
# virtual, interface, and precompiled-library calls.
add_executable(nsc_item314_reference_indexers_tests EXCLUDE_FROM_ALL tests/unit/Item314ReferenceIndexersTests.cpp)
target_link_libraries(nsc_item314_reference_indexers_tests PRIVATE nsc_driver)
target_compile_features(nsc_item314_reference_indexers_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item314_reference_indexers_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item314_reference_indexers_tests)
add_test(NAME nsc.item314.reference-indexers CONFIGURATIONS Parity COMMAND nsc_item314_reference_indexers_tests)

# NativeSharp item 315: one reference-origin analysis closes transitive frame escapes
# through aliases, value aggregates, index expressions, and ref-return forwarding calls.
add_executable(nsc_item315_unified_escape_analysis_tests EXCLUDE_FROM_ALL tests/unit/Item315UnifiedEscapeAnalysisTests.cpp)
target_link_libraries(nsc_item315_unified_escape_analysis_tests PRIVATE nsc_driver)
target_compile_features(nsc_item315_unified_escape_analysis_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item315_unified_escape_analysis_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item315_unified_escape_analysis_tests)
add_test(NAME nsc.item315.unified-escape-analysis CONFIGURATIONS Parity COMMAND nsc_item315_unified_escape_analysis_tests)

# NativeSharp item 316: reference aliases retain a maximum valid lexical region and every
# declaration/return is checked against it.
add_executable(nsc_item316_reference_lifetime_analysis_tests EXCLUDE_FROM_ALL tests/unit/Item316ReferenceLifetimeAnalysisTests.cpp)
target_link_libraries(nsc_item316_reference_lifetime_analysis_tests PRIVATE nsc_driver)
target_compile_features(nsc_item316_reference_lifetime_analysis_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item316_reference_lifetime_analysis_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item316_reference_lifetime_analysis_tests)
add_test(NAME nsc.item316.reference-lifetime-analysis CONFIGURATIONS Parity COMMAND nsc_item316_reference_lifetime_analysis_tests)
# for the two pre-existing, compiler-wide cctor-guard bugs this round found and fixed (a
# cross-thread TOCTOU race and a same-thread self-deadlock introduced by that race's fix -- see
# tests/unit/Stage54_3MutexTests.cpp's header comment for the full rationale).







# Stage 54.4 "Condition Variables" -- same extra rigor as Stage 54.1/54.2/54.3, PLUS two
# dedicated regression fixtures (PulseAll() broadcast-vs-single-wake, and Wait(timeout) genuine
# expiration) -- see tests/unit/Stage54_4MonitorTests.cpp's header comment for the full rationale.







# Stage 54.5 "Otras primitivas de sincronizacion" -- same extra rigor, PLUS a dedicated
# regression fixture for Semaphore's real concurrency limit (see
# tests/unit/Stage54_5SyncPrimitivesTests.cpp's header comment for the full rationale).







# Stage 55.1 "Process" -- same extra rigor as Stage 53/54 (see
# tests/unit/Stage55_1ProcessTests.cpp's header comment for the full rationale).
add_executable(nsc_stage55_1_process_tests EXCLUDE_FROM_ALL tests/unit/Stage55_1ProcessTests.cpp)
target_link_libraries(nsc_stage55_1_process_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage55_1_process_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage55_1_process_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage55_1_process_tests)
add_test(NAME nsc.stage55-1.process CONFIGURATIONS Parity COMMAND nsc_stage55_1_process_tests)

# Stage 55.2 "Hardware / System Info" -- same extra rigor as Stage 53/54 (see
# tests/unit/Stage55_2HardwareTests.cpp's header comment for the full rationale).
add_executable(nsc_stage55_2_hardware_tests EXCLUDE_FROM_ALL tests/unit/Stage55_2HardwareTests.cpp)
target_link_libraries(nsc_stage55_2_hardware_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage55_2_hardware_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage55_2_hardware_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage55_2_hardware_tests)
add_test(NAME nsc.stage55-2.hardware CONFIGURATIONS Parity COMMAND nsc_stage55_2_hardware_tests)

# Stage 55.3 "Diagnostics" -- same extra rigor as Stage 53/54 (see
# tests/unit/Stage55_3DiagnosticsTests.cpp's header comment for the full rationale).
add_executable(nsc_stage55_3_diagnostics_tests EXCLUDE_FROM_ALL tests/unit/Stage55_3DiagnosticsTests.cpp)
target_link_libraries(nsc_stage55_3_diagnostics_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage55_3_diagnostics_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage55_3_diagnostics_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage55_3_diagnostics_tests)
add_test(NAME nsc.stage55-3.diagnostics CONFIGURATIONS Parity COMMAND nsc_stage55_3_diagnostics_tests)

# Pre-Stage-56 "utilidades basicas" round (Alberto, 2026-08-29) -- same extra rigor as
# Stage 53/54/55 (see tests/unit/PreStage56UtilitiesTests.cpp's header comment for the full
# rationale).
add_executable(nsc_prestage56_utilities_tests EXCLUDE_FROM_ALL tests/unit/PreStage56UtilitiesTests.cpp)
target_link_libraries(nsc_prestage56_utilities_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_prestage56_utilities_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_prestage56_utilities_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_prestage56_utilities_tests)
add_test(NAME nsc.prestage56.utilities CONFIGURATIONS Parity COMMAND nsc_prestage56_utilities_tests)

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
add_executable(nsc_item395_mir_layout_abi_tests EXCLUDE_FROM_ALL tests/unit/Item395MirLayoutAbiTests.cpp)
target_link_libraries(nsc_item395_mir_layout_abi_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item395_mir_layout_abi_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item395_mir_layout_abi_tests)
add_test(NAME nsc.item395.mir-layout-abi CONFIGURATIONS Parity COMMAND nsc_item395_mir_layout_abi_tests)
add_executable(nsc_item396_mir_ownership_cleanup_tests EXCLUDE_FROM_ALL tests/unit/Item396MirOwnershipCleanupTests.cpp)
target_link_libraries(nsc_item396_mir_ownership_cleanup_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item396_mir_ownership_cleanup_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item396_mir_ownership_cleanup_tests)
add_test(NAME nsc.item396.mir-ownership-cleanup CONFIGURATIONS Parity COMMAND nsc_item396_mir_ownership_cleanup_tests)
add_executable(nsc_item397_mir_exception_flow_tests EXCLUDE_FROM_ALL tests/unit/Item397MirExceptionFlowTests.cpp)
target_link_libraries(nsc_item397_mir_exception_flow_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item397_mir_exception_flow_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item397_mir_exception_flow_tests)
add_test(NAME nsc.item397.mir-exception-flow CONFIGURATIONS Parity COMMAND nsc_item397_mir_exception_flow_tests)
add_executable(nsc_item398_mir_generics_interfaces_tests EXCLUDE_FROM_ALL tests/unit/Item398MirGenericsInterfacesTests.cpp)
target_link_libraries(nsc_item398_mir_generics_interfaces_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item398_mir_generics_interfaces_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item398_mir_generics_interfaces_tests)
add_test(NAME nsc.item398.mir-generics-interfaces CONFIGURATIONS Parity COMMAND nsc_item398_mir_generics_interfaces_tests)
add_executable(nsc_item399_llvm_backend_encapsulation_tests EXCLUDE_FROM_ALL tests/unit/Item399LlvmBackendEncapsulationTests.cpp)
target_link_libraries(nsc_item399_llvm_backend_encapsulation_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item399_llvm_backend_encapsulation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item399_llvm_backend_encapsulation_tests)
add_test(NAME nsc.item399.llvm-backend-encapsulation CONFIGURATIONS Parity COMMAND nsc_item399_llvm_backend_encapsulation_tests)
nsc_add_unit_test(
    nsc_frontend_robustness_tests
    tests/unit/FrontendRobustnessTests.cpp
    nsc.frontend-robustness)

add_executable(nsc_llvm_lowering_tests EXCLUDE_FROM_ALL tests/unit/LlvmLoweringTests.cpp)
target_link_libraries(nsc_llvm_lowering_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_llvm_lowering_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_llvm_lowering_tests)
add_test(NAME nsc.llvm-lowering CONFIGURATIONS Parity COMMAND nsc_llvm_lowering_tests)







add_executable(nsc_compilation_artifact_cache_tests EXCLUDE_FROM_ALL tests/unit/CompilationArtifactCacheTests.cpp)
target_link_libraries(nsc_compilation_artifact_cache_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_compilation_artifact_cache_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compilation_artifact_cache_tests)
add_test(NAME nsc.compilation-artifact-cache CONFIGURATIONS Parity COMMAND nsc_compilation_artifact_cache_tests)

add_executable(nsc_compilation_artifact_cache_driver_tests EXCLUDE_FROM_ALL tests/unit/CompilationArtifactCacheDriverTests.cpp)
target_link_libraries(nsc_compilation_artifact_cache_driver_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_compilation_artifact_cache_driver_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compilation_artifact_cache_driver_tests)
add_test(NAME nsc.compilation-artifact-cache-driver CONFIGURATIONS Parity COMMAND nsc_compilation_artifact_cache_driver_tests)

add_executable(nsc_compilation_profile_tests EXCLUDE_FROM_ALL tests/unit/CompilationProfileTests.cpp)
target_link_libraries(nsc_compilation_profile_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_compilation_profile_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_compilation_profile_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_compilation_profile_tests)
add_test(NAME nsc.compilation-profile CONFIGURATIONS Parity COMMAND nsc_compilation_profile_tests)

add_executable(nsc_llvm_optimization_tests EXCLUDE_FROM_ALL tests/unit/LlvmOptimizationTests.cpp)
target_link_libraries(nsc_llvm_optimization_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_llvm_optimization_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_llvm_optimization_tests)
add_test(NAME nsc.llvm-optimization CONFIGURATIONS Parity COMMAND nsc_llvm_optimization_tests)







add_executable(nsc_item390_lto_tests EXCLUDE_FROM_ALL tests/unit/Item390LtoTests.cpp)
target_link_libraries(nsc_item390_lto_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item390_lto_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item390_lto_tests)
add_test(NAME nsc.item390-lto CONFIGURATIONS Parity COMMAND nsc_item390_lto_tests)

add_executable(nsc_item391_thinlto_tests EXCLUDE_FROM_ALL tests/unit/Item391ThinLtoTests.cpp)
target_link_libraries(nsc_item391_thinlto_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item391_thinlto_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item391_thinlto_tests)
add_test(NAME nsc.item391-thinlto CONFIGURATIONS Parity COMMAND nsc_item391_thinlto_tests)

add_executable(nsc_item392_incremental_link_tests EXCLUDE_FROM_ALL tests/unit/Item392IncrementalLinkTests.cpp)
target_link_libraries(nsc_item392_incremental_link_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item392_incremental_link_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item392_incremental_link_tests)
add_test(NAME nsc.item392-incremental-link CONFIGURATIONS Parity COMMAND nsc_item392_incremental_link_tests)

add_executable(nsc_freeze30_contract_tests EXCLUDE_FROM_ALL tests/unit/Freeze30ContractTests.cpp)
target_link_libraries(nsc_freeze30_contract_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_freeze30_contract_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_freeze30_contract_tests PRIVATE
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_freeze30_contract_tests)
add_test(NAME nsc.freeze30-contracts CONFIGURATIONS Parity COMMAND nsc_freeze30_contract_tests)

add_executable(nsc_item393_compatibility_matrix_tests EXCLUDE_FROM_ALL tests/unit/Item393CompatibilityMatrixTests.cpp)
target_link_libraries(nsc_item393_compatibility_matrix_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item393_compatibility_matrix_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item393_compatibility_matrix_tests)
add_test(NAME nsc.item393-compatibility-matrix CONFIGURATIONS Parity COMMAND nsc_item393_compatibility_matrix_tests)

add_executable(nsc_item402_breaking_change_ledger_tests EXCLUDE_FROM_ALL tests/unit/Item402BreakingChangeLedgerTests.cpp)
target_link_libraries(nsc_item402_breaking_change_ledger_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item402_breaking_change_ledger_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item402_breaking_change_ledger_tests)
add_test(NAME nsc.item402.breaking-change-ledger CONFIGURATIONS Parity COMMAND nsc_item402_breaking_change_ledger_tests)

add_executable(nsc_item403_migration_guide_tests EXCLUDE_FROM_ALL tests/unit/Item403MigrationGuideTests.cpp)
target_link_libraries(nsc_item403_migration_guide_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item403_migration_guide_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item403_migration_guide_tests)
add_test(NAME nsc.item403.migration-guide CONFIGURATIONS Parity COMMAND nsc_item403_migration_guide_tests)

add_executable(nsc_item404_release_candidate_freeze_tests EXCLUDE_FROM_ALL tests/unit/Item404ReleaseCandidateFreezeTests.cpp)
target_link_libraries(nsc_item404_release_candidate_freeze_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item404_release_candidate_freeze_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item404_release_candidate_freeze_tests)
add_test(NAME nsc.item404.release-candidate-freeze CONFIGURATIONS Parity COMMAND nsc_item404_release_candidate_freeze_tests)

add_executable(nsc_item405_final_compatibility_tests EXCLUDE_FROM_ALL tests/unit/Item405FinalCompatibilityCertificationTests.cpp)
target_link_libraries(nsc_item405_final_compatibility_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item405_final_compatibility_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item405_final_compatibility_tests)
add_test(NAME nsc.item405.final-compatibility CONFIGURATIONS Parity COMMAND nsc_item405_final_compatibility_tests)

add_executable(nsc_item406_final_baseline_contract_tests EXCLUDE_FROM_ALL tests/unit/Item406FinalBaselineContractTests.cpp)
target_link_libraries(nsc_item406_final_baseline_contract_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item406_final_baseline_contract_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item406_final_baseline_contract_tests)
add_test(NAME nsc.item406.final-baseline-contract CONFIGURATIONS Parity COMMAND nsc_item406_final_baseline_contract_tests)

add_executable(nsc_item407_official_promotion_tests EXCLUDE_FROM_ALL tests/unit/Item407OfficialPromotionTests.cpp)
target_link_libraries(nsc_item407_official_promotion_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item407_official_promotion_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item407_official_promotion_tests)
add_test(NAME nsc.item407.official-promotion CONFIGURATIONS Parity COMMAND nsc_item407_official_promotion_tests)




























if(FALSE) # INSTRUMENTATION CODE: support for the disabled generics trace test.

endif()











add_executable(nsc_public_surface_emitter_tests EXCLUDE_FROM_ALL
    tests/unit/PublicSurfaceEmitterTests.cpp)
target_include_directories(nsc_public_surface_emitter_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Driver)
target_link_libraries(nsc_public_surface_emitter_tests PRIVATE
    nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_public_surface_emitter_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_public_surface_emitter_tests)
add_test(NAME nsc.public-surface-emitter CONFIGURATIONS Parity
    COMMAND nsc_public_surface_emitter_tests)

add_executable(nsc_simd_metadata_source_mapping_tests EXCLUDE_FROM_ALL
    tests/unit/SimdMetadataSourceMappingTests.cpp)
target_link_libraries(nsc_simd_metadata_source_mapping_tests PRIVATE
    nsc_precompiled nsc_frontend nsc_target)
target_compile_features(nsc_simd_metadata_source_mapping_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_simd_metadata_source_mapping_tests)
add_test(NAME nsc.simd-metadata-source-mapping CONFIGURATIONS Parity
    COMMAND nsc_simd_metadata_source_mapping_tests)

add_executable(nsc_project_callable_wave_driver_tests EXCLUDE_FROM_ALL
    tests/unit/ProjectCallableWaveDriverTests.cpp)
target_link_libraries(nsc_project_callable_wave_driver_tests PRIVATE
    nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_project_callable_wave_driver_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_callable_wave_driver_tests)
add_test(NAME nsc.project-callable-wave-driver CONFIGURATIONS Parity
    COMMAND nsc_project_callable_wave_driver_tests)

add_executable(nsc_callable_wave_performance_probe EXCLUDE_FROM_ALL
    tests/performance/CallableWavePerformanceProbe.cpp)
target_link_libraries(nsc_callable_wave_performance_probe PRIVATE
    nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_callable_wave_performance_probe PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_callable_wave_performance_probe)

add_executable(nsc_compilation_telemetry_tests EXCLUDE_FROM_ALL tests/unit/CompilationTelemetryTests.cpp)
target_link_libraries(nsc_compilation_telemetry_tests PRIVATE nsc_driver)
target_compile_features(nsc_compilation_telemetry_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_compilation_telemetry_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_compilation_telemetry_tests)
add_test(NAME nsc.compilation-telemetry CONFIGURATIONS Parity COMMAND nsc_compilation_telemetry_tests)

add_executable(nsc_project_load_session_tests EXCLUDE_FROM_ALL tests/unit/ProjectLoadSessionTests.cpp)
target_link_libraries(nsc_project_load_session_tests PRIVATE nsc_compilation)
target_compile_features(nsc_project_load_session_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_project_load_session_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_project_load_session_tests)
add_test(NAME nsc.project-load-session CONFIGURATIONS Parity COMMAND nsc_project_load_session_tests)

add_executable(
    nsc_precompiled_member_identity_index_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledMemberIdentityIndexTests.cpp)
target_link_libraries(nsc_precompiled_member_identity_index_tests PRIVATE nsc_frontend)
target_compile_features(nsc_precompiled_member_identity_index_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_member_identity_index_tests)
add_test(
    NAME nsc.precompiled-member-identity-index CONFIGURATIONS Parity
    COMMAND nsc_precompiled_member_identity_index_tests)

add_executable(
    nsc_syntax_tree_serialization_equivalence_tests EXCLUDE_FROM_ALL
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
    NAME nsc.syntax-tree-serialization-equivalence CONFIGURATIONS Parity
    COMMAND nsc_syntax_tree_serialization_equivalence_tests)

add_executable(
    nsc_precompiled_product_sidecar_snapshot_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledProductSidecarSnapshotTests.cpp)
target_link_libraries(
    nsc_precompiled_product_sidecar_snapshot_tests
    PRIVATE nsc_precompiled nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_precompiled_product_sidecar_snapshot_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_product_sidecar_snapshot_tests)
add_test(
    NAME nsc.precompiled-product-sidecar-snapshot CONFIGURATIONS Parity
    COMMAND nsc_precompiled_product_sidecar_snapshot_tests)

add_executable(
    nsc_precompiled_semantic_snapshot_codec_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledSemanticSnapshotCodecTests.cpp)
target_link_libraries(
    nsc_precompiled_semantic_snapshot_codec_tests
    PRIVATE nsc_precompiled nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_precompiled_semantic_snapshot_codec_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_semantic_snapshot_codec_tests)
add_test(
    NAME nsc.precompiled-semantic-snapshot-codec CONFIGURATIONS Parity
    COMMAND nsc_precompiled_semantic_snapshot_codec_tests)

add_executable(
    nsc_precompiled_syntax_node_index_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledSyntaxNodeIndexTests.cpp)
target_link_libraries(
    nsc_precompiled_syntax_node_index_tests
    PRIVATE nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_precompiled_syntax_node_index_tests PRIVATE cxx_std_20)
target_compile_definitions(
    nsc_precompiled_syntax_node_index_tests
    PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_precompiled_syntax_node_index_tests)
add_test(
    NAME nsc.precompiled-syntax-node-index CONFIGURATIONS Parity
    COMMAND nsc_precompiled_syntax_node_index_tests)

add_executable(
    nsc_precompiled_snapshot_reference_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledSnapshotReferenceTests.cpp)
target_link_libraries(
    nsc_precompiled_snapshot_reference_tests
    PRIVATE nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_precompiled_snapshot_reference_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_snapshot_reference_tests)
add_test(
    NAME nsc.precompiled-snapshot-reference CONFIGURATIONS Parity
    COMMAND nsc_precompiled_snapshot_reference_tests)

add_executable(
    nsc_precompiled_snapshot_validation_tests EXCLUDE_FROM_ALL
    tests/unit/PrecompiledSnapshotValidationTests.cpp)
target_link_libraries(
    nsc_precompiled_snapshot_validation_tests
    PRIVATE nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_precompiled_snapshot_validation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_precompiled_snapshot_validation_tests)
add_test(
    NAME nsc.precompiled-snapshot-validation CONFIGURATIONS Parity
    COMMAND nsc_precompiled_snapshot_validation_tests)

add_executable(
    nsc_precompiled_snapshot_equivalence_tests EXCLUDE_FROM_ALL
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
    NAME nsc.precompiled-snapshot-equivalence CONFIGURATIONS Parity
    COMMAND nsc_precompiled_snapshot_equivalence_tests)

add_executable(
    nsc_precompiled_snapshot_fallback_tests EXCLUDE_FROM_ALL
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
    NAME nsc.precompiled-snapshot-fallback CONFIGURATIONS Parity
    COMMAND nsc_precompiled_snapshot_fallback_tests)

add_executable(
    nsc_compiler_identity_command_tests EXCLUDE_FROM_ALL
    tests/unit/CompilerIdentityCommandTests.cpp)
target_link_libraries(nsc_compiler_identity_command_tests PRIVATE nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_compiler_identity_command_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compiler_identity_command_tests)
add_test(NAME nsc.compiler-identity-command CONFIGURATIONS Parity COMMAND nsc_compiler_identity_command_tests)

add_executable(nsc_project_commands_tests EXCLUDE_FROM_ALL tests/unit/ProjectCommandsTests.cpp)
target_link_libraries(nsc_project_commands_tests PRIVATE nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_project_commands_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_commands_tests)
add_test(NAME nsc.project-commands CONFIGURATIONS Parity COMMAND nsc_project_commands_tests)

add_executable(nsc_compilation_worker_pool_tests EXCLUDE_FROM_ALL tests/unit/CompilationWorkerPoolTests.cpp)
target_link_libraries(nsc_compilation_worker_pool_tests PRIVATE nsc_driver)
target_compile_features(nsc_compilation_worker_pool_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compilation_worker_pool_tests)
add_test(NAME nsc.compilation-worker-pool CONFIGURATIONS Parity COMMAND nsc_compilation_worker_pool_tests)

add_executable(nsc_compilation_graph_scheduler_tests EXCLUDE_FROM_ALL tests/unit/CompilationGraphSchedulerTests.cpp)
target_link_libraries(nsc_compilation_graph_scheduler_tests PRIVATE nsc_driver)
target_compile_features(nsc_compilation_graph_scheduler_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compilation_graph_scheduler_tests)
add_test(NAME nsc.compilation-graph-scheduler CONFIGURATIONS Parity COMMAND nsc_compilation_graph_scheduler_tests)

find_program(NSC_LLVM_PDBUTIL_EXECUTABLE
    NAMES llvm-pdbutil
    HINTS "${LLVM_TOOLS_BINARY_DIR}"
    REQUIRED)
find_program(NSC_LLVM_READOBJ_EXECUTABLE
    NAMES llvm-readobj
    HINTS "${LLVM_TOOLS_BINARY_DIR}"
    REQUIRED)
find_program(NSC_LLVM_OBJDUMP_EXECUTABLE
    NAMES llvm-objdump
    HINTS "${LLVM_TOOLS_BINARY_DIR}"
    REQUIRED)
# EN: Integration scripts that arrived without a registration (LKF-135/214/219/223/224/230/232/233/236/237/
#     245/264/265/267). The self-hosted ones build selfhost/nsc first; the others get a fresh work dir.
# ES: Scripts de integracion que llegaron sin registro (LKF-135/214/219/223/224/230/232/233/236/237/
#     245/264/265/267). Los autoalojados construyen primero selfhost/nsc; los demas reciben un
#     directorio de trabajo nuevo.
find_program(NSC_LLD_LINK_EXECUTABLE NAMES lld-link HINTS "${LLVM_TOOLS_BINARY_DIR}")
find_program(NSC_LLVM_LIB_EXECUTABLE NAMES llvm-lib HINTS "${LLVM_TOOLS_BINARY_DIR}")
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
            "${NSC_SUITE_RUNTIME_LIBRARY}|${CMAKE_CURRENT_BINARY_DIR}/sdk/win64/import-libraries")
    endif()
    add_test(NAME nsc.selfhost.${_nsc_selfhost_name} CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/selfhost-${_nsc_selfhost_name}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/${_nsc_selfhost_script}.py"
        "-DSCRIPT_ARGUMENTS=${_nsc_selfhost_arguments}"
        "-DLLD_LINK_DIRECTORY=${NSC_LLD_LINK_DIRECTORY}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunSelfhostCompilerTest.cmake")
    set_tests_properties(nsc.selfhost.${_nsc_selfhost_name} PROPERTIES RUN_SERIAL TRUE ENVIRONMENT
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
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
set(NSC_REFERENCE_EXAMPLES "" CACHE PATH
    "Reference code examples used by the original-source integration scripts")
get_filename_component(_nsc_test_clang_directory "${NSC_TEST_CLANG_EXECUTABLE}" DIRECTORY)
file(GLOB _nsc_test_asan_runtimes
    "${_nsc_test_clang_directory}/../lib/clang/*/lib/x86_64-unknown-linux-gnu/libclang_rt.asan.so")
list(SORT _nsc_test_asan_runtimes)
list(GET _nsc_test_asan_runtimes -1 NSC_TEST_ASAN_RUNTIME)
add_test(NAME nsc.fixture.integration-libraries CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DCOMPILER=$<TARGET_FILE:nsc>"
    "-DLIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}"
    "-DOUTPUT_DIR=${NSC_INTEGRATION_LIBRARIES}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildIntegrationLibraries.cmake")
set(_nsc_integration_fixture_environment
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
    "NSC_LINKER=${NSC_SUITE_LINKER}")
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
    add_test(NAME nsc.integration.${test} CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
        "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/${name}.py"
        "-DSCRIPT_ARGUMENTS=${arguments}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration-${test}"
        "-DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DPRECREATE=${precreate}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunIntegrationScript.cmake")
    set(environment
        "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
        "NSC_LINKER=${NSC_SUITE_LINKER}" ${ARG_ENVIRONMENT})
    set_tests_properties(nsc.integration.${test} PROPERTIES ENVIRONMENT "${environment}" TIMEOUT 1800)
    if(ARG_LIBRARIES)
        set_tests_properties(nsc.integration.${test} PROPERTIES FIXTURES_REQUIRED nsc_integration_libraries)
    endif()
endfunction()
nsc_add_integration_script(standard_package_resolution PRECREATE ARGUMENTS
    "--compiler" "$<TARGET_FILE:nsc>" "--libraries" "${NSC_SUITE_LIBRARIES_ROOT}"
    "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--linker" "${NSC_SUITE_LINKER}"
    "--imports" "${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}" "--work-dir" "@WORK@")
nsc_add_integration_script(precompiled_receiver_lifetime PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
nsc_add_integration_script(book_ownership_and_errors PRECREATE ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")

nsc_add_integration_script(asan_runtime_path_validation ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_TEST_CLANG_EXECUTABLE}" "${NSC_TEST_ASAN_RUNTIME}")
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
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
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

nsc_add_integration_script(async_poll_replacement_trap ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@"
    "${NSC_SUITE_RUNTIME_LIBRARY}" "${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}")
nsc_add_integration_script(async_yield_cross_process_cache ARGUMENTS
    "$<TARGET_FILE:nsc_async_yield_cross_process_cache_tests>" "@WORK@")
nsc_add_integration_script(async_yield_mixed_cancellation ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
nsc_add_integration_script(binary_shared_view_tuple LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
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
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
nsc_add_integration_script(decimal_literal_wide ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
nsc_add_integration_script(delegated_two_fields_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
nsc_add_integration_script(for_unreachable_update ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")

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
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--libraries"
    "${NSC_SUITE_LIBRARIES_ROOT}" "--work-dir" "@WORK@")
nsc_add_integration_script(list_findall_effects ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--libraries"
    "${NSC_SUITE_LIBRARIES_ROOT}" "--work-dir" "@WORK@")
nsc_add_integration_script(list_findall_mutation ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--work-dir" "@WORK@")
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
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--libraries"
    "${NSC_SUITE_LIBRARIES_ROOT}" "--work-dir" "@WORK@")
nsc_add_integration_script(ref_field_binary LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
nsc_add_integration_script(run73_original ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
nsc_add_integration_script(send_mutable_reference LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
nsc_add_integration_script(shared_arc_binary_upgrade_race LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_SUITE_LIBRARIES_ROOT}")
nsc_add_integration_script(shared_arc_conditional_cache LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "@WORK@")
nsc_add_integration_script(shared_arc_conditional_readonly LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
nsc_add_integration_script(shared_arc_conditional_static_payload LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib")
nsc_add_integration_script(shared_arc_thread_runtime LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_SUITE_LIBRARIES_ROOT}")
nsc_add_integration_script(shared_arc_upgrade_release_race LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "${NSC_SUITE_LIBRARIES_ROOT}")
nsc_add_integration_script(shared_async_catch_drop LIBRARIES ARGUMENTS "$<TARGET_FILE:nsc>"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" ENVIRONMENT
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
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
nsc_add_integration_script(shared_nested_binary ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" "${NSC_SUITE_LIBRARIES_ROOT}" ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
    "NSC_LINKER=${NSC_SUITE_LINKER}")
nsc_add_integration_script(shared_public_constructor_asan ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" ENVIRONMENT
    "NSC_TEST_ASAN_CLANG=${NSC_TEST_CLANG_EXECUTABLE}" "NSC_TEST_ASAN_RUNTIME=${NSC_TEST_ASAN_RUNTIME}"
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
nsc_add_integration_script(shared_readonly_clone_binary ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@" "${NSC_SUITE_LIBRARIES_ROOT}" ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
    "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}"
    "NSC_LINKER=${NSC_SUITE_LINKER}")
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
    "${NSC_SUITE_RUNTIME_LIBRARY}" "${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}" "@WORK@")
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
    "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}")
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
        "${NSC_TEST_CLANG_EXECUTABLE}" "--asan-runtime" "${NSC_TEST_ASAN_RUNTIME}")
endif()
nsc_add_integration_script(sort_with_binary_semantics PRECREATE LIBRARIES ARGUMENTS "--compiler"
    "$<TARGET_FILE:nsc>" "--original" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sort_with_alias.py"
    "--core-library" "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.lib" "--core-metadata"
    "${NSC_INTEGRATION_LIBRARIES}/NativeSharpCore.nsmeta" "--collections-library"
    "${NSC_INTEGRATION_LIBRARIES}/Generic.lib" "--collections-metadata"
    "${NSC_INTEGRATION_LIBRARIES}/Generic.nsmeta" "--temp-root" "@WORK@" "--mode" "both" "--asan-clang"
    "${NSC_TEST_CLANG_EXECUTABLE}" "--asan-runtime" "${NSC_TEST_ASAN_RUNTIME}")
nsc_add_integration_script(static_ref_readonly_aggregate_alias ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
nsc_add_integration_script(static_ref_readonly_class_alias ARGUMENTS "$<TARGET_FILE:nsc>" "@WORK@")
nsc_add_integration_script(string_builder_snapshot ARGUMENTS "--compiler" "$<TARGET_FILE:nsc>" "--linker"
    "${NSC_SUITE_LINKER}" "--runtime" "${NSC_SUITE_RUNTIME_LIBRARY}" "--libraries"
    "${NSC_SUITE_LIBRARIES_ROOT}" "--work-dir" "@WORK@")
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

add_test(NAME nsc.selfhost.comptime-line-mapping CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/selfhost_comptime_line_mapping.py"
        "$<TARGET_FILE:nsc>" "${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/NativeSharp.Core.nsproj"
        "${CMAKE_CURRENT_SOURCE_DIR}/selfhost/nsc/Source/ComptimeProcessor.ns")
set_tests_properties(nsc.selfhost.comptime-line-mapping PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")
add_test(NAME nsc.sdk.thinlto-project-warning CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/thinlto_project_warning.py"
    "-DSCRIPT_ARGUMENTS=--compiler|$<TARGET_FILE:nsc>|--linker|${NSC_SUITE_LINKER}|--runtime|${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-thinlto-project-warning"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
set_tests_properties(nsc.sdk.thinlto-project-warning PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")




add_test(NAME nsc.sdk.package-restore-changed-source CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_restore_changed_source.py"
    "-DSCRIPT_ARGUMENTS=--compiler|$<TARGET_FILE:nsc>"
    "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-restore-changed-source"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
set_tests_properties(nsc.sdk.package-restore-changed-source PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")


add_test(NAME nsc.sdk.package-mixed-runtime CONFIGURATIONS Parity COMMAND "${CMAKE_COMMAND}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/package_mixed_runtime.py"
    "-DSCRIPT_ARGUMENTS=--compiler|$<TARGET_FILE:nsc>|--linker|${NSC_SUITE_LINKER}|--librarian|${NSC_LLVM_LIB_EXECUTABLE}|--runtime|${NSC_SUITE_RUNTIME_LIBRARY}"
    "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk-package-mixed-runtime"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPythonTestInFreshDirectory.cmake")
set_tests_properties(nsc.sdk.package-mixed-runtime PROPERTIES ENVIRONMENT
    "NSC_WINDOWS_RUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY};NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY};NSC_LINKER=${NSC_SUITE_LINKER}")

add_test(
    NAME nsc.debug.codeview-pdb CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
        "-DDEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_pdb/DebugPdb.nsproj"
        "-DDEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-artifact-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugArtifacts.cmake")

add_test(
    NAME nsc.debug.extreme-o0 CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
        "-DDEBUG_EXTREME_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_pdb_extreme"
        "-DDEBUG_CORE_PROJECT=${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core/NativeSharp.Core.nsproj"
        "-DDEBUG_DIAGNOSTICS_PROJECT=${NSC_SUITE_LIBRARIES_ROOT}/stdlib/NativeSharp.Core.Diagnostics/NativeSharp.Core.Diagnostics.nsproj"
        "-DDEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-extreme-o0-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpExtremeDebugO0.cmake")

add_test(
    NAME nsc.language.t36-debug-scopes CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        "-DDEBUG_T36_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_scopes_t36/DebugScopesT36.nsproj"
        "-DDEBUG_T36_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-scopes-t36-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugScopesT36.cmake")

add_test(
    NAME nsc.language.t37-debug-values CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DLLVM_READOBJ=${NSC_LLVM_READOBJ_EXECUTABLE}"
        "-DLLVM_OBJDUMP=${NSC_LLVM_OBJDUMP_EXECUTABLE}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        "-DRUNTIME_LIBRARY=${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSharp.Runtime.Win32.lib"
        "-DNSIMPORTS_FILE=${CMAKE_CURRENT_SOURCE_DIR}/sdk/win64/nativesharp-runtime.nsimports"
        "-DDEBUG_T37_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/debug_values_t37/DebugValuesT37.nsproj"
        "-DDEBUG_T37_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/debug-values-t37-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpDebugValuesT37.cmake")

add_test(
    NAME nsc.debug.inline-stepping-o0 CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DINLINE_DEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/inline_debug/InlineDebug.nsproj"
        "-DINLINE_DEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/inline-debug-o0-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpInlineDebugO0.cmake")

add_test(
    NAME nsc.debug.assembly-stepping-o0 CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DLLVM_PDBUTIL=${NSC_LLVM_PDBUTIL_EXECUTABLE}"
        "-DASSEMBLY_DEBUG_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asm_debug/AssemblyDebug.nsproj"
        "-DASSEMBLY_DEBUG_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/assembly-debug-o0-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAssemblyDebugO0.cmake")

add_test(
    NAME nsc.assembly.abi-c-cpp-o0 CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DCLANG_C=${NSC_TEST_CLANG_EXECUTABLE}"
        "-DCLANG_CXX=${NSC_TEST_CLANGXX_EXECUTABLE}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        "-DASSEMBLY_ABI_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/asm_abi"
        "-DASSEMBLY_ABI_OUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/assembly-abi-o0-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyNativeSharpAssemblyAbiO0.cmake")
# Windows occasionally reports an incorrect child exit status for this freestanding host
# while many process-heavy CTests run concurrently. The product itself remains correct and
# repeated isolated runs are stable, so keep the strict 42 check and isolate only this test.
set_tests_properties(nsc.assembly.abi-c-cpp-o0 PROPERTIES RUN_SERIAL TRUE)

add_test(
    NAME nsc.item333.win64-vararg-abi CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DCLANG_C=${NSC_TEST_CLANG_EXECUTABLE}"
        "-DCLANG_CXX=${NSC_TEST_CLANGXX_EXECUTABLE}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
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

add_test(NAME nsc.version CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --version)
set_tests_properties(
    nsc.version
    PROPERTIES PASS_REGULAR_EXPRESSION
        "NativeSharp Compiler ${NSC_COMPILER_RELEASE_VERSION} [(]nsc[)].*Build hash: [0-9a-f][0-9a-f]+")

add_test(
    NAME nsc.stage25.project-names CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-names
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage25/App/App.nsproj)
set_tests_properties(
    nsc.stage25.project-names
    PROPERTIES PASS_REGULAR_EXPRESSION "project name lookup check: ok")

add_test(
    NAME nsc.stage26.project-members CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-members
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage26/App/App.nsproj)
set_tests_properties(
    nsc.stage26.project-members
    PROPERTIES PASS_REGULAR_EXPRESSION "project member binding check: ok")


add_test(
    NAME nsc.stage27.project-method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage27/App/Stage27App.nsproj)
set_tests_properties(
    nsc.stage27.project-method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

add_test(
    NAME nsc.stage28.project-constructions CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-constructions
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage28/App/Stage28App.nsproj)
set_tests_properties(
    nsc.stage28.project-constructions
    PROPERTIES PASS_REGULAR_EXPRESSION "project construction semantic check: ok")

add_test(
    NAME nsc.stage29.project-layouts CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-layouts
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage29/App/Stage29App.nsproj)
set_tests_properties(
    nsc.stage29.project-layouts
    PROPERTIES PASS_REGULAR_EXPRESSION "project object layout check: ok")

add_test(
    NAME nsc.stage30.project-oop-llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage30/App/Stage30App.nsproj)
set_tests_properties(
    nsc.stage30.project-oop-llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE30_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage30_example.obj)
add_test(
    NAME nsc.stage30.project-oop-object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage30/App/Stage30App.nsproj
        -O2 -o ${NSC_STAGE30_OBJECT} --verbose)
set_tests_properties(
    nsc.stage30.project-oop-object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage31.generalized-receivers CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage31/App/Stage31App.nsproj)
set_tests_properties(
    nsc.stage31.generalized-receivers
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

add_test(
    NAME nsc.stage31.receiver-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage31/App/Stage31App.nsproj)
set_tests_properties(
    nsc.stage31.receiver-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "receiver=explicit-object")

add_test(
    NAME nsc.stage32.inheritance-graph CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-inheritance
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage32/App/Stage32App.nsproj)
set_tests_properties(
    nsc.stage32.inheritance-graph
    PROPERTIES PASS_REGULAR_EXPRESSION "project inheritance check: ok.*4 classes.*3 base edges")

add_test(
    NAME nsc.stage33.constructor-chaining CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-constructions
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage33/App/Stage33App.nsproj)
set_tests_properties(
    nsc.stage33.constructor-chaining
    PROPERTIES PASS_REGULAR_EXPRESSION "project construction semantic check: ok")

add_test(
    NAME nsc.stage33.inheritance-layout CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-layouts
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage33/App/Stage33App.nsproj)
set_tests_properties(
    nsc.stage33.inheritance-layout
    PROPERTIES PASS_REGULAR_EXPRESSION "project object layout check: ok")

add_test(
    NAME nsc.stage33.inheritance-llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage33/App/Stage33App.nsproj)
set_tests_properties(
    nsc.stage33.inheritance-llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

add_test(
    NAME nsc.stage34.virtual-dispatch CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-virtual-dispatch
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage34/App/Stage34App.nsproj)
set_tests_properties(
    nsc.stage34.virtual-dispatch
    PROPERTIES PASS_REGULAR_EXPRESSION "project virtual dispatch check: ok.*2 virtual methods")

add_test(
    NAME nsc.stage34.virtual-llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage34/App/Stage34App.nsproj)
set_tests_properties(
    nsc.stage34.virtual-llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE34_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage34_virtual_example.obj)
add_test(
    NAME nsc.stage34.virtual-object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage34/App/Stage34App.nsproj
        -O2 -o ${NSC_STAGE34_OBJECT} --verbose)
set_tests_properties(
    nsc.stage34.virtual-object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage37.method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage37/App/Stage37App.nsproj)
set_tests_properties(
    nsc.stage37.method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

add_test(
    NAME nsc.stage37.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage37/App/Stage37App.nsproj)
set_tests_properties(
    nsc.stage37.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "abi=.*static,p0:builtin:int")

add_test(
    NAME nsc.stage37.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage37/App/Stage37App.nsproj)
set_tests_properties(
    nsc.stage37.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE37_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage37_static_example.obj)
add_test(
    NAME nsc.stage37.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage37/App/Stage37App.nsproj
        -O2 -o ${NSC_STAGE37_OBJECT} --verbose)
set_tests_properties(
    nsc.stage37.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage35-recovery.destruction CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-destruction
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage35-recovery.destruction
    PROPERTIES PASS_REGULAR_EXPRESSION "project destruction semantic check: ok")

add_test(
    NAME nsc.stage35-recovery.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage35-recovery.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "destruction=dynamic-descriptor")

add_test(
    NAME nsc.stage35-recovery.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage35-recovery.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE35_RECOVERY_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage35_recovery_example.obj)
add_test(
    NAME nsc.stage35-recovery.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage35_recovery/App/Stage35RecoveryApp.nsproj
        -O2 -o ${NSC_STAGE35_RECOVERY_OBJECT} --verbose)
set_tests_properties(
    nsc.stage35-recovery.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

set(NSC_DICTIONARY_STRING_UPDATE_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dictionary_string_update/DictionaryStringUpdate.nsproj")
add_test(
    NAME nsc.sdk.dictionary-string-update CONFIGURATIONS Parity
    COMMAND cmake
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DICTIONARY_STRING_UPDATE_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/dictionary-string-update"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
set_tests_properties(nsc.sdk.dictionary-string-update PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.sdk.dictionary-string-lifetime CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/dictionary_string_lifetime/DictionaryStringLifetime.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/dictionary-string-lifetime"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
set_tests_properties(nsc.sdk.dictionary-string-lifetime PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.sdk.sorted-list-string-lifetime CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sorted_list_string_lifetime/SortedListStringLifetime.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/sorted-list-string-lifetime"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDictionaryStringUpdate.cmake")
set_tests_properties(nsc.sdk.sorted-list-string-lifetime PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    ENVIRONMENT "NSC_WINDOWS_RUNTIME_IMPORT_LIBRARY_DIRECTORY=${NSC_SUITE_RUNTIME_IMPORT_DIRECTORY}")

set(NSC_DETERMINISTIC_MATH_BOUNDARIES_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/deterministic_math_boundaries/DeterministicMathBoundaries.nsproj")
add_test(
    NAME nsc.sdk.deterministic-math-boundaries CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DETERMINISTIC_MATH_BOUNDARIES_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/deterministic-math-boundaries"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDeterministicMathBoundaries.cmake")
set_tests_properties(nsc.sdk.deterministic-math-boundaries PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

set(NSC_OPERATOR_IN_AGGREGATE_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate/OperatorInAggregate.nsproj")
add_test(
    NAME nsc.compiler.operator-in-aggregate CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_OPERATOR_IN_AGGREGATE_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/operator-in-aggregate"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyOperatorInAggregate.cmake")
add_test(NAME nsc.compiler.operator-in-aggregate-binary CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate_binary.py"
        "$<TARGET_FILE:nsc>"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/operator_in_aggregate/PairIn.ns")

set(NSC_DECIMAL_STACKALLOC_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_stackalloc/DecimalStackalloc.nsproj")
add_test(
    NAME nsc.compiler.decimal-stackalloc CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DECIMAL_STACKALLOC_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-stackalloc"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalStackalloc.cmake")

set(NSC_DECIMAL_FIXED_ARRAY_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_fixed_array/DecimalFixedArray.nsproj")
add_test(
    NAME nsc.compiler.decimal-fixed-array CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DECIMAL_FIXED_ARRAY_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-fixed-array"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalFixedArray.cmake")

set(NSC_DECIMAL_GENERIC_ARRAY_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_generic_array/DecimalGenericArray.nsproj")
add_test(
    NAME nsc.compiler.decimal-generic-array CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DECIMAL_GENERIC_ARRAY_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-generic-array"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

add_test(
    NAME nsc.compiler.decimal-scaled-equality CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_scaled_equality/DecimalScaledEquality.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-scaled-equality"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

add_test(
    NAME nsc.compiler.decimal-ordering CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_ordering/DecimalOrdering.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-ordering"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-ordering PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-ordering-bits CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_ordering_bits/DecimalOrderingBits.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-ordering-bits"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-ordering-bits PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-to-integer-wide CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_to_integer_wide/DecimalToIntegerWide.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-to-integer-wide"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

add_test(
    NAME nsc.compiler.decimal-to-floating-wide CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_to_floating_wide/DecimalToFloatingWide.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-to-floating-wide"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")

add_test(
    NAME nsc.compiler.floating-to-decimal-wide CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_float_conversion.py"
        --compiler "$<TARGET_FILE:nsc>"
        --linker "${NSC_SUITE_LINKER}"
        --runtime "${NSC_SUITE_RUNTIME_LIBRARY}"
        --work-dir "${CMAKE_CURRENT_BINARY_DIR}/floating-to-decimal-wide")

set(NSC_GLOBAL_LAMBDA_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/global_lambda/GlobalLambda.nsproj")
add_test(
    NAME nsc.compiler.global-lambda CONFIGURATIONS Parity
    COMMAND cmake
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_GLOBAL_LAMBDA_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/global-lambda"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGlobalLambda.cmake")
set_tests_properties(nsc.compiler.global-lambda PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

set(NSC_DECIMAL_LITERAL_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_literal_exactness/DecimalLiteralExactness.nsproj")
add_test(
    NAME nsc.compiler.decimal-literal-exactness CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_DECIMAL_LITERAL_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-literal-exactness"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalLiteralExactness.cmake")

set(NSC_SATURATING_INT_ADD_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_add/SaturatingIntAdd.nsproj")
add_test(
    NAME nsc.compiler.saturating-int-add CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_SATURATING_INT_ADD_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-add"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntAdd.cmake")

add_test(
    NAME nsc.compiler.saturating-int-sub CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_sub/SaturatingIntSub.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-sub"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntSub.cmake")

add_test(
    NAME nsc.compiler.saturating-int-mul CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_mul/SaturatingIntMul.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-mul"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntMul.cmake")

add_test(
    NAME nsc.compiler.saturating-int-div CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_div"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-div"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntDiv.cmake")

add_test(
    NAME nsc.compiler.saturating-int-neg CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_int_neg/SaturatingIntNeg.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-int-neg"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingIntNeg.cmake")

set(NSC_SATURATING_NARROW_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/saturating_narrow/SaturatingNarrow.nsproj")
add_test(
    NAME nsc.compiler.saturating-narrow CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_SATURATING_NARROW_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/saturating-narrow"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySaturatingNarrow.cmake")

set(NSC_SIGNED_I128_DIVISION_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_division/SignedI128Division.nsproj")
add_test(
    NAME nsc.compiler.signed-i128-division CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_SIGNED_I128_DIVISION_PROJECT}"
        "-DZERO_PROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_division/Zero.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-division"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifySignedI128Division.cmake")

add_test(
    NAME nsc.compiler.signed-i128-divisor-edge CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_divisor_observe"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-divisor-edge"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyI128Divisor.cmake")
set_tests_properties(nsc.compiler.signed-i128-divisor-edge PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.signed-i128-remainder CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_i128_remainder_observe"
        "-DSMALL_FIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/signed_small_remainder_control"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/signed-i128-remainder"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyI128Remainder.cmake")
set_tests_properties(nsc.compiler.signed-i128-remainder PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.unsigned-i128-division CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unsigned_i128_division"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/unsigned-i128-division"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyUnsignedI128Division.cmake")
set_tests_properties(nsc.compiler.unsigned-i128-division PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.unsigned-i128-remainder CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/unsigned_i128_remainder"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/unsigned-i128-remainder"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyUnsignedI128Division.cmake")
set_tests_properties(nsc.compiler.unsigned-i128-remainder PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-signed-add-sub CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_signed_add_sub/Probe.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-signed-add-sub"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-signed-add-sub PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-saturating-scalezero CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_saturating_scalezero/Probe.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-saturating-scalezero"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-saturating-scalezero PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-wide-add-sub CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_wide_add_sub/Probe.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-wide-add-sub"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-wide-add-sub PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-exact-scale-reduction CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_exact_scale_reduction/Probe.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-exact-scale-reduction"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalGenericArray.cmake")
set_tests_properties(nsc.compiler.decimal-exact-scale-reduction PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-zero-scale-checked CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_zero_scale_checked"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-zero-scale-checked"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalZeroScaleChecked.cmake")
set_tests_properties(nsc.compiler.decimal-zero-scale-checked PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-reduced-zero-checked CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_reduced_zero_checked"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-reduced-zero-checked"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalZeroScaleChecked.cmake")
set_tests_properties(nsc.compiler.decimal-reduced-zero-checked PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-inexact-checked CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_inexact_checked"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-inexact-checked"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalInexactChecked.cmake")
set_tests_properties(nsc.compiler.decimal-inexact-checked PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-saturating-inexact CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_saturating_inexact"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-saturating-inexact"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalSaturatingInexact.cmake")
set_tests_properties(nsc.compiler.decimal-saturating-inexact PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.decimal-multiply-divide CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/decimal_mul_div_observe"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/decimal-multiply-divide"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDecimalMulDivObserve.cmake")
set_tests_properties(nsc.compiler.decimal-multiply-divide PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.checked-i128-add CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_add"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-add"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Add.cmake")

add_test(
    NAME nsc.compiler.checked-i128-sub CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_sub"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-sub"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Sub.cmake")

add_test(
    NAME nsc.compiler.checked-i128-mul CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_mul"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-mul"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Mul.cmake")

add_test(
    NAME nsc.compiler.checked-i128-div CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_div"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-div"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Div.cmake")

add_test(
    NAME nsc.compiler.checked-i128-cast-int CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_cast"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-cast-int"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Cast.cmake")

add_test(
    NAME nsc.compiler.checked-i128-neg CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/checked_i128_neg"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/checked-i128-neg"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyCheckedI128Neg.cmake")

add_test(
    NAME nsc.compiler.struct-trait-impl CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/struct_trait_impl"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/struct-trait-impl"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyStructTraitImpl.cmake")

set(NSC_GENERIC_DELEGATE_RETURN_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_delegate_return/GenericDelegateReturn.nsproj")
add_test(
    NAME nsc.compiler.generic-delegate-return CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_GENERIC_DELEGATE_RETURN_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/generic-delegate-return"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGenericDelegateReturn.cmake")

add_test(
    NAME nsc.compiler.generic-nested-namespace-alias CONFIGURATIONS Parity
    COMMAND cmake
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/generic_nested_namespace_alias/Probe.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/generic-nested-namespace-alias"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyGenericNestedNamespaceAlias.cmake")
set_tests_properties(nsc.compiler.generic-nested-namespace-alias PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

add_test(
    NAME nsc.compiler.derive-ignore-equality CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/derive_ignore_equality/DeriveIgnoreEquality.nsproj"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/derive-ignore-equality"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyDeriveIgnoreEquality.cmake")

set(NSC_FIXED_MATRIX_CONST_FORWARD_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/FixedMatrixConstForward.nsproj")
set(NSC_FIXED_MATRIX_INVALID_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/InvalidConst.nsproj")
set(NSC_FIXED_MATRIX_INVALID_OPEN_PROJECT
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/fixed_matrix_const_forward/InvalidOpenType.nsproj")
add_test(
    NAME nsc.compiler.fixed-matrix-const-forward CONFIGURATIONS Parity
    COMMAND "${CMAKE_COMMAND}"
        "-DNSC_EXECUTABLE=$<TARGET_FILE:nsc>"
        "-DPROJECT_FILE=${NSC_FIXED_MATRIX_CONST_FORWARD_PROJECT}"
        "-DINVALID_PROJECT_FILE=${NSC_FIXED_MATRIX_INVALID_PROJECT}"
        "-DINVALID_OPEN_PROJECT_FILE=${NSC_FIXED_MATRIX_INVALID_OPEN_PROJECT}"
        "-DOUTPUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/fixed-matrix-const-forward"
        "-DRUNTIME_LIBRARY=${NSC_SUITE_RUNTIME_LIBRARY}"
        "-DNSLINK_EXECUTABLE=${NSC_SUITE_LINKER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyFixedMatrixConstForward.cmake")

# NSC-LIMIT-007. La entrada de driver de la fase de constraints, ejercitada de verdad.
#
# Una fase sin prueba de ctest solo existe para quien lee el codigo: la revision encontro que
# `--check-project-generic-constraints` no la tenia, y de paso que la bandera no era una fase
# sino un alias de la de cuerpos. Las dos cosas se arreglaron; esto es lo que sostiene la
# segunda, porque la fixture c44 tiene cuerpos --y si la bandera volviera a arrastrarlos, un
# fallo de cuerpos se veria aqui como un fallo de constraints.
add_test(
    NAME nsc.cc1.generic-constraints CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-generic-constraints
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/cc1/c44_constraints_genericos/c44_constraints_genericos.nsproj)
set_tests_properties(
    nsc.cc1.generic-constraints
    PROPERTIES PASS_REGULAR_EXPRESSION "project generic constraint check: ok \\(0 violations\\)")

add_test(
    NAME nsc.stage36-recovery.interfaces CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-interfaces
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage36-recovery.interfaces
    PROPERTIES PASS_REGULAR_EXPRESSION "project interface semantic check: ok")

add_test(
    NAME nsc.stage36-recovery.interface-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-interfaces
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage36-recovery.interface-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "interface type:Stage36RecoveryApp::Stage36.Demo.IAdvanced")

add_test(
    NAME nsc.stage36-recovery.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage36-recovery.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "interface-instance-call")

add_test(
    NAME nsc.stage36-recovery.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj)
set_tests_properties(
    nsc.stage36-recovery.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE36_RECOVERY_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage36_recovery_example.obj)
add_test(
    NAME nsc.stage36-recovery.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage36_recovery/App/Stage36RecoveryApp.nsproj
        -O2 -o ${NSC_STAGE36_RECOVERY_OBJECT} --verbose)
set_tests_properties(
    nsc.stage36-recovery.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(NAME nsc.visibility.internal-static-type CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/internal_static_type_visibility.py"
        "$<TARGET_FILE:nsc>")

add_test(
    NAME nsc.stage38.method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage38/App/Stage38App.nsproj)
set_tests_properties(
    nsc.stage38.method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "project method-body semantic check: ok")

add_test(
    NAME nsc.stage38.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage38/App/Stage38App.nsproj)
set_tests_properties(
    nsc.stage38.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "op_Addition")

add_test(
    NAME nsc.stage38.interface-dispatch CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage38/App/Stage38App.nsproj)
set_tests_properties(
    nsc.stage38.interface-dispatch
    PROPERTIES PASS_REGULAR_EXPRESSION "interface-instance-call")

add_test(
    NAME nsc.stage38.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage38/App/Stage38App.nsproj)
set_tests_properties(
    nsc.stage38.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE38_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage38_example.obj)
add_test(
    NAME nsc.stage38.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage38/App/Stage38App.nsproj
        -O2 -o ${NSC_STAGE38_OBJECT} --verbose)
set_tests_properties(
    nsc.stage38.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage39.method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage39/App/Stage39App.nsproj)
set_tests_properties(
    nsc.stage39.method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "runtime-type-bindings=")

add_test(
    NAME nsc.stage39.hir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-hir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage39/App/Stage39App.nsproj)
set_tests_properties(
    nsc.stage39.hir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "runtime-type-test")

add_test(
    NAME nsc.stage39.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage39/App/Stage39App.nsproj)
set_tests_properties(
    nsc.stage39.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "checked-reference-cast")

add_test(
    NAME nsc.stage39.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage39/App/Stage39App.nsproj)
set_tests_properties(
    nsc.stage39.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE39_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage39_example.obj)
add_test(
    NAME nsc.stage39.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage39/App/Stage39App.nsproj
        -O2 -o ${NSC_STAGE39_OBJECT} --verbose)
set_tests_properties(
    nsc.stage39.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage40.members CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-members
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj)
set_tests_properties(
    nsc.stage40.members
    PROPERTIES PASS_REGULAR_EXPRESSION "kind=struct")

add_test(
    NAME nsc.stage40.layouts CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-layouts
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj)
set_tests_properties(
    nsc.stage40.layouts
    PROPERTIES PASS_REGULAR_EXPRESSION "struct-values=3")

add_test(
    NAME nsc.stage40.hir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-hir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj)
set_tests_properties(
    nsc.stage40.hir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "local-address")

add_test(
    NAME nsc.stage40.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj)
set_tests_properties(
    nsc.stage40.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "abi=win64-direct")

add_test(
    NAME nsc.stage40.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj)
set_tests_properties(
    nsc.stage40.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE40_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage40_example.obj)
add_test(
    NAME nsc.stage40.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage40/App/Stage40App.nsproj
        -O2 -o ${NSC_STAGE40_OBJECT} --verbose)
set_tests_properties(
    nsc.stage40.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage42.method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage42/App/Stage42App.nsproj)
set_tests_properties(
    nsc.stage42.method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "delegate-bindings=6.*event-bindings=3")

add_test(
    NAME nsc.stage42.hir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-hir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage42/App/Stage42App.nsproj)
set_tests_properties(
    nsc.stage42.hir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "delegate-create.*event-invoke")

add_test(
    NAME nsc.stage42.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage42/App/Stage42App.nsproj)
set_tests_properties(
    nsc.stage42.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "delegate-invoke.*event-remove")

add_test(
    NAME nsc.stage42.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage42/App/Stage42App.nsproj)
set_tests_properties(
    nsc.stage42.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE42_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage42_example.obj)
add_test(
    NAME nsc.stage42.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage42/App/Stage42App.nsproj
        -O2 -o ${NSC_STAGE42_OBJECT} --verbose)
set_tests_properties(
    nsc.stage42.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage43.method-bodies CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-method-bodies
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage43/App/Stage43App.nsproj)
set_tests_properties(
    nsc.stage43.method-bodies
    PROPERTIES PASS_REGULAR_EXPRESSION "lambda-bindings=10.*captures=2")

add_test(
    NAME nsc.stage43.hir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-hir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage43/App/Stage43App.nsproj)
set_tests_properties(
    nsc.stage43.hir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "lambda-create.*closure-capture-value")

add_test(
    NAME nsc.stage43.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage43/App/Stage43App.nsproj)
set_tests_properties(
    nsc.stage43.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "lambda-body captures=2.*closure-capture-load")

add_test(
    NAME nsc.stage43.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage43/App/Stage43App.nsproj)
set_tests_properties(
    nsc.stage43.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE43_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage43_example.obj)
add_test(
    NAME nsc.stage43.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage43/App/Stage43App.nsproj
        -O2 -o ${NSC_STAGE43_OBJECT} --verbose)
set_tests_properties(
    nsc.stage43.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(
    NAME nsc.stage44.generics CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-generics
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage44/App/Stage44App.nsproj)
set_tests_properties(
    nsc.stage44.generics
    PROPERTIES PASS_REGULAR_EXPRESSION "templates=5 specializations=7.*Identity__g1__long")

add_test(
    NAME nsc.stage44.hir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-hir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage44/App/Stage44App.nsproj)
set_tests_properties(
    nsc.stage44.hir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "generic-specialization=.*Identity``1<int>")

add_test(
    NAME nsc.stage44.mir-dump CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-project-oop-mir
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage44/App/Stage44App.nsproj)
set_tests_properties(
    nsc.stage44.mir-dump
    PROPERTIES PASS_REGULAR_EXPRESSION "generic-specialization=.*Identity``1<long>")

add_test(
    NAME nsc.stage44.llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-project-oop-llvm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage44/App/Stage44App.nsproj)
set_tests_properties(
    nsc.stage44.llvm
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP LLVM verification: ok")

set(NSC_STAGE44_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/stage44_example.obj)
add_test(
    NAME nsc.stage44.object CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-project-oop-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/examples/project_stage44/App/Stage44App.nsproj
        -O2 -o ${NSC_STAGE44_OBJECT} --verbose)
set_tests_properties(
    nsc.stage44.object
    PROPERTIES PASS_REGULAR_EXPRESSION "project OOP object emission: ok.*machine=0x3e")

add_test(NAME nsc.target CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --print-target)
add_test(NAME nsc.codegen-target CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --print-codegen)
set_tests_properties(nsc.codegen-target PROPERTIES PASS_REGULAR_EXPRESSION "x86-64 .62.")

add_test(NAME nsc.llvm-pipeline-o2 CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --print-llvm-pipeline -O2)
set_tests_properties(nsc.llvm-pipeline-o2 PROPERTIES PASS_REGULAR_EXPRESSION "default<O2>")
set_tests_properties(nsc.target PROPERTIES PASS_REGULAR_EXPRESSION "x86_64-unknown-linux-gnu")

add_test(NAME nsc.runtime-dump CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-runtime-llvm)
set_tests_properties(nsc.runtime-dump PROPERTIES PASS_REGULAR_EXPRESSION "define void @__nativesharp_start")

add_test(NAME nsc.linker-info CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --print-linker)
# --print-linker describes the selected PE/COFF toolchain. The executable may be lld-link or
# NSLink, so the integration contract must validate the backend flavor instead of one provider.
set_tests_properties(
    nsc.linker-info
    PROPERTIES PASS_REGULAR_EXPRESSION "flavor: ELF")

set(NSC_INTEGRATION_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration)

add_test(NAME nsc.integration.full CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
add_test(NAME nsc.integration.control-flow CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
add_test(NAME nsc.integration.memory-types CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/memory_types.ns)
add_test(NAME nsc.integration.hir-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
add_test(NAME nsc.integration.mir-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
add_test(NAME nsc.integration.cfg-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
add_test(
    NAME nsc.integration.dominance-features CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
add_test(
    NAME nsc.integration.ssa-features CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
add_test(
    NAME nsc.integration.pass-features CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
add_test(NAME nsc.integration.library-check CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/library_unit.ns)

add_test(NAME nsc.invalid.program-missing-main CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" ${NSC_INTEGRATION_DIR}/valid/library_unit.ns)
set_tests_properties(nsc.invalid.program-missing-main PROPERTIES WILL_FAIL TRUE)

add_test(NAME nsc.dump-tokens CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-tokens ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.dump-tokens PROPERTIES PASS_REGULAR_EXPRESSION "KwExtern.*KwC")

add_test(NAME nsc.dump-ast CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-ast ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.dump-ast PROPERTIES PASS_REGULAR_EXPRESSION "CompilationUnit")

add_test(NAME nsc.dump-symbols CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-symbols ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.dump-symbols PROPERTIES PASS_REGULAR_EXPRESSION "module\\[1\\] full_frontend")

add_test(NAME nsc.dump-sema CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-sema ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(
    nsc.dump-sema
    PROPERTIES PASS_REGULAR_EXPRESSION "full_frontend::Native.GetCurrentProcessId")

add_test(NAME nsc.dump-hir CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-hir ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.dump-hir PROPERTIES PASS_REGULAR_EXPRESSION "__nsc_function_full_frontend.3A.3A__Main")

add_test(NAME nsc.dump-hir-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-hir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
set_tests_properties(
    nsc.dump-hir-features
    PROPERTIES PASS_REGULAR_EXPRESSION "compound-store type=builtin:byte op=Plus")

add_test(NAME nsc.verify-hir CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --verify-hir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
set_tests_properties(nsc.verify-hir PROPERTIES PASS_REGULAR_EXPRESSION "project OOP HIR check: ok")

add_test(NAME nsc.dump-mir CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-mir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
set_tests_properties(nsc.dump-mir PROPERTIES PASS_REGULAR_EXPRESSION "project.oop.mir")

add_test(NAME nsc.verify-mir CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --verify-mir ${NSC_INTEGRATION_DIR}/valid/hir_features.ns)
set_tests_properties(nsc.verify-mir PROPERTIES PASS_REGULAR_EXPRESSION "project OOP MIR check: ok")

add_test(NAME nsc.dump-mir-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-mir ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
set_tests_properties(
    nsc.dump-mir-features
    PROPERTIES PASS_REGULAR_EXPRESSION "raw-element-address type=builtin:int")

add_test(NAME nsc.verify-mir-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --verify-mir ${NSC_INTEGRATION_DIR}/valid/mir_features.ns)
set_tests_properties(nsc.verify-mir-features PROPERTIES PASS_REGULAR_EXPRESSION "project OOP MIR check: ok")

add_test(NAME nsc.dump-cfg CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-cfg ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
set_tests_properties(nsc.dump-cfg PROPERTIES PASS_REGULAR_EXPRESSION "cfg.module")

add_test(NAME nsc.verify-cfg CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --verify-cfg ${NSC_INTEGRATION_DIR}/valid/control_flow.ns)
set_tests_properties(nsc.verify-cfg PROPERTIES PASS_REGULAR_EXPRESSION "CFG verification: ok")

add_test(NAME nsc.dump-cfg-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --dump-cfg ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
set_tests_properties(
    nsc.dump-cfg-features
    PROPERTIES PASS_REGULAR_EXPRESSION "cfg_features[$]3A[$]3A__Select[^@]*while[.]cond[.][0-9]+. preds=[[]bb0, bb[0-9]+")

add_test(NAME nsc.verify-cfg-features CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --verify-cfg ${NSC_INTEGRATION_DIR}/valid/cfg_features.ns)
set_tests_properties(nsc.verify-cfg-features PROPERTIES PASS_REGULAR_EXPRESSION "CFG verification: ok")

add_test(
    NAME nsc.dump-dominance CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-dominance ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
set_tests_properties(nsc.dump-dominance PROPERTIES PASS_REGULAR_EXPRESSION "dominance.module")

add_test(
    NAME nsc.verify-dominance CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-dominance ${NSC_INTEGRATION_DIR}/valid/dominance_features.ns)
set_tests_properties(
    nsc.verify-dominance
    PROPERTIES PASS_REGULAR_EXPRESSION "Dominance verification: ok")

add_test(
    NAME nsc.dump-ssa CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-ssa ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
set_tests_properties(nsc.dump-ssa PROPERTIES PASS_REGULAR_EXPRESSION "ssa_features[$]3A[$]3A__Main phis=[1-9]")

add_test(
    NAME nsc.verify-ssa CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-ssa ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
set_tests_properties(nsc.verify-ssa PROPERTIES PASS_REGULAR_EXPRESSION "SSA verification: ok")

add_test(
    NAME nsc.dump-opt CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-opt ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
set_tests_properties(nsc.dump-opt PROPERTIES PASS_REGULAR_EXPRESSION "optimized.ssa.module")

add_test(
    NAME nsc.verify-opt CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-opt ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
set_tests_properties(nsc.verify-opt PROPERTIES PASS_REGULAR_EXPRESSION "Optimization verification: ok")

add_test(
    NAME nsc.dump-pass-pipeline CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-pass-pipeline ${NSC_INTEGRATION_DIR}/valid/pass_features.ns)
set_tests_properties(nsc.dump-pass-pipeline PROPERTIES PASS_REGULAR_EXPRESSION "pass.pipeline")

add_test(
    NAME nsc.dump-llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.dump-llvm PROPERTIES PASS_REGULAR_EXPRESSION "target triple = \"x86_64-unknown-linux-gnu\"")

add_test(
    NAME nsc.verify-llvm CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-llvm ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns)
set_tests_properties(nsc.verify-llvm PROPERTIES PASS_REGULAR_EXPRESSION "LLVM verification: ok")

add_test(
    NAME nsc.dump-llvm-opt-o2 CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-llvm-opt ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2)
set_tests_properties(nsc.dump-llvm-opt-o2 PROPERTIES PASS_REGULAR_EXPRESSION "ret i32 40")

add_test(
    NAME nsc.dump-llvm-raw-with-o2 CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2)
set_tests_properties(
    nsc.dump-llvm-raw-with-o2
    PROPERTIES PASS_REGULAR_EXPRESSION "call i32 @.__nsc_function_llvm_optimization_features.3A.3A__Square")

add_test(
    NAME nsc.verify-llvm-opt-o3 CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-llvm-opt ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns -O3)
set_tests_properties(
    nsc.verify-llvm-opt-o3
    PROPERTIES PASS_REGULAR_EXPRESSION "LLVM optimization verification: ok")

add_test(
    NAME nsc.dump-llvm-phi CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/ssa_features.ns)
set_tests_properties(nsc.dump-llvm-phi PROPERTIES PASS_REGULAR_EXPRESSION "phi i1")

add_test(
    NAME nsc.verify-llvm-features CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --verify-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns)
set_tests_properties(nsc.verify-llvm-features PROPERTIES PASS_REGULAR_EXPRESSION "LLVM verification: ok")

add_test(
    NAME nsc.dump-llvm-traps CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --dump-llvm ${NSC_INTEGRATION_DIR}/valid/llvm_features.ns)
set_tests_properties(nsc.dump-llvm-traps PROPERTIES PASS_REGULAR_EXPRESSION "__nativesharp_trap")

add_test(
    NAME nsc.emit-exe CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-exe ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns
        -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage19_integration.exe)
set_tests_properties(nsc.emit-exe PROPERTIES PASS_REGULAR_EXPRESSION "PE executable emission: ok")

add_test(
    NAME nsc.emit-exe-o2 CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-exe ${NSC_INTEGRATION_DIR}/valid/llvm_optimization_features.ns -O2
        -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage20_o2.exe)
set_tests_properties(nsc.emit-exe-o2 PROPERTIES PASS_REGULAR_EXPRESSION "optimization: O2")

add_test(
    NAME nsc.invalid.optimization-level CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/valid/full_frontend.ns -O4)
set_tests_properties(nsc.invalid.optimization-level PROPERTIES WILL_FAIL TRUE)

add_test(
    NAME nsc.invalid.unresolved-link CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --emit-exe ${NSC_INTEGRATION_DIR}/invalid/linker_unresolved_symbol.ns
        -o ${CMAKE_CURRENT_BINARY_DIR}/nativesharp_stage19_unresolved.exe)
set_tests_properties(nsc.invalid.unresolved-link PROPERTIES WILL_FAIL TRUE)

add_test(NAME nsc.invalid.unknown CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/invalid/unknown_identifier.ns)
set_tests_properties(nsc.invalid.unknown PROPERTIES WILL_FAIL TRUE)

add_test(NAME nsc.invalid.bounds CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/invalid/bounds.ns)
set_tests_properties(nsc.invalid.bounds PROPERTIES WILL_FAIL TRUE)

add_test(NAME nsc.invalid.bool-condition CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/invalid/bool_condition.ns)
set_tests_properties(nsc.invalid.bool-condition PROPERTIES WILL_FAIL TRUE)

add_test(NAME nsc.invalid.missing-return CONFIGURATIONS Parity COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/invalid/missing_return.ns)
set_tests_properties(nsc.invalid.missing-return PROPERTIES WILL_FAIL TRUE)

add_test(
    NAME nsc.invalid.llvm-reserved-runtime CONFIGURATIONS Parity
    COMMAND "$<TARGET_FILE:nsc>" --check ${NSC_INTEGRATION_DIR}/invalid/llvm_reserved_runtime.ns)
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
    if(TARGET ${snapshot_test})
        target_link_libraries(${snapshot_test} PRIVATE nsc_precompiled)
    endif()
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
    add_test(NAME nsc.binary-current.${_nsc_t} CONFIGURATIONS Parity
             COMMAND ${CMAKE_COMMAND}
                 "-DTEST_BINARY=$<TARGET_FILE:${_nsc_t}>"
                 "-DTEST_INPUTS=${_nsc_inputs}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyTestBinaryCurrent.cmake")
    set_tests_properties(nsc.binary-current.${_nsc_t} PROPERTIES
                         FIXTURES_SETUP nsc_binary_current_${_nsc_t})
    list(APPEND _nsc_guarded ${_nsc_t})
endforeach()

file(READ "${CMAKE_CURRENT_LIST_FILE}" _nsc_cmake_source)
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
# The test executables whose sources were adapted from Windows-target APIs to their Linux counterparts
# (docs/PARITY.md, A13).
add_executable(
    nsc_language_t02_aggregate_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT02AggregateTests.cpp)
target_link_libraries(
    nsc_language_t02_aggregate_tests
    PRIVATE nsc_frontend nsc_compilation nsc_target)
target_compile_features(nsc_language_t02_aggregate_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t02_aggregate_tests)
add_test(NAME nsc.language.t02.aggregates CONFIGURATIONS Parity COMMAND nsc_language_t02_aggregate_tests)
add_executable(
    nsc_language_t02_native_tuple_tests EXCLUDE_FROM_ALL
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
    NAME nsc.language.t02.native-tuples CONFIGURATIONS Parity
    COMMAND nsc_language_t02_native_tuple_tests)
add_executable(
    nsc_language_t30_console_input_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT30ConsoleInputTests.cpp)
target_link_libraries(nsc_language_t30_console_input_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t30_console_input_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t30_console_input_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_language_t30_console_input_tests)
add_test(
    NAME nsc.language.t30.console-input CONFIGURATIONS Parity
    COMMAND nsc_language_t30_console_input_tests)
add_executable(
    nsc_language_t34_long_path_publication_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT34LongPathPublicationTests.cpp)
target_link_libraries(nsc_language_t34_long_path_publication_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t34_long_path_publication_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_language_t34_long_path_publication_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_language_t34_long_path_publication_tests)
add_test(
    NAME nsc.language.t34.long-path-publication CONFIGURATIONS Parity
    COMMAND nsc_language_t34_long_path_publication_tests)
add_executable(
    nsc_language_t10_memory_model_tests EXCLUDE_FROM_ALL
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
add_test(NAME nsc.language.t10.memory-model CONFIGURATIONS Parity COMMAND nsc_language_t10_memory_model_tests)
add_executable(
    nsc_language_t13_abi_tests EXCLUDE_FROM_ALL
    tests/unit/NativeSharpT13AbiTests.cpp)
target_link_libraries(nsc_language_t13_abi_tests PRIVATE nsc_driver)
target_compile_features(nsc_language_t13_abi_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_language_t13_abi_tests)
add_test(NAME nsc.language.t13.abi CONFIGURATIONS Parity COMMAND nsc_language_t13_abi_tests)
add_executable(nsc_compilation_model_tests EXCLUDE_FROM_ALL tests/unit/CompilationModelTests.cpp)
target_link_libraries(nsc_compilation_model_tests PRIVATE nsc_compilation)
target_compile_features(nsc_compilation_model_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_compilation_model_tests)
add_test(NAME nsc.compilation-model CONFIGURATIONS Parity COMMAND nsc_compilation_model_tests)
add_executable(nsc_project_loader_tests EXCLUDE_FROM_ALL tests/unit/ProjectLoaderTests.cpp)
target_link_libraries(nsc_project_loader_tests PRIVATE nsc_compilation)
target_compile_features(nsc_project_loader_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_loader_tests)
add_test(NAME nsc.project-loader CONFIGURATIONS Parity COMMAND nsc_project_loader_tests)
add_executable(nsc_project_graph_tests EXCLUDE_FROM_ALL tests/unit/ProjectGraphTests.cpp)
target_link_libraries(nsc_project_graph_tests PRIVATE nsc_compilation)
target_compile_features(nsc_project_graph_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_graph_tests)
add_test(NAME nsc.project-graph CONFIGURATIONS Parity COMMAND nsc_project_graph_tests)
add_executable(nsc_namespace_function_llvm_tests EXCLUDE_FROM_ALL tests/unit/NamespaceFunctionLlvmTests.cpp)
target_link_libraries(nsc_namespace_function_llvm_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_precompiled)
target_compile_features(nsc_namespace_function_llvm_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_namespace_function_llvm_tests)
add_test(NAME nsc.namespace-function-llvm CONFIGURATIONS Parity COMMAND nsc_namespace_function_llvm_tests)





add_executable(nsc_item370_named_cross_process_sync_tests EXCLUDE_FROM_ALL
    tests/unit/Item370NamedCrossProcessSynchronizationTests.cpp)
target_link_libraries(nsc_item370_named_cross_process_sync_tests PRIVATE nsc_driver nsc_runtime)
target_compile_features(nsc_item370_named_cross_process_sync_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_item370_named_cross_process_sync_tests PRIVATE
    NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_item370_named_cross_process_sync_tests)
add_test(NAME nsc.item370.named-cross-process-sync CONFIGURATIONS Parity
    COMMAND nsc_item370_named_cross_process_sync_tests)
add_executable(nsc_project_oop_lowering_tests EXCLUDE_FROM_ALL tests/unit/ProjectOopLoweringTests.cpp)
target_link_libraries(nsc_project_oop_lowering_tests PRIVATE nsc_linux_backend nsc_linker nsc_llvm nsc_frontend nsc_precompiled nsc_target)
target_compile_features(nsc_project_oop_lowering_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_project_oop_lowering_tests)
add_test(NAME nsc.project-oop-lowering CONFIGURATIONS Parity COMMAND nsc_project_oop_lowering_tests)
add_executable(nsc_stage41_arrays_strings_core_tests EXCLUDE_FROM_ALL tests/unit/Stage41ArraysStringsCoreTests.cpp)
target_link_libraries(nsc_stage41_arrays_strings_core_tests PRIVATE nsc_llvm nsc_frontend nsc_target nsc_runtime nsc_precompiled)
target_compile_features(nsc_stage41_arrays_strings_core_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage41_arrays_strings_core_tests)
add_test(NAME nsc.stage41.arrays-strings-core CONFIGURATIONS Parity COMMAND nsc_stage41_arrays_strings_core_tests)
add_executable(nsc_stage45_native_exception_runtime_tests EXCLUDE_FROM_ALL tests/unit/Stage45NativeExceptionRuntimeTests.cpp)
target_link_libraries(nsc_stage45_native_exception_runtime_tests PRIVATE nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_native_exception_runtime_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_native_exception_runtime_tests)
add_test(NAME nsc.stage45.native-exception-runtime CONFIGURATIONS Parity COMMAND nsc_stage45_native_exception_runtime_tests)
add_executable(nsc_stage45_linker_pe_eh_tests EXCLUDE_FROM_ALL tests/unit/Stage45LinkerPeEhTests.cpp)
target_link_libraries(nsc_stage45_linker_pe_eh_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage45_linker_pe_eh_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage45_linker_pe_eh_tests)
add_test(NAME nsc.stage45.linker-pe-eh CONFIGURATIONS Parity COMMAND nsc_stage45_linker_pe_eh_tests)





add_executable(nsc_stage55x_interop_foundation_tests EXCLUDE_FROM_ALL tests/unit/Stage55XInteropFoundationTests.cpp)
target_link_libraries(nsc_stage55x_interop_foundation_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage55x_interop_foundation_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage55x_interop_foundation_tests)
add_test(NAME nsc.stage55x.interop-foundation CONFIGURATIONS Parity COMMAND nsc_stage55x_interop_foundation_tests)
add_executable(nsc_stage46_native_libraries_tests EXCLUDE_FROM_ALL tests/unit/Stage46NativeLibrariesTests.cpp)
target_link_libraries(nsc_stage46_native_libraries_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage46_native_libraries_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage46_native_libraries_tests PRIVATE
    NSC_TEST_NSC_EXECUTABLE="$<TARGET_FILE:nsc>")
nsc_enable_warnings(nsc_stage46_native_libraries_tests)
add_test(NAME nsc.stage46.native-libraries CONFIGURATIONS Parity COMMAND nsc_stage46_native_libraries_tests)
add_executable(nsc_stage46_1_dll_cross_linker_matrix_tests EXCLUDE_FROM_ALL
    tests/unit/Stage46_1DllCrossLinkerMatrixTests.cpp)
target_link_libraries(nsc_stage46_1_dll_cross_linker_matrix_tests
    PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage46_1_dll_cross_linker_matrix_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_stage46_1_dll_cross_linker_matrix_tests)
add_test(NAME nsc.stage46-1.dll-cross-linker-matrix CONFIGURATIONS Parity
    COMMAND nsc_stage46_1_dll_cross_linker_matrix_tests)
add_executable(nsc_stage47_host_c_abi_tests EXCLUDE_FROM_ALL tests/unit/Stage47HostCAbiTests.cpp)
target_link_libraries(nsc_stage47_host_c_abi_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage47_host_c_abi_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage47_host_c_abi_tests PRIVATE
    NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}"
    NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
nsc_enable_warnings(nsc_stage47_host_c_abi_tests)
add_test(NAME nsc.stage47.host-c-abi CONFIGURATIONS Parity COMMAND nsc_stage47_host_c_abi_tests)
add_executable(nsc_stage48_1_c_header_tests EXCLUDE_FROM_ALL tests/unit/Stage48_1CHeaderGeneratorTests.cpp)
target_link_libraries(nsc_stage48_1_c_header_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_1_c_header_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage48_1_c_header_tests PRIVATE
    NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}"
    NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
nsc_enable_warnings(nsc_stage48_1_c_header_tests)
add_test(NAME nsc.stage48_1.c-header CONFIGURATIONS Parity COMMAND nsc_stage48_1_c_header_tests)
add_executable(nsc_stage48_3_c_host_tests EXCLUDE_FROM_ALL tests/unit/Stage48_3CHostIntegrationTests.cpp)
target_link_libraries(nsc_stage48_3_c_host_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_3_c_host_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage48_3_c_host_tests PRIVATE
    NSC_TEST_CLANG_EXECUTABLE="${NSC_TEST_CLANG_EXECUTABLE}")
nsc_enable_warnings(nsc_stage48_3_c_host_tests)
add_test(NAME nsc.stage48_3.c-host CONFIGURATIONS Parity COMMAND nsc_stage48_3_c_host_tests)
add_executable(nsc_stage48_4_cpp_host_tests EXCLUDE_FROM_ALL tests/unit/Stage48_4CppHostIntegrationTests.cpp)
target_link_libraries(nsc_stage48_4_cpp_host_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage48_4_cpp_host_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage48_4_cpp_host_tests PRIVATE
    NSC_TEST_CLANGXX_EXECUTABLE="${NSC_TEST_CLANGXX_EXECUTABLE}")
nsc_enable_warnings(nsc_stage48_4_cpp_host_tests)
add_test(NAME nsc.stage48_4.cpp-host CONFIGURATIONS Parity COMMAND nsc_stage48_4_cpp_host_tests)
add_executable(nsc_stage54_2_atomics_tests EXCLUDE_FROM_ALL tests/unit/Stage54_2AtomicsTests.cpp)
target_link_libraries(nsc_stage54_2_atomics_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage54_2_atomics_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage54_2_atomics_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
nsc_enable_warnings(nsc_stage54_2_atomics_tests)
add_test(NAME nsc.stage54-2.atomics CONFIGURATIONS Parity COMMAND nsc_stage54_2_atomics_tests)
add_executable(nsc_stage54_3_mutex_tests EXCLUDE_FROM_ALL tests/unit/Stage54_3MutexTests.cpp)
target_link_libraries(nsc_stage54_3_mutex_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage54_3_mutex_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage54_3_mutex_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage54_3_mutex_tests)
add_test(NAME nsc.stage54-3.mutex CONFIGURATIONS Parity COMMAND nsc_stage54_3_mutex_tests)
add_executable(nsc_stage54_4_monitor_tests EXCLUDE_FROM_ALL tests/unit/Stage54_4MonitorTests.cpp)
target_link_libraries(nsc_stage54_4_monitor_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage54_4_monitor_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage54_4_monitor_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage54_4_monitor_tests)
add_test(NAME nsc.stage54-4.monitor CONFIGURATIONS Parity COMMAND nsc_stage54_4_monitor_tests)
add_executable(nsc_stage54_5_sync_primitives_tests EXCLUDE_FROM_ALL tests/unit/Stage54_5SyncPrimitivesTests.cpp)
target_link_libraries(nsc_stage54_5_sync_primitives_tests PRIVATE nsc_driver nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_stage54_5_sync_primitives_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_stage54_5_sync_primitives_tests PRIVATE NSC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}" NSC_LIBRARIES_SOURCE_ROOT="${NSC_SUITE_LIBRARIES_ROOT}")
nsc_enable_warnings(nsc_stage54_5_sync_primitives_tests)
add_test(NAME nsc.stage54-5.sync-primitives CONFIGURATIONS Parity COMMAND nsc_stage54_5_sync_primitives_tests)
add_executable(nsc_llvm_codegen_tests EXCLUDE_FROM_ALL tests/unit/LlvmCodeGenerationTests.cpp)
target_link_libraries(nsc_llvm_codegen_tests PRIVATE nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_llvm_codegen_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_llvm_codegen_tests)
add_test(NAME nsc.llvm-codegen CONFIGURATIONS Parity COMMAND nsc_llvm_codegen_tests)





add_executable(nsc_item400_runtime_abi_contract_tests EXCLUDE_FROM_ALL tests/unit/Item400RuntimeAbiContractTests.cpp)
target_link_libraries(nsc_item400_runtime_abi_contract_tests PRIVATE nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_item400_runtime_abi_contract_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_item400_runtime_abi_contract_tests)
add_test(NAME nsc.item400.runtime-abi-contract CONFIGURATIONS Parity COMMAND nsc_item400_runtime_abi_contract_tests)





add_executable(nsc_windows_linker_tests EXCLUDE_FROM_ALL tests/unit/WindowsLinkerTests.cpp)
target_link_libraries(nsc_windows_linker_tests PRIVATE nsc_linux_backend nsc_linker nsc_runtime nsc_llvm nsc_frontend nsc_target)
target_compile_features(nsc_windows_linker_tests PRIVATE cxx_std_20)
nsc_enable_warnings(nsc_windows_linker_tests)
add_test(NAME nsc.windows-linker CONFIGURATIONS Parity COMMAND nsc_windows_linker_tests)
add_executable(nsc_driver_tests EXCLUDE_FROM_ALL tests/unit/DriverTests.cpp)
target_link_libraries(nsc_driver_tests PRIVATE nsc_driver nsc_frontend nsc_target)
target_compile_features(nsc_driver_tests PRIVATE cxx_std_20)
    target_compile_definitions(nsc_driver_tests PRIVATE
        NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_driver_tests)
add_test(NAME nsc.driver CONFIGURATIONS Parity COMMAND nsc_driver_tests)
add_executable(nsc_artifact_publisher_tests EXCLUDE_FROM_ALL
    tests/unit/ArtifactPublisherTests.cpp)
target_include_directories(nsc_artifact_publisher_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Driver)
target_link_libraries(nsc_artifact_publisher_tests PRIVATE nsc_driver)
target_compile_features(nsc_artifact_publisher_tests PRIVATE cxx_std_20)
target_compile_definitions(nsc_artifact_publisher_tests PRIVATE
    NSC_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
nsc_enable_warnings(nsc_artifact_publisher_tests)
add_test(NAME nsc.artifact-publisher CONFIGURATIONS Parity
    COMMAND nsc_artifact_publisher_tests)
target_compile_options(nsc_language_t02_aggregate_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t02_aggregate_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_language_t02_native_tuple_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t02_native_tuple_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_language_t30_console_input_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t30_console_input_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_language_t34_long_path_publication_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t34_long_path_publication_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_language_t10_memory_model_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t10_memory_model_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_language_t13_abi_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_language_t13_abi_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_compilation_model_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_compilation_model_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_project_loader_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_project_loader_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_project_graph_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_project_graph_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_namespace_function_llvm_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_namespace_function_llvm_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")


target_compile_options(nsc_item370_named_cross_process_sync_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_item370_named_cross_process_sync_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_project_oop_lowering_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_project_oop_lowering_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage41_arrays_strings_core_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage41_arrays_strings_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage45_native_exception_runtime_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage45_native_exception_runtime_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage45_linker_pe_eh_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage45_linker_pe_eh_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")


target_compile_options(nsc_stage55x_interop_foundation_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage55x_interop_foundation_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage46_native_libraries_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage46_native_libraries_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage46_1_dll_cross_linker_matrix_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage46_1_dll_cross_linker_matrix_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage47_host_c_abi_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage47_host_c_abi_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage48_1_c_header_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage48_1_c_header_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage48_3_c_host_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage48_3_c_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage48_4_cpp_host_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage48_4_cpp_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage54_2_atomics_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage54_2_atomics_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage54_3_mutex_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage54_3_mutex_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage54_4_monitor_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage54_4_monitor_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_stage54_5_sync_primitives_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_stage54_5_sync_primitives_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_llvm_codegen_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_llvm_codegen_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")


target_compile_options(nsc_item400_runtime_abi_contract_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_item400_runtime_abi_contract_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")


target_compile_options(nsc_windows_linker_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_windows_linker_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_driver_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_driver_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
target_compile_options(nsc_artifact_publisher_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
target_include_directories(nsc_artifact_publisher_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")




# The suites of the Windows tree that are projects or runners of their own: the component test project of
# tests/compiler-suite, the performance corpus baselines of tests/performance (tools/nsc_performance_baseline.py).
# The conformance contract of tests/conformance (tools/ns_conformance.py) is registered above as
# nsc.language.t00.conformance-harness and nsc.language.t00.conformance-compiler, as on Windows.

# tests/compiler-suite: on Windows a standalone CMake project configured by the builder tool with the selected nsc,
# its generated BuildId.h, NSLink, the LLVM C import library and LLVM-C.dll. On Linux it is a subdirectory of the
# compiler project: the selected nsc is the nsc of this build folder, the identity header is the one this build
# generates, the external linker is the suite linker, and the compiler's static libraries replace LLVM-C (the
# adaptations are marked "Linux (S1-n)" in tests/compiler-suite/CMakeLists.txt). The variables are set inside a
# function so they reach the subdirectory without changing the cache or the rest of this directory.
function(nsc_parity_add_compiler_suite)
    set(NSC_COMPILER_SUITE_NSC_EXECUTABLE "${CMAKE_BINARY_DIR}/bin/nsc")
    set(NSC_COMPILER_SUITE_BUILD_ID_HEADER "${CMAKE_BINARY_DIR}/generated/nativesharp/Basic/BuildId.h")
    set(NSC_NSLINK_EXECUTABLE "${NSC_SUITE_LINKER}")
    get_filename_component(_nsc_parity_clang_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(_nsc_parity_clang_root "${_nsc_parity_clang_bin}" DIRECTORY)
    set(NSC_COMPILER_SUITE_CLANG_ROOT "${_nsc_parity_clang_root}")
    # The test executables are built by the target `pruebas`, like the other suite executables, not by default.
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler-suite"
        "${CMAKE_BINARY_DIR}/compiler-suite" EXCLUDE_FROM_ALL)
    add_dependencies(pruebas
        nsc_component_tests nsc_component_tests_destructive nsc_component_tests_source_extended)
endfunction()
nsc_parity_add_compiler_suite()

# tests/performance: the Windows tree has no CTest test for its corpus baselines; tests/performance/p00/README.md and
# tests/performance/p305/README.md give the commands that are run by hand. The closest faithful equivalent here runs
# those commands with the nsc of this build folder: a run fails when a compilation fails, an artifact is missing or a
# program does not return the exit code of its corpus (the timings are recorded, not asserted). p00 runs its whole
# matrix (O0-O3, the three debug modes, objects and executables) once per job instead of 5 samples plus a warmup;
# p305 runs its README command as written. NSLink is not selected: Linux has no nslink here, executables are linked by
# LLD (tools/nsc_performance_baseline.py, Linux S1-P1..P3).
add_test(NAME nsc.performance.p00-baseline CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/nsc_performance_baseline.py"
        --compiler $<TARGET_FILE:nsc> --llvm-root "${_nsc_suite_llvm_tools}/.."
        --corpus-file "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/p00/corpus.json"
        --output "${CMAKE_BINARY_DIR}/performance/p00" --linkers lld-link --iterations 1 --warmups 0)
set_tests_properties(nsc.performance.p00-baseline PROPERTIES TIMEOUT 3600 RUN_SERIAL TRUE)
add_test(NAME nsc.performance.p305-baseline CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/nsc_performance_baseline.py"
        --compiler $<TARGET_FILE:nsc> --llvm-root "${_nsc_suite_llvm_tools}/.."
        --corpus-file "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/p305/corpus.json"
        --output "${CMAKE_BINARY_DIR}/performance/p305" --levels O0 --debug=-g0 --artifacts exe --linkers lld-link
        --iterations 5 --warmups 1)
set_tests_properties(nsc.performance.p305-baseline PROPERTIES TIMEOUT 3600 RUN_SERIAL TRUE)

# The copied sources call a few C runtime functions by their Windows names; tests/support/LinuxPortability.h gives
# them their Linux meaning and is included first in every test executable.
# tests/support/linux-include holds the Linux stand-ins of Windows C runtime headers they include.
foreach(_nsc_suite_target IN LISTS _nsc_pruebas)
    target_compile_options(${_nsc_suite_target} PRIVATE
        -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/LinuxPortability.h")
    target_include_directories(${_nsc_suite_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/linux-include")
endforeach()

# The language contracts (tests/language) and the bug triage reproducers (tests/bug_triage): each project is built
# as a PIE and statically at O0-O3 and exits with 42 when the compiler is healthy. The Windows tree runs them from its
# builder tool; here each is a CTest test over the stdlib of the linux.stdlib.O0 setup.
foreach(_nsc_suite_group IN ITEMS language bug_triage)
    # The program of a case is the project named after its folder (beside a library project in lib/ or not).
    file(GLOB _nsc_suite_projects "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_nsc_suite_group}/*/*.nsproj"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_nsc_suite_group}/*/app/*.nsproj")
    foreach(_nsc_suite_project IN LISTS _nsc_suite_projects)
        get_filename_component(_nsc_suite_case "${_nsc_suite_project}" NAME_WE)
        if(NOT _nsc_suite_project MATCHES "/${_nsc_suite_case}/(app/)?${_nsc_suite_case}[.]nsproj$")
            continue()
        endif()
        set(_nsc_suite_name "nsc.${_nsc_suite_group}.${_nsc_suite_case}")
        string(REPLACE "_" "-" _nsc_suite_name "${_nsc_suite_name}")
        add_test(NAME "${_nsc_suite_name}" CONFIGURATIONS Parity
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/scripts/real_program.py"
                --nsc $<TARGET_FILE:nsc> --project "${_nsc_suite_project}" --stdlib "${NSC_TEST_WORK_ROOT}/stdlib-O0"
                --work "${NSC_TEST_WORK_ROOT}/suite-${_nsc_suite_group}/${_nsc_suite_case}" --expected-exit 42)
        set_tests_properties("${_nsc_suite_name}" PROPERTIES TIMEOUT 3600 FIXTURES_REQUIRED linux-stdlib-O0)
    endforeach()
endforeach()

# The manifest cases of tests/cases, run by the harness of tests/harness at O0 against the stdlib of the
# linux.stdlib.O0 setup (the Windows tree registers the same command when NSC_TEST_INFRASTRUCTURE_V2 is on).
add_test(NAME nsc.harness.cases-o0 CONFIGURATIONS Parity
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/harness/run_nsc_tests.py"
        --nsc $<TARGET_FILE:nsc> --library-root "${NSC_TEST_WORK_ROOT}/stdlib-O0" --jobs 8
        --work-root "${CMAKE_BINARY_DIR}/harness-work" --results-root "${CMAKE_BINARY_DIR}/harness-results" --all)
set_tests_properties(nsc.harness.cases-o0 PROPERTIES TIMEOUT 7200 FIXTURES_REQUIRED linux-stdlib-O0)

# Work in progress of the port: an extra file of adapted test registrations, included when it is named.
if(NSC_PARITY_RESTORED)
    include("${NSC_PARITY_RESTORED}")
endif()

# The `pruebas` target builds the test executables registered after its list was taken (restored.cmake above).
get_property(_nsc_suite_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_nsc_suite_target IN LISTS _nsc_suite_targets)
    get_target_property(_nsc_suite_type ${_nsc_suite_target} TYPE)
    if(NOT _nsc_suite_type STREQUAL "EXECUTABLE")
        continue()
    endif()
    if(_nsc_suite_target STREQUAL "nsc")
        continue()
    endif()
    if(_nsc_suite_target IN_LIST _nsc_pruebas)
        continue()
    endif()
    add_dependencies(pruebas ${_nsc_suite_target})
endforeach()

# Every test of this file carries the label "parity" (the Linux tests live in tests/, a subdirectory) and reads the
# libraries of the Linux tree of the libraries checkout; the installed NativeSharp.Core that nsc looks for is the one of
# the linux.stdlib.O0 setup, which is also the root of library references (NS_LIB_ROOT, as the Windows tree's harness
# sets it).
get_property(_nsc_suite_tests DIRECTORY PROPERTY TESTS)
foreach(_nsc_suite_test IN LISTS _nsc_suite_tests)
    set_property(TEST "${_nsc_suite_test}" APPEND PROPERTY LABELS parity)
    set_property(TEST "${_nsc_suite_test}" APPEND PROPERTY ENVIRONMENT
        "NSC_LIBRARIES_SOURCE_ROOT=${NSC_SUITE_LIBRARIES_ROOT}"
        "NSC_CORE_LIBRARY_ROOT=${NSC_TEST_WORK_ROOT}/stdlib-O0"
        "NS_LIB_ROOT=${NSC_TEST_WORK_ROOT}/stdlib-O0")
    set_property(TEST "${_nsc_suite_test}" APPEND PROPERTY FIXTURES_REQUIRED linux-stdlib-O0)
    # The isolated Core library that the directed tests read, unless the test names its own.
    get_property(_nsc_suite_environment TEST "${_nsc_suite_test}" PROPERTY ENVIRONMENT)
    if(NOT _nsc_suite_environment MATCHES "NSC_TEST_CORE_BINARY=")
        set_property(TEST "${_nsc_suite_test}" APPEND PROPERTY ENVIRONMENT
            "NSC_TEST_CORE_BINARY=${NSC_TEST_WORK_ROOT}/stdlib-O0/NativeSharpCore.lib")
    endif()
endforeach()

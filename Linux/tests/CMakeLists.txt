# Tests of the Linux compiler, registered with CTest:
#
#   ctest --test-dir <build folder>
#
# - linux.runtime-probe[.dynamic]: the embedded runtime at O0-O3 (linux-runtime/), static and as a PIE.
# - Executables are PIEs by default (L13); the .static variants of the System V probes and of the examples link
#   the same programs statically.
# - linux.stdlib.O0: the five stdlib packages at O0 (setup of the System V probe).
# - linux.sysv-probe: records by value across `extern C` at O0-O3, against the C compiler (sysv/).
# - linux.sysv-simd-probe[.avx], linux.sysv-wide-probe: SIMD values, _Float16 and records with __int128 (sysv-simd/,
#   sysv-wide/).
# - linux.sysv-zmm-asm: 512-bit SIMD values across `extern C`, built at O0-O3 with AVX-512 and compared in the
#   assembly with the C compiler, without running (sysv-zmm/).
# - linux.shared.<scenario>: shared libraries made and used by NativeSharp and C, and dlopen (shared/).
# - linux.library-artifacts: the ELF checks of NativeSharp library artifacts and library references
#   (libraryartifacts/).
# - linux.debug-info: DWARF 5 of a -g program at O0-O3.
# - linux.program.stage51: the largest platform-independent example, PIE and static, O0-O3.
# - linux.faults: stack overflow and invalid access end the program with SIGSEGV (faults/).
# - linux.diagnostic.<case>: the diagnostics nsc reports for a project of diagnostics/, against its expected.txt.
# - linux.examples: NativeSharp.Core and the tutorial examples at O0-O3, against baselines/examples.txt.
# - linux.examples.projects[.static]: the other examples of examples/ (projects and single files) at O0-O3, against
#   baselines/examples-projects.txt; a compiler fixture without Main has its LLVM generated and verified.
# - linux.libraries.O0: every library package at O0 (setup of the regression cases).
# - linux.regression.<case>: each case of baselines/regression-O0.txt at O0; the cases of
#   baselines/regression-expected-failures.txt are expected to fail on Linux; those of baselines/regression-long.txt
#   belong to the Long test configuration and only run with ctest -C Long. Both files say why.
# - linux.libraries.O1-O3: every library package at that level.
# - linux.library-test.<program>.<level>: the Linux test programs of the libraries (Linux/tests of the libraries
#   checkout) at O0-O3.
# - linux.cc1-lto.O2: the cc1 fixtures with ThinLTO against a ThinLTO stdlib.
#
# Every path comes from a cache setting. The examples, the cc1 fixtures and the stage51 program are Linux copies in
# this folder (examples/, cc1/, programs/); the suite reads no file of another compiler tree.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(NSC_TEST_WORK_ROOT "${CMAKE_BINARY_DIR}/linux-tests" CACHE PATH
    "Folder where the Linux tests build and run their programs")
set(NSC_TEST_C_COMPILER "${CMAKE_C_COMPILER}" CACHE FILEPATH
    "C compiler of the runtime and System V probes")
set(NSC_TEST_ARCHIVER "${CMAKE_AR}" CACHE FILEPATH "Archiver of the System V probe")
get_filename_component(_nsc_tests_c_compiler_folder "${NSC_TEST_C_COMPILER}" DIRECTORY)
set(NSC_TEST_OBJDUMP "${_nsc_tests_c_compiler_folder}/llvm-objdump" CACHE FILEPATH
    "Disassembler of the 512-bit System V comparison")
set(NSC_TEST_NM "${_nsc_tests_c_compiler_folder}/llvm-nm" CACHE FILEPATH
    "Symbol lister of the shared library tests")
set(NSC_TEST_DWARFDUMP "${_nsc_tests_c_compiler_folder}/llvm-dwarfdump" CACHE FILEPATH
    "DWARF reader of the debug information test")
set(NSC_TEST_CXX_COMPILER "${_nsc_tests_c_compiler_folder}/clang++" CACHE FILEPATH
    "C++ compiler of the foreign exception test (system C++ standard library)")
set(NSC_TEST_CASE_TIMEOUT "120" CACHE STRING "Run time limit, in seconds, of a regression case")
set(NSC_TEST_LONG_CASE_TIMEOUT "300" CACHE STRING "Run time limit, in seconds, of the long regression cases")
set(NSC_TEST_LONG_CASES "lib-090;lib-097-large;lib-394" CACHE STRING
    "Regression cases that get the long time limit (gigabytes of real data at O0)")
set(NSC_TEST_LONG_LABEL_TIMEOUT "1200" CACHE STRING "Time limit, in seconds, of the tests labelled long")

set(_nsc_tests_scripts "${CMAKE_CURRENT_SOURCE_DIR}/scripts")
set(_nsc_tests_python "${Python3_EXECUTABLE}")
set(_nsc_tests_work "${NSC_TEST_WORK_ROOT}")
set(_nsc_tests_cache "${NSC_TEST_WORK_ROOT}/artifact-cache")

add_test(NAME linux.runtime-probe
    COMMAND ${_nsc_tests_python} "${CMAKE_CURRENT_SOURCE_DIR}/linux-runtime/run_linux_runtime_probe.py"
        $<TARGET_FILE:nsc> "${NSC_TEST_C_COMPILER}" "${_nsc_tests_work}/runtime-probe")
add_test(NAME linux.runtime-probe.dynamic
    COMMAND ${_nsc_tests_python} "${CMAKE_CURRENT_SOURCE_DIR}/linux-runtime/run_linux_runtime_probe.py"
        $<TARGET_FILE:nsc> "${NSC_TEST_C_COMPILER}" "${_nsc_tests_work}/runtime-probe-dynamic" dynamic)
set_tests_properties(linux.runtime-probe linux.runtime-probe.dynamic PROPERTIES TIMEOUT 1800
    LABELS "linux;compiler")

add_test(NAME linux.stdlib.O0
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/stdlib_build.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --output "${_nsc_tests_work}/stdlib-O0" --level O0
        --cache "${_nsc_tests_cache}")
set_tests_properties(linux.stdlib.O0 PROPERTIES TIMEOUT 3600 FIXTURES_SETUP linux-stdlib-O0
    LABELS "linux;libraries")

add_test(NAME linux.sysv-probe
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-probe")
# Executables are PIEs by default (L13); the .static variants link the same programs statically.
add_test(NAME linux.sysv-probe.static
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-probe-static" --nsc-flag=-static)
set_tests_properties(linux.sysv-probe linux.sysv-probe.static PROPERTIES TIMEOUT 3600
    FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler")

# SIMD values (__m128, __m256) and _Float16 or __int128 inside records, against the C compiler. The AVX variant
# builds the program with CpuLevel x86-64-v3 and the C side with -march=x86-64-v3, so it needs a CPU with AVX2.
add_test(NAME linux.sysv-simd-probe
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-simd-probe" --probe "${CMAKE_CURRENT_SOURCE_DIR}/sysv-simd"
        --project SimdProbe.nsproj --source simdprobe.c)
add_test(NAME linux.sysv-simd-probe.avx
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-simd-probe-avx" --probe "${CMAKE_CURRENT_SOURCE_DIR}/sysv-simd"
        --project SimdProbeAvx.nsproj --source simdprobe.c --cflag=-march=x86-64-v3)
add_test(NAME linux.sysv-wide-probe
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-wide-probe" --probe "${CMAKE_CURRENT_SOURCE_DIR}/sysv-wide"
        --project WideProbe.nsproj --source wideprobe.c)
add_test(NAME linux.sysv-wide-probe.static
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/sysv_probe.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/sysv-wide-probe-static" --probe "${CMAKE_CURRENT_SOURCE_DIR}/sysv-wide"
        --project WideProbe.nsproj --source wideprobe.c --nsc-flag=-static)
set_tests_properties(linux.sysv-simd-probe linux.sysv-simd-probe.avx linux.sysv-wide-probe
    linux.sysv-wide-probe.static PROPERTIES
    TIMEOUT 3600 FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler")

# 512-bit SIMD values (__m512, __m512d, __m512i): the host may lack AVX-512, so the program is built and linked
# but not run, and its assembly is compared with the C compiler's: argument registers, stack bytes and results.
add_test(NAME linux.sysv-zmm-asm
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/zmm_compare.py" --nsc $<TARGET_FILE:nsc>
        --cc "${NSC_TEST_C_COMPILER}" --ar "${NSC_TEST_ARCHIVER}" --objdump "${NSC_TEST_OBJDUMP}"
        --stdlib "${_nsc_tests_work}/stdlib-O0" --work "${_nsc_tests_work}/sysv-zmm-asm"
        --probe "${CMAKE_CURRENT_SOURCE_DIR}/sysv-zmm")
set_tests_properties(linux.sysv-zmm-asm PROPERTIES TIMEOUT 3600 FIXTURES_REQUIRED linux-stdlib-O0
    LABELS "linux;compiler;build-only")

# Shared libraries (shared/): a NativeSharp program with a C .so, a C program with a NativeSharp .so, NativeSharp
# with NativeSharp, libraries loaded at run time with dlopen, and a C++ exception crossing NativeSharp frames, at
# O0-O3.
# NativeSharp libraries used by NativeSharp programs through their types and by C programs through their C
# interface, as shared libraries with one runtime per process and as static archives (nslibrary/, L15).
set(NSC_TEST_READELF "${_nsc_tests_c_compiler_folder}/llvm-readelf" CACHE FILEPATH
    "ELF reader of the NativeSharp library tests")
foreach(_nsc_tests_mode IN ITEMS shared static)
    add_test(NAME linux.nslibrary.${_nsc_tests_mode}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/nslibrary.py" --nsc $<TARGET_FILE:nsc>
            --cc "${NSC_TEST_C_COMPILER}" --readelf "${NSC_TEST_READELF}" --stdlib "${_nsc_tests_work}/stdlib-O0"
            --work "${_nsc_tests_work}/nslibrary-${_nsc_tests_mode}" --mode ${_nsc_tests_mode})
    set_tests_properties(linux.nslibrary.${_nsc_tests_mode} PROPERTIES TIMEOUT 3600
        FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;shared")
endforeach()

# The checks of NativeSharp library artifacts: the verifier and a library reference accept an x86-64 ELF shared
# library or archive and reject another machine, another ELF type and an archive member that is not an object
# (libraryartifacts/, L15).
add_test(NAME linux.library-artifacts
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/library_artifacts.py" --nsc $<TARGET_FILE:nsc>
        --stdlib "${_nsc_tests_work}/stdlib-O0" --work "${_nsc_tests_work}/library-artifacts")
set_tests_properties(linux.library-artifacts PROPERTIES TIMEOUT 1800
    FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;shared")

foreach(_nsc_tests_scenario IN ITEMS c-library from-c nativesharp dlopen foreign-exception)
    add_test(NAME linux.shared.${_nsc_tests_scenario}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/shared_libraries.py" --nsc $<TARGET_FILE:nsc>
            --cc "${NSC_TEST_C_COMPILER}" --cxx "${NSC_TEST_CXX_COMPILER}" --nm "${NSC_TEST_NM}"
            --stdlib "${_nsc_tests_work}/stdlib-O0"
            --work "${_nsc_tests_work}/shared-${_nsc_tests_scenario}" --scenario ${_nsc_tests_scenario})
    set_tests_properties(linux.shared.${_nsc_tests_scenario} PROPERTIES TIMEOUT 3600
        FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;shared")
endforeach()

# Debug information: the System V probe built with -g at O0-O3 carries verified DWARF 5 naming its sources.
add_test(NAME linux.debug-info
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/debug_info.py" --nsc $<TARGET_FILE:nsc>
        --dwarfdump "${NSC_TEST_DWARFDUMP}" --stdlib "${_nsc_tests_work}/stdlib-O0"
        --work "${_nsc_tests_work}/debug-info" --project "${CMAKE_CURRENT_SOURCE_DIR}/sysv/SysVProbe.nsproj"
        --source Main.ns --link-lib "${_nsc_tests_work}/sysv-probe/libsysvprobe.a")
set_tests_properties(linux.debug-info PROPERTIES TIMEOUT 3600 DEPENDS linux.sysv-probe
    FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler")

# Hardware faults end the program with SIGSEGV; a stack overflow also writes a message (faults/).
add_test(NAME linux.faults
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/faults.py" --nsc $<TARGET_FILE:nsc>
        --stdlib "${_nsc_tests_work}/stdlib-O0" --work "${_nsc_tests_work}/faults")
set_tests_properties(linux.faults PROPERTIES TIMEOUT 3600 FIXTURES_REQUIRED linux-stdlib-O0
    LABELS "linux;compiler")

# The largest example program that needs no platform library (programs/stage51), built from start to end as a PIE
# and statically at O0-O3.
add_test(NAME linux.program.stage51
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/real_program.py" --nsc $<TARGET_FILE:nsc>
        --project "${CMAKE_CURRENT_SOURCE_DIR}/programs/stage51/Stage51String.nsproj"
        --stdlib "${_nsc_tests_work}/stdlib-O0" --work "${_nsc_tests_work}/program-stage51")
set_tests_properties(linux.program.stage51 PROPERTIES TIMEOUT 3600 FIXTURES_REQUIRED linux-stdlib-O0
    LABELS "linux;compiler")

# long double is rejected with NS3049 wherever it is written as a type: locals, casts, pointers, arrays, members
# and C signatures.
add_test(NAME linux.diagnostic.long-double
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/diagnostic_case.py" --nsc $<TARGET_FILE:nsc>
        --case "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/long-double" --project LongDouble.nsproj
        "--message=it is not supported on Linux: the C long double there is the 80-bit x87 format")
set_tests_properties(linux.diagnostic.long-double PROPERTIES TIMEOUT 600 LABELS "linux;compiler;diagnostic")

# A string literal cast to a pointer is rejected: the cast would reinterpret the string object.
add_test(NAME linux.diagnostic.string-literal-cast
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/diagnostic_case.py" --nsc $<TARGET_FILE:nsc>
        --case "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/string-literal-cast" --project LiteralCast.nsproj
        "--message=a string literal is not cast to a pointer")
set_tests_properties(linux.diagnostic.string-literal-cast PROPERTIES TIMEOUT 600
    LABELS "linux;compiler;diagnostic")

# An out parameter is not reported at the unreachable code after `while (true)`, whatever the loop does with it; a
# reachable exit after a break that leaves it unassigned still is.
add_test(NAME linux.diagnostic.out-loop
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/diagnostic_case.py" --nsc $<TARGET_FILE:nsc>
        --case "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/out-loop" --project OutLoop.nsproj
        "--message=is not assigned on every path that leaves 'Broken'")
set_tests_properties(linux.diagnostic.out-loop PROPERTIES TIMEOUT 600 LABELS "linux;compiler;diagnostic")

# A dynamic array local passed by value to a precompiled method with an unknown escape contract is accepted (it
# hands over its heap block, not the frame slot of the local); the address of a local still is not.
add_test(NAME linux.diagnostic.array-argument-escape
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/diagnostic_case.py" --nsc $<TARGET_FILE:nsc>
        --case "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/array-argument-escape" --project ArrayEscape.nsproj
        --library-reference-root "${_nsc_tests_work}/stdlib-O0"
        "--message=refers to current-frame storage, but parameter 1 has an unknown escape contract")
set_tests_properties(linux.diagnostic.array-argument-escape PROPERTIES TIMEOUT 600
    FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;diagnostic")

# C headers (cheaders/<case>): NativeSharp projects that use C libraries through their headers by the C names, at
# O0-O3, as a PIE and statically (a case with a `dynamic-only` file only as a PIE).
# C++ headers (cppheaders/<case>): a C++ library of the case built with the configured Clang against the system C++
# standard library (Itanium ABI), used by its header at O0-O3, as a PIE and statically.
foreach(_nsc_tests_case IN ITEMS cpplib cppcallback cboundary cppinterface itaniumcalls threadlocal)
    add_test(NAME linux.cppheaders.${_nsc_tests_case}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/cheaders.py" --nsc $<TARGET_FILE:nsc>
            --cc "${NSC_TEST_C_COMPILER}" --stdlib "${_nsc_tests_work}/stdlib-O0" --suite cppheaders
            --work "${_nsc_tests_work}/cppheaders-${_nsc_tests_case}" --case ${_nsc_tests_case})
    set_tests_properties(linux.cppheaders.${_nsc_tests_case} PROPERTIES TIMEOUT 3600
        FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;cppheaders")
endforeach()

foreach(_nsc_tests_case IN ITEMS libc posix ownlib compression crypto database xml regex terminal sysvbits sysvwide
        cboundary)
    add_test(NAME linux.cheaders.${_nsc_tests_case}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/cheaders.py" --nsc $<TARGET_FILE:nsc>
            --cc "${NSC_TEST_C_COMPILER}" --stdlib "${_nsc_tests_work}/stdlib-O0"
            --work "${_nsc_tests_work}/cheaders-${_nsc_tests_case}" --case ${_nsc_tests_case})
    set_tests_properties(linux.cheaders.${_nsc_tests_case} PROPERTIES TIMEOUT 3600
        FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;cheaders")
endforeach()

# The precompiled headers of the C/C++ sessions stay under their size limit, least recently used first.
add_test(NAME linux.cpp-pch.prune
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/cpp_pch_prune.py" --nsc $<TARGET_FILE:nsc>
        --stdlib "${_nsc_tests_work}/stdlib-O0" --work "${_nsc_tests_work}/cpp-pch-prune")
set_tests_properties(linux.cpp-pch.prune PROPERTIES TIMEOUT 1800
    FIXTURES_REQUIRED linux-stdlib-O0 LABELS "linux;compiler;cheaders")

add_test(NAME linux.examples
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/examples_matrix.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --examples "${CMAKE_CURRENT_SOURCE_DIR}/examples"
        --work "${_nsc_tests_work}/examples" --baseline "${CMAKE_CURRENT_SOURCE_DIR}/baselines/examples.txt")
add_test(NAME linux.examples.static
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/examples_matrix.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --examples "${CMAKE_CURRENT_SOURCE_DIR}/examples"
        --work "${_nsc_tests_work}/examples-static" --baseline "${CMAKE_CURRENT_SOURCE_DIR}/baselines/examples.txt"
        --nsc-flag=-static)
set_tests_properties(linux.examples linux.examples.static PROPERTIES TIMEOUT 7200 LABELS "linux;compiler")
add_test(NAME linux.examples.projects
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/examples_projects.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --examples "${CMAKE_CURRENT_SOURCE_DIR}/examples"
        --work "${_nsc_tests_work}/examples-projects"
        --baseline "${CMAKE_CURRENT_SOURCE_DIR}/baselines/examples-projects.txt")
add_test(NAME linux.examples.projects.static
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/examples_projects.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --examples "${CMAKE_CURRENT_SOURCE_DIR}/examples"
        --work "${_nsc_tests_work}/examples-projects-static"
        --baseline "${CMAKE_CURRENT_SOURCE_DIR}/baselines/examples-projects.txt" --nsc-flag=-static)
set_tests_properties(linux.examples.projects linux.examples.projects.static PROPERTIES TIMEOUT 7200
    LABELS "linux;compiler")

add_test(NAME linux.libraries.O0
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/libraries_build.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --output "${_nsc_tests_work}/libraries" --level O0
        --cache "${_nsc_tests_cache}")
# EN: The build script of the libraries checkout names its run log after the second it starts
#     (build-logs/<command>_<date>-<time>.log), so two builds that start together write the same log and one of
#     them loses its error report. The library builds take the lock one at a time; each level also has its own
#     artifact cache (O0 shares it with the regression cases, which run after it).
# ES: El script de build del checkout de bibliotecas nombra su log por el segundo en que arranca, asi que dos builds
#     que arrancan juntos escriben el mismo log y uno pierde su reporte de error. Los builds de bibliotecas toman el
#     candado uno a la vez; cada nivel tiene ademas su propia cache de artefactos.
set_tests_properties(linux.libraries.O0 PROPERTIES TIMEOUT 7200 FIXTURES_SETUP linux-libraries-O0
    RESOURCE_LOCK nativesharp-libraries-build LABELS "linux;libraries")

# Regression cases. A line of regression-O0.txt is the project of a case, relative to Linux/tests/regression of the
# libraries checkout; a line of regression-expected-failures.txt is "<project> <reason>". The test is named after
# the folder of the case.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/baselines/regression-O0.txt" _nsc_tests_cases REGEX "^[^#].*")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/baselines/regression-expected-failures.txt" _nsc_tests_expected
    REGEX "^[^#].*")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/baselines/regression-long.txt" _nsc_tests_long REGEX "^[^#].*")
set(_nsc_tests_long_cases)
foreach(_nsc_tests_line IN LISTS _nsc_tests_long)
    string(REGEX MATCH "^[^ ]+" _nsc_tests_case "${_nsc_tests_line}")
    list(APPEND _nsc_tests_long_cases "${_nsc_tests_case}")
    list(APPEND _nsc_tests_cases "${_nsc_tests_case}")
endforeach()
set(_nsc_tests_expected_cases)
foreach(_nsc_tests_line IN LISTS _nsc_tests_expected)
    string(REGEX MATCH "^[^ ]+" _nsc_tests_case "${_nsc_tests_line}")
    list(APPEND _nsc_tests_expected_cases "${_nsc_tests_case}")
    list(APPEND _nsc_tests_cases "${_nsc_tests_case}")
endforeach()
foreach(_nsc_tests_project IN LISTS _nsc_tests_cases)
    string(REGEX MATCH "^[^/]+" _nsc_tests_case "${_nsc_tests_project}")
    set(_nsc_tests_run_timeout "${NSC_TEST_CASE_TIMEOUT}")
    if(_nsc_tests_case IN_LIST NSC_TEST_LONG_CASES)
        set(_nsc_tests_run_timeout "${NSC_TEST_LONG_CASE_TIMEOUT}")
    endif()
    math(EXPR _nsc_tests_limit "${_nsc_tests_run_timeout} + 900")
    if(_nsc_tests_project IN_LIST _nsc_tests_long_cases)
        set(_nsc_tests_limit "${NSC_TEST_LONG_LABEL_TIMEOUT}")
        math(EXPR _nsc_tests_run_timeout "${NSC_TEST_LONG_LABEL_TIMEOUT} - 60")
    endif()
    set(_nsc_tests_configurations)
    if(_nsc_tests_project IN_LIST _nsc_tests_long_cases)
        set(_nsc_tests_configurations CONFIGURATIONS Long)
    endif()
    add_test(NAME linux.regression.${_nsc_tests_case} ${_nsc_tests_configurations}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/regression_case.py" --nsc $<TARGET_FILE:nsc>
            --project "${NSC_LIBRARIES_SOURCE_ROOT}/Linux/tests/regression/${_nsc_tests_project}"
            --libraries-output "${_nsc_tests_work}/libraries" --work "${_nsc_tests_work}/regression/${_nsc_tests_case}"
            --cache "${_nsc_tests_cache}" --level O0 --run-timeout ${_nsc_tests_run_timeout})
    set_tests_properties(linux.regression.${_nsc_tests_case} PROPERTIES TIMEOUT ${_nsc_tests_limit}
        FIXTURES_REQUIRED linux-libraries-O0 LABELS "linux;regression")
    if(_nsc_tests_project IN_LIST _nsc_tests_long_cases)
        set_tests_properties(linux.regression.${_nsc_tests_case} PROPERTIES LABELS "linux;regression;long")
    endif()
    # The cases with gigabytes of real data run alone: beside the example matrices the machine runs out of memory and
    # the program is killed (exit 137).
    if(_nsc_tests_case IN_LIST NSC_TEST_LONG_CASES)
        set_tests_properties(linux.regression.${_nsc_tests_case} PROPERTIES RUN_SERIAL TRUE)
    endif()
    if(_nsc_tests_project IN_LIST _nsc_tests_expected_cases)
        set_tests_properties(linux.regression.${_nsc_tests_case} PROPERTIES WILL_FAIL TRUE
            LABELS "linux;regression;expected-failure")
    endif()
endforeach()

# Library packages at O1-O3 and the Linux test programs of the libraries (Linux/tests of the libraries checkout,
# one folder per program) at every level.
foreach(_nsc_tests_level IN ITEMS O1 O2 O3)
    add_test(NAME linux.libraries.${_nsc_tests_level}
        COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/libraries_build.py" --nsc $<TARGET_FILE:nsc>
            --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --output "${_nsc_tests_work}/libraries"
            --level ${_nsc_tests_level} --cache "${_nsc_tests_work}/artifact-cache-${_nsc_tests_level}")
    set_tests_properties(linux.libraries.${_nsc_tests_level} PROPERTIES TIMEOUT 7200
        FIXTURES_SETUP linux-libraries-${_nsc_tests_level} RESOURCE_LOCK nativesharp-libraries-build
        LABELS "linux;libraries")
endforeach()
file(GLOB _nsc_tests_programs LIST_DIRECTORIES true "${NSC_LIBRARIES_SOURCE_ROOT}/Linux/tests/*")
foreach(_nsc_tests_program IN LISTS _nsc_tests_programs)
    if(NOT EXISTS "${_nsc_tests_program}/Case.nsproj")
        continue()
    endif()
    get_filename_component(_nsc_tests_name "${_nsc_tests_program}" NAME)
    foreach(_nsc_tests_level IN ITEMS O0 O1 O2 O3)
        add_test(NAME linux.library-test.${_nsc_tests_name}.${_nsc_tests_level}
            COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/library_program.py" --nsc $<TARGET_FILE:nsc>
                --program "${_nsc_tests_program}" --libraries-output "${_nsc_tests_work}/libraries"
                --work "${_nsc_tests_work}/library-tests/${_nsc_tests_name}/${_nsc_tests_level}"
                --cache "${_nsc_tests_cache}" --level ${_nsc_tests_level})
        set_tests_properties(linux.library-test.${_nsc_tests_name}.${_nsc_tests_level} PROPERTIES TIMEOUT 2400
            FIXTURES_REQUIRED linux-libraries-${_nsc_tests_level} LABELS "linux;libraries;library-test")
    endforeach()
endforeach()

# The long tests only exist in the Long test configuration (ctest -C Long). An earlier build folder may hold the
# CTestCustom.cmake that used to filter them; it is removed so it cannot hide them.
file(REMOVE "${CMAKE_BINARY_DIR}/CTestCustom.cmake")

add_test(NAME linux.cc1-lto.O2
    COMMAND ${_nsc_tests_python} "${_nsc_tests_scripts}/cc1_lto.py" --nsc $<TARGET_FILE:nsc>
        --libraries "${NSC_LIBRARIES_SOURCE_ROOT}" --fixtures "${CMAKE_CURRENT_SOURCE_DIR}/cc1/fixtures.txt"
        --work "${_nsc_tests_work}/cc1-lto-O2" --level O2)
set_tests_properties(linux.cc1-lto.O2 PROPERTIES TIMEOUT 7200 LABELS "linux;compiler")

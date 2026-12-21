cmake_minimum_required(VERSION 3.20)
project(sz_cpp_sdk LANGUAGES CXX VERSION 4.5.0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---- Embedding detection ----
# When this project is consumed by a larger build via add_subdirectory() or
# FetchContent (the canonical way to use this source library), tests, examples,
# and ASan default OFF so they do not fight the parent build's own GoogleTest,
# targets, and sanitizer/compile-flag policy. A standalone (top-level) build
# keeps the full dev defaults (tests + examples + ASan ON). All three stay
# overridable with -D. PROJECT_IS_TOP_LEVEL is CMake >= 3.21; fall back to the
# source-dir comparison for 3.20.
if(DEFINED PROJECT_IS_TOP_LEVEL)
    set(SZ_CPP_SDK_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})
elseif(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(SZ_CPP_SDK_TOP_LEVEL ON)
else()
    set(SZ_CPP_SDK_TOP_LEVEL OFF)
endif()

# ---- Options ----
option(SZ_CPP_SDK_BUILD_TESTS
       "Build the sz_cpp_sdk test suite (ON standalone, OFF when embedded)"
       ${SZ_CPP_SDK_TOP_LEVEL})
option(SZ_BUILD_EXAMPLES
       "Build the sz_cpp_sdk example programs (ON standalone, OFF when embedded)"
       ${SZ_CPP_SDK_TOP_LEVEL})
option(SZ_BUILD_SNIPPETS
       "Build the code-snippets/ programs (ON standalone, OFF when embedded)"
       ${SZ_CPP_SDK_TOP_LEVEL})
option(SZ_CPP_SDK_ENABLE_ASAN
       "Build with AddressSanitizer (ON standalone, OFF when embedded)"
       ${SZ_CPP_SDK_TOP_LEVEL})
option(SZ_CPP_SDK_ENABLE_TSAN
       "Build with ThreadSanitizer (requires SZ_CPP_SDK_ENABLE_ASAN=OFF)" OFF)
option(SZ_CPP_SDK_ENABLE_UBSAN
       "Build with UndefinedBehaviorSanitizer (combines with ASan)" OFF)
if(SZ_CPP_SDK_ENABLE_TSAN AND SZ_CPP_SDK_ENABLE_ASAN)
    message(FATAL_ERROR
        "SZ_CPP_SDK_ENABLE_TSAN cannot be combined with SZ_CPP_SDK_ENABLE_ASAN; "
        "configure with -DSZ_CPP_SDK_ENABLE_ASAN=OFF")
endif()
# Linux sanitizer runtimes that intercept dlopen (ASan, TSan) abort on libSz's
# RTLD_DEEPBIND plugin load; tests then preload the sz_no_deepbind shim.
if((SZ_CPP_SDK_ENABLE_ASAN OR SZ_CPP_SDK_ENABLE_TSAN)
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(SZ_NEED_NO_DEEPBIND ON)
else()
    set(SZ_NEED_NO_DEEPBIND OFF)
endif()

# ---- Senzing native install locations (overridable) ----
set(SZ_NATIVE_ROOT "/opt/senzing/er" CACHE PATH "Senzing er install root")
set(SZ_NATIVE_INCLUDE "${SZ_NATIVE_ROOT}/sdk/c"
    CACHE PATH "Senzing native C headers directory")
set(SZ_NATIVE_LIB "${SZ_NATIVE_ROOT}/lib/libSz.so"
    CACHE FILEPATH "Senzing native shared library")
set(SZ_FLAGS_JSON "${SZ_NATIVE_ROOT}/sdk/szflags.json"
    CACHE FILEPATH "Senzing flags JSON")
set(SZ_ERRORS_JSON "${SZ_NATIVE_ROOT}/sdk/szerrors.json"
    CACHE FILEPATH "Senzing errors JSON")

# Runtime paths used by the test fixture to build a local SQLite repository.
# Overridable so the suite runs against any install location (canonical /opt by
# default). The schema SQL ships in the senzingsdk-setup package; the fixture
# applies it with the sqlite3 CLI rather than copying a prebuilt template (which
# lives only in the optional senzingsdk-poc package).
set(SZ_RESOURCE_PATH "${SZ_NATIVE_ROOT}/resources"
    CACHE PATH "Senzing RESOURCEPATH (rules/templates)")
set(SZ_SUPPORT_PATH "/opt/senzing/data"
    CACHE PATH "Senzing SUPPORTPATH (data models)")
set(SZ_CONFIG_PATH "/etc/opt/senzing"
    CACHE PATH "Senzing CONFIGPATH (engine config files)")
set(SZ_SCHEMA_SQL "${SZ_RESOURCE_PATH}/schema/szcore-schema-sqlite-create.sql"
    CACHE FILEPATH "SQLite schema-create SQL shipped with senzingsdk-setup")

if(NOT EXISTS "${SZ_NATIVE_INCLUDE}")
    message(FATAL_ERROR "Senzing native headers not found at ${SZ_NATIVE_INCLUDE}")
endif()
# Senzing >= 4.5.0 is the minimum: SzLogging binds libSzLogging.h (first shipped
# in 4.5.0; the SzLogging_* symbols are exported by libSz itself).
if(NOT EXISTS "${SZ_NATIVE_INCLUDE}/libSzLogging.h")
    message(FATAL_ERROR
        "libSzLogging.h not found in ${SZ_NATIVE_INCLUDE}: this SDK requires "
        "Senzing >= 4.5.0")
endif()
if(NOT EXISTS "${SZ_NATIVE_LIB}")
    message(FATAL_ERROR "Senzing native library not found at ${SZ_NATIVE_LIB}")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# ---- Code generation: SzFlags.hpp from szflags.json ----
set(SZ_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(SZ_FLAGS_HEADER "${SZ_GENERATED_DIR}/include/senzing/sdk/SzFlags.hpp")
file(MAKE_DIRECTORY "${SZ_GENERATED_DIR}/include/senzing/sdk")

add_custom_command(
    OUTPUT "${SZ_FLAGS_HEADER}"
    COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_flags.py"
            "${SZ_FLAGS_JSON}" "${SZ_FLAGS_HEADER}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_flags.py" "${SZ_FLAGS_JSON}"
    COMMENT "Generating SzFlags.hpp from ${SZ_FLAGS_JSON}"
    VERBATIM)

# ---- Code generation: sz_error_map.inc from szerrors.json ----
set(SZ_ERROR_MAP_INC "${SZ_GENERATED_DIR}/src/core/sz_error_map.inc")
file(MAKE_DIRECTORY "${SZ_GENERATED_DIR}/src/core")

add_custom_command(
    OUTPUT "${SZ_ERROR_MAP_INC}"
    COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_errors.py"
            "${SZ_ERRORS_JSON}" "${SZ_ERROR_MAP_INC}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_errors.py" "${SZ_ERRORS_JSON}"
    COMMENT "Generating sz_error_map.inc from ${SZ_ERRORS_JSON}"
    VERBATIM)

add_custom_target(sz_codegen
    DEPENDS "${SZ_FLAGS_HEADER}" "${SZ_ERROR_MAP_INC}")

# ---- Library target ----
add_library(sz_cpp_sdk
    src/core/sz_helpers.cpp
    src/core/SzExceptionMapper.cpp
    src/core/SzCoreProduct.cpp
    src/core/SzCoreConfig.cpp
    src/core/SzCoreConfigManager.cpp
    src/core/SzCoreDiagnostic.cpp
    src/core/SzCoreEngine.cpp
    src/core/SzCoreEnvironment.cpp
    src/core/SzLogging.cpp)

add_dependencies(sz_cpp_sdk sz_codegen)

target_compile_features(sz_cpp_sdk PUBLIC cxx_std_20)
target_compile_options(sz_cpp_sdk PRIVATE -Wall -Wextra -Wpedantic)

target_include_directories(sz_cpp_sdk
    PUBLIC
        # Consumers building from this tree (add_subdirectory/FetchContent) see
        # the source + generated include trees; installed consumers see the
        # installed include dir. The native C headers are a public usage
        # requirement in both cases (public headers transitively pull in
        # SzFlags.hpp only; the native headers are needed by the impl, but
        # exposing them keeps downstream builds that reach into core/ working).
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${SZ_GENERATED_DIR}/include>"   # generated SzFlags.hpp
        "$<INSTALL_INTERFACE:include>"
        "$<BUILD_INTERFACE:${SZ_NATIVE_INCLUDE}>"
        "$<INSTALL_INTERFACE:${SZ_NATIVE_INCLUDE}>"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
        "${SZ_GENERATED_DIR}/src/core")  # generated sz_error_map.inc

target_link_libraries(sz_cpp_sdk PUBLIC "${SZ_NATIVE_LIB}")

if(SZ_CPP_SDK_ENABLE_ASAN)
    target_compile_options(sz_cpp_sdk PUBLIC -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(sz_cpp_sdk PUBLIC -fsanitize=address)
endif()
if(SZ_CPP_SDK_ENABLE_TSAN)
    target_compile_options(sz_cpp_sdk PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(sz_cpp_sdk PUBLIC -fsanitize=thread)
endif()
if(SZ_CPP_SDK_ENABLE_UBSAN)
    # -fno-sanitize-recover: any undefined behavior aborts, so tests fail on it.
    target_compile_options(sz_cpp_sdk PUBLIC -fsanitize=undefined
                           -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    target_link_options(sz_cpp_sdk PUBLIC -fsanitize=undefined)
endif()

add_library(SzCppSdk::sz_cpp_sdk ALIAS sz_cpp_sdk)

# ---- Examples ----
# Small, real, compilable programs mirroring the official Senzing code-snippets.
# They link the SDK (and transitively libSz) and read settings from the
# SENZING_ENGINE_CONFIGURATION_JSON env var at runtime (see examples/README.md).
if(SZ_BUILD_EXAMPLES)
    set(SZ_EXAMPLE_PROGRAMS
        sz_product_info
        sz_register_and_load
        sz_search_records
        sz_get_why_how
        sz_export_report
        # Per-subsystem demos mirroring the C# Senzing.Sdk.Demo project.
        sz_product_demo
        sz_config_demo
        sz_configmanager_demo
        sz_diagnostic_demo
        sz_engine_demo
        # Native logging (SzLogging, Senzing >= 4.5.0).
        sz_logging_demo)
    foreach(example ${SZ_EXAMPLE_PROGRAMS})
        add_executable(${example} "examples/${example}.cpp")
        target_compile_options(${example} PRIVATE -Wall -Wextra -Wpedantic)
        # examples/ is on the include path for the shared sz_example_common.hpp.
        target_include_directories(${example}
            PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/examples")
        target_link_libraries(${example} PRIVATE sz_cpp_sdk)
    endforeach()
endif()

# ---- nlohmann/json (tests and code snippets only) ----
# Vendored as a pinned git submodule (third_party/nlohmann_json, tag v3.11.3,
# MIT) so the build is fully local with no configure-time network fetch. The SDK
# surface stays JSON-model-free; the test harness uses it for
# ValidateJsonDataMap-style exact key-set validation (mirroring the C# suite's
# System.Text.Json usage) and the code snippets use it to read engine responses
# (as the Rust snippets use serde_json). Header-only target
# nlohmann_json::nlohmann_json.
# A parent project that already provides nlohmann_json::nlohmann_json (its own
# FetchContent or find_package) keeps it: adding ours too would be a
# duplicate-target configure error.
if((SZ_CPP_SDK_BUILD_TESTS OR SZ_BUILD_SNIPPETS) AND NOT TARGET nlohmann_json::nlohmann_json)
    set(JSON_BuildTests OFF CACHE INTERNAL "")  # do not build nlohmann's own test suite
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann_json/CMakeLists.txt")
        message(FATAL_ERROR
            "third_party/nlohmann_json is empty -- run: git submodule update --init")
    endif()
    add_subdirectory(third_party/nlohmann_json EXCLUDE_FROM_ALL)
endif()

# ---- Code snippets ----
# Self-contained, single-file programs under code-snippets/<category>/<name>.cpp,
# one per sz-rust-sdk code snippet (same categories and file stems). Each file
# stands alone (the Senzing MCP server serves each one as a scaffold), so they
# share no header. They build to <build>/code-snippets/<category>/<name>.
# With no SENZING_ENGINE_CONFIGURATION_JSON a snippet uses an in-memory
# (internal://) repository, so the CTest entries below need no database.
if(SZ_BUILD_SNIPPETS)
    set(SZ_SNIPPETS
        configuration/init_default_config
        configuration/register_data_sources
        deleting/delete_records
        deleting/delete_via_loop
        error_handling/error_inspection
        error_handling/retry_with_backoff
        information/database_demo
        information/get_license
        information/get_version
        initialization/engine_priming
        initialization/environment_and_hubs
        initialization/lifecycle_patterns
        initialization/purge_repository
        loading/load_records
        loading/load_via_loop
        loading/load_via_loop_threadpool
        logging/log_callback
        redo/load_with_redo_via_loop
        redo/redo_continuous
        redo/redo_continuous_via_futures
        redo/redo_with_info_continuous
        searching/search_records
        searching/search_threadpool
        searching/why_search
        stewardship/force_resolve
        stewardship/force_unresolve)
    find_package(Threads REQUIRED)
    if(SZ_CPP_SDK_BUILD_TESTS)
        enable_testing()
        # The repository settings the CTest runs use: an in-memory repository
        # over this build's Senzing install paths.
        set(SZ_SNIPPET_SETTINGS
            "{\"PIPELINE\":{\"CONFIGPATH\":\"${SZ_CONFIG_PATH}\",\"RESOURCEPATH\":\"${SZ_RESOURCE_PATH}\",\"SUPPORTPATH\":\"${SZ_SUPPORT_PATH}\"},\"SQL\":{\"CONNECTION\":\"internal://na:na@\"}}")
        if(APPLE)
            set(SZ_SNIPPET_LIBPATH "DYLD_LIBRARY_PATH=${SZ_NATIVE_ROOT}/lib")
        elseif(SZ_CPP_SDK_ENABLE_ASAN)
            # Linux + ASan: preload the RTLD_DEEPBIND interposer and the ASan
            # runtime, as for the test binary (rationale in the Tests section).
            execute_process(
                COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libasan.so
                OUTPUT_VARIABLE SZ_SNIPPET_ASAN_RT
                OUTPUT_STRIP_TRAILING_WHITESPACE)
            set(SZ_SNIPPET_LIBPATH
                "LD_PRELOAD=$<TARGET_FILE:sz_no_deepbind>:${SZ_SNIPPET_ASAN_RT}")
        elseif(SZ_CPP_SDK_ENABLE_TSAN)
            # Linux + TSan: the TSan runtime is a normal DT_NEEDED library, so
            # preloading only the interposer puts it ahead of TSan's dlopen.
            set(SZ_SNIPPET_LIBPATH "LD_PRELOAD=$<TARGET_FILE:sz_no_deepbind>")
        else()
            set(SZ_SNIPPET_LIBPATH "LD_LIBRARY_PATH=${SZ_NATIVE_ROOT}/lib")
        endif()
        # Same ASan runtime options the test binary compiles in
        # (test/sz_asan_default_options.cpp).
        set(SZ_SNIPPET_ASAN_OPTIONS
            "ASAN_OPTIONS=alloc_dealloc_mismatch=0:verify_asan_link_order=0")
    endif()
    foreach(snippet ${SZ_SNIPPETS})
        get_filename_component(snippet_dir "${snippet}" DIRECTORY)
        get_filename_component(snippet_name "${snippet}" NAME)
        set(snippet_target "sz_snippet_${snippet_name}")
        add_executable(${snippet_target} "code-snippets/${snippet}.cpp")
        set_target_properties(${snippet_target} PROPERTIES
            OUTPUT_NAME "${snippet_name}"
            RUNTIME_OUTPUT_DIRECTORY
                "${CMAKE_CURRENT_BINARY_DIR}/code-snippets/${snippet_dir}")
        target_compile_options(${snippet_target} PRIVATE -Wall -Wextra -Wpedantic)
        target_link_libraries(${snippet_target} PRIVATE
            sz_cpp_sdk nlohmann_json::nlohmann_json Threads::Threads)
        if(SZ_CPP_SDK_BUILD_TESTS)
            set(snippet_args)
            if(snippet_name STREQUAL "purge_repository")
                set(snippet_args --auto-confirm)
            endif()
            add_test(NAME "snippet.${snippet_dir}.${snippet_name}"
                     COMMAND ${snippet_target} ${snippet_args}
                     WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties("snippet.${snippet_dir}.${snippet_name}"
                PROPERTIES
                    LABELS snippets
                    TIMEOUT 120
                    ENVIRONMENT
                        "SENZING_ENGINE_CONFIGURATION_JSON=${SZ_SNIPPET_SETTINGS};${SZ_SNIPPET_LIBPATH};${SZ_SNIPPET_ASAN_OPTIONS}")
        endif()
    endforeach()
endif()

# ---- Install / export (find_package(SzCppSdk)) ----
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Public headers: the hand-written tree under include/ plus the generated
# SzFlags.hpp from the build's generated include tree.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/senzing"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES "${SZ_FLAGS_HEADER}"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/senzing/sdk")

# Library target + the namespaced export set.
install(TARGETS sz_cpp_sdk
        EXPORT SzCppSdkTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

set(SZ_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/SzCppSdk")

install(EXPORT SzCppSdkTargets
        FILE SzCppSdkTargets.cmake
        NAMESPACE SzCppSdk::
        DESTINATION "${SZ_INSTALL_CMAKEDIR}")

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SzCppSdkConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/SzCppSdkConfig.cmake"
    INSTALL_DESTINATION "${SZ_INSTALL_CMAKEDIR}")

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/SzCppSdkConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion)

install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/SzCppSdkConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/SzCppSdkConfigVersion.cmake"
        DESTINATION "${SZ_INSTALL_CMAKEDIR}")

# ---- Tests ----
if(SZ_CPP_SDK_BUILD_TESTS)
    enable_testing()

    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2)
    # Do not let gtest install or override our compiler options.
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    # dlopen interposer: strips RTLD_DEEPBIND so libSz's SQLite plugin load is
    # compatible with the ASan runtime (see test/sz_no_deepbind.c for the full
    # rationale). Built WITHOUT ASan (plain C, its own target) and preloaded for
    # the test executable only. Only needed when ASan is enabled.
    if(SZ_NEED_NO_DEEPBIND)
        enable_language(C)
        add_library(sz_no_deepbind SHARED test/sz_no_deepbind.c)
        target_link_libraries(sz_no_deepbind PRIVATE ${CMAKE_DL_LIBS})
    endif()

    add_executable(sz_cpp_sdk_tests
        test/SzExceptionTest.cpp
        test/SzEnvironmentDestroyedExceptionTest.cpp
        test/SzRecordTest.cpp
        test/SzFlagsTest.cpp
        test/SzCoreEnvironmentTest.cpp
        test/SzCoreConfigTest.cpp
        test/SzCoreProductTest.cpp
        test/SzCoreConfigManagerTest.cpp
        test/SzCoreDiagnosticTest.cpp
        test/SzCoreEngineBasicsTest.cpp
        test/SzCoreEngineReadTest.cpp
        test/SzCoreEngineWriteTest.cpp
        test/SzCoreEngineWhyTest.cpp
        test/SzCoreEngineHowTest.cpp
        test/SzCoreEngineGraphTest.cpp
        test/SzLoggingTest.cpp
        test/SzLoggingNativeTest.cpp)
    if(SZ_CPP_SDK_ENABLE_ASAN AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(sz_cpp_sdk_tests PRIVATE test/sz_asan_default_options.cpp)
    endif()
    target_compile_options(sz_cpp_sdk_tests PRIVATE -Wall -Wextra -Wpedantic)
    # test/ is on the include path so suites can pull in the shared header-only
    # repository fixture (test/sz_test_repo.hpp).
    # src/core is also visible so SzLoggingNativeTest can drive the internal
    # logging trampoline (src/core/sz_logging_detail.hpp) directly.
    target_include_directories(sz_cpp_sdk_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/test"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
    target_link_libraries(sz_cpp_sdk_tests
        PRIVATE sz_cpp_sdk GTest::gtest GTest::gtest_main
                nlohmann_json::nlohmann_json)

    # The fixture builds a fresh SQLite repo per test by applying the shipped
    # schema SQL with the sqlite3 CLI. Resolve it at configure time.
    find_program(SZ_SQLITE3_EXECUTABLE NAMES sqlite3 REQUIRED)
    target_compile_definitions(sz_cpp_sdk_tests PRIVATE
        SZ_TEST_SQLITE3="${SZ_SQLITE3_EXECUTABLE}"
        SZ_TEST_SCHEMA_SQL="${SZ_SCHEMA_SQL}"
        SZ_TEST_RESOURCE_PATH="${SZ_RESOURCE_PATH}"
        SZ_TEST_SUPPORT_PATH="${SZ_SUPPORT_PATH}"
        SZ_TEST_CONFIG_PATH="${SZ_CONFIG_PATH}"
        # SzFlagsTest validates the generated flags runtime API against the same
        # szflags.json the header was generated from (no hardcoded flag tables).
        SZ_TEST_FLAGS_JSON="${SZ_FLAGS_JSON}")

    include(GoogleTest)
    # ASan options (alloc_dealloc_mismatch=0, verify_asan_link_order=0) are
    # compiled into the test binary by test/sz_asan_default_options.cpp; see that
    # file for why each is needed.
    #
    # The database-backed tests additionally need the RTLD_DEEPBIND interposer:
    # libSz dlopens its SQLite plugin with RTLD_DEEPBIND, which the ASan runtime
    # aborts on unconditionally (no ASAN_OPTIONS toggle exists). We LD_PRELOAD the
    # sz_no_deepbind shim BEFORE the ASan runtime so the shim strips DEEPBIND
    # before ASan's dlopen interceptor checks it; verify_asan_link_order=0 then
    # allows the shim to precede the runtime in the preload list. ASan coverage of
    # our code is unaffected (the shim only edits a flag passed to dlopen).
    #
    # ENVIRONMENT must hold exactly ONE entry: gtest_discover_tests re-splits a
    # multi-entry ENVIRONMENT list into separate arguments, so ctest applies only
    # the first entry and reads the rest as property names (verified: with
    # "LD_LIBRARY_PATH=..;LD_PRELOAD=..;ASAN_OPTIONS=.." only LD_LIBRARY_PATH
    # reached the test, so the DEEPBIND shim was never preloaded). The test binary
    # finds libSz through its RUNPATH, so LD_LIBRARY_PATH is not needed there.
    if(APPLE)
        # macOS (e.g. the Homebrew senzingsdk cask, SZ_NATIVE_ROOT=
        # /opt/homebrew/opt/senzing/er): no RTLD_DEEPBIND, so no interposer is
        # needed under ASan; the loader path variable is DYLD_LIBRARY_PATH.
        set(SZ_TEST_ENV "DYLD_LIBRARY_PATH=${SZ_NATIVE_ROOT}/lib")
    elseif(SZ_CPP_SDK_ENABLE_ASAN)
        # Resolve the compiler's ASan runtime so it can be explicitly preloaded
        # after the interposer.
        execute_process(
            COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libasan.so
            OUTPUT_VARIABLE SZ_ASAN_RT
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        set(SZ_TEST_ENV "LD_PRELOAD=$<TARGET_FILE:sz_no_deepbind>:${SZ_ASAN_RT}")
    elseif(SZ_CPP_SDK_ENABLE_TSAN)
        # TSan's runtime is a normal DT_NEEDED library: preloading only the
        # interposer is enough to strip RTLD_DEEPBIND before TSan's dlopen.
        set(SZ_TEST_ENV "LD_PRELOAD=$<TARGET_FILE:sz_no_deepbind>")
    else()
        set(SZ_TEST_ENV "LD_LIBRARY_PATH=${SZ_NATIVE_ROOT}/lib")
    endif()
    gtest_discover_tests(sz_cpp_sdk_tests
        PROPERTIES ENVIRONMENT "${SZ_TEST_ENV}")
endif()

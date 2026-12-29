cmake_minimum_required(VERSION 3.28)

# The version is the date and time of the source; see cmake/Version.cmake.
include("${CMAKE_CURRENT_LIST_DIR}/cmake/Version.cmake")
fastrules_get_project_version("${CMAKE_CURRENT_LIST_DIR}" FASTRULES_PROJECT_VERSION)
project(fastrules VERSION ${FASTRULES_PROJECT_VERSION} LANGUAGES C CXX)
message(STATUS "FastRules version ${PROJECT_VERSION}")

# CMP0091: MSVC runtime library flags are selected by the MSVC_RUNTIME_LIBRARY target property
# Must be set before any targets are created
cmake_policy(SET CMP0091 NEW)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Compiler warnings - optional, don't fail if not supported
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # GCC/Clang warnings - add only if supported
    include(CheckCXXCompilerFlag)
    foreach(WARNING_FLAG -Wall -Wextra -Wshadow -Wnon-virtual-dtor -Wunused -Woverloaded-virtual)
        string(REPLACE "-" "_" FLAG_VAR "CXX_SUPPORTS_${WARNING_FLAG}")
        check_cxx_compiler_flag(${WARNING_FLAG} ${FLAG_VAR})
        if(${FLAG_VAR})
            add_compile_options(${WARNING_FLAG})
        endif()
    endforeach()
    # Enable address sanitizer in debug builds
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        option(ENABLE_ASAN "Enable Address Sanitizer" OFF)
        if(ENABLE_ASAN)
            add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
            add_link_options(-fsanitize=address)
        endif()
    endif()
elseif(MSVC)
    # MSVC warnings: level 4, warnings on, not fatal (/WX-). Do not add
    # project-wide /wd flags here; fix the code that causes warnings instead.
    add_compile_options(
        /W4
        /WX-
    )
endif()

# Enable solution folders for Visual Studio
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Suppress CMake auto-generated folders
set(CMAKE_SUPPRESS_REGENERATION ON)
set(CMAKE_SKIP_INSTALL_ALL_DEPENDENCY ON)

# Set MSVC runtime library globally before any targets are created
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# Options
# Enable vcpkg manifest mode when vcpkg.json is present
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json")
    set(VCPKG_MANIFEST_MODE ON CACHE BOOL "" FORCE)
    set(VCPKG_APPLOCAL_DEPS OFF)
    message(STATUS "vcpkg manifest mode enabled")
endif()

# Ensure our lua.hpp wrapper is found before any fetched Lua sources.
# PUC-Rio Lua doesn't ship lua.hpp, but LuaBridge3 requires it.
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Define options BEFORE collecting vcpkg features
option(FASTRULES_BUILD_TESTS "Build tests" OFF)
option(FASTRULES_BUILD_EXAMPLES "Build examples" OFF)
option(FASTRULES_BUILD_STRESS_TESTS "Build stress tests" OFF)
option(FASTRULES_BUILD_EXTENSIONS "Build optional persistence extensions" OFF)
option(FASTRULES_BUILD_SHARED "Build as shared library (DLL/SO/Dylib)" OFF)
# LuaBridge3 backend only
set(FASTRULES_LUA_BACKEND "luabridge3" CACHE STRING "Lua binding backend")

# When extensions are enabled, all three are built, unless one is turned off:
# -DFASTRULES_BUILD_XML_EXT=OFF
foreach(_extension JSON XML DB)
    if(NOT FASTRULES_BUILD_EXTENSIONS)
        set(FASTRULES_BUILD_${_extension}_EXT OFF)
    elseif(NOT DEFINED FASTRULES_BUILD_${_extension}_EXT)
        set(FASTRULES_BUILD_${_extension}_EXT ON)
    endif()
endforeach()

# Collect requested vcpkg features based on build options.
# NOTE: VCPKG_MANIFEST_FEATURES must be set as a CMake cache variable (e.g. via
# -DVCPKG_MANIFEST_FEATURES=...) because vcpkg evaluates it before CMakeLists.txt runs.
set(_FASTRULES_VCPKG_FEATURES "")
if(FASTRULES_BUILD_TESTS)
    list(APPEND _FASTRULES_VCPKG_FEATURES "tests")
endif()
if(FASTRULES_BUILD_EXTENSIONS)
    list(APPEND _FASTRULES_VCPKG_FEATURES "json" "xml" "db")    
endif()
if(_FASTRULES_VCPKG_FEATURES)
    message(STATUS "Requested vcpkg manifest features: ${_FASTRULES_VCPKG_FEATURES}")
endif()

# Suppress CTest dashboard targets from all dependencies
#set_property(GLOBAL PROPERTY CTEST_TARGETS_ADDED 1)

# Third-party dependencies: vcpkg provides everything except luabridge3,
# which is header-only and not in the vcpkg registry.
include(FetchContent)

FetchContent_Declare(
    luabridge3
    # A fixed commit (2026-12-03, after 3.0-rc16), so that builds do not change by
    # themselves. As an archive, because git can only fetch a commit with its whole
    # history, which takes minutes.
    URL https://github.com/kunitoki/LuaBridge3/archive/9825b29a6400fa6bc4b5f02b7628a74a6c01ec90.tar.gz
    URL_HASH SHA256=4fe859e2af231d107f46a72625607dc84bf32ff609009c0e6af96ff9f2707ce7
)

# spdlog exports the same config package name from vcpkg and system packages
# (libspdlog-dev), so a single lookup works everywhere.
find_package(spdlog CONFIG REQUIRED)

# NOTE: doctest is deliberately NOT required here. It is only needed when
# FASTRULES_BUILD_TESTS is ON, and is looked up inside that guard further down.
# Requiring it unconditionally meant a plain consumer build - or any CI job that
# had not installed the test dependency - failed at configure time.

# === Lua discovery ===
# Each dependency provider exports Lua under a different package and target
# name, so try them in turn and normalise onto one canonical `lua_static`
# interface target that the rest of this file links against:
#   vcpkg  -> package unofficial-lua, target unofficial::lua::lua
#   others -> package lua,            target lua::lua
#   system -> no config package; use CMake's bundled FindLua module
# Hard-coding the vcpkg name made the project impossible to configure with
# distro packages.
add_library(lua_static INTERFACE)

find_package(unofficial-lua CONFIG QUIET)
if(TARGET unofficial::lua::lua)
    target_link_libraries(lua_static INTERFACE unofficial::lua::lua)
    set(FASTRULES_LUA_PROVIDER "vcpkg (unofficial-lua)")
else()
    find_package(lua CONFIG QUIET)
    if(TARGET lua::lua)
        target_link_libraries(lua_static INTERFACE lua::lua)
        set(FASTRULES_LUA_PROVIDER "lua config package")
    else()
        # Bundled FindLua module: covers liblua5.4-dev, Homebrew, etc.
        find_package(Lua 5.4 MODULE REQUIRED)
        target_include_directories(lua_static INTERFACE ${LUA_INCLUDE_DIR})
        target_link_libraries(lua_static INTERFACE ${LUA_LIBRARIES})
        set(FASTRULES_LUA_PROVIDER "system (FindLua ${LUA_VERSION_STRING})")
    endif()
endif()
message(STATUS "Lua provider: ${FASTRULES_LUA_PROVIDER}")

# Fetch LuaBridge3 (header-only, not available via vcpkg)
FetchContent_MakeAvailable(luabridge3)
if(TARGET luabridge3)
    set_target_properties(luabridge3 PROPERTIES FOLDER "ThirdParty")
endif()
if(TARGET Documentation)
    set_target_properties(Documentation PROPERTIES FOLDER "ThirdParty")
    set_property(TARGET Documentation PROPERTY EXCLUDE_FROM_ALL TRUE)
endif()

# === fastrules library ===
set(FASTRULES_CORE_SOURCES
    src/action_callback.cpp
    src/async_workflow.cpp
    src/lua_engine.cpp
    src/rule.cpp
    src/rule_context.cpp
    src/workflow.cpp
    src/workflow_reloader.cpp
    src/rule_template.cpp
    src/execution_tracer.cpp
    src/parameter_validator.cpp
    src/expression_validator.cpp
    src/rate_limiter.cpp
    src/performance_counters.cpp
    src/aot_compiler.cpp
    src/rule_versioning.cpp
    src/work_stealing_thread_pool.cpp
    src/memory_pool.cpp
    src/input_validator.cpp
    src/timeout_executor.cpp
    src/sandbox.cpp
)

# Backend-specific sources
list(APPEND FASTRULES_CORE_SOURCES src/lua_backend_factory.cpp src/lua_backend_luabridge.cpp)

# C API sources (always included - part of core)
list(APPEND FASTRULES_CORE_SOURCES src/c_api.cpp)

# Collect public headers so they appear in Visual Studio projects
set(FASTRULES_PUBLIC_HEADERS
    include/fastrules/action_callback.hpp
    include/fastrules/aot_compiler.hpp
    include/fastrules/async_workflow.hpp
    include/fastrules/fastrules.h
    include/fastrules/execution_tracer.hpp
    include/fastrules/expression_validator.hpp
    include/fastrules/fastrules.hpp
    include/fastrules/fastrules_export.hpp
    include/fastrules/engine_pool.hpp
    include/fastrules/logger.hpp
    include/fastrules/lua_backend.hpp
    include/fastrules/lua_backend_luabridge.hpp
    include/fastrules/lua_engine.hpp
    include/fastrules/parameter_validator.hpp
    include/fastrules/performance_counters.hpp
    include/fastrules/rate_limiter.hpp
    include/fastrules/rule.hpp
    include/fastrules/rule_context.hpp
    include/fastrules/rule_result.hpp
    include/fastrules/rule_versioning.hpp
    include/fastrules/simple_work_stealing_queue.hpp  # Work-stealing queue
    include/fastrules/aot_compiler.hpp  # AOT compilation
    include/fastrules/memory_pool.hpp  # Memory pooling
    include/fastrules/input_validator.hpp  # Input validation
    include/fastrules/timeout_executor.hpp  # Timeout enforcement
    include/fastrules/sandbox.hpp  # Lua sandboxing
    include/fastrules/streaming_result.hpp
    include/fastrules/type_registry.hpp
    include/fastrules/workflow.hpp
    include/fastrules/workflow_reloader.hpp
    include/fastrules/rule_template.hpp
    include/fastrules/work_stealing_thread_pool.hpp  # Work-stealing thread pool
)

# ============================================================================
# fastrules library
# ============================================================================
if(FASTRULES_BUILD_SHARED)
    add_library(fastrules SHARED ${FASTRULES_CORE_SOURCES})
    target_compile_definitions(fastrules PRIVATE FASTRULES_BUILDING_SHARED)
    set_target_properties(fastrules PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS TRUE  # Export all symbols on Windows
    )
else()
    add_library(fastrules STATIC ${FASTRULES_CORE_SOURCES})
    target_compile_definitions(fastrules PUBLIC FASTRULES_STATIC)
endif()
set_property(TARGET fastrules PROPERTY FOLDER "Core")

# Mark headers as PUBLIC_HEADER for install and source_group
set_target_properties(fastrules PROPERTIES PUBLIC_HEADER "${FASTRULES_PUBLIC_HEADERS}")

# Create a header-only interface target so VS shows headers in the project
add_library(fastrules_headers INTERFACE)
set_property(TARGET fastrules_headers PROPERTY FOLDER "Core")
target_sources(fastrules_headers INTERFACE
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES ${FASTRULES_PUBLIC_HEADERS}
)

# Also add headers to the main library so they appear in VS Solution Explorer
target_sources(fastrules PRIVATE ${FASTRULES_PUBLIC_HEADERS})

# Organize headers in a "Header Files" folder in Visual Studio
source_group("Header Files" FILES ${FASTRULES_PUBLIC_HEADERS})

# Coverage instrumentation for MSVC
if(FASTRULES_BUILD_TESTS AND MSVC)
    target_compile_options(fastrules PRIVATE /Od /Zi)
    target_link_options(fastrules PRIVATE /DEBUG)
endif()

# <fastrules/version.hpp>. Rewritten only when the version changes.
set(FASTRULES_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(cmake/version.hpp.in "${FASTRULES_GENERATED_DIR}/fastrules/version.hpp" @ONLY)

target_include_directories(fastrules
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${FASTRULES_GENERATED_DIR}>"
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# An installed package finds Lua again on the machine that uses it, as
# fastrules::lua (see cmake/fastrules-config.cmake.in).
target_link_libraries(fastrules
    PUBLIC
        "$<BUILD_INTERFACE:lua_static>"
        "$<INSTALL_INTERFACE:fastrules::lua>"
        spdlog::spdlog
)

# The public headers need C++23, so programs that use them do too.
target_compile_features(fastrules PUBLIC cxx_std_23)

# The same name as in an installed package.
add_library(fastrules::fastrules ALIAS fastrules)

# C API is part of the core library; export it when building shared
target_include_directories(fastrules PRIVATE ${luabridge3_SOURCE_DIR}/Source)

target_compile_definitions(fastrules PUBLIC FASTRULES_USE_LUABRIDGE3)

# C API is part of the core library; export symbols with the same rules as the
# rest of the library via fastrules_export.hpp / fastrules.h.

# === Tests ===
if(FASTRULES_BUILD_TESTS)
    enable_testing()

    # Pass CTest integration through to extension subdirectories
    set(FASTRULES_IN_TREE_TESTS ON)


    # doctest: only needed for the test suite, so it is looked up here rather
    # than at top level. Provided by the vcpkg "tests" feature or by
    # a system package (doctest-dev).
    find_package(doctest CONFIG REQUIRED)

    file(GLOB FASTRULES_TEST_SOURCES tests/*.cpp)
    add_executable(fastrules_tests ${FASTRULES_TEST_SOURCES})

    set_property(TARGET fastrules_tests PROPERTY FOLDER "Tests")

    target_link_libraries(fastrules_tests PRIVATE fastrules doctest::doctest)

    # Coverage instrumentation for test target (always enabled with tests on MSVC)
    if(MSVC)
        target_compile_options(fastrules_tests PRIVATE /Od /Zi)
        target_link_options(fastrules_tests PRIVATE /DEBUG)
    endif()

    # Suppress CTest dashboard targets from VS solution
    set_property(GLOBAL PROPERTY CTEST_USE_LAUNCHERS OFF)

    # On Windows, copy runtime DLLs next to test executables so ctest can run
    # them without relying on PATH. Only vcpkg DLLs are copied here; the main
    # fastrules.dll is already next to fastrules_tests in the root output dir.
    if(WIN32)
        # Only copy DLLs matching the current build configuration to avoid
        # mixing Debug/Release runtimes (e.g. soci_sqlite3_4_0.dll has no d-suffix).
        set(_FASTRULES_TEST_DLL_SRC_DIR
            "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
        )

        add_custom_command(TARGET fastrules_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                -D SRC_DIRS="${_FASTRULES_TEST_DLL_SRC_DIR}"
                -D DST_DIR="$<TARGET_FILE_DIR:fastrules_tests>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_test_dlls.cmake"
            COMMENT "Copying runtime DLLs to fastrules_tests output directory"
        )
    endif()

    add_test(NAME fastrules_tests COMMAND fastrules_tests)
    target_compile_definitions(fastrules_tests PRIVATE FASTRULES_CMAKE_VERSION="${PROJECT_VERSION}")
    add_test(NAME version_generation
        COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_version.cmake")

    # === Coverage target (created with tests) ===
    if(MSVC)
        find_program(OpenCppCoverage_EXECUTABLE OpenCppCoverage
            PATHS
                "C:/Program Files/OpenCppCoverage"
                "C:/Program Files (x86)/OpenCppCoverage"
                "$ENV{LOCALAPPDATA}/Programs/OpenCppCoverage"
        )

        if(OpenCppCoverage_EXECUTABLE)
            set(COVERAGE_DIR "${CMAKE_BINARY_DIR}/coverage")
            file(MAKE_DIRECTORY ${COVERAGE_DIR})

            # Generate one runner script per configuration. file(GENERATE) is
            # what expands $<CONFIG> into the real config name; the per-config
            # OUTPUT name avoids the "written multiple times" error on
            # multi-config generators.
            #
            # Coverage notes:
            #  * --modules selects which *loaded* binaries to instrument. Our
            #    libraries (fastrules + extensions) are static, so their code is
            #    linked into the test executables - filtering on the build
            #    directory matches every test .exe ctest launches.
            #  * --cover_children is required because OpenCppCoverage runs ctest,
            #    which spawns the test executables as child processes.
            #  * --sources scopes the *report* to our own source dirs, so any
            #    third-party DLLs under the build tree never show up.
            #  * Paths are emitted with forward slashes and converted to
            #    backslashes inside the script (OpenCppCoverage requires native
            #    Windows separators).
            file(GENERATE
                OUTPUT "${CMAKE_BINARY_DIR}/run_coverage_$<CONFIG>.cmake"
                CONTENT
"# Auto-generated by CMake - runs OpenCppCoverage for the \$<CONFIG> build.
string(REPLACE \"/\" \"\\\\\" _MODULES \"${CMAKE_BINARY_DIR}\")
string(REPLACE \"/\" \"\\\\\" _SRC_INC \"${CMAKE_SOURCE_DIR}/include\")
string(REPLACE \"/\" \"\\\\\" _SRC_SRC \"${CMAKE_SOURCE_DIR}/src\")
string(REPLACE \"/\" \"\\\\\" _SRC_EXT \"${CMAKE_SOURCE_DIR}/extensions\")
string(REPLACE \"/\" \"\\\\\" _OUT_HTML \"${COVERAGE_DIR}/html\")
string(REPLACE \"/\" \"\\\\\" _OUT_COB \"${COVERAGE_DIR}/cobertura.xml\")
string(REPLACE \"/\" \"\\\\\" _WORK \"${CMAKE_BINARY_DIR}\")
string(REPLACE \"/\" \"\\\\\" _OCC \"${OpenCppCoverage_EXECUTABLE}\")

execute_process(
    COMMAND \"\${_OCC}\"
        --modules \"\${_MODULES}\"
        --cover_children
        --sources \"\${_SRC_INC}\"
        --sources \"\${_SRC_SRC}\"
        --sources \"\${_SRC_EXT}\"
        --export_type \"html:\${_OUT_HTML}\"
        --export_type \"cobertura:\${_OUT_COB}\"
        --working_dir \"\${_WORK}\"
        -- ctest -C $<CONFIG> --output-on-failure
    WORKING_DIRECTORY \"\${_WORK}\"
    RESULT_VARIABLE _COV_RESULT
)
if(NOT _COV_RESULT EQUAL 0)
    message(FATAL_ERROR \"OpenCppCoverage failed with exit code \${_COV_RESULT}\")
endif()
")

            add_custom_target(coverage
                COMMAND ${CMAKE_COMMAND} -P "${CMAKE_BINARY_DIR}/run_coverage_$<CONFIG>.cmake"
                WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                COMMENT "Generating code coverage report with OpenCppCoverage..."
                VERBATIM
            )

            # Ensure tests are built before running coverage
            add_dependencies(coverage fastrules_tests)

            # Ensure extension tests are built before running coverage if enabled
            foreach(_extension JSON XML DB)
                if(FASTRULES_BUILD_${_extension}_EXT)
                    string(TOLOWER ${_extension} _extension)
                    add_dependencies(coverage fastrules-${_extension}-tests)
                endif()
            endforeach()

            message(STATUS "Coverage target 'coverage' created")
            message(STATUS "  Run: cmake --build . --target coverage")
        else()
            message(WARNING "OpenCppCoverage not found. Install with: choco install opencppcoverage")
        endif()
    endif()
endif()

# === Stress tests ===
if(FASTRULES_BUILD_STRESS_TESTS)
    set(FASTRULES_IN_TREE_STRESS ON)
    add_subdirectory(stress)
endif()

# === Examples ===
if(FASTRULES_BUILD_EXAMPLES)
    set(FASTRULES_EXAMPLES
        simple_example
        luabridge3_basic_example
        core_only_example
        workflow_bubble_up
        parent_child_example
        multi_object_example
        no_globals_example
        typed_example
        custom_methods_example
        repl_example
        coroutine_example
        aot_compiler_example
        memory_pool_example
        input_validator_example
        timeout_executor_example
        sandbox_example
        debug_context
        macro_example
        console_logging_example
        loop_example
        performance_test
    )

    foreach(example ${FASTRULES_EXAMPLES})
        add_executable(${example} examples/${example}.cpp)
        set_property(TARGET ${example} PROPERTY FOLDER "Examples")
        target_link_libraries(${example} PRIVATE fastrules)
    endforeach()

    # Copy DLL to FFI example directories when building shared library on Windows
    if(FASTRULES_BUILD_SHARED AND WIN32)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/examples/csharp_example")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/examples/python_example")

        add_custom_command(TARGET fastrules POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:fastrules>"
                "${CMAKE_CURRENT_SOURCE_DIR}/examples/csharp_example/"
            COMMENT "Copying fastrules.dll to csharp_example"
        )
        add_custom_command(TARGET fastrules POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:fastrules>"
                "${CMAKE_CURRENT_SOURCE_DIR}/examples/python_example/"
            COMMENT "Copying fastrules.dll to python_example"
        )

        # Custom targets to run C# and Python examples from the IDE
        add_custom_target(csharp_example
            COMMAND dotnet run --project "${CMAKE_CURRENT_SOURCE_DIR}/examples/csharp_example/FastRulesExample.csproj"
            DEPENDS fastrules
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/examples/csharp_example"
            COMMENT "Running C# example"
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/examples/csharp_example/FastRulesExample.cs"
        )
        set_property(TARGET csharp_example PROPERTY FOLDER "Examples")

        add_custom_target(python_example
            COMMAND python "${CMAKE_CURRENT_SOURCE_DIR}/examples/python_example/fastrules_example.py"
            DEPENDS fastrules
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/examples/python_example"
            COMMENT "Running Python example"
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/examples/python_example/fastrules_example.py"
        )
        set_property(TARGET python_example PROPERTY FOLDER "Examples")
    endif()
endif()

# Optional extensions (JSON, XML, DB persistence)
if(FASTRULES_BUILD_EXTENSIONS)
    add_subdirectory(extensions)
endif()


# === Install ===
include(GNUInstallDirs)

# The lua.hpp wrapper gets a folder of its own, so that it never overwrites the
# lua.hpp of a Lua that is installed in the same place.
set(FASTRULES_LUA_HPP_DIR "${CMAKE_INSTALL_INCLUDEDIR}/fastrules/lua")
target_include_directories(fastrules INTERFACE "$<INSTALL_INTERFACE:${FASTRULES_LUA_HPP_DIR}>")
install(FILES include/lua.hpp DESTINATION ${FASTRULES_LUA_HPP_DIR})

# Install the fastrules library
install(TARGETS fastrules
    EXPORT fastrules-targets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fastrules
)

# Install headers
install(DIRECTORY include/fastrules
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES
    include/fastrules.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES
    "${FASTRULES_GENERATED_DIR}/fastrules/version.hpp"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fastrules
)

# Install third-party headers (fetched deps are part of the build)
if(EXISTS ${json_SOURCE_DIR}/single_include/nlohmann)
    install(DIRECTORY 
        ${json_SOURCE_DIR}/single_include/nlohmann
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
endif()

if(EXISTS ${luabridge3_SOURCE_DIR}/Source/LuaBridge)
    install(DIRECTORY
        ${luabridge3_SOURCE_DIR}/Source/LuaBridge
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
endif()

# Create package config files
include(CMakePackageConfigHelpers)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/fastrules-config-version.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fastrules-config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/fastrules-config.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)

# Each extension installs a file of its own, so that using the core does not
# require the dependencies of the extensions.
install(EXPORT fastrules-targets
    NAMESPACE fastrules::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/fastrules-config.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/fastrules-config-version.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fastrules
)

# Builds and runs a program that uses FastRules (tests/package), as other projects do.
if(FASTRULES_BUILD_TESTS)
    set(_FASTRULES_COMPONENTS "")
    foreach(_component json xml db)
        if(TARGET fastrules-${_component})
            list(APPEND _FASTRULES_COMPONENTS ${_component})
        endif()
    endforeach()
    set(_FASTRULES_CONSUMER_OPTIONS
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DCONFIG=$<CONFIG>"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DTOOLCHAIN=${CMAKE_TOOLCHAIN_FILE}"
        "-DVCPKG_DIR=${VCPKG_INSTALLED_DIR}"
        "-DTRIPLET=${VCPKG_TARGET_TRIPLET}"
    )
    add_test(NAME installed_package
        COMMAND ${CMAKE_COMMAND} ${_FASTRULES_CONSUMER_OPTIONS}
            "-DCOMPONENTS=${_FASTRULES_COMPONENTS}"
            "-DDB_BACKEND=${FASTRULES_DB_BACKEND}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_package.cmake")
    add_test(NAME fetchcontent
        COMMAND ${CMAKE_COMMAND} ${_FASTRULES_CONSUMER_OPTIONS}
            "-DCOMPONENTS=${_FASTRULES_COMPONENTS}"
            "-DDB_BACKEND=${FASTRULES_DB_BACKEND}"
            "-DVERSION=${PROJECT_VERSION}"
            "-DLUABRIDGE_DIR=${luabridge3_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_fetchcontent.cmake")
    # It compiles on all cores, which would disturb tests that measure time.
    set_tests_properties(fetchcontent PROPERTIES RUN_SERIAL TRUE)
endif()

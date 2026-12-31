# Installs the FastRules build in BUILD_DIR, moves the result, then builds and runs
# tests/package against it. Run by ctest; see the end of CMakeLists.txt.
cmake_minimum_required(VERSION 3.28)

set(work "${BUILD_DIR}/package_test")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

include("${CMAKE_CURRENT_LIST_DIR}/consumer_options.cmake")

run("${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}" --prefix "${work}/installed")
# A package that only works where it was installed is no use in an archive.
file(RENAME "${work}/installed" "${work}/moved")

list(APPEND options "-DCMAKE_PREFIX_PATH=${work}/moved")
if(WIN32)
    set(ENV{PATH} "${work}/moved/bin;$ENV{PATH}")
endif()

# Two builds, configured at the same time: the core alone, and all components. The output
# of the first one is only shown if it fails; see run_to_file.cmake for why it needs that.
set(configure "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/../package" -G "${GENERATOR}" ${options})
execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DLOG=${work}/core.log" -P "${CMAKE_CURRENT_LIST_DIR}/run_to_file.cmake" --
        ${configure} -B "${work}/core"
    COMMAND ${configure} -B "${work}/build" "-DCOMPONENTS=${COMPONENTS}"
        "-DFASTRULES_DB_BACKEND=${DB_BACKEND}"
    RESULTS_VARIABLE results
)
if(NOT results STREQUAL "0;0")
    message(FATAL_ERROR "Failed to configure (core alone; all components): ${results}")
endif()

# The core alone must not ask for the dependencies of the extensions.
file(STRINGS "${work}/core/CMakeCache.txt" extra REGEX "^(nlohmann_json|pugixml|SOCI|FASTRULES_SOCI_INCLUDE)_DIR")
if(extra)
    message(FATAL_ERROR "The core looked for: ${extra}")
endif()

run("${CMAKE_COMMAND}" --build "${work}/build" --config "${CONFIG}" --target run)

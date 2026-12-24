# Installs the FastRules build in BUILD_DIR, moves the result, then builds and runs
# tests/package against it. Run by ctest; see the end of CMakeLists.txt.
cmake_minimum_required(VERSION 3.28)

set(work "${BUILD_DIR}/package_test")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

function(run)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        list(JOIN ARGV " " command)
        message(FATAL_ERROR "Failed (${result}): ${command}")
    endif()
endfunction()

run("${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}" --prefix "${work}/installed")
# A package that only works where it was installed is no use in an archive.
file(RENAME "${work}/installed" "${work}/moved")

set(options "-DCMAKE_PREFIX_PATH=${work}/moved" "-DCMAKE_BUILD_TYPE=${CONFIG}")
if(PLATFORM)
    list(APPEND options -A "${PLATFORM}")
endif()
if(NOT GENERATOR MATCHES "Visual Studio|Xcode")
    list(APPEND options "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
endif()
if(TOOLCHAIN)
    list(APPEND options "-DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN}")
endif()
if(VCPKG_DIR)
    # Use the libraries that vcpkg has already built for FastRules.
    list(APPEND options -DVCPKG_MANIFEST_MODE=OFF "-DVCPKG_INSTALLED_DIR=${VCPKG_DIR}"
        "-DVCPKG_TARGET_TRIPLET=${TRIPLET}")
    if(WIN32)
        set(ENV{PATH} "${VCPKG_DIR}/${TRIPLET}/bin;$ENV{PATH}")
    endif()
endif()
if(WIN32)
    set(ENV{PATH} "${work}/moved/bin;$ENV{PATH}")
endif()

# Two builds, configured at the same time: the core alone, and all components.
# The first one's output is only shown if it is an error.
set(configure "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/../package" -G "${GENERATOR}" ${options})
execute_process(
    COMMAND ${configure} -B "${work}/core"
    COMMAND ${configure} -B "${work}/build" "-DCOMPONENTS=${COMPONENTS}"
    RESULTS_VARIABLE results
)
if(NOT results STREQUAL "0;0")
    message(FATAL_ERROR "Failed to configure (core alone; all components): ${results}")
endif()

# The core alone must not ask for the dependencies of the extensions.
file(STRINGS "${work}/core/CMakeCache.txt" extra REGEX "^(nlohmann_json|pugixml|SOCI)_DIR")
if(extra)
    message(FATAL_ERROR "The core looked for: ${extra}")
endif()

run("${CMAKE_COMMAND}" --build "${work}/build" --config "${CONFIG}" --target run)

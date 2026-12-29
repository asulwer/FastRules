# Checks cmake/Version.cmake. Run with: cmake -P tests/cmake/test_version.cmake

cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/Version.cmake")

string(RANDOM LENGTH 8 suffix)
if(DEFINED ENV{TEMP})
    file(TO_CMAKE_PATH "$ENV{TEMP}" temp)
else()
    set(temp "/tmp")
endif()
set(work "${temp}/fastrules_version_${suffix}")
file(MAKE_DIRECTORY "${work}")
set(errors 0)

function(expect name actual expected)
    if(NOT actual STREQUAL expected)
        message(SEND_ERROR "${name}: expected ${expected}, but got ${actual}")
    else()
        message(STATUS "${name}: ${actual}")
    endif()
endfunction()

unset(ENV{FASTRULES_VERSION})

# Without git history. 1767312300 is 2026-01-02 00:05 UTC.
set(ENV{SOURCE_DATE_EPOCH} 1767312300)
fastrules_get_project_version("${work}" version)
expect("leading zeros are dropped" "${version}" "1.0.260102.5")
set(ENV{SOURCE_DATE_EPOCH} 1767312000)
fastrules_get_project_version("${work}" version)
expect("midnight" "${version}" "1.0.260102.0")

# 0101 and 1001: only the zeros at the start go.
set(ENV{SOURCE_DATE_EPOCH} 1767315660)
fastrules_get_project_version("${work}" version)
expect("one minute past one" "${version}" "1.0.260102.101")
set(ENV{SOURCE_DATE_EPOCH} 1767348060)
fastrules_get_project_version("${work}" version)
expect("one minute past ten" "${version}" "1.0.260102.1001")
set(ENV{SOURCE_DATE_EPOCH} 1767312000)

# The commit wins over the clock, whatever its time zone.
find_program(GIT git REQUIRED)
function(git)
    execute_process(COMMAND "${GIT}" -c user.name=test -c user.email=test@example.com -c commit.gpgsign=false
            -c core.hooksPath=/dev/null ${ARGN}
        WORKING_DIRECTORY "${work}" OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
endfunction()
git(init)
set(ENV{GIT_COMMITTER_DATE} "2026-12-23T16:44:59-07:00")
git(commit --allow-empty -m test)
fastrules_get_project_version("${work}" version)
expect("time of the commit in UTC" "${version}" "1.0.261223.2344")
expect("SOURCE_DATE_EPOCH is restored" "$ENV{SOURCE_DATE_EPOCH}" "1767312000")

# A copy inside another repository is not that repository.
file(MAKE_DIRECTORY "${work}/vendor/fastrules")
fastrules_get_project_version("${work}/vendor/fastrules" version)
expect("copy inside another repository" "${version}" "1.0.260102.0")

# Explicit versions.
set(ENV{FASTRULES_VERSION} "1.0.270101.1")
fastrules_get_project_version("${work}" version)
expect("environment variable" "${version}" "1.0.270101.1")
set(FASTRULES_VERSION "1.0.280101.2")
fastrules_get_project_version("${work}" version)
expect("CMake variable" "${version}" "1.0.280101.2")
unset(ENV{FASTRULES_VERSION})
foreach(bad "0.2.0" "v1.0.1.1" "1.0.261223.0005")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DFASTRULES_VERSION=${bad}" "-DVERSION_FILE=${CMAKE_CURRENT_LIST_DIR}/../../cmake/Version.cmake"
            -P "${CMAKE_CURRENT_LIST_DIR}/print_version.cmake"
        RESULT_VARIABLE code OUTPUT_QUIET ERROR_QUIET)
    if(code EQUAL 0)
        message(SEND_ERROR "'${bad}' should have been rejected")
    endif()
endforeach()

file(REMOVE_RECURSE "${work}")

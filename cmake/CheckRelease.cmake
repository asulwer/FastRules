# Checks that a release is named exactly like its version, and that the changelogs have a
# heading for it. Used by .github/workflows/release.yml before it builds anything.
#
#   cmake -DTAG=1.0.261231.2110 -P cmake/CheckRelease.cmake
cmake_minimum_required(VERSION 3.28)

if(NOT DEFINED ROOT)
    get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/Version.cmake")
fastrules_get_project_version("${ROOT}" version)

if(NOT TAG STREQUAL version)
    message(FATAL_ERROR "The tag is '${TAG}', but the version of its commit is '${version}'. "
        "Tag the commit that cmake/PrepareRelease.cmake made.")
endif()
foreach(file CHANGELOG.md docs/changelog.md)
    file(READ "${ROOT}/${file}" text)
    string(FIND "${text}" "## [${version}] - " position)
    if(position EQUAL -1)
        message(FATAL_ERROR "${file} has no heading for ${version}")
    endif()
endforeach()
message(STATUS "The release and its version are both ${version}")

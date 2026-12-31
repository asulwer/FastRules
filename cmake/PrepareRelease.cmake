# Prepares a release. Run it in a clean checkout, as the last step of the pull request:
#
#   cmake -P cmake/PrepareRelease.cmake
#
# A release is named exactly like its version, which is the time of its commit. The
# changelogs must contain that name before the commit exists. So this takes the current
# time, writes the headings, and makes the commit with that very time.
#
# Before, describe the release in CHANGELOG.md under "## [Unreleased]", and in
# docs/changelog.md under a heading "## [Next release]" of your own.
# Afterwards, merge the pull request with a merge commit, and tag the commit that this
# made: not the merge, which has a later time.
#
#   -DTRAILER=<text>   lines for the end of the commit message (before -P)
cmake_minimum_required(VERSION 3.28)

if(NOT DEFINED ROOT)
    get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/Version.cmake")
find_program(GIT git REQUIRED)

execute_process(COMMAND "${GIT}" status --porcelain WORKING_DIRECTORY "${ROOT}"
    OUTPUT_VARIABLE changes COMMAND_ERROR_IS_FATAL ANY)
if(NOT changes STREQUAL "")
    message(FATAL_ERROR "Commit your changes first:\n${changes}")
endif()

unset(ENV{SOURCE_DATE_EPOCH})
string(TIMESTAMP now "%s" UTC)
fastrules_get_version_at("${now}" version)
string(TIMESTAMP day "%Y-%m-%d" UTC)

# Turns a heading into that of the release.
function(set_heading file old new)
    file(READ "${ROOT}/${file}" text)
    string(REPLACE "\r\n" "\n" text "${text}")
    string(FIND "${text}" "${old}\n" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "${file} has no heading '${old}'")
    endif()
    string(LENGTH "${old}\n" length)
    math(EXPR after "${position} + ${length}")
    string(SUBSTRING "${text}" ${after} -1 rest)
    if(rest MATCHES "^[\n ]*(## |$)")
        message(FATAL_ERROR "${file} says nothing under '${old}'")
    endif()
    string(SUBSTRING "${text}" 0 ${position} before)
    file(WRITE "${ROOT}/${file}" "${before}${new}\n${rest}")
endfunction()

set_heading(CHANGELOG.md "## [Unreleased]" "## [Unreleased]\n\n## [${version}] - ${day}")
set_heading(docs/changelog.md "## [Next release]" "## [${version}] - ${day}")

set(ENV{GIT_COMMITTER_DATE} "${now} +0000")
set(message "release: ${version}")
if(TRAILER)
    string(APPEND message "\n\n${TRAILER}")
endif()
message(STATUS "Committing ${version}. The hook runs every test first.")
execute_process(
    COMMAND "${GIT}" commit --date "${now} +0000" -m "${message}" CHANGELOG.md docs/changelog.md
    WORKING_DIRECTORY "${ROOT}" RESULT_VARIABLE result
)
if(NOT result EQUAL 0)
    execute_process(COMMAND "${GIT}" checkout HEAD -- CHANGELOG.md docs/changelog.md WORKING_DIRECTORY "${ROOT}")
    message(FATAL_ERROR "The commit failed, so the changelogs are as they were.")
endif()

execute_process(COMMAND "${GIT}" rev-parse HEAD WORKING_DIRECTORY "${ROOT}"
    OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "After the merge:\n  git tag ${version} ${commit}\n  git push origin refs/tags/${version}")

# Tests cmake/PrepareRelease.cmake and CheckRelease.cmake: a release must be named exactly like its version. Works in a small
# repository of its own.
cmake_minimum_required(VERSION 3.28)

find_program(GIT git)
if(NOT GIT)
    message("SKIPPED: git is not installed")
    return()
endif()
unset(ENV{FASTRULES_VERSION})
# The commit hook runs this too: do not touch the commit in progress.
foreach(variable GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_PREFIX)
    unset(ENV{${variable}})
endforeach()

set(repo "${WORK}/release_test")
file(REMOVE_RECURSE "${repo}")
file(MAKE_DIRECTORY "${repo}/docs")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/../../cmake" DESTINATION "${repo}")

function(git)
    execute_process(
        COMMAND "${GIT}" -c user.name=Test -c user.email=test@example.com -c core.autocrlf=false ${ARGV}
        WORKING_DIRECTORY "${repo}" OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "git ${ARGV}: ${output}")
    endif()
    set(output "${output}" PARENT_SCOPE)
endfunction()

function(expect script expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" ${ARGN} -P "${repo}/cmake/${script}Release.cmake"
        WORKING_DIRECTORY "${repo}" OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
    string(REGEX REPLACE "[ \n]+" " " output "${output}")
    if(NOT output MATCHES "${expected}")
        message(FATAL_ERROR "${script} ${ARGN}: expected '${expected}', but got (${result}): ${output}")
    endif()
endfunction()

git(init -q)
git(config user.name Test)
git(config user.email test@example.com)
git(config core.hooksPath "${repo}/no-hooks")
file(WRITE "${repo}/CHANGELOG.md" "# Changelog\n\n## [Unreleased]\n\n## [2026.12.31-3] - 2026-12-31\n\n- Old\n")
file(WRITE "${repo}/docs/changelog.md" "# Changelog\n\n## [2026.12.31-3] - 2026-12-31\n\nOld\n")
git(add -A)
git(commit -q -m "first")

# Nothing to release, or not described everywhere
expect(Prepare "CHANGELOG.md says nothing under")
file(WRITE "${repo}/CHANGELOG.md"
    "# Changelog\n\n## [Unreleased]\n\n### Fixed\n- A [link]; and more\n\n## [2026.12.31-3] - 2026-12-31\n\n- Old\n")
expect(Prepare "Commit your changes first")
git(commit -q -a -m "describe it in one")
expect(Prepare "docs/changelog.md has no heading")
git(checkout -q -- .)
file(WRITE "${repo}/docs/changelog.md"
    "# Changelog\n\n## [Next release]\n\nNew\n\n## [2026.12.31-3] - 2026-12-31\n\nOld\n")
git(commit -q -a -m "describe it in both")

expect(Prepare "After the merge: git tag 1\\.0\\.[0-9]+\\.[0-9]+" "-DTRAILER=Co-Authored-By: Somebody")
git(log -1 --format=%s)
string(REPLACE "release: " "" version "${output}")
git(log -1 --format=%b)
if(NOT output STREQUAL "Co-Authored-By: Somebody")
    message(FATAL_ERROR "The end of the message is '${output}'")
endif()
git(status --porcelain)
if(NOT output STREQUAL "")
    message(FATAL_ERROR "Left behind: ${output}")
endif()
file(READ "${repo}/CHANGELOG.md" text)
if(NOT text MATCHES "## \\[Unreleased\\]\n\n## \\[${version}\\] - 20[0-9-]+\n\n### Fixed\n- A \\[link\\]; and more\n\n## \\[2026")
    message(FATAL_ERROR "CHANGELOG.md is now:\n${text}")
endif()

# The same version comes out, also later and after a merge
expect(Check "The release and its version are both ${version}" "-DTAG=${version}")
expect(Check "but the version of its commit is '${version}'" -DTAG=2026.12.31-4)
expect(Check "but the version of its commit is '${version}'" -DTAG=1.0.260101.1)
git(tag "${version}")
set(ENV{GIT_COMMITTER_DATE} "2030-01-01T00:00:00Z")
git(commit -q --allow-empty -m "a later one")
expect(Check "but the version of its commit is '1\\.0\\.300101\\.0'" "-DTAG=${version}")
git(checkout -q "${version}")
expect(Check "are both ${version}" "-DTAG=${version}")

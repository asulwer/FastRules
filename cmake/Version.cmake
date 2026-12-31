# Works out the version of FastRules, in the same format as RoslynRules:
#
#   1.0.<yyMMdd>.<HHmm>   for example 1.0.261223.2344
#
# The date and time (UTC) are those of the checked-out commit, so the same source
# always has the same version, wherever and whenever it is built. This is the only
# place that decides the version: CMake, the C++ macros and the C API all use it.
#
# In order:
#   1. FASTRULES_VERSION, as a CMake or environment variable
#   2. the time of the current commit
#   3. SOURCE_DATE_EPOCH if set, else the current time (source without git history)

# The version of a time in seconds since 1970. Without one, that of SOURCE_DATE_EPOCH if
# set, else of now.
function(fastrules_get_version_at epoch result)
    # string(TIMESTAMP) formats SOURCE_DATE_EPOCH instead of the current time if set.
    set(previous_epoch "$ENV{SOURCE_DATE_EPOCH}")
    if(epoch MATCHES "^[0-9]+$")
        set(ENV{SOURCE_DATE_EPOCH} "${epoch}")
    endif()
    string(TIMESTAMP date "%y%m%d" UTC)
    string(TIMESTAMP time "%H%M" UTC)
    if(previous_epoch STREQUAL "")
        unset(ENV{SOURCE_DATE_EPOCH})
    else()
        set(ENV{SOURCE_DATE_EPOCH} "${previous_epoch}")
    endif()

    # 0005 becomes 5: a version number has no leading zeros.
    # Not REGEX REPLACE: it applies ^ again after each match, which made 0101 into 11.
    string(REGEX MATCH "[1-9][0-9]*$|0$" time "${time}")
    set(${result} "1.0.${date}.${time}" PARENT_SCOPE)
endfunction()

function(fastrules_get_project_version source_dir result)
    set(version "${FASTRULES_VERSION}")
    if(NOT version)
        set(version "$ENV{FASTRULES_VERSION}")
    endif()
    if(version)
        set(number "(0|[1-9][0-9]*)")
        if(NOT version MATCHES "^${number}\\.${number}\\.${number}\\.${number}$")
            message(FATAL_ERROR "FASTRULES_VERSION must look like 1.0.261223.2344, but is '${version}'")
        endif()
        set(${result} "${version}" PARENT_SCOPE)
        return()
    endif()

    set(epoch "")
    find_program(FASTRULES_GIT git)
    mark_as_advanced(FASTRULES_GIT)
    if(FASTRULES_GIT)
        # The prefix is empty only at the top of a repository. A copy inside another
        # project's repository must not take that project's commit.
        execute_process(COMMAND "${FASTRULES_GIT}" rev-parse --show-prefix
            WORKING_DIRECTORY "${source_dir}"
            OUTPUT_VARIABLE prefix ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE failed)
        if(NOT failed AND prefix STREQUAL "")
            execute_process(COMMAND "${FASTRULES_GIT}" log -1 --format=%ct
                WORKING_DIRECTORY "${source_dir}"
                OUTPUT_VARIABLE epoch ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
    endif()

    fastrules_get_version_at("${epoch}" version)
    set(${result} "${version}" PARENT_SCOPE)
endfunction()

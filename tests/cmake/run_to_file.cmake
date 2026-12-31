# Runs a command with its output in a file:
#   cmake -DLOG=<file> -P run_to_file.cmake -- <command> [arguments...]
#
# For commands that run at the same time. execute_process() connects the output of each to
# the input of the next, which does not read it. When the next one ends first, writing to
# it stops the first with SIGPIPE.
cmake_minimum_required(VERSION 3.28)

set(command "")
set(is_command FALSE)
math(EXPR last "${CMAKE_ARGC} - 1")
foreach(i RANGE ${last})
    if(is_command)
        string(REPLACE ";" "\\;" argument "${CMAKE_ARGV${i}}")
        list(APPEND command "${argument}")
    elseif("${CMAKE_ARGV${i}}" STREQUAL "--")
        set(is_command TRUE)
    endif()
endforeach()

execute_process(COMMAND ${command} OUTPUT_FILE "${LOG}" ERROR_FILE "${LOG}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    file(READ "${LOG}" output)
    message("${output}")
    message(FATAL_ERROR "Failed (${result})")
endif()

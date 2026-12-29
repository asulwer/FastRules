# Runs the database tests against PostgreSQL. Run by ctest.
#
# With the environment variable FASTRULES_TEST_POSTGRESQL, a connection string, it uses
# that server. Each test works in a schema of its own and removes it afterwards.
# Otherwise it starts a temporary server from the PostgreSQL programs on this computer.
cmake_minimum_required(VERSION 3.28)

if(NOT "$ENV{FASTRULES_TEST_POSTGRESQL}" STREQUAL "")
    execute_process(COMMAND "${TESTS}" COMMAND_ERROR_IS_FATAL ANY)
    return()
endif()

file(GLOB places "$ENV{ProgramFiles}/PostgreSQL/*/bin" /usr/lib/postgresql/*/bin /opt/homebrew/opt/postgresql*/bin)
find_program(INITDB initdb PATHS ${places})
if(NOT INITDB)
    message("SKIPPED: PostgreSQL is not installed")
    return()
endif()
cmake_path(GET INITDB PARENT_PATH bin)

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
# No password: only this computer can connect, and only while the tests run.
execute_process(
    COMMAND "${INITDB}" -D "${WORK}/data" -U fastrules -A trust -E UTF8 --no-locale --no-sync
    OUTPUT_FILE "${WORK}/initdb.log" ERROR_FILE "${WORK}/initdb.log" COMMAND_ERROR_IS_FATAL ANY
)
string(RANDOM LENGTH 4 ALPHABET 0123456789 number)
math(EXPR port "50000 + ${number}")
# Files, not pipes: the server would keep a pipe open and CMake would wait for it.
execute_process(
    COMMAND "${bin}/pg_ctl" start -w -D "${WORK}/data" -l "${WORK}/server.log"
        -o "-p ${port} -c listen_addresses=127.0.0.1 -c unix_socket_directories= -c fsync=off"
    OUTPUT_FILE "${WORK}/start.log" ERROR_FILE "${WORK}/start.log" COMMAND_ERROR_IS_FATAL ANY
)
set(ENV{FASTRULES_TEST_POSTGRESQL} "host=127.0.0.1 port=${port} dbname=postgres user=fastrules")
execute_process(COMMAND "${TESTS}" RESULT_VARIABLE result)
execute_process(COMMAND "${bin}/pg_ctl" stop -w -m immediate -D "${WORK}/data"
    OUTPUT_FILE "${WORK}/stop.log" ERROR_FILE "${WORK}/stop.log")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The tests failed (${result}). Server log: ${WORK}/server.log")
endif()

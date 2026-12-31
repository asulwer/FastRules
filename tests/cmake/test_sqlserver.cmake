# Runs the database tests against SQL Server. Run by ctest.
#
# With the environment variable FASTRULES_TEST_SQLSERVER, an ODBC connection string, it
# uses that server. The tests empty the database, so its name must start with
# fastrules_test. Otherwise it creates an instance of LocalDB, if that is installed, and
# removes it afterwards.
cmake_minimum_required(VERSION 3.28)

if(NOT "$ENV{FASTRULES_TEST_SQLSERVER}" STREQUAL "")
    execute_process(COMMAND "${TESTS}" COMMAND_ERROR_IS_FATAL ANY)
    return()
endif()

file(GLOB places "$ENV{ProgramFiles}/Microsoft SQL Server/*/Tools/Binn")
find_program(SQLLOCALDB SqlLocalDB PATHS ${places})
# Newest first
find_program(SQLCMD sqlcmd PATHS "$ENV{ProgramFiles}/Microsoft SQL Server/Client SDK/ODBC/170/Tools/Binn" ${places})
set(driver "")
foreach(version 18 17)
    if(NOT driver AND EXISTS "$ENV{SystemRoot}/System32/msodbcsql${version}.dll")
        set(driver "ODBC Driver ${version} for SQL Server")
    endif()
endforeach()
if(NOT SQLLOCALDB OR NOT SQLCMD OR NOT driver)
    message("SKIPPED: SQL Server LocalDB, sqlcmd or its ODBC driver is not installed")
    return()
endif()

# A name of its own, so that two builds can test at the same time.
string(RANDOM LENGTH 6 ALPHABET 0123456789 number)
set(instance "fastrules_test_${number}")
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
execute_process(COMMAND "${SQLLOCALDB}" create ${instance} -s
    OUTPUT_FILE "${WORK}/create.log" ERROR_FILE "${WORK}/create.log" RESULT_VARIABLE result)
if(result EQUAL 0)
    file(TO_NATIVE_PATH "${WORK}/fastrules_test.mdf" file)
    execute_process(
        COMMAND "${SQLCMD}" -b -S "(localdb)\\${instance}" -Q
            "CREATE DATABASE fastrules_test ON (NAME = fastrules_test, FILENAME = '${file}'); ALTER DATABASE fastrules_test SET ALLOW_SNAPSHOT_ISOLATION ON"
        OUTPUT_FILE "${WORK}/database.log" ERROR_FILE "${WORK}/database.log" RESULT_VARIABLE result
    )
endif()
if(result EQUAL 0)
    set(ENV{FASTRULES_TEST_SQLSERVER}
        "Driver={${driver}};Server=(localdb)\\${instance};Database=fastrules_test;Trusted_Connection=yes;Encrypt=no")
    execute_process(COMMAND "${TESTS}" RESULT_VARIABLE result)
endif()
execute_process(COMMAND "${SQLLOCALDB}" stop ${instance} -k OUTPUT_QUIET ERROR_QUIET)
execute_process(COMMAND "${SQLLOCALDB}" delete ${instance} OUTPUT_QUIET ERROR_QUIET)
file(REMOVE_RECURSE "$ENV{LOCALAPPDATA}/Microsoft/Microsoft SQL Server Local DB/Instances/${instance}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "The tests failed (${result}). Logs: ${WORK}")
endif()

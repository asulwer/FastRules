# Builds and runs tests/package with FastRules from FetchContent, as part of that
# project's own build. Run by ctest; see the end of CMakeLists.txt.
cmake_minimum_required(VERSION 3.28)

include("${CMAKE_CURRENT_LIST_DIR}/consumer_options.cmake")

# Kept between runs, because this compiles FastRules a second time.
set(work "${BUILD_DIR}/fetchcontent_test")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/../package" -B "${work}" -G "${GENERATOR}" ${options}
        "-DFASTRULES_SOURCE=${CMAKE_CURRENT_LIST_DIR}/../.."
        "-DFASTRULES_VERSION=${VERSION}"
        "-DFETCHCONTENT_SOURCE_DIR_LUABRIDGE3=${LUABRIDGE_DIR}"
        "-DCOMPONENTS=${COMPONENTS}"
        "-DFASTRULES_DB_BACKEND=${DB_BACKEND}"
    COMMAND_ERROR_IS_FATAL ANY
)
run("${CMAKE_COMMAND}" --build "${work}" --config "${CONFIG}" --parallel --target run)

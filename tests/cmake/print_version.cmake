# Prints the version that Version.cmake works out; used by test_version.cmake.
include("${VERSION_FILE}")
fastrules_get_project_version("${CMAKE_CURRENT_LIST_DIR}" version)
message(STATUS "${version}")

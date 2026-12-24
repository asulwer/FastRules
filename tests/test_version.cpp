/**
 * @file test_version.cpp
 * @brief The macros and the C API report the version that CMake worked out
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/fastrules.h>
#include <string>

TEST_CASE("Every version number is the same") {
    CHECK(std::string(FASTRULES_VERSION) == FASTRULES_CMAKE_VERSION);
    CHECK(std::string(fastrules_get_version()) == FASTRULES_VERSION);
    CHECK(std::to_string(FASTRULES_VERSION_MAJOR) + "." + std::to_string(FASTRULES_VERSION_MINOR) + "."
              + std::to_string(FASTRULES_VERSION_PATCH) + "." + std::to_string(FASTRULES_VERSION_BUILD)
          == FASTRULES_VERSION);
}

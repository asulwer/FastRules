// test_helpers.hpp
// Common test utilities for FastRules test suite.

#pragma once

#include <fastrules/lua_engine.hpp>
#include <filesystem>
#include <memory>
#include <spdlog/logger.h>
#include <string_view>
#include <system_error>

// Forward declaration from test_main.cpp
std::shared_ptr<spdlog::logger> getTestLogger();

namespace fastrules {

// Helper: create a LuaEngine with test logging configured.
// Use this instead of raw LuaEngine() in tests to get debug output.
inline LuaEngine makeTestEngine() {
    LuaEngine engine;
    engine.setLogger(getTestLogger());
    return engine;
}

// Scratch directory for tests that write to disk (e.g. the AOT bytecode cache).
//
// Tests must NOT pass a bare relative path to anything that creates
// directories: a relative path resolves against the process working directory,
// so running the test binary from the repository root littered it with
// test_cache/, test_concurrent_0/ and friends. Rooting them under the system
// temp directory keeps the working tree clean wherever the tests are run from.
inline std::filesystem::path testScratchDir(std::string_view name) {
    return std::filesystem::temp_directory_path() / "fastrules-tests" / name;
}

// RAII scratch directory: removes itself on construction and destruction, so
// each test starts from a clean slate and leaves nothing behind.
class ScopedScratchDir {
  public:
    explicit ScopedScratchDir(std::string_view name) : path_(testScratchDir(name)) {
        remove();
    }
    ~ScopedScratchDir() {
        remove();
    }

    ScopedScratchDir(const ScopedScratchDir&) = delete;
    ScopedScratchDir& operator=(const ScopedScratchDir&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return path_;
    }

  private:
    void remove() const noexcept {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    std::filesystem::path path_;
};

} // namespace fastrules

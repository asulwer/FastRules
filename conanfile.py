import os
import subprocess
from datetime import datetime, timezone

from conan import ConanFile
from conan.tools.cmake import CMakeToolchain, CMake, cmake_layout, CMakeDeps
from conan.tools.files import copy


def source_version(folder):
    """The version of the source, by the same rules as cmake/Version.cmake."""
    version = os.environ.get("FASTRULES_VERSION")
    if version:
        return version
    try:
        output = subprocess.run(["git", "log", "-1", "--format=%ct"], cwd=folder, check=True,
                                capture_output=True, text=True).stdout
        time = datetime.fromtimestamp(int(output), timezone.utc)
    except (OSError, ValueError, subprocess.CalledProcessError):
        time = datetime.now(timezone.utc)
    return f"1.0.{time:%y%m%d}.{int(time.strftime('%H%M'))}"


class FastRulesConan(ConanFile):
    name = "fastrules"
    license = "MIT"
    url = "https://github.com/asulwer/fastrules"
    description = "High-performance C++23 business rules engine with Lua expressions"
    topics = ("rules-engine", "lua", "cpp23", "business-logic")

    # Binary configuration
    settings = "os", "compiler", "build_type", "arch"
    options = {
        "shared": [True, False],
        "fPIC": [True, False],
        "with_json": [True, False],
        "with_xml": [True, False],
        "with_db": [True, False],
        "with_tests": [True, False],
        "use_luajit": [True, False],
    }
    default_options = {
        "shared": False,
        "fPIC": True,
        "with_json": False,
        "with_xml": False,
        "with_db": False,
        "with_tests": False,
        "use_luajit": False,
    }

    # Sources are located in the same place as this recipe, copy sources to the build directory
    exports_sources = "CMakeLists.txt", "src/*", "include/*", "extensions/*", "tests/*", "examples/*", "cmake/*", "scripts/*"

    def set_version(self):
        # Kept if given on the command line: conan create . --version=1.0.261223.2344
        self.version = self.version or source_version(self.recipe_folder)

    def config_options(self):
        if self.settings.os == "Windows":
            del self.options.fPIC

    def configure(self):
        if self.options.shared:
            self.options.rm_safe("fPIC")

    def requirements(self):
        # Core dependencies
        if self.options.use_luajit:
            self.requires("luajit/2.1.0-beta3")
        else:
            self.requires("lua/5.4.6")
        self.requires("spdlog/1.14.1")
        # LuaBridge3 is header-only and fetched via CMake FetchContent

        # Extension dependencies (optional)
        if self.options.with_json:
            self.requires("nlohmann_json/3.11.3")
        if self.options.with_xml:
            self.requires("pugixml/1.14")
        if self.options.with_db:
            self.requires("soci/4.0.3")
        if self.options.with_tests:
            self.requires("doctest/2.4.11")

    def build_requirements(self):
        self.tool_requires("cmake/[>=3.28]")

    def layout(self):
        cmake_layout(self)

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()
        tc = CMakeToolchain(self)
        tc.variables["FASTRULES_BUILD_TESTS"] = self.options.with_tests
        tc.variables["FASTRULES_BUILD_EXAMPLES"] = False
        tc.variables["FASTRULES_BUILD_EXTENSIONS"] = self.options.with_json or self.options.with_xml or self.options.with_db
        tc.variables["FASTRULES_BUILD_DB"] = self.options.with_db
        tc.variables["FASTRULES_USE_LUAJIT"] = self.options.use_luajit
        tc.generate()

    def build(self):
        cmake = CMake(self)
        # On the command line, not in the toolchain: CMake reads the toolchain in
        # project(), and the version is needed before that.
        cmake.configure(variables={"FASTRULES_VERSION": str(self.version)})
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        self.cpp_info.libs = ["fastrules"]
        self.cpp_info.includedirs = ["include"]
        self.cpp_info.cppstd = 23
        # Dependencies are linked automatically by CMake
        # fastrules is a single static library regardless of extensions enabled

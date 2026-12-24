/**
 * @file test_reload_files.cpp
 * @brief Hot reload with the JSON and XML loaders, as shown in docs/hot_reload.md
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/json_loader.hpp>
#include <fastrules/xml_loader.hpp>

#include <filesystem>
#include <fstream>
#include <string>

using namespace fastrules;

namespace {

void checkReload(const std::string& name, WorkflowReloader::Loader loader, const std::string& first,
                 const std::string& second, const std::string& typo) {
    const auto path = std::filesystem::temp_directory_path() / name;
    const auto write = [&path](const std::string& text) { std::ofstream(path) << text; };
    write(first);

    LuaEngine engine;
    int reloads = 0;
    std::string error;
    WorkflowReloader rules(
        path.string(), std::move(loader), engine,
        {.onReload = [&] { ++reloads; }, .onError = [&](const std::string& message) { error = message; }});
    CHECK(rules.execute({}).at(0).isSuccess());

    write(second);
    CHECK(rules.reload());
    CHECK_FALSE(rules.execute({}).at(0).isSuccess());
    CHECK(reloads == 1);

    write(typo);
    CHECK_FALSE(rules.reload());
    CHECK(error.find("'isactive'") != std::string::npos);
    CHECK(error.find(path.string()) != std::string::npos);
    CHECK_FALSE(rules.execute({}).at(0).isSuccess()); // still the second version
    std::filesystem::remove(path);
}

} // namespace

TEST_CASE("JSON and XML files can be reloaded") {
    checkReload("fastrules_reload_test.json", JsonLoader::loadWorkflowFromFile,
                R"({"rules": [{"id": 1, "expression": "true"}]})", R"({"rules": [{"id": 1, "expression": "false"}]})",
                R"({"rules": [{"id": 1, "isactive": false}]})");
    checkReload("fastrules_reload_test.xml", XmlLoader::loadWorkflowFromFile,
                R"(<workflow id="1"><rules><rule id="1"><expression>true</expression></rule></rules></workflow>)",
                R"(<workflow id="1"><rules><rule id="1"><expression>false</expression></rule></rules></workflow>)",
                R"(<workflow id="1"><rules><rule id="1" isactive="false"/></rules></workflow>)");
}

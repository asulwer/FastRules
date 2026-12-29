/**
 * @file test_strict_loading.cpp
 * @brief Loading reports values it cannot use (#18), and the docs match it (#19)
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/json_loader.hpp>
#include <fastrules/json_repository.hpp>
#include <fastrules/xml_loader.hpp>
#include <fastrules/xml_repository.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace fastrules;
namespace fs = std::filesystem;

namespace {

/// The error from @p load, or "" if it succeeds.
template<typename F>
std::string errorOf(F load) {
    try {
        load();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string readFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    REQUIRE_MESSAGE(file.is_open(), path.string());
    std::ostringstream text;
    text << file.rdbuf();
    std::string result = text.str();
    std::erase(result, '\r');
    return result;
}

/// The code blocks of one language in a Markdown file.
std::vector<std::string> codeBlocks(const fs::path& path, const std::string& language) {
    const std::string text = readFile(path);
    const std::string open = "```" + language + "\n";
    std::vector<std::string> blocks;
    for (auto start = text.find(open); start != std::string::npos; start = text.find(open, start)) {
        start += open.size();
        const auto end = text.find("```", start);
        blocks.push_back(text.substr(start, end - start));
        start = end;
    }
    return blocks;
}

struct TempFile {
    fs::path path;
    explicit TempFile(const std::string& name) : path(fs::temp_directory_path() / name) {
        fs::remove(path);
    }
    ~TempFile() {
        std::error_code ignored;
        fs::remove(path, ignored);
    }
    void write(const std::string& text) const {
        std::ofstream(path) << text;
    }
};

} // namespace

TEST_CASE("JSON loader names the rule and field of a bad value") {
    const std::vector<std::pair<std::string, std::string>> bad{
        {"isActive", R"("false")"},
        {"isActive", "0"},
        {"priority", R"("5")"},
        {"priority", "1.5"},
        {"priority", "99999999999"},
        {"expression", "true"},
        {"timeout", R"("abc")"},
        {"timeout", R"("5 parsecs")"},
        {"timeout", "-1"},
        {"timeout", "1.5"},
        {"cacheDuration", "true"},
        {"dependsOnRuleName", "3"},
        {"dependsOnRuleId", R"("first")"},
        {"dependsOnRuleId", "1.5"},
        {"childRules", "{}"},
        {"id", R"("12abc")"},
        {"id", "1.5"},
    };
    for (const auto& [field, value] : bad) {
        CAPTURE(field);
        CAPTURE(value);
        const std::string json = R"({"name": "discount", ")" + field + "\": " + value + "}";
        const std::string error = errorOf([&] { (void)JsonLoader::loadRule(json); });
        CHECK(contains(error, "'discount'"));
        CHECK(contains(error, "'" + field + "'"));
    }
}

TEST_CASE("JSON loader rejects unknown fields and wrong shapes") {
    for (const char* field : {"active", "timeoutMs", "cacheDurationMs", "dependsOnId", "isactive"}) {
        CAPTURE(field);
        const std::string json = std::string(R"({"id": 7, ")") + field + "\": null}";
        const std::string error = errorOf([&] { (void)JsonLoader::loadRule(json); });
        CHECK(contains(error, "id 7"));
        CHECK(contains(error, std::string("unknown field '") + field + "'"));
    }
    CHECK_THROWS_AS((void)JsonLoader::loadWorkflow(R"({"rule": []})"), RuleException);
    CHECK_THROWS_AS((void)JsonLoader::loadWorkflow(R"({"rules": {}})"), RuleException);
    CHECK_THROWS_AS((void)JsonLoader::loadWorkflow(R"({"rules": ["x"]})"), RuleException);
    CHECK_THROWS_AS((void)JsonLoader::loadWorkflow("[]"), RuleException);
    CHECK_THROWS_AS((void)JsonLoader::loadWorkflow(R"({"rules": [{"childRules": [{"active": true}]}]})"),
                    RuleException);
}

TEST_CASE("JSON loader still accepts every valid form") {
    const auto rule = JsonLoader::loadRule(R"({"$schema": "x", "_comment": 1, "id": "12", "name": null,
        "isActive": false, "priority": -3, "timeout": "1m", "cacheDuration": "250ms", "dependsOnRuleName": null})");
    CHECK(rule->id == 12);
    CHECK_FALSE(rule->isActive);
    CHECK(rule->priority == -3);
    CHECK(rule->timeout == std::chrono::minutes(1));
    CHECK(rule->cacheDuration == std::chrono::milliseconds(250));
    CHECK_FALSE(rule->dependsOnRuleName.has_value());
}

TEST_CASE("XML loader names the rule and attribute of a bad value") {
    const std::vector<std::pair<std::string, std::string>> bad{
        {"id", "abc"},        {"id", "1x"},
        {"isActive", "off"},  {"isActive", ""},
        {"priority", "high"}, {"timeout", "5 parsecs"},
        {"timeout", "-1"},    {"cacheDuration", "soon"},
    };
    for (const auto& [name, value] : bad) {
        CAPTURE(name);
        CAPTURE(value);
        const std::string xml = "<rule name=\"discount\" " + name + "=\"" + value + "\"/>";
        const std::string error = errorOf([&] { (void)XmlLoader::loadRule(xml); });
        CHECK(contains(error, "'discount'"));
        CHECK(contains(error, "'" + name + "'"));
    }
}

TEST_CASE("XML loader rejects unknown names, also in the workflow") {
    CHECK_THROWS_AS((void)XmlLoader::loadRule(R"(<rule id="1" active="false"/>)"), RuleException);
    CHECK_THROWS_AS((void)XmlLoader::loadRule(R"(<rule id="1"><dependsOn>2</dependsOn></rule>)"), RuleException);
    CHECK_THROWS_AS((void)XmlLoader::loadRule(R"(<rule id="1"><dependsOnRuleId>two</dependsOnRuleId></rule>)"),
                    RuleException);
    CHECK_THROWS_AS((void)XmlLoader::loadRule(R"(<rule id="1"><childRules><child/></childRules></rule>)"),
                    RuleException);
    // A rule outside <rules> used to be dropped.
    CHECK_THROWS_AS((void)XmlLoader::loadWorkflow(R"(<workflow id="1"><rule id="1"/></workflow>)"), RuleException);
}

TEST_CASE("XML loader still accepts every valid form") {
    const auto rule = XmlLoader::loadRule(R"(<rule xmlns:xsi="x" xsi:y="z" id=" 12 " isActive="0" timeout="5s"
        cacheDuration="250"><!-- note --><expression>true</expression></rule>)");
    CHECK(rule->id == 12);
    CHECK_FALSE(rule->isActive);
    CHECK(rule->timeout == std::chrono::seconds(5));
    CHECK(rule->cacheDuration == std::chrono::milliseconds(250));
    CHECK(XmlLoader::loadRule(R"(<rule isActive="True"/>)")->isActive);
}

TEST_CASE("Repositories report bad data and never overwrite a file they cannot read") {
    const TempFile json("fastrules_strict_test.json");
    const TempFile xml("fastrules_strict_test.xml");

    SUBCASE("bad value") {
        json.write(R"([{"id": 1, "isActive": "false"}])");
        ext::JsonRuleRepository jsonRepo(json.path);
        CHECK_THROWS_AS((void)jsonRepo.findById(1), RuleException);

        xml.write(R"(<rules><rule id="1" priority="high"/></rules>)");
        ext::XmlRuleRepository xmlRepo(xml.path);
        CHECK_THROWS_AS((void)xmlRepo.findAll(), RuleException);
    }
    SUBCASE("damaged file") {
        for (const char* text : {"[{\"id\": 1", "{}"}) {
            json.write(text);
            CHECK_THROWS_AS(ext::JsonRuleRepository{json.path}, std::runtime_error);
            CHECK(readFile(json.path) == text);
        }
        for (const char* text : {"<rules><rule", "<other/>"}) {
            xml.write(text);
            CHECK_THROWS_AS(ext::XmlRuleRepository{xml.path}, std::runtime_error);
            CHECK(readFile(xml.path) == text);
        }
    }
    SUBCASE("empty file") {
        json.write("");
        CHECK(ext::JsonRuleRepository(json.path).count() == 0);
        xml.write("");
        CHECK(ext::XmlRuleRepository(xml.path).count() == 0);
    }
}

// ============================================================================
// Documentation (#19)
// ============================================================================

TEST_CASE("Rule files in the documentation and examples load") {
    const fs::path root = FASTRULES_SOURCE_DIR;
    int documented = 0;
    for (const char* page : {"docs/extensions/json.md", "docs/troubleshooting.md"}) {
        for (const auto& block : codeBlocks(root / page, "json")) {
            CAPTURE(page);
            CAPTURE(block);
            const auto workflow = JsonLoader::loadWorkflow(block);
            CHECK_FALSE(workflow.rules.empty());
            ++documented;
        }
    }
    for (const auto& block : codeBlocks(root / "docs/extensions/xml.md", "xml")) {
        CAPTURE(block);
        const auto workflow = XmlLoader::loadWorkflow(block);
        CHECK_FALSE(workflow.rules.empty());
        ++documented;
    }
    CHECK(documented >= 4);

    for (const char* folder : {"extensions/json/examples", "extensions/xml/examples"}) {
        for (const auto& entry : fs::directory_iterator(root / folder)) {
            const std::string file = entry.path().string();
            CAPTURE(file);
            if (entry.path().extension() == ".json") {
                CHECK_FALSE(JsonLoader::loadWorkflowFromFile(file).rules.empty());
            } else if (entry.path().extension() == ".xml") {
                CHECK_FALSE(XmlLoader::loadWorkflowFromFile(file).rules.empty());
            }
        }
    }
}

TEST_CASE("Every field in the JSON reference table exists") {
    const std::string page = readFile(fs::path(FASTRULES_SOURCE_DIR) / "docs/extensions/json.md");
    const std::string marker = "| `rules[].";
    int fields = 0;
    for (auto pos = page.find(marker); pos != std::string::npos; pos = page.find(marker, pos)) {
        pos += marker.size();
        const std::string field = page.substr(pos, page.find('`', pos) - pos);
        CAPTURE(field);
        CHECK_NOTHROW((void)JsonLoader::loadRule("{\"" + field + "\": null}"));
        ++fields;
    }
    CHECK(fields == 12);
}

TEST_CASE("Documentation does not mention removed names") {
    for (const auto& entry : fs::recursive_directory_iterator(fs::path(FASTRULES_SOURCE_DIR) / "docs")) {
        const std::string name = entry.path().filename().string();
        // These two explain what the old names were replaced with.
        if (entry.path().extension() != ".md" || name == "changelog.md" || name == "migration.md") {
            continue;
        }
        const std::string text = readFile(entry.path());
        for (const char* stale :
             {"timeoutMs", "cacheDurationMs", "JsonParseException", "XmlParseException", "\"active\"", "`active`"}) {
            CAPTURE(name);
            CAPTURE(stale);
            CHECK_FALSE(contains(text, stale));
        }
    }
}

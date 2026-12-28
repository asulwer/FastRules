/**
 * @file test_child_rules_and_versions.cpp
 * @brief File repositories keep child rules (#21); version times survive (#20)
 */

#include <doctest/doctest.h>
#include <fastrules.hpp>
#include <fastrules/json_repository.hpp>
#include <fastrules/json_serialization.hpp>
#include <fastrules/xml_repository.hpp>
#include <fastrules/xml_serialization.hpp>

#include <chrono>
#include <filesystem>

using namespace fastrules;

namespace {

/// parent, depends on 42 > (second: depends on first, first > leaf: depends on 43)
Rule familyRule() {
    Rule parent;
    parent.id = 1;
    parent.name = "parent";
    parent.expression = "true";
    auto second = Rule::Builder(2).withName("second").withExpression("true").dependsOn("first").build();
    auto first = Rule::Builder(3).withName("first").withExpression("true").withPriority(4).build();
    first->timeout = std::chrono::milliseconds(500);
    auto leaf = Rule::Builder(4).withName("leaf").withExpression("x > 0").withAction("y = 1").active(true).build();
    leaf->dependsOnRuleId = 43;
    parent.dependsOnRuleId = 42;
    first->childRules = {leaf};
    parent.childRules = {second, first};
    return parent;
}

bool passes(Rule rule, int x) {
    LuaEngine engine;
    RuleContext context;
    std::vector<RuleParameter> params;
    params.emplace_back("x", x);
    return rule.execute(engine, context, params).isSuccess();
}

template<typename Repository>
void checkChildren(const char* fileName) {
    const auto path = std::filesystem::temp_directory_path() / fileName;
    std::filesystem::remove(path);
    {
        Repository repository(path);
        repository.save(familyRule());
        repository.save(familyRule()); // replacing must not duplicate anything
    }
    {
        Repository repository(path);
        CHECK(repository.count() == 1);
        CHECK_FALSE(repository.exists(2)); // children do not become rules of their own
        const auto loaded = repository.findById(1);
        REQUIRE(loaded.has_value());
        REQUIRE(loaded->childRules.size() == 2);
        CHECK(loaded->childRules[0]->dependsOnRuleName == "first");
        const auto& first = *loaded->childRules[1];
        CHECK(first.name == "first");
        CHECK(first.priority == 4);
        CHECK(first.timeout == std::chrono::milliseconds(500));
        REQUIRE(first.childRules.size() == 1);
        CHECK(first.childRules[0]->action == "y = 1");
        CHECK(loaded->dependsOnRuleId == 42);
        CHECK_FALSE(loaded->dependsOnRuleName.has_value());
        CHECK_FALSE(loaded->childRules[0]->dependsOnRuleId.has_value());
        CHECK(first.childRules[0]->dependsOnRuleId == 43);
        first.childRules[0]->dependsOnRuleId.reset(); // there is no such rule here
        // The grandchild decides the outcome again.
        CHECK(passes(*loaded, 1));
        CHECK_FALSE(passes(*loaded, -1));
    }
    std::filesystem::remove(path);
}

RuleVersionHistory oneVersion(std::chrono::system_clock::time_point createdAt) {
    RuleVersionHistory history;
    history.ruleName = "1";
    RuleVersion version;
    version.versionId = "v1";
    version.ruleName = "1";
    version.createdAt = createdAt;
    history.addVersion(version);
    return history;
}

} // namespace

TEST_CASE("JSON repository keeps child rules inside their parent") {
    checkChildren<ext::JsonRuleRepository>("fastrules_children_test.json");
}

TEST_CASE("XML repository keeps child rules inside their parent") {
    checkChildren<ext::XmlRuleRepository>("fastrules_children_test.xml");
}

TEST_CASE("Version times survive a round trip in any time zone and season") {
    for (const std::time_t seconds : {1700000000, 1720000000, 951782400}) { // winter, summer, 29 February
        CAPTURE(seconds);
        const auto time = std::chrono::system_clock::from_time_t(seconds);
        const auto json =
            ext::JsonSerialization::deserializeRuleVersionHistory(ext::JsonSerialization::serialize(oneVersion(time)));
        REQUIRE(json.has_value());
        CHECK(std::chrono::system_clock::to_time_t(json->getVersions()[0].createdAt) == seconds);

        const auto xml =
            ext::XmlSerialization::deserializeRuleVersionHistory(ext::XmlSerialization::serialize(oneVersion(time)));
        REQUIRE(xml.has_value());
        CHECK(std::chrono::system_clock::to_time_t(xml->getVersions()[0].createdAt) == seconds);
    }
}

TEST_CASE("Version times are written in UTC, and a bad one is not replaced") {
    std::string json =
        ext::JsonSerialization::serialize(oneVersion(std::chrono::system_clock::from_time_t(1700000000)));
    const std::string expected = "2023-11-14T22:13:20Z";
    const auto position = json.find(expected);
    REQUIRE(position != std::string::npos);
    json.replace(position, expected.size(), "yesterday");
    CHECK_FALSE(ext::JsonSerialization::deserializeRuleVersionHistory(json).has_value());
}

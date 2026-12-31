// Errors name the rule, so that it can be found among many.

#include <doctest/doctest.h>
#include <fastrules.hpp>

using namespace fastrules;

namespace {

/// What compiling a workflow with this rule throws.
std::string compileError(const std::shared_ptr<Rule>& rule) {
    LuaEngine engine;
    Workflow workflow;
    workflow.rules = {Rule::Builder(1).withName("other").withExpression("true").build(), rule};
    try {
        workflow.compile(engine);
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("Errors from compiling give the name and the id of the rule") {
    const auto named = [] { return Rule::Builder(2).withName("adult"); };
    CHECK(compileError(named().withExpression("age >").build())
              .starts_with("Rule 'adult' (id 2): Failed to compile expression\n"));
    CHECK(compileError(named().withExpression("age = 18").build())
              .starts_with("Rule 'adult' (id 2): Failed to compile expression\n"));
    CHECK(compileError(named().withExpression("os.execute('x')").build())
              .starts_with("Rule 'adult' (id 2): Expression validation failed\n"));
    CHECK(compileError(named().withExpression("true").withAction("x =").build())
              .starts_with("Rule 'adult' (id 2): Failed to compile action\n"));
    CHECK(compileError(named().withExpression("true").withAction("os.execute('x')").build())
              .starts_with("Rule 'adult' (id 2): Action validation failed\n"));
    CHECK(compileError(named().withExpression("true").dependsOn("nobody").build())
          == "Rule 'adult' (id 2) depends on non-existent rule: nobody");
}

TEST_CASE("Errors from compiling give the id of a rule without a name") {
    CHECK(compileError(Rule::Builder(2).withExpression("age >").build())
              .starts_with("Rule '2': Failed to compile expression\n"));
    CHECK(compileError(Rule::Builder(2).withExpression("true").dependsOn("nobody").build())
          == "Rule '2' depends on non-existent rule: nobody");
}

TEST_CASE("An error in a child rule names the child rule") {
    auto parent = Rule::Builder(2).withName("parent").withExpression("true").build();
    parent->childRules = {Rule::Builder(3).withName("child").withExpression("age >").build()};
    CHECK(compileError(parent).starts_with("Rule 'child' (id 3): Failed to compile expression\n"));
}

TEST_CASE("A rule that is compiled when it runs is named once") {
    LuaEngine engine;
    RuleContext context;
    Rule rule;
    rule.id = 2;
    rule.name = "adult";
    rule.expression = "age >";
    std::string message = rule.execute(engine, context, {}).exception->what();
    CHECK(message.starts_with("Rule 'adult' (id 2): Failed to compile expression\n"));

    // Errors from running it give the name, as before.
    rule.expression = "age > 18";
    message = rule.execute(engine, context, {}).exception->what();
    CHECK(message.starts_with("Rule 'adult': Expression evaluation failed: "));
}

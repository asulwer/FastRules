// Uses the core and every requested extension of FastRules.
#include <fastrules.hpp>
#include <fastrules/type_registry.hpp>
#include <fastrules/version.hpp>

#ifdef USE_JSON
#include <fastrules/json_loader.hpp>
#include <fastrules/json_repository.hpp>
#endif
#ifdef USE_XML
#include <fastrules/xml_loader.hpp>
#include <fastrules/xml_repository.hpp>
#endif
#ifdef USE_DB
#include <fastrules/db_repository.hpp>
#endif

#include <iostream>
#include <string>
#include <vector>

using namespace fastrules;
#ifdef USE_DB
using namespace fastrules::ext;
#endif

namespace {

bool passes(Workflow& workflow) {
    LuaEngine engine;
    workflow.compile(engine);
    std::vector<RuleParameter> params;
    params.emplace_back("age", 25);
    auto results = workflow.execute(engine, params);
    return results.size() == 1 && results[0].isSuccess();
}

int failures = 0;

void check(const char* name, bool ok) {
    std::cout << name << (ok ? ": ok\n" : ": FAILED\n");
    failures += ok ? 0 : 1;
}

} // namespace

int main() {
    check("version", std::string(FASTRULES_VERSION) == PACKAGE_VERSION);

    Workflow workflow;
    workflow.id = 1;
    workflow.rules.push_back(Rule::Builder(1).withExpression("age >= 18").build());
    check("core", passes(workflow));

#ifdef USE_JSON
    auto json = JsonLoader::loadWorkflow(JsonLoader::saveWorkflow(workflow));
    check("json", passes(json));
#endif
#ifdef USE_XML
    auto xml = XmlLoader::loadWorkflow(XmlLoader::saveWorkflow(workflow));
    check("xml", passes(xml));
#endif
#ifdef USE_DB
    try {
        auto session = DbConnectionFactory::create("sqlite3", ":memory:");
        DbConnectionFactory::initializeSchema(session);
        DbWorkflowRepository repository(session);
        repository.save(workflow);
        auto db = repository.findById(1);
        check("db", db.has_value() && passes(*db));
    } catch (const soci::soci_error& e) {
        // Built for another database only. There is no server here, but it links.
        std::cout << "db: SQLite is not available: " << e.what() << "\n";
        check("db links", !DB_HAS_SQLITE);
    }
#endif

    return failures;
}

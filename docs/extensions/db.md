---
layout: default
title: Database Extension
parent: Extensions
nav_order: 3
---

# Database Extension

The `fastrules-db` extension persists rules and workflows to a relational database via [SOCI](https://soci.sourceforge.net/). It supports PostgreSQL, SQLite and MySQL. The tests run with PostgreSQL and SQLite.

## Installation

Choose the databases with `FASTRULES_DB_BACKEND`: `sqlite3` (the default), `postgresql`,
`mysql`, or several, as in `"sqlite3;postgresql"`. Only those are needed to build and run.

**Ubuntu**, PostgreSQL alone:
```bash
sudo apt install liblua5.4-dev libspdlog-dev libsoci-dev libpq-dev libboost-dev
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON -DFASTRULES_DB_BACKEND=postgresql
```

**Windows**, with vcpkg, PostgreSQL alone:
```powershell
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON -DFASTRULES_DB_BACKEND=postgresql `
    "-DVCPKG_MANIFEST_FEATURES=json;xml;postgresql" `
    "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
```

This does not bring OpenSSL, so connections are not encrypted. If the server is on another
computer, add the vcpkg feature `postgresql-tls`, which does. Ubuntu's `libpq` can always
encrypt.

The vcpkg feature for SQLite is `db`. To leave out the JSON and XML extensions, add
`-DFASTRULES_BUILD_JSON_EXT=OFF -DFASTRULES_BUILD_XML_EXT=OFF`.

```cmake
target_link_libraries(your_target fastrules::fastrules fastrules::db)
```

## Loading and Saving a Workflow

```cpp
#include <fastrules/db_repository.hpp>
#include <fastrules.hpp>

using namespace fastrules;

int main() {
    auto session = ext::DbConnectionFactory::create("sqlite3", "rules.db");
    ext::DbWorkflowRepository workflows(session);  // creates the tables if needed

    // Save: stores the workflow, its rules and their child rules
    Workflow workflow;
    workflow.id = 1;
    workflow.name = "customer-validation";
    workflow.rules = {Rule::create(1, "age >= 18").withName("adult").build()};
    workflows.save(workflow);

    // Load by ID or name; empty if there is no such workflow
    auto loaded = workflows.findByName("customer-validation");  // or findById(1)
    if (!loaded.has_value()) {
        return 1;
    }

    LuaEngine engine;
    std::vector<RuleParameter> params;
    params.emplace_back("age", 25);
    auto results = loaded->execute(engine, params);
    return 0;
}
```

Rules belong to the database, not to one workflow: saving a workflow updates its rules
for every workflow that uses them.

Saving and loading a workflow are one transaction each. Nobody ever loads half of a
change, and a workflow that cannot be saved completely is not changed at all. Do not call
the repositories inside a transaction of your own.

A session can only be used by one thread at a time. A repository takes care of that for
its own calls; give other threads and other repositories used at the same time their own
session.

## Editing Rules, with History

`DbVersionRepository` saves rules so that every change can be undone, for example for a
page where people edit them:

```cpp
ext::DbVersionRepository versions(session);

rule.expression = "roll <= 60";
versions.saveRule(rule, "Alice", "Easier");  // returns "v2"

for (const auto& version : versions.findVersionsForRule(rule.id)) {  // newest first
    std::cout << version.versionId << " " << version.author << ": " << version.changeSummary << "\n";
}

versions.restoreVersion(rule.id, "v1", "Bob");  // and records that as "v3"
```

A version has the whole rule with its child rules. The first `saveRule()` also records
the rule as it was before, here as `v1`. Changes saved in other ways are not recorded.

## Database Schema

| Table | Contents |
|---|---|
| `workflows` | Workflows |
| `rules` | Top-level rules |
| `rule_children` | Child rules at any depth, stored with their top-level rule |
| `workflow_rules` | Which rules a workflow has, and in which order |
| `rule_id_dependencies` | Dependencies of rules given by id |
| `rule_versions` | Rule history; `created_at` is in UTC |
| `rule_version_rules` | The whole rule of each version |

Missing tables are created when a repository is constructed, so existing databases need
no migration. The user must be allowed to create tables. See `createSchema()` in
`db_repository.cpp` for the columns.

## Supported Backends

Pass the backend name and its connection string to `DbConnectionFactory::create`:

| Backend | Connection String | Notes |
|---|---|---|
| `sqlite3` | `path/to/rules.db` | File-based, zero config |
| `postgresql` | `dbname=rules host=localhost user=fastrules password=...` | Production recommended |
| `mysql` | `db=rules user=fastrules password=...` | Not tested |

## Error Handling

```cpp
try {
    auto session = ext::DbConnectionFactory::create("sqlite3", "rules.db");
    auto workflow = ext::DbWorkflowRepository(session).findById(1);
} catch (const soci::soci_error& e) {
    std::cerr << "Database error: " << e.what() << "\n";
}
```

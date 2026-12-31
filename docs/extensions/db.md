---
layout: default
title: Database Extension
parent: Extensions
nav_order: 3
---

# Database Extension

The `fastrules-db` extension saves rules and workflows in a database, through
[SOCI](https://soci.sourceforge.net/). It is one extension for every database below.

## Choosing a Database

Set `FASTRULES_DB_BACKEND` to one or more of these, as in `"sqlite3;postgresql"`:

| `FASTRULES_DB_BACKEND` | Database | Driver it needs |
|---|---|---|
| `sqlite3` (default) | SQLite | sqlite3 |
| `postgresql` | PostgreSQL | libpq |
| `mysql` | MySQL and MariaDB (not tested) | the MySQL client |
| `odbc` | SQL Server | an ODBC driver for SQL Server, and SOCI 4.1 or newer |

SOCI cannot reach a database by itself, so each one needs its driver. You only get the
drivers of the databases you choose. SQLite and PostgreSQL are tested on Linux and
Windows, SQL Server on Windows. MySQL has no tests; please report what does not work.

## Installation

**Ubuntu**, for example with PostgreSQL:
```bash
sudo apt install liblua5.4-dev libspdlog-dev libsoci-dev libpq-dev libboost-dev
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON -DFASTRULES_DB_BACKEND=postgresql
```

SQLite needs `libsqlite3-dev` instead of `libpq-dev`, and MySQL `libmysqlclient-dev`.
Ubuntu 24.04 has SOCI 4.0, which is too old for SQL Server.

**Windows**, with vcpkg, which then installs SOCI and the drivers:
```powershell
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON -DFASTRULES_DB_BACKEND=postgresql `
    "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
```

**In your own project** with FetchContent, vcpkg reads your `vcpkg.json` instead of the one
of FastRules, so name the database there as well:
```json
{ "dependencies": ["lua", "spdlog", { "name": "soci", "features": ["postgresql"] }] }
```

If SOCI or a driver is missing, CMake stops with an error. To build without this extension,
use `-DFASTRULES_BUILD_DB_EXT=OFF`. To leave out the others, use
`-DFASTRULES_BUILD_JSON_EXT=OFF` and `-DFASTRULES_BUILD_XML_EXT=OFF`.

**OpenSSL** is not part of FastRules. With vcpkg, only these bring it:
- `-DFASTRULES_DB_POSTGRESQL_TLS=ON`, for encrypted connections to PostgreSQL. Without it
  they are not encrypted, so use it if the server is on another computer. Ubuntu's `libpq`
  can always encrypt.
- `mysql`, because the client of MySQL needs it. That client has the GPL license, with
  exceptions for open source, which matters if you distribute your program.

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
| `sqlite3` | `path/to/rules.db` | A file; no server needed |
| `postgresql` | `dbname=rules host=localhost user=fastrules password=...` | |
| `mysql` | `db=rules host=localhost user=fastrules password=...` | Uses `utf8mb4`, unless you give a `charset` |
| `odbc` | `Driver={ODBC Driver 18 for SQL Server};Server=localhost;Database=rules;UID=fastrules;PWD=...` | SQL Server only |

**SQL Server:** turn on snapshots for the database. Loading a workflow then never waits for
someone who is saving. Without them the two wait for each other, and if both do at once, SQL
Server stops one of them with an error.

```sql
ALTER DATABASE rules SET ALLOW_SNAPSHOT_ISOLATION ON
```

## Error Handling

```cpp
try {
    auto session = ext::DbConnectionFactory::create("sqlite3", "rules.db");
    auto workflow = ext::DbWorkflowRepository(session).findById(1);
} catch (const soci::soci_error& e) {
    std::cerr << "Database error: " << e.what() << "\n";
}
```

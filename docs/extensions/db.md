---
layout: default
title: Database Extension
parent: Extensions
nav_order: 3
---

# Database Extension

The `fastrules-db` extension persists rules and workflows to a relational database via [SOCI](https://soci.sourceforge.net/). Supports PostgreSQL, MySQL, SQLite, Oracle, and ODBC backends.

## Installation

### Prerequisites

Install SOCI via vcpkg:

**Windows:**
```bash
vcpkg install soci[soci-core,sqlite3] --triplet x64-windows
```

**Linux/macOS:**
```bash
vcpkg install soci[soci-core,sqlite3]
```

### CMake

```bash
cmake -B build -S . \
    -DFASTRULES_BUILD_EXTENSIONS=ON \
    -DFASTRULES_BUILD_DB=ON
```

```cmake
target_link_libraries(your_target fastrules fastrules-db)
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

    // Load by ID; empty if there is no such workflow
    auto loaded = workflows.findById(1);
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

## Database Schema

| Table | Contents |
|---|---|
| `workflows` | Workflows |
| `rules` | Top-level rules |
| `rule_children` | Child rules at any depth, stored with their top-level rule |
| `workflow_rules` | Which rules a workflow has, and in which order |
| `rule_versions` | Rule history; `created_at` is in UTC |

Missing tables are created when a repository is constructed. See `createSchema()` in
`db_repository.cpp` for the columns.

## Supported Backends

Pass the backend name and its connection string to `DbConnectionFactory::create`:

| Backend | Connection String | Notes |
|---|---|---|
| `sqlite3` | `path/to/rules.db` | File-based, zero config |
| `postgresql` | `dbname=rules host=localhost user=fastrules password=...` | Production recommended |
| `mysql` | `db=rules user=fastrules password=...` | Widely supported |
| `odbc` | `DSN=rules` | Windows/enterprise |

## Error Handling

```cpp
try {
    auto session = ext::DbConnectionFactory::create("sqlite3", "rules.db");
    auto workflow = ext::DbWorkflowRepository(session).findById(1);
} catch (const soci::soci_error& e) {
    std::cerr << "Database error: " << e.what() << "\n";
}
```

## See Also

- [Database Extension Setup Guide](../db_extension_setup.md) — detailed SOCI installation steps

---
layout: default
title: XML Extension
parent: Extensions
nav_order: 2
---

# XML Extension

The `fastrules-xml` extension lets you load and save rules and workflows as XML. Useful for integrating with legacy systems, enterprise configuration management, or when JSON is not an option.

## Installation

```bash
# vcpkg (recommended)
vcpkg install pugixml

# Or use the version fetched automatically by CMake
```

```cmake
cmake -B build -S . -DFASTRULES_BUILD_EXTENSIONS=ON
target_link_libraries(your_target fastrules fastrules-xml)
```

## XML Format

```xml
<?xml version="1.0" encoding="UTF-8"?>
<workflow id="1" name="customers" description="Customer validation">
    <rules>
        <rule id="1" name="adult" priority="1">
            <expression>age >= 18</expression>
            <action>eligible = true</action>
        </rule>
        <rule id="2" name="has-name" priority="2" timeout="500ms">
            <expression>string.len(name) > 0</expression>
            <dependsOnRuleName>adult</dependsOnRuleName>
            <childRules>
                <rule id="3" isActive="false">
                    <expression>age &lt; 100</expression>
                </rule>
            </childRules>
        </rule>
    </rules>
</workflow>
```

## Loading a Workflow

```cpp
#include <fastrules/xml_loader.hpp>
#include <fastrules.hpp>
#include <fstream>
#include <sstream>

std::string readFile(const std::string& path) {
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());
}

int main() {
    LuaEngine engine;

    // Load from XML
    auto xml = readFile("rules.xml");
    auto workflow = fastrules::XmlLoader::loadWorkflow(xml);
    workflow.compile(engine);

    // Execute
    std::vector<RuleParameter> params;
    params.emplace_back("age", 25);

    auto results = workflow.execute(engine, params);
    return 0;
}
```

## Saving a Workflow

```cpp
#include <fastrules/xml_serialization.hpp>

std::string xml = fastrules::XmlLoader::saveWorkflow(workflow);
std::ofstream("rules.xml") << xml;
```

## XML Schema Reference

| Element | Attribute | Required | Description |
|---|---|---|---|
| `workflow` | `id` | Yes | Workflow identifier (int) |
| `workflow` | `name` | No | Name |
| `workflow` | `description` | No | Description |
| `workflow` | `isActive` | No | If false, the workflow returns no results (default true) |
| `rules` | — | Yes | Contains the workflow's `rule` elements |
| `rule` | `id` | Yes | Rule identifier (int) |
| `rule` | `name` | No | Name that other rules use to depend on this one |
| `rule` | `priority` | No | Execution order (lower first) |
| `rule` | `isActive` | No | `true` or `false` (default true) |
| `rule` | `timeout` | No | Milliseconds, or `500ms`, `5s`, `1m` |
| `rule` | `cacheDuration` | No | Written like `timeout` |
| `description` | — | No | Description of the rule |
| `expression` | — | No | Lua expression (passes if missing) |
| `action` | — | No | Lua action |
| `dependsOnRuleName` | — | No | Name of the rule that must pass first |
| `dependsOnRuleId` | — | No | The same, by id. Set only one of the two |
| `childRules` | — | No | Contains nested `rule` elements |

## Error Handling

```cpp
try {
    auto workflow = fastrules::XmlLoader::loadWorkflow(xml);
} catch (const fastrules::RuleException& e) {
    std::cerr << "Invalid rule: " << e.what() << "\n";
} catch (const std::runtime_error& e) {
    std::cerr << "Invalid XML: " << e.what() << "\n";
}
```

Loading is strict. A value that cannot be read, and an attribute or element that
does not exist, throw a `RuleException` that names the rule and the field. Attributes
with a namespace prefix, such as `xsi:schemaLocation`, are ignored.

---
layout: default
title: Rule Templates
nav_order: 6
---

# Rule Templates

A `RuleTemplate` is a rule with placeholders. Fill them in to create variations of the
same rule.

```cpp
RuleTemplate minimumAge(*Rule::create(0, "{entity}.age >= {minAge}")
                             .withName("{entity}-min-age")
                             .build());

auto driver = minimumAge.instantiate(1, { {"entity", TemplateValue::name("driver")}, {"minAge", 18} });
auto renter = minimumAge.instantiate(2, { {"entity", TemplateValue::name("renter")}, {"minAge", 25} });
// driver->expression == "driver.age >= 18", driver->name == "driver-min-age"
```

Placeholders work in `expression`, `action`, `name`, `description` and
`dependsOnRuleName`, also in child rules. Child rules keep the ids of the template.

## Values

| Value | In an expression or action | In other fields |
|---|---|---|
| Text | Quoted and escaped, so it can never add code | As it is |
| Number, boolean | The exact value | As it is |
| `TemplateValue::name("customer.address")` | The name of a parameter or a member path | As it is |

A missing value throws `RuleValidationException`.

## Writing expressions

- **Do not put a placeholder in quotes.** Text brings its own, so write
  `'Hello ' .. {name}` instead of `'Hello {name}'`. A placeholder inside a Lua string or
  comment throws when the template is created.
- **Lua tables:** only `{` directly followed by a name and `}` is a placeholder. For a
  table with one variable, add spaces: `{ x }`.

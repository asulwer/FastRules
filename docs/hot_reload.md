---
layout: default
title: Hot Reload
nav_order: 8
---

# Hot Reload

`WorkflowReloader` keeps a workflow up to date with a rule file while the app is
running.

```cpp
#include <fastrules.hpp>
#include <fastrules/json_loader.hpp>

using namespace fastrules;

LuaEngine engine;  // register types and actions first

WorkflowReloader rules("rules.json", JsonLoader::loadWorkflowFromFile, engine,
                       {.onReload = [] { std::cout << "New rules in use\n"; },
                        .onError = [](const std::string& error) { std::cerr << error << "\n"; }});
rules.watch();

auto results = rules.execute(parameters);  // from any thread
```

For XML, pass `XmlLoader::loadWorkflowFromFile`. Any function that takes a path and
returns a `Workflow` works.

## What happens on a change

1. The new file is loaded, validated and compiled next to the current workflow.
2. If that succeeds, it replaces the current workflow in one step. Runs in progress
   finish with the rules they started with.
3. If it fails, the current workflow stays in use and `onError` is called.

The constructor throws if the first load fails, because there is nothing to fall back
on.

## Watching

`watch()` checks the file's time and size every 500 ms by default. A change is loaded
once the file has stayed the same for one interval, so a file that is still being
written is not read halfway. Watching continues when the file or its folder is deleted
and created again.

Call `reload()` to load the file yourself, with or without `watch()`.

## Notes

- Callbacks run on the watching thread. They must not call `stopWatching()` or destroy
  the reloader.
- `current()` returns the workflow in use, for example to run one rule with
  `executeRule()`. Do not edit it.
- An action must not call `execute()` on the same reloader: it waits for a free engine
  while holding one.

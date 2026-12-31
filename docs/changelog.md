---
layout: default
title: Changelog
nav_order: 18
---

# Changelog

All notable changes to FastRules are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and versions are dates: `1.0.<yyMMdd>.<HHmm>` in UTC. Releases are named like their version;
up to 2026.12.31-3 they were named by date. Up to 0.2.0 versions followed
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

See [CHANGELOG.md](https://github.com/asulwer/FastRules/blob/master/CHANGELOG.md) for current changes.

## [1.0.261231.2037] - 2026-12-31

Only a test and the pages of releases were corrected. The library is the same as in 2026.12.31-3.

## [1.0.261231.2019] - 2026-12-31

Releases are now named exactly like their version, so that you can see which one you use. For
`GIT_TAG`, write the version. Older releases keep their names. The library is the same as in
2026.12.31-3.

## [2026.12.31-3] - 2026-12-31

Errors from compiling a rule give its name as well as its id:
`Rule 'adult' (id 2): Failed to compile expression`.

## [2026.12.31-2] - 2026-12-31

An expression that changes something, such as `x = 1`, is refused with an error that says so:
[expressions check, actions change](concepts.md#expressions-check-actions-change). If a
function inside one of your expressions changes a variable or an object, move that to the
action before you update.

## [2026.12.31-1] - 2026-12-31

Rules run faster, above all those with child rules, with functions such as `inRange`, and on
several threads. The DB extension works with SQL Server as well.

Before you update:

- The DB extension is only built if you choose a database: set `FASTRULES_DB_BACKEND`, for
  example to `sqlite3`, which was the default. The vcpkg features `db` and `postgresql` have
  new names, and you no longer need to give them. See the
  [Database Extension](extensions/db.md#choosing-a-database).
- Giving the same parameter name twice is an error.
- LuaBridge3 is gone. If your build downloads it for FastRules, remove that.

## [2026.12.31] - 2026-12-31

Only the documentation changed. [When a Rule Fails](concepts.md#when-a-rule-fails) explains how
to tell an error in a rule from an expression that was false.

## [2026.12.29-1] - 2026-12-29

An action that calls a function that is not registered always fails with an error. Code that
calls `LuaEngine::discoverCallbacks` must drop that call: the function is gone.

## [2026.12.29] - 2026-12-29

`AsyncWorkflow` runs small rules about 25 times and slow rules about 4 times as fast, on
Windows. Workflows make engine clones only when they need them, so programs that only call
`execute` load faster and use far less memory.

## [2026.12.28-3] - 2026-12-28

Rules run about 1.3 to 2 times as fast, and `RuleResult::duration()` gives the time a rule
took instead of a negative number. Code with its own `LuaBackend` must add
`restoreParameters`.

## [2026.12.28-2] - 2026-12-28

The same as 2026.12.28-1 with a correct version number. That release called itself
`1.0.261229.11` instead of `1.0.261229.101`.

## [2026.12.28-1] - 2026-12-28

An exception from a method of a registered type fails the rule instead of making the engine
unusable after a while. Workflows run about twice as fast, and a result tells whether the
condition was false or something went wrong.

## [2026.12.28] - 2026-12-28

Mistakes in rules are errors that name the rule, the type and the field, and rules run about
2.4 times as fast. Rules can use enums, and be referred to by id as well as by name. The
database extension works with PostgreSQL and can bring back earlier versions of a rule.

Rules that relied on unknown names counting as nil need a change, or
`LuaEngine::setStrict(false)`.

## [2026.12.24-2] - 2026-12-24

The JSON, XML and database extensions work with FetchContent, and each can be built
without the others. The Conan recipe is gone.

## [2026.12.24-1] - 2026-12-24

An installed FastRules, such as the download of a release, works with
`find_package(fastrules)`.

## [2026.12.24] - 2026-12-24

The first release with a date as its version. See
[CHANGELOG.md](https://github.com/asulwer/FastRules/blob/master/CHANGELOG.md) for all changes.

## [0.2.0] - 2025-06-17

### Added
- **C API**: FFI bindings for Python, C#, and other languages
  - `fastrules.h` header with C-compatible functions
  - Memory management functions (`fastrules_free`, etc.)
  - Full workflow lifecycle support
  - JSON result export from C

- **AsyncWorkflow**: C++20 coroutine support
  - `coExecuteRule()` for single rule async execution
  - `coExecuteWorkflow()` for full workflow async
  - `AsyncWorkflow` class for thread pool management
  - `AsyncRulePromise` and `AsyncWorkflowTask` types

- **Engine Pool**: Manual engine lifecycle management
  - `EnginePool` class for acquiring/releasing engines
  - `acquireEngine()` and `releaseEngine()` methods
  - Timeout support for pool acquisition

- **Rule Result Caching**: Automatic result caching with TTL
  - `Rule::cacheDuration` field
  - Cache key generation from parameters
  - Automatic cache invalidation

- **Rate Limiting**: Per-rule rate limiting
  - `RateLimiter` singleton
  - Sliding window algorithm
  - Configurable per-second and per-minute limits

- **Expression Validation**: Security and syntax checking
  - `ExpressionValidator` class
  - Dangerous pattern detection (os.execute, io.open, etc.)
  - Bracket matching and syntax validation

### Changed
- **LuaEngine API**: `compile()` renamed to `compileExpression()`
  - Returns `std::optional<int>` instead of `int`
  - Better error handling with optional

- **Rule Factory**: Now uses builder pattern
  - `Rule::create(id, expr, active)` returns builder
  - Chain `.withAction()`, `.withPriority()`, etc.
  - Call `.build()` to get `std::shared_ptr<Rule>`

- **Workflow Execution**: Now requires LuaEngine parameter
  - `execute(params)` → `execute(engine, params)`
  - Consistent with other engine-dependent operations

### Deprecated
- `Rule::dependsOnRuleId` → use `Rule::dependsOnRuleName`
- `LuaEngine::compile()` → use `LuaEngine::compileExpression()`
- `Workflow::execute(params)` → use `Workflow::execute(engine, params)`

### Fixed
- Memory leak in Lua callback handling
- Race condition in parallel execution engine pool
- Stack overflow with deeply nested rule dependencies

## [0.1.0] - 2025-05-15

### Added
- **Core Library**: Initial release
  - `Rule` class for single condition-action rules
  - `Workflow` class for rule orchestration
  - `LuaEngine` for Lua expression execution
  - `RuleContext` for passing data between rules
  - `RuleResult` for execution results

- **Type Registration**: C++ types in Lua
  - `engine.registerType<T>()` for structs
  - Automatic field access via `offsetof`
  - Support for int, double, string, bool fields

- **Action Callbacks**: C++ functions callable from Lua
  - `engine.registerAction()` for registration
  - Type-safe parameter passing with `std::any`

- **Parallel Execution**: Multi-threaded rule execution
  - `Workflow::executeParallel()` method
  - Dependency-level parallelism
  - Automatic engine cloning for thread safety

- **Streaming Results**: Generator-style result iteration
  - `Workflow::executeStreaming()` method
  - Coroutine-based lazy evaluation

- **Execution Tracing**: Debug and performance monitoring
  - `ExecutionTracer` class
  - Step-by-step execution recording
  - JSON export for analysis

- **Performance Counters**: Global metrics tracking
  - Execution counts (success, fail, timeout, etc.)
  - Average execution time
  - JSON export

- **Timeout Support**: Per-rule execution timeouts
  - `Rule::timeout` field
  - `RuleTimeoutException` for exceeded timeouts

- **Security Sandboxing**: Dangerous function filtering
  - Blocked: os.*, io.*, debug.*, package.*
  - Pattern detection in expressions
  - Configurable expression length limits

- **Logging Support**: Structured logging with spdlog
  - `engine.setLogger()` for custom loggers
  - Debug, info, warn, error levels

- **Extensions Framework**: Optional add-ons
  - JSON extension (nlohmann/json)
  - XML extension (pugixml)
  - Database extension (SOCI)

- **AOT Compilation**: Pre-compile to bytecode
  - `AotCompiler` class
  - Binary bundle format
  - Hex string encoding

- **Rule Versioning**: Version history and rollback
  - `RuleVersionManager` class
  - Snapshot and restore functionality
  - Diff between versions

### Known Issues
- LuaJIT support incomplete (hooks don't work)
- Windows: Limited Unicode support in expressions
- macOS: Requires Xcode 15+ for C++23 features

## [0.0.9] - 2025-04-01

### Added
- Initial alpha release
- Basic rule evaluation with Lua
- Sequential workflow execution
- JSON loading support

## Migration Guides

See [Migration Guide](migration.md) for detailed upgrade instructions.

## Support

- **Bugs:** [GitHub Issues](https://github.com/asulwer/FastRules/issues)
- **Questions:** [GitHub Discussions](https://github.com/asulwer/FastRules/discussions)
- **Security:** Email maintainers directly

---

[Unreleased]: https://github.com/asulwer/FastRules/compare/2026.12.24-2...HEAD
[2026.12.24-2]: https://github.com/asulwer/FastRules/compare/2026.12.24-1...2026.12.24-2
[2026.12.24-1]: https://github.com/asulwer/FastRules/compare/2026.12.24...2026.12.24-1
[2026.12.24]: https://github.com/asulwer/FastRules/releases/tag/2026.12.24
[0.2.0]: https://github.com/asulwer/FastRules/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/asulwer/FastRules/compare/v0.0.9...v0.1.0
[0.0.9]: https://github.com/asulwer/FastRules/releases/tag/v0.0.9

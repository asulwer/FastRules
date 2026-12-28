/**
 * FastRules C API Implementation
 *
 * This file implements the C API by wrapping the C++ FastRules classes.
 * Uses only FastRules core - no JSON dependency.
 */

#include <fastrules.hpp>
#include <fastrules/fastrules.h>
#include <fastrules/version.hpp>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace fastrules;

// Internal state tracking
struct FastRulesEngine {
    std::unique_ptr<LuaEngine> engine;
    std::string last_error;
};

struct FastRulesWorkflow {
    std::unique_ptr<Workflow> workflow;
};

// ============================================================================
// Helper Functions
// ============================================================================

static void set_error(FastRulesEngine* engine, const char* msg) {
    if (engine) {
        engine->last_error = msg ? msg : "Unknown error";
    }
}

// Parses text that is entirely an integer within the range of long long.
static std::optional<long long> parse_long_long(const std::string& text) {
    char* end = nullptr;
    errno = 0;
    const long long value = strtoll(text.c_str(), &end, 10);
    if (*end != '\0' || errno == ERANGE) {
        return std::nullopt;
    }
    return value;
}

// Simple parameter parser: "key=value;key2=value2"
// Supports: int, double, bool, string. Integers an int cannot hold are passed
// as long long, or as double if they do not fit that either.
static std::vector<RuleParameter> parse_params(const char* params_str) {
    std::vector<RuleParameter> params;

    if (!params_str || strlen(params_str) == 0) {
        return params;
    }

    std::string input(params_str);
    size_t pos = 0;

    while (pos < input.length()) {
        // Find '='
        size_t eq_pos = input.find('=', pos);
        if (eq_pos == std::string::npos)
            break;

        std::string key = input.substr(pos, eq_pos - pos);

        // Find ';' or end
        size_t end_pos = input.find(';', eq_pos + 1);
        if (end_pos == std::string::npos) {
            end_pos = input.length();
        }

        std::string value_str = input.substr(eq_pos + 1, end_pos - eq_pos - 1);

        // Trim whitespace
        auto trim = [](std::string& s) {
            size_t start = s.find_first_not_of(" \t");
            size_t end = s.find_last_not_of(" \t");
            if (start == std::string::npos)
                s = "";
            else
                s = s.substr(start, end - start + 1);
        };
        trim(key);
        trim(value_str);

        // Parse value based on content
        if (value_str == "true" || value_str == "TRUE") {
            params.emplace_back(key, true);
        } else if (value_str == "false" || value_str == "FALSE") {
            params.emplace_back(key, false);
        } else if (value_str.empty()) {
            // An empty value is an empty string, not the integer 0. strtol on
            // "" leaves endptr at the terminator, which would otherwise look
            // like a successful parse.
            params.emplace_back(key, std::string());
        } else {
            errno = 0; // strtol reports overflow only through errno
            // Try integer
            char* endptr = nullptr;
            long ival = strtol(value_str.c_str(), &endptr, 10);
            if (*endptr == '\0' && errno != ERANGE && std::in_range<int>(ival)) {
                params.emplace_back(key, static_cast<int>(ival));
            } else if (const auto wide = parse_long_long(value_str)) {
                params.emplace_back(key, *wide);
            } else {
                // Try double
                double dval = strtod(value_str.c_str(), &endptr);
                if (*endptr == '\0') {
                    params.emplace_back(key, dval);
                } else {
                    // String
                    params.emplace_back(key, value_str);
                }
            }
        }

        pos = end_pos + 1;
    }

    return params;
}

// Percent-encode ':' and ';' in a field so they don't break the delimiter format.
static std::string escape_field(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == ':')
            out += "%3A";
        else if (c == ';')
            out += "%3B";
        else
            out += c;
    }
    return out;
}

// Copy a string into a malloc'd buffer the C caller releases with free().
// Returns nullptr when out of memory.
static char* to_c_string(const std::string& s) {
    char* output = static_cast<char*>(std::malloc(s.length() + 1));
    if (output) {
        std::memcpy(output, s.c_str(), s.length() + 1);
    }
    return output;
}

// Format results as: "id:name:success[:error];..."
// Fields that can contain arbitrary text are percent-encoded (see escape_field).
static char* format_results(const std::vector<RuleResult>& results) {
    std::ostringstream oss;

    for (size_t i = 0; i < results.size(); ++i) {
        if (i > 0)
            oss << ";";

        const auto& result = results[i];

        oss << result.ruleId << ":";
        oss << escape_field(result.ruleName) << ":";
        oss << (result.isSuccess() ? 1 : 0);

        if (result.exception.has_value()) {
            oss << ":" << escape_field(result.exception->what());
        }
    }

    return to_c_string(oss.str());
}

// ============================================================================
// Engine Management
// ============================================================================

extern "C" {

// Defined after the per-engine global registries below. Erases all registry
// state keyed by this engine so a destroyed engine does not leak its entries
// and a later engine allocated at the same address cannot inherit stale state.
static void cleanup_engine_registries(fastrules_engine_t engine);

fastrules_engine_t fastrules_engine_create(void) {
    try {
        auto* engine = new FastRulesEngine();
        engine->engine = std::make_unique<LuaEngine>();
        return engine;
    } catch (...) {
        return nullptr;
    }
}

void fastrules_engine_destroy(fastrules_engine_t engine) {
    if (!engine)
        return;
    cleanup_engine_registries(engine);
    delete engine;
}

const char* fastrules_engine_get_last_error(fastrules_engine_t engine) {
    if (!engine)
        return "Null engine pointer";
    return engine->last_error.c_str();
}

// ============================================================================
// Workflow Creation (In-Memory)
// ============================================================================

fastrules_workflow_t fastrules_workflow_create(fastrules_engine_t engine, int id, const char* description) {
    if (!engine) {
        return nullptr;
    }

    try {
        auto* workflow = new FastRulesWorkflow();
        workflow->workflow = std::make_unique<Workflow>();
        workflow->workflow->id = id;
        if (description) {
            workflow->workflow->description = description;
        }
        return workflow;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return nullptr;
    } catch (...) {
        set_error(engine, "Unknown error creating workflow");
        return nullptr;
    }
}

fastrules_error_t fastrules_workflow_add_rule(fastrules_engine_t engine, fastrules_workflow_t workflow, int id,
                                              const char* name, const char* expression, const char* action,
                                              const char* description, bool isActive) {
    if (!engine || !workflow) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    if (!expression) {
        set_error(engine, "Expression cannot be null");
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        auto rule = std::make_shared<Rule>();
        rule->id = id;
        if (name) {
            rule->name = name;
        } else {
            // Generate a name based on ID if not provided
            rule->name = "rule_" + std::to_string(id);
        }
        rule->expression = expression;
        if (action) {
            rule->action = action;
        }
        if (description) {
            rule->description = description;
        }
        rule->isActive = isActive;

        workflow->workflow->rules.push_back(rule);
        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_UNKNOWN;
    }
}

fastrules_error_t fastrules_workflow_set_rule_priority(fastrules_engine_t engine, fastrules_workflow_t workflow,
                                                       int rule_id, int priority) {
    if (!engine || !workflow) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        for (auto& rule : workflow->workflow->rules) {
            if (rule->id == rule_id) {
                rule->priority = priority;
                return FASTRULES_OK;
            }
        }
        set_error(engine, "Rule not found");
        return FASTRULES_ERROR_UNKNOWN;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_UNKNOWN;
    }
}

} // extern "C"

template<typename Dependency>
static fastrules_error_t set_dependency(fastrules_engine_t engine, fastrules_workflow_t workflow, int rule_id,
                                        std::optional<Dependency> Rule::* field, Dependency dependency) {
    for (auto& rule : workflow->workflow->rules) {
        if (rule->id == rule_id) {
            rule->dependsOnRuleId.reset();
            rule->dependsOnRuleName.reset();
            (*rule).*field = std::move(dependency);
            return FASTRULES_OK;
        }
    }
    set_error(engine, "Rule not found");
    return FASTRULES_ERROR_UNKNOWN;
}

extern "C" {

fastrules_error_t fastrules_workflow_set_rule_dependency(fastrules_engine_t engine, fastrules_workflow_t workflow,
                                                         int rule_id, int depends_on_id) {
    if (!engine || !workflow) {
        return FASTRULES_ERROR_NULL_PTR;
    }
    return set_dependency(engine, workflow, rule_id, &Rule::dependsOnRuleId, depends_on_id);
}

fastrules_error_t fastrules_workflow_set_rule_dependency_by_name(fastrules_engine_t engine,
                                                                 fastrules_workflow_t workflow, int rule_id,
                                                                 const char* depends_on_name) {
    if (!engine || !workflow || !depends_on_name) {
        return FASTRULES_ERROR_NULL_PTR;
    }
    try {
        return set_dependency(engine, workflow, rule_id, &Rule::dependsOnRuleName, std::string(depends_on_name));
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_UNKNOWN;
    }
}

// ============================================================================
// Type Registration (for complex objects like Customer)
// ============================================================================
// Type Registration (for complex objects like Customer)
// ============================================================================

// Store registered types per engine.
// Guarded by g_registry_mutex: the C API is callable from any thread and these
// are process-wide maps, so unsynchronised access is a data race.
static std::map<fastrules_engine_t, std::map<std::string, std::vector<std::pair<std::string, std::string>>>>
    g_registered_types;

// Protects g_registered_types and g_type_registry (declared further down).
static std::mutex& registry_mutex() {
    static std::mutex m;
    return m;
}

fastrules_error_t fastrules_engine_register_type(fastrules_engine_t engine, const char* type_name, const char* fields) {
    if (!engine || !type_name || !fields) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        std::vector<std::pair<std::string, std::string>> field_list;

        // Parse fields: "field1:type1;field2:type2"
        std::string fields_str(fields);
        size_t pos = 0;
        while (pos < fields_str.length()) {
            size_t sep = fields_str.find(';', pos);
            if (sep == std::string::npos)
                sep = fields_str.length();

            std::string field_def = fields_str.substr(pos, sep - pos);
            size_t colon = field_def.find(':');
            if (colon != std::string::npos) {
                std::string field_name = field_def.substr(0, colon);
                std::string field_type = field_def.substr(colon + 1);
                field_list.emplace_back(field_name, field_type);
            }
            pos = sep + 1;
        }

        // Store in global registry
        {
            std::lock_guard<std::mutex> lock(registry_mutex());
            g_registered_types[engine][type_name] = field_list;
        }

        // Also register with FastRules type system
        // This uses the C++ API to register the type
        // For now, we store it and use it when creating parameters
        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_UNKNOWN;
    }
}

fastrules_error_t fastrules_add_typed_param(fastrules_engine_t engine, const char* params, const char* name,
                                            const char* type_name, const char* fields_values, char** out_params) {
    if (!engine || !name || !type_name || !fields_values || !out_params) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    *out_params = nullptr;

    try {
        // Check if type is registered
        {
            std::lock_guard<std::mutex> lock(registry_mutex());
            auto it = g_registered_types.find(engine);
            if (it == g_registered_types.end() || it->second.find(type_name) == it->second.end()) {
                set_error(engine, "Type not registered");
                return FASTRULES_ERROR_UNKNOWN;
            }
        }

        // Build parameter string: "customer.age=25;customer.name=Alice"
        std::ostringstream oss;

        // Parse existing params
        std::string existing(params ? params : "");
        if (!existing.empty()) {
            oss << existing;
        }

        // Parse field values: "age=25;name=Alice"
        std::string fv_str(fields_values);
        size_t pos = 0;
        while (pos < fv_str.length()) {
            size_t sep = fv_str.find(';', pos);
            if (sep == std::string::npos)
                sep = fv_str.length();

            std::string fv = fv_str.substr(pos, sep - pos);
            size_t eq = fv.find('=');
            if (eq != std::string::npos) {
                std::string field = fv.substr(0, eq);
                std::string value = fv.substr(eq + 1);

                if (oss.tellp() > 0)
                    oss << ";";
                oss << name << "." << field << "=" << value;
            }
            pos = sep + 1;
        }

        *out_params = to_c_string(oss.str());
        if (!*out_params) {
            return FASTRULES_ERROR_MEMORY;
        }

        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_UNKNOWN;
    }
}

void fastrules_workflow_destroy(fastrules_workflow_t workflow) {
    delete workflow;
}

fastrules_error_t fastrules_workflow_compile(fastrules_engine_t engine, fastrules_workflow_t workflow) {
    if (!engine || !workflow) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        workflow->workflow->compile(*engine->engine);
        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_COMPILATION_FAILED;
    }
}

// ============================================================================
// Execution
// ============================================================================

fastrules_error_t fastrules_workflow_execute(fastrules_engine_t engine, fastrules_workflow_t workflow,
                                             const char* params_str, char** results) {
    if (!engine || !workflow || !results) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        // Parse parameters (format: "key=value;key2=value2")
        auto params = parse_params(params_str);

        // Execute
        auto results_vec = workflow->workflow->execute(*engine->engine, params);

        // Format results
        *results = format_results(results_vec);
        if (!*results) {
            return FASTRULES_ERROR_MEMORY;
        }

        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_EXECUTION_FAILED;
    }
}

fastrules_error_t fastrules_workflow_execute_parallel(fastrules_engine_t engine, fastrules_workflow_t workflow,
                                                      const char* params_str, char** results) {
    if (!engine || !workflow || !results) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        // Parse parameters
        auto params = parse_params(params_str);

        // Execute
        auto results_vec = workflow->workflow->executeParallel(*engine->engine, params);

        // Format results
        *results = format_results(results_vec);
        if (!*results) {
            return FASTRULES_ERROR_MEMORY;
        }

        return FASTRULES_OK;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_EXECUTION_FAILED;
    }
}

} // extern "C"

// @p rule is an id or a name.
template<typename IdOrName>
static fastrules_error_t execute_rule(fastrules_engine_t engine, fastrules_workflow_t workflow, const IdOrName& rule,
                                      const char* params_str, char** result) {
    try {
        *result = format_results({workflow->workflow->executeRule(*engine->engine, rule, parse_params(params_str))});
        return *result ? FASTRULES_OK : FASTRULES_ERROR_MEMORY;
    } catch (const std::exception& e) {
        set_error(engine, e.what());
        return FASTRULES_ERROR_EXECUTION_FAILED;
    }
}

extern "C" {

fastrules_error_t fastrules_workflow_execute_rule(fastrules_engine_t engine, fastrules_workflow_t workflow, int rule_id,
                                                  const char* params_str, char** result) {
    if (!engine || !workflow || !result) {
        return FASTRULES_ERROR_NULL_PTR;
    }
    return execute_rule(engine, workflow, rule_id, params_str, result);
}

fastrules_error_t fastrules_workflow_execute_rule_by_name(fastrules_engine_t engine, fastrules_workflow_t workflow,
                                                          const char* rule_name, const char* params_str,
                                                          char** result) {
    if (!engine || !workflow || !rule_name || !result) {
        return FASTRULES_ERROR_NULL_PTR;
    }
    return execute_rule<std::string>(engine, workflow, rule_name, params_str, result);
}

void fastrules_free(char* ptr) {
    std::free(ptr);
}

// ============================================================================
// Complex Object Support
// ============================================================================

// Internal structures for complex objects
struct FastRulesType {
    std::string name;
    std::vector<std::pair<std::string, std::string>> fields; // field_name -> type
};

struct FastRulesObject {
    fastrules_type_t type = nullptr;
    std::map<std::string, std::string> field_values; // field_name -> value_as_string
};

// Global type registry per engine
static std::map<fastrules_engine_t, std::map<std::string, std::shared_ptr<FastRulesType>>> g_type_registry;

// Erase all per-engine registry state on engine destruction (see forward
// declaration near the top of this file).
static void cleanup_engine_registries(fastrules_engine_t engine) {
    std::lock_guard<std::mutex> lock(registry_mutex());
    g_registered_types.erase(engine);
    g_type_registry.erase(engine);
}

fastrules_type_t fastrules_register_type(fastrules_engine_t engine, const char* type_name, const char* fields) {
    if (!engine || !type_name || !fields) {
        return nullptr;
    }

    try {
        auto type = std::make_shared<FastRulesType>();
        type->name = type_name;

        // Parse fields: "field1:type1;field2:type2"
        std::string fields_str(fields);
        size_t pos = 0;
        while (pos < fields_str.length()) {
            size_t sep = fields_str.find(';', pos);
            if (sep == std::string::npos)
                sep = fields_str.length();

            std::string field_def = fields_str.substr(pos, sep - pos);
            size_t colon = field_def.find(':');
            if (colon != std::string::npos) {
                std::string field_name = field_def.substr(0, colon);
                std::string field_type = field_def.substr(colon + 1);
                type->fields.emplace_back(field_name, field_type);
            }
            pos = sep + 1;
        }

        // Store in global registry
        auto type_ptr = type.get();
        {
            std::lock_guard<std::mutex> lock(registry_mutex());
            g_type_registry[engine][type_name] = type;
        }

        return type_ptr;
    } catch (...) {
        return nullptr;
    }
}

fastrules_object_t fastrules_object_create(fastrules_engine_t engine, fastrules_type_t type) {
    if (!engine || !type) {
        return nullptr;
    }

    try {
        auto obj = new FastRulesObject();
        obj->type = type;
        return obj;
    } catch (...) {
        return nullptr;
    }
}

fastrules_error_t fastrules_object_set_field(fastrules_engine_t engine, fastrules_object_t obj, const char* field_name,
                                             const char* value) {
    (void)engine; // Mark as unused - engine parameter for consistency
    if (!obj || !field_name || !value) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    try {
        obj->field_values[field_name] = value;
        return FASTRULES_OK;
    } catch (...) {
        return FASTRULES_ERROR_UNKNOWN;
    }
}

void fastrules_object_destroy(fastrules_engine_t engine, fastrules_object_t obj) {
    (void)engine; // Mark as unused - engine parameter for consistency
    delete obj;
}

fastrules_error_t fastrules_add_object_param(fastrules_engine_t engine, const char* existing_params,
                                             const char* param_name, fastrules_object_t obj, char** out_params) {
    if (!engine || !param_name || !obj || !out_params) {
        return FASTRULES_ERROR_NULL_PTR;
    }

    *out_params = nullptr;

    try {
        // Build parameter string from object fields
        std::ostringstream oss;

        // Include existing params
        if (existing_params && strlen(existing_params) > 0) {
            oss << existing_params << ";";
        }

        // Add object fields as prefixed parameters
        // e.g., "customer" + "age" = "customer.age=25"
        for (const auto& [field_name, value] : obj->field_values) {
            if (oss.tellp() > 0)
                oss << ";";
            oss << param_name << "." << field_name << "=" << value;
        }

        *out_params = to_c_string(oss.str());
        if (!*out_params) {
            return FASTRULES_ERROR_MEMORY;
        }

        return FASTRULES_OK;
    } catch (...) {
        return FASTRULES_ERROR_UNKNOWN;
    }
}

// ============================================================================
// Utility
// ============================================================================

const char* fastrules_get_version(void) {
    return FASTRULES_VERSION;
}

} // extern "C"

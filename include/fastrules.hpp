#pragma once

// Main public header for fastrules core
// NOTE: JSON loading is in the fastrules-json extension. Include <fastrules/json_loader.hpp> separately.

#include "fastrules/lua_engine.hpp"
#include "fastrules/rule.hpp"
#include "fastrules/rule_context.hpp"
#include "fastrules/rule_result.hpp"
#include "fastrules/rule_template.hpp"
#include "fastrules/workflow.hpp"
#include "fastrules/workflow_reloader.hpp"

// Version
#define FASTRULES_VERSION_MAJOR 0
#define FASTRULES_VERSION_MINOR 1
#define FASTRULES_VERSION_PATCH 0

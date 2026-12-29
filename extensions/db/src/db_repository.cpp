#include <algorithm>
#include <ctime>
#include <fastrules/db_bool.hpp>
#include <fastrules/db_repository.hpp>
#include <fastrules/detail/parse_value.hpp>
#include <unordered_map>

// The backends that FASTRULES_DB_BACKEND asks for
#ifdef FASTRULES_DB_SQLITE3
#include <soci/sqlite3/soci-sqlite3.h>
#endif
#ifdef FASTRULES_DB_POSTGRESQL
#include <soci/postgresql/soci-postgresql.h>
#endif
#ifdef FASTRULES_DB_MYSQL
#include <soci/mysql/soci-mysql.h>
#endif

// Windows-specific: Ensure DLLs are found by setting the DLL search path
#ifdef _WIN32
#include <filesystem>
#include <string>
#include <windows.h>

namespace {
struct WindowsDllPathSetup {
    WindowsDllPathSetup() {
        // Get the executable's directory
        wchar_t exePath[MAX_PATH];
        if (GetModuleFileNameW(NULL, exePath, MAX_PATH) != 0) {
            std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
            // Add the executable directory to the DLL search path
            SetDllDirectoryW(exeDir.wstring().c_str());
        }
    }
} windowsDllSetup;
} // namespace
#endif

namespace fastrules {
namespace ext {

namespace {

/// A transaction for loading something with several queries. All of them see the
/// database as it was at the first one, never half of what another connection saves.
class ReadTransaction {
  public:
    explicit ReadTransaction(soci::session& session) : transaction_(session) {
        // By default, PostgreSQL shows each query what was saved until then.
        if (session.get_backend_name() == "postgresql") {
            session << "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY";
        }
    }
    void finish() {
        transaction_.commit();
    }

  private:
    soci::transaction transaction_;
};

} // namespace

// ============================================================================
// DbRuleRepository
// ============================================================================

DbRuleRepository::DbRuleRepository(std::shared_ptr<soci::session> session) : session_(std::move(session)) {
    createSchema();
}

void DbRuleRepository::createSchema() {
    *session_ << "CREATE TABLE IF NOT EXISTS rules ("
                 "  id INT PRIMARY KEY,"
                 "  name TEXT,"
                 "  expression TEXT NOT NULL,"
                 "  action TEXT,"
                 "  description TEXT,"
                 "  is_active BOOLEAN DEFAULT TRUE,"
                 "  priority INT DEFAULT 0,"
                 "  timeout_ms INT,"
                 "  cache_duration_ms INT,"
                 "  depends_on_rule_name VARCHAR(255)," // By id: see rule_id_dependencies
                 "  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
                 "  updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP"
                 ")";

    *session_ << "CREATE TABLE IF NOT EXISTS rule_parameters ("
                 "  rule_id INT REFERENCES rules(id) ON DELETE CASCADE,"
                 "  param_name VARCHAR(255),"
                 "  param_order INT,"
                 "  PRIMARY KEY (rule_id, param_name)"
                 ")";

    // Child rules, at any depth, belong to the top-level rule they are saved
    // with. They have their own table so that existing databases need no
    // migration and child ids cannot clash with top-level rules. `seq` numbers
    // the children parent-first; parent_seq is -1 directly below the root.
    *session_ << "CREATE TABLE IF NOT EXISTS rule_children ("
                 "  root_rule_id INT NOT NULL,"
                 "  seq INT NOT NULL,"
                 "  parent_seq INT NOT NULL,"
                 "  id INT,"
                 "  name TEXT,"
                 "  expression TEXT NOT NULL,"
                 "  action TEXT,"
                 "  description TEXT,"
                 "  is_active BOOLEAN DEFAULT TRUE,"
                 "  priority INT DEFAULT 0,"
                 "  timeout_ms INT,"
                 "  cache_duration_ms INT,"
                 "  depends_on_rule_name VARCHAR(255),"
                 "  PRIMARY KEY (root_rule_id, seq)"
                 ")";

    // Dependencies by id, also in a table of their own so that existing databases
    // need no migration. seq is that of the child, or -1 for the root rule.
    *session_ << "CREATE TABLE IF NOT EXISTS rule_id_dependencies ("
                 "  root_rule_id INT NOT NULL,"
                 "  seq INT NOT NULL,"
                 "  depends_on_rule_id INT NOT NULL,"
                 "  PRIMARY KEY (root_rule_id, seq)"
                 ")";
}

void DbRuleRepository::save(const Rule& rule) {
    const std::lock_guard<std::mutex> lock(mutex_);

    soci::transaction tr(*session_);
    saveInTransaction(rule);
    tr.commit();
}

// Caller must hold a transaction, so that a rule is never stored without its children.
void DbRuleRepository::saveInTransaction(const Rule& rule) {
    // Check existence without calling exists() to avoid deadlock
    int count = 0;
    *session_ << "SELECT COUNT(*) FROM rules WHERE id = :id", soci::into(count), soci::use(rule.id);

    if (count > 0) {
        updateRule(rule);
    } else {
        insertRule(rule);
    }

    *session_ << "DELETE FROM rule_children WHERE root_rule_id = :id", soci::use(rule.id);
    *session_ << "DELETE FROM rule_id_dependencies WHERE root_rule_id = :id", soci::use(rule.id);
    insertIdDependency(rule.id, -1, rule);
    int seq = 0;
    insertChildren(rule.id, rule, -1, seq, 0);
}

void DbRuleRepository::insertIdDependency(int rootId, int seq, const Rule& rule) {
    if (rule.dependsOnRuleId.has_value()) {
        *session_ << "INSERT INTO rule_id_dependencies (root_rule_id, seq, depends_on_rule_id) "
                     "VALUES (:root, :seq, :dep)",
            soci::use(rootId), soci::use(seq), soci::use(*rule.dependsOnRuleId);
    }
}

void DbRuleRepository::insertChildren(int rootId, const Rule& parent, int parentSeq, int& seq, int depth) {
    if (depth > detail::kMaxRuleNestingDepth) {
        throw RuleException("Rule nesting exceeds the maximum supported depth of "
                            + std::to_string(detail::kMaxRuleNestingDepth));
    }
    for (const auto& child : parent.childRules) {
        if (!child) {
            continue;
        }
        const int childSeq = seq++;
        int timeoutMs = child->timeout.has_value() ? static_cast<int>(child->timeout->count()) : -1;
        int cacheMs = child->cacheDuration.has_value() ? static_cast<int>(child->cacheDuration->count()) : -1;
        std::string dependsOn = child->dependsOnRuleName.value_or("");
        DbBool isActive = child->isActive;

        *session_ << "INSERT INTO rule_children (root_rule_id, seq, parent_seq, id, name, expression, action, "
                     "description, is_active, priority, timeout_ms, cache_duration_ms, depends_on_rule_name) "
                     "VALUES (:root, :seq, :parent, :id, :name, :expr, :act, :desc, :active, :prio, :timeout, "
                     ":cache, :dep)",
            soci::use(rootId), soci::use(childSeq), soci::use(parentSeq), soci::use(child->id), soci::use(child->name),
            soci::use(child->expression), soci::use(child->action), soci::use(child->description), soci::use(isActive),
            soci::use(child->priority), soci::use(timeoutMs), soci::use(cacheMs), soci::use(dependsOn);

        insertIdDependency(rootId, childSeq, *child);
        insertChildren(rootId, *child, childSeq, seq, depth + 1);
    }
}

void DbRuleRepository::loadChildren(Rule& root) {
    std::unordered_map<int, int> dependencyIds; // by seq
    {
        soci::rowset<soci::row> rs = ((*session_).prepare << "SELECT seq, depends_on_rule_id "
                                                             "FROM rule_id_dependencies WHERE root_rule_id = :id",
                                      soci::use(root.id));
        for (auto& row : rs) {
            dependencyIds[row.get<int>(0)] = row.get<int>(1);
        }
    }
    if (const auto it = dependencyIds.find(-1); it != dependencyIds.end()) {
        root.dependsOnRuleId = it->second;
    }

    soci::rowset<soci::row> rs =
        ((*session_).prepare << "SELECT id, name, expression, action, description, is_active, priority, timeout_ms, "
                                "cache_duration_ms, depends_on_rule_name, seq, parent_seq "
                                "FROM rule_children WHERE root_rule_id = :id ORDER BY seq",
         soci::use(root.id));

    // Parents come before their children, so each one is already known.
    std::unordered_map<int, std::shared_ptr<Rule>> bySeq;
    for (auto& row : rs) {
        auto child = std::make_shared<Rule>(rowToRule(row));
        const int parentSeq = row.get<int>(11);
        bySeq[row.get<int>(10)] = child;
        if (const auto it = dependencyIds.find(row.get<int>(10)); it != dependencyIds.end()) {
            child->dependsOnRuleId = it->second;
        }
        if (parentSeq < 0) {
            root.childRules.push_back(child);
        } else if (auto parent = bySeq.find(parentSeq); parent != bySeq.end()) {
            child->parentRule = parent->second;
            parent->second->childRules.push_back(child);
        } else {
            throw RuleException("Child rule " + std::to_string(child->id) + " of rule " + std::to_string(root.id)
                                + " refers to a parent that is not in the database");
        }
    }
}

void DbRuleRepository::insertRule(const Rule& rule) {
    int timeoutMs = rule.timeout.has_value() ? static_cast<int>(rule.timeout->count()) : -1;
    int cacheMs = rule.cacheDuration.has_value() ? static_cast<int>(rule.cacheDuration->count()) : -1;
    std::string dependsOn = rule.dependsOnRuleName.has_value() ? rule.dependsOnRuleName.value() : "";
    DbBool isActive = rule.isActive;

    *session_ << "INSERT INTO rules (id, name, expression, action, description, is_active, priority, timeout_ms, "
                 "cache_duration_ms, depends_on_rule_name) "
                 "VALUES (:id, :name, :expr, :act, :desc, :active, :prio, :timeout, :cache, :dep)",
        soci::use(rule.id), soci::use(rule.name), soci::use(rule.expression), soci::use(rule.action),
        soci::use(rule.description), soci::use(isActive), soci::use(rule.priority), soci::use(timeoutMs),
        soci::use(cacheMs), soci::use(dependsOn);
}

void DbRuleRepository::updateRule(const Rule& rule) {
    int timeoutMs = rule.timeout.has_value() ? static_cast<int>(rule.timeout->count()) : -1;
    int cacheMs = rule.cacheDuration.has_value() ? static_cast<int>(rule.cacheDuration->count()) : -1;
    std::string dependsOn = rule.dependsOnRuleName.has_value() ? rule.dependsOnRuleName.value() : "";
    DbBool isActive = rule.isActive;

    *session_ << "UPDATE rules SET "
                 "  name = :name, expression = :expr, action = :act, description = :desc, is_active = :active, "
                 "  priority = :prio, timeout_ms = :timeout, cache_duration_ms = :cache, depends_on_rule_name = :dep, "
                 "  updated_at = CURRENT_TIMESTAMP "
                 "WHERE id = :id",
        soci::use(rule.name), soci::use(rule.expression), soci::use(rule.action), soci::use(rule.description),
        soci::use(isActive), soci::use(rule.priority), soci::use(timeoutMs), soci::use(cacheMs), soci::use(dependsOn),
        soci::use(rule.id);
}

std::optional<Rule> DbRuleRepository::findById(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ReadTransaction transaction(*session_);
    auto rule = findInTransaction(id);
    transaction.finish();
    return rule;
}

std::optional<Rule> DbRuleRepository::findInTransaction(int id) {
    std::optional<Rule> rule;
    {
        soci::rowset<soci::row> rs =
            ((*session_).prepare << "SELECT id, name, expression, action, description, is_active, priority, "
                                    "timeout_ms, cache_duration_ms, depends_on_rule_name "
                                    "FROM rules WHERE id = :id",
             soci::use(id));

        auto it = rs.begin();
        auto end = rs.end();
        if (it != end) {
            rule = rowToRule(*it);
        }
    }
    // Not all backends allow a second query while a rowset is open.
    if (rule.has_value()) {
        loadChildren(*rule);
    }
    return rule;
}

std::vector<Rule> DbRuleRepository::findAll() {
    const std::lock_guard<std::mutex> lock(mutex_);
    ReadTransaction transaction(*session_);

    std::vector<Rule> rules;
    {
        soci::rowset<soci::row> rs =
            ((*session_).prepare << "SELECT id, name, expression, action, description, is_active, priority, "
                                    "timeout_ms, cache_duration_ms, depends_on_rule_name FROM rules ORDER BY id");

        for (auto& row : rs) {
            rules.push_back(rowToRule(row));
        }
    }
    for (auto& rule : rules) {
        loadChildren(rule);
    }
    transaction.finish();
    return rules;
}

void DbRuleRepository::remove(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);

    soci::transaction tr(*session_);
    *session_ << "DELETE FROM rule_children WHERE root_rule_id = :id", soci::use(id);
    *session_ << "DELETE FROM rule_id_dependencies WHERE root_rule_id = :id", soci::use(id);
    *session_ << "DELETE FROM rules WHERE id = :id", soci::use(id);
    tr.commit();
}

bool DbRuleRepository::exists(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);

    int count = 0;
    *session_ << "SELECT COUNT(*) FROM rules WHERE id = :id", soci::into(count), soci::use(id);
    return count > 0;
}

size_t DbRuleRepository::count() {
    const std::lock_guard<std::mutex> lock(mutex_);

    size_t count = 0;
    *session_ << "SELECT COUNT(*) FROM rules", soci::into(count);
    return count;
}

void DbRuleRepository::clear() {
    const std::lock_guard<std::mutex> lock(mutex_);

    *session_ << "DELETE FROM rule_parameters";
    *session_ << "DELETE FROM rule_children";
    *session_ << "DELETE FROM rule_id_dependencies";
    *session_ << "DELETE FROM rules";
}

Rule DbRuleRepository::rowToRule(soci::row& row) {
    // Every nullable column is read with a default. soci::row::get<T>(i)
    // throws when the column is NULL, and rows written by anything other than
    // this repository (migrations, hand-written SQL, other tools) legitimately
    // contain NULLs in name/action/description/timeout/cache/depends_on.
    Rule rule;
    rule.id = row.get<int>(0, 0);
    rule.name = row.get<std::string>(1, "");
    rule.expression = row.get<std::string>(2, "");
    rule.action = row.get<std::string>(3, "");
    rule.description = row.get<std::string>(4, "");
    DbBool isActive;
    isActive = row.get<int>(5, 1) != 0;
    rule.isActive = isActive;
    rule.priority = row.get<int>(6, 0);

    int timeoutMs = row.get<int>(7, -1);
    if (timeoutMs >= 0)
        rule.timeout = std::chrono::milliseconds(timeoutMs);

    int cacheMs = row.get<int>(8, -1);
    if (cacheMs >= 0)
        rule.cacheDuration = std::chrono::milliseconds(cacheMs);

    std::string dependsOn = row.get<std::string>(9, "");
    if (!dependsOn.empty())
        rule.dependsOnRuleName = dependsOn;

    return rule;
}

// ============================================================================
// DbWorkflowRepository
// ============================================================================

DbWorkflowRepository::DbWorkflowRepository(std::shared_ptr<soci::session> session) : session_(std::move(session)) {
    createSchema();
}

void DbWorkflowRepository::createSchema() {
    // Its tables refer to those of the rules.
    DbRuleRepository{session_, DbRuleRepository::ExistingSchema{}}.createSchema();

    *session_ << "CREATE TABLE IF NOT EXISTS workflows ("
                 "  id INTEGER PRIMARY KEY,"
                 "  name TEXT,"
                 "  description TEXT,"
                 "  is_active BOOLEAN DEFAULT TRUE,"
                 "  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
                 "  updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP"
                 ")";

    *session_ << "CREATE TABLE IF NOT EXISTS workflow_rules ("
                 "  workflow_id INTEGER REFERENCES workflows(id) ON DELETE CASCADE,"
                 "  rule_id INTEGER REFERENCES rules(id) ON DELETE CASCADE,"
                 "  rule_order INT,"
                 "  PRIMARY KEY (workflow_id, rule_id)"
                 ")";
}

void DbWorkflowRepository::save(const Workflow& workflow) {
    const std::lock_guard<std::mutex> lock(mutex_);

    DbRuleRepository ruleRepo(session_, DbRuleRepository::ExistingSchema{});

    soci::transaction tr(*session_);

    int count = 0;
    *session_ << "SELECT COUNT(*) FROM workflows WHERE id = :id", soci::into(count), soci::use(workflow.id);

    if (count > 0) {
        DbBool isActive = workflow.isActive;
        *session_ << "UPDATE workflows SET "
                     "  name = :name, description = :desc, is_active = :active, updated_at = CURRENT_TIMESTAMP "
                     "WHERE id = :id",
            soci::use(workflow.name), soci::use(workflow.description), soci::use(isActive), soci::use(workflow.id);

        *session_ << "DELETE FROM workflow_rules WHERE workflow_id = :id", soci::use(workflow.id);
    } else {
        DbBool isActive = workflow.isActive;
        *session_ << "INSERT INTO workflows (id, name, description, is_active) "
                     "VALUES (:id, :name, :desc, :active)",
            soci::use(workflow.id), soci::use(workflow.name), soci::use(workflow.description), soci::use(isActive);
    }

    for (size_t i = 0; i < workflow.rules.size(); ++i) {
        const auto& rule = workflow.rules[i];
        // Save the rule itself too. Storing only the link meant that a rule
        // nobody had saved separately was missing after loading.
        ruleRepo.saveInTransaction(*rule);
        const int position = static_cast<int>(i);
        *session_ << "INSERT INTO workflow_rules (workflow_id, rule_id, rule_order) "
                     "VALUES (:wid, :rid, :rorder)",
            soci::use(workflow.id), soci::use(rule->id), soci::use(position);
    }

    tr.commit();
}

std::optional<Workflow> DbWorkflowRepository::findById(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ReadTransaction transaction(*session_);
    auto workflow = findInTransaction(id);
    transaction.finish();
    return workflow;
}

std::optional<Workflow> DbWorkflowRepository::findByName(const std::string& name) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ReadTransaction transaction(*session_);
    std::vector<int> ids;
    {
        soci::rowset<soci::row> rs =
            ((*session_).prepare << "SELECT id FROM workflows WHERE name = :name", soci::use(name));
        for (auto& row : rs) {
            ids.push_back(row.get<int>(0));
        }
    }
    if (ids.size() > 1) {
        throw RuleException("Several workflows are named '" + name + "'");
    }
    auto workflow = ids.empty() ? std::nullopt : findInTransaction(ids.front());
    transaction.finish();
    return workflow;
}

std::optional<Workflow> DbWorkflowRepository::findInTransaction(int id) {
    Workflow workflow;
    {
        soci::rowset<soci::row> rs =
            ((*session_).prepare << "SELECT id, name, description, is_active FROM workflows WHERE id = :id",
             soci::use(id));
        auto it = rs.begin();
        auto end = rs.end();
        if (it == end) {
            return std::nullopt;
        }
        workflow.id = it->get<int>(0);
        workflow.name = it->get<std::string>(1, "");
        workflow.description = it->get<std::string>(2, "");
        workflow.isActive = it->get<int>(3, 1) != 0;
    }
    {
        soci::rowset<soci::row> rs =
            ((*session_).prepare
                 << "SELECT r.id, r.name, r.expression, r.action, r.description, r.is_active, r.priority, "
                    "       r.timeout_ms, r.cache_duration_ms, r.depends_on_rule_name "
                    "FROM rules r "
                    "JOIN workflow_rules wr ON wr.rule_id = r.id "
                    "WHERE wr.workflow_id = :wid "
                    "ORDER BY wr.rule_order",
             soci::use(id));
        for (auto& row : rs) {
            workflow.rules.push_back(std::make_shared<Rule>(DbRuleRepository::rowToRule(row)));
        }
    }
    DbRuleRepository ruleRepo(session_, DbRuleRepository::ExistingSchema{});
    for (const auto& rule : workflow.rules) {
        ruleRepo.loadChildren(*rule);
        for (const auto& child : rule->childRules) {
            child->parentRule = rule;
        }
    }
    return workflow;
}

std::vector<Workflow> DbWorkflowRepository::findAll() {
    const std::lock_guard<std::mutex> lock(mutex_);
    ReadTransaction transaction(*session_);

    std::vector<int> ids;
    {
        soci::rowset<soci::row> rs = ((*session_).prepare << "SELECT id FROM workflows ORDER BY id");
        for (auto& row : rs) {
            ids.push_back(row.get<int>(0));
        }
    }

    std::vector<Workflow> workflows;
    workflows.reserve(ids.size());
    for (const int id : ids) {
        if (auto workflow = findInTransaction(id)) {
            workflows.push_back(*std::move(workflow));
        }
    }
    transaction.finish();
    return workflows;
}

void DbWorkflowRepository::remove(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);

    soci::transaction transaction(*session_);
    *session_ << "DELETE FROM workflow_rules WHERE workflow_id = :id", soci::use(id);
    *session_ << "DELETE FROM workflows WHERE id = :id", soci::use(id);
    transaction.commit();
}

bool DbWorkflowRepository::exists(int id) {
    const std::lock_guard<std::mutex> lock(mutex_);

    int count = 0;
    *session_ << "SELECT COUNT(*) FROM workflows WHERE id = :id", soci::into(count), soci::use(id);
    return count > 0;
}

size_t DbWorkflowRepository::count() {
    const std::lock_guard<std::mutex> lock(mutex_);

    size_t count = 0;
    *session_ << "SELECT COUNT(*) FROM workflows", soci::into(count);
    return count;
}

void DbWorkflowRepository::clear() {
    const std::lock_guard<std::mutex> lock(mutex_);

    *session_ << "DELETE FROM workflow_rules";
    *session_ << "DELETE FROM workflows";
}

// ============================================================================
// DbVersionRepository
// ============================================================================

DbVersionRepository::DbVersionRepository(std::shared_ptr<soci::session> session) : session_(std::move(session)) {
    createSchema();
}

void DbVersionRepository::createSchema() {
    DbRuleRepository{session_, DbRuleRepository::ExistingSchema{}}.createSchema();

    *session_ << "CREATE TABLE IF NOT EXISTS rule_versions ("
                 "  version_id VARCHAR(255),"
                 "  rule_id INTEGER,"
                 "  expression TEXT,"
                 "  action TEXT,"
                 "  priority INT,"
                 "  is_active BOOLEAN,"
                 "  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
                 "  author VARCHAR(255),"
                 "  change_summary TEXT,"
                 "  parent_version_id VARCHAR(255),"
                 "  PRIMARY KEY (version_id, rule_id)"
                 ")";

    // The whole rule of a version, with its child rules. In a table of its own so that
    // existing databases need no migration. The rule itself has seq 0 and parent_seq -1;
    // version_no counts the versions of a rule.
    *session_ << "CREATE TABLE IF NOT EXISTS rule_version_rules ("
                 "  version_id VARCHAR(255) NOT NULL,"
                 "  rule_id INTEGER NOT NULL,"
                 "  seq INT NOT NULL,"
                 "  parent_seq INT NOT NULL,"
                 "  version_no INT NOT NULL,"
                 "  id INT,"
                 "  name TEXT,"
                 "  expression TEXT NOT NULL,"
                 "  action TEXT,"
                 "  description TEXT,"
                 "  is_active BOOLEAN DEFAULT TRUE,"
                 "  priority INT DEFAULT 0,"
                 "  timeout_ms INT,"
                 "  cache_duration_ms INT,"
                 "  depends_on_rule_name VARCHAR(255),"
                 "  depends_on_rule_id INT,"
                 "  PRIMARY KEY (version_id, rule_id, seq)"
                 ")";
}

void DbVersionRepository::saveVersion(const RuleVersion& version, int ruleId) {
    const std::lock_guard<std::mutex> lock(mutex_);
    insertVersion(version, ruleId);
}

void DbVersionRepository::insertVersion(const RuleVersion& version, int ruleId) {
    DbBool isActive = version.isActive;
    // Keep the version's own time. The column default would replace it with the
    // time of saving. A version without a time counts as created now.
    const auto created = version.createdAt == std::chrono::system_clock::time_point{} ? std::chrono::system_clock::now()
                                                                                      : version.createdAt;
    const std::tm createdAt = detail::toUtc(created);
    *session_ << "INSERT INTO rule_versions (version_id, rule_id, expression, action, priority, is_active, "
                 "created_at, author, change_summary, parent_version_id) "
                 "VALUES (:vid, :rid, :expr, :act, :prio, :active, :created, :author, :summary, :parent)",
        soci::use(version.versionId), soci::use(ruleId), soci::use(version.expression), soci::use(version.action),
        soci::use(version.priority), soci::use(isActive), soci::use(createdAt), soci::use(version.author),
        soci::use(version.changeSummary), soci::use(version.parentVersionId);
}

std::string DbVersionRepository::saveRule(const Rule& rule, const std::string& author,
                                          const std::string& changeSummary) {
    const std::lock_guard<std::mutex> lock(mutex_);
    soci::transaction transaction(*session_);
    DbRuleRepository rules(session_, DbRuleRepository::ExistingSchema{});

    if (selectVersions(rule.id).empty()) {
        if (const auto original = rules.findInTransaction(rule.id)) {
            record(*original, "", "Before the first recorded change");
        }
    }
    rules.saveInTransaction(rule);
    const std::string versionId = record(rule, author, changeSummary);
    transaction.commit();
    return versionId;
}

Rule DbVersionRepository::restoreVersion(int ruleId, const std::string& versionId, const std::string& author) {
    const std::lock_guard<std::mutex> lock(mutex_);
    soci::transaction transaction(*session_);
    DbRuleRepository rules(session_, DbRuleRepository::ExistingSchema{});

    const auto versions = selectVersions(ruleId);
    const auto version =
        std::find_if(versions.begin(), versions.end(), [&](const auto& v) { return v.versionId == versionId; });
    if (version == versions.end()) {
        throw RuleException("Rule " + std::to_string(ruleId) + " has no version '" + versionId + "'");
    }
    auto rule = loadTree(ruleId, versionId);
    if (!rule.has_value()) {
        rule = rules.findInTransaction(ruleId).value_or(Rule{});
        rule->id = ruleId;
        rule->expression = version->expression;
        rule->action = version->action;
        rule->priority = version->priority;
        rule->isActive = version->isActive;
    }
    rules.saveInTransaction(*rule);
    record(*rule, author, "Restored " + versionId);
    transaction.commit();
    return *std::move(rule);
}

std::string DbVersionRepository::record(const Rule& rule, const std::string& author, const std::string& changeSummary) {
    const auto versions = selectVersions(rule.id);
    int number = 0;
    *session_ << "SELECT COALESCE(MAX(version_no), 0) FROM rule_version_rules WHERE rule_id = :id", soci::into(number),
        soci::use(rule.id);

    RuleVersion version;
    do { // saveVersion() may have used the name
        version.versionId = "v" + std::to_string(++number);
    } while (std::any_of(versions.begin(), versions.end(),
                         [&](const auto& other) { return other.versionId == version.versionId; }));
    version.expression = rule.expression;
    version.action = rule.action;
    version.priority = rule.priority;
    version.isActive = rule.isActive;
    version.author = author;
    version.changeSummary = changeSummary;
    version.parentVersionId = versions.empty() ? "" : versions.front().versionId;
    insertVersion(version, rule.id);
    int seq = 0;
    insertTree(version.versionId, rule.id, number, rule, -1, seq, 0);
    return version.versionId;
}

void DbVersionRepository::insertTree(const std::string& versionId, int ruleId, int number, const Rule& rule,
                                     int parentSeq, int& seq, int depth) {
    if (depth > detail::kMaxRuleNestingDepth) {
        throw RuleException("Rule nesting exceeds the maximum supported depth of "
                            + std::to_string(detail::kMaxRuleNestingDepth));
    }
    const int ownSeq = seq++;
    const int timeoutMs = rule.timeout.has_value() ? static_cast<int>(rule.timeout->count()) : -1;
    const int cacheMs = rule.cacheDuration.has_value() ? static_cast<int>(rule.cacheDuration->count()) : -1;
    const std::string dependsOn = rule.dependsOnRuleName.value_or("");
    int dependsOnId = rule.dependsOnRuleId.value_or(0);
    soci::indicator hasDependencyId = rule.dependsOnRuleId.has_value() ? soci::i_ok : soci::i_null;
    const DbBool isActive = rule.isActive;

    *session_ << "INSERT INTO rule_version_rules (version_id, rule_id, seq, parent_seq, version_no, id, name, "
                 "expression, action, description, is_active, priority, timeout_ms, cache_duration_ms, "
                 "depends_on_rule_name, depends_on_rule_id) "
                 "VALUES (:vid, :rid, :seq, :parent, :number, :id, :name, :expr, :act, :desc, :active, :prio, "
                 ":timeout, :cache, :dep, :depid)",
        soci::use(versionId), soci::use(ruleId), soci::use(ownSeq), soci::use(parentSeq), soci::use(number),
        soci::use(rule.id), soci::use(rule.name), soci::use(rule.expression), soci::use(rule.action),
        soci::use(rule.description), soci::use(isActive), soci::use(rule.priority), soci::use(timeoutMs),
        soci::use(cacheMs), soci::use(dependsOn), soci::use(dependsOnId, hasDependencyId);

    for (const auto& child : rule.childRules) {
        if (child) {
            insertTree(versionId, ruleId, number, *child, ownSeq, seq, depth + 1);
        }
    }
}

std::optional<Rule> DbVersionRepository::loadTree(int ruleId, const std::string& versionId) {
    soci::rowset<soci::row> rs =
        ((*session_).prepare << "SELECT id, name, expression, action, description, is_active, priority, timeout_ms, "
                                "cache_duration_ms, depends_on_rule_name, seq, parent_seq, depends_on_rule_id "
                                "FROM rule_version_rules WHERE rule_id = :rid AND version_id = :vid ORDER BY seq",
         soci::use(ruleId), soci::use(versionId));

    // Parents come before their children.
    std::unordered_map<int, std::shared_ptr<Rule>> bySeq;
    for (auto& row : rs) {
        auto rule = std::make_shared<Rule>(DbRuleRepository::rowToRule(row));
        if (row.get_indicator(12) != soci::i_null) {
            rule->dependsOnRuleId = row.get<int>(12);
        }
        bySeq[row.get<int>(10)] = rule;
        if (const auto parent = bySeq.find(row.get<int>(11)); parent != bySeq.end()) {
            parent->second->childRules.push_back(rule);
        }
    }
    const auto root = bySeq.find(0);
    return root == bySeq.end() ? std::nullopt : std::optional(*root->second);
}

std::vector<RuleVersion> DbVersionRepository::findVersionsForRule(int ruleId) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return selectVersions(ruleId);
}

/// Newest first. The number decides between versions of the same second; those from
/// saveVersion() have none.
std::vector<RuleVersion> DbVersionRepository::selectVersions(int ruleId) {
    std::vector<RuleVersion> versions;
    soci::rowset<soci::row> rs =
        ((*session_).prepare << "SELECT v.version_id, v.expression, v.action, v.priority, v.is_active, v.created_at, "
                                "v.author, v.change_summary, v.parent_version_id "
                                "FROM rule_versions v LEFT JOIN rule_version_rules r "
                                "ON r.version_id = v.version_id AND r.rule_id = v.rule_id AND r.seq = 0 "
                                "WHERE v.rule_id = :rid "
                                "ORDER BY v.created_at DESC, COALESCE(r.version_no, 0) DESC",
         soci::use(ruleId));

    for (auto& row : rs) {
        versions.push_back(rowToVersion(row, ruleId));
    }
    return versions;
}

std::optional<RuleVersion> DbVersionRepository::findVersion(int ruleId, const std::string& versionId) {
    const std::lock_guard<std::mutex> lock(mutex_);

    soci::rowset<soci::row> rs =
        ((*session_).prepare << "SELECT version_id, expression, action, priority, is_active, created_at, author, "
                                "change_summary, parent_version_id "
                                "FROM rule_versions WHERE rule_id = :rid AND version_id = :vid",
         soci::use(ruleId), soci::use(versionId));

    auto it = rs.begin();
    auto end = rs.end();
    if (it != end) {
        return rowToVersion(*it, ruleId);
    }
    return std::nullopt;
}

/// Read a UTC timestamp column; NULL gives a default-constructed time. Backends
/// differ: some return a calendar time, SQLite returns "2026-01-31 12:00:00".
static std::chrono::system_clock::time_point readUtc(soci::row& row, std::size_t column) {
    if (row.get_indicator(column) == soci::i_null) {
        return {};
    }
    if (row.get_properties(column).get_data_type() == soci::dt_date) {
        return detail::fromUtc(row.get<std::tm>(column));
    }
    const auto text = row.get<std::string>(column);
    std::string iso = text.substr(0, 19); // without fractions of a second
    if (iso.size() == 19) {
        iso[10] = 'T';
    }
    const auto time = detail::parseUtc(iso + "Z");
    if (!time.has_value()) {
        throw RuleException("Cannot read the timestamp '" + text + "' in the database");
    }
    return *time;
}

// Shared row -> RuleVersion mapping. Nullable columns are read with defaults
// (soci::row::get<T>(i) throws on NULL), and created_at (column 5) is now
// carried across - it was previously dropped, leaving createdAt default-
// constructed and making getVersionAt() time queries meaningless.
RuleVersion DbVersionRepository::rowToVersion(soci::row& row, int ruleId) {
    RuleVersion rv;
    rv.versionId = row.get<std::string>(0, "");
    rv.ruleName = std::to_string(ruleId);
    rv.expression = row.get<std::string>(1, "");
    rv.action = row.get<std::string>(2, "");
    rv.priority = row.get<int>(3, 0);
    rv.isActive = row.get<int>(4, 1) != 0;
    rv.createdAt = readUtc(row, 5);
    rv.author = row.get<std::string>(6, "");
    rv.changeSummary = row.get<std::string>(7, "");
    rv.parentVersionId = row.get<std::string>(8, "");
    return rv;
}

void DbVersionRepository::removeAllVersionsForRule(int ruleId) {
    const std::lock_guard<std::mutex> lock(mutex_);

    soci::transaction transaction(*session_);
    *session_ << "DELETE FROM rule_versions WHERE rule_id = :rid", soci::use(ruleId);
    *session_ << "DELETE FROM rule_version_rules WHERE rule_id = :rid", soci::use(ruleId);
    transaction.commit();
}

// ============================================================================
// DbConnectionFactory
// ============================================================================

std::shared_ptr<soci::session> DbConnectionFactory::create(const std::string& backend,
                                                           const std::string& connectionString) {
    // Use the backends we link with directly. SOCI would look for them as separate
    // files, which it often cannot find.
#ifdef FASTRULES_DB_SQLITE3
    if (backend == "sqlite3") {
        return std::make_shared<soci::session>(*soci::factory_sqlite3(), connectionString);
    }
#endif
#ifdef FASTRULES_DB_POSTGRESQL
    if (backend == "postgresql") {
        return std::make_shared<soci::session>(*soci::factory_postgresql(), connectionString);
    }
#endif
#ifdef FASTRULES_DB_MYSQL
    if (backend == "mysql") {
        return std::make_shared<soci::session>(*soci::factory_mysql(), connectionString);
    }
#endif
    return std::make_shared<soci::session>(backend, connectionString);
}

void DbConnectionFactory::initializeSchema(const std::shared_ptr<soci::session>& session) {
    DbRuleRepository ruleRepo(session);
    DbWorkflowRepository wfRepo(session);
    DbVersionRepository verRepo(session);
}

} // namespace ext
} // namespace fastrules

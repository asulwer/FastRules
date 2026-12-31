#pragma once

#include <fastrules/db_bool.hpp>
#include <fastrules/repository.hpp>
#include <memory>
#include <mutex>
#include <soci/soci.h>
#include <string>

namespace fastrules {
namespace ext {

/**
 * Database-backed implementation of IRuleRepository using SOCI.
 *
 * Supports the databases it was built for: see FASTRULES_DB_BACKEND.
 *
 * Every call uses a transaction of its own, so do not call it inside one. Repositories
 * that share a session must not be used at the same time; give each thread its own.
 *
 * Connection string format (backend-specific):
 *   PostgreSQL: "dbname=rules host=localhost user=fastrules password=***"
 *   MySQL:      "db=rules user=fastrules password=***"
 *   SQLite:     "rules.db"
 *   SQL Server: "Driver={ODBC Driver 18 for SQL Server};Server=localhost;Database=rules;UID=fastrules;PWD=***"
 */
class DbRuleRepository : public IRuleRepository {
  public:
    /**
     * Construct with SOCI session.
     * The session must already be connected to the database.
     */
    explicit DbRuleRepository(std::shared_ptr<soci::session> session);
    ~DbRuleRepository() override = default;

    void save(const Rule& rule) override;
    std::optional<Rule> findById(int id) override;
    std::vector<Rule> findAll() override;
    void remove(int id) override;
    bool exists(int id) override;
    size_t count() override;

    /**
     * Create the database schema if it doesn't exist.
     * Safe to call multiple times (idempotent).
     */
    void createSchema();

    /**
     * Delete all rules. Use with caution.
     */
    void clear();

    /**
     * Get the underlying SOCI session.
     */
    soci::session& session() {
        return *session_;
    }

  private:
    struct ExistingSchema {};
    /// For use inside another repository, which has created the tables.
    DbRuleRepository(std::shared_ptr<soci::session> session, ExistingSchema) : session_(std::move(session)) {}

    std::shared_ptr<soci::session> session_;
    std::mutex mutex_; // A session can only be used by one thread at a time

    static Rule rowToRule(soci::row& row);
    void insertRule(const Rule& rule);
    void updateRule(const Rule& rule);

    /// Save a rule and its children; the caller holds the transaction.
    void saveInTransaction(const Rule& rule);
    void insertChildren(int rootId, const Rule& parent, int parentSeq, int& seq, int depth);
    void insertIdDependency(int rootId, int seq, const Rule& rule);
    /// Add the stored children to a rule read by rowToRule().
    void loadChildren(Rule& root);
    std::optional<Rule> findInTransaction(int id);

    friend class DbWorkflowRepository;
    friend class DbVersionRepository;
};

/**
 * Database-backed implementation of IWorkflowRepository using SOCI.
 */
class DbWorkflowRepository : public IWorkflowRepository {
  public:
    explicit DbWorkflowRepository(std::shared_ptr<soci::session> session);
    ~DbWorkflowRepository() override = default;

    void save(const Workflow& workflow) override;
    std::optional<Workflow> findById(int id) override;
    std::vector<Workflow> findAll() override;
    std::optional<Workflow> findByName(const std::string& name) override;
    void remove(int id) override;
    bool exists(int id) override;
    size_t count() override;

    void createSchema();
    void clear();
    soci::session& session() {
        return *session_;
    }

  private:
    /// Load a workflow; the caller holds mutex_ and a transaction.
    std::optional<Workflow> findInTransaction(int id);

    std::shared_ptr<soci::session> session_;
    std::mutex mutex_;
};

/**
 * Database-backed implementation of IVersionRepository using SOCI.
 *
 * To edit rules so that every change can be undone, save them with saveRule() and
 * bring back an earlier version with restoreVersion().
 */
class DbVersionRepository : public IVersionRepository {
  public:
    explicit DbVersionRepository(std::shared_ptr<soci::session> session);
    ~DbVersionRepository() override = default;

    void saveVersion(const RuleVersion& version, int ruleId) override;
    std::vector<RuleVersion> findVersionsForRule(int ruleId) override;
    std::optional<RuleVersion> findVersion(int ruleId, const std::string& versionId) override;
    void removeAllVersionsForRule(int ruleId) override;

    /**
     * Save a rule, with its child rules, and record the result as a new version.
     *
     * The first time, the rule that is in the database is recorded as well, so that
     * it can be brought back too. All of it is one transaction.
     *
     * @return The id of the new version: "v1", "v2" and so on
     */
    std::string saveRule(const Rule& rule, const std::string& author = "", const std::string& changeSummary = "");

    /**
     * Make an earlier version of a rule the current one, and record that as a new version.
     *
     * Versions from saveRule() bring back the whole rule. Those from saveVersion() only
     * have the expression, action, priority and active state; the rest stays as it is.
     *
     * @return The restored rule
     * @throws RuleException if the rule has no such version
     */
    Rule restoreVersion(int ruleId, const std::string& versionId, const std::string& author = "");

    void createSchema();
    soci::session& session() {
        return *session_;
    }

  private:
    std::string record(const Rule& rule, const std::string& author, const std::string& changeSummary);
    void insertTree(const std::string& versionId, int ruleId, int number, const Rule& rule, int parentSeq, int& seq,
                    int depth);
    std::optional<Rule> loadTree(int ruleId, const std::string& versionId);
    void insertVersion(const RuleVersion& version, int ruleId);
    std::vector<RuleVersion> selectVersions(int ruleId);

    /// Map a result row to a RuleVersion, tolerating NULL columns.
    static RuleVersion rowToVersion(soci::row& row, int ruleId);

    std::shared_ptr<soci::session> session_;
    std::mutex mutex_;
};

/**
 * Convenience factory for creating database connections.
 */
class DbConnectionFactory {
  public:
    /**
     * Create a SOCI session for the given backend.
     * Backend: "sqlite3", "postgresql", "mysql" or "odbc", which is for SQL Server
     */
    static std::shared_ptr<soci::session> create(const std::string& backend, const std::string& connectionString);

    /**
     * Create all repositories for a given session.
     * Also creates schema if needed.
     */
    static void initializeSchema(const std::shared_ptr<soci::session>& session);
};

} // namespace ext
} // namespace fastrules

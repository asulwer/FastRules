#pragma once

#include <fastrules/repository.hpp>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>

namespace fastrules {
namespace ext {

/**
 * JSON file-based implementation of IRuleRepository.
 *
 * Stores rules in a single JSON file as an array. Child rules are stored inside
 * their parent; findAll(), findById() and count() only look at the top level:
 * [
 *   {
 *     "id": 1,
 *     "name": "adult",
 *     "expression": "age >= 18",
 *     "action": "eligible = true",
 *     "isActive": true,
 *     "priority": 0,
 *     "timeout": 100,
 *     "dependsOn": "other-rule",
 *     "childRules": [{"id": 2, "expression": "age ~= nil"}]
 *   }
 * ]
 *
 * The constructor throws std::runtime_error if the file exists but is not a JSON
 * array. Reading a rule throws RuleException if it holds a bad value.
 */
class JsonRuleRepository : public IRuleRepository {
  public:
    explicit JsonRuleRepository(const std::filesystem::path& filepath);
    ~JsonRuleRepository() override;

    void save(const Rule& rule) override;
    std::optional<Rule> findById(int id) override;
    std::vector<Rule> findAll() override;
    void remove(int id) override;
    bool exists(int id) override;
    size_t count() override;

    /**
     * Force immediate write to disk.
     * By default, saves are batched and written on destruction.
     */
    void flush();

    /**
     * Get the file path being used.
     */
    std::filesystem::path filepath() const {
        return filepath_;
    }

  private:
    std::filesystem::path filepath_;
    nlohmann::json data_;
    bool dirty_ = false;
    mutable std::mutex mutex_;

    void load();
    void write();
    // Insert the rule JSON, or replace the existing entry with the same id.
    // Caller must hold mutex_.
    void upsert(nlohmann::json&& item);
    nlohmann::json ruleToJson(const Rule& rule) const;
    Rule jsonToRule(const nlohmann::json& j) const;
};

/**
 * JSON file-based implementation of IWorkflowRepository.
 */
class JsonWorkflowRepository : public IWorkflowRepository {
  public:
    explicit JsonWorkflowRepository(const std::filesystem::path& filepath);
    ~JsonWorkflowRepository() override = default;

    void save(const Workflow& workflow) override;
    std::optional<Workflow> findById(int id) override;
    std::vector<Workflow> findAll() override;
    void remove(int id) override;
    bool exists(int id) override;
    size_t count() override;

    void flush();
    std::filesystem::path filepath() const {
        return filepath_;
    }

  private:
    std::filesystem::path filepath_;
    nlohmann::json data_;
    bool dirty_ = false;

    void load();
    void write();
};

} // namespace ext
} // namespace fastrules

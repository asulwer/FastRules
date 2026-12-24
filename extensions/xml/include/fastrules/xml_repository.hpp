#pragma once

#include <fastrules/repository.hpp>
#include <filesystem>
#include <mutex>
#include <pugixml.hpp>

namespace fastrules {
namespace ext {

/**
 * XML file-based implementation of IRuleRepository.
 *
 * Stores rules in XML format. Child rules are stored inside their parent;
 * findAll(), findById() and count() only look at the top level:
 * <?xml version="1.0"?>
 * <rules>
 *   <rule id="1" name="adult" isActive="true" priority="0" timeout="100" dependsOn="other-rule">
 *     <expression>age >= 18</expression>
 *     <action>eligible = true</action>
 *     <childRules>
 *       <rule id="2"><expression>age ~= nil</expression></rule>
 *     </childRules>
 *   </rule>
 * </rules>
 *
 * The constructor throws std::runtime_error if the file exists but is not XML
 * with a <rules> root. Reading a rule throws RuleException if it holds a bad value.
 */
class XmlRuleRepository : public IRuleRepository {
  public:
    explicit XmlRuleRepository(const std::filesystem::path& filepath);

    /// Flushes pending changes, matching JsonRuleRepository's contract.
    /// Without this, remove() (which only marks the document dirty) was lost
    /// unless the caller happened to call flush() explicitly.
    ~XmlRuleRepository() override;

    void save(const Rule& rule) override;
    std::optional<Rule> findById(int id) override;
    std::vector<Rule> findAll() override;
    void remove(int id) override;
    bool exists(int id) override;
    size_t count() override;

    void flush();
    std::filesystem::path filepath() const {
        return filepath_;
    }

    /**
     * Export to string (useful for debugging or transmission).
     */
    std::string toString() const;

  private:
    std::filesystem::path filepath_;
    pugi::xml_document doc_;
    bool dirty_ = false;
    mutable std::mutex mutex_;

    void load();
    void write();
    void ruleToXml(const Rule& rule, pugi::xml_node& parent) const;
    Rule xmlToRule(const pugi::xml_node& node) const;
};

/**
 * XML file-based implementation of IWorkflowRepository.
 */
class XmlWorkflowRepository : public IWorkflowRepository {
  public:
    explicit XmlWorkflowRepository(const std::filesystem::path& filepath);
    ~XmlWorkflowRepository() override = default;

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
    pugi::xml_document doc_;
    bool dirty_ = false;

    void load();
    void write();
};

} // namespace ext
} // namespace fastrules

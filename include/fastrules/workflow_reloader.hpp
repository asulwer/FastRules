/**
 * @file workflow_reloader.hpp
 * @brief Replace a workflow's rules from a file while the app is running
 */

#pragma once

#include "fastrules/rule.hpp"
#include "fastrules/rule_result.hpp"
#include "fastrules/workflow.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace fastrules {

class LuaEngine;

/**
 * @brief Keeps a compiled workflow up to date with a file
 *
 * A changed file is loaded and compiled separately, and then replaces the
 * current workflow in one step. Runs in progress finish with the rules they
 * started with. If the new file does not load, validate or compile, the current
 * workflow stays in use and the error is reported.
 *
 * Core does not read rule files itself: pass the loader of the JSON or XML
 * extension, or your own.
 *
 * @code
 * WorkflowReloader rules("rules.json", JsonLoader::loadWorkflowFromFile, engine,
 *                        {.onReload = [] { std::cout << "New rules\n"; },
 *                         .onError = [](const std::string& error) { std::cerr << error << "\n"; }});
 * rules.watch();
 * auto results = rules.execute(parameters); // from any thread
 * @endcode
 *
 * The file is checked at an interval instead of through system notifications, so
 * watching also survives the folder being deleted and created again.
 */
class WorkflowReloader {
  public:
    /// Loads a workflow from a path; throws if that fails.
    using Loader = std::function<Workflow(const std::string& path)>;

    /// Called after a reload, on the thread that did it: the watching thread, or
    /// the caller of reload(). Must not destroy the reloader.
    struct Callbacks {
        std::function<void()> onReload;                        ///< New rules are in use
        std::function<void(const std::string& error)> onError; ///< The old rules stay in use
    };

    /**
     * @brief Load and compile the workflow for the first time
     *
     * @param path The rule file
     * @param loader Loads the file, for example JsonLoader::loadWorkflowFromFile
     * @param engine Its registered types and actions are copied for the workflow
     * @param callbacks Optional notifications
     * @throws Whatever loading, validating or compiling throws. Without a first
     *         workflow there is nothing to keep using.
     */
    WorkflowReloader(std::string path, Loader loader, const LuaEngine& engine, Callbacks callbacks);
    WorkflowReloader(std::string path, Loader loader, const LuaEngine& engine);

    /// Stops watching, and waits for a reload in progress.
    ~WorkflowReloader();

    WorkflowReloader(const WorkflowReloader&) = delete;
    WorkflowReloader& operator=(const WorkflowReloader&) = delete;
    WorkflowReloader(WorkflowReloader&&) = delete;
    WorkflowReloader& operator=(WorkflowReloader&&) = delete;

    /// @brief Execute the current workflow. Safe to call from several threads.
    std::vector<RuleResult> execute(const std::vector<RuleParameter>& parameters,
                                    const std::stop_token& stopToken = {}) const;

    /// @brief The current workflow. It stays usable after a reload, with its old
    /// rules. Do not edit it: other threads may be executing it.
    [[nodiscard]] std::shared_ptr<Workflow> current() const;

    /**
     * @brief Load the file now, whether or not it changed
     * @return true if the new rules are in use, false if the old ones were kept
     */
    bool reload();

    /**
     * @brief Start checking the file for changes in the background
     *
     * A change is loaded once the file has stayed the same for one interval, so
     * that a file still being written is not read halfway.
     *
     * @param interval Time between checks; must be greater than zero
     */
    void watch(std::chrono::milliseconds interval = std::chrono::milliseconds(500));

    /// @brief Stop checking. Not from a callback.
    void stopWatching();

  private:
    /// What tells one version of the file from another. Empty if there is no file.
    struct FileState {
        std::filesystem::file_time_type modified;
        std::uintmax_t size = 0;
        bool operator==(const FileState&) const = default;
    };

    [[nodiscard]] std::optional<FileState> fileState() const;
    [[nodiscard]] std::shared_ptr<Workflow> load() const;
    void watchLoop(const std::stop_token& stopToken, std::chrono::milliseconds interval);
    void report(const std::string& error) const;

    std::string path_;
    Loader loader_;
    std::unique_ptr<LuaEngine> prototype_; ///< Cloned for every load
    Callbacks callbacks_;

    std::mutex reloadMutex_; ///< One reload at a time; guards loadedState_
    std::optional<FileState> loadedState_;

    mutable std::mutex currentMutex_;
    std::shared_ptr<Workflow> current_;

    std::mutex watchMutex_; ///< Only for waiting on wake_; a stop request ends the wait
    std::condition_variable_any wake_;

    std::jthread watcher_; ///< Last, so that it stops before the rest is destroyed
};

} // namespace fastrules

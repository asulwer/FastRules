/**
 * @file workflow_reloader.cpp
 * @brief Loads, compiles and swaps workflows for WorkflowReloader
 */

#include "fastrules/workflow_reloader.hpp"
#include "fastrules/logger.hpp"
#include "fastrules/lua_engine.hpp"

#include <exception>
#include <system_error>
#include <utility>

namespace fastrules {

WorkflowReloader::WorkflowReloader(std::string path, Loader loader, const LuaEngine& engine)
    : WorkflowReloader(std::move(path), std::move(loader), engine, Callbacks{}) {}

WorkflowReloader::WorkflowReloader(std::string path, Loader loader, const LuaEngine& engine, Callbacks callbacks)
    : path_(std::move(path)), loader_(std::move(loader)), prototype_(engine.clone()), callbacks_(std::move(callbacks)),
      // Before loading: a change made meanwhile must look new afterwards.
      loadedState_(fileState()), current_(load()) {}

WorkflowReloader::~WorkflowReloader() {
    stopWatching();
}

std::optional<WorkflowReloader::FileState> WorkflowReloader::fileState() const {
    std::error_code error;
    const std::filesystem::path path(path_);
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error) {
        return std::nullopt;
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error) {
        return std::nullopt;
    }
    return FileState{modified, size};
}

std::shared_ptr<Workflow> WorkflowReloader::load() const {
    auto workflow = std::make_shared<Workflow>(loader_(path_));
    // Compiling gives the workflow its own engines, so this one can go.
    const auto engine = prototype_->clone();
    workflow->compile(*engine);
    return workflow;
}

std::shared_ptr<Workflow> WorkflowReloader::current() const {
    const std::lock_guard<std::mutex> lock(currentMutex_);
    return current_;
}

std::vector<RuleResult> WorkflowReloader::execute(const std::vector<RuleParameter>& parameters,
                                                  const std::stop_token& stopToken) const {
    // Holding the pointer keeps this version alive until the run is done.
    const auto workflow = current();
    return workflow->executePooled(parameters, stopToken);
}

bool WorkflowReloader::reload() {
    std::string error;
    {
        const std::lock_guard<std::mutex> lock(reloadMutex_);
        loadedState_ = fileState();
        try {
            auto next = load();
            const std::lock_guard<std::mutex> currentLock(currentMutex_);
            current_.swap(next); // the old version is released after both locks
        } catch (const std::exception& e) {
            error = e.what();
            if (error.empty()) {
                error = "unknown error";
            }
        }
    }
    if (!error.empty()) {
        report("Cannot reload " + path_ + ", keeping the current rules: " + error);
        return false;
    }
    fastrules::logger()->info("Reloaded rules from {}", path_);
    if (callbacks_.onReload) {
        callbacks_.onReload();
    }
    return true;
}

void WorkflowReloader::report(const std::string& error) const {
    fastrules::logger()->error("{}", error);
    if (callbacks_.onError) {
        callbacks_.onError(error);
    }
}

void WorkflowReloader::watch(std::chrono::milliseconds interval) {
    if (interval.count() <= 0) {
        throw RuleValidationException("The interval for watching a file must be greater than zero");
    }
    stopWatching();
    watcher_ = std::jthread([this, interval](const std::stop_token& stopToken) { watchLoop(stopToken, interval); });
}

void WorkflowReloader::stopWatching() {
    if (watcher_.joinable()) {
        watcher_.request_stop();
        watcher_.join();
    }
}

void WorkflowReloader::watchLoop(const std::stop_token& stopToken, std::chrono::milliseconds interval) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock<std::mutex> lock(mutex);
    std::optional<FileState> previous = fileState();
    bool missingReported = false;

    while (!stopToken.stop_requested()) {
        wake.wait_for(lock, stopToken, interval, [] { return false; });
        if (stopToken.stop_requested()) {
            return;
        }
        try {
            const auto state = fileState();
            const bool settled = state == previous;
            previous = state;
            if (!settled) {
                continue; // still being written, or just replaced
            }
            if (!state.has_value()) {
                if (!missingReported) {
                    missingReported = true;
                    report("Cannot find " + path_ + ", keeping the current rules");
                }
                continue;
            }
            missingReported = false;
            bool changed = false;
            {
                const std::lock_guard<std::mutex> reloadLock(reloadMutex_);
                changed = state != loadedState_;
            }
            if (changed) {
                reload();
            }
        } catch (const std::exception& e) {
            // From a callback. Watching must go on.
            fastrules::logger()->error("Error while watching {}: {}", path_, e.what());
        }
    }
}

} // namespace fastrules

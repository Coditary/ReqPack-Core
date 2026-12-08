#include "engine/scheduler/executor.h"

#include "executor_internal.h"

#include "output/logger.h"
#include "output/run_result_json.h"
#include "ecosystem/plugin_host/lua/exec_rules.h"

#include <algorithm>
#include <optional>
#include <set>
#include <vector>

bool Executer::execute(Graph* graph) {
    if (graph == nullptr) {
        return false;
    }
    this->clearArtifactFailure();

    const int requestedItemCount = this->requestedItemCount;
    const bool inputAlreadyFiltered = this->inputAlreadyFiltered;
    this->requestedItemCount = 0;
    this->inputAlreadyFiltered = false;

    if (this->config.execution.useTransactionDb) {
        this->startTransactionDb();
        if (this->transactionDatabase == nullptr || !this->transactionDatabase->ensureReady()) {
            return false;
        }
    }

    if (this->config.execution.checkVirtualFileSystemWrite && !this->canWriteToVirtualFileSystem()) {
        return false;
    }

    std::vector<TaskGroup> taskGroups;
    if (this->config.execution.useTransactionDb) {
        const std::vector<TaskGroup> recoveryTaskGroups = this->recoverPendingTaskGroups();
        const std::string recoveryRunId = this->activeRunId;
        if (!recoveryTaskGroups.empty() && !recoveryRunId.empty()) {
            const std::vector<TransactionRecord> recoveryRecords =
                this->executeRecordedTaskGroups(recoveryTaskGroups, recoveryRunId);
            this->writeTransactionResults(recoveryRecords);
            this->markCommittedTransactions();
            if (this->config.execution.deleteCommittedTransactions) {
                this->deleteCommittedTransactions();
            }
        }
        if (this->transactionDatabase->getActiveRun().has_value()) {
            return false;
        }
        this->activeRunId.clear();
    }

    const std::vector<TaskGroup> allTaskGroups = this->createTaskGroups(*graph);
    taskGroups = inputAlreadyFiltered ? allTaskGroups : this->filterExecutableTaskGroups(allTaskGroups);
    this->preloadTaskGroups(taskGroups);
    if (this->config.execution.useTransactionDb && !taskGroups.empty()) {
        this->activeRunId.clear();
        std::vector<std::string> runFlags;
        if (!taskGroups.empty()) {
            runFlags = taskGroups.front().flags;
        }
        this->activeRunId = this->transactionDatabase->createRun(this->collectPackages(taskGroups), runFlags);
        if (this->activeRunId.empty()) {
            return false;
        }
    }

    const bool jsonOutput = this->config.display.jsonOutput;
    auto task_group_needs_sudo = [](const TaskGroup& group) {
        IPlugin* plugin = group.plugin;
        if (plugin == nullptr) {
            return false;
        }
        const std::optional<PluginSecurityMetadata> metadata = plugin->getSecurityMetadata();
        return metadata.has_value() && metadata->privilegeLevel == "sudo";
    };
    if (!taskGroups.empty() && !jsonOutput && !this->config.execution.dryRun &&
        std::any_of(taskGroups.begin(), taskGroups.end(), task_group_needs_sudo)) {
        warm_privilege_ticket_if_needed();
    }

    bool sessionBegun = false;
    if ((!allTaskGroups.empty() || !this->requestedItemIds.empty()) && !jsonOutput) {
        std::vector<std::string> itemIds;
        std::set<std::string> executableIds;
        for (const TaskGroup& tg : taskGroups) {
            if (tg.usesLocalTarget) {
                executableIds.insert(tg.system + ":local");
            } else {
                for (const Package& pkg : tg.packages) {
                    executableIds.insert(package_item_id(tg.system, pkg));
                }
            }
        }
        if (!this->requestedItemIds.empty()) {
            itemIds = this->requestedItemIds;
        } else {
            for (const TaskGroup& tg : allTaskGroups) {
                if (tg.usesLocalTarget) {
                    itemIds.push_back(tg.system + ":local");
                } else {
                    for (const Package& pkg : tg.packages) {
                        itemIds.push_back(package_item_id(tg.system, pkg));
                    }
                }
            }
        }
        const ActionType sessionAction = !allTaskGroups.empty() ? allTaskGroups.front().action
                                          : !taskGroups.empty()   ? taskGroups.front().action
                                                                  : ActionType::INSTALL;
        Logger::instance().displaySessionBegin(displayModeFromAction(sessionAction), itemIds);
        const std::string skippedReason = sessionAction == ActionType::REMOVE ? "not installed"
                                          : sessionAction == ActionType::UPDATE ? "already up to date"
                                                                                : "already installed";
        for (const std::string& itemId : itemIds) {
            if (!executableIds.contains(itemId)) {
                Logger::instance().displayItemSkipped(itemId, skippedReason);
            }
        }
        Logger::instance().flushSync();
        sessionBegun = true;
    }

    const std::vector<TransactionRecord> records = this->executeTaskGroups(taskGroups, graph);
    this->recordHistory(records);
    this->reconcileInstalledOwnership(allTaskGroups, taskGroups, records);
    this->subtractDependencyOwnership(records);
    const std::vector<TransactionRecord> orphanRemovalRecords = this->removeOrphanedDependencies(
        this->historyManager != nullptr ? this->historyManager->loadInstalledState() : std::vector<InstalledEntry> {},
        records);
    std::vector<TransactionRecord> allRecords = records;
    allRecords.insert(allRecords.end(), orphanRemovalRecords.begin(), orphanRemovalRecords.end());
    if (jsonOutput && !inputAlreadyFiltered) {
        std::vector<TransactionRecord> alreadySatisfiedRecords =
            this->buildAlreadySatisfiedRecords(allTaskGroups, taskGroups);
        for (TransactionRecord& record : alreadySatisfiedRecords) {
            for (const TaskGroup& taskGroup : allTaskGroups) {
                if (taskGroup.system != record.system) {
                    continue;
                }
                const bool matches = std::any_of(taskGroup.packages.begin(), taskGroup.packages.end(),
                                                 [&](const Package& package) { return package.name == record.packageName; });
                if (!matches) {
                    continue;
                }
                std::vector<TransactionRecord> slice {record};
                this->finalizeTransactionRecords(slice, taskGroup, true);
                record = slice.front();
                break;
            }
        }
        allRecords.insert(allRecords.end(), alreadySatisfiedRecords.begin(), alreadySatisfiedRecords.end());
    }

    const bool ok = std::none_of(allRecords.begin(), allRecords.end(), [](const TransactionRecord& record) {
        return record.status != "success" && record.status != "skipped";
    });

    if (jsonOutput) {
        RunResultJsonDocument document;
        document.ok = ok;
        document.dryRun = this->config.execution.dryRun;
        document.items.reserve(allRecords.size());
        for (const TransactionRecord& record : allRecords) {
            const bool success = record.status == "success" || record.status == "skipped";
            RunResultJsonItem item;
            item.system = record.system;
            item.name = record.packageName;
            item.version = record.packageVersion;
            item.status = record.status == "skipped"
                              ? run_result_status_skipped(record.action)
                              : run_result_status_for_action(record.action, success, this->config.execution.dryRun);
            item.errorMessage = record.errorMessage;
            item.scope = record.scope;
            item.type = record.artifactType;
            item.paths = record.paths;
            item.hasPaths = record.hasPaths;
            document.items.push_back(std::move(item));
        }
        emit_run_result_json(document);
    } else if (sessionBegun ||
               (!jsonOutput && requestedItemCount > 0 && taskGroups.empty() && !allTaskGroups.empty())) {
        if (!sessionBegun) {
            std::vector<std::string> itemIds;
            for (const TaskGroup& tg : allTaskGroups) {
                if (tg.usesLocalTarget) {
                    itemIds.push_back(tg.system + ":local");
                    continue;
                }
                for (const Package& pkg : tg.packages) {
                    itemIds.push_back(package_item_id(tg.system, pkg));
                }
            }
            const ActionType skippedAction = allTaskGroups.front().action;
            const std::string skippedReason = skippedAction == ActionType::REMOVE     ? "not installed"
                                              : skippedAction == ActionType::UPDATE ? "already up to date"
                                                                                    : "already installed";
            Logger::instance().displaySessionBegin(displayModeFromAction(skippedAction), itemIds);
            for (const TaskGroup& tg : allTaskGroups) {
                if (tg.usesLocalTarget) {
                    Logger::instance().displayItemSkipped(tg.system + ":local", skippedReason);
                    continue;
                }
                for (const Package& pkg : tg.packages) {
                    Logger::instance().displayItemSkipped(package_item_id(tg.system, pkg), skippedReason);
                }
            }
        }

        int succeeded = 0;
        int failed = 0;
        for (const TransactionRecord& r : allRecords) {
            if (r.status == "success") {
                ++succeeded;
            } else {
                ++failed;
            }
        }
        int planned = requestedItemCount;
        if (planned == 0) {
            for (const TaskGroup& tg : allTaskGroups) {
                planned += static_cast<int>(tg.packages.size());
            }
        }
        const int skipped = std::max(0, planned - succeeded - failed);
        Logger::instance().displaySessionEnd(failed == 0, succeeded, skipped, failed);
        Logger::instance().flush();
    }

    if (this->config.execution.useTransactionDb) {
        this->writeTransactionResults(allRecords);
        this->markCommittedTransactions();
        if (this->config.execution.deleteCommittedTransactions) {
            this->deleteCommittedTransactions();
        }
    }

    return ok;
}

#include "engine/scheduler/executor.h"

#include "executor_internal.h"

#include "platform/common/artifact_context.h"
#include "platform/host/host_info.h"
#include "engine/planner/planner_platform_policy.h"
#include "output/logger.h"
#include "output/run_result_json.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

PluginCallContext Executer::buildPluginContext(IPlugin* plugin, const TaskGroup& taskGroup) const {
    if (plugin == nullptr) {
        return {};
    }

    std::string itemId;
    if (taskGroup.usesLocalTarget) {
        itemId = taskGroup.system + ":local";
    } else if (taskGroup.packages.size() == 1) {
        itemId = package_item_id(taskGroup.system, taskGroup.packages.front());
    }

    PluginCallContext context {.pluginId = plugin->getPluginId(),
                               .pluginDirectory = plugin->getPluginDirectory(),
                               .scriptPath = plugin->getScriptPath(),
                               .flags = strip_artifact_selection_flags(taskGroup.flags),
                               .host = plugin->getRuntimeHost(),
                               .proxy = proxy_config_for_system(this->config, plugin->getPluginId()),
                               .currentItemId = itemId,
                               .repositories = repositories_for_ecosystem(this->config, plugin->getPluginId()),
                               .hostInfo = HostInfoService::currentSnapshot(),
                               .runtimeActions =
                                   PluginRuntimeActions {
                                       .ensurePackages =
                                           [this](const std::vector<Package>& packages) {
                                               return this->ensurePackages(packages);
                                           },
                                       .installRqpLocal =
                                           [this](const std::string& localPath) {
                                               return this->installRqpLocal(localPath);
                                           },
                                   }};
    if (taskGroup.artifact.has_value()) {
        context.artifact = taskGroup.artifact.value();
    }
    return context;
}

std::vector<Executer::TransactionRecord> Executer::executeTaskGroup(const TaskGroup& taskGroup,
                                                                    const std::string& runId) const {
    if (taskGroup.packages.empty() && !taskGroup.usesLocalTarget) {
        return {};
    }

    if (taskGroup.artifactResolutionFailed) {
        std::vector<TransactionRecord> records = this->buildFailureRecords(taskGroup);
        const std::string message = this->artifactFailureMessage_.empty() ? std::string {"artifact scope resolution failed"}
                                                                          : this->artifactFailureMessage_;
        for (TransactionRecord& record : records) {
            record.runId = runId;
            record.errorMessage = message;
            if (!this->artifactFailureHint_.empty()) {
                record.errorMessage += "\n" + this->artifactFailureHint_;
            }
        }
        this->finalizeTransactionRecords(records, taskGroup, false);
        return records;
    }

    if (planner_platform::softSkipNixInstalls() && is_install_like_action(taskGroup.action) &&
        planner_platform::isNixInstallSystem(this->registry->resolvePluginName(taskGroup.system))) {
        bool consumersReady = !taskGroup.nixSoftSkipConsumers.empty();
        for (const std::string& consumerSystem : taskGroup.nixSoftSkipConsumers) {
            if (this->registry->getPlugin(consumerSystem) == nullptr || !this->registry->loadPlugin(consumerSystem)) {
                consumersReady = false;
                break;
            }
        }
        const bool stillRequired = taskGroup.nixSoftSkipConsumers.empty() || !consumersReady;

        if (stillRequired) {
            std::string packageList;
            for (const Package& package : taskGroup.packages) {
                if (!packageList.empty()) {
                    packageList += ", ";
                }
                packageList += package.name;
                if (!package.version.empty()) {
                    packageList += "@" + package.version;
                }
            }
            Logger::instance().diagnostic(make_warning_diagnostic(
                "executor", "Skipping nix install on Windows",
                "ReqPack will not install nix packages on Windows and expects required tools to already be available "
                "on the host.",
                "Install the required tools with a Windows package manager (for example Chocolatey or winget) or "
                "manually, then retry.",
                packageList.empty() ? std::string {} : ("packages: " + packageList), taskGroup.system,
                "nix-soft-skip"));
        }

        // Soft-skip: no plugin call and no success history records.
        return {};
    }

    if (this->securityGateway.isGatewaySystem(taskGroup.system)) {
        const bool ok = this->dispatchTaskGroupToSecurityGateway(taskGroup);
        std::vector<TransactionRecord> records =
            ok ? this->buildSuccessRecords(taskGroup) : this->buildFailureRecords(taskGroup);
        for (TransactionRecord& record : records) {
            record.runId = runId;
            if (!ok) {
                record.errorMessage = "security gateway action failed";
            }
        }
        this->finalizeTransactionRecords(records, taskGroup, ok);
        return records;
    }

    if (taskGroup.pluginLoadFailed ||
        (taskGroup.plugin == nullptr &&
         (this->registry->getPlugin(taskGroup.system) == nullptr || !this->registry->loadPlugin(taskGroup.system)))) {
        std::vector<TransactionRecord> records = this->buildFailureRecords(taskGroup);
        for (TransactionRecord& record : records) {
            record.runId = runId;
            record.errorMessage = "plugin load failed";
        }
        this->finalizeTransactionRecords(records, taskGroup, false);
        Logger::instance().diagnostic(plugin_group_failure_diagnostic(
            taskGroup.system, "Plugin '" + taskGroup.system + "' failed to load",
            "run.lua has a syntax error, a missing required function, or the plugin directory is incomplete. "
            "The load warning names the file and line. Other backends keep working."));
        return records;
    }

    if (this->config.execution.dryRun) {
        if (taskGroup.usesLocalTarget) {
            const std::string itemId = taskGroup.system + ":local";
            Logger::instance().displayItemBegin(itemId, taskGroup.system);
            Logger::instance().displayItemSuccess(itemId);
        } else {
            for (const Package& package : taskGroup.packages) {
                const std::string itemId = package_item_id(taskGroup.system, package);
                Logger::instance().displayItemBegin(itemId, package.name);
                Logger::instance().displayItemSuccess(itemId);
            }
        }

        std::vector<TransactionRecord> records = this->buildSuccessRecords(taskGroup);
        for (TransactionRecord& record : records) {
            record.runId = runId;
        }
        this->finalizeTransactionRecords(records, taskGroup, false);
        return records;
    }

    if (this->config.execution.useTransactionDb && this->transactionDatabase != nullptr && !runId.empty()) {
        return this->executeTransactionalTaskGroup(taskGroup, runId);
    }

    if (!this->dispatchTaskGroupToPlugin(taskGroup)) {
        std::vector<TransactionRecord> records = this->buildFailureRecords(taskGroup);
        for (TransactionRecord& record : records) {
            record.runId = runId;
            record.errorMessage = "plugin action failed";
        }
        this->finalizeTransactionRecords(records, taskGroup, false);
        Logger::instance().diagnostic(plugin_group_failure_diagnostic(
            taskGroup.system, "Plugin action failed for system '" + taskGroup.system + "'",
            "Plugin loaded but returned failure while processing requested action."));
        return records;
    }

    std::vector<TransactionRecord> records = this->buildSuccessRecords(taskGroup);
    for (TransactionRecord& record : records) {
        record.runId = runId;
    }
    this->finalizeTransactionRecords(records, taskGroup, true);
    return records;
}

bool Executer::dispatchTaskGroupToPlugin(const TaskGroup& taskGroup) const {
    if (this->securityGateway.isGatewaySystem(taskGroup.system)) {
        return this->dispatchTaskGroupToSecurityGateway(taskGroup);
    }
    IPlugin* plugin = taskGroup.plugin != nullptr ? taskGroup.plugin : this->registry->getPlugin(taskGroup.system);
    if (plugin == nullptr) {
        return false;
    }
    TaskGroup prepared = taskGroup;
    if (!prepared.artifact.has_value() && !prepared.artifactResolutionFailed &&
        !this->resolveTaskGroupArtifact(prepared)) {
        return false;
    }
    if (prepared.artifactResolutionFailed) {
        return false;
    }
    const PluginCallContext context = this->buildPluginContext(plugin, prepared);

    switch (taskGroup.action) {
    case ActionType::INSTALL:
    case ActionType::ENSURE:
        if (taskGroup.usesLocalTarget) {
            return plugin->installLocal(context, taskGroup.localPath);
        }
        return plugin->install(context, taskGroup.packages);
    case ActionType::REMOVE:
        return plugin->remove(context, taskGroup.packages);
    case ActionType::UPDATE:
        return plugin->update(context, taskGroup.packages);
    case ActionType::PACK:
        return plugin->supportsPack() && plugin->pack(context, taskGroup.localPath, {}, taskGroup.flags);
    case ActionType::SEARCH:
    case ActionType::LIST:
    case ActionType::INFO:
    case ActionType::UNKNOWN:
    default:
        return false;
    }
}

bool Executer::dispatchTaskGroupToSecurityGateway(const TaskGroup& taskGroup) const {
    const std::vector<ValidationFinding> findings =
        this->securityGateway.executeGatewayRequest(taskGroup.action, taskGroup.system, taskGroup.packages);
    for (const ValidationFinding& finding : findings) {
        if (finding.kind == "sync_warning") {
            Logger::instance().diagnostic(security_gateway_finding_diagnostic(finding));
        }
        if (finding.kind == "sync_error") {
            Logger::instance().diagnostic(security_gateway_finding_diagnostic(finding));
            return false;
        }
    }
    return true;
}

std::vector<Executer::TransactionRecord> Executer::buildSuccessRecords(const TaskGroup& taskGroup) const {
    std::vector<TransactionRecord> records;
    records.reserve(taskGroup.packages.size());

    for (const Package& package : taskGroup.packages) {
        records.push_back(TransactionRecord {.runId = {},
                                             .system = taskGroup.system,
                                             .action = taskGroup.action,
                                             .packageName = package.name,
                                             .packageVersion = package.version,
                                             .status = "success"});
    }

    return records;
}

std::vector<Executer::TransactionRecord>
Executer::buildAlreadySatisfiedRecords(const std::vector<TaskGroup>& allTaskGroups,
                                       const std::vector<TaskGroup>& executableTaskGroups) const {
    auto packageKey = [](const std::string& system, const std::string& name) { return system + '\0' + name; };

    std::set<std::string> executableKeys;
    for (const TaskGroup& taskGroup : executableTaskGroups) {
        for (const Package& package : taskGroup.packages) {
            executableKeys.insert(packageKey(taskGroup.system, package.name));
        }
    }

    std::vector<InstalledEntry> installedState;
    if (this->historyManager != nullptr) {
        installedState = this->historyManager->loadInstalledState();
    }

    std::vector<TransactionRecord> records;
    for (const TaskGroup& taskGroup : allTaskGroups) {
        if (!actionUsesMissingPackageFilter(taskGroup.action) || taskGroup.usesLocalTarget) {
            continue;
        }

        for (const Package& package : taskGroup.packages) {
            if (executableKeys.find(packageKey(taskGroup.system, package.name)) != executableKeys.end()) {
                continue;
            }

            std::string version = package.version;
            if (version.empty()) {
                for (const InstalledEntry& entry : installedState) {
                    if (entry.system == taskGroup.system && entry.name == package.name) {
                        version = entry.version;
                        break;
                    }
                }
            }

            TransactionRecord record {.runId = {},
                                      .system = taskGroup.system,
                                      .action = taskGroup.action,
                                      .packageName = package.name,
                                      .packageVersion = version,
                                      .status = "skipped"};
            if (taskGroup.artifact.has_value() && !taskGroup.artifact->legacy) {
                record.scope = taskGroup.artifact->scope;
                if (!taskGroup.artifact->type.empty() && taskGroup.artifact->type != "any") {
                    record.artifactType = taskGroup.artifact->type;
                }
            }
            records.push_back(std::move(record));
        }
    }

    return records;
}

std::vector<Executer::TransactionRecord> Executer::buildFailureRecords(const TaskGroup& taskGroup) const {
    std::vector<TransactionRecord> records;
    records.reserve(taskGroup.packages.size());

    for (const Package& package : taskGroup.packages) {
        records.push_back(TransactionRecord {.runId = {},
                                             .system = taskGroup.system,
                                             .action = taskGroup.action,
                                             .packageName = package.name,
                                             .packageVersion = package.version,
                                             .status = "failed"});
    }

    return records;
}

void Executer::finalizeTransactionRecords(std::vector<TransactionRecord>& records, const TaskGroup& taskGroup,
                                          bool enrichPaths) const {
    if (!taskGroup.artifact.has_value() || taskGroup.artifact->legacy) {
        return;
    }
    const ArtifactContext& context = taskGroup.artifact.value();
    for (TransactionRecord& record : records) {
        if (record.scope.empty()) {
            record.scope = context.scope;
        }
        if (record.artifactType.empty() && !context.type.empty() && context.type != "any") {
            record.artifactType = context.type;
        }
    }

    const bool shouldListEnrich = enrichPaths && this->config.display.jsonOutput;
    if (!shouldListEnrich || this->registry == nullptr) {
        return;
    }

    IPlugin* plugin = taskGroup.plugin;
    if (plugin == nullptr) {
        if (this->registry->getPlugin(taskGroup.system) == nullptr || !this->registry->loadPlugin(taskGroup.system)) {
            return;
        }
        plugin = this->registry->getPlugin(taskGroup.system);
    }
    if (plugin == nullptr) {
        return;
    }

    TaskGroup listGroup = taskGroup;
    listGroup.action = ActionType::LIST;
    listGroup.flags.push_back(INTERNAL_SILENT_RUNTIME_FLAG);
    std::vector<PackageInfo> listed = plugin->list(this->buildPluginContext(plugin, listGroup));
    apply_artifact_context_to_packages(listed, context);

    for (TransactionRecord& record : records) {
        if (record.status != "success" && record.status != "skipped") {
            continue;
        }
        for (const PackageInfo& item : listed) {
            if (item.name != record.packageName) {
                continue;
            }
            if (item.hasPaths) {
                record.paths = item.paths;
                record.hasPaths = true;
            }
            if (record.artifactType.empty() && !item.artifactType.empty()) {
                record.artifactType = item.artifactType;
            }
            break;
        }
    }
}

void Executer::enrichRunResultItemsFromInstalledList(std::vector<RunResultJsonItem>& items,
                                                     const std::vector<Request>& requests) const {
    if (!this->config.display.jsonOutput || items.empty() || this->registry == nullptr) {
        return;
    }

    for (RunResultJsonItem& item : items) {
        if (item.hasPaths) {
            continue;
        }
        const Request* source = nullptr;
        for (const Request& request : requests) {
            if (request.action != ActionType::INSTALL && request.action != ActionType::ENSURE) {
                continue;
            }
            const std::string system = this->registry->resolvePluginName(request.system);
            if (system != item.system) {
                continue;
            }
            for (const std::string& specifier : request.packages) {
                const std::size_t versionSeparator = specifier.rfind('@');
                const std::string name = (versionSeparator == std::string::npos || versionSeparator == 0)
                                             ? specifier
                                             : specifier.substr(0, versionSeparator);
                if (name == item.name) {
                    source = &request;
                    break;
                }
            }
            if (source != nullptr) {
                break;
            }
        }
        if (source == nullptr) {
            continue;
        }

        if (this->registry->getPlugin(item.system) == nullptr && !this->registry->loadPlugin(item.system)) {
            continue;
        }
        IPlugin* plugin = this->registry->getPlugin(item.system);
        if (plugin == nullptr) {
            continue;
        }

        TaskGroup listGroup {.action = ActionType::LIST, .system = item.system, .flags = source->flags, .plugin = plugin};
        if (!this->resolveTaskGroupArtifact(listGroup)) {
            continue;
        }
        listGroup.flags.push_back(INTERNAL_SILENT_RUNTIME_FLAG);
        std::vector<PackageInfo> listed = plugin->list(this->buildPluginContext(plugin, listGroup));
        if (listGroup.artifact.has_value()) {
            apply_artifact_context_to_packages(listed, listGroup.artifact.value());
        }
        for (const PackageInfo& package : listed) {
            if (package.name == item.name) {
                merge_package_paths_into_run_result_item(item, package);
                break;
            }
        }
    }
}

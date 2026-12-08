#pragma once

#include "platform/common/types.h"
#include "platform/config/configuration.h"
#include "ecosystem/history/history_manager.h"
#include "ecosystem/registry/registry.h"
#include <rqp/security/security_gateway_service.h>
#include "ecosystem/state/transaction_database.h"
#include "output/run_result_json.h"

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class Executer {
    ReqPackConfig config;

    struct TransactionRecord {
        std::string runId;
        std::string system;
        ActionType action {ActionType::UNKNOWN};
        std::string packageName;
        std::string packageVersion;
        std::string status;
        std::string errorMessage;
        std::string scope;
        std::string artifactType;
        ArtifactPaths paths {};
        bool hasPaths {false};
    };

    struct TaskGroup {
        ActionType action {ActionType::UNKNOWN};
        std::string system;
        std::vector<Package> packages;
        std::vector<std::string> flags;
        std::string localPath;
        bool usesLocalTarget {false};
        IPlugin* plugin {nullptr};
        bool pluginLoadFailed {false};
        // Non-nix systems that originally depended on this nix group (Windows soft-skip consumers).
        std::vector<std::string> nixSoftSkipConsumers;
        std::optional<ArtifactContext> artifact;
        bool artifactResolutionFailed {false};
    };

    struct TaskGroupPlan {
        TaskGroup taskGroup;
        std::vector<std::size_t> successors;
        std::size_t pendingDependencies {0};
    };

    Registry* registry;
    SecurityGatewayService securityGateway;
    std::unique_ptr<TransactionDatabase> transactionDatabase;
    std::unique_ptr<HistoryManager> historyManager;
    mutable std::string activeRunId;
    mutable int requestedItemCount {0};
    mutable bool inputAlreadyFiltered {false};
    mutable std::vector<std::string> requestedItemIds {};
    mutable int artifactFailureExitCode_ {0};
    mutable std::string artifactFailureMessage_;
    mutable std::string artifactFailureHint_;

    void startTransactionDb() const;
    bool canWriteToVirtualFileSystem() const;
    std::vector<TaskGroup> recoverPendingTaskGroups() const;
    std::vector<TransactionItemRecord> reconcileRecoveredItems(const std::string& runId,
                                                               const std::vector<TransactionItemRecord>& items) const;
    std::vector<TaskGroup> createTaskGroupsFromRecords(const std::vector<TransactionItemRecord>& records) const;
    std::vector<Package> collectPackages(const std::vector<TaskGroup>& taskGroups) const;
    std::vector<TaskGroup> createTaskGroups(const Graph& graph) const;
    void preloadTaskGroups(std::vector<TaskGroup>& taskGroups) const;
    std::vector<TaskGroupPlan> createTaskGroupPlans(const std::vector<TaskGroup>& taskGroups, const Graph* graph) const;
    std::vector<TaskGroup> filterExecutableTaskGroups(const std::vector<TaskGroup>& taskGroups) const;
    std::vector<TransactionRecord> executeTaskGroups(const std::vector<TaskGroup>& taskGroups,
                                                     const Graph* graph = nullptr) const;
    std::vector<TransactionRecord> executeRecordedTaskGroups(const std::vector<TaskGroup>& taskGroups,
                                                             const std::string& runId,
                                                             const Graph* graph = nullptr) const;
    std::vector<TransactionRecord> executeTransactionalTaskGroup(const TaskGroup& taskGroup,
                                                                 const std::string& runId) const;
    std::vector<TransactionRecord> executeTaskGroup(const TaskGroup& taskGroup, const std::string& runId) const;
    PluginCallContext buildPluginContext(IPlugin* plugin, const TaskGroup& taskGroup) const;
    bool dispatchTaskGroupToSecurityGateway(const TaskGroup& taskGroup) const;
    void writeTransactionResults(const std::vector<TransactionRecord>& records) const;
    void markCommittedTransactions() const;
    void deleteCommittedTransactions() const;
    std::optional<Request> resolveRequest(const Request& request, std::string* errorMessage = nullptr) const;
    bool syncInstalledStateForSystem(const std::string& system, bool allowEmpty) const;
    std::set<std::string> refreshInstalledState(const std::vector<TransactionRecord>& records) const;
    void recordHistory(const std::vector<TransactionRecord>& records) const;
    std::vector<Package> normalizedRequirements(const Package& package) const;
    std::vector<TransactionRecord> removeOrphanedDependencies(const std::vector<InstalledEntry>& installedState,
                                                              const std::vector<TransactionRecord>& records) const;
    void subtractDependencyOwnership(const std::vector<TransactionRecord>& records) const;
    void reconcileInstalledOwnership(const std::vector<TaskGroup>& allTaskGroups,
                                     const std::vector<TaskGroup>& plannedTaskGroups,
                                     const std::vector<TransactionRecord>& records) const;
    bool dispatchTaskGroupToPlugin(const TaskGroup& taskGroup) const;
    bool resolveTaskGroupArtifact(TaskGroup& taskGroup) const;
    void reportArtifactFailure(const std::string& error, const std::string& hint) const;
    std::vector<PackageInfo> listProjectScope(const Request& request) const;
    ArtifactSelection selectionForRequest(const Request& request) const;
    std::vector<TransactionRecord> buildSuccessRecords(const TaskGroup& taskGroup) const;
    std::vector<TransactionRecord> buildFailureRecords(const TaskGroup& taskGroup) const;
    std::vector<TransactionRecord> buildAlreadySatisfiedRecords(const std::vector<TaskGroup>& allTaskGroups,
                                 const std::vector<TaskGroup>& executableTaskGroups) const;
    void finalizeTransactionRecords(std::vector<TransactionRecord>& records, const TaskGroup& taskGroup,
                                    bool enrichPaths) const;

    friend class TaskGraphBuilder;
    friend class ParallelTaskScheduler;
    friend class TransactionalRunner;

  public:
    Executer(Registry* registry, const ReqPackConfig& config = default_reqpack_config());
    ~Executer();

    void setRequestedItemCount(int count, bool inputAlreadyFiltered = false) const;
    void setRequestedItemIds(std::vector<std::string> itemIds) const;
    bool execute(Graph* graph);
    bool updateSystem(const Request& request) const;
    std::vector<bool> updateSystems(const std::vector<Request>& requests) const;
    std::vector<PackageInfo> list(const Request& request) const;
    std::vector<PackageInfo> outdated(const Request& request) const;
    std::vector<PackageInfo> search(const Request& request) const;
    PackageInfo info(const Request& request) const;
    std::optional<Package> resolvePackage(const Request& request, const Package& package) const;
    bool ensurePackages(const std::vector<Package>& packages) const;
    bool installRqpLocal(const std::string& localPath) const;
    int artifactFailureExitCode() const;
    const std::string& artifactFailureMessage() const;
    const std::string& artifactFailureHint() const;
    void clearArtifactFailure() const;
    void enrichRunResultItemsFromInstalledList(std::vector<RunResultJsonItem>& items,
                                               const std::vector<Request>& requests) const;
};

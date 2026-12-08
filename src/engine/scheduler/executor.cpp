#include "engine/scheduler/executor.h"
#include "engine/security/security_bridge.h"

#include "executor_internal.h"

#include <algorithm>
#include <memory>

Executer::Executer(Registry* registry, const ReqPackConfig& config)
    : config(config), registry(registry), securityGateway(registry, security_settings_from(config)) {
    this->registry = registry;
    this->transactionDatabase = std::make_unique<TransactionDatabase>(config);
    // Create HistoryManager when at least one tracking feature is active.
    if (config.history.enabled || config.history.trackInstalled) {
        this->historyManager = std::make_unique<HistoryManager>(config);
    }
}

Executer::~Executer() {}

void Executer::setRequestedItemCount(int count, bool inputAlreadyFiltered) const {
    this->requestedItemCount = std::max(0, count);
    this->inputAlreadyFiltered = inputAlreadyFiltered;
}

void Executer::setRequestedItemIds(std::vector<std::string> itemIds) const {
    this->requestedItemIds = std::move(itemIds);
}

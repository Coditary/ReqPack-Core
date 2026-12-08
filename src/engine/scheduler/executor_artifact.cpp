#include "engine/scheduler/executor.h"

#include "engine/scheduler/scheduler_support.hpp"
#include "platform/common/artifact_context.h"

#include <algorithm>

namespace {

bool action_uses_strict_artifact_scope(ActionType action) {
    return action == ActionType::INSTALL || action == ActionType::REMOVE || action == ActionType::UPDATE ||
           action == ActionType::ENSURE || action == ActionType::LIST || action == ActionType::OUTDATED;
}

std::string artifact_command_name(ActionType action) {
    switch (action) {
        case ActionType::REMOVE:
            return "remove";
        case ActionType::UPDATE:
            return "update";
        case ActionType::LIST:
            return "list";
        case ActionType::OUTDATED:
            return "outdated";
        case ActionType::ENSURE:
            return "ensure";
        case ActionType::INSTALL:
        default:
            return "install";
    }
}

bool flags_request_silent_runtime(const std::vector<std::string>& flags) {
    return std::find(flags.begin(), flags.end(), INTERNAL_SILENT_RUNTIME_FLAG) != flags.end();
}

}  // namespace

void Executer::clearArtifactFailure() const {
    artifactFailureExitCode_ = 0;
    artifactFailureMessage_.clear();
    artifactFailureHint_.clear();
}

int Executer::artifactFailureExitCode() const {
    return artifactFailureExitCode_;
}

const std::string& Executer::artifactFailureMessage() const {
    return artifactFailureMessage_;
}

const std::string& Executer::artifactFailureHint() const {
    return artifactFailureHint_;
}

void Executer::reportArtifactFailure(const std::string& error, const std::string& hint) const {
    artifactFailureExitCode_ = 2;
    artifactFailureMessage_ = error;
    artifactFailureHint_ = hint;
    emit_artifact_resolution_failure(false, true, error, hint);
}

ArtifactSelection Executer::selectionForRequest(const Request& request) const {
    return merge_artifact_selection(request.artifact, artifact_selection_from_flags(request.flags));
}

bool Executer::resolveTaskGroupArtifact(TaskGroup& taskGroup) const {
    if (taskGroup.artifactResolutionFailed) {
        return false;
    }
    if (taskGroup.artifact.has_value()) {
        return true;
    }
    if (!action_uses_strict_artifact_scope(taskGroup.action) || flags_request_silent_runtime(taskGroup.flags)) {
        return true;
    }
    if (this->securityGateway.isGatewaySystem(taskGroup.system)) {
        return true;
    }

    IPlugin* plugin = taskGroup.plugin != nullptr ? taskGroup.plugin : this->registry->getPlugin(taskGroup.system);
    if (plugin == nullptr) {
        return true;
    }

    const ArtifactSelection selection = artifact_selection_from_flags(taskGroup.flags);
    ArtifactResolveInput input;
    input.pluginId = plugin->getPluginId().empty() ? taskGroup.system : plugin->getPluginId();
    input.command = artifact_command_name(taskGroup.action);
    for (const Package& package : taskGroup.packages) {
        if (!package.name.empty()) {
            input.packages.push_back(package.name);
        }
    }
    input.selection = selection;
    input.capabilities = plugin->capabilities();
    input.absoluteDir = absolute_artifact_dir(selection.dir);
    input.directoryEntries = directory_entry_names(input.absoluteDir);
    input.hookDefined = input.capabilities.hasResolveScope;
    const bool needHook = input.hookDefined && !selection.scopeExplicit && input.capabilities.scopes.size() != 1;
    if (needHook) {
        input.hookScope = plugin->resolveArtifactScope(input.absoluteDir);
    }

    const ArtifactResolution resolution = resolve_artifact_context(input);
    if (!resolution.ok) {
        taskGroup.artifactResolutionFailed = true;
        this->reportArtifactFailure(resolution.error, resolution.hint);
        return false;
    }

    taskGroup.artifact = resolution.context;
    taskGroup.flags = strip_artifact_selection_flags(std::move(taskGroup.flags));
    return true;
}

std::vector<PackageInfo> Executer::listProjectScope(const Request& request) const {
    std::vector<PackageInfo> items;
    const ArtifactSelection selection = this->selectionForRequest(request);
    const std::string directory = absolute_artifact_dir(selection.dir);
    const std::vector<std::string> entries = directory_entry_names(directory);
    if (this->registry == nullptr) {
        return items;
    }

    for (const std::string& name : this->registry->getAvailableNames()) {
        if (this->registry->getPlugin(name) == nullptr && !this->registry->loadPlugin(name)) {
            continue;
        }
        IPlugin* plugin = this->registry->getPlugin(name);
        if (plugin == nullptr) {
            continue;
        }
        const PluginCapabilities capabilities = plugin->capabilities();
        const ScopeCapability* project = find_scope_capability(capabilities, "project");
        if (project == nullptr) {
            continue;
        }
        const bool manifestMatched = std::any_of(project->nativeManifests.begin(), project->nativeManifests.end(),
                                                 [&](const std::string& manifest) {
                                                     return artifact_manifest_visible(directory, manifest);
                                                 });
        if (!manifestMatched) {
            continue;
        }

        Request child = request;
        child.action = ActionType::LIST;
        child.system = name;
        child.artifact.scope = "project";
        child.artifact.scopeExplicit = true;
        if (child.artifact.dir.empty()) {
            child.artifact.dir = directory;
        }
        std::vector<PackageInfo> listed = this->list(child);
        if (this->artifactFailureExitCode_ == 2) {
            return {};
        }
        items.insert(items.end(), std::make_move_iterator(listed.begin()), std::make_move_iterator(listed.end()));
    }
    return items;
}

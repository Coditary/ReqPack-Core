#include "query_workflow.hpp"

#include "orchestrator_compliance_prep.hpp"

#include "workflows/orchestrator/orchestrator.h"
#include "platform/host/host_info.h"
#include "ecosystem/rqp_format/packages/rq_package.h"
#include "workflows/query/package_search_query.h"
#include "workflows/query/search_interactive_picker.h"

#include "output/command_output.h"
#include "output/logger.h"
#include "output/package_info_format.h"
#include "output/package_table_format.h"
#include "output/query_result_json.h"
#include "platform/common/artifact_context.h"

#include <rqp/security/json_util.h>

#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

std::string request_session_label(const Request& request) {
    std::ostringstream label;
    if (!request.system.empty()) {
        label << request.system;
    }
    for (size_t index = 0; index < request.packages.size(); ++index) {
        if (index == 0 && !request.system.empty()) {
            label << ':';
        } else if (index > 0) {
            label << ',';
        }
        label << request.packages[index];
    }
    const std::string rendered = label.str();
    return rendered.empty() ? "all" : rendered;
}

std::string joined_search_prompt(const std::vector<Request>& requests) {
    std::ostringstream prompt;
    for (const Request& request : requests) {
        for (std::size_t index = 0; index < request.packages.size(); ++index) {
            if (prompt.tellp() > 0) {
                prompt << ' ';
            }
            prompt << request.packages[index];
        }
    }
    return prompt.str();
}

bool requests_want_grouped_list(const std::vector<Request>& requests) {
    for (const Request& request : requests) {
        if (orchestrator_compliance_prep::request_has_flag(request, "group")) {
            return true;
        }
    }
    return false;
}

bool package_info_has_details(const PackageInfo& item) {
    return !item.packageId.empty() || !item.version.empty() || !item.latestVersion.empty() || !item.status.empty() ||
           !item.installed.empty() || !item.summary.empty() || !item.description.empty() || !item.homepage.empty() ||
           !item.documentation.empty() || !item.sourceUrl.empty() || !item.repository.empty() ||
           !item.channel.empty() || !item.section.empty() || !item.packageType.empty() || !item.architecture.empty() ||
           !item.targetSystems.empty() || !item.license.empty() || !item.author.empty() || !item.maintainer.empty() ||
           !item.email.empty() || !item.publishedAt.empty() || !item.updatedAt.empty() || !item.size.empty() ||
           !item.installedSize.empty() || !item.dependencies.empty() || !item.optionalDependencies.empty() ||
           !item.provides.empty() || !item.conflicts.empty() || !item.replaces.empty() || !item.binaries.empty() ||
           !item.tags.empty() || !item.extraFields.empty();
}

std::string package_table_host_platform_label() {
    const std::shared_ptr<const HostInfoSnapshot> snapshot = HostInfoService::currentSnapshot();
    PackageInfo hostProbe;
    if (snapshot != nullptr) {
        hostProbe.targetSystems = snapshot->platform.osFamily;
    }
    hostProbe.architecture = rq_host_architecture();
    return package_table_platform_label(hostProbe);
}

bool search_requests_show_platform_column(const std::vector<Request>& requests,
                                          const std::vector<PackageInfo>& items) {
    for (const Request& request : requests) {
        if (orchestrator_compliance_prep::request_has_flag(request, "all-arch") ||
            orchestrator_compliance_prep::request_has_flag(request, "verbose")) {
            return true;
        }
    }
    return !package_table_platform_column_is_redundant(items, package_table_host_platform_label());
}

CommandOutput package_table_output(ActionType action, const std::vector<Request>& requests,
                                   const std::vector<PackageInfo>& items) {
    CommandOutput output;
    output.mode = action == ActionType::LIST       ? DisplayMode::LIST
                  : action == ActionType::SEARCH   ? DisplayMode::SEARCH
                  : action == ActionType::OUTDATED ? DisplayMode::OUTDATED
                                                   : DisplayMode::LIST;
    for (const auto& request : requests) {
        output.sessionItems.push_back(request_session_label(request));
    }
    const bool includeSystem = requests.size() > 1;
    std::vector<std::string> headers;
    if (includeSystem) {
        headers.push_back("System");
    }
    headers.push_back("Name");
    if (action == ActionType::OUTDATED) {
        headers.push_back("Installed");
        headers.push_back("Latest");
        headers.push_back("Type");
        headers.push_back("Platform");
        headers.push_back("Description");
        output.blocks.push_back(
            make_command_table_block(headers, package_outdated_infos_to_rows(items, includeSystem)));
    } else if (action == ActionType::LIST && requests_want_grouped_list(requests)) {
        output.blocks.push_back(make_command_raw_text_block(format_grouped_list_output(items)));
    } else if (action == ActionType::SEARCH || action == ActionType::LIST) {
        headers.push_back("Version");
        headers.push_back("Type");
        const bool showPlatform =
            action == ActionType::LIST ? true : search_requests_show_platform_column(requests, items);
        if (showPlatform) {
            headers.push_back("Platform");
        }
        headers.push_back("Description");
        if (action == ActionType::SEARCH) {
            output.blocks.push_back(
                make_command_table_block(headers, package_search_infos_to_rows(items, includeSystem, showPlatform)));
            output.packageTable.highlightTerms = package_search_terms_from_prompt(joined_search_prompt(requests));
        } else {
            output.blocks.push_back(
                make_command_table_block(headers, package_list_infos_to_rows(items, includeSystem)));
        }
    } else {
        headers.push_back("Version");
        headers.push_back("Summary");
        output.blocks.push_back(make_command_table_block(headers, package_list_infos_to_rows(items, includeSystem)));
    }
    if (items.empty()) {
        output.blocks.push_back(make_command_message_block("No results"));
    }
    for (const Request& request : requests) {
        if (orchestrator_compliance_prep::request_has_flag(request, "wide")) {
            output.packageTable.wide = true;
        }
        if (orchestrator_compliance_prep::request_has_flag(request, "no-wrap")) {
            output.packageTable.noWrap = true;
        }
    }
    output.success = true;
    output.succeeded = static_cast<int>(items.size());
    return output;
}

std::string format_search_result_footer(const std::vector<Request>& requests, const std::vector<PackageInfo>& items,
                                        const int totalElapsedMs) {
    std::ostringstream footer;
    const std::size_t itemCount = items.size();
    if (itemCount == 0) {
        footer << "No packages found.";
        return footer.str();
    }
    footer << itemCount << (itemCount == 1 ? " package found" : " packages found") << " in " << std::fixed
           << std::setprecision(2) << (static_cast<double>(totalElapsedMs) / 1000.0) << 's';
    const bool alreadyInstalled = itemCount == 1 && (items.front().installed == "true" || items.front().status == "installed");
    if (!alreadyInstalled && !requests.empty() && !requests.front().system.empty()) {
        std::string installTarget = requests.front().system + ":<name>";
        if (itemCount == 1) {
            installTarget = requests.front().system + ":" + package_table_display_name(items.front().name);
        }
        footer << ". Run 'rqp install " << installTarget << "' to install.";
    } else {
        footer << '.';
    }
    return footer.str();
}

CommandOutput package_search_output(const std::vector<Request>& requests, const std::vector<PackageInfo>& items,
                                    Executer* executor) {
    CommandOutput output = package_table_output(ActionType::SEARCH, requests, items);
    if (items.empty() && executor != nullptr && !requests.empty()) {
        Request listRequest = requests.front();
        listRequest.action = ActionType::LIST;
        listRequest.packages.clear();
        const std::vector<PackageInfo> catalog = executor->list(listRequest);
        if (const std::optional<std::string> suggestion =
                package_search_did_you_mean_suggestion(catalog, joined_search_prompt(requests));
            suggestion.has_value()) {
            output.blocks.push_back(
                make_command_message_block("Did you mean '" + suggestion.value() + "'?"));
        }
    }

    return output;
}

CommandOutput package_info_output(const Request& request, PackageInfo item) {
    CommandOutput output;
    output.mode = DisplayMode::INFO;
    output.sessionItems = {request_session_label(request)};
    if (!package_info_has_details(item)) {
        output.success = false;
        output.failed = 1;
        const std::string packageName =
            request.packages.empty() ? std::string {} : request.packages.front();
        const std::string system = request.system.empty() ? std::string {"rqp"} : request.system;
        output.blocks.push_back(make_command_message_block("error: package '" + packageName + "' not found in '" +
                                                           system + "'"));
        return output;
    }
    if (item.system.empty()) {
        item.system = request.system;
    }
    if (item.name.empty() && !request.packages.empty()) {
        item.name = request.packages.front();
    }
    output.blocks.push_back(make_command_raw_text_block(format_package_info(item)));
    output.success = true;
    output.succeeded = 1;
    return output;
}

std::vector<PackageInfo> collect_list_items(const std::vector<Request>& requests, Executer* executor) {
    std::vector<PackageInfo> items;
    for (const Request& request : requests) {
        auto listed = executor->list(request);
        for (auto& item : listed) {
            if (item.system.empty()) {
                item.system = request.system;
            }
            items.push_back(std::move(item));
        }
    }
    return items;
}

std::vector<PackageInfo> collect_outdated_items(const std::vector<Request>& requests, Executer* executor) {
    std::vector<PackageInfo> items;
    for (const Request& request : requests) {
        auto outdated = executor->outdated(request);
        for (auto& item : outdated) {
            if (item.system.empty()) {
                item.system = request.system;
            }
            items.push_back(std::move(item));
        }
    }
    return items;
}

std::vector<PackageInfo> collect_search_items(const std::vector<Request>& requests, Executer* executor) {
    std::vector<PackageInfo> items;
    for (const Request& request : requests) {
        auto searched = executor->search(request);
        for (auto& item : searched) {
            if (item.system.empty()) {
                item.system = request.system;
            }
            items.push_back(std::move(item));
        }
    }
    return items;
}

bool explicit_request_plugin_failed(Registry* registry, const std::vector<Request>& requests, std::string& system) {
    if (registry == nullptr) {
        return false;
    }
    for (const Request& request : requests) {
        if (request.system.empty()) {
            continue;
        }
        if (registry->getState(request.system) == PluginState::FAILED) {
            system = request.system;
            return true;
        }
    }
    return false;
}

int finish_failed_plugin_query(bool jsonOutput, const std::string& system) {
    const std::string message = "Plugin '" + system +
                                "' failed to load. The warning above names the file and line. Other backends are unaffected.";
    if (jsonOutput) {
        std::cout << "{\"ok\":false,\"error\":\"" << rqp_json_escape(message) << "\"}\n";
        std::cout.flush();
        return 1;
    }
    CommandOutput output;
    output.mode = DisplayMode::LIST;
    output.success = false;
    output.failed = 1;
    output.blocks.push_back(make_command_message_block(message));
    render_command_output(output);
    return 1;
}

bool search_requests_are_interactive(const std::vector<Request>& requests) {
    for (const Request& request : requests) {
        if (orchestrator_compliance_prep::request_has_flag(request, "interactive")) {
            return true;
        }
    }
    return false;
}

} // namespace

static int finish_artifact_resolution_failure(Executer* executor, bool jsonOutput) {
    if (executor == nullptr || executor->artifactFailureExitCode() != 2) {
        return 0;
    }
    if (jsonOutput) {
        emit_artifact_resolution_failure(true, false, executor->artifactFailureMessage(), executor->artifactFailureHint());
    }
    return 2;
}

int QueryWorkflow::run(const OrchestratorServices& services, ActionType action,
                     const std::vector<Request>& requests) {
    Executer* executor = services.executor;
    const ReqPackConfig& config = *services.config;
    const bool jsonOutput = config.display.jsonOutput;
    if (executor != nullptr) {
        executor->clearArtifactFailure();
    }

    if (action == ActionType::LIST) {
        const std::vector<PackageInfo> items = collect_list_items(requests, executor);
        if (const int artifactExit = finish_artifact_resolution_failure(executor, jsonOutput); artifactExit != 0) {
            return artifactExit;
        }
        std::string failedSystem;
        if (explicit_request_plugin_failed(services.registry, requests, failedSystem)) {
            return finish_failed_plugin_query(jsonOutput, failedSystem);
        }
        if (jsonOutput) {
            emit_query_packages_json(ActionType::LIST, items);
            return 0;
        }
        render_command_output(package_table_output(ActionType::LIST, requests, items));
        return 0;
    }

    if (action == ActionType::OUTDATED) {
        const std::vector<PackageInfo> items = collect_outdated_items(requests, executor);
        if (const int artifactExit = finish_artifact_resolution_failure(executor, jsonOutput); artifactExit != 0) {
            return artifactExit;
        }
        std::string failedSystem;
        if (explicit_request_plugin_failed(services.registry, requests, failedSystem)) {
            return finish_failed_plugin_query(jsonOutput, failedSystem);
        }
        if (jsonOutput) {
            emit_query_packages_json(ActionType::OUTDATED, items);
            return 0;
        }
        if (items.empty()) {
            CommandOutput output;
            output.mode = DisplayMode::OUTDATED;
            output.success = true;
            std::string system = requests.empty() ? std::string {} : requests.front().system;
            const std::string message = system.empty() ? "✓ All packages are up to date"
                                                       : "✓ All " + system + " packages are up to date";
            output.blocks.push_back(make_command_message_block(message));
            render_command_output(output);
            return 0;
        }
        render_command_output(package_table_output(ActionType::OUTDATED, requests, items));
        return 0;
    }

    if (action == ActionType::SEARCH) {
        const auto wallStartedAt = std::chrono::steady_clock::now();
        const std::vector<PackageInfo> items = collect_search_items(requests, executor);
        std::string failedSystem;
        if (explicit_request_plugin_failed(services.registry, requests, failedSystem)) {
            return finish_failed_plugin_query(jsonOutput, failedSystem);
        }

        if (!jsonOutput && search_requests_are_interactive(requests) && isatty(STDIN_FILENO) != 0) {
            if (const std::optional<SearchInteractiveSelection> selection =
                    pick_search_result_interactive(items, requests.front().system, true);
                selection.has_value()) {
                Request installRequest;
                installRequest.action = ActionType::INSTALL;
                installRequest.system = requests.front().system;
                installRequest.packages = {selection->installSpecifier};
                Orchestrator installOrchestrator({installRequest}, config);
                return installOrchestrator.run();
            }
            return 0;
        }

        if (jsonOutput) {
            emit_query_packages_json(ActionType::SEARCH, items);
            return 0;
        }

        render_command_output(package_search_output(requests, items, executor));
        const int totalElapsedMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                        std::chrono::steady_clock::now() - wallStartedAt)
                                                        .count());
        Logger::instance().displayUnindentedText(
            "\n" + format_search_result_footer(requests, items, totalElapsedMs));
        Logger::instance().flushSync();
        return 0;
    }

    const PackageInfo item = executor->info(requests.front());
    if (jsonOutput) {
        const CommandOutput output = package_info_output(requests.front(), item);
        emit_query_info_json(requests.front(), item, output.success);
        return output.success ? 0 : 1;
    }
    const CommandOutput output = package_info_output(requests.front(), item);
    render_command_output(output);
    return output.success ? 0 : 1;
}

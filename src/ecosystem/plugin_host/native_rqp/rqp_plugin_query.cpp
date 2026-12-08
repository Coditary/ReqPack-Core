#include "rqp_plugin_internal.h"

#include "platform/common/artifact_context.h"
#include "ecosystem/plugin_host/api/plugin_bundle.h"
#include "ecosystem/registry/registry_database.h"
#include "ecosystem/registry/registry_database_store.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {

std::string to_lower_copy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

void collect_materialized_plugin_scripts(const std::filesystem::path& root,
                                         std::map<std::string, std::filesystem::path>& scriptPaths) {
    plugin_bundle_foreach_materialized_plugin(root, [&](const PluginBundleProbe& probe) {
        const std::string pluginId = to_lower_copy(probe.metadata.name);
        if (pluginId == BUILTIN_RQP_PLUGIN_ID) {
            return;
        }

        scriptPaths[pluginId] = probe.runScriptPath;
    });
}

std::map<std::string, std::filesystem::path> installed_plugin_script_paths(const ReqPackConfig& config) {
    std::map<std::string, std::filesystem::path> scriptPaths;
    collect_materialized_plugin_scripts(std::filesystem::path(config.registry.pluginDirectory), scriptPaths);

    std::error_code error;
    const std::filesystem::path workspacePluginDirectory = std::filesystem::current_path(error) / "plugins";
    const std::filesystem::path configuredPluginDirectory = std::filesystem::path(config.registry.pluginDirectory);
    if (!error && workspacePluginDirectory != configuredPluginDirectory) {
        collect_materialized_plugin_scripts(workspacePluginDirectory, scriptPaths);
    }

    return scriptPaths;
}

std::string try_read_text_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        return {};
    }

    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

std::string plugin_version_from_script_text(const std::string& script) {
    static const std::regex versionPattern(R"(function\s+plugin\.getVersion\s*\(\s*\)\s*return\s*["']([^"']+)["'])");

    if (script.empty()) {
        return {};
    }

    std::smatch match;
    if (!std::regex_search(script, match, versionPattern) || match.size() < 2) {
        return {};
    }

    return match[1].str();
}

std::string plugin_version_from_script(const std::filesystem::path& scriptPath) {
    if (const std::optional<PluginBundleLayout> layout = plugin_bundle_read_directory(scriptPath.parent_path());
        layout.has_value()) {
        return layout->metadata.version;
    }

    return plugin_version_from_script_text(try_read_text_file(scriptPath));
}

PackageInfo installed_plugin_info(const std::string& pluginId, const RegistryRecord* record, const std::string& version,
                                  const std::string& fallbackType, const std::string& fallbackDescription) {
    PackageInfo info;
    info.system = BUILTIN_RQP_PLUGIN_ID;
    info.name = pluginId;
    info.packageId = pluginId;
    info.version = version;
    info.status = "installed";
    info.installed = "true";
    info.packageType = fallbackType;

    std::string description = fallbackDescription;
    if (record != nullptr) {
        if (record->alias) {
            info.packageType = "alias";
        } else if (!record->role.empty()) {
            info.packageType = record->role;
        }

        if (!record->description.empty()) {
            description = record->description;
        }

        info.sourceUrl = record->source;
    }

    info.summary = description;
    info.description = description;
    return info;
}

std::vector<std::string> search_terms_from_prompt(const std::string& prompt) {
    std::vector<std::string> terms;
    std::string current;

    for (const char character : prompt) {
        if (std::isspace(static_cast<unsigned char>(character)) != 0) {
            if (!current.empty()) {
                terms.push_back(std::move(current));
                current.clear();
            }
            continue;
        }

        current.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }

    if (!current.empty()) {
        terms.push_back(std::move(current));
    }

    return terms;
}

bool package_matches_search_terms(const PackageInfo& info, const std::vector<std::string>& terms) {
    if (terms.empty()) {
        return true;
    }

    std::string haystack;
    const auto append = [&](const std::string& value) {
        if (value.empty()) {
            return;
        }
        if (!haystack.empty()) {
            haystack.push_back('\n');
        }
        haystack += to_lower_copy(value);
    };

    append(info.name);
    append(info.packageId);
    append(info.version);
    append(info.summary);
    append(info.description);
    append(info.sourceUrl);
    append(info.packageType);

    return std::all_of(terms.begin(), terms.end(),
                       [&](const std::string& term) { return haystack.find(term) != std::string::npos; });
}

bool is_installed_rqp_package_search_item(const PackageInfo& info) {
    return info.system == BUILTIN_RQP_PLUGIN_ID && info.installed == "true" && info.packageType.empty();
}

std::string joined_systems(const std::vector<std::string>& systems) {
    return rq_join_systems(systems);
}

std::pair<std::string, std::string> split_package_name_version(std::string value) {
    const std::size_t versionSeparator = value.rfind('@');
    if (versionSeparator == std::string::npos || versionSeparator == 0 || versionSeparator + 1 >= value.size()) {
        return {std::move(value), {}};
    }
    return {value.substr(0, versionSeparator), value.substr(versionSeparator + 1)};
}

std::string version_from_registry_record(const RegistryRecord& record) {
    if (registry_record_is_package_entry(record)) {
        return {};
    }
    if (!record.bundlePath.empty()) {
        if (const std::optional<PluginBundleLayout> layout = plugin_bundle_find_root(record.bundlePath, record.name);
            layout.has_value()) {
            return layout->metadata.version;
        }
    }

    std::error_code error;
    const std::filesystem::path sourcePath(record.source);
    if (std::filesystem::exists(sourcePath, error) && !error && std::filesystem::is_directory(sourcePath, error) &&
        !error) {
        if (const std::optional<PluginBundleLayout> layout = plugin_bundle_find_root(sourcePath, record.name);
            layout.has_value()) {
            return layout->metadata.version;
        }
    }

    return plugin_version_from_script_text(record.script);
}

PackageInfo rq_repository_info_item(const RqRepositoryPackage& package, bool installed) {
    PackageInfo info;
    info.system = BUILTIN_RQP_PLUGIN_ID;
    info.name = package.name;
    info.packageId = package.name;
    info.version = package.version + "-" + std::to_string(package.release) + "+r" + std::to_string(package.revision);
    info.status = installed ? "installed" : "available";
    info.installed = installed ? "true" : "false";
    info.summary = package.summary;
    info.description = package.summary;
    info.packageType = "package";
    info.architecture = package.architecture;
    info.targetSystems = joined_systems(package.systems);
    info.sourceUrl = package.url;
    info.repository = package.repository;
    info.tags = package.tags;
    return info;
}

PackageInfo registry_plugin_info(const RegistryRecord& record) {
    PackageInfo info;
    info.system = BUILTIN_RQP_PLUGIN_ID;
    info.name = record.name;
    info.packageId = record.name;
    info.version = version_from_registry_record(record);
    info.packageType = record.alias ? "alias" : (record.role.empty() ? "plugin" : record.role);
    info.sourceUrl = record.source;

    if (record.alias && !record.source.empty()) {
        info.summary = record.description.empty() ? ("Alias for " + record.source) : record.description;
    } else if (registry_record_is_package_entry(record)) {
        info.summary = record.description.empty() ? "Registry package" : record.description;
    } else {
        info.summary = record.description.empty() ? "Registry plugin" : record.description;
    }
    info.description = info.summary;
    return info;
}

PackageInfo rq_info_item(const std::string& name, const std::string& version, const std::string& description) {
    PackageInfo info;
    info.name = name;
    info.version = version;
    info.summary = description;
    info.description = description;
    return info;
}

bool iequals(const std::string& left, const std::string& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (std::tolower(static_cast<unsigned char>(left[index])) !=
            std::tolower(static_cast<unsigned char>(right[index]))) {
            return false;
        }
    }
    return true;
}

std::string rqp_list_dedup_key(const PackageInfo& info) {
    const std::string packageId = to_lower_copy(info.packageId);
    const std::string name = to_lower_copy(info.name);
    if (!packageId.empty()) {
        return packageId + '\1' + name;
    }
    if (!info.version.empty()) {
        return name + '\1' + to_lower_copy(info.version);
    }
    return name;
}

std::vector<std::string> installed_request_names(const RqpInstalledPackage& installed) {
    std::vector<std::string> names;
    const auto appendUnique = [&](const std::string& candidate) {
        if (candidate.empty()) {
            return;
        }
        for (const std::string& existing : names) {
            if (iequals(existing, candidate)) {
                return;
            }
        }
        names.push_back(candidate);
    };

    appendUnique(rqp_canonical_package_name(installed.metadata.name));
    if (!rqp_is_artifact_path_name(installed.source.requestName)) {
        appendUnique(rqp_canonical_package_name(installed.source.requestName));
    }
    return names;
}

} // namespace

std::string rqp_canonical_package_name(std::string rawName) {
    const std::size_t slash = rawName.find_last_of("/\\");
    if (slash != std::string::npos && slash + 1 < rawName.size()) {
        rawName = rawName.substr(slash + 1);
    }
    std::string lower = rawName;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".rqp") == 0) {
        rawName.erase(rawName.size() - 4);
        static const std::regex pattern(
            R"(^(.+?)-\d+\.\d+(?:\.\d+)?(?:[-+][\w.]+)?-(?:linux|darwin|windows|win32|macos)-[\w.-]+$)",
            std::regex::icase);
        std::smatch match;
        if (std::regex_match(rawName, match, pattern) && match.size() > 1) {
            return match[1].str();
        }
    }
    return rawName;
}

bool rqp_is_artifact_path_name(const std::string& name) {
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
        return true;
    }
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".rqp") == 0;
}

std::vector<Package> RqpPlugin::getMissingPackages(const std::vector<Package>& packages) {
    std::vector<Package> missingPackages;
    const RqpStateStore stateStore(config_);
    const std::vector<RqpInstalledPackage> installedPackages = stateStore.listInstalled();
    for (const Package& package : packages) {
        const bool installed =
            !stateStore.findInstalledAmong(installedPackages, package.name, package.version).empty();
        const ActionType action =
            package.action == ActionType::UNKNOWN ? ActionType::INSTALL : package.action;
        if (action == ActionType::REMOVE) {
            if (installed) {
                missingPackages.push_back(package);
            }
            continue;
        }
        if (action == ActionType::UPDATE) {
            if (!installed) {
                continue;
            }
            bool hasNewer = false;
            for (const PackageInfo& outdated : this->outdated({})) {
                if (to_lower_copy(outdated.name) == to_lower_copy(package.name)) {
                    hasNewer = true;
                    break;
                }
            }
            if (hasNewer) {
                missingPackages.push_back(package);
            }
            continue;
        }
        if (!installed) {
            missingPackages.push_back(package);
        }
    }
    return missingPackages;
}

PluginCapabilities RqpPlugin::capabilities() const {
    PluginCapabilities capabilities;
    capabilities.present = true;
    capabilities.defaultScope = "user";

    ScopeCapability user;
    user.types = {"app/cli", "plugin/pkg-mgr"};
    user.defaultType = "app/cli";

    ScopeCapability project;
    project.types = {"lib", "devel", "app/cli", "asset"};
    project.defaultType = "lib";
    project.groups = {"runtime", "dev", "build", "optional"};
    project.nativeManifests = {"reqpack.lua"};

    ScopeCapability cache;
    cache.types = {"any"};
    cache.defaultType = "any";

    capabilities.scopes = {{"user", std::move(user)}, {"project", std::move(project)}, {"cache", std::move(cache)}};
    return capabilities;
}

namespace {

void annotate_installed_artifact(PackageInfo& info, const RqpInstalledPackage& installed, const PluginCallContext& context) {
    info.paths = artifact_paths_from_install_root(installed.stateDir);
    info.hasPaths = true;
    if (!context.artifact.legacy && !context.artifact.scope.empty()) {
        info.scope = context.artifact.scope;
    } else if (info.scope.empty()) {
        info.scope = "user";
    }

    if (!context.artifact.legacy && !context.artifact.type.empty() && context.artifact.type != "any") {
        info.artifactType = context.artifact.type;
    } else if (!info.paths.include.empty()) {
        info.artifactType = "devel";
    } else if (!info.paths.lib.empty()) {
        info.artifactType = "lib";
    } else {
        info.artifactType = "app/cli";
    }
}

}  // namespace

std::vector<PackageInfo> RqpPlugin::list(const PluginCallContext& context) {
    std::vector<PackageInfo> packages;
    std::set<std::string> emittedListKeys;
    std::set<std::string> emittedAliasNameVersions;
    std::map<std::string, std::string> installedVersions;
    std::map<std::string, RegistryRecord> recordsByName;
    std::vector<RegistryRecord> aliasRecords;
    RqpStateStore stateStore(config_);

    RegistryDatabase registryDatabase(config_);
    if (registryDatabase.ensureReady()) {
        for (const RegistryRecord& record : registryDatabase.getAllRecords()) {
            const std::string normalizedName = to_lower_copy(record.name);
            if (normalizedName.empty()) {
                continue;
            }
            if (record.alias) {
                aliasRecords.push_back(record);
                continue;
            }
            recordsByName[normalizedName] = record;
        }
    }

    const auto appendPackage = [&](PackageInfo info) {
        if (info.packageType == "alias") {
            const std::string aliasNameVersion =
                to_lower_copy(info.name) + '\1' + to_lower_copy(info.version);
            if (aliasNameVersion.size() <= 1 || !emittedAliasNameVersions.insert(aliasNameVersion).second) {
                return;
            }
        }
        const std::string listKey = rqp_list_dedup_key(info);
        if (listKey.empty() || !emittedListKeys.insert(listKey).second) {
            return;
        }
        packages.push_back(std::move(info));
    };

    const RegistryRecord* builtinRecord = nullptr;
    if (const auto builtinIt = recordsByName.find(BUILTIN_RQP_PLUGIN_ID); builtinIt != recordsByName.end()) {
        builtinRecord = &builtinIt->second;
    }

    const std::string builtinVersion = this->getVersion();
    installedVersions[BUILTIN_RQP_PLUGIN_ID] = builtinVersion;
    appendPackage(
        installed_plugin_info(BUILTIN_RQP_PLUGIN_ID, builtinRecord, builtinVersion, "builtin", this->getName()));

    for (const RqpInstalledPackage& installed : stateStore.listInstalled()) {
        PackageInfo installedInfo = packageInfoFromInstalled(installed);
        annotate_installed_artifact(installedInfo, installed, context);
        appendPackage(installedInfo);
        for (const std::string& requestName : installed_request_names(installed)) {
            const std::string canonicalRequest = rqp_canonical_package_name(requestName);
            if (iequals(canonicalRequest, rqp_canonical_package_name(installed.metadata.name))) {
                continue;
            }
            PackageInfo aliasInfo = installedInfo;
            aliasInfo.name = canonicalRequest;
            aliasInfo.packageType = "alias";
            if (aliasInfo.summary.empty()) {
                aliasInfo.summary = "Alias for " + installed.metadata.name;
            }
            aliasInfo.description = aliasInfo.summary;
            appendPackage(std::move(aliasInfo));
        }
    }

    for (const auto& [pluginId, scriptPath] : installed_plugin_script_paths(config_)) {
        const RegistryRecord* record = nullptr;
        if (const auto it = recordsByName.find(pluginId); it != recordsByName.end()) {
            record = &it->second;
        }

        const std::string version = plugin_version_from_script(scriptPath);
        installedVersions[pluginId] = version;
        appendPackage(installed_plugin_info(pluginId, record, version, "plugin", "Locally installed plugin"));
    }

    for (const RegistryRecord& record : aliasRecords) {
        const std::string normalizedAlias = to_lower_copy(record.name);
        const std::string normalizedTarget = to_lower_copy(record.source);
        if (normalizedAlias.empty() || normalizedTarget.empty()) {
            continue;
        }
        if (!installedVersions.contains(normalizedTarget)) {
            continue;
        }

        appendPackage(
            installed_plugin_info(normalizedAlias, &record, installedVersions[normalizedTarget], "alias",
                                  record.description.empty() ? "Alias for " + normalizedTarget : record.description));
    }

    std::sort(packages.begin(), packages.end(),
              [](const PackageInfo& left, const PackageInfo& right) { return left.name < right.name; });

    for (PackageInfo& package : packages) {
        if (package.description.empty()) {
            package.description = package.summary;
        }
    }

    return packages;
}

std::vector<PackageInfo> RqpPlugin::outdated(const PluginCallContext& context) {
    (void)context;
    return {};
}

std::vector<PackageInfo> RqpPlugin::search(const PluginCallContext& context, const std::string& prompt) {
    std::vector<PackageInfo> results;
    std::set<std::string> emittedListKeys;
    const std::vector<std::string> terms = search_terms_from_prompt(prompt);

    for (PackageInfo info : this->list(context)) {
        if (is_installed_rqp_package_search_item(info) || !package_matches_search_terms(info, terms)) {
            continue;
        }

        const std::string listKey = rqp_list_dedup_key(info);
        if (listKey.empty() || !emittedListKeys.insert(listKey).second) {
            continue;
        }

        results.push_back(std::move(info));
    }

    RegistryDatabase registryDatabase(config_);
    if (registryDatabase.ensureReady()) {
        for (const RegistryRecord& record : registryDatabase.getAllRecords()) {
            if (registry_record_is_package_entry(record)) {
                continue;
            }
            PackageInfo info = registry_plugin_info(record);
            const std::string listKey = rqp_list_dedup_key(info);
            if (listKey.empty() || emittedListKeys.contains(listKey)) {
                continue;
            }
            if (!package_matches_search_terms(info, terms)) {
                continue;
            }

            emittedListKeys.insert(listKey);
            results.push_back(std::move(info));
        }
    }

    const std::vector<RqRepositoryIndex> indexes = loadRepositoryIndexes(context);
    const std::set<std::string> hostSystems = rq_host_system_tokens(*HostInfoService::currentSnapshot());
    for (const RqRepositoryIndex& index : indexes) {
        for (const RqRepositoryPackage& package : index.packages) {
            if (!rq_architecture_matches(package.architecture, rq_host_architecture())) {
                continue;
            }
            if (!rq_system_matches(package.systems, hostSystems, rq_merged_system_aliases(config_))) {
                continue;
            }

            PackageInfo info = rq_repository_info_item(package, false);
            const std::string listKey = rqp_list_dedup_key(info);
            if (listKey.empty() || emittedListKeys.contains(listKey)) {
                continue;
            }
            if (!package_matches_search_terms(info, terms)) {
                continue;
            }

            emittedListKeys.insert(listKey);
            results.push_back(std::move(info));
        }
    }

    std::sort(results.begin(), results.end(),
              [](const PackageInfo& left, const PackageInfo& right) { return left.name < right.name; });
    return results;
}

PackageInfo RqpPlugin::info(const PluginCallContext& context, const std::string& packageName) {
    const auto [resolvedName, requestedVersion] = split_package_name_version(packageName);
    std::vector<RqpInstalledPackage> matches = RqpStateStore(config_).findInstalled(resolvedName, requestedVersion);
    if (!matches.empty()) {
        if (matches.size() > 1) {
            return packageInfoMultipleInstalled(resolvedName, std::move(matches));
        }
        return packageInfoFromInstalled(matches.front());
    }

    const std::vector<RqRepositoryIndex> indexes = loadRepositoryIndexes(context);
    const std::optional<RqRepositoryPackage> candidate =
        rq_repository_resolve_package(indexes, resolvedName, requestedVersion, rq_host_architecture(),
                                      rq_host_system_tokens(*HostInfoService::currentSnapshot()), config_);
    if (candidate.has_value()) {
        return rq_repository_info_item(candidate.value(), false);
    }

    RegistryDatabase registryDatabase(config_);
    if (registryDatabase.ensureReady()) {
        if (const std::optional<RegistryRecord> record = registryDatabase.getRecord(resolvedName); record.has_value()) {
            return registry_plugin_info(record.value());
        }
    }
    return {};
}

std::optional<Package> RqpPlugin::resolvePackage(const PluginCallContext& context, const Package& package) {
    RqpStateStore stateStore(config_);
    std::vector<RqpInstalledPackage> matches = stateStore.findInstalled(package.name, package.version);
    if (matches.empty() && !package.version.empty()) {
        matches = stateStore.findInstalled(package.name);
    }
    if (!matches.empty()) {
        std::sort(matches.begin(), matches.end(), compareInstalledVersions);
        Package resolved = package;
        resolved.version = installedVersionString(matches.back().metadata);
        return resolved;
    }

    const std::vector<RqRepositoryIndex> indexes = loadRepositoryIndexes(context);
    const std::optional<RqRepositoryPackage> candidate =
        rq_repository_resolve_package(indexes, package.name, package.version, rq_host_architecture(),
                                      rq_host_system_tokens(*HostInfoService::currentSnapshot()), config_);
    if (!candidate.has_value()) {
        return std::nullopt;
    }

    Package resolved = package;
    resolved.version =
        candidate->version + "-" + std::to_string(candidate->release) + "+r" + std::to_string(candidate->revision);
    return resolved;
}

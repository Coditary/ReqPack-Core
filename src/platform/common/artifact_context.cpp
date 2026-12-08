#include "platform/common/artifact_context.h"

#include "platform/common/types.h"

#include <rqp/security/json_util.h>

#include <algorithm>
#include <cctype>
#include <iostream>
#include <sstream>

namespace {

const char* kCoreBases[] = {"app", "lib", "devel", "plugin", "asset", "runtime", "toolchain", "any"};
const char* kScopes[] = {"system", "user", "project", "env", "cache"};
const char* kGroups[] = {"runtime", "dev", "build", "optional"};

std::string to_lower_copy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

std::string trim_copy(std::string value) {
    const auto begin = std::find_if_not(value.begin(), value.end(),
                                        [](unsigned char character) { return std::isspace(character) != 0; });
    const auto end = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char character) {
                         return std::isspace(character) != 0;
                     }).base();
    if (begin >= end) {
        return {};
    }
    return std::string(begin, end);
}

bool contains_string(const std::vector<std::string>& values, const std::string& needle) {
    return std::find(values.begin(), values.end(), needle) != values.end();
}

std::string join_strings(const std::vector<std::string>& values) {
    std::ostringstream stream;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index > 0) {
            stream << ", ";
        }
        stream << values[index];
    }
    return stream.str();
}

std::string scope_example(const std::string& scope, const std::string& command, const std::string& pluginId,
                          const std::vector<std::string>& packages) {
    std::string flag = "--scope " + scope;
    if (scope == "system") {
        flag = "-S";
    } else if (scope == "user") {
        flag = "-g";
    } else if (scope == "project") {
        flag = "-p";
    } else if (scope == "env") {
        flag = "-e <name>";
    } else if (scope == "cache") {
        flag = "--cache";
    }

    std::ostringstream stream;
    stream << "rqp " << command << ' ' << flag << ' ' << pluginId;
    if (!packages.empty() && !packages.front().empty()) {
        stream << ' ' << packages.front();
    }
    return stream.str();
}

std::string supported_scope_hints(const ArtifactResolveInput& input) {
    std::ostringstream stream;
    bool first = true;
    for (const auto& [scope, capability] : input.capabilities.scopes) {
        (void)capability;
        if (!first) {
            stream << '\n';
        }
        first = false;
        stream << scope_example(scope, input.command, input.pluginId, input.packages);
    }
    return stream.str();
}

bool scope_supports_requested_type(const ScopeCapability& scope, const std::string& requested) {
    if (requested == "any") {
        return true;
    }
    for (const std::string& supported : scope.types) {
        if (supported == "any" || artifact_type_matches(requested, supported) ||
            artifact_type_matches(supported, requested)) {
            return true;
        }
    }
    return false;
}

bool assign_parsed_type(ArtifactContext& context, const ParsedArtifactType& parsed) {
    if (!parsed.ok) {
        return false;
    }
    context.type = parsed.full;
    context.baseType = parsed.base;
    if (parsed.subtype.empty()) {
        context.subtype.reset();
    } else {
        context.subtype = parsed.subtype;
    }
    return true;
}

std::optional<std::string> manifest_scope(const PluginCapabilities& capabilities, const std::string& absoluteDir,
                                          const std::vector<std::string>& directoryEntries) {
    for (const auto& [scope, capability] : capabilities.scopes) {
        for (const std::string& manifest : capability.nativeManifests) {
            if (manifest.find('/') != std::string::npos || manifest.find('\\') != std::string::npos) {
                if (artifact_manifest_visible(absoluteDir, manifest)) {
                    return scope;
                }
            } else if (contains_string(directoryEntries, manifest)) {
                return scope;
            }
        }
    }
    return std::nullopt;
}

std::string flag_suffix(const std::string& flag) {
    const std::string prefix = ARTIFACT_FLAG_PREFIX;
    if (flag.rfind(prefix, 0) != 0) {
        return {};
    }
    return flag.substr(prefix.size());
}

void erase_artifact_flags(std::vector<std::string>& flags) {
    flags.erase(std::remove_if(flags.begin(), flags.end(),
                               [](const std::string& flag) {
                                   return flag.rfind(ARTIFACT_FLAG_PREFIX, 0) == 0;
                               }),
                flags.end());
}

}  // namespace

bool is_core_artifact_base(const std::string& base) {
    const std::string normalized = to_lower_copy(base);
    for (const char* candidate : kCoreBases) {
        if (normalized == candidate) {
            return true;
        }
    }
    return false;
}

bool is_install_scope(const std::string& scope) {
    const std::string normalized = to_lower_copy(scope);
    for (const char* candidate : kScopes) {
        if (normalized == candidate) {
            return true;
        }
    }
    return false;
}

bool is_dependency_group(const std::string& group) {
    const std::string normalized = to_lower_copy(group);
    for (const char* candidate : kGroups) {
        if (normalized == candidate) {
            return true;
        }
    }
    return false;
}

ParsedArtifactType parse_artifact_type(const std::string& raw) {
    ParsedArtifactType parsed;
    const std::string value = to_lower_copy(trim_copy(raw));
    if (value.empty()) {
        parsed.error = "invalid value for flag '--type'";
        return parsed;
    }

    for (const unsigned char character : value) {
        const bool allowed = std::islower(character) != 0 || std::isdigit(character) != 0 || character == '/' ||
                             character == '.' || character == '_' || character == '+' || character == '-';
        if (!allowed) {
            parsed.error = "invalid value for flag '--type': " + raw;
            return parsed;
        }
    }

    const std::size_t slash = value.find('/');
    if (slash == std::string::npos) {
        parsed.base = value;
    } else if (slash == 0 || slash + 1 >= value.size() || value.find('/', slash + 1) != std::string::npos) {
        parsed.error = "invalid value for flag '--type': " + raw;
        return parsed;
    } else {
        parsed.base = value.substr(0, slash);
        parsed.subtype = value.substr(slash + 1);
    }

    if (!is_core_artifact_base(parsed.base)) {
        parsed.error = "invalid value for flag '--type': " + raw;
        return parsed;
    }

    parsed.full = parsed.subtype.empty() ? parsed.base : parsed.base + "/" + parsed.subtype;
    parsed.ok = true;
    return parsed;
}

bool artifact_type_matches(const std::string& filter, const std::string& candidate) {
    if (filter.empty() || candidate.empty()) {
        return false;
    }
    if (filter == "any" || candidate == "any" || filter == candidate) {
        return true;
    }
    return candidate.size() > filter.size() && candidate.compare(0, filter.size(), filter) == 0 &&
           candidate[filter.size()] == '/';
}

ArtifactResolution resolve_artifact_context(const ArtifactResolveInput& input) {
    ArtifactResolution resolution;
    ArtifactContext& context = resolution.context;
    context.dir = input.absoluteDir.empty() ? absolute_artifact_dir(input.selection.dir) : input.absoluteDir;
    const ArtifactSelection& selection = input.selection;

    auto fail = [&](std::string error, std::string hint) {
        resolution.ok = false;
        resolution.error = std::move(error);
        resolution.hint = std::move(hint);
        return resolution;
    };

    if (selection.scopeExplicit) {
        const std::string requested = selection.scope.value_or("");
        if (!is_install_scope(requested)) {
            return fail("invalid value for flag '--scope': " + requested, "scopes: system, user, project, env, cache");
        }
    }
    if (selection.typeExplicit) {
        const ParsedArtifactType parsed = parse_artifact_type(selection.type.value_or(""));
        if (!parsed.ok) {
            return fail(parsed.error, "base type must be one of: app, lib, devel, plugin, asset, runtime, toolchain, any");
        }
    }
    if (selection.groupExplicit) {
        const std::string group = to_lower_copy(selection.group.value_or(""));
        if (!is_dependency_group(group)) {
            return fail("invalid value for flag '--group': " + selection.group.value_or(""),
                        "groups: runtime, dev, build, optional");
        }
    }

    if (!input.capabilities.present) {
        context.legacy = true;
        context.scope = selection.scopeExplicit ? selection.scope.value_or("") : "";
        if (context.scope == "env") {
            if (!selection.envName.has_value() || selection.envName->empty()) {
                return fail("scope 'env' requires a name",
                            scope_example("env", input.command, input.pluginId, input.packages));
            }
            context.env = selection.envName;
        }
        if (selection.typeExplicit) {
            if (!assign_parsed_type(context, parse_artifact_type(selection.type.value_or("")))) {
                return fail(parse_artifact_type(selection.type.value_or("")).error,
                            "base type must be one of: app, lib, devel, plugin, asset, runtime, toolchain, any");
            }
        } else {
            context.type = "any";
            context.baseType = "any";
            context.subtype.reset();
        }
        if (context.scope == "project") {
            context.group = to_lower_copy(selection.group.value_or("runtime"));
            if (!is_dependency_group(context.group)) {
                return fail("invalid value for flag '--group': " + context.group,
                            "groups: runtime, dev, build, optional");
            }
        } else if (selection.groupExplicit) {
            return fail("dependency group is only valid for project scope", "pass -p or --scope project");
        }
        resolution.ok = true;
        return resolution;
    }

    context.legacy = false;
    std::string chosen;
    if (selection.scopeExplicit) {
        chosen = selection.scope.value_or("");
        if (find_scope_capability(input.capabilities, chosen) == nullptr) {
            return fail("plugin '" + input.pluginId + "' does not support scope '" + chosen + "'",
                        supported_scope_hints(input));
        }
    } else if (input.capabilities.scopes.size() == 1) {
        chosen = input.capabilities.scopes.front().first;
    } else {
        std::optional<std::string> detected;
        if (input.hookDefined && input.hookScope.has_value() && !input.hookScope->empty()) {
            detected = to_lower_copy(input.hookScope.value());
        }
        if (!detected.has_value()) {
            detected = manifest_scope(input.capabilities, input.absoluteDir, input.directoryEntries);
        }
        if (detected.has_value()) {
            if (find_scope_capability(input.capabilities, detected.value()) == nullptr) {
                return fail("plugin '" + input.pluginId + "' resolve_scope returned unsupported scope '" +
                                detected.value() + "'",
                            supported_scope_hints(input));
            }
            chosen = detected.value();
        } else if (input.capabilities.defaultScope.has_value() && !input.capabilities.defaultScope->empty()) {
            chosen = to_lower_copy(input.capabilities.defaultScope.value());
            if (find_scope_capability(input.capabilities, chosen) == nullptr) {
                return fail("plugin '" + input.pluginId + "' default_scope '" + chosen + "' is not supported",
                            supported_scope_hints(input));
            }
        } else {
            return fail("plugin '" + input.pluginId + "' needs an explicit scope", supported_scope_hints(input));
        }
    }

    context.scope = chosen;
    if (chosen == "env") {
        if (!selection.envName.has_value() || selection.envName->empty()) {
            return fail("scope 'env' requires a name",
                        scope_example("env", input.command, input.pluginId, input.packages));
        }
        context.env = selection.envName;
    }

    const ScopeCapability* scope = find_scope_capability(input.capabilities, chosen);
    if (scope == nullptr) {
        return fail("plugin '" + input.pluginId + "' does not support scope '" + chosen + "'",
                    supported_scope_hints(input));
    }

    if (chosen == "project") {
        context.group = to_lower_copy(selection.group.value_or("runtime"));
        const std::vector<std::string> allowed =
            scope->groups.empty() ? std::vector<std::string> {"runtime", "dev", "build", "optional"} : scope->groups;
        if (!contains_string(allowed, context.group)) {
            return fail("dependency group '" + context.group + "' is not supported for plugin '" + input.pluginId +
                            "' scope 'project'",
                        "supported groups: " + join_strings(allowed));
        }
    } else if (selection.groupExplicit) {
        return fail("dependency group is only valid for project scope", "pass -p or --scope project");
    }

    if (selection.typeExplicit) {
        const ParsedArtifactType parsed = parse_artifact_type(selection.type.value_or(""));
        if (!parsed.ok) {
            return fail(parsed.error, "base type must be one of: app, lib, devel, plugin, asset, runtime, toolchain, any");
        }
        if (!scope_supports_requested_type(*scope, parsed.full)) {
            return fail("plugin '" + input.pluginId + "' scope '" + chosen + "' does not support type '" + parsed.full +
                            "'",
                        "supported types: " + join_strings(scope->types));
        }
        assign_parsed_type(context, parsed);
    } else if (scope->types.size() == 1) {
        const ParsedArtifactType parsed = parse_artifact_type(scope->types.front());
        if (!parsed.ok) {
            return fail("plugin '" + input.pluginId + "' declared invalid type '" + scope->types.front() + "'",
                        "base type must be one of: app, lib, devel, plugin, asset, runtime, toolchain, any");
        }
        assign_parsed_type(context, parsed);
    } else if (scope->defaultType.has_value()) {
        const ParsedArtifactType parsed = parse_artifact_type(scope->defaultType.value());
        if (!parsed.ok || !scope_supports_requested_type(*scope, parsed.full)) {
            return fail("plugin '" + input.pluginId + "' default type '" + scope->defaultType.value() +
                            "' is not supported for scope '" + chosen + "'",
                        "supported types: " + join_strings(scope->types));
        }
        assign_parsed_type(context, parsed);
    } else {
        return fail("plugin '" + input.pluginId + "' scope '" + chosen + "' needs an explicit artifact type",
                    "supported types: " + join_strings(scope->types));
    }

    resolution.ok = true;
    return resolution;
}

std::string absolute_artifact_dir(const std::string& dir) {
    const std::filesystem::path path = dir.empty() ? std::filesystem::current_path() : std::filesystem::path(dir);
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        return path.lexically_normal().string();
    }
    return absolute.lexically_normal().string();
}

std::vector<std::string> directory_entry_names(const std::string& absoluteDir) {
    std::vector<std::string> names;
    std::error_code error;
    if (!std::filesystem::is_directory(absoluteDir, error) || error) {
        return names;
    }
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(absoluteDir, error)) {
        if (error) {
            break;
        }
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool artifact_manifest_visible(const std::string& absoluteDir, const std::string& manifest) {
    if (manifest.empty()) {
        return false;
    }
    if (manifest.find('/') != std::string::npos || manifest.find('\\') != std::string::npos) {
        std::error_code error;
        return std::filesystem::is_regular_file(std::filesystem::path(absoluteDir) / manifest, error) && !error;
    }
    return contains_string(directory_entry_names(absoluteDir), manifest);
}

ArtifactPaths artifact_paths_from_install_root(const std::filesystem::path& root) {
    ArtifactPaths paths;
    paths.root = root.string();
    const auto add_if_directory = [&](const std::filesystem::path& path, std::vector<std::string>& destination) {
        std::error_code error;
        if (std::filesystem::is_directory(path, error) && !error) {
            destination.push_back(path.string());
        }
    };
    add_if_directory(root / "bin", paths.bin);
    add_if_directory(root / "lib", paths.lib);
    add_if_directory(root / "include", paths.include);
    add_if_directory(root / "lib" / "pkgconfig", paths.pkgconfig);
    return paths;
}

void append_artifact_selection_flags(std::vector<std::string>& flags, const ArtifactSelection& selection) {
    erase_artifact_flags(flags);
    if (selection.scopeExplicit && selection.scope.has_value()) {
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "scope=" + selection.scope.value());
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "explicit-scope=1");
    }
    if (!selection.dir.empty()) {
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "dir=" + selection.dir);
    }
    if (selection.envName.has_value()) {
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "env=" + selection.envName.value());
    }
    if (selection.typeExplicit && selection.type.has_value()) {
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "type=" + selection.type.value());
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "explicit-type=1");
    }
    if (selection.groupExplicit && selection.group.has_value()) {
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "group=" + selection.group.value());
        flags.push_back(std::string(ARTIFACT_FLAG_PREFIX) + "explicit-group=1");
    }
}

ArtifactSelection artifact_selection_from_flags(const std::vector<std::string>& flags) {
    ArtifactSelection selection;
    for (const std::string& flag : flags) {
        const std::string suffix = flag_suffix(flag);
        if (suffix.empty()) {
            continue;
        }
        const std::size_t separator = suffix.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        const std::string key = suffix.substr(0, separator);
        const std::string value = suffix.substr(separator + 1);
        if (key == "scope") {
            selection.scope = value;
        } else if (key == "explicit-scope") {
            selection.scopeExplicit = value == "1";
        } else if (key == "dir") {
            selection.dir = value;
        } else if (key == "env") {
            selection.envName = value;
        } else if (key == "type") {
            selection.type = value;
        } else if (key == "explicit-type") {
            selection.typeExplicit = value == "1";
        } else if (key == "group") {
            selection.group = value;
        } else if (key == "explicit-group") {
            selection.groupExplicit = value == "1";
        }
    }
    return selection;
}

std::vector<std::string> strip_artifact_selection_flags(std::vector<std::string> flags) {
    erase_artifact_flags(flags);
    return flags;
}

ArtifactSelection merge_artifact_selection(const ArtifactSelection& primary, const ArtifactSelection& fallback) {
    ArtifactSelection merged = fallback;
    if (primary.scopeExplicit) {
        merged.scope = primary.scope;
        merged.scopeExplicit = true;
    }
    if (!primary.dir.empty()) {
        merged.dir = primary.dir;
    }
    if (primary.envName.has_value()) {
        merged.envName = primary.envName;
    }
    if (primary.typeExplicit) {
        merged.type = primary.type;
        merged.typeExplicit = true;
    }
    if (primary.groupExplicit) {
        merged.group = primary.group;
        merged.groupExplicit = true;
    }
    return merged;
}

std::string capabilities_scope_summary(const PluginCapabilities& capabilities) {
    std::vector<std::string> names;
    names.reserve(capabilities.scopes.size());
    for (const auto& [scope, capability] : capabilities.scopes) {
        (void)capability;
        names.push_back(scope);
    }
    return join_strings(names);
}

std::string capabilities_type_summary(const PluginCapabilities& capabilities) {
    std::vector<std::string> types;
    for (const auto& [scope, capability] : capabilities.scopes) {
        (void)scope;
        for (const std::string& type : capability.types) {
            if (!contains_string(types, type)) {
                types.push_back(type);
            }
        }
    }
    return join_strings(types);
}

const ScopeCapability* find_scope_capability(const PluginCapabilities& capabilities, const std::string& scope) {
    const std::string normalized = to_lower_copy(scope);
    for (const auto& entry : capabilities.scopes) {
        if (entry.first == normalized) {
            return &entry.second;
        }
    }
    return nullptr;
}

void apply_artifact_context_to_packages(std::vector<PackageInfo>& items, const ArtifactContext& context) {
    if (context.legacy) {
        return;
    }
    for (PackageInfo& item : items) {
        if (item.scope.empty()) {
            item.scope = context.scope;
        }
        if (item.artifactType.empty() && !context.type.empty() && context.type != "any") {
            item.artifactType = context.type;
        }
    }
}

void filter_packages_by_artifact_type(std::vector<PackageInfo>& items, const ArtifactSelection& selection) {
    if (!selection.typeExplicit || !selection.type.has_value()) {
        return;
    }
    const ParsedArtifactType parsed = parse_artifact_type(selection.type.value());
    if (!parsed.ok) {
        return;
    }
    items.erase(std::remove_if(items.begin(), items.end(),
                               [&](const PackageInfo& item) {
                                   const std::string& candidate =
                                       !item.artifactType.empty() ? item.artifactType : item.packageType;
                                   return !artifact_type_matches(parsed.full, candidate);
                               }),
                items.end());
}

void annotate_declared_capabilities(PackageInfo& info, const PluginCapabilities& capabilities) {
    if (!capabilities.present) {
        return;
    }
    const std::string scopes = capabilities_scope_summary(capabilities);
    const std::string types = capabilities_type_summary(capabilities);
    const auto has_key = [&](const std::string& key) {
        return std::any_of(info.extraFields.begin(), info.extraFields.end(),
                           [&](const std::pair<std::string, std::string>& field) { return field.first == key; });
    };
    if (!scopes.empty() && !has_key("Scopes")) {
        info.extraFields.emplace_back("Scopes", scopes);
    }
    if (!types.empty() && !has_key("Types")) {
        info.extraFields.emplace_back("Types", types);
    }
    if (!scopes.empty() && info.summary.find("scopes:") == std::string::npos) {
        const std::string previous = info.summary;
        const std::string suffix = "scopes: " + scopes + "; types: " + types;
        info.summary = previous.empty() ? suffix : previous + " (" + suffix + ")";
        if (info.description.empty() || info.description == previous) {
            info.description = info.summary;
        }
    }
}

void emit_artifact_resolution_failure(bool jsonOutput, bool stderrOutput, const std::string& error,
                                      const std::string& hint) {
    if (jsonOutput) {
        std::cout << "{\"ok\":false,\"error\":\"" << rqp_json_escape(error) << "\"}\n";
        std::cout.flush();
    }
    if (!stderrOutput) {
        return;
    }
    std::cerr << "error: " << error << '\n';
    std::istringstream lines(hint);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty()) {
            std::cerr << "hint: " << line << '\n';
        }
    }
    std::cerr.flush();
}

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

inline constexpr const char* ARTIFACT_FLAG_PREFIX = "__reqpack-artifact:";

struct ArtifactSelection {
    std::optional<std::string> scope;
    bool scopeExplicit {false};
    std::string dir;
    std::optional<std::string> envName;
    std::optional<std::string> type;
    bool typeExplicit {false};
    std::optional<std::string> group;
    bool groupExplicit {false};
};

struct ScopeCapability {
    std::vector<std::string> types;
    std::optional<std::string> defaultType;
    std::vector<std::string> groups;
    std::vector<std::string> nativeManifests;
};

struct PluginCapabilities {
    bool present {false};
    std::optional<std::string> defaultScope;
    std::vector<std::pair<std::string, ScopeCapability>> scopes;
    bool hasResolveScope {false};
};

struct ArtifactContext {
    std::string scope;
    std::string dir;
    std::optional<std::string> env;
    std::string type {"any"};
    std::string baseType {"any"};
    std::optional<std::string> subtype;
    std::string group;
    bool legacy {true};
};

struct ArtifactPaths {
    std::string root;
    std::vector<std::string> bin;
    std::vector<std::string> lib;
    std::vector<std::string> include;
    std::vector<std::string> pkgconfig;
};

struct ParsedArtifactType {
    bool ok {false};
    std::string full;
    std::string base;
    std::string subtype;
    std::string error;
};

struct ArtifactResolution {
    bool ok {false};
    ArtifactContext context {};
    std::string error;
    std::string hint;
};

struct ArtifactResolveInput {
    std::string pluginId;
    std::string command {"install"};
    std::vector<std::string> packages;
    ArtifactSelection selection;
    PluginCapabilities capabilities;
    bool hookDefined {false};
    std::optional<std::string> hookScope;
    std::vector<std::string> directoryEntries;
    std::string absoluteDir;
};

bool is_core_artifact_base(const std::string& base);
bool is_install_scope(const std::string& scope);
bool is_dependency_group(const std::string& group);
ParsedArtifactType parse_artifact_type(const std::string& raw);
bool artifact_type_matches(const std::string& filter, const std::string& candidate);

ArtifactResolution resolve_artifact_context(const ArtifactResolveInput& input);

std::string absolute_artifact_dir(const std::string& dir);
std::vector<std::string> directory_entry_names(const std::string& absoluteDir);
bool artifact_manifest_visible(const std::string& absoluteDir, const std::string& manifest);
ArtifactPaths artifact_paths_from_install_root(const std::filesystem::path& root);

void append_artifact_selection_flags(std::vector<std::string>& flags, const ArtifactSelection& selection);
ArtifactSelection artifact_selection_from_flags(const std::vector<std::string>& flags);
std::vector<std::string> strip_artifact_selection_flags(std::vector<std::string> flags);
ArtifactSelection merge_artifact_selection(const ArtifactSelection& primary, const ArtifactSelection& fallback);

std::string capabilities_scope_summary(const PluginCapabilities& capabilities);
std::string capabilities_type_summary(const PluginCapabilities& capabilities);
const ScopeCapability* find_scope_capability(const PluginCapabilities& capabilities, const std::string& scope);

struct PackageInfo;

void apply_artifact_context_to_packages(std::vector<PackageInfo>& items, const ArtifactContext& context);
void filter_packages_by_artifact_type(std::vector<PackageInfo>& items, const ArtifactSelection& selection);
void annotate_declared_capabilities(PackageInfo& info, const PluginCapabilities& capabilities);

void emit_artifact_resolution_failure(bool jsonOutput, bool stderrOutput, const std::string& error,
                                      const std::string& hint);

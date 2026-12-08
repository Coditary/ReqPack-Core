#include <catch2/catch.hpp>

#include "platform/common/artifact_context.h"
#include "ecosystem/plugin_host/native_rqp/rqp_plugin.h"

#include <filesystem>
#include <fstream>

namespace {

PluginCapabilities multi_scope_capabilities() {
    PluginCapabilities capabilities;
    capabilities.present = true;
    ScopeCapability user;
    user.types = {"app/cli"};
    user.defaultType = "app/cli";
    ScopeCapability project;
    project.types = {"lib"};
    project.defaultType = "lib";
    project.groups = {"runtime", "dev", "optional"};
    project.nativeManifests = {"package.json"};
    capabilities.scopes = {{"user", user}, {"project", project}};
    return capabilities;
}

ArtifactResolveInput base_input() {
    ArtifactResolveInput input;
    input.pluginId = "npm";
    input.command = "install";
    input.packages = {"express"};
    input.absoluteDir = "/tmp/app";
    return input;
}

}  // namespace

TEST_CASE("artifact types parse and match by prefix", "[unit][artifact]") {
    const ParsedArtifactType cli = parse_artifact_type("app/cli");
    CHECK(cli.ok);
    CHECK(cli.base == "app");
    CHECK(cli.subtype == "cli");
    CHECK(cli.full == "app/cli");

    const ParsedArtifactType lib = parse_artifact_type("LIB");
    CHECK(lib.ok);
    CHECK(lib.full == "lib");
    CHECK(lib.subtype.empty());

    CHECK_FALSE(parse_artifact_type("nope").ok);
    CHECK_FALSE(parse_artifact_type("asset/").ok);
    CHECK_FALSE(parse_artifact_type("").ok);

    CHECK(artifact_type_matches("asset", "asset"));
    CHECK(artifact_type_matches("asset", "asset/model"));
    CHECK(artifact_type_matches("asset", "asset/png"));
    CHECK(artifact_type_matches("asset/model", "asset/model"));
    CHECK_FALSE(artifact_type_matches("asset/model", "asset/png"));
    CHECK_FALSE(artifact_type_matches("asset/model", "asset"));
}

TEST_CASE("artifact scope resolution follows the capability contract", "[unit][artifact]") {
    SECTION("single scope is selected automatically") {
        ArtifactResolveInput input = base_input();
        input.pluginId = "dnf";
        PluginCapabilities capabilities;
        capabilities.present = true;
        ScopeCapability system;
        system.types = {"any"};
        system.defaultType = "any";
        capabilities.scopes = {{"system", system}};
        input.capabilities = capabilities;

        const ArtifactResolution resolution = resolve_artifact_context(input);
        REQUIRE(resolution.ok);
        CHECK(resolution.context.scope == "system");
        CHECK(resolution.context.type == "any");
        CHECK_FALSE(resolution.context.legacy);
    }

    SECTION("multiple scopes without a signal fail with copyable hints") {
        ArtifactResolveInput input = base_input();
        input.capabilities = multi_scope_capabilities();
        const ArtifactResolution resolution = resolve_artifact_context(input);
        CHECK_FALSE(resolution.ok);
        CHECK(resolution.error.find("scope") != std::string::npos);
        CHECK(resolution.hint.find("-g") != std::string::npos);
        CHECK(resolution.hint.find("-p") != std::string::npos);
    }

    SECTION("explicit unsupported scope fails") {
        ArtifactResolveInput input = base_input();
        input.capabilities = multi_scope_capabilities();
        input.selection.scope = "system";
        input.selection.scopeExplicit = true;
        const ArtifactResolution resolution = resolve_artifact_context(input);
        CHECK_FALSE(resolution.ok);
        CHECK(resolution.error.find("system") != std::string::npos);
    }

    SECTION("native manifest selects project before default scope") {
        ArtifactResolveInput input = base_input();
        input.capabilities = multi_scope_capabilities();
        input.capabilities.defaultScope = "user";
        input.directoryEntries = {"package.json", "src"};
        const ArtifactResolution resolution = resolve_artifact_context(input);
        REQUIRE(resolution.ok);
        CHECK(resolution.context.scope == "project");
        CHECK(resolution.context.type == "lib");
        CHECK(resolution.context.group == "runtime");
    }

    SECTION("default scope is used when nothing else matches") {
        ArtifactResolveInput input = base_input();
        input.capabilities = multi_scope_capabilities();
        input.capabilities.defaultScope = "user";
        const ArtifactResolution resolution = resolve_artifact_context(input);
        REQUIRE(resolution.ok);
        CHECK(resolution.context.scope == "user");
        CHECK(resolution.context.type == "app/cli");
    }

    SECTION("legacy plugins accept calls without a scope") {
        ArtifactResolveInput input = base_input();
        const ArtifactResolution resolution = resolve_artifact_context(input);
        REQUIRE(resolution.ok);
        CHECK(resolution.context.legacy);
        CHECK(resolution.context.scope.empty());
        CHECK(resolution.context.type == "any");
    }

    SECTION("one supported type and default type are selected automatically") {
        ArtifactResolveInput input = base_input();
        input.pluginId = "solo";
        PluginCapabilities capabilities;
        capabilities.present = true;
        ScopeCapability project;
        project.types = {"devel"};
        capabilities.scopes = {{"project", project}};
        input.capabilities = capabilities;
        const ArtifactResolution only = resolve_artifact_context(input);
        REQUIRE(only.ok);
        CHECK(only.context.type == "devel");

        project.types = {"lib", "devel"};
        project.defaultType = "devel";
        input.capabilities.scopes = {{"project", project}};
        const ArtifactResolution fallback = resolve_artifact_context(input);
        REQUIRE(fallback.ok);
        CHECK(fallback.context.type == "devel");
    }

    SECTION("explicit type and group are validated for the selected scope") {
        ArtifactResolveInput input = base_input();
        input.capabilities = multi_scope_capabilities();
        input.selection.scope = "project";
        input.selection.scopeExplicit = true;
        input.selection.type = "app/cli";
        input.selection.typeExplicit = true;
        const ArtifactResolution rejectedType = resolve_artifact_context(input);
        CHECK_FALSE(rejectedType.ok);
        CHECK(rejectedType.error.find("app/cli") != std::string::npos);

        input.selection.type.reset();
        input.selection.typeExplicit = false;
        input.selection.group = "build";
        input.selection.groupExplicit = true;
        const ArtifactResolution rejectedGroup = resolve_artifact_context(input);
        CHECK_FALSE(rejectedGroup.ok);
        CHECK(rejectedGroup.error.find("build") != std::string::npos);
    }

    SECTION("env requires a name and groups require project scope") {
        ArtifactResolveInput input = base_input();
        input.selection.scope = "env";
        input.selection.scopeExplicit = true;
        const ArtifactResolution missingName = resolve_artifact_context(input);
        CHECK_FALSE(missingName.ok);

        input.selection.scope = "user";
        input.selection.group = "dev";
        input.selection.groupExplicit = true;
        const ArtifactResolution grouped = resolve_artifact_context(input);
        CHECK_FALSE(grouped.ok);
        CHECK(grouped.error.find("project") != std::string::npos);
    }
}

TEST_CASE("artifact paths keep empty bins and existing library directories", "[unit][artifact]") {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "reqpack-artifact-paths-unit";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "lib" / "pkgconfig");
    std::filesystem::create_directories(root / "include");
    std::ofstream(root / "lib" / "pkgconfig" / "librqp.pc") << "Name: librqp\n";

    const ArtifactPaths paths = artifact_paths_from_install_root(root);
    CHECK(paths.root == root.string());
    CHECK(paths.bin.empty());
    CHECK(paths.lib == std::vector<std::string> {(root / "lib").string()});
    CHECK(paths.include == std::vector<std::string> {(root / "include").string()});
    CHECK(paths.pkgconfig == std::vector<std::string> {(root / "lib" / "pkgconfig").string()});
    std::filesystem::remove_all(root);
}

TEST_CASE("artifact_manifest_visible accepts nested relative manifests", "[unit][artifact]") {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("reqpack-manifest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / ".config");
    {
        std::ofstream file(root / ".config" / "dotnet-tools.json");
        file << "{}";
    }
    CHECK(artifact_manifest_visible(root.string(), ".config/dotnet-tools.json"));
    CHECK_FALSE(artifact_manifest_visible(root.string(), "dotnet-tools.json"));
    std::filesystem::remove_all(root);
}

TEST_CASE("rqp plugin declares user project and cache scopes", "[unit][artifact][rqp]") {
    const RqpPlugin plugin;
    const PluginCapabilities capabilities = plugin.capabilities();
    CHECK(capabilities.present);
    CHECK(capabilities.defaultScope == std::optional<std::string> {"user"});
    REQUIRE(find_scope_capability(capabilities, "user") != nullptr);
    REQUIRE(find_scope_capability(capabilities, "project") != nullptr);
    REQUIRE(find_scope_capability(capabilities, "cache") != nullptr);
    CHECK(find_scope_capability(capabilities, "project")->nativeManifests == std::vector<std::string> {"reqpack.lua"});
    CHECK(find_scope_capability(capabilities, "user")->defaultType == std::optional<std::string> {"app/cli"});
}

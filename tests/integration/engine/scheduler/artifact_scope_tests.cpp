#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <catch2/catch.hpp>

#include "engine/scheduler/executor.h"
#include "platform/common/artifact_context.h"

namespace {

class TempDir {
  public:
    explicit TempDir(const std::string& prefix)
        : path_(std::filesystem::temp_directory_path() /
                (prefix + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const {
        return path_;
    }

  private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    REQUIRE(output.is_open());
    output << content;
}

ReqPackConfig make_config(const std::filesystem::path& root) {
    ReqPackConfig config;
    config.registry.pluginDirectory = (root / "plugins").string();
    config.registry.databasePath = (root / "registry-db").string();
    config.registry.autoLoadPlugins = true;
    config.registry.shutDownPluginsOnExit = true;
    config.execution.transactionDatabasePath = (root / "transactions").string();
    config.execution.checkVirtualFileSystemWrite = false;
    config.history.historyPath = (root / "history").string();
    config.rqp.statePath = (root / "rqp-state").string();
    return config;
}

std::filesystem::path add_plugin(const std::filesystem::path& pluginRoot, const std::string& pluginName,
                                 const std::string& script) {
    const std::filesystem::path pluginDirectory = pluginRoot / pluginName;
    write_file(pluginDirectory / "metadata.json", "{\n"
                                                  "  \"formatVersion\": 1,\n"
                                                  "  \"name\": \"" +
                                                      pluginName +
                                                      "\",\n"
                                                      "  \"version\": \"1.0.0\",\n"
                                                      "  \"summary\": \"" +
                                                      pluginName +
                                                      " plugin\",\n"
                                                      "  \"description\": \"" +
                                                      pluginName +
                                                      " plugin bundle\",\n"
                                                      "  \"license\": \"MIT\"\n"
                                                      "}\n");
    write_file(pluginDirectory / "reqpack.lua", "return { apiVersion = 1, depends = {} }\n");
    write_file(pluginDirectory / "run.lua", script);
    write_file(pluginDirectory / "scripts" / "install.lua", "return true\n");
    write_file(pluginDirectory / "scripts" / "remove.lua", "return true\n");
    return pluginDirectory / "run.lua";
}

const char* kPluginPreamble = R"(
plugin = {}
function plugin.getName() return "artifact" end
function plugin.getVersion() return "1.0.0" end
function plugin.getRequirements() return {} end
function plugin.getCategories() return { "pkg" } end
function plugin.getMissingPackages(packages)
  local missing = {}
  for _, package in ipairs(packages or {}) do
    missing[#missing + 1] = { name = package.name, version = package.version or "", system = package.system or "" }
  end
  return missing
end
function plugin.installLocal(context, path) return true end
function plugin.remove(context, packages) return true end
function plugin.update(context, packages) return true end
function plugin.search(context, prompt) return {} end
function plugin.info(context, package) return {} end
function plugin.outdated(context) return {} end
)";

std::string marker_plugin(const std::string& extra) {
    std::string script = std::string(kPluginPreamble) + extra + R"(
function plugin.install(context, packages)
  local scope = context.scope or ""
  local artifact_type = context.type or ""
  local base_type = context.base_type or ""
  local handle = io.open(context.plugin.dir .. "/marker.txt", "w")
  if handle ~= nil then
    handle:write(scope .. "|" .. artifact_type .. "|" .. base_type)
    handle:close()
  end
  return true
end
)";
    if (extra.find("function plugin.list") == std::string::npos) {
        script += R"(
function plugin.list(context)
  return {
    { name = "icon", version = "1", artifactType = "asset/png", status = "installed" },
    { name = "weights", version = "1", artifactType = "asset/model", status = "installed" },
    { name = "core", version = "1", artifactType = "lib", status = "installed" },
  }
end
)";
    }
    return script;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

Graph install_graph(const std::string& system, const std::vector<std::string>& flags) {
    Package package {.action = ActionType::INSTALL, .system = system, .name = "curl", .flags = flags};
    Graph graph;
    boost::add_vertex(package, graph);
    return graph;
}

}  // namespace

TEST_CASE("executor auto-selects a single plugin scope", "[integration][executor][artifact]") {
    TempDir tempDir {"reqpack-artifact-single"};
    add_plugin(tempDir.path() / "plugins", "dnfish",
               marker_plugin("capabilities = { scopes = { system = { types = { 'any' }, default_type = 'any' } } }\n"));
    ReqPackConfig config = make_config(tempDir.path());
    Registry registry(config);
    registry.scanDirectory(config.registry.pluginDirectory);
    Executer executer(&registry, config);

    Graph graph = install_graph("dnfish", {});
    CHECK(executer.execute(&graph));
    CHECK(read_file(tempDir.path() / "plugins" / "dnfish" / "marker.txt") == "system|any|any");
}

TEST_CASE("executor rejects an ambiguous scope before calling the plugin", "[integration][executor][artifact]") {
    TempDir tempDir {"reqpack-artifact-ambiguous"};
    const std::filesystem::path project = tempDir.path() / "project";
    std::filesystem::create_directories(project);
    add_plugin(tempDir.path() / "plugins", "npmish", marker_plugin(R"(
capabilities = {
  scopes = {
    user = { types = { "app/cli" }, default_type = "app/cli" },
    project = { types = { "lib" }, default_type = "lib", native_manifests = { "package.json" } },
  },
}
)"));
    ReqPackConfig config = make_config(tempDir.path());
    Registry registry(config);
    registry.scanDirectory(config.registry.pluginDirectory);
    Executer executer(&registry, config);

    Graph graph = install_graph("npmish", {std::string(ARTIFACT_FLAG_PREFIX) + "dir=" + project.string()});
    CHECK_FALSE(executer.execute(&graph));
    CHECK(executer.artifactFailureExitCode() == 2);
    CHECK(executer.artifactFailureMessage().find("scope") != std::string::npos);
    CHECK(executer.artifactFailureHint().find("-g") != std::string::npos);
    CHECK(executer.artifactFailureHint().find("-p") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(tempDir.path() / "plugins" / "npmish" / "marker.txt"));
}

TEST_CASE("executor keeps legacy plugins callable without scope flags", "[integration][executor][artifact]") {
    TempDir tempDir {"reqpack-artifact-legacy"};
    add_plugin(tempDir.path() / "plugins", "legacy", marker_plugin(""));
    ReqPackConfig config = make_config(tempDir.path());
    Registry registry(config);
    registry.scanDirectory(config.registry.pluginDirectory);
    Executer executer(&registry, config);

    Graph graph = install_graph("legacy", {});
    CHECK(executer.execute(&graph));
    CHECK(read_file(tempDir.path() / "plugins" / "legacy" / "marker.txt") == "|any|any");
}

TEST_CASE("project list aggregates plugins with a matching native manifest", "[integration][executor][artifact]") {
    TempDir tempDir {"reqpack-artifact-project-list"};
    const std::filesystem::path project = tempDir.path() / "app";
    write_file(project / "package.json", "{}\n");
    add_plugin(tempDir.path() / "plugins", "npmish", marker_plugin(R"(
capabilities = {
  scopes = {
    project = {
      types = { "lib" },
      default_type = "lib",
      native_manifests = { "package.json" },
    },
  },
}
function plugin.list(context)
  return { { name = "express", version = "4.18.0", status = "installed" } }
end
)"));
    add_plugin(tempDir.path() / "plugins", "cargoish", marker_plugin(R"(
capabilities = {
  scopes = {
    project = {
      types = { "lib" },
      default_type = "lib",
      native_manifests = { "Cargo.toml" },
    },
  },
}
function plugin.list(context)
  return { { name = "serde", version = "1.0.0", status = "installed" } }
end
)"));

    ReqPackConfig config = make_config(tempDir.path());
    Registry registry(config);
    registry.scanDirectory(config.registry.pluginDirectory);
    Executer executer(&registry, config);

    Request request;
    request.action = ActionType::LIST;
    request.artifact.scope = "project";
    request.artifact.scopeExplicit = true;
    request.artifact.dir = project.string();

    const std::vector<PackageInfo> items = executer.list(request);
    REQUIRE(items.size() == 1);
    CHECK(items.front().name == "express");
    CHECK(items.front().scope == "project");
    CHECK(items.front().artifactType == "lib");
}

TEST_CASE("list filters artifact types by prefix", "[integration][executor][artifact]") {
    TempDir tempDir {"reqpack-artifact-type-filter"};
    add_plugin(tempDir.path() / "plugins", "assets", marker_plugin(R"(
capabilities = {
  scopes = {
    project = {
      types = { "asset/png", "asset/model", "lib" },
      default_type = "lib",
    },
  },
}
)"));
    ReqPackConfig config = make_config(tempDir.path());
    Registry registry(config);
    registry.scanDirectory(config.registry.pluginDirectory);
    Executer executer(&registry, config);

    Request request;
    request.action = ActionType::LIST;
    request.system = "assets";
    request.artifact.scope = "project";
    request.artifact.scopeExplicit = true;
    request.artifact.type = "asset";
    request.artifact.typeExplicit = true;
    request.artifact.dir = tempDir.path().string();

    const std::vector<PackageInfo> items = executer.list(request);
    REQUIRE(items.size() == 2);
    CHECK(items[0].artifactType.rfind("asset", 0) == 0);
    CHECK(items[1].artifactType.rfind("asset", 0) == 0);
}

#include "ecosystem/plugin_host/lua/lua_bridge_bindings.h"

#include "platform/config/configuration.h"
#include "platform/host/host_info.h"
#include "ecosystem/manifest/manifest_loader.h"
#include "ecosystem/manifest/manifest_path_resolver.h"
#include "output/progress_metrics_lua.h"
#include "ecosystem/plugin_host/lua/lua_bridge_binding_helpers.h"
#include "ecosystem/plugin_host/lua/lua_bridge_value_mapper.h"
#include <array>
#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

#include <type_traits>

namespace {

sol::table make_string_array_table(sol::state& lua, const std::vector<std::string>& values) {
    sol::table table = lua.create_table(static_cast<int>(values.size()), 0);
    for (std::size_t index = 0; index < values.size(); ++index) {
        table[static_cast<int>(index + 1)] = values[index];
    }
    return table;
}

sol::table make_manifest_entry_table(sol::state& lua, const ManifestEntry& entry) {
    sol::table manifestEntry = lua.create_table();
    manifestEntry["system"] = entry.system;
    manifestEntry["name"] = entry.name;
    if (!entry.version.empty()) {
        manifestEntry["version"] = entry.version;
    }
    if (!entry.flags.empty()) {
        manifestEntry["flags"] = make_string_array_table(lua, entry.flags);
    }
    return manifestEntry;
}

sol::table make_manifest_entries_table(sol::state& lua, const std::vector<ManifestEntry>& entries) {
    sol::table packages = lua.create_table(static_cast<int>(entries.size()), 0);
    for (std::size_t index = 0; index < entries.size(); ++index) {
        packages[static_cast<int>(index + 1)] = make_manifest_entry_table(lua, entries[index]);
    }
    return packages;
}

std::vector<Package> packages_from_manifest_entries(const std::vector<ManifestEntry>& entries) {
    std::vector<Package> packages;
    packages.reserve(entries.size());
    for (const ManifestEntry& entry : entries) {
        Package package;
        package.action = ActionType::ENSURE;
        package.system = entry.system;
        package.name = entry.name;
        package.version = entry.version;
        package.flags = entry.flags;
        packages.push_back(std::move(package));
    }
    return packages;
}

bool ensure_packages_from_lua_object(const PluginRuntimeActions& runtimeActions, const sol::object& value) {
    if (!runtimeActions.canEnsurePackages()) {
        return false;
    }

    const std::optional<std::vector<Package>> packages = LuaBridgeValueMapper::packagesFromObject(value);
    if (!packages.has_value() || packages.value().empty()) {
        return false;
    }

    std::vector<Package> normalizedPackages = packages.value();
    for (Package& package : normalizedPackages) {
        if (package.action == ActionType::UNKNOWN) {
            package.action = ActionType::ENSURE;
        }
    }
    return runtimeActions.ensurePackages(normalizedPackages);
}

bool ensure_manifest_from_argument(const PluginRuntimeActions& runtimeActions, const std::string& pluginDirectory,
                                   const std::string& argument) {
    if (!runtimeActions.canEnsurePackages() || argument.empty()) {
        return false;
    }

    std::optional<std::filesystem::path> resolvedPath;
    if (!argument.empty() && (argument.front() == '.' || argument.front() == '/')) {
        resolvedPath = resolve_manifest_path(argument);
    } else {
        resolvedPath = resolve_plugin_manifest_path(argument, pluginDirectory);
    }
    if (!resolvedPath.has_value()) {
        return false;
    }

    try {
        const std::optional<std::vector<ManifestEntry>> entries =
            ManifestLoader::tryLoadPackages(resolvedPath.value());
        if (!entries.has_value() || entries.value().empty()) {
            return true;
        }
        return runtimeActions.ensurePackages(packages_from_manifest_entries(entries.value()));
    } catch (const std::exception&) {
        return false;
    }
}

void set_string_field_if_present(sol::table& table, const std::string& key, const std::string& value) {
    if (!value.empty()) {
        table[key] = value;
    }
}

void set_optional_string_field(sol::state& lua, sol::table& table, const std::string& key,
                               const std::optional<std::string>& value) {
    table[key] = value.has_value() ? sol::make_object(lua, value.value()) : sol::make_object(lua, sol::lua_nil);
}

void set_optional_uint32_field(sol::state& lua, sol::table& table, const std::string& key,
                               const std::optional<std::uint32_t>& value) {
    table[key] = value.has_value() ? sol::make_object(lua, value.value()) : sol::make_object(lua, sol::lua_nil);
}

void set_optional_uint64_field(sol::state& lua, sol::table& table, const std::string& key,
                               const std::optional<std::uint64_t>& value) {
    table[key] = value.has_value() ? sol::make_object(lua, value.value()) : sol::make_object(lua, sol::lua_nil);
}

void set_optional_bool_field(sol::state& lua, sol::table& table, const std::string& key,
                             const std::optional<bool>& value) {
    table[key] = value.has_value() ? sol::make_object(lua, value.value()) : sol::make_object(lua, sol::lua_nil);
}

sol::table make_host_info_table(sol::state& lua, const HostInfoSnapshot& snapshot) {
    sol::table host = lua.create_table();

    sol::table platform = lua.create_table();
    set_string_field_if_present(platform, "osFamily", snapshot.platform.osFamily);
    set_string_field_if_present(platform, "arch", snapshot.platform.arch);
    set_string_field_if_present(platform, "target", snapshot.platform.target);
    set_string_field_if_present(platform, "supportLevel", snapshot.platform.supportLevel);
    set_optional_string_field(lua, platform, "supportReason", snapshot.platform.supportReason);
    host["platform"] = platform;

    sol::table os = lua.create_table();
    set_string_field_if_present(os, "family", snapshot.os.family);
    set_string_field_if_present(os, "id", snapshot.os.id);
    set_string_field_if_present(os, "name", snapshot.os.name);
    set_optional_string_field(lua, os, "version", snapshot.os.version);
    set_optional_string_field(lua, os, "versionId", snapshot.os.versionId);
    set_optional_string_field(lua, os, "prettyName", snapshot.os.prettyName);
    set_optional_string_field(lua, os, "distroId", snapshot.os.distroId);
    set_optional_string_field(lua, os, "distroName", snapshot.os.distroName);
    host["os"] = os;

    sol::table kernel = lua.create_table();
    set_optional_string_field(lua, kernel, "name", snapshot.kernel.name);
    set_optional_string_field(lua, kernel, "release", snapshot.kernel.release);
    set_optional_string_field(lua, kernel, "version", snapshot.kernel.version);
    host["kernel"] = kernel;

    sol::table cpu = lua.create_table();
    set_string_field_if_present(cpu, "arch", snapshot.cpu.arch);
    set_optional_string_field(lua, cpu, "vendor", snapshot.cpu.vendor);
    set_optional_string_field(lua, cpu, "model", snapshot.cpu.model);
    set_optional_uint32_field(lua, cpu, "logicalCores", snapshot.cpu.logicalCores);
    set_optional_uint32_field(lua, cpu, "physicalCores", snapshot.cpu.physicalCores);
    host["cpu"] = cpu;

    sol::table memory = lua.create_table();
    set_optional_uint64_field(lua, memory, "totalBytes", snapshot.memory.totalBytes);
    set_optional_uint64_field(lua, memory, "availableBytes", snapshot.memory.availableBytes);
    host["memory"] = memory;

    sol::table gpus = lua.create_table(static_cast<int>(snapshot.gpus.size()), 0);
    for (std::size_t index = 0; index < snapshot.gpus.size(); ++index) {
        sol::table gpu = lua.create_table();
        set_optional_string_field(lua, gpu, "vendor", snapshot.gpus[index].vendor);
        set_optional_string_field(lua, gpu, "model", snapshot.gpus[index].model);
        set_optional_string_field(lua, gpu, "driverVersion", snapshot.gpus[index].driverVersion);
        set_optional_string_field(lua, gpu, "backend", snapshot.gpus[index].backend);
        gpus[static_cast<int>(index + 1)] = gpu;
    }
    host["gpus"] = gpus;

    sol::table storage = lua.create_table();
    sol::table mounts = lua.create_table(static_cast<int>(snapshot.storage.mounts.size()), 0);
    for (std::size_t index = 0; index < snapshot.storage.mounts.size(); ++index) {
        const HostMountInfo& mountInfo = snapshot.storage.mounts[index];
        sol::table mount = lua.create_table();
        set_optional_string_field(lua, mount, "device", mountInfo.device);
        set_string_field_if_present(mount, "mountPoint", mountInfo.mountPoint);
        set_optional_string_field(lua, mount, "fsType", mountInfo.fsType);
        set_optional_uint64_field(lua, mount, "totalBytes", mountInfo.totalBytes);
        set_optional_uint64_field(lua, mount, "usedBytes", mountInfo.usedBytes);
        set_optional_uint64_field(lua, mount, "availableBytes", mountInfo.availableBytes);
        set_optional_bool_field(lua, mount, "readOnly", mountInfo.readOnly);
        mounts[static_cast<int>(index + 1)] = mount;
    }
    storage["mounts"] = mounts;
    host["storage"] = storage;

    sol::table cache = lua.create_table();
    cache["schemaVersion"] = snapshot.cache.schemaVersion;
    cache["collectedAtEpoch"] = snapshot.cache.collectedAtEpoch;
    cache["expiresAtEpoch"] = snapshot.cache.expiresAtEpoch;
    set_string_field_if_present(cache, "refreshReason", snapshot.cache.refreshReason);
    set_string_field_if_present(cache, "source", snapshot.cache.source);
    host["cache"] = cache;

    return host;
}

sol::table make_repository_entry_table(sol::state& lua, const RepositoryEntry& repository) {
    sol::table entry = lua.create_table();
    entry["id"] = repository.id;
    entry["url"] = repository.url;
    entry["priority"] = repository.priority;
    entry["enabled"] = repository.enabled;
    entry["type"] = repository.type;

    sol::table auth = lua.create_table();
    auth["type"] = to_string(repository.auth.type);
    if (!repository.auth.username.empty()) {
        auth["username"] = repository.auth.username;
    }
    if (!repository.auth.password.empty()) {
        auth["password"] = repository.auth.password;
    }
    if (!repository.auth.token.empty()) {
        auth["token"] = repository.auth.token;
    }
    if (!repository.auth.sshKey.empty()) {
        auth["sshKey"] = repository.auth.sshKey;
    }
    if (!repository.auth.headerName.empty()) {
        auth["headerName"] = repository.auth.headerName;
    }
    entry["auth"] = auth;

    sol::table validation = lua.create_table();
    validation["checksum"] = to_string(repository.validation.checksum);
    validation["tlsVerify"] = repository.validation.tlsVerify;
    entry["validation"] = validation;

    sol::table scope = lua.create_table();
    scope["include"] = make_string_array_table(lua, repository.scope.include);
    scope["exclude"] = make_string_array_table(lua, repository.scope.exclude);
    entry["scope"] = scope;

    for (const auto& [key, value] : repository.extras) {
        const std::string extraKey = key;
        std::visit(
            [&](const auto& item) {
                using ValueType = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<ValueType, std::vector<std::string>>) {
                    entry[extraKey] = make_string_array_table(lua, item);
                } else {
                    entry[extraKey] = item;
                }
            },
            value);
    }

    return entry;
}

} // namespace

LuaBridgeBindings::LuaBridgeBindings(LuaBridgeScriptRuntime& runtime, LuaBridgeHostRuntime& hostRuntime)
    : m_runtime(runtime), m_hostRuntime(hostRuntime) {}

void LuaBridgeBindings::registerBuiltinTypes() {
    sol::state& lua = m_runtime.state();

    lua.new_usertype<Package>(
        "Package", sol::constructors<Package()>(), "action",
        sol::property([](const Package& package) { return static_cast<int>(package.action); },
                      [](Package& package, int action) { package.action = static_cast<ActionType>(action); }),
        "system", lua_member(&Package::system), "name", lua_member(&Package::name), "version",
        lua_member(&Package::version), "sourcePath", lua_member(&Package::sourcePath), "localTarget",
        lua_member(&Package::localTarget), "flags", lua_member(&Package::flags));

    lua.new_usertype<Request>(
        "Request", sol::constructors<Request()>(), "action",
        sol::property([](const Request& request) { return static_cast<int>(request.action); },
                      [](Request& request, int action) { request.action = static_cast<ActionType>(action); }),
        "system", lua_member(&Request::system), "packages", lua_member(&Request::packages), "flags",
        lua_member(&Request::flags), "outputFormat", lua_member(&Request::outputFormat), "outputPath",
        lua_member(&Request::outputPath), "localPath", lua_member(&Request::localPath), "usesLocalTarget",
        lua_member(&Request::usesLocalTarget));

    lua.new_usertype<PackageInfo>(
        "PackageInfo", sol::constructors<PackageInfo()>(), "system", lua_member(&PackageInfo::system), "name",
        lua_member(&PackageInfo::name), "packageId", lua_member(&PackageInfo::packageId), "version",
        lua_member(&PackageInfo::version), "latestVersion", lua_member(&PackageInfo::latestVersion), "status",
        lua_member(&PackageInfo::status), "installed", lua_member(&PackageInfo::installed), "summary",
        lua_member(&PackageInfo::summary), "description", lua_member(&PackageInfo::description), "homepage",
        lua_member(&PackageInfo::homepage), "documentation", lua_member(&PackageInfo::documentation), "sourceUrl",
        lua_member(&PackageInfo::sourceUrl), "repository", lua_member(&PackageInfo::repository), "channel",
        lua_member(&PackageInfo::channel), "section", lua_member(&PackageInfo::section), "packageType",
        lua_member(&PackageInfo::packageType), "type", lua_member(&PackageInfo::packageType), "architecture",
        lua_member(&PackageInfo::architecture), "targetSystems", lua_member(&PackageInfo::targetSystems), "license",
        lua_member(&PackageInfo::license), "author", lua_member(&PackageInfo::author), "maintainer",
        lua_member(&PackageInfo::maintainer), "email", lua_member(&PackageInfo::email), "publishedAt",
        lua_member(&PackageInfo::publishedAt), "updatedAt", lua_member(&PackageInfo::updatedAt), "size",
        lua_member(&PackageInfo::size), "installedSize", lua_member(&PackageInfo::installedSize), "dependencies",
        lua_member(&PackageInfo::dependencies), "optionalDependencies", lua_member(&PackageInfo::optionalDependencies),
        "provides",         lua_member(&PackageInfo::provides), "conflicts", lua_member(&PackageInfo::conflicts), "replaces",
        lua_member(&PackageInfo::replaces), "binaries", lua_member(&PackageInfo::binaries), "tags",
        lua_member(&PackageInfo::tags), "scope", lua_member(&PackageInfo::scope), "artifactType",
        lua_member(&PackageInfo::artifactType));

    lua.new_usertype<ExecResult>("ExecResult", sol::constructors<ExecResult()>(), "success",
                                 lua_member(&ExecResult::success), "exitCode", lua_member(&ExecResult::exitCode),
                                 "stdout", lua_member(&ExecResult::stdoutText), "stderr",
                                 lua_member(&ExecResult::stderrText));
}

void LuaBridgeBindings::registerContextTypes() {
    sol::state& lua = m_runtime.state();

    lua.new_usertype<PluginCallContext>(
        "PluginCallContext", "flags",
        sol::readonly_property([](const PluginCallContext& context) { return context.flags; }), "scope",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (context.artifact.scope.empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.scope);
        }),
        "dir",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (context.artifact.dir.empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.dir);
        }),
        "env",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (!context.artifact.env.has_value() || context.artifact.env->empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.env.value());
        }),
        "type",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (context.artifact.type.empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.type);
        }),
        "base_type",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (context.artifact.baseType.empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.baseType);
        }),
        "subtype",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (!context.artifact.subtype.has_value() || context.artifact.subtype->empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.subtype.value());
        }),
        "group",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            if (context.artifact.group.empty()) {
                return sol::make_object(lua, sol::lua_nil);
            }
            return sol::make_object(lua, context.artifact.group);
        }),
        "plugin",
        sol::readonly_property([&lua](const PluginCallContext& context) {
            sol::table plugin = lua.create_table();
            plugin["id"] = context.pluginId;
            plugin["dir"] = context.pluginDirectory;
            plugin["script"] = context.scriptPath;
            return plugin;
        }),
        "repositories", sol::readonly_property([&lua](const PluginCallContext& context) {
            sol::table repositories = lua.create_table(static_cast<int>(context.repositories.size()), 0);
            for (std::size_t index = 0; index < context.repositories.size(); ++index) {
                repositories[static_cast<int>(index + 1)] =
                    make_repository_entry_table(lua, context.repositories[index]);
            }
            return repositories;
        }),
        "host", sol::readonly_property([&lua](const PluginCallContext& context) {
            const std::shared_ptr<const HostInfoSnapshot> snapshot =
                context.hostInfo != nullptr ? context.hostInfo : HostInfoService::currentSnapshot();
            return make_host_info_table(lua, *snapshot);
        }),
        "proxy", sol::readonly_property([&lua](const PluginCallContext& context) {
            if (!context.proxy.has_value()) {
                return sol::make_object(lua, sol::lua_nil);
            }

            sol::table proxy = lua.create_table();
            if (!context.proxy->defaultTarget.empty()) {
                proxy["default"] = context.proxy->defaultTarget;
            }
            proxy["targets"] = make_string_array_table(lua, context.proxy->targets);

            sol::table options = lua.create_table();
            for (const auto& [key, value] : context.proxy->options) {
                options[key] = value;
            }
            proxy["options"] = options;

            return sol::make_object(lua, proxy);
        }),
        "log", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table log = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            log.set_function("debug", [this, contextId](const std::string& message) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->logDebug(binding->pluginId, message);
                }
            });
            log.set_function("info", [this, contextId](const std::string& message) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->logInfo(binding->pluginId, message);
                }
            });
            log.set_function("warn", [this, contextId](const std::string& message) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->logWarn(binding->pluginId, message);
                }
            });
            log.set_function("error", [this, contextId](const std::string& message) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->logError(binding->pluginId, message);
                }
            });
            return log;
        }),
        "tx", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table tx = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            tx.set_function("status", [this, contextId](int code) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->emitStatus(binding->sourceId, code);
                }
            });
            tx.set_function("progress", [this, contextId](sol::object payload) {
                if (const std::optional<DisplayProgressMetrics> metrics = progress_metrics_from_lua_object(payload);
                    metrics.has_value()) {
                    if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                        binding != nullptr && binding->host != nullptr) {
                        binding->host->emitProgress(binding->sourceId, metrics.value());
                    }
                }
            });
            tx.set_function("begin_step", [this, contextId](const std::string& label) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->emitBeginStep(binding->sourceId, label);
                }
            });
            tx.set_function("commit", [this, contextId]() {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->emitCommit(binding->sourceId);
                }
            });
            tx.set_function("success", [this, contextId]() {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->emitSuccess(binding->sourceId);
                }
            });
            tx.set_function("failed", [this, contextId](const std::string& message) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->emitFailure(binding->sourceId, message);
                }
            });
            return tx;
        }),
        "events", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table events = lua.create_table();
            const std::array<const char*, 8> names {"installed", "deleted",  "updated",  "listed",
                                                    "searched",  "informed", "outdated", "unavailable"};
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            for (const char* name : names) {
                events.set_function(name, [this, contextId, name](sol::object payload) {
                    if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                        binding != nullptr && binding->host != nullptr) {
                        binding->host->emitEvent(binding->sourceId, name,
                                                 LuaBridgeValueMapper::serializeLuaPayload(payload));
                    }
                });
            }
            return events;
        }),
        "artifacts", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table artifacts = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            artifacts.set_function("register", [this, contextId](sol::object payload) {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    binding->host->registerArtifact(binding->pluginId,
                                                    LuaBridgeValueMapper::serializeLuaPayload(payload));
                }
            });
            return artifacts;
        }),
        "exec", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table exec = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            exec.set_function("run", sol::overload(
                                         [this, contextId](const std::string& command) {
                                             if (const LuaBridgeRuntimeBindingContext* binding =
                                                     m_hostRuntime.runtimeBindingContext(contextId);
                                                 binding != nullptr && binding->host != nullptr) {
                                                 return binding->host->execute(binding->sourceId, command);
                                             }
                                             return ExecResult {};
                                         },
                                         [this, contextId](const std::string& command, const sol::object& rules) {
                                             const LuaBridgeRuntimeBindingContext* binding =
                                                 m_hostRuntime.runtimeBindingContext(contextId);
                                             if (binding == nullptr) {
                                                 return ExecResult {};
                                             }
                                             return m_hostRuntime.executeCommandWithPolicy(
                                                 binding->sourceId, command, rules,
                                                 m_hostRuntime.shouldUseSilentRuntime(binding->flags));
                                         }));
            return exec;
        }),
        "fs", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table fs = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            fs.set_function("get_tmp_dir", [this, contextId]() {
                if (const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                    binding != nullptr && binding->host != nullptr) {
                    return binding->host->createTempDirectory(binding->pluginId);
                }
                return std::string {};
            });
            fs.set_function("exists", [](const std::string& path) {
                if (path.empty()) {
                    return false;
                }
                std::error_code error;
                return std::filesystem::exists(path, error) && !error;
            });
            fs.set_function("list_dir", [&lua](const std::string& path) {
                sol::table entries = lua.create_table();
                if (path.empty()) {
                    return entries;
                }
                std::error_code error;
                if (!std::filesystem::is_directory(path, error) || error) {
                    return entries;
                }
                std::vector<std::string> names;
                std::filesystem::directory_iterator iterator(path, error);
                const std::filesystem::directory_iterator end;
                for (; !error && iterator != end; iterator.increment(error)) {
                    names.push_back(iterator->path().filename().string());
                }
                std::sort(names.begin(), names.end());
                for (std::size_t index = 0; index < names.size(); ++index) {
                    entries[static_cast<int>(index + 1)] = names[index];
                }
                return entries;
            });
            return fs;
        }),
        "net", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table net = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            net.set_function("download", [this, contextId](const std::string& url, const std::string& destinationPath) {
                const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                const DownloadResult result = binding != nullptr && binding->host != nullptr
                                                  ? binding->host->download(binding->pluginId, url, destinationPath)
                                                  : DownloadResult {};
                return result.success;
            });
            return net;
        }),
        "packages", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table packages = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            packages.set_function("ensure", [this, contextId](const sol::object& value) {
                const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                if (binding == nullptr) {
                    return false;
                }
                return ensure_packages_from_lua_object(binding->runtimeActions, value);
            });
            return packages;
        }),
        "rqp", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table rqp = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            rqp.set_function("installLocal", [this, contextId](const std::string& localPath) {
                const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                if (binding == nullptr || !binding->runtimeActions.canInstallRqpLocal()) {
                    return false;
                }
                return binding->runtimeActions.installRqpLocal(localPath);
            });
            return rqp;
        }),
        "manifest", sol::readonly_property([this, &lua](const PluginCallContext& context) {
            sol::table manifest = lua.create_table();
            const std::uint64_t contextId = m_hostRuntime.retainRuntimeBindingContext(context);
            manifest.set_function("ensure", [this, contextId](const std::string& argument) {
                const LuaBridgeRuntimeBindingContext* binding = m_hostRuntime.runtimeBindingContext(contextId);
                if (binding == nullptr) {
                    return false;
                }
                return ensure_manifest_from_argument(binding->runtimeActions, binding->pluginDirectory, argument);
            });
            return manifest;
        }));
}

void LuaBridgeBindings::registerReqpackNamespace() {
    sol::state& lua = m_runtime.state();
    sol::table reqpack = lua.create_named_table("reqpack");
    sol::table exec = lua.create_table();
    exec.set_function("run", [this](const std::string& command) { return m_hostRuntime.runCommand(command); });
    reqpack["exec"] = exec;
    reqpack["host"] = make_host_info_table(lua, *HostInfoService::currentSnapshot());

    sol::table manifest = lua.create_table();
    manifest.set_function("resolve", [this](const std::string& argument) -> sol::object {
        const std::optional<std::filesystem::path> resolvedPath =
            resolve_plugin_manifest_path(argument, m_hostRuntime.pluginDirectory());
        if (!resolvedPath.has_value()) {
            return sol::lua_nil;
        }
        return sol::make_object(m_runtime.state(), resolvedPath.value().string());
    });
    manifest.set_function("load", [this](const std::string& argument) -> sol::object {
        const std::optional<std::filesystem::path> resolvedPath =
            resolve_plugin_manifest_path(argument, m_hostRuntime.pluginDirectory());
        if (!resolvedPath.has_value()) {
            return sol::lua_nil;
        }

        try {
            const std::vector<ManifestEntry> entries = ManifestLoader::load(resolvedPath.value());
            sol::table result = m_runtime.state().create_table();
            result["path"] = resolvedPath.value().string();
            result["packages"] = make_manifest_entries_table(m_runtime.state(), entries);
            return sol::make_object(m_runtime.state(), result);
        } catch (...) {
            return sol::lua_nil;
        }
    });
    reqpack["manifest"] = manifest;
}

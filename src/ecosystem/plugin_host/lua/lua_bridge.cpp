#include "ecosystem/plugin_host/lua/lua_bridge.h"

#include <filesystem>

#include "platform/common/artifact_context.h"
#include "platform/config/configuration.h"
#include "platform/host/host_info.h"
#include "ecosystem/plugin_host/api/plugin_bundle.h"
#include "ecosystem/plugin_host/lua/lua_bridge_value_mapper.h"

namespace {

std::vector<std::string> lua_string_list(const sol::object& value, bool lowercase) {
    const std::optional<std::vector<std::string>> parsed = LuaBridgeValueMapper::stringArrayFromObject(value);
    if (!parsed.has_value()) {
        return {};
    }
    std::vector<std::string> values;
    values.reserve(parsed->size());
    for (const std::string& entry : parsed.value()) {
        std::string text = lowercase ? LuaBridgeValueMapper::toLowerCopy(entry) : entry;
        if (!text.empty()) {
            values.push_back(std::move(text));
        }
    }
    return values;
}

std::optional<std::string> lua_optional_string(const sol::table& table, const char* key) {
    const sol::object value = table[key];
    if (!value.valid() || value.get_type() != sol::type::string) {
        return std::nullopt;
    }
    const std::string text = LuaBridgeValueMapper::toLowerCopy(value.as<std::string>());
    if (text.empty()) {
        return std::nullopt;
    }
    return text;
}

sol::object artifact_capabilities_object(sol::state& lua, const sol::table& plugin) {
    if (plugin.valid()) {
        const sol::object nested = plugin["capabilities"];
        if (nested.valid() && nested.get_type() == sol::type::table) {
            return nested;
        }
    }
    const sol::object global = lua["capabilities"];
    if (global.valid() && global.get_type() == sol::type::table) {
        return global;
    }
    return sol::make_object(lua, sol::lua_nil);
}

PluginCapabilities parse_artifact_capabilities(sol::state& lua, const sol::table& plugin) {
    PluginCapabilities capabilities;
    const sol::object object = artifact_capabilities_object(lua, plugin);
    if (!object.valid() || object.get_type() != sol::type::table) {
        return capabilities;
    }

    capabilities.present = true;
    const sol::table table = object.as<sol::table>();
    if (const std::optional<std::string> defaultScope = lua_optional_string(table, "default_scope");
        defaultScope.has_value() && is_install_scope(defaultScope.value())) {
        capabilities.defaultScope = defaultScope;
    }

    const sol::object scopesObject = table["scopes"];
    if (scopesObject.valid() && scopesObject.get_type() == sol::type::table) {
        const sol::table scopes = scopesObject.as<sol::table>();
        static constexpr const char* kScopeOrder[] = {"system", "user", "project", "env", "cache"};
        for (const char* scopeName : kScopeOrder) {
            const sol::object entry = scopes[scopeName];
            if (!entry.valid() || entry.get_type() != sol::type::table) {
                continue;
            }
            const sol::table scopeTable = entry.as<sol::table>();
            ScopeCapability scope;
            scope.types = lua_string_list(scopeTable["types"], true);
            scope.defaultType = lua_optional_string(scopeTable, "default_type");
            scope.groups = lua_string_list(scopeTable["groups"], true);
            scope.nativeManifests = lua_string_list(scopeTable["native_manifests"], false);
            capabilities.scopes.emplace_back(scopeName, std::move(scope));
        }
    }

    const sol::object resolveScope = table["resolve_scope"];
    capabilities.hasResolveScope = resolveScope.valid() && resolveScope.get_type() == sol::type::function;
    return capabilities;
}

}  // namespace

LuaBridge::LuaBridge(const std::string& scriptPath, const ReqPackConfig& config)
    : m_scriptPath(scriptPath), m_config(config), m_logger(Logger::instance()), m_runtime(),
      m_hostRuntime(m_logger, m_config, m_pluginId, m_pluginDirectory, &m_securityMetadata),
      m_bindings(m_runtime, m_hostRuntime) {
    m_bindings.registerBuiltinTypes();
    m_bindings.registerContextTypes();

    const std::filesystem::path resolvedScriptPath(scriptPath);
    m_pluginDirectory = resolvedScriptPath.parent_path().string();
    m_pluginId = resolvedScriptPath.parent_path().filename().string();
    if (const std::optional<PluginBundleLayout> layout = plugin_bundle_read_directory(resolvedScriptPath.parent_path());
        layout.has_value()) {
        if (!layout->metadata.name.empty()) {
            m_pluginId = layout->metadata.name;
        }
    }

    sol::state& lua = m_runtime.state();
    lua["REQPACK_PLUGIN_ID"] = m_pluginId;
    lua["REQPACK_PLUGIN_DIR"] = m_pluginDirectory;
    lua["REQPACK_PLUGIN_SCRIPT"] = m_scriptPath;
    lua["print"] = [this](sol::variadic_args args) {
        std::string message;
        bool first = true;
        for (const sol::object& argument : args) {
            if (!first) {
                message += "\t";
            }
            first = false;
            message += LuaBridgeValueMapper::valueToString(argument);
        }

        m_logger.logStdout(message, "lua", m_pluginId);
    };

    m_bindings.registerReqpackNamespace();

    if (!m_runtime.loadScript(m_logger, m_scriptPath)) {
        return;
    }

    if (const sol::protected_function getName = m_runtime.pluginFunction("getName"); getName.valid()) {
        auto result = getName();
        if (result.valid() && result.return_count() > 0) {
            m_name = result.get<std::string>();
        }
    }

    if (const sol::protected_function getVersion = m_runtime.pluginFunction("getVersion"); getVersion.valid()) {
        auto result = getVersion();
        if (result.valid() && result.return_count() > 0) {
            m_version = result.get<std::string>();
        }
    }

    if (const sol::protected_function getSecurityMetadata = m_runtime.pluginFunction("getSecurityMetadata");
        getSecurityMetadata.valid()) {
        auto result = getSecurityMetadata();
        if (result.valid() && result.return_count() > 0) {
            m_securityMetadata = LuaBridgeValueMapper::pluginSecurityMetadataFromObject(result.get<sol::object>());
        }
    }

    m_fileExtensions = LuaBridgeValueMapper::fileExtensionsFromPluginTable(m_runtime.pluginTable());
    m_artifactCapabilities = parse_artifact_capabilities(lua, m_runtime.pluginTable());

    if (m_name.empty()) {
        m_name = m_pluginId;
    }
    if (m_version.empty()) {
        m_version = "0.0.0";
    }
}

std::optional<std::string> LuaBridge::resolveArtifactScope(const std::string& directory) const {
    if (!m_artifactCapabilities.hasResolveScope) {
        return std::nullopt;
    }

    sol::state& lua = const_cast<LuaBridge*>(this)->m_runtime.state();
    const sol::object object = artifact_capabilities_object(lua, m_runtime.pluginTable());
    if (!object.valid() || object.get_type() != sol::type::table) {
        return std::nullopt;
    }

    sol::protected_function resolveScope = object.as<sol::table>()["resolve_scope"];
    if (!resolveScope.valid()) {
        return std::nullopt;
    }

    sol::table context = lua.create_table();
    context["dir"] = directory;
    const sol::protected_function_result result = resolveScope(context);
    if (!result.valid() || result.return_count() == 0) {
        return std::nullopt;
    }

    const sol::object returned = result.get<sol::object>();
    if (!returned.valid() || returned.get_type() != sol::type::string) {
        return std::nullopt;
    }
    const std::string scope = LuaBridgeValueMapper::toLowerCopy(returned.as<std::string>());
    if (scope.empty()) {
        return std::nullopt;
    }
    return scope;
}

PluginCallContext LuaBridge::makeContext(const std::vector<std::string>& flags) const {
    return PluginCallContext {.pluginId = m_pluginId,
                              .pluginDirectory = m_pluginDirectory,
                              .scriptPath = m_scriptPath,
                              .flags = flags,
                              .host = const_cast<LuaBridge*>(this),
                              .proxy = proxy_config_for_system(m_config, m_pluginId),
                              .repositories = repositories_for_ecosystem(m_config, m_pluginId),
                              .hostInfo = HostInfoService::currentSnapshot()};
}

bool LuaBridge::init() {
    if (!m_runtime.validatePluginContract(m_logger, m_pluginId)) {
        return false;
    }

    sol::protected_function luaInit = m_runtime.pluginFunction("init");
    if (luaInit.valid()) {
        auto result = luaInit();
        if (!result.valid()) {
            sol::error err = result;
            log_lua_error(m_logger, m_pluginId, std::string("[Lua Exec Error] init(): ") + err.what());
            return false;
        }
        return result.return_count() == 0 ? true : result.get<bool>();
    }

    return true;
}

bool LuaBridge::shutdown() {
    sol::protected_function luaShutdown = m_runtime.pluginFunction("shutdown");
    const bool shutdownOk = luaShutdown.valid() ? [&]() {
        auto result = luaShutdown();
        return result.valid() ? (result.return_count() == 0 ? true : result.get<bool>()) : false;
    }()
                                                : true;

    m_hostRuntime.cleanupAfterShutdown();
    return shutdownOk;
}

#include "ecosystem/plugin_host/lua/lua_bridge_runtime.h"

#include "ecosystem/plugin_host/lua/lua_env_ffi.h"
#include "output/diagnostic.h"

#include <array>
#include <cctype>
#include <filesystem>
#include <string>

namespace {

std::string plugin_id_from_script_path(const std::string& path) {
    const std::filesystem::path script(path);
    const std::string parent = script.parent_path().filename().string();
    return parent.empty() ? script.stem().string() : parent;
}

std::string load_failure_location(const std::string& luaError) {
    const std::size_t luaPos = luaError.rfind(".lua");
    if (luaPos == std::string::npos) {
        return "run.lua";
    }
    std::size_t start = luaError.rfind('/', luaPos);
    if (start == std::string::npos) {
        start = luaError.rfind('\\', luaPos);
    }
    const std::size_t from = start == std::string::npos ? 0 : start + 1;
    std::size_t end = luaPos + 4;
    if (end < luaError.size() && luaError[end] == ':' && end + 1 < luaError.size()
        && std::isdigit(static_cast<unsigned char>(luaError[end + 1]))) {
        end = luaError.find(':', end + 1);
        if (end == std::string::npos) {
            end = luaError.size();
        }
    }
    return luaError.substr(from, end - from);
}

bool execute_file(sol::state& lua, Logger& logger, const std::string& path) {
    sol::load_result loadResult = lua.load_file(path);
    if (!loadResult.valid()) {
        sol::error err = loadResult;
        const std::string pluginId = plugin_id_from_script_path(path);
        const std::string location = load_failure_location(std::string(err.what()));
        logger.diagnostic(make_warning_diagnostic(
            "plugin",
            "⚠ plugin '" + pluginId + "': failed to load (" + location + ")"));
        return false;
    }

    const sol::protected_function_result executionResult = loadResult();
    if (!executionResult.valid()) {
        sol::error err = executionResult;
        const std::string pluginId = plugin_id_from_script_path(path);
        const std::string location = load_failure_location(std::string(err.what()));
        logger.diagnostic(make_warning_diagnostic(
            "plugin",
            "⚠ plugin '" + pluginId + "': failed to load (" + location + ")"));
        return false;
    }

    return true;
}

} // namespace

void log_lua_error(Logger& logger, const std::string& scope, const std::string& message) {
    logger.emit(OutputAction::LOG,
                OutputContext {.level = spdlog::level::err, .message = message, .source = "lua", .scope = scope});
}

LuaBridgeScriptRuntime::LuaBridgeScriptRuntime() {
    m_lua.open_libraries(sol::lib::base, sol::lib::table, sol::lib::string, sol::lib::math, sol::lib::io, sol::lib::os);
    ensure_ffi_available(m_lua);
}

sol::state& LuaBridgeScriptRuntime::state() {
    return m_lua;
}

const sol::state& LuaBridgeScriptRuntime::state() const {
    return m_lua;
}

bool LuaBridgeScriptRuntime::loadScript(Logger& logger, const std::string& path) {
    if (!execute_file(m_lua, logger, path)) {
        return false;
    }
    m_pluginTable = m_lua["plugin"];
    return true;
}

bool LuaBridgeScriptRuntime::validatePluginContract(Logger& logger, const std::string& pluginId) const {
    if (!m_pluginTable.valid()) {
        log_lua_error(logger, pluginId, "[Lua API Error] plugin table is required.");
        return false;
    }

    const std::array<const char*, 10> requiredMethods {
        "getName", "getVersion",   "getRequirements", "getCategories", "getMissingPackages",
        "install", "installLocal", "remove",          "update",        "list"};

    for (const char* method : requiredMethods) {
        sol::protected_function function = m_pluginTable[method];
        if (!function.valid()) {
            log_lua_error(logger, pluginId, std::string("[Lua API Error] ") + method + " is required.");
            return false;
        }
    }

    const std::array<const char*, 2> requiredQueryMethods {"search", "info"};
    for (const char* method : requiredQueryMethods) {
        sol::protected_function function = m_pluginTable[method];
        if (!function.valid()) {
            log_lua_error(logger, pluginId, std::string("[Lua API Error] ") + method + " is required.");
            return false;
        }
    }

    return true;
}

bool LuaBridgeScriptRuntime::hasPluginTable() const {
    return m_pluginTable.valid();
}

bool LuaBridgeScriptRuntime::hasPluginFunction(const char* name) const {
    sol::protected_function function = m_pluginTable[name];
    return function.valid();
}

sol::protected_function LuaBridgeScriptRuntime::pluginFunction(const char* name) const {
    return m_pluginTable[name];
}

const sol::table& LuaBridgeScriptRuntime::pluginTable() const {
    return m_pluginTable;
}

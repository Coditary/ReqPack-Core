#pragma once

#include "ecosystem/plugin_host/native_rqp/rqp_plugin.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

constexpr const char* BUILTIN_RQP_PLUGIN_ID = "rqp";

std::string rqp_canonical_package_name(std::string rawName);
bool rqp_is_artifact_path_name(const std::string& name);

IPluginRuntimeHost* rqp_plugin_runtime_host();
void rqp_plugin_configure_runtime_host(const ReqPackConfig* config);
void rqp_plugin_clear_runtime_host_artifacts();
std::vector<std::string> rqp_plugin_take_runtime_host_artifacts();

std::optional<std::filesystem::path> rqp_plugin_unique_nested_file_with_extension(const std::filesystem::path& root,
                                                                                  const std::string& extension);


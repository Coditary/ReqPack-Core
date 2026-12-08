#pragma once

#include "ecosystem/plugin_host/api/iplugin.h"

#include "platform/config/configuration.h"
#include "ecosystem/rqp_format/packages/rq_package.h"
#include "ecosystem/rqp_format/packages/rq_repository.h"
#include "ecosystem/state/rqp_state_store.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

class RqpPlugin final : public IPlugin {
  public:
    explicit RqpPlugin(const ReqPackConfig& config = default_reqpack_config());

    bool init() override;
    bool shutdown() override;

    std::string getName() const override;
    std::string getVersion() const override;
    std::string getPluginId() const override;
    std::string getPluginDirectory() const override;
    std::string getScriptPath() const override;
    IPluginRuntimeHost* getRuntimeHost() override;
    bool supportsPack() const override;
    bool supportsResolvePackage() const override;

    std::vector<Package> getRequirements() override;
    std::vector<std::string> getCategories() override;
    std::vector<std::string> getFileExtensions() const override;
    PluginCapabilities capabilities() const override;
    std::vector<Package> getMissingPackages(const std::vector<Package>& packages) override;

    bool install(const PluginCallContext& context, const std::vector<Package>& packages) override;
    bool installLocal(const PluginCallContext& context, const std::string& path) override;
    bool remove(const PluginCallContext& context, const std::vector<Package>& packages) override;
    bool update(const PluginCallContext& context, const std::vector<Package>& packages) override;
    bool pack(const PluginCallContext& context, const std::string& projectPath, const std::string& outputPath,
              const std::vector<std::string>& flags) override;

    std::vector<PackageInfo> list(const PluginCallContext& context) override;
    std::vector<PackageInfo> outdated(const PluginCallContext& context) override;
    std::vector<PackageInfo> search(const PluginCallContext& context, const std::string& prompt) override;
    PackageInfo info(const PluginCallContext& context, const std::string& packageName) override;
    std::optional<Package> resolvePackage(const PluginCallContext& context, const Package& package) override;
    std::vector<PluginEventRecord> takeRecentEvents() override;
    std::vector<std::string> takeRecentArtifacts() override;

  private:
    struct ManifestEntry {
        std::string type;
        std::string path;
    };

    ReqPackConfig config_ {};
    std::vector<PluginEventRecord> recentEvents_ {};
    std::vector<std::string> recentArtifacts_ {};
    mutable std::vector<ManifestEntry> pendingManifest_ {};
    bool persistInstalledState(const RqPackageLayout& layout, const std::string& sourceType,
                               const std::string& sourceValue, const std::string& repository = {},
                               const std::string& requestName = {}) const;
    bool installPackagePath(const PluginCallContext& context, const std::filesystem::path& path,
                            const std::string& sourceType, const std::string& sourceValue,
                            const std::string& repository = {}, const std::string& requestName = {});
    bool installResolvedPackage(const PluginCallContext& context, const Package& package,
                                const RqRepositoryPackage& resolvedPackage);
    bool removeInstalledPackage(const PluginCallContext& context, const RqpInstalledPackage& installed);
    bool runHook(const PluginCallContext& context, const RqPackageLayout& layout, const std::string& hookKey) const;
    bool runInstalledHook(const PluginCallContext& context, const RqpInstalledPackage& installed,
                          const std::string& hookKey) const;
    bool removeManifestArtifacts(const RqpInstalledPackage& installed) const;
    static std::vector<ManifestEntry> parseManifestJson(const std::string& content);
    static std::string manifestJson(const std::vector<ManifestEntry>& manifest);
    static PackageInfo packageInfoFromInstalled(const RqpInstalledPackage& installed);
    static PackageInfo packageInfoMultipleInstalled(const std::string& name, std::vector<RqpInstalledPackage> matches);
    static std::string installedVersionString(const RqMetadata& metadata);
    static std::string multipleInstalledVersionsFailure(const std::string& requestName,
                                                        std::vector<RqpInstalledPackage> matches);
    static std::string multipleInstalledVersionsDetail(const std::string& requestName,
                                                       std::vector<RqpInstalledPackage> matches);
    static int compareInstalledVersions(const RqpInstalledPackage& left, const RqpInstalledPackage& right);
    static bool repositoryCandidateIsNewer(const RqpInstalledPackage& installed, const RqRepositoryPackage& candidate);
    std::vector<RqRepositoryIndex> loadRepositoryIndexes(const PluginCallContext& context) const;
    static std::string readTextFile(const std::filesystem::path& path);
    static std::filesystem::path localPathForUrl(const std::string& url);
    static std::filesystem::path downloadPackageArtifact(const PluginCallContext& context, const std::string& url);
    bool initialized_ {false};
};

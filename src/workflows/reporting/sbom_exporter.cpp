#include "workflows/reporting/sbom_exporter.h"

#include "sbom_exporter_internal.h"
#include "workflows/reporting/compliance_report_output.hpp"

#include "output/command_output.h"

#include <algorithm>
#include <string>

SbomExporter::SbomExporter(PluginMetadataProvider* metadataProvider, const ReqPackConfig& config)
    : config(config), metadataProvider(metadataProvider) {}

SbomOutputFormat SbomExporter::resolveFormat(const Request& request) const {
    if (!request.outputFormat.empty()) {
        const auto parsed = sbom_output_format_from_string(request.outputFormat);
        if (parsed.has_value()) {
            return parsed.value();
        }
    }

    if (!request.outputPath.empty()) {
        return SbomOutputFormat::CYCLONEDX_JSON;
    }

    return this->config.sbom.defaultFormat;
}

std::string SbomExporter::resolveOutputPath(const Request& request) const {
    if (!request.outputPath.empty()) {
        return request.outputPath;
    }

    return this->config.sbom.defaultOutputPath;
}

CommandOutput SbomExporter::buildTableCommandOutput(const Graph& graph, const Request& request) const {
    CommandOutput output;
    output.mode = DisplayMode::SBOM;
    output.sessionItems = {"sbom"};
    output.packageTable.wide =
        std::find(request.flags.begin(), request.flags.end(), "wide") != request.flags.end();
    output.packageTable.noWrap =
        std::find(request.flags.begin(), request.flags.end(), "no-wrap") != request.flags.end();

    const std::vector<Graph::vertex_descriptor> vertices = sbom_exporter_internal::ordered_vertices(graph);
    std::vector<std::vector<std::string>> rows;
    rows.reserve(vertices.size());
    for (const Graph::vertex_descriptor vertex : vertices) {
        const Package& package = graph[vertex];
        rows.push_back({
            package.system,
            sbom_exporter_internal::package_display_name(package),
            package.version.empty() ? "-" : package.version,
            package.sourcePath.empty() ? "-" : package.sourcePath,
        });
    }

    output.blocks.push_back(
        make_command_table_block({"System", "Name", "Version", "Source"}, rows));
    if (rows.empty()) {
        output.blocks.push_back(make_command_message_block("No packages in SBOM"));
    }
    output.success = true;
    output.succeeded = static_cast<int>(rows.size());
    return output;
}

std::string SbomExporter::renderGraph(const Graph& graph, const Request& request) const {
    switch (resolveFormat(request)) {
    case SbomOutputFormat::JSON:
        return renderJson(graph, false);
    case SbomOutputFormat::CYCLONEDX_JSON:
        return renderJson(graph, true);
    case SbomOutputFormat::TABLE:
    default:
        return render_command_output_text(buildTableCommandOutput(graph, request));
    }
}

bool SbomExporter::exportGraph(const Graph& graph, const Request& request) const {
    const std::string outputPath = resolveOutputPath(request);
    if (outputPath.empty() && resolveFormat(request) == SbomOutputFormat::TABLE) {
        render_command_output(buildTableCommandOutput(graph, request));
        return true;
    }

    const std::string rendered = renderGraph(graph, request);
    return report_output::write_compliance_report("sbom", rendered, request, outputPath,
                                                  this->config.interaction.interactive);
}

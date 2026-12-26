#include "cmd_export.hpp"

#include "cli_platform.hpp"
#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include <iostream>
#include <optional>

namespace replaydelta::cli {

namespace {

void print_export_usage() {
  std::cout << "Usage: replaydelta export-tracedesk --report <report.json> --out-dir <dir>\n\n"
            << "Exports any ReplayDelta rd.report.v2 JSON into:\n"
            << "  <dir>/Genesis/runs.json        (TraceDesk schema=1 manifest)\n"
            << "  <dir>/ReplayDelta/report.json\n"
            << "  <dir>/ReplayDelta/report.html\n";
}

} // namespace

int HandleExportTraceDeskCommand(const std::vector<std::string>& args) {
  std::optional<std::string> report_path;
  std::optional<std::string> out_dir;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_export_usage();
      return 0;
    }
    if (args[i] == "--report") {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for --report\n";
        return 2;
      }
      report_path = args[++i];
    } else if (args[i] == "--out-dir") {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for --out-dir\n";
        return 2;
      }
      out_dir = args[++i];
    } else {
      std::cerr << "Error: Unknown option for export-tracedesk: " << args[i] << "\n";
      return 2;
    }
  }

  if (!report_path.has_value() || !out_dir.has_value()) {
    std::cerr << "Error: export-tracedesk requires --report <report.json> and --out-dir <dir>\n";
    print_export_usage();
    return 2;
  }

  std::string err;
  CommonOutputOptions out_opts;
  out_opts.export_tracedesk_dir = out_dir;
  const auto input = replaydelta::core::PathFromUtf8(*report_path);
  if (!ValidateCommonOutputOptions(out_opts, err, {input})) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  replaydelta::core::DiffReport report;
  if (!replaydelta::core::ReadDiffReportJson(input, report, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  replaydelta::protocols::tracedesk::TraceDeskExportResult res;
  if (!replaydelta::protocols::tracedesk::TraceDeskExporter::Export(
          report, replaydelta::core::PathFromUtf8(*out_dir), res, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  std::cout << "Exported TraceDesk package:\n"
            << "  " << replaydelta::core::PathToUtf8(res.runs_json_path) << "\n"
            << "  " << replaydelta::core::PathToUtf8(res.report_json_path) << "\n"
            << "  " << replaydelta::core::PathToUtf8(res.report_html_path) << "\n";
  return 0;
}

} // namespace replaydelta::cli

#pragma once

#include "replaydelta/core/report/diff_report.hpp"

#include <filesystem>
#include <string>

namespace replaydelta::protocols::tracedesk {

struct TraceDeskExportResult {
  std::filesystem::path runs_json_path;
  std::filesystem::path report_json_path;
  std::filesystem::path report_html_path;
};

// Lean TraceDesk exporter operating on ANY unified core::DiffReport (diff, run, reduce,
// orderbook, orderbook-recover, or genesis).
// Writes:
//   <out_dir>/Genesis/runs.json       (strictly compatible with TraceDesk schema=1 client)
//   <out_dir>/ReplayDelta/report.json (unified rd.report.v2 report)
//   <out_dir>/ReplayDelta/report.html (self-contained interactive HTML report)
class TraceDeskExporter {
public:
  static bool Export(const replaydelta::core::DiffReport& report,
                     const std::filesystem::path& out_dir,
                     TraceDeskExportResult& out_result,
                     std::string& error);
};

} // namespace replaydelta::protocols::tracedesk

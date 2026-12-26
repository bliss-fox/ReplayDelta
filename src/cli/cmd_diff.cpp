#include "cmd_diff.hpp"

#include "cli_platform.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <iostream>

namespace replaydelta::cli {

namespace {

void print_diff_usage() {
  std::cout << "Usage: replaydelta diff <baseline.jsonl> <candidate.jsonl> [options]\n\n"
            << "Options:\n"
            << "  --key <field>                 Align records by scalar field path instead of position\n"
            << "  --tol <decimal>               Global absolute tolerance (exact BigDecimal)\n"
            << "  --rel-tol <decimal>           Global relative tolerance (exact BigDecimal)\n"
            << "  --field-tol <field>=<val>     Per-field absolute tolerance override (repeatable)\n"
            << "  --field-rel-tol <field>=<val> Per-field relative tolerance override (repeatable)\n"
            << "  --ignore <f1,f2,...>          Ignore dotted field paths (repeatable)\n"
            << "  --input-fields <f1,f2,...>    Explicit input field paths for input/output separation\n"
            << "  --rules <rules.json>          Declarative rule file checked independently on each side\n"
            << "  --chunk-size <N>              Enable per-chunk SHA-256 localization\n"
            << "  --require-end-marker          Require {\"_end\":true} marker on both streams\n"
            << "  --out-dir <dir>               Write report.json and interactive report.html\n"
            << "  --html / --no-html            Enable/disable HTML report generation\n"
            << "  --html-out <file.html>        Write standalone interactive HTML report to path\n"
            << "  --export-tracedesk <dir>      Also export TraceDesk Genesis/runs.json + report\n"
            << "  --json                        Print full report JSON to stdout\n";
}

} // namespace

int HandleDiffCommand(const std::vector<std::string>& args) {
  std::vector<std::string> positional;
  replaydelta::core::DiffConfig diff_cfg;
  std::optional<std::string> rules_path;
  CommonOutputOptions out_opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_diff_usage();
      return 0;
    }
    bool ok = true;
    std::string err;
    if (TryParseCommonDiffFlag(args, i, diff_cfg, rules_path, out_opts, ok, err)) {
      if (!ok) {
        std::cerr << "Error: " << err << "\n";
        return 2;
      }
      continue;
    }
    if (!args[i].empty() && args[i][0] == '-') {
      std::cerr << "Error: Unknown option for diff: " << args[i] << "\n";
      return 2;
    }
    positional.push_back(args[i]);
  }

  if (positional.size() != 2) {
    std::cerr << "Error: diff requires <baseline.jsonl> and <candidate.jsonl>\n";
    print_diff_usage();
    return 2;
  }

  std::string err;
  const auto base_path = replaydelta::core::PathFromUtf8(positional[0]);
  const auto cand_path = replaydelta::core::PathFromUtf8(positional[1]);
  if (!ValidateCommonOutputOptions(out_opts, err,
          {base_path, cand_path, replaydelta::core::PathFromUtf8(rules_path.value_or(""))})) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  replaydelta::core::TraceStream baseline;
  replaydelta::core::TraceStream candidate;
  if (!replaydelta::core::LoadTraceFromFile(base_path, baseline, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  if (!replaydelta::core::LoadTraceFromFile(cand_path, candidate, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  std::vector<replaydelta::core::RuleSpec> rules;
  if (rules_path.has_value()) {
    if (!replaydelta::core::LoadRulesFromFile(replaydelta::core::PathFromUtf8(*rules_path), rules, err, &diff_cfg.rules_sha256)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  replaydelta::core::DiffReport report;
  if (!replaydelta::core::DiffEngine::Compare(baseline, candidate, diff_cfg, rules, report, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  if (!EmitReportArtifacts(report, out_opts, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  return report.exit_code;
}

} // namespace replaydelta::cli

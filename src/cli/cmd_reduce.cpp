#include "cmd_reduce.hpp"

#include "cli_platform.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/trace/trace_reducer.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <system_error>

namespace replaydelta::cli {

namespace {

void print_reduce_usage() {
  std::cout << "Usage:\n"
            << "  1) Generic runnable trace reduction:\n"
            << "     replaydelta reduce --input <trace.jsonl> --baseline-cmd <cmd> --candidate-cmd <cmd>\n"
            << "                        --out <minimal.jsonl> [options]\n\n"
            << "  2) Built-in OrderBook in-process reduction:\n"
            << "     replaydelta reduce --orderbook-case <case.json> --out-dir <dir> [options]\n\n"
            << "Options:\n"
            << "  --input <trace.jsonl>         Input JSONL/JSON trace to minimize\n"
            << "  --baseline-cmd <cmd>          Baseline command template (supports {input}, {output})\n"
            << "  --candidate-cmd <cmd>         Candidate command template (supports {input}, {output})\n"
            << "  --out <minimal.jsonl>         Output path for minimal runnable trace file\n"
            << "  --dep-key <field>             Group records sharing this key as atomic dependency units\n"
            << "  --max-evals <N>               Maximum ddmin predicate evaluations (default: 500)\n"
            << "  --timeout-ms <N>              Per-process timeout in milliseconds (default: 30000)\n"
            << "  --orderbook-case <case.json>  Reduce an OrderBook case in-process -> reduced_case.json + .mcap\n"
            << "  (plus diff/rule/output options: --key, --tol, --rel-tol, --field-tol, --ignore,\n"
            << "   --rules, --out-dir, --html, --no-html, --export-tracedesk, --json)\n";
}

bool run_pair_on_trace_file(const std::filesystem::path& input_file,
                            const std::filesystem::path& scratch_dir,
                            const std::string& baseline_cmd,
                            const std::string& candidate_cmd,
                            uint64_t timeout_ms,
                            const replaydelta::core::DiffConfig& diff_cfg,
                            const std::vector<replaydelta::core::RuleSpec>& rules,
                            replaydelta::core::DiffReport& out_report,
                            std::string& error) {
  auto run_one = [&](const std::string& side, const std::string& tmpl,
                     const std::filesystem::path& out_file,
                     replaydelta::core::TraceStream& out_stream,
                     double& out_ms,
                     std::string& out_cmd) -> bool {
    const bool uses_out = (tmpl.find("{output}") != std::string::npos);
    replaydelta::core::ExternalProcessSpec spec;
    spec.command_template = tmpl;
    spec.timeout_ms = timeout_ms;
    spec.placeholders["input"] = replaydelta::core::PathToUtf8(input_file);
    if (uses_out) {
      std::error_code ec;
      std::filesystem::remove(out_file, ec);
      spec.placeholders["output"] = replaydelta::core::PathToUtf8(out_file);
    }
    const auto proc = replaydelta::core::RunExternalCommand(spec);
    out_ms = proc.duration_ms;
    out_cmd = proc.resolved_command;
    if (!proc.launched || proc.timed_out || proc.exit_code != 0) {
      error = side + " failed (exit=" + std::to_string(proc.exit_code) + "): " + proc.error_message;
      return false;
    }
    if (uses_out) {
      return replaydelta::core::LoadTraceFromFile(out_file, out_stream, error);
    }
    return replaydelta::core::LoadTraceFromString(proc.stdout_text, side + ":stdout", out_stream, error);
  };

  replaydelta::core::TraceStream base_s;
  replaydelta::core::TraceStream cand_s;
  double base_ms = 0.0;
  double cand_ms = 0.0;
  std::string base_resolved;
  std::string cand_resolved;

  if (!run_one("baseline", baseline_cmd, scratch_dir / "base_out.jsonl", base_s, base_ms, base_resolved)) {
    return false;
  }
  if (!run_one("candidate", candidate_cmd, scratch_dir / "cand_out.jsonl", cand_s, cand_ms, cand_resolved)) {
    return false;
  }
  if (!replaydelta::core::DiffEngine::Compare(base_s, cand_s, diff_cfg, rules, out_report, error)) {
    return false;
  }
  out_report.baseline_command = base_resolved;
  out_report.candidate_command = cand_resolved;
  out_report.baseline_duration_ms = base_ms;
  out_report.candidate_duration_ms = cand_ms;
  return true;
}

} // namespace

int HandleReduceCommand(const std::vector<std::string>& args) {
  std::optional<std::string> orderbook_case;
  std::optional<std::string> input_path;
  std::optional<std::string> baseline_cmd;
  std::optional<std::string> candidate_cmd;
  std::optional<std::string> out_trace_path;
  std::optional<std::string> dep_key;
  uint64_t max_evals = 500;
  uint64_t timeout_ms = 30000;

  replaydelta::core::DiffConfig diff_cfg;
  std::optional<std::string> rules_path;
  CommonOutputOptions out_opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_reduce_usage();
      return 0;
    }
    auto need_val = [&](const char* flag) -> const std::string* {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for " << flag << "\n";
        return nullptr;
      }
      return &args[++i];
    };
    if (args[i] == "--orderbook-case") {
      const auto* v = need_val("--orderbook-case");
      if (!v) return 2;
      orderbook_case = *v;
      continue;
    }
    if (args[i] == "--input") {
      const auto* v = need_val("--input");
      if (!v) return 2;
      input_path = *v;
      continue;
    }
    if (args[i] == "--baseline-cmd") {
      const auto* v = need_val("--baseline-cmd");
      if (!v) return 2;
      baseline_cmd = *v;
      continue;
    }
    if (args[i] == "--candidate-cmd") {
      const auto* v = need_val("--candidate-cmd");
      if (!v) return 2;
      candidate_cmd = *v;
      continue;
    }
    if (args[i] == "--out") {
      const auto* v = need_val("--out");
      if (!v) return 2;
      out_trace_path = *v;
      continue;
    }
    if (args[i] == "--dep-key") {
      const auto* v = need_val("--dep-key");
      if (!v) return 2;
      dep_key = *v;
      continue;
    }
    if (args[i] == "--max-evals") {
      const auto* v = need_val("--max-evals");
      if (!v) return 2;
      if (!ParseU64(*v, max_evals)) {
        std::cerr << "Error: invalid --max-evals\n";
        return 2;
      }
      continue;
    }
    if (args[i] == "--timeout-ms") {
      const auto* v = need_val("--timeout-ms");
      if (!v) return 2;
      if (!ParseU64(*v, timeout_ms)) {
        std::cerr << "Error: invalid --timeout-ms\n";
        return 2;
      }
      continue;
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
    std::cerr << "Error: Unknown option for reduce: " << args[i] << "\n";
    return 2;
  }

  std::string err;

  // Mode 2: OrderBook in-process reduction
  if (orderbook_case.has_value()) {
    if (!out_opts.out_dir.has_value()) {
      std::cerr << "Error: --orderbook-case reduction requires --out-dir <dir>\n";
      return 2;
    }
    replaydelta::core::DiffReport report;
    if (!replaydelta::adapters::orderbook::ReduceOrderBookCase(
            replaydelta::core::PathFromUtf8(*orderbook_case),
            replaydelta::core::PathFromUtf8(*out_opts.out_dir),
            report,
            err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    if (!EmitReportArtifacts(report, out_opts, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    return report.exit_code;
  }

  // Mode 1: Generic runnable trace reduction via external commands
  if (!input_path.has_value() || !baseline_cmd.has_value() ||
      !candidate_cmd.has_value() || !out_trace_path.has_value()) {
    std::cerr << "Error: reduce requires --input, --baseline-cmd, --candidate-cmd, and --out "
                 "(or --orderbook-case with --out-dir)\n";
    print_reduce_usage();
    return 2;
  }

  replaydelta::core::TraceStream input_stream;
  if (!replaydelta::core::LoadTraceFromFile(replaydelta::core::PathFromUtf8(*input_path), input_stream, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  std::vector<replaydelta::core::RuleSpec> rules;
  if (rules_path.has_value()) {
    if (!replaydelta::core::LoadRulesFromFile(replaydelta::core::PathFromUtf8(*rules_path), rules, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  const std::filesystem::path scratch = MakeUniqueScratchDir("replaydelta_reduce");
  std::error_code ec;
  std::filesystem::create_directories(scratch, ec);
  if (ec) {
    std::cerr << "Error: failed creating scratch directory '"
              << replaydelta::core::PathToUtf8(scratch) << "': " << ec.message() << "\n";
    return 2;
  }

  auto cleanup = [&]() {
    std::error_code rm_ec;
    std::filesystem::remove_all(scratch, rm_ec);
  };

  // Run full input first to capture target verdict.
  replaydelta::core::DiffReport full_report;
  if (!run_pair_on_trace_file(replaydelta::core::PathFromUtf8(*input_path), scratch,
                              *baseline_cmd, *candidate_cmd, timeout_ms, diff_cfg, rules,
                              full_report, err)) {
    cleanup();
    std::cerr << "Error: baseline/candidate failed on full input: " << err << "\n";
    return 2;
  }
  if (full_report.verdict == replaydelta::core::Verdict::Match) {
    cleanup();
    std::cerr << "Error: original trace produces MATCH (nothing to reduce)\n";
    return 2;
  }

  const replaydelta::core::Verdict target_verdict = full_report.verdict;
  const std::filesystem::path cand_input_file = scratch / "candidate_input.jsonl";

  replaydelta::core::TraceReduceConfig red_cfg;
  red_cfg.dep_key_field = dep_key;
  red_cfg.max_evaluations = static_cast<size_t>(max_evals);

  const replaydelta::core::TraceReduceResult red_res = replaydelta::core::TraceReducer::Reduce(
      input_stream.records, red_cfg,
      [&](const std::vector<replaydelta::core::TraceRecord>& sub) -> bool {
        std::string sub_err;
        if (!replaydelta::core::WriteTraceToFile(cand_input_file, sub, input_stream.has_end_marker, sub_err)) {
          return false;
        }
        replaydelta::core::DiffReport sub_rep;
        if (!run_pair_on_trace_file(cand_input_file, scratch, *baseline_cmd, *candidate_cmd,
                                    timeout_ms, diff_cfg, rules, sub_rep, sub_err)) {
          return false;
        }
        return sub_rep.verdict == target_verdict;
      });

  if (!red_res.reproduced_original) {
    cleanup();
    std::cerr << "Error: reduction failed: " << red_res.error_message << "\n";
    return 2;
  }

  // Write the minimal runnable trace file to --out.
  const std::filesystem::path out_file = replaydelta::core::PathFromUtf8(*out_trace_path);
  if (!replaydelta::core::WriteTraceToFile(out_file, red_res.reduced_records, input_stream.has_end_marker, err)) {
    cleanup();
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  // Final re-verification directly against the written --out file!
  replaydelta::core::DiffReport final_report;
  if (!run_pair_on_trace_file(out_file, scratch, *baseline_cmd, *candidate_cmd,
                              timeout_ms, diff_cfg, rules, final_report, err)) {
    cleanup();
    std::cerr << "Error: final re-verification of minimal trace failed: " << err << "\n";
    return 2;
  }
  cleanup();

  final_report.mode = "reduce";
  replaydelta::core::ReductionSummary rs;
  rs.reproduced_original = red_res.reproduced_original;
  rs.reduced_verified = (final_report.verdict == target_verdict);
  rs.original_record_count = red_res.original_record_count;
  rs.reduced_record_count = red_res.reduced_record_count;
  rs.evaluations = red_res.evaluations;
  rs.reduced_output_path = *out_trace_path;
  rs.kept_original_lines = red_res.kept_original_lines;
  final_report.reduction = std::move(rs);

  if (!EmitReportArtifacts(final_report, out_opts, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  if (!final_report.reduction->reduced_verified) {
    std::cerr << "Error: minimized trace '" << *out_trace_path
              << "' did not reproduce target verdict '"
              << replaydelta::core::to_string(target_verdict) << "' on final re-verification (got '"
              << replaydelta::core::to_string(final_report.verdict) << "')\n";
    return 2;
  }
  return final_report.exit_code;
}

} // namespace replaydelta::cli

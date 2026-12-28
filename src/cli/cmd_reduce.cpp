#include "cmd_reduce.hpp"

#include "cli_platform.hpp"
#ifndef REPLAYDELTA_HAS_ORDERBOOK
#define REPLAYDELTA_HAS_ORDERBOOK 1
#endif
#if REPLAYDELTA_HAS_ORDERBOOK
#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#endif
#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/trace/trace_reducer.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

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
            << "  --cwd <dir>                   Working directory for child processes\n"
            << "  --max-evals <N>               Maximum ddmin predicate evaluations (default: 500)\n"
            << "  --timeout-ms <N>              Per-process timeout in milliseconds (default: 30000)\n"
            << "  --match-verdict-only          Relax ddmin signature matching to verdict-only\n"
            << "  --preserve-incident <json>    Require one --rules violation matching side, rule_id and fields\n"
            << "  --orderbook-case <case.json>  Reduce an OrderBook case in-process -> reduced_case.json + .mcap\n"
            << "  (plus diff/rule/output options: --key, --tol, --rel-tol, --field-tol, --ignore,\n"
            << "   --rules, --out-dir, --html, --no-html, --html-out, --export-tracedesk, --json)\n";
}

struct IncidentSelector {
  std::string side;
  std::string rule_id;
  nlohmann::json fields;
  std::string sha256;
};

bool load_incident_selector(const std::filesystem::path& path,
                            const std::vector<replaydelta::core::RuleSpec>& rules,
                            IncidentSelector& selector,
                            std::string& error) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream buffer;
  if (!in || !(buffer << in.rdbuf())) {
    error = "Cannot read --preserve-incident selector";
    return false;
  }
  const auto text = buffer.str();
  const auto json = replaydelta::core::ParseUniqueJson(text);
  if (!json.is_object() || json.size() != 3 ||
      !json.contains("side") || (json["side"] != "baseline" && json["side"] != "candidate") ||
      !json.contains("rule_id") || !json["rule_id"].is_string() ||
      !json.contains("fields") || !json["fields"].is_object() || json["fields"].empty()) {
    error = "--preserve-incident requires exactly side (baseline or candidate), rule_id and nonempty fields";
    return false;
  }
  selector.side = json["side"].get<std::string>();
  selector.rule_id = json["rule_id"].get<std::string>();
  if (selector.rule_id.empty() || std::count_if(rules.begin(), rules.end(), [&](const auto& rule) {
        return rule.id == selector.rule_id;
      }) != 1) {
    error = "--preserve-incident rule_id must identify exactly one rule in --rules";
    return false;
  }
  for (const auto& [key, value] : json["fields"].items()) {
    if (key.empty() || key.front() == '.' || key.back() == '.' || key.find("..") != std::string::npos ||
        !(value.is_boolean() || replaydelta::core::IsJsonNumber(value) ||
          (value.is_string() && !value.get_ref<const std::string&>().empty()))) {
      error = "--preserve-incident fields require dotted paths and nonempty scalar values";
      return false;
    }
  }
  selector.fields = json["fields"];
  selector.sha256 = replaydelta::core::sha256_hex(text);
  return true;
}

bool verify_incident(const IncidentSelector& selector,
                     const replaydelta::core::TraceStream& stream,
                     replaydelta::core::DiffReport& report,
                     std::string& error) {
  if (report.verdict != replaydelta::core::Verdict::RuleViolation) {
    error = "--preserve-incident requires a comparable RULE_VIOLATION replay";
    return false;
  }
  // Violation indices address the complete source side. Aligned report rows can
  // be reordered by --key and truncated by the report retention limit.
  const replaydelta::core::RuleViolation* match = nullptr;
  for (const auto& violation : report.violations) {
    if (violation.side != selector.side || violation.rule_id != selector.rule_id) continue;
    if (violation.record_index == 0 || violation.record_index > stream.records.size()) {
      error = "--preserve-incident cannot locate the violating record";
      return false;
    }
    const auto& row = stream.records[static_cast<size_t>(violation.record_index - 1)].data;
    bool matches = true;
    for (const auto& [path, expected] : selector.fields.items()) {
      const auto* actual = replaydelta::core::ResolveJsonPath(row, path);
      if (!actual || !replaydelta::core::EqualExactJson(*actual, expected)) {
        matches = false;
        break;
      }
    }
    if (!matches) continue;
    if (match) {
      error = "--preserve-incident is ambiguous: multiple violations match";
      return false;
    }
    match = &violation;
  }
  if (!match) {
    error = "--preserve-incident found no violation matching side, rule_id and all fields";
    return false;
  }
  report.metadata["preserved_incident"] = {
      {"selector_sha256", selector.sha256}, {"side", match->side}, {"rule_id", match->rule_id},
      {"record_index", match->record_index}, {"field", match->field}};
  return true;
}

struct FailureSignature {
  replaydelta::core::Verdict verdict{replaydelta::core::Verdict::Match};
  std::optional<std::string> diff_field_path;
  std::optional<std::string> missing_record_status;
  std::optional<std::string> violation_rule_id;
  std::optional<std::string> incident_field;
};

FailureSignature capture_failure_signature(const replaydelta::core::DiffReport& rep) {
  FailureSignature sig;
  sig.verdict = rep.verdict;
  if (rep.verdict == replaydelta::core::Verdict::Diff) {
    if (rep.first_output_diff.has_value()) {
      sig.diff_field_path = rep.first_output_diff->field_path;
    } else {
      for (const auto& rec : rep.records) {
        if (rec.status == "missing_candidate" || rec.status == "missing_baseline") {
          sig.missing_record_status = rec.status;
          break;
        }
      }
    }
  } else if (rep.verdict == replaydelta::core::Verdict::RuleViolation) {
    if (rep.metadata.contains("preserved_incident")) {
      sig.incident_field = rep.metadata.at("preserved_incident").at("field").get<std::string>();
    } else if (!rep.violations.empty()) {
      sig.violation_rule_id = rep.violations.front().rule_id;
    }
  }
  return sig;
}

bool matches_failure_signature(const replaydelta::core::DiffReport& rep,
                               const FailureSignature& target,
                               bool match_verdict_only) {
  if (rep.verdict != target.verdict) {
    return false;
  }
  if (match_verdict_only) {
    return true;
  }
  if (target.verdict == replaydelta::core::Verdict::Diff) {
    if (target.diff_field_path.has_value()) {
      return rep.first_output_diff.has_value() &&
             rep.first_output_diff->field_path == *target.diff_field_path;
    }
    if (target.missing_record_status.has_value()) {
      for (const auto& rec : rep.records) {
        if (rec.status == *target.missing_record_status) {
          return true;
        }
      }
      return false;
    }
  } else if (target.verdict == replaydelta::core::Verdict::RuleViolation) {
    if (target.incident_field.has_value()) {
      return rep.metadata.contains("preserved_incident") &&
             rep.metadata.at("preserved_incident").at("field") == *target.incident_field;
    }
    if (target.violation_rule_id.has_value()) {
      return !rep.violations.empty() &&
             rep.violations.front().rule_id == *target.violation_rule_id;
    }
  }
  return true;
}

bool run_pair_on_trace_file(const std::filesystem::path& input_file,
                            const std::filesystem::path& scratch_dir,
                            const std::string& baseline_cmd,
                            const std::string& candidate_cmd,
                            const std::optional<std::filesystem::path>& cwd,
                            uint64_t timeout_ms,
                            const replaydelta::core::DiffConfig& diff_cfg,
                            const std::vector<replaydelta::core::RuleSpec>& rules,
                            const std::optional<IncidentSelector>& incident,
                            replaydelta::core::DiffReport& out_report,
                            std::string& error) {
  replaydelta::core::ExternalProcessResult base_proc;
  replaydelta::core::ExternalProcessResult cand_proc;
  replaydelta::core::TraceStream base_s;
  replaydelta::core::TraceStream cand_s;

  if (!ExecuteSideCommand("baseline", baseline_cmd, input_file, scratch_dir / "base_out.jsonl",
                          cwd, timeout_ms, base_proc, base_s, error)) {
    return false;
  }
  if (!ExecuteSideCommand("candidate", candidate_cmd, input_file, scratch_dir / "cand_out.jsonl",
                          cwd, timeout_ms, cand_proc, cand_s, error)) {
    return false;
  }
  if (!replaydelta::core::DiffEngine::Compare(base_s, cand_s, diff_cfg, rules, out_report, error)) {
    return false;
  }
  if (incident && !verify_incident(*incident, incident->side == "baseline" ? base_s : cand_s,
                                   out_report, error)) {
    return false;
  }
  out_report.baseline_command = base_proc.resolved_command;
  out_report.candidate_command = cand_proc.resolved_command;
  out_report.baseline_duration_ms = base_proc.duration_ms;
  out_report.candidate_duration_ms = cand_proc.duration_ms;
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
  std::optional<std::string> incident_path;
  std::optional<std::filesystem::path> cwd;
  uint64_t max_evals = 500;
  bool max_evals_set = false;
  uint64_t timeout_ms = 30000;
  bool timeout_ms_set = false;
  bool match_verdict_only = false;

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
    if (args[i] == "--cwd") {
      const auto* v = need_val("--cwd");
      if (!v) return 2;
      cwd = replaydelta::core::PathFromUtf8(*v);
      continue;
    }
    if (args[i] == "--max-evals") {
      const auto* v = need_val("--max-evals");
      if (!v) return 2;
      if (!ParseU64(*v, max_evals)) {
        std::cerr << "Error: invalid --max-evals\n";
        return 2;
      }
      max_evals_set = true;
      continue;
    }
    if (args[i] == "--timeout-ms") {
      const auto* v = need_val("--timeout-ms");
      if (!v) return 2;
      if (!ParseU64(*v, timeout_ms)) {
        std::cerr << "Error: invalid --timeout-ms\n";
        return 2;
      }
      timeout_ms_set = true;
      continue;
    }
    if (args[i] == "--match-verdict-only") {
      match_verdict_only = true;
      continue;
    }
    if (args[i] == "--preserve-incident") {
      if (incident_path) {
        std::cerr << "Error: supply --preserve-incident only once\n";
        return 2;
      }
      const auto* v = need_val("--preserve-incident");
      if (!v) return 2;
      incident_path = *v;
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
#if !REPLAYDELTA_HAS_ORDERBOOK
    (void)max_evals_set;
    (void)timeout_ms_set;
    std::cerr << "Error: OrderBook support disabled in this build; rebuild with -DREPLAYDELTA_ENABLE_ORDERBOOK=ON\n";
    return 2;
#else
    std::vector<std::string> unsupported;
    if (input_path.has_value()) unsupported.push_back("--input");
    if (baseline_cmd.has_value()) unsupported.push_back("--baseline-cmd");
    if (candidate_cmd.has_value()) unsupported.push_back("--candidate-cmd");
    if (out_trace_path.has_value()) unsupported.push_back("--out");
    if (dep_key.has_value()) unsupported.push_back("--dep-key");
    if (cwd.has_value()) unsupported.push_back("--cwd");
    if (max_evals_set) unsupported.push_back("--max-evals");
    if (timeout_ms_set) unsupported.push_back("--timeout-ms");
    if (match_verdict_only) unsupported.push_back("--match-verdict-only");
    if (incident_path) unsupported.push_back("--preserve-incident");
    if (diff_cfg.key_field.has_value()) unsupported.push_back("--key");
    if (diff_cfg.abs_tol.has_value()) unsupported.push_back("--tol");
    if (diff_cfg.rel_tol.has_value()) unsupported.push_back("--rel-tol");
    if (!diff_cfg.field_abs_tols.empty()) unsupported.push_back("--field-tol");
    if (!diff_cfg.field_rel_tols.empty()) unsupported.push_back("--field-rel-tol");
    if (!diff_cfg.ignore_fields.empty()) unsupported.push_back("--ignore");
    if (!diff_cfg.input_fields.empty()) unsupported.push_back("--input-fields");
    if (rules_path.has_value()) unsupported.push_back("--rules");
    if (diff_cfg.chunk_size > 0) unsupported.push_back("--chunk-size");
    if (diff_cfg.require_end_marker) unsupported.push_back("--require-end-marker");
    if (!unsupported.empty()) {
      std::cerr << "Error: option(s) not supported with --orderbook-case:";
      for (const auto& u : unsupported) {
        std::cerr << " " << u;
      }
      std::cerr << "\n";
      return 2;
    }

    if (!out_opts.out_dir.has_value()) {
      std::cerr << "Error: --orderbook-case reduction requires --out-dir <dir>\n";
      return 2;
    }
    const auto case_file = replaydelta::core::PathFromUtf8(*orderbook_case);
    const auto out_dir = replaydelta::core::PathFromUtf8(*out_opts.out_dir);
    replaydelta::adapters::orderbook::CaseManifest manifest;
    if (!replaydelta::adapters::orderbook::load_case_manifest(case_file, manifest, err) ||
        !ValidateCommonOutputOptions(out_opts, err, {case_file, manifest.resolved_input_path},
            {out_dir / "reduced_case.json", out_dir / "reduced_input.mcap"})) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    replaydelta::core::DiffReport report;
    if (!replaydelta::adapters::orderbook::ReduceOrderBookCase(case_file, out_dir, report, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    if (!EmitReportArtifacts(report, out_opts, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    return report.exit_code;
#endif
  }

  // Mode 1: Generic runnable trace reduction via external commands
  if (!input_path.has_value() || !baseline_cmd.has_value() ||
      !candidate_cmd.has_value() || !out_trace_path.has_value()) {
    std::cerr << "Error: reduce requires --input, --baseline-cmd, --candidate-cmd, and --out "
                 "(or --orderbook-case with --out-dir)\n";
    print_reduce_usage();
    return 2;
  }

  const bool base_has_input = (baseline_cmd->find("{input}") != std::string::npos);
  const bool cand_has_input = (candidate_cmd->find("{input}") != std::string::npos);
  if (!base_has_input && !cand_has_input) {
    std::cerr << "Error: --baseline-cmd and/or --candidate-cmd must reference {input} for trace reduction\n";
    return 2;
  }

  const auto input_file = replaydelta::core::PathFromUtf8(*input_path);
  const auto out_file = replaydelta::core::PathFromUtf8(*out_trace_path);
  const auto incident_file = replaydelta::core::PathFromUtf8(incident_path.value_or(""));
  if (incident_path && (!rules_path || match_verdict_only)) {
    std::cerr << "Error: --preserve-incident requires --rules and conflicts with --match-verdict-only\n";
    return 2;
  }
  if (!ValidateCommonOutputOptions(out_opts, err,
          {input_file, replaydelta::core::PathFromUtf8(rules_path.value_or("")), incident_file}, {out_file})) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  replaydelta::core::TraceStream input_stream;
  if (!replaydelta::core::LoadTraceFromFile(input_file, input_stream, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  if (incident_path && (input_stream.invalid_end_marker || input_stream.explicit_incomplete_end_marker ||
                        input_stream.records_after_end_marker || input_stream.end_marker_count_mismatch)) {
    std::cerr << "Error: --preserve-incident input has an invalid or incomplete end marker\n";
    return 2;
  }

  std::vector<replaydelta::core::RuleSpec> rules;
  if (rules_path.has_value()) {
    if (!replaydelta::core::LoadRulesFromFile(replaydelta::core::PathFromUtf8(*rules_path), rules, err, &diff_cfg.rules_sha256)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  std::optional<IncidentSelector> incident;
  if (incident_path) {
    if (!load_incident_selector(incident_file, rules, incident.emplace(), err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    if (!(incident->side == "baseline" ? base_has_input : cand_has_input)) {
      std::cerr << "Error: --preserve-incident selected side must reference {input}\n";
      return 2;
    }
  }

  ScratchDirGuard scratch_guard(MakeUniqueScratchDir("replaydelta_reduce"));

  // Run full input first to capture target failure signature.
  replaydelta::core::DiffReport full_report;
  if (!run_pair_on_trace_file(input_file, scratch_guard.path(),
                              *baseline_cmd, *candidate_cmd, cwd, timeout_ms, diff_cfg, rules,
                              incident, full_report, err)) {
    std::cerr << "Error: baseline/candidate failed on full input: " << err << "\n";
    return 2;
  }
  if (full_report.verdict == replaydelta::core::Verdict::Match) {
    std::cerr << "Error: original trace produces MATCH (nothing to reduce)\n";
    return 2;
  }

  const FailureSignature target_sig = capture_failure_signature(full_report);
  const std::filesystem::path cand_input_file =
      scratch_guard.path() / (input_stream.was_json_array ? "candidate_input.json" : "candidate_input.jsonl");

  replaydelta::core::TraceReduceConfig red_cfg;
  red_cfg.dep_key_field = dep_key;
  red_cfg.max_evaluations = static_cast<size_t>(max_evals);

  const replaydelta::core::TraceReduceResult red_res = replaydelta::core::TraceReducer::Reduce(
      input_stream.records, red_cfg,
      [&](const std::vector<replaydelta::core::TraceRecord>& sub) -> bool {
        std::string sub_err;
        if (!replaydelta::core::WriteTraceToFile(
                cand_input_file, sub, input_stream.has_end_marker, sub_err, input_stream.was_json_array)) {
          return false;
        }
        replaydelta::core::DiffReport sub_rep;
        if (!run_pair_on_trace_file(cand_input_file, scratch_guard.path(), *baseline_cmd, *candidate_cmd,
                                    cwd, timeout_ms, diff_cfg, rules, incident, sub_rep, sub_err)) {
          return false;
        }
        return matches_failure_signature(sub_rep, target_sig, match_verdict_only);
      });

  if (!red_res.reproduced_original) {
    std::cerr << "Error: reduction failed: " << red_res.error_message << "\n";
    return 2;
  }
  if (incident && !red_res.reduced_verified) {
    std::cerr << "Error: selected incident did not reproduce on the reduced input\n";
    return 2;
  }

  // Write the minimal runnable trace file to --out in original trace format (JSON array or JSONL).
  if (!replaydelta::core::WriteTraceToFile(
          out_file, red_res.reduced_records, input_stream.has_end_marker, err, input_stream.was_json_array)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  // Final re-verification directly against the written --out file!
  replaydelta::core::DiffReport final_report;
  if (!run_pair_on_trace_file(out_file, scratch_guard.path(), *baseline_cmd, *candidate_cmd,
                              cwd, timeout_ms, diff_cfg, rules, incident, final_report, err)) {
    std::cerr << "Error: final re-verification of minimal trace failed: " << err << "\n";
    return 2;
  }

  final_report.mode = "reduce";
  replaydelta::core::ReductionSummary rs;
  rs.reproduced_original = red_res.reproduced_original;
  rs.reduced_verified = matches_failure_signature(final_report, target_sig, match_verdict_only);
  if (incident && !rs.reduced_verified) {
    std::cerr << "Error: the violating field changed during final incident re-verification\n";
    return 2;
  }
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
              << "' did not reproduce target failure signature (verdict '"
              << replaydelta::core::to_string(target_sig.verdict) << "') on final re-verification (got '"
              << replaydelta::core::to_string(final_report.verdict) << "')\n";
    return 2;
  }
  return final_report.exit_code;
}

} // namespace replaydelta::cli

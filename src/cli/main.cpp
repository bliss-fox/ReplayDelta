#include "phase2_commands.hpp"
#include "phase3_commands.hpp"
#include "phase4_commands.hpp"
#include "phase6_commands.hpp"
#include "process_runner.hpp"

#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/model/types.hpp"
#include "replaydelta/core/pipeline/execution_stream.hpp"
#include "replaydelta/core/pipeline/runner_orchestrator.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"
#include "replaydelta/core/report/report_json_serializer.hpp"
#include "replaydelta/core/report/report_markdown_renderer.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/io/mcap/mcap_archive_reader.hpp"

#include <charconv>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

#ifndef REPLAYDELTA_BUILD_CONFIG
#define REPLAYDELTA_BUILD_CONFIG "unknown"
#endif

namespace {

using namespace replaydelta::core;
using namespace replaydelta::cli;

std::string detect_compiler_version() {
  return replaydelta::core::DetectCompilerVersion();
}

BuildMetadata make_build_metadata(const SideConfig& config) {
  BuildMetadata meta;
  meta.git_commit = REPLAYDELTA_GIT_COMMIT;
  meta.build_config = REPLAYDELTA_BUILD_CONFIG;
  meta.compiler_ver = detect_compiler_version();
  meta.cpp_std = std::to_string(__cplusplus);
  meta.engine_id = config.engine_id;
  meta.rule_version = config.rule_version;
  return meta;
}

void print_top_usage(std::ostream& os) {
  os << "Usage:\n"
     << "  replaydelta run --case <case.json> --side <baseline|candidate> --out <exec.jsonl>\n"
     << "                  [--read-order <FileOrder|LogTimeOrder|BizSeqOrder>]\n"
     << "                  [--engine <liquibook_v2|reference_book>]\n"
     << "                  [--fault-profile <name>]\n"
     << "  replaydelta verify-repeat --case <case.json> --side <baseline|candidate|both>\n"
     << "                            [--runs <N>=2] --out-dir <dir>\n"
     << "  replaydelta compare --case <case.json> --baseline <exec_a.jsonl> --candidate <exec_b.jsonl>\n"
     << "                      --out-dir <report_dir>\n"
     << "                      [--baseline-repeat <Passed|Failed|NotChecked>]\n"
     << "                      [--candidate-repeat <Passed|Failed|NotChecked>]\n"
     << "                      [--baseline-repeat-pair <r1.jsonl> <r2.jsonl>]\n"
     << "                      [--candidate-repeat-pair <r1.jsonl> <r2.jsonl>]\n"
     << "  replaydelta pipeline --case <case.json> --out-dir <report_dir> [--repeat-runs <N>=2]\n"
     << "  replaydelta recovery-demo --out-dir <dir>\n"
     << "  replaydelta chunk-diff --baseline <a.jsonl> --candidate <b.jsonl> [--chunk-size <N>=256] --out-dir <dir>\n"
     << "  replaydelta reduce --case <case.json> [--preserve-convergence] [--max-reruns <N>=200] --out-dir <dir>\n"
     << "  replaydelta genesis-import (--world <run.json> | --baseline-world <a.json> --candidate-world <b.json>) [--baseline-rev <N>=1] [--candidate-rev <N>=2] [--pinned <k1,k2,...>] [--expected-varied <param>] [--level <LevelA|LevelB|LevelC>] [--include-snapshots] [--checkpoint-ref <id>] [--checkpoint-time-us <T>] --out-dir <dir>\n"
     << "  replaydelta genesis-audit --case <genesis_case.json> --out-dir <dir>\n"
     << "  replaydelta timing-audit --case <timing_case.json> --out-dir <dir>\n"
     << "  replaydelta genesis-pipeline (--world <run.json> | --baseline-world <a.json> --candidate-world <b.json>) [--include-snapshots] [--expected-varied <param>] [--policy-id <id>] [--export-case] --out-dir <dir>\n"
     << "  replaydelta bundle-pack --case <case.json> --report <report.json> --policy-id <id> --level <LevelA|LevelB|LevelC> [--conditions <cond.json>] --out <bundle.json>\n"
     << "  replaydelta bundle-advise --bundle <in.json> --author-id <id> --summary <text> [--next-check <text>] [--timestamp <utc>] [--out <out.json>]\n"
     << "  replaydelta bundle-signoff --bundle <in.json> --signer-kind <human_engineer> --signer-id <id> --decision <Approved|Rejected> [--note <text>] [--timestamp <utc>] [--active-conditions <cond.json>] [--out <out.json>]\n"
     << "  replaydelta bundle-verify --bundle <bundle.json> [--case <case.json>] [--report <report.json>] [--new-conditions <cond.json>] [--out-dir <dir>]\n"
     << "  replaydelta tracedesk-export --bundle <bundle.json> --case <case.json> --report <report.json> --out-dir <td_dir> [--matcher-key <command|command+step>] [--new-conditions <cond.json>]\n"
     << "  replaydelta export-case --case <case.json> [--report-dir <dir>] [--bundle <bundle.json>] --out-dir <pkg_dir>\n"
     << "  replaydelta bench [--orders <N>=2000] [--warmup <W>=200] [--recoverable-orders <M>=200] [--seed <S>=20261224] [--memory-only] --out-dir <dir>\n";
}

bool parse_strict_int(std::string_view s, int& out) {
  if (s.empty()) {
    return false;
  }
  const char* begin = s.data();
  const char* end = s.data() + s.size();
  int value = 0;
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return false;
  }
  out = value;
  return true;
}

std::optional<RunSide> parse_cli_side_single(std::string_view s) {
  if (s == "baseline") {
    return RunSide::Baseline;
  }
  if (s == "candidate") {
    return RunSide::Candidate;
  }
  return std::nullopt;
}

std::string cli_side_name(RunSide side) {
  return side == RunSide::Baseline ? "baseline" : "candidate";
}

std::unique_ptr<IOrderBookAdapter> create_adapter(const SideConfig& config, std::string& error) {
  if (!is_valid_engine_id(config.engine_id)) {
    error = "Unsupported engine_id: " + config.engine_id;
    return nullptr;
  }
  if (!is_valid_fault_profile(config.fault_profile)) {
    error = "Unsupported fault_profile: " + config.fault_profile;
    return nullptr;
  }
  if (config.engine_id == "liquibook_v2") {
    if (config.rule_version == "pro_rata_by_resting_v1" || !config.pro_rata_rounding_policy.empty()) {
      error = "IncompatibleConfig: engine 'liquibook_v2' does not support rule_version '" +
              config.rule_version + "' or pro_rata_rounding_policy";
      return nullptr;
    }
    return std::make_unique<replaydelta::adapters::orderbook::LiquibookAdapter>(
        config.fault_profile);
  }
  if (config.engine_id == "reference_book") {
    return std::make_unique<replaydelta::adapters::orderbook::ReferenceBookAdapter>(
        config.fault_profile, config.rule_version, config.pro_rata_rounding_policy);
  }
  error = "Unsupported engine_id: " + config.engine_id;
  return nullptr;
}

bool has_help_flag(const std::vector<std::string>& args, size_t start_idx) {
  for (size_t i = start_idx; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      return true;
    }
  }
  return false;
}

bool ensure_directory(const std::filesystem::path& dir, std::string& error) {
  if (dir.empty()) {
    error = "Directory path must not be empty";
    return false;
  }
  std::error_code ec;
  if (std::filesystem::exists(dir, ec)) {
    if (!std::filesystem::is_directory(dir, ec)) {
      error = "Output path exists and is not a directory: " + PathToUtf8(dir);
      return false;
    }
    return true;
  }
  if (!std::filesystem::create_directories(dir, ec)) {
    error = "Failed to create directory '" + PathToUtf8(dir) + "': " + ec.message();
    return false;
  }
  return true;
}

void print_report_summary(const ReportModel& report,
                          const std::filesystem::path& report_json_path,
                          const std::filesystem::path& report_md_path) {
  std::cout << "=== ReplayDelta Report Summary ===\n"
            << "case_id: " << report.case_id << "\n"
            << "comparability_verdict: " << to_string(report.comparability_verdict) << "\n"
            << "attribution_status: " << to_string(report.attribution_status) << "\n"
            << "exit_code: " << report.exit_code << "\n"
            << "prefix_input_status: " << to_string(report.prefix_input_status)
            << " [" << report.observed_prefix_start << ".." << report.observed_prefix_end << "]\n"
            << "evidence_completeness: " << to_string(report.evidence_completeness) << "\n"
            << "queue_order_comparison_status: "
            << to_string(report.queue_order_comparison_status) << "\n";
  if (report.first_input_diff.has_value()) {
    std::cout << "first_input_diff: " << report.first_input_diff->finding_id
              << " @pos=" << report.first_input_diff->input_pos << "\n";
  }
  if (report.first_observable_diff.has_value()) {
    std::cout << "first_observable_diff: " << report.first_observable_diff->finding_id
              << " @pos=" << report.first_observable_diff->input_pos
              << " field=" << report.first_observable_diff->field_name << "\n";
  }
  if (!report.unknown_intervals.empty()) {
    std::cout << "unknown_intervals: " << report.unknown_intervals.size() << "\n";
  }
  if (!report.repeatability_conflicts.empty()) {
    std::cout << "repeatability_conflicts: " << report.repeatability_conflicts.size() << "\n";
  }
  std::cout << "recommended_next_experiment: " << report.recommended_next_experiment << "\n"
            << "report_json: " << PathToUtf8(report_json_path) << "\n"
            << "report_md: " << PathToUtf8(report_md_path) << "\n";
}

int handle_run(const std::vector<std::string>& args) {
  if (has_help_flag(args, 2)) {
    std::cout << "Usage: replaydelta run --case <case.json> --side <baseline|candidate> --out <exec.jsonl>\n"
              << "         [--read-order <FileOrder|LogTimeOrder|BizSeqOrder>]\n"
              << "         [--engine <liquibook_v2|reference_book>] [--fault-profile <name>]\n";
    return 0;
  }

  std::optional<std::string> case_arg;
  std::optional<RunSide> side_arg;
  std::optional<std::string> out_arg;
  std::optional<ReadOrder> read_order_override;
  std::optional<std::string> engine_override;
  std::optional<std::string> fault_profile_override;

  for (size_t i = 2; i < args.size(); ++i) {
    const std::string& flag = args[i];
    auto next_val = [&](std::string& val) -> bool {
      if (i + 1 >= args.size()) {
        std::cerr << "Missing value for flag: " << flag << "\n";
        return false;
      }
      val = args[++i];
      return true;
    };

    if (flag == "--case") {
      std::string val;
      if (!next_val(val) || case_arg.has_value()) {
        std::cerr << "Invalid or duplicate --case option\n";
        return 2;
      }
      case_arg = std::move(val);
    } else if (flag == "--side") {
      std::string val;
      if (!next_val(val) || side_arg.has_value()) {
        std::cerr << "Invalid or duplicate --side option\n";
        return 2;
      }
      const auto parsed = parse_cli_side_single(val);
      if (!parsed.has_value()) {
        std::cerr << "Invalid --side value (expected baseline or candidate): " << val << "\n";
        return 2;
      }
      side_arg = *parsed;
    } else if (flag == "--out") {
      std::string val;
      if (!next_val(val) || out_arg.has_value()) {
        std::cerr << "Invalid or duplicate --out option\n";
        return 2;
      }
      out_arg = std::move(val);
    } else if (flag == "--read-order") {
      std::string val;
      if (!next_val(val) || read_order_override.has_value()) {
        std::cerr << "Invalid or duplicate --read-order option\n";
        return 2;
      }
      const auto parsed = parse_read_order(val);
      if (!parsed.has_value()) {
        std::cerr << "Invalid --read-order: " << val << "\n";
        return 2;
      }
      read_order_override = *parsed;
    } else if (flag == "--engine") {
      std::string val;
      if (!next_val(val) || engine_override.has_value()) {
        std::cerr << "Invalid or duplicate --engine option\n";
        return 2;
      }
      if (!is_valid_engine_id(val)) {
        std::cerr << "Unknown --engine: " << val << "\n";
        return 2;
      }
      engine_override = std::move(val);
    } else if (flag == "--fault-profile") {
      std::string val;
      if (!next_val(val) || fault_profile_override.has_value()) {
        std::cerr << "Invalid or duplicate --fault-profile option\n";
        return 2;
      }
      if (!is_valid_fault_profile(val)) {
        std::cerr << "Unknown --fault-profile: " << val << "\n";
        return 2;
      }
      fault_profile_override = std::move(val);
    } else {
      std::cerr << "Unknown or unexpected argument in 'run': " << flag << "\n";
      return 2;
    }
  }

  if (!case_arg.has_value() || !side_arg.has_value() || !out_arg.has_value() || out_arg->empty()) {
    std::cerr << "Missing required options for 'run' (--case, --side, --out)\n";
    return 2;
  }

  CaseManifest manifest;
  std::string err;
  if (!load_case_manifest(PathFromUtf8(*case_arg), manifest, err)) {
    std::cerr << "Preflight manifest error: " << err << "\n";
    return 2;
  }

  SideConfig effective_config =
      (*side_arg == RunSide::Baseline) ? manifest.baseline_spec : manifest.candidate_spec;
  if (read_order_override.has_value()) {
    effective_config.read_order = *read_order_override;
  }
  if (engine_override.has_value()) {
    effective_config.engine_id = *engine_override;
  }
  if (fault_profile_override.has_value()) {
    effective_config.fault_profile = *fault_profile_override;
  }

  auto adapter = create_adapter(effective_config, err);
  if (!adapter) {
    std::cerr << "Preflight configuration error: " << err << "\n";
    return 2;
  }

  const std::filesystem::path out_path = PathFromUtf8(*out_arg);
  ExecutionStreamWriter sink(out_path);
  if (!sink.IsOpen()) {
    std::cerr << sink.LastError() << "\n";
    return 2;
  }

  replaydelta::io::mcap::McapArchiveReader archive_reader;
  RunnerOrchestrator orchestrator;
  const BuildMetadata build_info = make_build_metadata(effective_config);
  const RunnerResult result = orchestrator.Run(
      manifest, *side_arg, effective_config, build_info, archive_reader, *adapter, sink);

  if (result.preflight_failed) {
    std::error_code rm_ec;
    std::filesystem::remove(out_path, rm_ec);
    std::cerr << "Preflight failed: " << result.error_message << "\n";
    return 2;
  }

  if (!sink.LastError().empty()) {
    std::cerr << "Execution stream write error: " << sink.LastError() << "\n";
    return 2;
  }

  if (result.simulated_abort) {
    std::cerr << "[simulated-abort] side=" << cli_side_name(*side_arg)
              << " fault_profile=" << effective_config.fault_profile
              << " stopped before CommandEndMarker at input_pos=3\n";
  }

  return result.exit_code;
}

int handle_verify_repeat(const std::vector<std::string>& args) {
  if (has_help_flag(args, 2)) {
    std::cout << "Usage: replaydelta verify-repeat --case <case.json> --side <baseline|candidate|both>\n"
              << "         [--runs <N>=2] --out-dir <dir>\n";
    return 0;
  }

  std::optional<std::string> case_arg;
  std::optional<std::string> side_arg;
  std::optional<std::string> out_dir_arg;
  int runs = 2;
  bool seen_runs = false;

  for (size_t i = 2; i < args.size(); ++i) {
    const std::string& flag = args[i];
    auto next_val = [&](std::string& val) -> bool {
      if (i + 1 >= args.size()) {
        std::cerr << "Missing value for flag: " << flag << "\n";
        return false;
      }
      val = args[++i];
      return true;
    };

    if (flag == "--case") {
      std::string val;
      if (!next_val(val) || case_arg.has_value()) {
        std::cerr << "Invalid or duplicate --case option\n";
        return 2;
      }
      case_arg = std::move(val);
    } else if (flag == "--side") {
      std::string val;
      if (!next_val(val) || side_arg.has_value()) {
        std::cerr << "Invalid or duplicate --side option\n";
        return 2;
      }
      if (val != "baseline" && val != "candidate" && val != "both") {
        std::cerr << "Invalid --side (expected baseline, candidate, or both): " << val << "\n";
        return 2;
      }
      side_arg = std::move(val);
    } else if (flag == "--runs") {
      std::string val;
      if (!next_val(val) || seen_runs) {
        std::cerr << "Invalid or duplicate --runs option\n";
        return 2;
      }
      int parsed = 0;
      if (!parse_strict_int(val, parsed) || parsed < 2) {
        std::cerr << "Invalid --runs value (must be integer >= 2): " << val << "\n";
        return 2;
      }
      runs = parsed;
      seen_runs = true;
    } else if (flag == "--out-dir") {
      std::string val;
      if (!next_val(val) || out_dir_arg.has_value()) {
        std::cerr << "Invalid or duplicate --out-dir option\n";
        return 2;
      }
      out_dir_arg = std::move(val);
    } else {
      std::cerr << "Unknown or unexpected argument in 'verify-repeat': " << flag << "\n";
      return 2;
    }
  }

  if (!case_arg.has_value() || !side_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing required options for 'verify-repeat' (--case, --side, --out-dir)\n";
    return 2;
  }

  CaseManifest manifest;
  std::string err;
  if (!load_case_manifest(PathFromUtf8(*case_arg), manifest, err)) {
    std::cerr << "Preflight manifest error: " << err << "\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_directory(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::vector<RunSide> sides;
  if (*side_arg == "baseline") {
    sides.push_back(RunSide::Baseline);
  } else if (*side_arg == "candidate") {
    sides.push_back(RunSide::Candidate);
  } else {
    sides.push_back(RunSide::Baseline);
    sides.push_back(RunSide::Candidate);
  }

  bool any_conflict = false;
  for (const RunSide side : sides) {
    const std::string side_name = cli_side_name(side);
    std::vector<std::filesystem::path> run_paths;
    run_paths.reserve(static_cast<size_t>(runs));

    for (int r = 1; r <= runs; ++r) {
      const std::filesystem::path run_path =
          out_dir / ("repeat_" + side_name + "_run" + std::to_string(r) + ".jsonl");
      const ProcessRunResult proc = RunSelfSubprocess(
          {"run", "--case", *case_arg, "--side", side_name, "--out", PathToUtf8(run_path)});
      if (!proc.launched) {
        std::cerr << "Failed to launch child 'run': " << proc.error_message << "\n";
        return 2;
      }
      if (proc.exit_code == 2) {
        std::cerr << "Child 'run' failed preflight (exit 2) for side=" << side_name
                  << " run=" << r << "\n";
        return 2;
      }
      if (proc.exit_code != 0) {
        std::cerr << "Child 'run' returned unexpected exit code " << proc.exit_code
                  << " for side=" << side_name << " run=" << r << "\n";
        return 2;
      }
      run_paths.push_back(run_path);
    }

    ExecutionRecord first_rec;
    if (!ExecutionStreamReader::Read(run_paths[0], first_rec, err)) {
      std::cerr << "Failed to read repeat run 1 (" << PathToUtf8(run_paths[0])
                << "): " << err << "\n";
      return 2;
    }

    std::optional<RepeatabilityConflict> side_conflict;
    for (size_t idx = 1; idx < run_paths.size(); ++idx) {
      ExecutionRecord cur_rec;
      if (!ExecutionStreamReader::Read(run_paths[idx], cur_rec, err)) {
        std::cerr << "Failed to read repeat run " << (idx + 1) << " ("
                  << PathToUtf8(run_paths[idx]) << "): " << err << "\n";
        return 2;
      }
      auto conflict = VerdictEngine::CompareExecutionRecordsForRepeatability(
          side, first_rec, cur_rec, PathToUtf8(run_paths[0]), PathToUtf8(run_paths[idx]));
      if (conflict.has_value()) {
        side_conflict = std::move(conflict);
        any_conflict = true;
        break;
      }
    }

    if (side_conflict.has_value()) {
      std::cerr << "[verify-repeat] FAILED side=" << side_name
                << " field=" << side_conflict->field_name
                << " run1=" << side_conflict->run1_summary
                << " run2=" << side_conflict->run2_summary << "\n";
    } else {
      std::cout << "[verify-repeat] PASSED side=" << side_name << " runs=" << runs << "\n";
    }
  }

  return any_conflict ? 15 : 0;
}

std::optional<RepeatabilityConflict> resolve_repeat_conflict_for_side(
    RunSide side,
    RepeatabilityStatus status,
    const std::optional<std::pair<std::string, std::string>>& pair_paths,
    std::string& error) {
  if (status != RepeatabilityStatus::Failed) {
    return std::nullopt;
  }

  const std::string finding_id = (side == RunSide::Baseline) ? "REP-B-001" : "REP-C-001";
  if (pair_paths.has_value()) {
    ExecutionRecord r1;
    ExecutionRecord r2;
    if (!ExecutionStreamReader::Read(PathFromUtf8(pair_paths->first), r1, error)) {
      error = "Failed to read repeat-pair run1 (" + pair_paths->first + "): " + error;
      return std::nullopt;
    }
    if (!ExecutionStreamReader::Read(PathFromUtf8(pair_paths->second), r2, error)) {
      error = "Failed to read repeat-pair run2 (" + pair_paths->second + "): " + error;
      return std::nullopt;
    }
    auto conflict = VerdictEngine::CompareExecutionRecordsForRepeatability(
        side, r1, r2, pair_paths->first, pair_paths->second);
    if (conflict.has_value()) {
      return conflict;
    }
    RepeatabilityConflict fallback;
    fallback.finding_id = finding_id;
    fallback.run_side = side;
    fallback.run1_path = pair_paths->first;
    fallback.run2_path = pair_paths->second;
    fallback.field_name = "repeatability_status";
    fallback.run1_summary = "Reported Failed by caller";
    fallback.run2_summary = "No structural diff found between supplied pair";
    fallback.run1_locator = pair_paths->first;
    fallback.run2_locator = pair_paths->second;
    return fallback;
  }

  RepeatabilityConflict fallback;
  fallback.finding_id = finding_id;
  fallback.run_side = side;
  fallback.field_name = "repeatability_status";
  fallback.run1_summary = "Expected identical repeat runs";
  fallback.run2_summary = "RepeatabilityStatus::Failed";
  return fallback;
}

int handle_compare(const std::vector<std::string>& args) {
  if (has_help_flag(args, 2)) {
    std::cout << "Usage: replaydelta compare --case <case.json> --baseline <exec_a.jsonl>\n"
              << "         --candidate <exec_b.jsonl> --out-dir <report_dir>\n"
              << "         [--baseline-repeat <Passed|Failed|NotChecked>]\n"
              << "         [--candidate-repeat <Passed|Failed|NotChecked>]\n"
              << "         [--baseline-repeat-pair <r1.jsonl> <r2.jsonl>]\n"
              << "         [--candidate-repeat-pair <r1.jsonl> <r2.jsonl>]\n";
    return 0;
  }

  std::optional<std::string> case_arg;
  std::optional<std::string> baseline_arg;
  std::optional<std::string> candidate_arg;
  std::optional<std::string> out_dir_arg;
  std::optional<RepeatabilityStatus> baseline_repeat;
  std::optional<RepeatabilityStatus> candidate_repeat;
  std::optional<std::pair<std::string, std::string>> baseline_pair;
  std::optional<std::pair<std::string, std::string>> candidate_pair;

  for (size_t i = 2; i < args.size(); ++i) {
    const std::string& flag = args[i];
    auto next_val = [&](std::string& val) -> bool {
      if (i + 1 >= args.size()) {
        std::cerr << "Missing value for flag: " << flag << "\n";
        return false;
      }
      val = args[++i];
      return true;
    };

    if (flag == "--case") {
      std::string val;
      if (!next_val(val) || case_arg.has_value()) {
        std::cerr << "Invalid or duplicate --case option\n";
        return 2;
      }
      case_arg = std::move(val);
    } else if (flag == "--baseline") {
      std::string val;
      if (!next_val(val) || baseline_arg.has_value()) {
        std::cerr << "Invalid or duplicate --baseline option\n";
        return 2;
      }
      baseline_arg = std::move(val);
    } else if (flag == "--candidate") {
      std::string val;
      if (!next_val(val) || candidate_arg.has_value()) {
        std::cerr << "Invalid or duplicate --candidate option\n";
        return 2;
      }
      candidate_arg = std::move(val);
    } else if (flag == "--out-dir") {
      std::string val;
      if (!next_val(val) || out_dir_arg.has_value()) {
        std::cerr << "Invalid or duplicate --out-dir option\n";
        return 2;
      }
      out_dir_arg = std::move(val);
    } else if (flag == "--baseline-repeat") {
      std::string val;
      if (!next_val(val) || baseline_repeat.has_value()) {
        std::cerr << "Invalid or duplicate --baseline-repeat option\n";
        return 2;
      }
      const auto parsed = parse_repeatability_status(val);
      if (!parsed.has_value()) {
        std::cerr << "Invalid --baseline-repeat: " << val << "\n";
        return 2;
      }
      baseline_repeat = *parsed;
    } else if (flag == "--candidate-repeat") {
      std::string val;
      if (!next_val(val) || candidate_repeat.has_value()) {
        std::cerr << "Invalid or duplicate --candidate-repeat option\n";
        return 2;
      }
      const auto parsed = parse_repeatability_status(val);
      if (!parsed.has_value()) {
        std::cerr << "Invalid --candidate-repeat: " << val << "\n";
        return 2;
      }
      candidate_repeat = *parsed;
    } else if (flag == "--baseline-repeat-pair") {
      std::string r1;
      std::string r2;
      if (!next_val(r1) || !next_val(r2) || baseline_pair.has_value()) {
        std::cerr << "Invalid or duplicate --baseline-repeat-pair option\n";
        return 2;
      }
      baseline_pair = std::make_pair(std::move(r1), std::move(r2));
    } else if (flag == "--candidate-repeat-pair") {
      std::string r1;
      std::string r2;
      if (!next_val(r1) || !next_val(r2) || candidate_pair.has_value()) {
        std::cerr << "Invalid or duplicate --candidate-repeat-pair option\n";
        return 2;
      }
      candidate_pair = std::make_pair(std::move(r1), std::move(r2));
    } else {
      std::cerr << "Unknown or unexpected argument in 'compare': " << flag << "\n";
      return 2;
    }
  }

  if (!case_arg.has_value() || !baseline_arg.has_value() ||
      !candidate_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing required options for 'compare' (--case, --baseline, --candidate, --out-dir)\n";
    return 2;
  }

  CaseManifest manifest;
  std::string err;
  if (!load_case_manifest(PathFromUtf8(*case_arg), manifest, err)) {
    std::cerr << "Preflight manifest error: " << err << "\n";
    return 2;
  }

  ExecutionRecord baseline_rec;
  if (!ExecutionStreamReader::Read(PathFromUtf8(*baseline_arg), baseline_rec, err)) {
    std::cerr << "Failed to read baseline execution stream: " << err << "\n";
    return 2;
  }

  ExecutionRecord candidate_rec;
  if (!ExecutionStreamReader::Read(PathFromUtf8(*candidate_arg), candidate_rec, err)) {
    std::cerr << "Failed to read candidate execution stream: " << err << "\n";
    return 2;
  }

  if (!VerdictEngine::ValidateExecutionRecordsMatchManifest(
          manifest, baseline_rec, candidate_rec, err, true)) {
    std::cerr << "Preflight identity mismatch: " << err << "\n";
    return 2;
  }

  baseline_rec.repeatability_status = baseline_repeat.value_or(RepeatabilityStatus::NotChecked);
  candidate_rec.repeatability_status = candidate_repeat.value_or(RepeatabilityStatus::NotChecked);

  VerdictContext ctx;
  ctx.baseline_exec_path = *baseline_arg;
  ctx.candidate_exec_path = *candidate_arg;

  if (baseline_rec.repeatability_status == RepeatabilityStatus::Failed) {
    err.clear();
    auto conflict = resolve_repeat_conflict_for_side(
        RunSide::Baseline, baseline_rec.repeatability_status, baseline_pair, err);
    if (!err.empty()) {
      std::cerr << err << "\n";
      return 2;
    }
    if (conflict.has_value()) {
      ctx.repeatability_conflicts.push_back(std::move(*conflict));
    }
  }

  if (candidate_rec.repeatability_status == RepeatabilityStatus::Failed) {
    err.clear();
    auto conflict = resolve_repeat_conflict_for_side(
        RunSide::Candidate, candidate_rec.repeatability_status, candidate_pair, err);
    if (!err.empty()) {
      std::cerr << err << "\n";
      return 2;
    }
    if (conflict.has_value()) {
      ctx.repeatability_conflicts.push_back(std::move(*conflict));
    }
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_directory(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  replaydelta::adapters::orderbook::OrderBookInvariantsEvaluator evaluator;
  VerdictEngine verdict_engine;
  const ReportModel report =
      verdict_engine.Evaluate(manifest, baseline_rec, candidate_rec, evaluator, ctx);

  const std::filesystem::path report_json_path = out_dir / "report.json";
  const std::filesystem::path report_md_path = out_dir / "report.md";

  if (!ReportJsonSerializer::WriteToFile(report, report_json_path, err)) {
    std::cerr << "Failed to write report.json: " << err << "\n";
    return 2;
  }
  if (!ReportMarkdownRenderer::WriteToFile(report, report_md_path, err)) {
    std::cerr << "Failed to write report.md: " << err << "\n";
    return 2;
  }

  print_report_summary(report, report_json_path, report_md_path);
  return report.exit_code;
}

int handle_pipeline(const std::vector<std::string>& args) {
  if (has_help_flag(args, 2)) {
    std::cout << "Usage: replaydelta pipeline --case <case.json> --out-dir <report_dir> [--repeat-runs <N>=2]\n";
    return 0;
  }

  std::optional<std::string> case_arg;
  std::optional<std::string> out_dir_arg;
  int repeat_runs = 2;
  bool seen_repeat_runs = false;

  for (size_t i = 2; i < args.size(); ++i) {
    const std::string& flag = args[i];
    auto next_val = [&](std::string& val) -> bool {
      if (i + 1 >= args.size()) {
        std::cerr << "Missing value for flag: " << flag << "\n";
        return false;
      }
      val = args[++i];
      return true;
    };

    if (flag == "--case") {
      std::string val;
      if (!next_val(val) || case_arg.has_value()) {
        std::cerr << "Invalid or duplicate --case option\n";
        return 2;
      }
      case_arg = std::move(val);
    } else if (flag == "--out-dir") {
      std::string val;
      if (!next_val(val) || out_dir_arg.has_value()) {
        std::cerr << "Invalid or duplicate --out-dir option\n";
        return 2;
      }
      out_dir_arg = std::move(val);
    } else if (flag == "--repeat-runs") {
      std::string val;
      if (!next_val(val) || seen_repeat_runs) {
        std::cerr << "Invalid or duplicate --repeat-runs option\n";
        return 2;
      }
      int parsed = 0;
      if (!parse_strict_int(val, parsed) || (parsed != 0 && parsed < 2)) {
        std::cerr << "Invalid --repeat-runs (expected 0 or integer >= 2): " << val << "\n";
        return 2;
      }
      repeat_runs = parsed;
      seen_repeat_runs = true;
    } else {
      std::cerr << "Unknown or unexpected argument in 'pipeline': " << flag << "\n";
      return 2;
    }
  }

  if (!case_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing required options for 'pipeline' (--case, --out-dir)\n";
    return 2;
  }

  CaseManifest manifest;
  std::string err;
  if (!load_case_manifest(PathFromUtf8(*case_arg), manifest, err)) {
    std::cerr << "Preflight manifest error: " << err << "\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_directory(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  const std::filesystem::path exec_baseline_path = out_dir / "exec_baseline.jsonl";
  const std::filesystem::path exec_candidate_path = out_dir / "exec_candidate.jsonl";

  RepeatabilityStatus b_repeat = RepeatabilityStatus::NotChecked;
  RepeatabilityStatus c_repeat = RepeatabilityStatus::NotChecked;
  std::optional<std::pair<std::string, std::string>> b_conflict_pair;
  std::optional<std::pair<std::string, std::string>> c_conflict_pair;
  bool repeat_failed = false;

  if (repeat_runs >= 2) {
    const ProcessRunResult vr_res = RunSelfSubprocess(
        {"verify-repeat", "--case", *case_arg, "--side", "both",
         "--runs", std::to_string(repeat_runs), "--out-dir", PathToUtf8(out_dir)});
    if (!vr_res.launched) {
      std::cerr << "Failed to launch 'verify-repeat': " << vr_res.error_message << "\n";
      return 2;
    }
    if (vr_res.exit_code == 2) {
      std::cerr << "Preflight/verification failed in 'verify-repeat' (exit 2)\n";
      return 2;
    }
    if (vr_res.exit_code == 0) {
      b_repeat = RepeatabilityStatus::Passed;
      c_repeat = RepeatabilityStatus::Passed;
    } else if (vr_res.exit_code == 15) {
      repeat_failed = true;
      auto inspect_side = [&](RunSide side,
                              RepeatabilityStatus& out_status,
                              std::optional<std::pair<std::string, std::string>>& out_pair) -> bool {
        const std::string side_name = cli_side_name(side);
        const std::filesystem::path r1_path = out_dir / ("repeat_" + side_name + "_run1.jsonl");
        ExecutionRecord r1;
        if (!ExecutionStreamReader::Read(r1_path, r1, err)) {
          std::cerr << "Failed to read " << PathToUtf8(r1_path) << ": " << err << "\n";
          return false;
        }
        out_status = RepeatabilityStatus::Passed;
        for (int r = 2; r <= repeat_runs; ++r) {
          const std::filesystem::path rk_path =
              out_dir / ("repeat_" + side_name + "_run" + std::to_string(r) + ".jsonl");
          ExecutionRecord rk;
          if (!ExecutionStreamReader::Read(rk_path, rk, err)) {
            std::cerr << "Failed to read " << PathToUtf8(rk_path) << ": " << err << "\n";
            return false;
          }
          if (VerdictEngine::CompareExecutionRecordsForRepeatability(
                  side, r1, rk, PathToUtf8(r1_path), PathToUtf8(rk_path))
                  .has_value()) {
            out_status = RepeatabilityStatus::Failed;
            out_pair = std::make_pair(PathToUtf8(r1_path), PathToUtf8(rk_path));
            break;
          }
        }
        return true;
      };

      if (!inspect_side(RunSide::Baseline, b_repeat, b_conflict_pair) ||
          !inspect_side(RunSide::Candidate, c_repeat, c_conflict_pair)) {
        return 2;
      }

      if (b_repeat != RepeatabilityStatus::Failed && c_repeat != RepeatabilityStatus::Failed) {
        std::cerr << "verify-repeat returned 15 but no conflict was observed on disk\n";
        return 2;
      }

      std::error_code copy_ec;
      std::filesystem::copy_file(
          out_dir / "repeat_baseline_run1.jsonl",
          exec_baseline_path,
          std::filesystem::copy_options::overwrite_existing,
          copy_ec);
      if (copy_ec) {
        std::cerr << "Failed to copy repeat_baseline_run1.jsonl: " << copy_ec.message() << "\n";
        return 2;
      }
      std::filesystem::copy_file(
          out_dir / "repeat_candidate_run1.jsonl",
          exec_candidate_path,
          std::filesystem::copy_options::overwrite_existing,
          copy_ec);
      if (copy_ec) {
        std::cerr << "Failed to copy repeat_candidate_run1.jsonl: " << copy_ec.message() << "\n";
        return 2;
      }
    } else {
      std::cerr << "'verify-repeat' exited with unexpected code: " << vr_res.exit_code << "\n";
      return 2;
    }
  }

  if (!repeat_failed) {
    const ProcessRunResult b_run = RunSelfSubprocess(
        {"run", "--case", *case_arg, "--side", "baseline", "--out", PathToUtf8(exec_baseline_path)});
    if (!b_run.launched) {
      std::cerr << "Failed to launch baseline 'run': " << b_run.error_message << "\n";
      return 2;
    }
    if (b_run.exit_code == 2 || b_run.exit_code != 0) {
      std::cerr << "Baseline 'run' failed with exit code " << b_run.exit_code << "\n";
      return 2;
    }

    const ProcessRunResult c_run = RunSelfSubprocess(
        {"run", "--case", *case_arg, "--side", "candidate", "--out", PathToUtf8(exec_candidate_path)});
    if (!c_run.launched) {
      std::cerr << "Failed to launch candidate 'run': " << c_run.error_message << "\n";
      return 2;
    }
    if (c_run.exit_code == 2 || c_run.exit_code != 0) {
      std::cerr << "Candidate 'run' failed with exit code " << c_run.exit_code << "\n";
      return 2;
    }
  }

  std::vector<std::string> cmp_args{
      "compare",
      "--case", *case_arg,
      "--baseline", PathToUtf8(exec_baseline_path),
      "--candidate", PathToUtf8(exec_candidate_path),
      "--out-dir", PathToUtf8(out_dir),
      "--baseline-repeat", std::string(to_string(b_repeat)),
      "--candidate-repeat", std::string(to_string(c_repeat)),
  };
  if (b_conflict_pair.has_value()) {
    cmp_args.push_back("--baseline-repeat-pair");
    cmp_args.push_back(b_conflict_pair->first);
    cmp_args.push_back(b_conflict_pair->second);
  }
  if (c_conflict_pair.has_value()) {
    cmp_args.push_back("--candidate-repeat-pair");
    cmp_args.push_back(c_conflict_pair->first);
    cmp_args.push_back(c_conflict_pair->second);
  }

  const ProcessRunResult cmp_res = RunSelfSubprocess(cmp_args);
  if (!cmp_res.launched) {
    std::cerr << "Failed to launch 'compare': " << cmp_res.error_message << "\n";
    return 2;
  }
  return cmp_res.exit_code;
}

} // namespace

int main(int argc, char** argv) {
  try {
    InitializeUtf8Console();

    const std::vector<std::string> args = GetCommandLineArgsUtf8(argc, argv);
    if (args.size() < 2) {
      print_top_usage(std::cerr);
      return 2;
    }

    const std::string& subcmd = args[1];
    if (subcmd == "--help" || subcmd == "-h") {
      print_top_usage(std::cout);
      return 0;
    }
    if (subcmd == "run") {
      return handle_run(args);
    }
    if (subcmd == "verify-repeat") {
      return handle_verify_repeat(args);
    }
    if (subcmd == "compare") {
      return handle_compare(args);
    }
    if (subcmd == "pipeline") {
      return handle_pipeline(args);
    }
    if (subcmd == "recovery-worker") {
      return handle_recovery_worker(args);
    }
    if (subcmd == "recovery-demo") {
      return handle_recovery_demo(args);
    }
    if (subcmd == "chunk-diff") {
      return handle_chunk_diff(args);
    }
    if (subcmd == "reduce") {
      return handle_reduce(args);
    }
    if (subcmd == "genesis-import") {
      return handle_genesis_import(args);
    }
    if (subcmd == "genesis-audit") {
      return handle_genesis_audit(args);
    }
    if (subcmd == "timing-audit") {
      return handle_timing_audit(args);
    }
    if (subcmd == "genesis-pipeline") {
      return handle_genesis_pipeline(args);
    }
    if (subcmd == "bundle-pack") {
      return handle_bundle_pack(args);
    }
    if (subcmd == "bundle-advise") {
      return handle_bundle_advise(args);
    }
    if (subcmd == "bundle-signoff") {
      return handle_bundle_signoff(args);
    }
    if (subcmd == "bundle-verify") {
      return handle_bundle_verify(args);
    }
    if (subcmd == "tracedesk-export") {
      return handle_tracedesk_export(args);
    }
    if (subcmd == "export-case") {
      return handle_export_case(args);
    }
    if (subcmd == "bench") {
      return handle_bench(args);
    }

    std::cerr << "Unknown subcommand: " << subcmd << "\n";
    print_top_usage(std::cerr);
    return 2;
  } catch (const std::exception& ex) {
    std::cerr << "Fatal unhandled exception: " << ex.what() << "\n";
    return 2;
  } catch (...) {
    std::cerr << "Fatal unknown exception\n";
    return 2;
  }
}

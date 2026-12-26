#include "cmd_run.hpp"

#include "cli_platform.hpp"
#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <iostream>

namespace replaydelta::cli {

namespace {

void print_run_usage() {
  std::cout << "Usage: replaydelta run --baseline-cmd <cmd> --candidate-cmd <cmd> [options]\n\n"
            << "Command templates support {input} and {output} placeholders.\n"
            << "If {output} is omitted, the command's stdout is parsed as JSONL/JSON trace.\n\n"
            << "Options:\n"
            << "  --baseline-cmd <cmd>          Baseline command template (required)\n"
            << "  --candidate-cmd <cmd>         Candidate command template (required)\n"
            << "  --input <file>                Input file path substituted for {input}\n"
            << "  --timeout-ms <N>              Per-process timeout in milliseconds (default: 30000; 0=none)\n"
            << "  --cwd <dir>                   Working directory for child processes\n"
            << "  (plus all diff options: --key, --tol, --rel-tol, --field-tol, --ignore,\n"
            << "   --input-fields, --rules, --chunk-size, --require-end-marker, --out-dir,\n"
            << "   --html, --no-html, --html-out, --export-tracedesk, --json)\n";
}

} // namespace

int HandleRunCommand(const std::vector<std::string>& args) {
  std::optional<std::string> baseline_cmd;
  std::optional<std::string> candidate_cmd;
  std::optional<std::string> input_path;
  std::optional<std::filesystem::path> cwd;
  uint64_t timeout_ms = 30000;

  replaydelta::core::DiffConfig diff_cfg;
  std::optional<std::string> rules_path;
  CommonOutputOptions out_opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_run_usage();
      return 0;
    }
    auto need_val = [&](const char* flag) -> const std::string* {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for " << flag << "\n";
        return nullptr;
      }
      return &args[++i];
    };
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
    if (args[i] == "--input") {
      const auto* v = need_val("--input");
      if (!v) return 2;
      input_path = *v;
      continue;
    }
    if (args[i] == "--cwd") {
      const auto* v = need_val("--cwd");
      if (!v) return 2;
      cwd = replaydelta::core::PathFromUtf8(*v);
      continue;
    }
    if (args[i] == "--timeout-ms") {
      const auto* v = need_val("--timeout-ms");
      if (!v) return 2;
      if (!ParseU64(*v, timeout_ms)) {
        std::cerr << "Error: invalid --timeout-ms value\n";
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
    std::cerr << "Error: Unknown option for run: " << args[i] << "\n";
    return 2;
  }

  if (!baseline_cmd.has_value() || !candidate_cmd.has_value()) {
    std::cerr << "Error: run requires --baseline-cmd and --candidate-cmd\n";
    print_run_usage();
    return 2;
  }
  if (!input_path.has_value() &&
      (baseline_cmd->find("{input}") != std::string::npos ||
       candidate_cmd->find("{input}") != std::string::npos)) {
    std::cerr << "Error: command template references {input} placeholder but --input <file> was not provided\n";
    return 2;
  }

  std::string err;
  std::vector<replaydelta::core::RuleSpec> rules;
  if (rules_path.has_value()) {
    if (!replaydelta::core::LoadRulesFromFile(replaydelta::core::PathFromUtf8(*rules_path), rules, err, &diff_cfg.rules_sha256)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  // Scratch directory for {output} files when --out-dir is not set (RAII-cleaned on any exit).
  const bool base_to_file = baseline_cmd->find("{output}") != std::string::npos;
  const bool cand_to_file = candidate_cmd->find("{output}") != std::string::npos;
  const bool use_temp_scratch = !out_opts.out_dir && (base_to_file || cand_to_file);
  ScratchDirGuard scratch_guard(
      use_temp_scratch ? MakeUniqueScratchDir("replaydelta_run")
                       : replaydelta::core::PathFromUtf8(out_opts.out_dir.value_or("")),
      use_temp_scratch);

  std::optional<std::filesystem::path> input_fs_path;
  if (input_path.has_value()) {
    input_fs_path = replaydelta::core::PathFromUtf8(*input_path);
  }

  const auto base_output = scratch_guard.path() / "baseline_output.jsonl";
  const auto cand_output = scratch_guard.path() / "candidate_output.jsonl";
  std::vector<std::filesystem::path> outputs;
  if (base_to_file) outputs.push_back(base_output);
  if (cand_to_file) outputs.push_back(cand_output);
  if (!ValidateCommonOutputOptions(out_opts, err,
          {input_fs_path.value_or(std::filesystem::path{}), replaydelta::core::PathFromUtf8(rules_path.value_or(""))},
          std::move(outputs))) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  replaydelta::core::ExternalProcessResult base_proc;
  replaydelta::core::ExternalProcessResult cand_proc;
  replaydelta::core::TraceStream base_stream;
  replaydelta::core::TraceStream cand_stream;

  if (!ExecuteSideCommand("baseline", *baseline_cmd, input_fs_path, base_output, cwd, timeout_ms,
                          base_proc, base_stream, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  if (!ExecuteSideCommand("candidate", *candidate_cmd, input_fs_path, cand_output, cwd, timeout_ms,
                          cand_proc, cand_stream, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  replaydelta::core::DiffReport report;
  if (!replaydelta::core::DiffEngine::Compare(base_stream, cand_stream, diff_cfg, rules, report, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  report.mode = "run";
  report.baseline_command = base_proc.resolved_command;
  report.candidate_command = cand_proc.resolved_command;
  report.baseline_duration_ms = base_proc.duration_ms;
  report.candidate_duration_ms = cand_proc.duration_ms;
  if (input_path.has_value()) {
    report.metadata["input_path"] = *input_path;
  }

  if (!EmitReportArtifacts(report, out_opts, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  return report.exit_code;
}

} // namespace replaydelta::cli

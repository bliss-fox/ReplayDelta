#include "cmd_run.hpp"

#include "cli_platform.hpp"
#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <system_error>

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

bool execute_side(const std::string& side_name,
                  const std::string& cmd_template,
                  const std::optional<std::string>& input_path,
                  const std::filesystem::path& output_file_path,
                  const std::optional<std::filesystem::path>& cwd,
                  uint64_t timeout_ms,
                  replaydelta::core::ExternalProcessResult& out_proc,
                  replaydelta::core::TraceStream& out_stream,
                  std::string& error) {
  const bool uses_output_file = (cmd_template.find("{output}") != std::string::npos);

  replaydelta::core::ExternalProcessSpec spec;
  spec.command_template = cmd_template;
  spec.working_dir = cwd;
  spec.timeout_ms = timeout_ms;
  if (input_path.has_value()) {
    spec.placeholders["input"] = *input_path;
  }
  if (uses_output_file) {
    spec.placeholders["output"] = replaydelta::core::PathToUtf8(output_file_path);
    std::error_code ec;
    if (output_file_path.has_parent_path()) {
      std::filesystem::create_directories(output_file_path.parent_path(), ec);
    }
    std::filesystem::remove(output_file_path, ec);
  }

  out_proc = replaydelta::core::RunExternalCommand(spec);
  if (!out_proc.launched) {
    error = side_name + " command failed to launch (" + out_proc.resolved_command + "): " + out_proc.error_message;
    return false;
  }
  if (out_proc.timed_out) {
    error = side_name + " command timed out (" + out_proc.resolved_command + "): " + out_proc.error_message;
    return false;
  }
  if (out_proc.exit_code != 0) {
    error = side_name + " command exited with code " + std::to_string(out_proc.exit_code) +
            " (" + out_proc.resolved_command + ")" +
            (out_proc.stderr_text.empty() ? "" : (": " + out_proc.stderr_text));
    return false;
  }

  if (uses_output_file) {
    if (!replaydelta::core::LoadTraceFromFile(output_file_path, out_stream, error)) {
      error = side_name + " output trace load failed: " + error;
      return false;
    }
  } else {
    if (!replaydelta::core::LoadTraceFromString(out_proc.stdout_text, side_name + ":stdout", out_stream, error)) {
      error = side_name + " stdout trace parse failed: " + error;
      return false;
    }
  }
  return true;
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
    if (!replaydelta::core::LoadRulesFromFile(replaydelta::core::PathFromUtf8(*rules_path), rules, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  // Scratch directory for {output} files when --out-dir is not set.
  std::filesystem::path scratch_dir;
  bool remove_scratch = false;
  if (out_opts.out_dir.has_value()) {
    scratch_dir = replaydelta::core::PathFromUtf8(*out_opts.out_dir);
  } else {
    scratch_dir = MakeUniqueScratchDir("replaydelta_run");
    remove_scratch = true;
  }

  replaydelta::core::ExternalProcessResult base_proc;
  replaydelta::core::ExternalProcessResult cand_proc;
  replaydelta::core::TraceStream base_stream;
  replaydelta::core::TraceStream cand_stream;

  const bool base_ok = execute_side("baseline", *baseline_cmd, input_path,
                                    scratch_dir / "baseline_output.jsonl", cwd, timeout_ms,
                                    base_proc, base_stream, err);
  if (!base_ok) {
    if (remove_scratch) {
      std::error_code ec;
      std::filesystem::remove_all(scratch_dir, ec);
    }
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  const bool cand_ok = execute_side("candidate", *candidate_cmd, input_path,
                                    scratch_dir / "candidate_output.jsonl", cwd, timeout_ms,
                                    cand_proc, cand_stream, err);
  if (remove_scratch) {
    std::error_code ec;
    std::filesystem::remove_all(scratch_dir, ec);
  }
  if (!cand_ok) {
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

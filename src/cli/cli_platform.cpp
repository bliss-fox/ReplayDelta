#include "cli_platform.hpp"

#include "replaydelta/core/report/html_report.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>

namespace replaydelta::cli {

#ifdef _WIN32
void InitializeUtf8Console() {
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
}

std::vector<std::string> GetCommandLineArgsUtf8(int argc, char** argv) {
  (void)argc;
  (void)argv;
  std::vector<std::string> args;
  int wargc = 0;
  LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &wargc);
  if (argv_w == nullptr) {
    return args;
  }
  args.reserve(static_cast<size_t>(wargc > 0 ? wargc : 0));
  for (int i = 0; i < wargc; ++i) {
    auto utf8 = replaydelta::core::WideToUtf8(argv_w[i]);
    args.push_back(utf8.has_value() ? std::move(*utf8) : std::string{});
  }
  LocalFree(argv_w);
  return args;
}

#else

void InitializeUtf8Console() {}

std::vector<std::string> GetCommandLineArgsUtf8(int argc, char** argv) {
  std::vector<std::string> args;
  if (argc > 0 && argv != nullptr) {
    args.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
      args.emplace_back(argv[i] != nullptr ? argv[i] : "");
    }
  }
  return args;
}

#endif

std::vector<std::string> SplitCsv(std::string_view s) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos <= s.size()) {
    const size_t comma = s.find(',', pos);
    std::string_view item =
        (comma == std::string_view::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
    while (!item.empty() && item.front() == ' ') item.remove_prefix(1);
    while (!item.empty() && item.back() == ' ') item.remove_suffix(1);
    if (!item.empty()) {
      out.emplace_back(item);
    }
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }
  return out;
}

bool ParseKeyValue(std::string_view token, std::string& out_key, std::string& out_val) {
  const size_t eq = token.find('=');
  if (eq == std::string_view::npos || eq == 0 || eq + 1 >= token.size()) {
    return false;
  }
  out_key = std::string(token.substr(0, eq));
  out_val = std::string(token.substr(eq + 1));
  return true;
}

bool ParseU64(std::string_view s, uint64_t& out) {
  if (s.empty()) return false;
  uint64_t val = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
  out = val;
  return true;
}

std::filesystem::path MakeUniqueScratchDir(std::string_view prefix) {
  static std::atomic<uint64_t> counter{0};
  const uint64_t seq = ++counter;
  const auto stamp = static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
  const uint64_t pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
  const uint64_t pid = static_cast<uint64_t>(::getpid());
#endif
  const std::string name = std::string(prefix) + "_" + std::to_string(pid) + "_" +
                           std::to_string(stamp) + "_" + std::to_string(seq);
  const auto dir = std::filesystem::temp_directory_path() / replaydelta::core::PathFromUtf8(name);
  // ScratchDirGuard must only own a directory created by this invocation.
  if (!std::filesystem::create_directory(dir)) {
    throw std::filesystem::filesystem_error("Scratch directory already exists", dir,
                                            std::make_error_code(std::errc::file_exists));
  }
  return dir;
}

bool TryParseCommonDiffFlag(const std::vector<std::string>& args,
                            size_t& i,
                            replaydelta::core::DiffConfig& diff_cfg,
                            std::optional<std::string>& rules_path,
                            CommonOutputOptions& out_opts,
                            bool& ok,
                            std::string& error) {
  ok = true;
  const std::string& a = args[i];
  auto need_val = [&](const char* flag) -> const std::string* {
    if (i + 1 >= args.size()) {
      ok = false;
      error = std::string("Missing value for ") + flag;
      return nullptr;
    }
    return &args[++i];
  };

  if (a == "--key") {
    if (const auto* v = need_val("--key")) diff_cfg.key_field = *v;
    return true;
  }
  if (a == "--tol") {
    if (const auto* v = need_val("--tol")) diff_cfg.abs_tol = *v;
    return true;
  }
  if (a == "--rel-tol") {
    if (const auto* v = need_val("--rel-tol")) diff_cfg.rel_tol = *v;
    return true;
  }
  if (a == "--field-tol") {
    if (const auto* v = need_val("--field-tol")) {
      std::string k, val;
      if (!ParseKeyValue(*v, k, val)) {
        ok = false;
        error = "Expected --field-tol <field>=<value>, got: " + *v;
      } else {
        diff_cfg.field_abs_tols[k] = val;
      }
    }
    return true;
  }
  if (a == "--field-rel-tol") {
    if (const auto* v = need_val("--field-rel-tol")) {
      std::string k, val;
      if (!ParseKeyValue(*v, k, val)) {
        ok = false;
        error = "Expected --field-rel-tol <field>=<value>, got: " + *v;
      } else {
        diff_cfg.field_rel_tols[k] = val;
      }
    }
    return true;
  }
  if (a == "--ignore") {
    if (const auto* v = need_val("--ignore")) {
      for (auto& f : SplitCsv(*v)) diff_cfg.ignore_fields.push_back(std::move(f));
    }
    return true;
  }
  if (a == "--input-fields") {
    if (const auto* v = need_val("--input-fields")) {
      for (auto& f : SplitCsv(*v)) diff_cfg.input_fields.push_back(std::move(f));
    }
    return true;
  }
  if (a == "--rules") {
    if (const auto* v = need_val("--rules")) rules_path = *v;
    return true;
  }
  if (a == "--chunk-size") {
    if (const auto* v = need_val("--chunk-size")) {
      uint64_t n = 0;
      if (!ParseU64(*v, n)) {
        ok = false;
        error = "Invalid --chunk-size value: " + *v;
      } else {
        diff_cfg.chunk_size = static_cast<size_t>(n);
      }
    }
    return true;
  }
  if (a == "--require-end-marker") {
    diff_cfg.require_end_marker = true;
    return true;
  }
  if (a == "--out-dir") {
    if (const auto* v = need_val("--out-dir")) out_opts.out_dir = *v;
    return true;
  }
  if (a == "--html") {
    out_opts.emit_html = true;
    out_opts.html_requested = true;
    return true;
  }
  if (a == "--no-html") {
    out_opts.emit_html = false;
    out_opts.html_requested = false;
    return true;
  }
  if (a == "--html-out") {
    if (const auto* v = need_val("--html-out")) {
      out_opts.html_out = *v;
      out_opts.emit_html = true;
    }
    return true;
  }
  if (a == "--export-tracedesk") {
    if (const auto* v = need_val("--export-tracedesk")) out_opts.export_tracedesk_dir = *v;
    return true;
  }
  if (a == "--json") {
    out_opts.print_json = true;
    return true;
  }
  return false;
}

namespace {

// A planned file cannot also serve as a directory for another artifact.
bool file_paths_overlap(const std::filesystem::path& a, const std::filesystem::path& b) {
  auto left = a.begin();
  auto right = b.begin();
  for (; left != a.end() && right != b.end(); ++left, ++right) {
#ifdef _WIN32
    if (CompareStringOrdinal(left->c_str(), -1, right->c_str(), -1, TRUE) != CSTR_EQUAL) return false;
#else
    if (*left != *right) return false;
#endif
  }
  return true;
}

} // namespace

bool ValidateCommonOutputOptions(const CommonOutputOptions& opts,
                                 std::string& error,
                                 std::vector<std::filesystem::path> inputs,
                                 std::vector<std::filesystem::path> extra_outputs) {
  namespace fs = std::filesystem;
  using replaydelta::core::PathFromUtf8;
  using replaydelta::core::PathToUtf8;
  if (opts.html_requested && !opts.out_dir.has_value() && !opts.html_out.has_value()) {
    error = "--html requires --out-dir <dir> or --html-out <file.html>";
    return false;
  }
  if (opts.out_dir) {
    const auto dir = PathFromUtf8(*opts.out_dir);
    extra_outputs.push_back(dir / "report.json");
    if (opts.emit_html && !opts.html_out) extra_outputs.push_back(dir / "report.html");
  }
  if (opts.html_out) extra_outputs.push_back(PathFromUtf8(*opts.html_out));
  if (opts.export_tracedesk_dir) {
    const auto dir = PathFromUtf8(*opts.export_tracedesk_dir);
    extra_outputs.push_back(dir / "Genesis" / "runs.json");
    extra_outputs.push_back(dir / "ReplayDelta" / "report.json");
    extra_outputs.push_back(dir / "ReplayDelta" / "report.html");
  }
  if (extra_outputs.empty()) return true;

  // Normalize even as-yet uncreated destinations. For existing files, compare
  // filesystem identity too, since two different names can be hard links.
  const auto normalized = [](const fs::path& path) {
    return fs::weakly_canonical(fs::absolute(path));
  };
  for (auto& input : inputs) {
    if (!input.empty()) input = normalized(input);
  }
  const auto input_count = inputs.size();
  for (const auto& output : extra_outputs) {
    if (!output.has_filename() || output.filename() == "." || output.filename() == "..") {
      error = "Expected a file destination, got '" + PathToUtf8(output) + "'";
      return false;
    }
    const auto dest = normalized(output);
    const bool exists = fs::exists(dest);
    if (exists && fs::is_directory(dest)) {
      error = "Output path '" + PathToUtf8(output) + "' conflicts with an existing directory";
      return false;
    }
    if (!exists && fs::is_symlink(output)) {
      error = "Output path '" + PathToUtf8(output) + "' is a dangling symbolic link";
      return false;
    }
    // Check the nearest existing ancestor before any child can produce partial results.
    auto parent = dest.parent_path();
    while (parent.has_relative_path() && !fs::exists(parent) && !fs::is_symlink(parent)) {
      parent = parent.parent_path();
    }
    if (!fs::is_directory(parent)) {
      error = "Output path '" + PathToUtf8(output) + "' conflicts with non-directory '" + PathToUtf8(parent) + "'";
      return false;
    }
    for (size_t i = 0; i < inputs.size(); ++i) {
      const auto& other = inputs[i];
      if (other.empty()) continue;
      const bool conflict = exists && fs::exists(other)
          ? fs::equivalent(dest, other)
          : file_paths_overlap(dest, other) && !(i < input_count && fs::is_directory(other));
      if (conflict) {
        error = "Output path '" + PathToUtf8(output) + "' conflicts with " +
                (i < input_count ? "input" : "another output") + " '" + PathToUtf8(other) + "'";
        return false;
      }
    }
    inputs.push_back(dest);
  }
  return true;
}

bool ExecuteSideCommand(const std::string& side_name,
                        const std::string& cmd_template,
                        const std::optional<std::filesystem::path>& input_path,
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
    std::filesystem::path resolved_in = *input_path;
    if (cwd.has_value() || resolved_in.is_relative()) {
      std::error_code abs_ec;
      const auto abs_in = std::filesystem::absolute(resolved_in, abs_ec);
      if (abs_ec) {
        error = side_name + " failed resolving input path '" +
                replaydelta::core::PathToUtf8(resolved_in) + "': " + abs_ec.message();
        return false;
      }
      resolved_in = abs_in;
    }
    spec.placeholders["input"] = replaydelta::core::PathToUtf8(resolved_in);
  }

  std::filesystem::path resolved_out = output_file_path;
  if (uses_output_file) {
    if (cwd.has_value() || resolved_out.is_relative()) {
      std::error_code abs_ec;
      const auto abs_out = std::filesystem::absolute(resolved_out, abs_ec);
      if (abs_ec) {
        error = side_name + " failed resolving output path '" +
                replaydelta::core::PathToUtf8(resolved_out) + "': " + abs_ec.message();
        return false;
      }
      resolved_out = abs_out;
    }
    spec.placeholders["output"] = replaydelta::core::PathToUtf8(resolved_out);
    std::error_code ec;
    if (resolved_out.has_parent_path()) {
      std::filesystem::create_directories(resolved_out.parent_path(), ec);
      if (ec) {
        error = side_name + " failed creating output directory '" +
                replaydelta::core::PathToUtf8(resolved_out.parent_path()) + "': " + ec.message();
        return false;
      }
    }
    std::filesystem::remove(resolved_out, ec);
    if (ec) {
      error = side_name + " failed clearing previous output '" +
              replaydelta::core::PathToUtf8(resolved_out) + "': " + ec.message();
      return false;
    }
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
            " (" + out_proc.resolved_command + ")";
    if (!out_proc.stderr_text.empty()) {
      error += ": " + out_proc.stderr_text;
    } else if (!out_proc.error_message.empty()) {
      error += ": " + out_proc.error_message;
    }
    return false;
  }

  if (uses_output_file) {
    if (!replaydelta::core::LoadTraceFromFile(resolved_out, out_stream, error)) {
      error = side_name + " output trace load failed: " + error;
      return false;
    }
  } else {
    if (out_proc.stdout_truncated) {
      error = side_name + " stdout trace exceeded capture limit (" +
              std::to_string(spec.max_output_bytes) + " bytes)";
      return false;
    }
    if (!replaydelta::core::LoadTraceFromString(out_proc.stdout_text, side_name + ":stdout", out_stream, error)) {
      error = side_name + " stdout trace parse failed: " + error;
      return false;
    }
  }
  return true;
}

bool EmitReportArtifacts(const replaydelta::core::DiffReport& report,
                         const CommonOutputOptions& opts,
                         std::string& error) {
  std::vector<std::string> artifacts;

  if (opts.out_dir.has_value()) {
    const std::filesystem::path dir = replaydelta::core::PathFromUtf8(*opts.out_dir);
    const std::filesystem::path json_path = dir / "report.json";
    if (!replaydelta::core::WriteDiffReportJson(report, json_path, error)) {
      return false;
    }
    artifacts.push_back(replaydelta::core::PathToUtf8(json_path));

    if (opts.emit_html && !opts.html_out.has_value()) {
      const std::filesystem::path html_path = dir / "report.html";
      if (!replaydelta::core::HtmlReportGenerator::WriteToFile(report, html_path, error)) {
        return false;
      }
      artifacts.push_back(replaydelta::core::PathToUtf8(html_path));
    }
  }

  if (opts.html_out.has_value()) {
    const std::filesystem::path html_path = replaydelta::core::PathFromUtf8(*opts.html_out);
    if (!replaydelta::core::HtmlReportGenerator::WriteToFile(report, html_path, error)) {
      return false;
    }
    artifacts.push_back(replaydelta::core::PathToUtf8(html_path));
  }

  if (opts.export_tracedesk_dir.has_value()) {
    const std::filesystem::path td_dir = replaydelta::core::PathFromUtf8(*opts.export_tracedesk_dir);
    replaydelta::protocols::tracedesk::TraceDeskExportResult td_res;
    if (!replaydelta::protocols::tracedesk::TraceDeskExporter::Export(report, td_dir, td_res, error)) {
      return false;
    }
    artifacts.push_back(replaydelta::core::PathToUtf8(td_res.runs_json_path));
  }

  if (opts.print_json) {
    std::cout << replaydelta::core::DumpExactJson(replaydelta::core::DiffReportToJson(report), 2)
              << "\n";
  } else {
    std::cout << replaydelta::core::RenderTerminalSummary(report, artifacts);
  }
  return true;
}

} // namespace replaydelta::cli

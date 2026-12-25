#include "cli_platform.hpp"

#include "replaydelta/core/report/html_report.hpp"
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
namespace {

std::optional<std::string> wide_to_utf8(std::wstring_view wide) {
  if (wide.empty()) return std::string{};
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return std::nullopt;
  std::string out(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      out.data(), needed, nullptr, nullptr);
  if (written != needed) return std::nullopt;
  return out;
}

} // namespace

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
    auto utf8 = wide_to_utf8(argv_w[i]);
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
  return std::filesystem::temp_directory_path() / replaydelta::core::PathFromUtf8(name);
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
    return true;
  }
  if (a == "--no-html") {
    out_opts.emit_html = false;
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
    std::cout << replaydelta::core::DiffReportToJson(report).dump(2) << "\n";
  } else {
    std::cout << replaydelta::core::RenderTerminalSummary(report, artifacts);
  }
  return true;
}

} // namespace replaydelta::cli

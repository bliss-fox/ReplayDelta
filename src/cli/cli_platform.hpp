#pragma once

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::cli {

void InitializeUtf8Console();
std::vector<std::string> GetCommandLineArgsUtf8(int argc, char** argv);

std::vector<std::string> SplitCsv(std::string_view s);
bool ParseKeyValue(std::string_view token, std::string& out_key, std::string& out_val);
bool ParseU64(std::string_view s, uint64_t& out);
std::filesystem::path MakeUniqueScratchDir(std::string_view prefix);

struct CommonOutputOptions {
  std::optional<std::string> out_dir;
  std::optional<std::string> html_out;
  std::optional<std::string> export_tracedesk_dir;
  bool emit_html{true}; // Default ON when --out-dir is specified; --no-html disables.
  bool print_json{false};
};

// Shared parser for diff/rules/output flags used across diff, run, reduce, and genesis.
// Advances index `i` if the argument is recognized and returns true; sets `ok=false` on bad syntax.
bool TryParseCommonDiffFlag(const std::vector<std::string>& args,
                            size_t& i,
                            replaydelta::core::DiffConfig& diff_cfg,
                            std::optional<std::string>& rules_path,
                            CommonOutputOptions& out_opts,
                            bool& ok,
                            std::string& error);

// Loads optional rules file, writes report.json / report.html / TraceDesk export, and prints summary.
bool EmitReportArtifacts(const replaydelta::core::DiffReport& report,
                         const CommonOutputOptions& opts,
                         std::string& error);

} // namespace replaydelta::cli

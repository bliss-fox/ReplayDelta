#pragma once

#include "replaydelta/core/process/external_process.hpp"
#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace replaydelta::cli {

void InitializeUtf8Console();
std::vector<std::string> GetCommandLineArgsUtf8(int argc, char** argv);

std::vector<std::string> SplitCsv(std::string_view s);
bool ParseKeyValue(std::string_view token, std::string& out_key, std::string& out_val);
bool ParseU64(std::string_view s, uint64_t& out);
std::filesystem::path MakeUniqueScratchDir(std::string_view prefix);

class ScratchDirGuard {
public:
  explicit ScratchDirGuard(std::filesystem::path dir, bool remove_on_destroy = true)
      : dir_(std::move(dir)), remove_on_destroy_(remove_on_destroy) {}

  ~ScratchDirGuard() {
    if (remove_on_destroy_ && !dir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(dir_, ec);
    }
  }

  ScratchDirGuard(const ScratchDirGuard&) = delete;
  ScratchDirGuard& operator=(const ScratchDirGuard&) = delete;

  const std::filesystem::path& path() const noexcept { return dir_; }

private:
  std::filesystem::path dir_;
  bool remove_on_destroy_{true};
};

struct CommonOutputOptions {
  std::optional<std::string> out_dir;
  std::optional<std::string> html_out;
  std::optional<std::string> export_tracedesk_dir;
  bool emit_html{true};       // Default ON when --out-dir is specified; --no-html disables.
  bool html_requested{false}; // True when user explicitly passed --html.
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

// Preflight all destinations before starting a child or writing any artifact.
// Empty input paths represent optional arguments that were not supplied.
bool ValidateCommonOutputOptions(const CommonOutputOptions& opts,
                                 std::string& error,
                                 std::vector<std::filesystem::path> inputs = {},
                                 std::vector<std::filesystem::path> extra_outputs = {});

// Executes one external side command for `run`/`reduce`, absolutizing {input}/{output} paths
// when needed so --cwd works cleanly with relative paths, and loading the resulting trace.
bool ExecuteSideCommand(const std::string& side_name,
                        const std::string& cmd_template,
                        const std::optional<std::filesystem::path>& input_path,
                        const std::filesystem::path& output_file_path,
                        const std::optional<std::filesystem::path>& cwd,
                        uint64_t timeout_ms,
                        replaydelta::core::ExternalProcessResult& out_proc,
                        replaydelta::core::TraceStream& out_stream,
                        std::string& error);

// Writes report.json / report.html / TraceDesk export, and prints terminal or JSON summary.
bool EmitReportArtifacts(const replaydelta::core::DiffReport& report,
                         const CommonOutputOptions& opts,
                         std::string& error);

} // namespace replaydelta::cli

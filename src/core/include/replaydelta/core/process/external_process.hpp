#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::core {

struct ExternalProcessSpec {
  // Command template supporting placeholders like {input} and {output}.
  // Tokens are split respecting single and double quotes; placeholder values
  // are substituted inside each token without extra shell parsing.
  std::string command_template;
  std::map<std::string, std::string> placeholders;
  std::optional<std::filesystem::path> working_dir;
  uint64_t timeout_ms{30000}; // 0 => wait indefinitely.
  size_t max_output_bytes{64ULL * 1024ULL * 1024ULL}; // Per-stream capture cap (0 => unlimited).
};

struct ExternalProcessResult {
  bool launched{false};
  bool timed_out{false};
  bool stdout_truncated{false};
  bool stderr_truncated{false};
  int exit_code{-1};
  double duration_ms{0.0};
  std::string resolved_command;
  std::string stdout_text;
  std::string stderr_text;
  std::string error_message;
};

// Parses a command template into argv tokens and expands {key} placeholders.
bool ParseAndExpandCommandTemplate(std::string_view command_template,
                                   const std::map<std::string, std::string>& placeholders,
                                   std::vector<std::string>& out_argv,
                                   std::string& error);

// Executes an external program directly (Win32 CreateProcessW / POSIX fork+execvp),
// draining stdout/stderr asynchronously to prevent pipe deadlocks and enforcing timeout.
ExternalProcessResult RunExternalCommand(const ExternalProcessSpec& spec);

} // namespace replaydelta::core

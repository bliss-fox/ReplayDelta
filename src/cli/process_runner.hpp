#pragma once

#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::cli {

using replaydelta::core::PathFromUtf8;
using replaydelta::core::PathToUtf8;

struct ProcessRunResult {
  bool launched{false};
  int exit_code{-1};
  std::string error_message;
};

void InitializeUtf8Console();

std::vector<std::string> GetCommandLineArgsUtf8(int argc, char** argv);

std::optional<std::filesystem::path> CurrentExecutablePath(std::string& error);

#ifdef _WIN32
std::optional<std::wstring> Utf8ToWide(std::string_view utf8, std::string& error);
std::optional<std::string> WideToUtf8(std::wstring_view wide, std::string& error);
std::wstring QuoteWindowsArg(std::wstring_view arg);
std::wstring BuildWindowsCommandLine(const std::filesystem::path& exe_path,
                                     const std::vector<std::wstring>& args);
#endif

ProcessRunResult RunSelfSubprocess(const std::vector<std::string>& utf8_args);

} // namespace replaydelta::cli

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace replaydelta::core {

// Cross-platform UTF-8 <-> std::filesystem::path conversion.
// On Windows (including non-UTF-8 ACP like CP936/GBK), std::filesystem::path(std::string)
// and path::string() interpret narrow bytes using the ANSI code page rather than UTF-8.
// Using C++20 std::u8string guarantees UTF-8 fidelity across Windows, Linux, and macOS.
std::filesystem::path PathFromUtf8(std::string_view utf8);
std::string PathToUtf8(const std::filesystem::path& path);
std::string PathFilenameUtf8(const std::filesystem::path& path);

#ifdef _WIN32
std::optional<std::string> WideToUtf8(std::wstring_view wide);
#endif

std::string DetectCompilerVersion();

} // namespace replaydelta::core

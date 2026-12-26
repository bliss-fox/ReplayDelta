#include "replaydelta/core/util/utf8_path.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <limits>
#include <string>

namespace replaydelta::core {

std::filesystem::path PathFromUtf8(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  std::u8string u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
  return std::filesystem::path(u8);
}

std::string PathToUtf8(const std::filesystem::path& path) {
  const std::u8string u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string PathFilenameUtf8(const std::filesystem::path& path) {
  return PathToUtf8(path.filename());
}

#ifdef _WIN32
std::optional<std::string> WideToUtf8(std::wstring_view wide) {
  if (wide.empty()) {
    return std::string{};
  }
  if (wide.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    return std::nullopt;
  }
  std::string out(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      out.data(), needed, nullptr, nullptr);
  if (written != needed) {
    return std::nullopt;
  }
  return out;
}
#endif

std::string DetectCompilerVersion() {
#if defined(_MSC_VER)
  return "MSVC " + std::to_string(_MSC_VER);
#elif defined(__apple_build_version__)
  return "AppleClang " + std::to_string(__clang_major__) + "." +
         std::to_string(__clang_minor__) + "." + std::to_string(__clang_patchlevel__);
#elif defined(__clang__)
  return "Clang " + std::to_string(__clang_major__) + "." +
         std::to_string(__clang_minor__) + "." + std::to_string(__clang_patchlevel__);
#elif defined(__GNUC__)
  return "GCC " + std::to_string(__GNUC__) + "." +
         std::to_string(__GNUC_MINOR__) + "." + std::to_string(__GNUC_PATCHLEVEL__);
#else
  return "unknown";
#endif
}

} // namespace replaydelta::core

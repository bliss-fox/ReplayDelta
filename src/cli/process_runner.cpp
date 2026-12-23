#include "process_runner.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <limits>
#include <sstream>
#include <utility>

namespace replaydelta::cli {
namespace {

std::string format_win32_error(DWORD err_code) {
  LPWSTR buffer = nullptr;
  const DWORD flags =
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD len = FormatMessageW(
      flags, nullptr, err_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
  std::string message;
  if (len > 0 && buffer != nullptr) {
    std::wstring_view wmsg(buffer, len);
    while (!wmsg.empty() && (wmsg.back() == L'\r' || wmsg.back() == L'\n' || wmsg.back() == L' ')) {
      wmsg.remove_suffix(1);
    }
    std::string conv_err;
    auto utf8 = WideToUtf8(wmsg, conv_err);
    if (utf8.has_value()) {
      message = *utf8;
    }
    LocalFree(buffer);
  }
  if (message.empty()) {
    message = "Win32 error code " + std::to_string(err_code);
  } else {
    message += " (Win32 error " + std::to_string(err_code) + ")";
  }
  return message;
}

} // namespace

void InitializeUtf8Console() {
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
}

std::optional<std::wstring> Utf8ToWide(std::string_view utf8, std::string& error) {
  if (utf8.empty()) {
    return std::wstring{};
  }
  if (utf8.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    error = "UTF-8 string exceeds maximum Win32 conversion length";
    return std::nullopt;
  }
  const int src_len = static_cast<int>(utf8.size());
  const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), src_len, nullptr, 0);
  if (needed <= 0) {
    error = "Invalid UTF-8 sequence: " + format_win32_error(GetLastError());
    return std::nullopt;
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  const int written =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), src_len, out.data(), needed);
  if (written != needed) {
    error = "UTF-8 to UTF-16 conversion failed: " + format_win32_error(GetLastError());
    return std::nullopt;
  }
  return out;
}

std::optional<std::string> WideToUtf8(std::wstring_view wide, std::string& error) {
  if (wide.empty()) {
    return std::string{};
  }
  if (wide.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    error = "Wide string exceeds maximum Win32 conversion length";
    return std::nullopt;
  }
  const int src_len = static_cast<int>(wide.size());
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), src_len, nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    error = "Invalid UTF-16 sequence: " + format_win32_error(GetLastError());
    return std::nullopt;
  }
  std::string out(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), src_len, out.data(), needed, nullptr, nullptr);
  if (written != needed) {
    error = "UTF-16 to UTF-8 conversion failed: " + format_win32_error(GetLastError());
    return std::nullopt;
  }
  return out;
}

std::filesystem::path PathFromUtf8(std::string_view utf8) {
  std::string err;
  auto wide = Utf8ToWide(utf8, err);
  if (wide.has_value()) {
    return std::filesystem::path(*wide);
  }
  return std::filesystem::path(std::string(utf8));
}

std::string PathToUtf8(const std::filesystem::path& path) {
  std::string err;
  auto utf8 = WideToUtf8(path.wstring(), err);
  if (utf8.has_value()) {
    return *utf8;
  }
  return path.string();
}

std::vector<std::string> GetCommandLineArgsUtf8() {
  std::vector<std::string> args;
  int argc = 0;
  LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv_w == nullptr) {
    return args;
  }
  args.reserve(static_cast<size_t>(argc > 0 ? argc : 0));
  for (int i = 0; i < argc; ++i) {
    std::string err;
    auto utf8 = WideToUtf8(argv_w[i], err);
    args.push_back(utf8.has_value() ? std::move(*utf8) : std::string{});
  }
  LocalFree(argv_w);
  return args;
}

std::optional<std::filesystem::path> CurrentExecutablePath(std::string& error) {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    SetLastError(ERROR_SUCCESS);
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    const DWORD last_err = GetLastError();
    if (len == 0) {
      error = "GetModuleFileNameW failed: " + format_win32_error(last_err);
      return std::nullopt;
    }
    if (len < buf.size() && last_err != ERROR_INSUFFICIENT_BUFFER) {
      buf.resize(static_cast<size_t>(len));
      return std::filesystem::path(std::move(buf));
    }
    if (buf.size() >= 32768) {
      error = "Executable path exceeds 32768 wide characters";
      return std::nullopt;
    }
    buf.resize(buf.size() * 2, L'\0');
  }
}

std::wstring QuoteWindowsArg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }

  std::wstring out;
  out.reserve(arg.size() + 4);
  out.push_back(L'"');

  for (auto it = arg.begin();; ++it) {
    size_t num_backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++it;
      ++num_backslashes;
    }
    if (it == arg.end()) {
      out.append(num_backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      out.append(num_backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(num_backslashes, L'\\');
      out.push_back(*it);
    }
  }

  out.push_back(L'"');
  return out;
}

std::wstring BuildWindowsCommandLine(const std::filesystem::path& exe_path,
                                     const std::vector<std::wstring>& args) {
  std::wstring cmd = QuoteWindowsArg(exe_path.wstring());
  for (const auto& arg : args) {
    cmd.push_back(L' ');
    cmd += QuoteWindowsArg(arg);
  }
  return cmd;
}

ProcessRunResult RunSelfSubprocess(const std::vector<std::string>& utf8_args) {
  ProcessRunResult result;

  std::string err;
  const auto exe_path = CurrentExecutablePath(err);
  if (!exe_path.has_value()) {
    result.error_message = err;
    return result;
  }

  std::vector<std::wstring> wide_args;
  wide_args.reserve(utf8_args.size());
  for (const auto& arg : utf8_args) {
    auto w = Utf8ToWide(arg, err);
    if (!w.has_value()) {
      result.error_message = err;
      return result;
    }
    wide_args.push_back(std::move(*w));
  }

  std::wstring cmd_line = BuildWindowsCommandLine(*exe_path, wide_args);
  std::wstring exe_native = exe_path->wstring();

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};

  const BOOL ok = CreateProcessW(
      exe_native.c_str(),
      cmd_line.data(),
      nullptr,
      nullptr,
      TRUE,
      0,
      nullptr,
      nullptr,
      &si,
      &pi);
  if (!ok) {
    result.error_message = "CreateProcessW failed: " + format_win32_error(GetLastError());
    return result;
  }

  result.launched = true;

  const DWORD wait_rc = WaitForSingleObject(pi.hProcess, INFINITE);
  if (wait_rc != WAIT_OBJECT_0) {
    result.error_message = "WaitForSingleObject failed: " + format_win32_error(GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
  }

  DWORD raw_exit_code = 0;
  if (!GetExitCodeProcess(pi.hProcess, &raw_exit_code)) {
    result.error_message = "GetExitCodeProcess failed: " + format_win32_error(GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
  }

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  result.exit_code = static_cast<int>(raw_exit_code);
  return result;
}

} // namespace replaydelta::cli

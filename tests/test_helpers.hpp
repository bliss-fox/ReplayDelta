#pragma once

#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/model/types.hpp"
#include "replaydelta/core/pipeline/execution_stream.hpp"
#include "replaydelta/core/pipeline/runner_orchestrator.hpp"
#include "replaydelta/core/pipeline/trace_aligner.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"
#include "replaydelta/core/report/report_json_serializer.hpp"
#include "replaydelta/core/report/report_markdown_renderer.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/io/mcap/mcap_archive_reader.hpp"
#include "replaydelta/io/mcap/mcap_fixture_writer.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace replaydelta::tests {

class TempDir {
public:
  explicit TempDir(std::string_view prefix = "replaydelta_test_") {
    static std::atomic<uint64_t> counter{0};
    const uint64_t id = counter.fetch_add(1, std::memory_order_relaxed);
    const auto ticks = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string dir_name =
        std::string(prefix) + std::to_string(ticks) + "_" + std::to_string(id);
    path_ = std::filesystem::temp_directory_path() / dir_name;
    std::error_code ec;
    std::filesystem::create_directories(path_, ec);
    if (ec) {
      throw std::runtime_error("Failed to create temp directory: " + path_.string() +
                               " (" + ec.message() + ")");
    }
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;

  const std::filesystem::path& path() const noexcept { return path_; }

  std::filesystem::path child(std::string_view rel) const {
    return path_ / std::filesystem::path(rel);
  }

private:
  std::filesystem::path path_;
};

inline std::filesystem::path path_from_utf8(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  return std::filesystem::path(
      std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

inline std::string path_to_utf8(const std::filesystem::path& p) {
  const auto u8 = p.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline std::filesystem::path source_dir() {
#ifdef REPLAYDELTA_SOURCE_DIR
  return std::filesystem::path(REPLAYDELTA_SOURCE_DIR);
#else
  return std::filesystem::current_path();
#endif
}

inline std::filesystem::path case_path(std::string_view rel) {
  return source_dir() / "cases" / std::filesystem::path(rel);
}

inline std::filesystem::path cli_path() {
#ifdef REPLAYDELTA_CLI_PATH
  return std::filesystem::path(REPLAYDELTA_CLI_PATH);
#elif defined(_WIN32)
  return std::filesystem::path("replaydelta.exe");
#else
  return std::filesystem::path("./replaydelta");
#endif
}

inline std::string read_text_file(const std::filesystem::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  if (!ifs.is_open()) {
    throw std::runtime_error("Failed to open file for reading: " + p.string());
  }
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

inline void write_text_file(const std::filesystem::path& p, std::string_view content) {
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    throw std::runtime_error("Failed to open file for writing: " + p.string());
  }
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.flush();
  if (!ofs.good()) {
    throw std::runtime_error("Failed while writing file: " + p.string());
  }
}

inline nlohmann::json read_json_file(const std::filesystem::path& p) {
  return nlohmann::json::parse(read_text_file(p));
}

inline replaydelta::core::BuildMetadata make_test_build_info(std::string engine_id) {
  replaydelta::core::BuildMetadata meta;
  meta.git_commit = "test-commit";
  meta.compiler_ver = "test-compiler";
  meta.cpp_std = "C++20";
  meta.build_config = "test";
  meta.engine_id = std::move(engine_id);
  meta.rule_version = "price_time_fifo_v1";
  return meta;
}

inline std::unique_ptr<replaydelta::core::IOrderBookAdapter> make_adapter(
    const replaydelta::core::SideConfig& cfg) {
  if (cfg.engine_id == "liquibook_v2") {
    return std::make_unique<replaydelta::adapters::orderbook::LiquibookAdapter>(cfg.fault_profile);
  }
  if (cfg.engine_id == "reference_book") {
    return std::make_unique<replaydelta::adapters::orderbook::ReferenceBookAdapter>(
        cfg.fault_profile, cfg.rule_version, cfg.pro_rata_rounding_policy);
  }
  throw std::runtime_error("Unsupported engine_id in test helper: " + cfg.engine_id);
}

struct InProcessSideOutput {
  replaydelta::core::RunnerResult runner_result;
  replaydelta::core::ExecutionRecord read_back;
};

inline InProcessSideOutput run_side_in_process(
    const replaydelta::core::CaseManifest& manifest,
    replaydelta::core::RunSide side,
    const replaydelta::core::SideConfig& cfg,
    const std::filesystem::path& out_exec_path) {
  replaydelta::io::mcap::McapArchiveReader reader;
  auto adapter = make_adapter(cfg);
  replaydelta::core::ExecutionStreamWriter sink(out_exec_path);
  if (!sink.IsOpen()) {
    throw std::runtime_error("Failed to open execution stream: " + sink.LastError());
  }
  replaydelta::core::RunnerOrchestrator orchestrator;
  InProcessSideOutput out;
  out.runner_result = orchestrator.Run(
      manifest, side, cfg, make_test_build_info(cfg.engine_id), reader, *adapter, sink);
  if (out.runner_result.exit_code == 0) {
    std::string err;
    if (!replaydelta::core::ExecutionStreamReader::Read(out_exec_path, out.read_back, err)) {
      throw std::runtime_error("Failed to read back execution stream: " + err);
    }
  }
  return out;
}

struct CliRunResult {
  int exit_code{-1};
  std::string stdout_text;
  std::string stderr_text;
};

#ifdef _WIN32
inline std::wstring utf8_to_wide(std::string_view s) {
  if (s.empty()) {
    return {};
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (needed <= 0) {
    throw std::runtime_error("MultiByteToWideChar failed");
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(
      CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
  return out;
}

inline std::wstring quote_win32_arg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.push_back(L'"');
  for (auto it = arg.begin();; ++it) {
    size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++backslashes;
      ++it;
    }
    if (it == arg.end()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(*it);
    }
  }
  out.push_back(L'"');
  return out;
}

inline CliRunResult run_cli(const std::vector<std::string>& args) {
  TempDir io_tmp("replaydelta_cli_io_");
  const auto stdout_file = io_tmp.child("stdout.txt");
  const auto stderr_file = io_tmp.child("stderr.txt");

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = nullptr;
  sa.bInheritHandle = TRUE;

  HANDLE h_out = CreateFileW(
      stdout_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
      &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  HANDLE h_err = CreateFileW(
      stderr_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
      &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h_out == INVALID_HANDLE_VALUE || h_err == INVALID_HANDLE_VALUE) {
    if (h_out != INVALID_HANDLE_VALUE) {
      CloseHandle(h_out);
    }
    if (h_err != INVALID_HANDLE_VALUE) {
      CloseHandle(h_err);
    }
    throw std::runtime_error("Failed to create redirected stdout/stderr files for CLI");
  }

  const std::filesystem::path exe = cli_path();
  std::wstring cmdline = quote_win32_arg(exe.wstring());
  for (const auto& a : args) {
    cmdline.push_back(L' ');
    cmdline.append(quote_win32_arg(utf8_to_wide(a)));
  }

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = h_out;
  si.hStdError = h_err;

  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
  cmd_buf.push_back(L'\0');

  const BOOL ok = CreateProcessW(
      exe.c_str(),
      cmd_buf.data(),
      nullptr,
      nullptr,
      TRUE,
      CREATE_NO_WINDOW,
      nullptr,
      nullptr,
      &si,
      &pi);

  CloseHandle(h_out);
  CloseHandle(h_err);

  if (!ok) {
    throw std::runtime_error("CreateProcessW failed for " + exe.string() +
                             ", GetLastError=" + std::to_string(GetLastError()));
  }

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exit_code = 0;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  CliRunResult res;
  res.exit_code = static_cast<int>(exit_code);
  res.stdout_text = read_text_file(stdout_file);
  res.stderr_text = read_text_file(stderr_file);
  return res;
}
#else
inline CliRunResult run_cli(const std::vector<std::string>& args) {
  TempDir io_tmp("replaydelta_cli_io_");
  const auto stdout_file = io_tmp.child("stdout.txt");
  const auto stderr_file = io_tmp.child("stderr.txt");

  const int fd_out = ::open(stdout_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  const int fd_err = ::open(stderr_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd_out < 0 || fd_err < 0) {
    if (fd_out >= 0) ::close(fd_out);
    if (fd_err >= 0) ::close(fd_err);
    throw std::runtime_error("Failed to create redirected stdout/stderr files for CLI");
  }

  const std::filesystem::path exe = cli_path();
  std::vector<std::string> arg_storage;
  arg_storage.reserve(args.size() + 1);
  arg_storage.push_back(exe.string());
  for (const auto& a : args) {
    arg_storage.push_back(a);
  }
  std::vector<char*> argv;
  argv.reserve(arg_storage.size() + 1);
  for (auto& s : arg_storage) {
    argv.push_back(s.data());
  }
  argv.push_back(nullptr);

  const char* const exe_cstr = arg_storage[0].c_str();
  char* const* const argv_ptr = argv.data();

  std::fflush(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(fd_out);
    ::close(fd_err);
    throw std::runtime_error(std::string("fork failed for ") + exe.string() + ": " +
                             std::strerror(errno));
  }
  if (pid == 0) {
    if (fd_out != STDOUT_FILENO && ::dup2(fd_out, STDOUT_FILENO) < 0) {
      std::_Exit(126);
    }
    if (fd_err != STDERR_FILENO && ::dup2(fd_err, STDERR_FILENO) < 0) {
      std::_Exit(126);
    }
    if (fd_out != STDOUT_FILENO && fd_out != STDERR_FILENO) ::close(fd_out);
    if (fd_err != STDOUT_FILENO && fd_err != STDERR_FILENO) ::close(fd_err);
    ::execv(exe_cstr, argv_ptr);
    std::_Exit(127);
  }

  ::close(fd_out);
  ::close(fd_err);

  int status = 0;
  pid_t rc = -1;
  do {
    rc = ::waitpid(pid, &status, 0);
  } while (rc < 0 && errno == EINTR);
  if (rc < 0) {
    throw std::runtime_error(std::string("waitpid failed for ") + exe.string() + ": " +
                             std::strerror(errno));
  }

  CliRunResult res;
  if (WIFEXITED(status)) {
    res.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    res.exit_code = 128 + WTERMSIG(status);
  } else {
    res.exit_code = -1;
  }
  res.stdout_text = read_text_file(stdout_file);
  res.stderr_text = read_text_file(stderr_file);
  return res;
}
#endif

} // namespace replaydelta::tests

#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif
#endif

#include "replaydelta/core/process/external_process.hpp"

#include "replaydelta/core/util/utf8_path.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <functional>
#include <limits>
#include <thread>
#include <utility>

namespace replaydelta::core {

namespace {

std::string expand_placeholders(std::string_view token,
                                const std::map<std::string, std::string>& placeholders) {
  if (placeholders.empty() || token.find('{') == std::string_view::npos) {
    return std::string(token);
  }
  std::string out;
  out.reserve(token.size());
  size_t i = 0;
  while (i < token.size()) {
    if (token[i] == '{') {
      const size_t close = token.find('}', i + 1);
      if (close != std::string_view::npos) {
        const std::string key(token.substr(i + 1, close - i - 1));
        auto it = placeholders.find(key);
        if (it != placeholders.end()) {
          out.append(it->second);
          i = close + 1;
          continue;
        }
      }
    }
    out.push_back(token[i]);
    ++i;
  }
  return out;
}

std::string format_resolved_argv(const std::vector<std::string>& argv) {
  std::string out;
  for (size_t i = 0; i < argv.size(); ++i) {
    if (i > 0) out.push_back(' ');
    const bool need_quotes = argv[i].empty() || argv[i].find_first_of(" \t\"") != std::string::npos;
    if (need_quotes) {
      out.push_back('"');
      for (char ch : argv[i]) {
        if (ch == '"') out += "\\\"";
        else out.push_back(ch);
      }
      out.push_back('"');
    } else {
      out += argv[i];
    }
  }
  return out;
}

#ifdef _WIN32

std::optional<std::wstring> utf8_to_wide(std::string_view utf8, std::string& error) {
  if (utf8.empty()) return std::wstring{};
  if (utf8.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    error = "UTF-8 string exceeds Win32 conversion limit";
    return std::nullopt;
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) {
    error = "Invalid UTF-8 string (Win32 error " + std::to_string(GetLastError()) + ")";
    return std::nullopt;
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  if (written != needed) {
    error = "UTF-8 to UTF-16 conversion failed (Win32 error " + std::to_string(GetLastError()) + ")";
    return std::nullopt;
  }
  return out;
}

std::string format_win32_error(DWORD err_code) {
  LPWSTR buffer = nullptr;
  const DWORD flags =
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD len = FormatMessageW(
      flags, nullptr, err_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
  std::string msg;
  if (len > 0 && buffer != nullptr) {
    std::wstring_view wv(buffer, len);
    while (!wv.empty() && (wv.back() == L'\r' || wv.back() == L'\n' || wv.back() == L' ')) {
      wv.remove_suffix(1);
    }
    if (auto u8 = WideToUtf8(wv); u8.has_value()) {
      msg = *u8;
    }
    LocalFree(buffer);
  }
  if (msg.empty()) {
    return "Win32 error " + std::to_string(err_code);
  }
  return msg + " (Win32 error " + std::to_string(err_code) + ")";
}

std::wstring quote_windows_arg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.reserve(arg.size() + 4);
  out.push_back(L'"');
  for (auto it = arg.begin();; ++it) {
    size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++it;
      ++backslashes;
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

void drain_win32_pipe(HANDLE h, std::string& out, size_t max_bytes, bool& truncated) {
  char buf[4096];
  DWORD bytes_read = 0;
  while (ReadFile(h, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
    const size_t n = static_cast<size_t>(bytes_read);
    if (max_bytes == 0) {
      out.append(buf, n);
    } else if (out.size() < max_bytes) {
      const size_t keep = std::min(n, max_bytes - out.size());
      out.append(buf, keep);
      if (keep < n) {
        truncated = true;
      }
    } else {
      truncated = true;
    }
  }
}

#else

int move_fd_above_stderr(int fd) noexcept {
  if (fd < 0 || fd > STDERR_FILENO) {
    return fd;
  }
  const int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
  if (moved >= 0) {
    ::close(fd);
    return moved;
  }
  return fd;
}

void drain_posix_fd(int fd, std::string& out, size_t max_bytes, bool& truncated) {
  char buf[4096];
  for (;;) {
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
      const size_t un = static_cast<size_t>(n);
      if (max_bytes == 0) {
        out.append(buf, un);
      } else if (out.size() < max_bytes) {
        const size_t keep = std::min(un, max_bytes - out.size());
        out.append(buf, keep);
        if (keep < un) {
          truncated = true;
        }
      } else {
        truncated = true;
      }
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }
}

#endif

} // namespace

bool ParseAndExpandCommandTemplate(std::string_view command_template,
                                   const std::map<std::string, std::string>& placeholders,
                                   std::vector<std::string>& out_argv,
                                   std::string& error) {
  out_argv.clear();
  std::string current;
  bool in_token = false;
  char quote_char = '\0';

  for (size_t i = 0; i < command_template.size(); ++i) {
    const char ch = command_template[i];
    if (quote_char != '\0') {
      if (quote_char == '"' && ch == '\\') {
        // Windows CommandLineToArgvW-compatible backslash rule inside "...":
        // Backslashes are literal UNLESS immediately followed by '"', so UNC paths
        // like "\\server\share\tool.exe" stay intact while \" escapes a quote.
        size_t bs = 0;
        while (i + bs < command_template.size() && command_template[i + bs] == '\\') {
          ++bs;
        }
        if (i + bs < command_template.size() && command_template[i + bs] == '"') {
          current.append(bs / 2, '\\');
          if ((bs % 2) == 1) {
            current.push_back('"');
          } else {
            quote_char = '\0';
          }
          i += bs;
        } else {
          current.append(bs, '\\');
          i += (bs - 1);
        }
      } else if (ch == quote_char) {
        quote_char = '\0';
      } else {
        current.push_back(ch);
      }
      continue;
    }

    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
      if (in_token) {
        out_argv.push_back(expand_placeholders(current, placeholders));
        current.clear();
        in_token = false;
      }
      continue;
    }

    if (ch == '"' || ch == '\'') {
      quote_char = ch;
      in_token = true;
      continue;
    }

    current.push_back(ch);
    in_token = true;
  }

  if (quote_char != '\0') {
    error = "Unterminated quote in command template: " + std::string(command_template);
    return false;
  }
  if (in_token) {
    out_argv.push_back(expand_placeholders(current, placeholders));
  }
  if (out_argv.empty() || out_argv[0].empty()) {
    error = "Command template is empty";
    return false;
  }
  for (const auto& a : out_argv) {
    if (a.find('\0') != std::string::npos) {
      error = "Command argument contains embedded NUL byte";
      return false;
    }
  }
  return true;
}

ExternalProcessResult RunExternalCommand(const ExternalProcessSpec& spec) {
  ExternalProcessResult result;
  std::vector<std::string> argv;
  if (!ParseAndExpandCommandTemplate(spec.command_template, spec.placeholders, argv, result.error_message)) {
    return result;
  }
  result.resolved_command = format_resolved_argv(argv);

  const auto t0 = std::chrono::steady_clock::now();

#ifdef _WIN32
  std::wstring cmd_line;
  for (size_t i = 0; i < argv.size(); ++i) {
    auto w = utf8_to_wide(argv[i], result.error_message);
    if (!w.has_value()) {
      return result;
    }
    if (i > 0) cmd_line.push_back(L' ');
    cmd_line += quote_windows_arg(*w);
  }

  std::wstring cwd_w;
  const wchar_t* cwd_ptr = nullptr;
  if (spec.working_dir.has_value()) {
    cwd_w = spec.working_dir->wstring();
    cwd_ptr = cwd_w.c_str();
  }

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE out_read = nullptr;
  HANDLE out_write = nullptr;
  HANDLE err_read = nullptr;
  HANDLE err_write = nullptr;

  if (!CreatePipe(&out_read, &out_write, &sa, 0) ||
      !SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0)) {
    result.error_message = "CreatePipe(stdout) failed: " + format_win32_error(GetLastError());
    if (out_read) CloseHandle(out_read);
    if (out_write) CloseHandle(out_write);
    return result;
  }
  if (!CreatePipe(&err_read, &err_write, &sa, 0) ||
      !SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0)) {
    result.error_message = "CreatePipe(stderr) failed: " + format_win32_error(GetLastError());
    CloseHandle(out_read);
    CloseHandle(out_write);
    if (err_read) CloseHandle(err_read);
    if (err_write) CloseHandle(err_write);
    return result;
  }

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_write;
  si.hStdError = err_write;

  // Create a Job Object with KILL_ON_JOB_CLOSE so timeouts terminate grandchildren too.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
      CloseHandle(job);
      job = nullptr;
    }
  }

  PROCESS_INFORMATION pi{};
  const DWORD creation_flags = (job != nullptr) ? CREATE_SUSPENDED : 0;
  const BOOL ok = CreateProcessW(
      nullptr,
      cmd_line.data(),
      nullptr,
      nullptr,
      TRUE,
      creation_flags,
      nullptr,
      cwd_ptr,
      &si,
      &pi);

  // Close parent's copies of child write handles immediately so readers see EOF on child exit.
  CloseHandle(out_write);
  CloseHandle(err_write);

  if (!ok) {
    result.error_message = "CreateProcessW failed: " + format_win32_error(GetLastError());
    if (job != nullptr) CloseHandle(job);
    CloseHandle(out_read);
    CloseHandle(err_read);
    return result;
  }

  bool in_job = false;
  if (job != nullptr) {
    if (AssignProcessToJobObject(job, pi.hProcess)) {
      in_job = true;
    } else {
      CloseHandle(job);
      job = nullptr;
    }
    ResumeThread(pi.hThread);
  }

  result.launched = true;

  std::thread t_out(drain_win32_pipe, out_read, std::ref(result.stdout_text),
                    spec.max_output_bytes, std::ref(result.stdout_truncated));
  std::thread t_err(drain_win32_pipe, err_read, std::ref(result.stderr_text),
                    spec.max_output_bytes, std::ref(result.stderr_truncated));

  const DWORD wait_ms =
      (spec.timeout_ms == 0)
          ? INFINITE
          : static_cast<DWORD>(std::min<uint64_t>(spec.timeout_ms, std::numeric_limits<DWORD>::max() - 1));
  const DWORD wait_rc = WaitForSingleObject(pi.hProcess, wait_ms);
  bool wait_ok = false;
  if (wait_rc == WAIT_OBJECT_0) {
    wait_ok = true;
  } else if (wait_rc == WAIT_TIMEOUT) {
    result.timed_out = true;
    result.error_message = "Process timed out after " + std::to_string(spec.timeout_ms) + " ms";
    if (in_job && job != nullptr) {
      TerminateJobObject(job, 137);
    } else {
      TerminateProcess(pi.hProcess, 137);
    }
    WaitForSingleObject(pi.hProcess, 5000);
  } else {
    result.error_message = "WaitForSingleObject failed: " + format_win32_error(GetLastError());
    if (in_job && job != nullptr) {
      TerminateJobObject(job, 137);
    } else {
      TerminateProcess(pi.hProcess, 137);
    }
    WaitForSingleObject(pi.hProcess, 5000);
  }

  DWORD raw_exit = 137;
  if (result.timed_out) {
    result.exit_code = 137;
  } else if (!wait_ok) {
    result.exit_code = -1;
  } else if (GetExitCodeProcess(pi.hProcess, &raw_exit)) {
    result.exit_code = static_cast<int>(raw_exit);
  } else {
    result.exit_code = -1;
  }

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (job != nullptr) {
    CloseHandle(job);
  }

  t_out.join();
  t_err.join();
  CloseHandle(out_read);
  CloseHandle(err_read);

#else // POSIX

  struct PosixExecError {
    int stage; // 1 = chdir, 2 = execvp
    int err_no;
  };

  int out_pipe[2]{-1, -1};
  int err_pipe[2]{-1, -1};
  int exec_pipe[2]{-1, -1};
  if (::pipe(out_pipe) != 0) {
    result.error_message = std::string("pipe(stdout) failed: ") + std::strerror(errno);
    return result;
  }
  if (::pipe(err_pipe) != 0) {
    result.error_message = std::string("pipe(stderr) failed: ") + std::strerror(errno);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    return result;
  }
  if (::pipe(exec_pipe) != 0) {
    result.error_message = std::string("pipe(exec) failed: ") + std::strerror(errno);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[0]);
    ::close(err_pipe[1]);
    return result;
  }
  (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(exec_pipe[0], F_SETFD, FD_CLOEXEC);
  (void)::fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC);

  std::vector<char*> c_argv;
  c_argv.reserve(argv.size() + 1);
  for (auto& s : argv) {
    c_argv.push_back(s.data());
  }
  c_argv.push_back(nullptr);

  std::string cwd_utf8;
  if (spec.working_dir.has_value()) {
    cwd_utf8 = PathToUtf8(*spec.working_dir);
  }

  std::fflush(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) {
    result.error_message = std::string("fork failed: ") + std::strerror(errno);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[0]);
    ::close(err_pipe[1]);
    ::close(exec_pipe[0]);
    ::close(exec_pipe[1]);
    return result;
  }

  if (pid == 0) {
    (void)::setpgid(0, 0);
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    ::close(exec_pipe[0]);

    // Move write ends above STDERR_FILENO so dup2/close cannot alias or clobber target FDs.
    int out_wr = move_fd_above_stderr(out_pipe[1]);
    int err_wr = move_fd_above_stderr(err_pipe[1]);
    int exec_wr = move_fd_above_stderr(exec_pipe[1]);

    if (out_wr != STDOUT_FILENO) {
      while (::dup2(out_wr, STDOUT_FILENO) < 0 && errno == EINTR) {}
      ::close(out_wr);
    } else {
      (void)::fcntl(STDOUT_FILENO, F_SETFD, 0);
    }
    if (err_wr != STDERR_FILENO) {
      while (::dup2(err_wr, STDERR_FILENO) < 0 && errno == EINTR) {}
      ::close(err_wr);
    } else {
      (void)::fcntl(STDERR_FILENO, F_SETFD, 0);
    }

    if (!cwd_utf8.empty()) {
      if (::chdir(cwd_utf8.c_str()) != 0) {
        const PosixExecError pe{1, errno};
        const ssize_t ignored = ::write(exec_wr, &pe, sizeof(pe));
        (void)ignored;
        std::_Exit(126);
      }
    }
    ::execvp(c_argv[0], c_argv.data());
    const PosixExecError pe{2, errno};
    const ssize_t ignored = ::write(exec_wr, &pe, sizeof(pe));
    (void)ignored;
    std::_Exit(127);
  }

  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  ::close(exec_pipe[1]);

  // Wait for exec_pipe EOF (exec succeeded) or PosixExecError payload (chdir/execvp failed).
  PosixExecError exec_err{0, 0};
  ssize_t exec_bytes = 0;
  do {
    exec_bytes = ::read(exec_pipe[0], &exec_err, sizeof(exec_err));
  } while (exec_bytes < 0 && errno == EINTR);
  ::close(exec_pipe[0]);

  if (exec_bytes > 0) {
    int reap_status = 0;
    while (::waitpid(pid, &reap_status, 0) < 0 && errno == EINTR) {}
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    result.launched = false;
    result.exit_code = -1;
    result.error_message = std::string(exec_err.stage == 1 ? "chdir failed: " : "execvp failed: ") +
                           std::strerror(exec_err.err_no);
    result.duration_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return result;
  }

  result.launched = true;

  std::thread t_out(drain_posix_fd, out_pipe[0], std::ref(result.stdout_text),
                    spec.max_output_bytes, std::ref(result.stdout_truncated));
  std::thread t_err(drain_posix_fd, err_pipe[0], std::ref(result.stderr_text),
                    spec.max_output_bytes, std::ref(result.stderr_truncated));

  int status = 0;
  bool wait_ok = false;
  if (spec.timeout_ms == 0) {
    pid_t rc = -1;
    do {
      rc = ::waitpid(pid, &status, 0);
    } while (rc < 0 && errno == EINTR);
    if (rc == pid) {
      wait_ok = true;
    } else {
      result.error_message = std::string("waitpid failed: ") + std::strerror(errno);
    }
  } else {
    // Clamp timeout to 1 year to avoid signed int64_t overflow UB in steady_clock addition.
    constexpr uint64_t kMaxTimeoutMs = 365ULL * 24ULL * 3600ULL * 1000ULL;
    const uint64_t clamped_ms = std::min<uint64_t>(spec.timeout_ms, kMaxTimeoutMs);
    const auto deadline = t0 + std::chrono::milliseconds(static_cast<int64_t>(clamped_ms));
    for (;;) {
      const pid_t rc = ::waitpid(pid, &status, WNOHANG);
      if (rc == pid) {
        wait_ok = true;
        break;
      }
      if (rc < 0 && errno != EINTR) {
        result.error_message = std::string("waitpid failed: ") + std::strerror(errno);
        break;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        result.timed_out = true;
        result.error_message = "Process timed out after " + std::to_string(spec.timeout_ms) + " ms";
        // Kill entire child process group (and direct pid as fallback).
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        do {
        } while (::waitpid(pid, &status, 0) < 0 && errno == EINTR);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  if (result.timed_out) {
    result.exit_code = 137;
  } else if (!wait_ok) {
    result.exit_code = -1;
  } else if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = 128 + WTERMSIG(status);
  } else {
    result.exit_code = -1;
  }

  t_out.join();
  t_err.join();
  ::close(out_pipe[0]);
  ::close(err_pipe[0]);
#endif

  result.duration_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return result;
}

} // namespace replaydelta::core

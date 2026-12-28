#include "cli_platform.hpp"
#include "cmd_diff.hpp"
#include "cmd_export.hpp"
#include "cmd_genesis.hpp"
#include "cmd_orderbook.hpp"
#include "cmd_reduce.hpp"
#include "cmd_run.hpp"
#include "cmd_verify.hpp"

#include <exception>
#include <iostream>
#include <string>
#include <vector>

#ifndef REPLAYDELTA_VERSION
#define REPLAYDELTA_VERSION "0.10.0"
#endif

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

namespace {

void print_version() {
  std::string commit = REPLAYDELTA_GIT_COMMIT;
  if (commit.size() > 12) {
    commit = commit.substr(0, 12);
  }
  std::cout << "ReplayDelta " << REPLAYDELTA_VERSION << " (" << commit << ")\n";
}

void print_usage() {
  std::cout << "ReplayDelta v" << REPLAYDELTA_VERSION << " — Deterministic Replay & Differential Verification\n\n"
            << "Usage: replaydelta <command> [options]\n\n"
            << "Commands:\n"
            << "  verify            Evaluate evidence against a receiver-owned plan (optional baseline)\n"
            << "  diff              Compare two JSONL/JSON trace files with tolerances & declarative rules\n"
            << "  run               Execute baseline & candidate commands and compare their outputs\n"
            << "  reduce            Minimize a failing trace into a directly runnable reproduction file\n"
            << "  orderbook         Built-in OrderBook/MCAP diff and SQLite WAL recovery verification\n"
            << "  genesis           Compare two Genesis world_release revisions with causal isolation\n"
            << "  export-tracedesk  Export an rd.report.v2 comparison to TraceDesk\n\n"
            << "Global Flags:\n"
            << "  -V, --version     Show version and build commit\n"
            << "  -h, --help        Show this help message (use '<command> --help' for details)\n\n"
            << "Exit Codes:\n"
            << "  verify: 0 candidate passes, 11 fails, 12 unknown or changed, 2 error\n"
            << "  0   MATCH           Comparable outputs match within tolerances; 0 rule violations\n"
            << "  10  DIFF            Comparable outputs diverge beyond tolerances; 0 rule violations\n"
            << "  11  RULE_VIOLATION  One or both sides violated an invariant or declarative rule\n"
            << "  12  NOT_COMPARABLE  Inputs differ, parameters confounded, truncated, or unreadable\n"
            << "  2   ERROR           Invalid arguments, IO error, or command execution failure\n";
}

} // namespace

int main(int argc, char** argv) {
  try {
    replaydelta::cli::InitializeUtf8Console();
    const std::vector<std::string> args = replaydelta::cli::GetCommandLineArgsUtf8(argc, argv);

    if (args.size() < 2) {
      print_usage();
      return 2;
    }

    const std::string& cmd = args[1];
    if (cmd == "--version" || cmd == "-V") {
      print_version();
      return 0;
    }
    if (cmd == "--help" || cmd == "-h") {
      print_usage();
      return 0;
    }

    if (cmd == "verify") {
      return replaydelta::cli::HandleVerifyCommand(args);
    }
    if (cmd == "diff") {
      return replaydelta::cli::HandleDiffCommand(args);
    }
    if (cmd == "run") {
      return replaydelta::cli::HandleRunCommand(args);
    }
    if (cmd == "reduce") {
      return replaydelta::cli::HandleReduceCommand(args);
    }
    if (cmd == "orderbook") {
      return replaydelta::cli::HandleOrderBookCommand(args);
    }
    if (cmd == "genesis") {
      return replaydelta::cli::HandleGenesisCommand(args);
    }
    if (cmd == "export-tracedesk") {
      return replaydelta::cli::HandleExportTraceDeskCommand(args);
    }

    std::cerr << "Error: Unknown command '" << cmd << "'. Run 'replaydelta --help' for usage.\n";
    return 2;
  } catch (const std::exception& ex) {
    std::cerr << "Fatal error: " << ex.what() << "\n";
    return 2;
  } catch (...) {
    std::cerr << "Fatal unknown error\n";
    return 2;
  }
}

#include "cmd_orderbook.hpp"

#include "cli_platform.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#ifndef REPLAYDELTA_HAS_ORDERBOOK
#define REPLAYDELTA_HAS_ORDERBOOK 1
#endif
#ifndef REPLAYDELTA_HAS_RECOVERY
#define REPLAYDELTA_HAS_RECOVERY 1
#endif

#if REPLAYDELTA_HAS_ORDERBOOK
#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#endif
#if REPLAYDELTA_HAS_RECOVERY
#include "replaydelta/recovery/recovery_suite.hpp"
#endif

#include <iostream>

namespace replaydelta::cli {

namespace {

void print_orderbook_usage() {
  std::cout << "Usage:\n"
            << "  replaydelta orderbook compare --case <case.json> [--out-dir <dir>] [--html|--no-html] [--export-tracedesk <dir>] [--json]\n"
            << "  replaydelta orderbook recover --out-dir <dir> [--html|--no-html] [--export-tracedesk <dir>] [--json]\n";
}

} // namespace

int HandleOrderBookCommand(const std::vector<std::string>& args) {
  if (args.size() < 3 || args[2] == "--help" || args[2] == "-h") {
    print_orderbook_usage();
    return args.size() < 3 ? 2 : 0;
  }

  const std::string& sub = args[2];
  std::optional<std::string> case_path;
  CommonOutputOptions out_opts;

  for (size_t i = 3; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_orderbook_usage();
      return 0;
    }
    auto need_val = [&](const char* flag) -> const std::string* {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for " << flag << "\n";
        return nullptr;
      }
      return &args[++i];
    };
    if (args[i] == "--case") {
      const auto* v = need_val("--case");
      if (!v) return 2;
      case_path = *v;
    } else if (args[i] == "--out-dir") {
      const auto* v = need_val("--out-dir");
      if (!v) return 2;
      out_opts.out_dir = *v;
    } else if (args[i] == "--html") {
      out_opts.emit_html = true;
      out_opts.html_requested = true;
    } else if (args[i] == "--no-html") {
      out_opts.emit_html = false;
      out_opts.html_requested = false;
    } else if (args[i] == "--html-out") {
      const auto* v = need_val("--html-out");
      if (!v) return 2;
      out_opts.html_out = *v;
      out_opts.emit_html = true;
    } else if (args[i] == "--export-tracedesk") {
      const auto* v = need_val("--export-tracedesk");
      if (!v) return 2;
      out_opts.export_tracedesk_dir = *v;
    } else if (args[i] == "--json") {
      out_opts.print_json = true;
    } else {
      std::cerr << "Error: Unknown option for orderbook " << sub << ": " << args[i] << "\n";
      return 2;
    }
  }

  std::string err;
  const auto case_file = replaydelta::core::PathFromUtf8(case_path.value_or(""));
  std::vector<std::filesystem::path> inputs{case_file};
#if REPLAYDELTA_HAS_ORDERBOOK
  // Only inspect the manifest for preflight when files will actually be written.
  if (sub == "compare" && case_path && (out_opts.out_dir || out_opts.html_out || out_opts.export_tracedesk_dir)) {
    replaydelta::adapters::orderbook::CaseManifest manifest;
    if (!replaydelta::adapters::orderbook::load_case_manifest(case_file, manifest, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
    inputs.push_back(manifest.resolved_input_path);
  }
#endif
  std::vector<std::filesystem::path> outputs;
#if REPLAYDELTA_HAS_RECOVERY
  if (sub == "recover" && out_opts.out_dir) {
    const auto dir = replaydelta::core::PathFromUtf8(*out_opts.out_dir);
    // SQLite can use a rollback journal while switching each new database to WAL.
    for (const auto* name : {"hundred_before.db", "hundred_before.db-shm", "hundred_before.db-wal", "hundred_before.db-journal",
                             "hundred_after.db", "hundred_after.db-shm", "hundred_after.db-wal", "hundred_after.db-journal",
                             "recovered_committed.mcap", "recovery_report.json"}) {
      outputs.push_back(dir / name);
    }
  }
#endif
  if (!ValidateCommonOutputOptions(out_opts, err, std::move(inputs), std::move(outputs))) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
#if !REPLAYDELTA_HAS_ORDERBOOK
  if (sub != "compare" && sub != "recover") {
    std::cerr << "Error: Unknown orderbook subcommand: " << sub << "\n";
    print_orderbook_usage();
    return 2;
  }
  std::cerr << "Error: OrderBook support disabled in this build; rebuild with -DREPLAYDELTA_ENABLE_ORDERBOOK=ON\n";
  return 2;
#else
  replaydelta::core::DiffReport report;

  if (sub == "compare") {
    if (!case_path.has_value()) {
      std::cerr << "Error: orderbook compare requires --case <case.json>\n";
      return 2;
    }
    if (!replaydelta::adapters::orderbook::CompareOrderBookCase(case_file, report, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  } else if (sub == "recover") {
#if !REPLAYDELTA_HAS_RECOVERY
    std::cerr << "Error: Recovery support disabled in this build; rebuild with -DREPLAYDELTA_ENABLE_RECOVERY=ON\n";
    return 2;
#else
    if (!out_opts.out_dir.has_value()) {
      std::cerr << "Error: orderbook recover requires --out-dir <dir>\n";
      return 2;
    }
    replaydelta::recovery::RecoverySuiteSummary suite;
    if (!replaydelta::recovery::RunOrderBookRecoverySuite(
            replaydelta::core::PathFromUtf8(*out_opts.out_dir), suite, report, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
#endif
  } else {
    std::cerr << "Error: Unknown orderbook subcommand: " << sub << "\n";
    print_orderbook_usage();
    return 2;
  }

  if (!EmitReportArtifacts(report, out_opts, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  return report.exit_code;
#endif
}

} // namespace replaydelta::cli

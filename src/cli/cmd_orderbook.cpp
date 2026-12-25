#include "cmd_orderbook.hpp"

#include "cli_platform.hpp"
#include "replaydelta/adapters/orderbook/orderbook_runner.hpp"
#include "replaydelta/core/util/utf8_path.hpp"
#include "replaydelta/recovery/recovery_suite.hpp"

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
    } else if (args[i] == "--no-html") {
      out_opts.emit_html = false;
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
  replaydelta::core::DiffReport report;

  if (sub == "compare") {
    if (!case_path.has_value()) {
      std::cerr << "Error: orderbook compare requires --case <case.json>\n";
      return 2;
    }
    if (!replaydelta::adapters::orderbook::CompareOrderBookCase(
            replaydelta::core::PathFromUtf8(*case_path), report, err)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  } else if (sub == "recover") {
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
}

} // namespace replaydelta::cli

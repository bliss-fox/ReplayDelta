#include "cmd_genesis.hpp"

#include "cli_platform.hpp"
#include "replaydelta/adapters/genesis/genesis_plugin.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <iostream>

namespace replaydelta::cli {

namespace {

void print_genesis_usage() {
  std::cout << "Usage: replaydelta genesis --world <world.json> --baseline-rev <n> --candidate-rev <m> [options]\n\n"
            << "Options:\n"
            << "  --world <world.json>          Genesis world_release JSON file (required)\n"
            << "  --candidate-world <file.json> Separate candidate world JSON (defaults to --world)\n"
            << "  --baseline-rev <n>            Baseline revision number (default: 1)\n"
            << "  --candidate-rev <m>           Candidate revision number (default: 2)\n"
            << "  --vary <p1,p2,...>            Declared varied parameter selector(s) (repeatable)\n"
            << "  (plus diff/rule/output options: --key, --tol, --rel-tol, --field-tol, --ignore,\n"
            << "   --rules, --chunk-size, --out-dir, --html, --no-html, --export-tracedesk, --json)\n";
}

} // namespace

int HandleGenesisCommand(const std::vector<std::string>& args) {
  replaydelta::adapters::genesis::GenesisCompareOptions opts;
  std::optional<std::string> rules_path;
  CommonOutputOptions out_opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--help" || args[i] == "-h") {
      print_genesis_usage();
      return 0;
    }
    auto need_val = [&](const char* flag) -> const std::string* {
      if (i + 1 >= args.size()) {
        std::cerr << "Error: Missing value for " << flag << "\n";
        return nullptr;
      }
      return &args[++i];
    };
    if (args[i] == "--world") {
      const auto* v = need_val("--world");
      if (!v) return 2;
      opts.baseline_world_json = replaydelta::core::PathFromUtf8(*v);
      continue;
    }
    if (args[i] == "--candidate-world") {
      const auto* v = need_val("--candidate-world");
      if (!v) return 2;
      opts.candidate_world_json = replaydelta::core::PathFromUtf8(*v);
      continue;
    }
    if (args[i] == "--baseline-rev") {
      const auto* v = need_val("--baseline-rev");
      if (!v) return 2;
      if (!ParseU64(*v, opts.baseline_revision)) {
        std::cerr << "Error: invalid --baseline-rev\n";
        return 2;
      }
      continue;
    }
    if (args[i] == "--candidate-rev") {
      const auto* v = need_val("--candidate-rev");
      if (!v) return 2;
      if (!ParseU64(*v, opts.candidate_revision)) {
        std::cerr << "Error: invalid --candidate-rev\n";
        return 2;
      }
      continue;
    }
    if (args[i] == "--vary") {
      const auto* v = need_val("--vary");
      if (!v) return 2;
      for (auto& item : SplitCsv(*v)) {
        opts.vary_params.push_back(std::move(item));
      }
      continue;
    }
    bool ok = true;
    std::string err;
    if (TryParseCommonDiffFlag(args, i, opts.diff_config, rules_path, out_opts, ok, err)) {
      if (!ok) {
        std::cerr << "Error: " << err << "\n";
        return 2;
      }
      continue;
    }
    std::cerr << "Error: Unknown option for genesis: " << args[i] << "\n";
    return 2;
  }

  if (opts.baseline_world_json.empty()) {
    std::cerr << "Error: genesis requires --world <world.json>\n";
    print_genesis_usage();
    return 2;
  }

  std::string err;
  if (!ValidateCommonOutputOptions(out_opts, err,
          {opts.baseline_world_json, opts.candidate_world_json, replaydelta::core::PathFromUtf8(rules_path.value_or(""))})) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  if (rules_path.has_value()) {
    if (!replaydelta::core::LoadRulesFromFile(
            replaydelta::core::PathFromUtf8(*rules_path), opts.extra_rules, err, &opts.diff_config.rules_sha256)) {
      std::cerr << "Error: " << err << "\n";
      return 2;
    }
  }

  replaydelta::core::DiffReport report;
  if (!replaydelta::adapters::genesis::GenesisPlugin::CompareWorldRevisions(opts, report, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }

  if (!EmitReportArtifacts(report, out_opts, err)) {
    std::cerr << "Error: " << err << "\n";
    return 2;
  }
  return report.exit_code;
}

} // namespace replaydelta::cli

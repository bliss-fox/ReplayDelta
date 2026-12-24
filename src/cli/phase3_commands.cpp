#include "phase3_commands.hpp"
#include "process_runner.hpp"

#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"
#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace replaydelta::cli {
namespace {

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::protocols::tracedesk;

bool ensure_dir(const std::filesystem::path& dir, std::string& error) {
  if (dir.empty()) return true;
  std::error_code ec;
  if (std::filesystem::exists(dir, ec)) {
    if (!std::filesystem::is_directory(dir, ec)) {
      error = "Output path exists and is not a directory: " + PathToUtf8(dir);
      return false;
    }
    return true;
  }
  if (!std::filesystem::create_directories(dir, ec) && ec) {
    error = "Failed to create directory: " + ec.message();
    return false;
  }
  return true;
}

bool write_text(const std::filesystem::path& path, const std::string& text, std::string& error) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open file for writing: " + PathToUtf8(path);
    return false;
  }
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  ofs.flush();
  if (!ofs.good()) {
    error = "Failed writing file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

} // namespace

int handle_genesis_audit(const std::vector<std::string>& args) {
  std::optional<std::string> case_arg;
  std::optional<std::string> out_dir_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta genesis-audit --case <genesis_case.json> --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown genesis-audit argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!case_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing --case or --out-dir for genesis-audit\n";
    return 2;
  }

  GenesisAuditCase audit_case;
  GenesisTrace baseline;
  GenesisTrace candidate;
  std::string err;

  if (!GenesisTraceAuditor::LoadCase(PathFromUtf8(*case_arg), audit_case, err)) {
    std::cerr << "genesis-audit LoadCase failed: " << err << "\n";
    return 2;
  }
  if (!GenesisTraceAuditor::LoadTraceJsonl(audit_case.resolved_baseline_path, baseline, err)) {
    std::cerr << "genesis-audit LoadTraceJsonl(baseline) failed: " << err << "\n";
    return 2;
  }
  if (!GenesisTraceAuditor::LoadTraceJsonl(audit_case.resolved_candidate_path, candidate, err)) {
    std::cerr << "genesis-audit LoadTraceJsonl(candidate) failed: " << err << "\n";
    return 2;
  }

  GenesisAuditReport report;
  if (!GenesisTraceAuditor::AuditJointControlExperiment(audit_case, baseline, candidate, report, err)) {
    std::cerr << "genesis-audit preflight failed: " << err << "\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  const std::string json_text = GenesisTraceAuditor::SerializeReportJson(report, 2);
  const std::string md_text = GenesisTraceAuditor::RenderReportMarkdown(report);
  if (!write_text(out_dir / "genesis_report.json", json_text, err) ||
      !write_text(out_dir / "genesis_report.md", md_text, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta genesis-audit] case=" << report.case_id
            << " verdict=" << to_string(report.verdict)
            << " level=" << to_string(report.effective_qualification_level)
            << " exit=" << report.exit_code << "\n";
  return report.exit_code;
}

int handle_bundle_pack(const std::vector<std::string>& args) {
  std::optional<std::string> case_arg;
  std::optional<std::string> report_arg;
  std::optional<std::string> policy_arg;
  std::optional<std::string> level_arg;
  std::optional<std::string> cond_arg;
  std::optional<std::string> out_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--report" && i + 1 < args.size()) {
      report_arg = args[++i];
    } else if (args[i] == "--policy-id" && i + 1 < args.size()) {
      policy_arg = args[++i];
    } else if (args[i] == "--level" && i + 1 < args.size()) {
      level_arg = args[++i];
    } else if (args[i] == "--conditions" && i + 1 < args.size()) {
      cond_arg = args[++i];
    } else if (args[i] == "--out" && i + 1 < args.size()) {
      out_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta bundle-pack --case <case.json> --report <report.json> "
                   "--policy-id <id> --level <LevelA|LevelB|LevelC> [--conditions <cond.json>] --out <bundle.json>\n";
      return 0;
    } else {
      std::cerr << "Unknown bundle-pack argument: " << args[i] << "\n";
      return 2;
    }
  }

  if (!case_arg.has_value() || !report_arg.has_value() ||
      !policy_arg.has_value() || !level_arg.has_value() || !out_arg.has_value()) {
    std::cerr << "Missing required arguments for bundle-pack\n";
    return 2;
  }

  const auto parsed_lvl = parse_qualification_level(*level_arg);
  if (!parsed_lvl.has_value()) {
    std::cerr << "Invalid --level value: " << *level_arg << "\n";
    return 2;
  }

  ConditionSnapshot cond;
  std::string err;
  if (cond_arg.has_value()) {
    if (!EvidenceBundleManager::LoadConditionsJson(PathFromUtf8(*cond_arg), cond, err)) {
      std::cerr << "Failed loading --conditions: " << err << "\n";
      return 2;
    }
  }

  EvidenceBundle bundle;
  if (!EvidenceBundleManager::PackFromFiles(
          PathFromUtf8(*case_arg),
          PathFromUtf8(*report_arg),
          *policy_arg,
          std::string(to_string(*parsed_lvl)),
          cond,
          bundle,
          err)) {
    std::cerr << "bundle-pack failed: " << err << "\n";
    return 2;
  }

  if (!EvidenceBundleManager::SaveBundle(bundle, PathFromUtf8(*out_arg), err)) {
    std::cerr << "bundle-pack save failed: " << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta bundle-pack] case=" << bundle.source_case_id
            << " policy=" << bundle.compare_policy_id
            << " signoff=" << to_string(bundle.human_signoff.status) << "\n";
  return 0;
}

int handle_bundle_verify(const std::vector<std::string>& args) {
  std::optional<std::string> bundle_arg;
  std::optional<std::string> case_arg;
  std::optional<std::string> report_arg;
  std::optional<std::string> new_cond_arg;
  std::optional<std::string> out_dir_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--bundle" && i + 1 < args.size()) {
      bundle_arg = args[++i];
    } else if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--report" && i + 1 < args.size()) {
      report_arg = args[++i];
    } else if (args[i] == "--new-conditions" && i + 1 < args.size()) {
      new_cond_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta bundle-verify --bundle <bundle.json> [--case <case.json>] "
                   "[--report <report.json>] [--new-conditions <cond.json>] [--out-dir <dir>]\n";
      return 0;
    } else {
      std::cerr << "Unknown bundle-verify argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!bundle_arg.has_value()) {
    std::cerr << "Missing --bundle for bundle-verify\n";
    return 2;
  }

  EvidenceBundle bundle;
  std::string err;
  if (!EvidenceBundleManager::LoadBundle(PathFromUtf8(*bundle_arg), bundle, err)) {
    std::cerr << "bundle-verify LoadBundle failed: " << err << "\n";
    return 2;
  }

  std::optional<std::filesystem::path> case_p;
  if (case_arg.has_value()) case_p = PathFromUtf8(*case_arg);
  std::optional<std::filesystem::path> report_p;
  if (report_arg.has_value()) report_p = PathFromUtf8(*report_arg);
  std::optional<ConditionSnapshot> new_cond;
  if (new_cond_arg.has_value()) {
    ConditionSnapshot c;
    if (!EvidenceBundleManager::LoadConditionsJson(PathFromUtf8(*new_cond_arg), c, err)) {
      std::cerr << "bundle-verify LoadConditionsJson failed: " << err << "\n";
      return 2;
    }
    new_cond = std::move(c);
  }

  const BundleVerificationResult res =
      EvidenceBundleManager::Verify(bundle, case_p, report_p, new_cond);

  if (out_dir_arg.has_value()) {
    const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
    if (!ensure_dir(out_dir, err)) {
      std::cerr << err << "\n";
      return 2;
    }
    if (!write_text(
            out_dir / "bundle_verify_report.json",
            EvidenceBundleManager::SerializeVerifyReportJson(bundle, res, 2),
            err) ||
        !write_text(
            out_dir / "bundle_verify_report.md",
            EvidenceBundleManager::RenderVerifyReportMarkdown(bundle, res),
            err)) {
      std::cerr << err << "\n";
      return 2;
    }
  }

  std::cout << "[ReplayDelta bundle-verify] status=" << to_string(res.status)
            << " exit=" << res.exit_code << "\n";
  return res.exit_code;
}

} // namespace replaydelta::cli

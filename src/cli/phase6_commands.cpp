#include "phase6_commands.hpp"
#include "process_runner.hpp"

#include "replaydelta/adapters/genesis/control_timing_auditor.hpp"
#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"
#include "replaydelta/adapters/genesis/genesis_world_importer.hpp"
#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace replaydelta::cli {
namespace {

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::protocols::tracedesk;

bool parse_u64_strict(std::string_view s, uint64_t& out) {
  if (s.empty()) return false;
  uint64_t v = 0;
  const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
  out = v;
  return true;
}

std::vector<std::string> split_csv(std::string_view text) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= text.size()) {
    const size_t comma = text.find(',', start);
    const std::string_view piece =
        (comma == std::string_view::npos) ? text.substr(start) : text.substr(start, comma - start);
    if (!piece.empty()) {
      out.emplace_back(piece);
    }
    if (comma == std::string_view::npos) break;
    start = comma + 1;
  }
  return out;
}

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

int handle_timing_audit(const std::vector<std::string>& args) {
  std::optional<std::string> case_arg;
  std::optional<std::string> out_dir_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta timing-audit --case <timing_case.json> --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown timing-audit argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!case_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing --case or --out-dir for timing-audit\n";
    return 2;
  }

  TimingAuditCase audit_case;
  TimingTrace baseline;
  TimingTrace candidate;
  std::string err;

  if (!ControlTimingAuditor::LoadCase(PathFromUtf8(*case_arg), audit_case, err)) {
    std::cerr << "timing-audit LoadCase failed: " << err << "\n";
    return 2;
  }
  if (!ControlTimingAuditor::LoadTraceJsonl(audit_case.resolved_baseline_path, baseline, err)) {
    std::cerr << "timing-audit baseline LoadTraceJsonl failed: " << err << "\n";
    return 2;
  }
  if (!ControlTimingAuditor::LoadTraceJsonl(audit_case.resolved_candidate_path, candidate, err)) {
    std::cerr << "timing-audit candidate LoadTraceJsonl failed: " << err << "\n";
    return 2;
  }

  TimingAuditReport report;
  if (!ControlTimingAuditor::Audit(audit_case, baseline, candidate, report, err)) {
    std::cerr << "timing-audit PreflightError: " << err << "\n";
    return report.exit_code;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  if (!write_text(out_dir / "timing_report.json",
                  ControlTimingAuditor::SerializeReportJson(report, 2), err) ||
      !write_text(out_dir / "timing_report.md",
                  ControlTimingAuditor::RenderReportMarkdown(report), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta timing-audit] case=" << report.case_id
            << " verdict=" << to_string(report.verdict)
            << " matcher_key=" << report.matcher_key
            << " exit=" << report.exit_code << "\n";
  return report.exit_code;
}

int handle_genesis_pipeline(const std::vector<std::string>& args) {
  std::optional<std::string> world_arg;
  std::optional<std::string> base_world_arg;
  std::optional<std::string> cand_world_arg;
  std::optional<std::string> out_dir_arg;
  GenesisWorldImportOptions imp_opts;
  std::string policy_id = "policy.genesis.world.v1";
  TraceDeskExportOptions td_opts;
  bool do_export_case = false;

  std::optional<std::string> advise_author;
  std::optional<std::string> advise_summary;
  std::string advise_next_check;
  std::string advise_ts = "1970-01-01T00:00:00Z";

  std::optional<std::string> signoff_signer_kind;
  std::optional<std::string> signoff_signer_id;
  std::optional<std::string> signoff_decision;
  std::string signoff_note;
  std::string signoff_ts = "1970-01-01T00:00:00Z";
  bool allow_nonclean_signoff = false;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--world" && i + 1 < args.size()) {
      world_arg = args[++i];
    } else if (args[i] == "--baseline-world" && i + 1 < args.size()) {
      base_world_arg = args[++i];
    } else if (args[i] == "--candidate-world" && i + 1 < args.size()) {
      cand_world_arg = args[++i];
    } else if (args[i] == "--baseline-rev" && i + 1 < args.size()) {
      if (!parse_u64_strict(args[++i], imp_opts.baseline_revision) || imp_opts.baseline_revision == 0) {
        std::cerr << "Invalid --baseline-rev value\n";
        return 2;
      }
    } else if (args[i] == "--candidate-rev" && i + 1 < args.size()) {
      if (!parse_u64_strict(args[++i], imp_opts.candidate_revision) || imp_opts.candidate_revision == 0) {
        std::cerr << "Invalid --candidate-rev value\n";
        return 2;
      }
    } else if (args[i] == "--pinned" && i + 1 < args.size()) {
      imp_opts.pinned_parameters = split_csv(args[++i]);
    } else if (args[i] == "--expected-varied" && i + 1 < args.size()) {
      imp_opts.expected_varied_parameter = args[++i];
    } else if (args[i] == "--case-id" && i + 1 < args.size()) {
      imp_opts.case_id = args[++i];
    } else if (args[i] == "--level" && i + 1 < args.size()) {
      const auto ql = parse_qualification_level(args[++i]);
      if (!ql.has_value()) {
        std::cerr << "Invalid --level value\n";
        return 2;
      }
      imp_opts.requested_level = *ql;
    } else if (args[i] == "--include-snapshots") {
      imp_opts.include_snapshots = true;
    } else if (args[i] == "--allow-synthetic-checkpoint-slice") {
      imp_opts.allow_synthetic_checkpoint_slice = true;
    } else if (args[i] == "--allow-nonclean-signoff") {
      allow_nonclean_signoff = true;
    } else if (args[i] == "--checkpoint-ref" && i + 1 < args.size()) {
      imp_opts.checkpoint_ref = args[++i];
    } else if (args[i] == "--checkpoint-time-us" && i + 1 < args.size()) {
      uint64_t t_cp = 0;
      if (!parse_u64_strict(args[++i], t_cp)) {
        std::cerr << "Invalid --checkpoint-time-us value\n";
        return 2;
      }
      imp_opts.checkpoint_time_us = t_cp;
    } else if (args[i] == "--policy-id" && i + 1 < args.size()) {
      policy_id = args[++i];
    } else if (args[i] == "--round-id" && i + 1 < args.size()) {
      td_opts.round_id = args[++i];
    } else if (args[i] == "--run-id" && i + 1 < args.size()) {
      td_opts.run_id = args[++i];
    } else if (args[i] == "--review-id" && i + 1 < args.size()) {
      td_opts.review_id = args[++i];
    } else if (args[i] == "--matcher-key" && i + 1 < args.size()) {
      td_opts.matcher_key = args[++i];
    } else if (args[i] == "--advise-author" && i + 1 < args.size()) {
      advise_author = args[++i];
    } else if (args[i] == "--advise-summary" && i + 1 < args.size()) {
      advise_summary = args[++i];
    } else if (args[i] == "--advise-next-check" && i + 1 < args.size()) {
      advise_next_check = args[++i];
    } else if (args[i] == "--advise-timestamp" && i + 1 < args.size()) {
      advise_ts = args[++i];
    } else if (args[i] == "--signoff-signer-kind" && i + 1 < args.size()) {
      signoff_signer_kind = args[++i];
    } else if (args[i] == "--signoff-signer-id" && i + 1 < args.size()) {
      signoff_signer_id = args[++i];
    } else if (args[i] == "--signoff-decision" && i + 1 < args.size()) {
      signoff_decision = args[++i];
    } else if (args[i] == "--signoff-note" && i + 1 < args.size()) {
      signoff_note = args[++i];
    } else if (args[i] == "--signoff-timestamp" && i + 1 < args.size()) {
      signoff_ts = args[++i];
    } else if (args[i] == "--export-case") {
      do_export_case = true;
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta genesis-pipeline (--world <run.json> | --baseline-world <a.json> --candidate-world <b.json>)\n"
                << "         [--baseline-rev <N>=1] [--candidate-rev <N>=2] [--pinned <k1,k2,...>]\n"
                << "         [--expected-varied <param>] [--level <LevelA|LevelB|LevelC>]\n"
                << "         [--include-snapshots] [--checkpoint-ref <id>] [--checkpoint-time-us <T>]\n"
                << "         [--policy-id <id>] [--matcher-key <command|command+step>] [--export-case]\n"
                << "         [--advise-author <id> --advise-summary <text>]\n"
                << "         [--signoff-signer-kind <human_engineer> --signoff-signer-id <id> --signoff-decision <Approved|Rejected>]\n"
                << "         --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown genesis-pipeline argument: " << args[i] << "\n";
      return 2;
    }
  }

  if (!out_dir_arg.has_value()) {
    std::cerr << "Missing --out-dir for genesis-pipeline\n";
    return 2;
  }

  std::filesystem::path base_path;
  std::filesystem::path cand_path;
  if (world_arg.has_value()) {
    if (base_world_arg.has_value() || cand_world_arg.has_value()) {
      std::cerr << "Specify either --world OR (--baseline-world and --candidate-world), not both\n";
      return 2;
    }
    base_path = PathFromUtf8(*world_arg);
    cand_path = base_path;
  } else if (base_world_arg.has_value() && cand_world_arg.has_value()) {
    base_path = PathFromUtf8(*base_world_arg);
    cand_path = PathFromUtf8(*cand_world_arg);
  } else {
    std::cerr << "Missing --world or (--baseline-world and --candidate-world)\n";
    return 2;
  }

  if (advise_author.has_value() != advise_summary.has_value()) {
    std::cerr << "Both --advise-author and --advise-summary must be provided together\n";
    return 2;
  }
  const bool any_signoff =
      signoff_signer_kind.has_value() || signoff_signer_id.has_value() || signoff_decision.has_value();
  if (any_signoff &&
      (!signoff_signer_kind.has_value() || !signoff_signer_id.has_value() ||
       !signoff_decision.has_value())) {
    std::cerr << "Signoff requires --signoff-signer-kind, --signoff-signer-id, and --signoff-decision\n";
    return 2;
  }

  const std::filesystem::path root_dir = PathFromUtf8(*out_dir_arg);
  const std::filesystem::path case_dir = root_dir / "case";
  const std::filesystem::path audit_dir = root_dir / "audit";
  const std::filesystem::path td_dir = root_dir / "tracedesk";
  const std::filesystem::path bundle_path = root_dir / "bundle.json";
  const std::filesystem::path pkg_dir = root_dir / "case_package";

  std::string err;
  if (!ensure_dir(root_dir, err) || !ensure_dir(audit_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  // Stage 1: genesis-import
  GenesisWorldImportResult imp_res;
  if (!GenesisWorldImporter::ImportWorldRunPair(base_path, cand_path, imp_opts, case_dir, imp_res, err)) {
    std::cerr << "genesis-pipeline import failed: " << err << "\n";
    return 2;
  }

  // Stage 2: genesis-audit
  GenesisAuditCase audit_case;
  GenesisTrace b_trace;
  GenesisTrace c_trace;
  if (!GenesisTraceAuditor::LoadCase(imp_res.case_json_path, audit_case, err) ||
      !GenesisTraceAuditor::LoadTraceJsonl(audit_case.resolved_baseline_path, b_trace, err) ||
      !GenesisTraceAuditor::LoadTraceJsonl(audit_case.resolved_candidate_path, c_trace, err)) {
    std::cerr << "genesis-pipeline load failed: " << err << "\n";
    return 2;
  }

  GenesisAuditReport audit_report;
  if (!GenesisTraceAuditor::AuditJointControlExperiment(
          audit_case, b_trace, c_trace, audit_report, err)) {
    std::cerr << "genesis-pipeline audit PreflightError: " << err << "\n";
    return audit_report.exit_code;
  }

  const std::filesystem::path report_json_path = audit_dir / "genesis_report.json";
  const std::filesystem::path report_md_path = audit_dir / "genesis_report.md";
  if (!write_text(report_json_path, GenesisTraceAuditor::SerializeReportJson(audit_report, 2), err) ||
      !write_text(report_md_path, GenesisTraceAuditor::RenderReportMarkdown(audit_report), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  // Stage 3: bundle-pack (+ optional advise & human signoff)
  ConditionSnapshot cond;
  cond.initial_state =
      (b_trace.header.initial_state_id == c_trace.header.initial_state_id)
          ? b_trace.header.initial_state_id
          : ("B:" + b_trace.header.initial_state_id + "|C:" + c_trace.header.initial_state_id);
  cond.rule_version = "genesis.4d.v1";
  cond.read_order = "step_pos";
  if (audit_report.metric_comparisons.empty()) {
    cond.physical_tolerance = "none_declared";
  } else {
    std::ostringstream tol_ss;
    for (size_t i = 0; i < audit_report.metric_comparisons.size(); ++i) {
      if (i > 0) tol_ss << ";";
      const auto& mc = audit_report.metric_comparisons[i];
      tol_ss << mc.metric_name << ":" << mc.genesis_tolerance_abs << mc.unit;
    }
    cond.physical_tolerance = tol_ss.str();
  }
  cond.baseline_build_id = audit_report.baseline_build_id;
  cond.candidate_build_id = audit_report.candidate_build_id;

  EvidenceBundle bundle;
  if (!EvidenceBundleManager::PackFromFiles(
          imp_res.case_json_path, report_json_path, policy_id,
          std::string(to_string(audit_report.effective_qualification_level)),
          cond, bundle, err)) {
    std::cerr << "genesis-pipeline bundle-pack failed: " << err << "\n";
    return 2;
  }

  if (advise_author.has_value()) {
    if (!EvidenceBundleManager::AttachAiAdvisoryHypothesis(
            bundle, *advise_author, *advise_summary, advise_next_check, advise_ts, err)) {
      std::cerr << "genesis-pipeline advise failed: " << err << "\n";
      return 2;
    }
  }

  if (any_signoff) {
    const auto dec = parse_signoff_status(*signoff_decision);
    if (!dec.has_value() || *dec == SignoffStatus::PendingHumanSignoff) {
      std::cerr << "Invalid --signoff-decision: " << *signoff_decision << "\n";
      return 2;
    }
    if (*dec == SignoffStatus::Approved &&
        audit_report.verdict != GenesisAuditVerdict::CleanComparable &&
        !allow_nonclean_signoff) {
      std::cerr << "genesis-pipeline signoff rejected: refusing Approved signoff on non-CleanComparable "
                   "audit verdict '" << to_string(audit_report.verdict)
                << "' (exit=" << audit_report.exit_code
                << "); pass --allow-nonclean-signoff to override explicitly\n";
      return 2;
    }
    BundleVerificationResult sign_vr;
    if (!EvidenceBundleManager::RecordHumanSignoff(
            bundle, *signoff_signer_kind, *signoff_signer_id, *dec,
            signoff_note, signoff_ts, std::nullopt, err, &sign_vr)) {
      std::cerr << "genesis-pipeline signoff rejected: " << err << "\n";
      if (sign_vr.status == BundleValidityStatus::TamperedEvidence ||
          sign_vr.status == BundleValidityStatus::StaleInvalidatedForNewCondition) {
        return sign_vr.exit_code;
      }
      return 2;
    }
  }

  if (!EvidenceBundleManager::SaveBundle(bundle, bundle_path, err)) {
    std::cerr << "genesis-pipeline SaveBundle failed: " << err << "\n";
    return 2;
  }

  // Stage 4: tracedesk-export
  TraceDeskExportResult td_res;
  if (!TraceDeskExporter::ExportReviewContract(
          bundle, imp_res.case_json_path, report_json_path, td_dir, td_opts, td_res, err)) {
    std::cerr << "genesis-pipeline tracedesk-export failed: " << err << "\n";
    return td_res.verification.status == BundleValidityStatus::TamperedEvidence
               ? td_res.verification.exit_code
               : 2;
  }

  // Stage 5 (optional): export-case
  std::optional<CasePackageResult> pkg_res;
  if (do_export_case) {
    CasePackageResult pr;
    if (!TraceDeskExporter::ExportStandaloneCasePackage(
            imp_res.case_json_path, audit_dir, bundle_path, pkg_dir, pr, err)) {
      std::cerr << "genesis-pipeline export-case failed: " << err << "\n";
      return 2;
    }
    pkg_res = std::move(pr);
  }

  const int final_exit_code =
      (audit_report.exit_code != 0) ? audit_report.exit_code : td_res.verification.exit_code;

  nlohmann::json summary{
      {"schema_version", "rd.genesis.pipeline.v1"},
      {"case_id", audit_report.case_id},
      {"audit_verdict", std::string(to_string(audit_report.verdict))},
      {"audit_exit_code", audit_report.exit_code},
      {"effective_qualification_level", std::string(to_string(audit_report.effective_qualification_level))},
      {"bundle_status", std::string(to_string(td_res.verification.status))},
      {"bundle_core_sha256", bundle.bundle_core_sha256},
      {"final_exit_code", final_exit_code},
      {"snapshots_imported",
       {{"baseline", imp_res.baseline_snapshots_imported},
        {"candidate", imp_res.candidate_snapshots_imported}}},
      {"artifacts",
       {{"case_json", PathToUtf8(imp_res.case_json_path)},
        {"genesis_report_json", PathToUtf8(report_json_path)},
        {"genesis_report_md", PathToUtf8(report_md_path)},
        {"bundle_json", PathToUtf8(bundle_path)},
        {"tracedesk_review_json", PathToUtf8(td_res.review_json_path)},
        {"tracedesk_matcher_json", PathToUtf8(td_res.matcher_json_path)}}}};
  if (td_res.decision_json_path.has_value()) {
    summary["artifacts"]["tracedesk_decision_json"] = PathToUtf8(*td_res.decision_json_path);
  }
  if (pkg_res.has_value()) {
    summary["artifacts"]["case_package_manifest"] = PathToUtf8(pkg_res->manifest_path);
  }

  if (!write_text(root_dir / "pipeline_summary.json", summary.dump(2) + "\n", err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta genesis-pipeline] case=" << audit_report.case_id
            << " verdict=" << to_string(audit_report.verdict)
            << " bundle=" << to_string(td_res.verification.status)
            << " exit=" << final_exit_code << "\n";
  return final_exit_code;
}

} // namespace replaydelta::cli

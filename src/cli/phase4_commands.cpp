#include "phase4_commands.hpp"
#include "process_runner.hpp"

#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"
#include "replaydelta/adapters/genesis/genesis_world_importer.hpp"
#include "replaydelta/bench/dual_path_benchmark.hpp"
#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

#ifndef REPLAYDELTA_BUILD_CONFIG
#define REPLAYDELTA_BUILD_CONFIG "unknown"
#endif

namespace replaydelta::cli {
namespace {

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::protocols::tracedesk;
using namespace replaydelta::bench;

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

std::string detect_compiler_ver() {
#if defined(_MSC_FULL_VER)
  return "MSVC " + std::to_string(_MSC_VER) + " (" + std::to_string(_MSC_FULL_VER) + ")";
#elif defined(_MSC_VER)
  return "MSVC " + std::to_string(_MSC_VER);
#elif defined(__clang__)
  return "Clang " + std::to_string(__clang_major__) + "." + std::to_string(__clang_minor__);
#elif defined(__GNUC__)
  return "GCC " + std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__);
#else
  return "unknown";
#endif
}

} // namespace

int handle_genesis_import(const std::vector<std::string>& args) {
  std::optional<std::string> world_arg;
  std::optional<std::string> base_world_arg;
  std::optional<std::string> cand_world_arg;
  std::optional<std::string> out_dir_arg;
  GenesisWorldImportOptions opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--world" && i + 1 < args.size()) {
      world_arg = args[++i];
    } else if (args[i] == "--baseline-world" && i + 1 < args.size()) {
      base_world_arg = args[++i];
    } else if (args[i] == "--candidate-world" && i + 1 < args.size()) {
      cand_world_arg = args[++i];
    } else if (args[i] == "--baseline-rev" && i + 1 < args.size()) {
      if (!parse_u64_strict(args[++i], opts.baseline_revision) || opts.baseline_revision == 0) {
        std::cerr << "Invalid --baseline-rev value\n";
        return 2;
      }
    } else if (args[i] == "--candidate-rev" && i + 1 < args.size()) {
      if (!parse_u64_strict(args[++i], opts.candidate_revision) || opts.candidate_revision == 0) {
        std::cerr << "Invalid --candidate-rev value\n";
        return 2;
      }
    } else if (args[i] == "--pinned" && i + 1 < args.size()) {
      opts.pinned_parameters = split_csv(args[++i]);
    } else if (args[i] == "--expected-varied" && i + 1 < args.size()) {
      opts.expected_varied_parameter = args[++i];
    } else if (args[i] == "--case-id" && i + 1 < args.size()) {
      opts.case_id = args[++i];
    } else if (args[i] == "--description" && i + 1 < args.size()) {
      opts.description = args[++i];
    } else if (args[i] == "--level" && i + 1 < args.size()) {
      const auto ql = parse_qualification_level(args[++i]);
      if (!ql.has_value()) {
        std::cerr << "Invalid --level value\n";
        return 2;
      }
      opts.requested_level = *ql;
    } else if (args[i] == "--include-snapshots") {
      opts.include_snapshots = true;
    } else if (args[i] == "--allow-synthetic-checkpoint-slice") {
      opts.allow_synthetic_checkpoint_slice = true;
    } else if (args[i] == "--checkpoint-ref" && i + 1 < args.size()) {
      opts.checkpoint_ref = args[++i];
    } else if (args[i] == "--checkpoint-time-us" && i + 1 < args.size()) {
      uint64_t t_cp = 0;
      if (!parse_u64_strict(args[++i], t_cp)) {
        std::cerr << "Invalid --checkpoint-time-us value\n";
        return 2;
      }
      opts.checkpoint_time_us = t_cp;
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta genesis-import (--world <run.json> | --baseline-world <a.json> --candidate-world <b.json>)\n"
                << "         [--baseline-rev <N>=1] [--candidate-rev <N>=2] [--pinned <k1,k2,...>]\n"
                << "         [--expected-varied <param>] [--level <LevelA|LevelB|LevelC>]\n"
                << "         [--include-snapshots] [--checkpoint-ref <id>] [--checkpoint-time-us <T>]\n"
                << "         [--case-id <id>] --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown genesis-import argument: " << args[i] << "\n";
      return 2;
    }
  }

  if (!out_dir_arg.has_value()) {
    std::cerr << "Missing --out-dir for genesis-import\n";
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

  GenesisWorldImportResult res;
  std::string err;
  if (!GenesisWorldImporter::ImportWorldRunPair(
          base_path, cand_path, opts, PathFromUtf8(*out_dir_arg), res, err)) {
    std::cerr << "genesis-import failed: " << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta genesis-import] case=" << PathToUtf8(res.case_json_path)
            << " baseline_status=" << res.baseline_status
            << " candidate_status=" << res.candidate_status
            << " level=" << to_string(res.effective_qualification_level);
  if (opts.include_snapshots) {
    std::cout << " snapshots_b=" << res.baseline_snapshots_imported
              << " snapshots_c=" << res.candidate_snapshots_imported;
  }
  std::cout << "\n";
  return 0;
}

int handle_bundle_advise(const std::vector<std::string>& args) {
  std::optional<std::string> bundle_arg;
  std::optional<std::string> author_arg;
  std::optional<std::string> summary_arg;
  std::string next_check;
  std::string timestamp = "1970-01-01T00:00:00Z";
  std::optional<std::string> out_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--bundle" && i + 1 < args.size()) {
      bundle_arg = args[++i];
    } else if (args[i] == "--author-id" && i + 1 < args.size()) {
      author_arg = args[++i];
    } else if (args[i] == "--summary" && i + 1 < args.size()) {
      summary_arg = args[++i];
    } else if (args[i] == "--next-check" && i + 1 < args.size()) {
      next_check = args[++i];
    } else if (args[i] == "--timestamp" && i + 1 < args.size()) {
      timestamp = args[++i];
    } else if (args[i] == "--out" && i + 1 < args.size()) {
      out_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta bundle-advise --bundle <in.json> --author-id <id> --summary <text>\n"
                << "         [--next-check <text>] [--timestamp <utc>] [--out <out.json>]\n";
      return 0;
    } else {
      std::cerr << "Unknown bundle-advise argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!bundle_arg.has_value() || !author_arg.has_value() || !summary_arg.has_value()) {
    std::cerr << "Missing required arguments (--bundle, --author-id, --summary) for bundle-advise\n";
    return 2;
  }

  EvidenceBundle bundle;
  std::string err;
  const std::filesystem::path in_path = PathFromUtf8(*bundle_arg);
  if (!EvidenceBundleManager::LoadBundle(in_path, bundle, err)) {
    std::cerr << "bundle-advise LoadBundle failed: " << err << "\n";
    return 2;
  }
  const BundleVerificationResult precheck =
      EvidenceBundleManager::Verify(bundle, std::nullopt, std::nullopt, std::nullopt);
  if (precheck.status == BundleValidityStatus::TamperedEvidence) {
    std::cerr << "bundle-advise refused on TamperedEvidence bundle (exit 18)\n";
    return precheck.exit_code;
  }
  if (!EvidenceBundleManager::AttachAiAdvisoryHypothesis(
          bundle, *author_arg, *summary_arg, next_check, timestamp, err)) {
    std::cerr << "bundle-advise failed: " << err << "\n";
    return 2;
  }
  const std::filesystem::path out_path = out_arg.has_value() ? PathFromUtf8(*out_arg) : in_path;
  if (!EvidenceBundleManager::SaveBundle(bundle, out_path, err)) {
    std::cerr << "bundle-advise SaveBundle failed: " << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta bundle-advise] hypotheses=" << bundle.advisory_hypotheses.size()
            << " non_authoritative=true signoff=" << to_string(bundle.human_signoff.status) << "\n";
  return 0;
}

int handle_bundle_signoff(const std::vector<std::string>& args) {
  std::optional<std::string> bundle_arg;
  std::optional<std::string> signer_kind_arg;
  std::optional<std::string> signer_id_arg;
  std::optional<std::string> decision_arg;
  std::string note;
  std::string timestamp = "1970-01-01T00:00:00Z";
  std::optional<std::string> active_cond_arg;
  std::optional<std::string> out_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--bundle" && i + 1 < args.size()) {
      bundle_arg = args[++i];
    } else if (args[i] == "--signer-kind" && i + 1 < args.size()) {
      signer_kind_arg = args[++i];
    } else if (args[i] == "--signer-id" && i + 1 < args.size()) {
      signer_id_arg = args[++i];
    } else if (args[i] == "--decision" && i + 1 < args.size()) {
      decision_arg = args[++i];
    } else if (args[i] == "--note" && i + 1 < args.size()) {
      note = args[++i];
    } else if (args[i] == "--timestamp" && i + 1 < args.size()) {
      timestamp = args[++i];
    } else if (args[i] == "--active-conditions" && i + 1 < args.size()) {
      active_cond_arg = args[++i];
    } else if (args[i] == "--out" && i + 1 < args.size()) {
      out_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta bundle-signoff --bundle <in.json> --signer-kind <human_engineer>\n"
                << "         --signer-id <id> --decision <Approved|Rejected> [--note <text>] [--timestamp <utc>]\n"
                << "         [--active-conditions <cond.json>] [--out <out.json>]\n";
      return 0;
    } else {
      std::cerr << "Unknown bundle-signoff argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!bundle_arg.has_value() || !signer_kind_arg.has_value() ||
      !signer_id_arg.has_value() || !decision_arg.has_value()) {
    std::cerr << "Missing required arguments for bundle-signoff\n";
    return 2;
  }

  const auto dec = parse_signoff_status(*decision_arg);
  if (!dec.has_value() || *dec == SignoffStatus::PendingHumanSignoff) {
    std::cerr << "Invalid --decision (expected Approved or Rejected): " << *decision_arg << "\n";
    return 2;
  }

  EvidenceBundle bundle;
  std::string err;
  const std::filesystem::path in_path = PathFromUtf8(*bundle_arg);
  if (!EvidenceBundleManager::LoadBundle(in_path, bundle, err)) {
    std::cerr << "bundle-signoff LoadBundle failed: " << err << "\n";
    return 2;
  }

  std::optional<ConditionSnapshot> active_cond;
  if (active_cond_arg.has_value()) {
    ConditionSnapshot c;
    if (!EvidenceBundleManager::LoadConditionsJson(PathFromUtf8(*active_cond_arg), c, err)) {
      std::cerr << "bundle-signoff LoadConditionsJson failed: " << err << "\n";
      return 2;
    }
    active_cond = std::move(c);
  }

  BundleVerificationResult vr;
  if (!EvidenceBundleManager::RecordHumanSignoff(
          bundle, *signer_kind_arg, *signer_id_arg, *dec, note, timestamp, active_cond, err, &vr)) {
    std::cerr << "bundle-signoff rejected: " << err << "\n";
    if (vr.status == BundleValidityStatus::TamperedEvidence ||
        vr.status == BundleValidityStatus::StaleInvalidatedForNewCondition) {
      return vr.exit_code;
    }
    return 2;
  }

  const std::filesystem::path out_path = out_arg.has_value() ? PathFromUtf8(*out_arg) : in_path;
  if (!EvidenceBundleManager::SaveBundle(bundle, out_path, err)) {
    std::cerr << "bundle-signoff SaveBundle failed: " << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta bundle-signoff] decision=" << to_string(bundle.human_signoff.status)
            << " signer=" << bundle.human_signoff.signer_id << "\n";
  return 0;
}

int handle_tracedesk_export(const std::vector<std::string>& args) {
  std::optional<std::string> bundle_arg;
  std::optional<std::string> case_arg;
  std::optional<std::string> report_arg;
  std::optional<std::string> out_dir_arg;
  std::optional<std::string> new_cond_arg;
  TraceDeskExportOptions opts;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--bundle" && i + 1 < args.size()) {
      bundle_arg = args[++i];
    } else if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--report" && i + 1 < args.size()) {
      report_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--round-id" && i + 1 < args.size()) {
      opts.round_id = args[++i];
    } else if (args[i] == "--run-id" && i + 1 < args.size()) {
      opts.run_id = args[++i];
    } else if (args[i] == "--review-id" && i + 1 < args.size()) {
      opts.review_id = args[++i];
    } else if (args[i] == "--matcher-key" && i + 1 < args.size()) {
      opts.matcher_key = args[++i];
    } else if (args[i] == "--new-conditions" && i + 1 < args.size()) {
      new_cond_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta tracedesk-export --bundle <bundle.json> --case <case.json> --report <report.json>\n"
                << "         --out-dir <td_dir> [--round-id <id>] [--run-id <id>] [--review-id <id>]\n"
                << "         [--matcher-key <command|command+step>] [--new-conditions <cond.json>]\n";
      return 0;
    } else {
      std::cerr << "Unknown tracedesk-export argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!bundle_arg.has_value() || !case_arg.has_value() ||
      !report_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing required arguments (--bundle, --case, --report, --out-dir) for tracedesk-export\n";
    return 2;
  }

  EvidenceBundle bundle;
  std::string err;
  if (!EvidenceBundleManager::LoadBundle(PathFromUtf8(*bundle_arg), bundle, err)) {
    std::cerr << "tracedesk-export LoadBundle failed: " << err << "\n";
    return 2;
  }
  if (new_cond_arg.has_value()) {
    ConditionSnapshot c;
    if (!EvidenceBundleManager::LoadConditionsJson(PathFromUtf8(*new_cond_arg), c, err)) {
      std::cerr << "tracedesk-export LoadConditionsJson failed: " << err << "\n";
      return 2;
    }
    opts.new_conditions = std::move(c);
  }

  TraceDeskExportResult res;
  if (!TraceDeskExporter::ExportReviewContract(
          bundle, PathFromUtf8(*case_arg), PathFromUtf8(*report_arg),
          PathFromUtf8(*out_dir_arg), opts, res, err)) {
    std::cerr << "tracedesk-export failed: " << err << "\n";
    return res.verification.status == BundleValidityStatus::TamperedEvidence
               ? res.verification.exit_code
               : 2;
  }

  std::cout << "[ReplayDelta tracedesk-export] status=" << to_string(res.verification.status)
            << " review=" << PathToUtf8(res.review_json_path)
            << " exit=" << res.verification.exit_code << "\n";
  return res.verification.exit_code;
}

int handle_export_case(const std::vector<std::string>& args) {
  std::optional<std::string> case_arg;
  std::optional<std::string> report_dir_arg;
  std::optional<std::string> bundle_arg;
  std::optional<std::string> out_dir_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--case" && i + 1 < args.size()) {
      case_arg = args[++i];
    } else if (args[i] == "--report-dir" && i + 1 < args.size()) {
      report_dir_arg = args[++i];
    } else if (args[i] == "--bundle" && i + 1 < args.size()) {
      bundle_arg = args[++i];
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta export-case --case <case.json> [--report-dir <dir>] [--bundle <bundle.json>] --out-dir <pkg_dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown export-case argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!case_arg.has_value() || !out_dir_arg.has_value()) {
    std::cerr << "Missing --case or --out-dir for export-case\n";
    return 2;
  }

  std::optional<std::filesystem::path> rep_dir;
  if (report_dir_arg.has_value()) rep_dir = PathFromUtf8(*report_dir_arg);
  std::optional<std::filesystem::path> bundle_p;
  if (bundle_arg.has_value()) bundle_p = PathFromUtf8(*bundle_arg);

  CasePackageResult res;
  std::string err;
  if (!TraceDeskExporter::ExportStandaloneCasePackage(
          PathFromUtf8(*case_arg), rep_dir, bundle_p, PathFromUtf8(*out_dir_arg), res, err)) {
    std::cerr << "export-case failed: " << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta export-case] case_id=" << res.case_id
            << " files=" << res.files.size()
            << " manifest=" << PathToUtf8(res.manifest_path) << "\n";
  return 0;
}

int handle_bench(const std::vector<std::string>& args) {
  DualPathBenchmarkConfig cfg;
  cfg.git_commit = REPLAYDELTA_GIT_COMMIT;
  cfg.build_config = REPLAYDELTA_BUILD_CONFIG;
  cfg.compiler_ver = detect_compiler_ver();
  std::optional<std::string> out_dir_arg;

  for (size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--orders" && i + 1 < args.size()) {
      uint64_t v = 0;
      if (!parse_u64_strict(args[++i], v) || v == 0 || v > 1000000) {
        std::cerr << "Invalid --orders value (1..1000000)\n";
        return 2;
      }
      cfg.memory_orders = static_cast<size_t>(v);
    } else if (args[i] == "--warmup" && i + 1 < args.size()) {
      uint64_t v = 0;
      if (!parse_u64_strict(args[++i], v) || v > 100000) {
        std::cerr << "Invalid --warmup value (0..100000)\n";
        return 2;
      }
      cfg.warmup_orders = static_cast<size_t>(v);
    } else if (args[i] == "--recoverable-orders" && i + 1 < args.size()) {
      uint64_t v = 0;
      if (!parse_u64_strict(args[++i], v) || v == 0 || v > 100000) {
        std::cerr << "Invalid --recoverable-orders value (1..100000)\n";
        return 2;
      }
      cfg.recoverable_orders = static_cast<size_t>(v);
    } else if (args[i] == "--seed" && i + 1 < args.size()) {
      if (!parse_u64_strict(args[++i], cfg.seed)) {
        std::cerr << "Invalid --seed value\n";
        return 2;
      }
    } else if (args[i] == "--memory-only") {
      cfg.include_recoverable = false;
    } else if (args[i] == "--out-dir" && i + 1 < args.size()) {
      out_dir_arg = args[++i];
    } else if (args[i] == "--help" || args[i] == "-h") {
      std::cout << "Usage: replaydelta bench [--orders <N>=2000] [--warmup <W>=200] [--recoverable-orders <M>=200]\n"
                << "         [--seed <S>=20261224] [--memory-only] --out-dir <dir>\n";
      return 0;
    } else {
      std::cerr << "Unknown bench argument: " << args[i] << "\n";
      return 2;
    }
  }
  if (!out_dir_arg.has_value()) {
    std::cerr << "Missing --out-dir for bench\n";
    return 2;
  }

  const std::filesystem::path out_dir = PathFromUtf8(*out_dir_arg);
  std::string err;
  if (!ensure_dir(out_dir, err)) {
    std::cerr << err << "\n";
    return 2;
  }

  DualPathBenchmarkReport report;
  if (!DualPathBenchmark::Run(cfg, out_dir, report, err)) {
    std::cerr << "bench failed: " << err << "\n";
    return 2;
  }

  if (!write_text(out_dir / "bench_report.json", DualPathBenchmark::SerializeReportJson(report, 2), err) ||
      !write_text(out_dir / "bench_report.md", DualPathBenchmark::RenderReportMarkdown(report), err)) {
    std::cerr << err << "\n";
    return 2;
  }

  std::cout << "[ReplayDelta bench] workload_sha256=" << report.workload_sha256.substr(0, 12)
            << " memory_paths=" << report.memory_paths.size()
            << " recoverable=" << (report.recoverable_path.has_value() ? "yes" : "no")
            << " config=" << report.build_config << "\n";
  return 0;
}

} // namespace replaydelta::cli

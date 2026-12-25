#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

namespace replaydelta::protocols::tracedesk {
namespace {

bool ensure_dirs(const std::filesystem::path& dir, std::string& error) {
  if (dir.empty()) {
    return true;
  }
  std::error_code ec;
  if (std::filesystem::exists(dir, ec)) {
    if (!std::filesystem::is_directory(dir, ec)) {
      error = "Path exists and is not a directory: " + replaydelta::core::PathToUtf8(dir);
      return false;
    }
    return true;
  }
  if (!std::filesystem::create_directories(dir, ec) && ec) {
    error = "Failed creating directory '" + replaydelta::core::PathToUtf8(dir) + "': " + ec.message();
    return false;
  }
  return true;
}

bool atomic_write_text(const std::filesystem::path& final_path,
                       const std::string& content,
                       std::string& error) {
  if (final_path.has_parent_path() && !ensure_dirs(final_path.parent_path(), error)) {
    return false;
  }
  std::filesystem::path part_path = final_path;
  part_path += ".part";

  {
    std::ofstream ofs(part_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
      error = "Failed opening staging file for atomic write: " + replaydelta::core::PathToUtf8(part_path);
      return false;
    }
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.flush();
    if (!ofs.good()) {
      error = "Failed writing staging file: " + replaydelta::core::PathToUtf8(part_path);
      return false;
    }
  }

  std::error_code ec;
  std::filesystem::rename(part_path, final_path, ec);
  if (ec) {
    // Fallback only if platform rename refuses overwrite of an existing destination.
    std::error_code rm_ec;
    if (std::filesystem::exists(final_path, rm_ec)) {
      std::filesystem::remove(final_path, rm_ec);
      if (!rm_ec) {
        ec.clear();
        std::filesystem::rename(part_path, final_path, ec);
      }
    }
  }
  if (ec) {
    std::error_code rm_part_ec;
    std::filesystem::remove(part_path, rm_part_ec);
    error = "Atomic rename failed for '" + replaydelta::core::PathToUtf8(final_path) + "': " + ec.message();
    return false;
  }
  return true;
}

bool read_bytes(const std::filesystem::path& p, std::string& out, std::string& error) {
  std::ifstream ifs(p, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open file: " + replaydelta::core::PathToUtf8(p);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  out = ss.str();
  return true;
}

std::string path_filename_utf8(const std::filesystem::path& p) {
  return replaydelta::core::PathFilenameUtf8(p);
}

bool is_flat_relative_filename(const std::string& rel) {
  if (rel.empty()) {
    return false;
  }
  const std::filesystem::path p = replaydelta::core::PathFromUtf8(rel);
  if (p.is_absolute() || p.has_parent_path()) {
    return false;
  }
  return rel != "." && rel != "..";
}

bool is_reserved_package_filename(std::string_view name) {
  return name == "case.json" || name == "original_case.json" ||
         name == "package_manifest.json" || name == "RERUN.md";
}

bool validate_case_asset_ref(const std::string& orig_ref,
                             const std::filesystem::path& src_base,
                             std::filesystem::path& out_src_path,
                             std::string& out_basename,
                             std::string& error) {
  if (orig_ref.empty()) {
    error = "Case asset path must not be empty";
    return false;
  }
  const std::filesystem::path rel_p = replaydelta::core::PathFromUtf8(orig_ref);
  if (rel_p.is_absolute() || rel_p.has_root_name() || rel_p.has_root_directory()) {
    error = "Case asset path must be relative (refusing absolute local path in portable package): " + orig_ref;
    return false;
  }
  out_src_path = src_base / rel_p;
  out_basename = path_filename_utf8(out_src_path);
  if (out_basename.empty() || out_basename == "." || out_basename == "..") {
    error = "Invalid asset filename in case reference: " + orig_ref;
    return false;
  }
  if (is_flat_relative_filename(orig_ref) && is_reserved_package_filename(orig_ref)) {
    error = "Flat case asset filename collides with reserved package file: " + orig_ref;
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::exists(out_src_path, ec) || !std::filesystem::is_regular_file(out_src_path, ec)) {
    error = "Referenced case asset does not exist or is not a regular file: " +
            replaydelta::core::PathToUtf8(out_src_path);
    return false;
  }
  return true;
}

bool is_safe_identifier(std::string_view id) {
  if (id.empty() || id.size() > 64) {
    return false;
  }
  for (char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool is_valid_tracedesk_client_run_id(std::string_view id) {
  return !id.empty() && id.size() <= 48 && is_safe_identifier(id);
}

bool is_lower_hex_sha256(std::string_view s) {
  if (s.size() != 64) {
    return false;
  }
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool validate_tracedesk_client_run(const nlohmann::json& r, std::string& error) {
  constexpr uint64_t kMaxJsSafeInt = 9007199254740991ULL; // Number.MAX_SAFE_INTEGER (2^53 - 1)
  auto check_safe_nonneg_int = [&](const nlohmann::json& val, const char* field) -> bool {
    if (val.is_number_unsigned()) {
      if (val.get<uint64_t>() > kMaxJsSafeInt) {
        error = std::string("TraceDesk client run field '") + field +
                "' exceeds Number.MAX_SAFE_INTEGER (9007199254740991)";
        return false;
      }
      return true;
    }
    if (val.is_number_integer()) {
      const int64_t v = val.get<int64_t>();
      if (v < 0 || static_cast<uint64_t>(v) > kMaxJsSafeInt) {
        error = std::string("TraceDesk client run field '") + field +
                "' out of JS safe non-negative integer range [0..9007199254740991]";
        return false;
      }
      return true;
    }
    error = std::string("TraceDesk client run missing non-negative integer field: ") + field;
    return false;
  };

  if (!r.is_object()) {
    error = "TraceDesk client run observation must be a JSON object";
    return false;
  }
  if (!r.contains("id") || !r["id"].is_string() ||
      !is_valid_tracedesk_client_run_id(r["id"].get<std::string>())) {
    error = "TraceDesk client run missing valid id ([A-Za-z0-9_-]{1,48})";
    return false;
  }
  if (!r.contains("loaded") || !r["loaded"].is_string() ||
      !is_lower_hex_sha256(r["loaded"].get<std::string>())) {
    error = "TraceDesk client run missing valid 64-hex lowercase loaded SHA-256";
    return false;
  }
  for (const char* field : {"rule", "input", "clock", "command", "kind"}) {
    if (!r.contains(field) || !r[field].is_string() || r[field].get<std::string>().empty()) {
      error = std::string("TraceDesk client run missing non-empty string field: ") + field;
      return false;
    }
  }
  if (!r.contains("complete") || !r["complete"].is_boolean()) {
    error = "TraceDesk client run missing boolean field: complete";
    return false;
  }
  if (!r.contains("issued") || !check_safe_nonneg_int(r["issued"], "issued")) {
    return false;
  }
  if (!r.contains("step")) {
    error = "TraceDesk client run missing field: step";
    return false;
  }
  if (!r["step"].is_null() && !check_safe_nonneg_int(r["step"], "step")) {
    return false;
  }
  return true;
}

std::string map_review_status(const EvidenceBundle& bundle,
                              const BundleVerificationResult& vr,
                              nlohmann::json& out_missing,
                              nlohmann::json& out_opposed) {
  out_missing = nlohmann::json::array();
  out_opposed = nlohmann::json::array();

  if (vr.status == BundleValidityStatus::StaleInvalidatedForNewCondition) {
    for (const auto& cond : vr.invalidated_by_conditions) {
      out_missing.push_back("rerun_for_changed_condition:" + cond);
    }
    return "unverified";
  }

  const std::string& v = bundle.source_verdict;
  if (v == "ComparableMatch" || v == "CleanComparable") {
    return "supported";
  }
  if (v == "InsufficientEvidence" || v == "IncompleteEvidence" ||
      v == "SuspendedInputMismatch" || v == "SuspendedNonDeterministic" ||
      v == "InputMismatchAndInsufficientEvidence" ||
      v == "MultipleDeclaredVariablesChanged" || v == "FixedConditionViolated") {
    out_missing.push_back("unresolved_verdict:" + v);
    return "unverified";
  }
  out_opposed.push_back(nlohmann::json{
      {"sourceVerdict", v},
      {"sourceExitCode", bundle.source_exit_code},
      {"reportJsonSha256", bundle.report_json_sha256}});
  return "opposed";
}

bool copy_and_record_file(const std::filesystem::path& src,
                          const std::filesystem::path& dst_root,
                          const std::string& rel_dst,
                          const std::string& role,
                          std::vector<CasePackageFileEntry>& entries,
                          std::string& error) {
  std::string raw;
  if (!read_bytes(src, raw, error)) {
    return false;
  }
  const std::filesystem::path dst = dst_root / replaydelta::core::PathFromUtf8(rel_dst);
  if (!atomic_write_text(dst, raw, error)) {
    return false;
  }
  CasePackageFileEntry entry;
  entry.role = role;
  entry.relative_path = rel_dst;
  entry.bytes = static_cast<uint64_t>(raw.size());
  entry.sha256 = replaydelta::core::sha256_hex(raw);
  entries.push_back(std::move(entry));
  return true;
}

} // namespace

bool TraceDeskExporter::ExportReviewContract(const EvidenceBundle& bundle,
                                             const std::filesystem::path& case_path,
                                             const std::filesystem::path& report_json_path,
                                             const std::filesystem::path& out_dir,
                                             const TraceDeskExportOptions& options,
                                             TraceDeskExportResult& out_result,
                                             std::string& error) {
  if (!is_safe_identifier(options.round_id) || !is_safe_identifier(options.run_id) ||
      !is_safe_identifier(options.review_id)) {
    error = "Invalid identifier in TraceDeskExportOptions (allowed: [A-Za-z0-9_-]{1,64})";
    return false;
  }
  if (options.matcher_key != "command" && options.matcher_key != "command+step") {
    error = "Invalid matcher_key '" + options.matcher_key + "' (expected 'command' or 'command+step')";
    return false;
  }

  out_result = TraceDeskExportResult{};
  out_result.verification =
      EvidenceBundleManager::Verify(bundle, case_path, report_json_path, options.new_conditions);

  if (out_result.verification.status == BundleValidityStatus::TamperedEvidence) {
    error = "Refusing to export TamperedEvidence bundle to TraceDesk review contract";
    return false;
  }

  // Preflight optional TraceDesk client Genesis/runs.json projection BEFORE writing any files!
  // Only emit active Genesis/runs.json when the EvidenceBundle itself is Valid (never mark stale runs closed).
  std::optional<nlohmann::json> prepared_runs_manifest;
  if (options.emit_client_runs_json &&
      out_result.verification.status == BundleValidityStatus::Valid) {
    std::string report_raw;
    if (!read_bytes(report_json_path, report_raw, error)) {
      return false;
    }
    try {
      const nlohmann::json rj = nlohmann::json::parse(report_raw);
      if (rj.is_object() && rj.contains("tracedesk_observations") &&
          rj["tracedesk_observations"].is_array() && !rj["tracedesk_observations"].empty()) {
        std::set<std::string> seen_run_ids;
        for (const auto& obs : rj["tracedesk_observations"]) {
          if (!validate_tracedesk_client_run(obs, error)) {
            return false;
          }
          const std::string obs_id = obs.at("id").get<std::string>();
          if (!seen_run_ids.insert(obs_id).second) {
            error = "Duplicate TraceDesk client observation id '" + obs_id +
                    "' in tracedesk_observations (would trigger ambiguity collision in TraceDesk)";
            return false;
          }
        }
        prepared_runs_manifest = nlohmann::json{
            {"schema", 1},
            {"closed", true},
            {"runs", rj["tracedesk_observations"]}};
      }
    } catch (const std::exception& ex) {
      error = std::string("Failed reading report JSON for TraceDesk client runs.json projection: ") +
              ex.what();
      return false;
    }
  }

  if (!ensure_dirs(out_dir, error)) {
    return false;
  }

  const std::filesystem::path round_dir = out_dir / "rounds" / options.round_id;
  const std::filesystem::path runs_dir = out_dir / "runs";
  const std::filesystem::path reviews_dir = out_dir / "reviews";
  const std::filesystem::path decisions_dir = out_dir / "decisions";
  const std::filesystem::path rd_dir = out_dir / "ReplayDelta";

  out_result.plan_json_path = round_dir / "plan.json";
  out_result.target_json_path = round_dir / "target.json";
  out_result.run_json_path = runs_dir / (options.run_id + ".json");
  out_result.review_json_path = reviews_dir / (options.review_id + ".json");
  out_result.matcher_json_path = rd_dir / "matcher.json";

  const nlohmann::json conditions_j{
      {"initial_state", bundle.conditions.initial_state},
      {"rule_version", bundle.conditions.rule_version},
      {"read_order", bundle.conditions.read_order},
      {"physical_tolerance", bundle.conditions.physical_tolerance},
      {"input_sha256", bundle.conditions.input_sha256},
      {"baseline_build_id", bundle.conditions.baseline_build_id},
      {"candidate_build_id", bundle.conditions.candidate_build_id}};

  // 1. rounds/<round>/plan.json
  const nlohmann::json plan_j{
      {"schemaVersion", "td.review.plan.v0.2"},
      {"project", "ReplayDelta"},
      {"round", options.round_id},
      {"caseId", bundle.source_case_id},
      {"comparePolicyId", bundle.compare_policy_id},
      {"qualificationLevel", bundle.qualification_level},
      {"conditionFingerprint", bundle.condition_fingerprint},
      {"conditions", conditions_j},
      {"fiveTuple",
       {{"case_sha256", bundle.case_sha256},
        {"baseline_build_id", bundle.baseline_build_id},
        {"candidate_build_id", bundle.candidate_build_id},
        {"compare_policy_id", bundle.compare_policy_id},
        {"report_json_sha256", bundle.report_json_sha256}}},
      {"bundleCoreSha256", bundle.bundle_core_sha256}};

  // 2. rounds/<round>/target.json
  const nlohmann::json target_j{
      {"schemaVersion", "td.review.target.v0.2"},
      {"caseId", bundle.source_case_id},
      {"caseSha256", bundle.case_sha256},
      {"baselineBuildId", bundle.baseline_build_id},
      {"candidateBuildId", bundle.candidate_build_id},
      {"reportJsonSha256", bundle.report_json_sha256}};

  // 3. runs/<run_id>.json
  nlohmann::json sources_j = nlohmann::json::array();
  for (const auto& loc : bundle.raw_evidence_locators) {
    sources_j.push_back(nlohmann::json{
        {"role", loc.role},
        {"relativePath", loc.path},
        {"sha256", loc.sha256}});
  }
  const nlohmann::json run_j{
      {"schemaVersion", "td.review.run.v0.2"},
      {"sourceNamespace", "ReplayDelta"},
      {"runId", options.run_id},
      {"caseId", bundle.source_case_id},
      {"qualificationLevel", bundle.qualification_level},
      {"verdict", bundle.source_verdict},
      {"exitCode", bundle.source_exit_code},
      {"bundleCoreSha256", bundle.bundle_core_sha256},
      {"sources", std::move(sources_j)}};

  // 4. reviews/<review_id>.json
  nlohmann::json missing_j;
  nlohmann::json opposed_j;
  const std::string review_status =
      map_review_status(bundle, out_result.verification, missing_j, opposed_j);

  nlohmann::json historical_j = nlohmann::json::array();
  if (out_result.verification.status == BundleValidityStatus::StaleInvalidatedForNewCondition) {
    historical_j.push_back(nlohmann::json{
        {"runId", options.run_id},
        {"reason", "StaleInvalidatedForNewCondition"},
        {"changedConditions", out_result.verification.invalidated_by_conditions}});
  }

  nlohmann::json adv_j = nlohmann::json::array();
  for (const auto& h : bundle.advisory_hypotheses) {
    adv_j.push_back(nlohmann::json{
        {"hypothesisId", h.hypothesis_id},
        {"authorKind", h.author_kind},
        {"authorId", h.author_id},
        {"nonAuthoritative", h.non_authoritative},
        {"summary", h.summary},
        {"suggestedNextCheck", h.suggested_next_check},
        {"createdAtUtc", h.created_at_utc}});
  }

  const bool has_valid_human_decision =
      (out_result.verification.status == BundleValidityStatus::Valid &&
       bundle.human_signoff.status != SignoffStatus::PendingHumanSignoff &&
       bundle.human_signoff.signer_kind == "human_engineer");

  nlohmann::json owner_decision_j = nullptr;
  if (has_valid_human_decision) {
    owner_decision_j = nlohmann::json{
        {"status", std::string(to_string(bundle.human_signoff.status))},
        {"signerKind", bundle.human_signoff.signer_kind},
        {"signerId", bundle.human_signoff.signer_id},
        {"signedAtUtc", bundle.human_signoff.signed_at_utc},
        {"decisionNote", bundle.human_signoff.decision_note},
        {"bundleCoreSha256AtSignoff", bundle.human_signoff.bundle_core_sha256_at_signoff}};
  }

  const nlohmann::json review_j{
      {"schemaVersion", "td.review.check.v0.2"},
      {"reviewId", options.review_id},
      {"round", options.round_id},
      {"runId", options.run_id},
      {"caseId", bundle.source_case_id},
      {"validityStatus", std::string(to_string(out_result.verification.status))},
      {"status", review_status},
      {"missing", std::move(missing_j)},
      {"opposed", std::move(opposed_j)},
      {"historical", std::move(historical_j)},
      {"advisoryHypotheses", std::move(adv_j)},
      {"ownerDecision", owner_decision_j}};

  // 5. ReplayDelta/matcher.json (compatible with TraceDesk client domain.mts schema=1)
  const nlohmann::json matcher_j{
      {"schema", 1},
      {"key", options.matcher_key}};

  if (!atomic_write_text(out_result.plan_json_path, plan_j.dump(2) + "\n", error) ||
      !atomic_write_text(out_result.target_json_path, target_j.dump(2) + "\n", error) ||
      !atomic_write_text(out_result.run_json_path, run_j.dump(2) + "\n", error) ||
      !atomic_write_text(out_result.review_json_path, review_j.dump(2) + "\n", error) ||
      !atomic_write_text(out_result.matcher_json_path, matcher_j.dump(2) + "\n", error)) {
    return false;
  }

  // 5b. Genesis/runs.json (strictly compatible with TraceDesk client/src/core/domain.ts:decode())
  const std::filesystem::path runs_json_path = out_dir / "Genesis" / "runs.json";
  if (prepared_runs_manifest.has_value()) {
    if (!atomic_write_text(runs_json_path, prepared_runs_manifest->dump(2) + "\n", error)) {
      return false;
    }
    out_result.client_runs_json_path = runs_json_path;
  } else {
    std::error_code ex_ec;
    if (std::filesystem::exists(runs_json_path, ex_ec)) {
      std::error_code rm_ec;
      std::filesystem::remove(runs_json_path, rm_ec);
      if (rm_ec) {
        error = "Failed removing stale/obsolete Genesis/runs.json '" +
                replaydelta::core::PathToUtf8(runs_json_path) + "': " + rm_ec.message();
        return false;
      }
    }
  }

  // 6. decisions/decision-1.json ONLY when a valid human_engineer signoff exists.
  const std::filesystem::path dec_path = decisions_dir / "decision-1.json";
  if (has_valid_human_decision) {
    const nlohmann::json decision_j{
        {"schemaVersion", "td.review.decision.v0.2"},
        {"decisionId", "decision-1"},
        {"reviewId", options.review_id},
        {"round", options.round_id},
        {"caseId", bundle.source_case_id},
        {"decision", std::string(to_string(bundle.human_signoff.status))},
        {"signerKind", bundle.human_signoff.signer_kind},
        {"signerId", bundle.human_signoff.signer_id},
        {"signedAtUtc", bundle.human_signoff.signed_at_utc},
        {"reason", bundle.human_signoff.decision_note},
        {"bundleCoreSha256AtSignoff", bundle.human_signoff.bundle_core_sha256_at_signoff}};
    if (!atomic_write_text(dec_path, decision_j.dump(2) + "\n", error)) {
      return false;
    }
    out_result.decision_json_path = dec_path;
  } else {
    std::error_code ex_ec;
    if (std::filesystem::exists(dec_path, ex_ec)) {
      std::error_code rm_ec;
      std::filesystem::remove(dec_path, rm_ec);
      if (rm_ec) {
        error = "Failed removing stale/obsolete decision file '" + replaydelta::core::PathToUtf8(dec_path) + "': " + rm_ec.message();
        return false;
      }
    }
  }

  return true;
}

bool TraceDeskExporter::ExportStandaloneCasePackage(
    const std::filesystem::path& case_path,
    const std::optional<std::filesystem::path>& report_dir,
    const std::optional<std::filesystem::path>& bundle_path,
    const std::filesystem::path& out_dir,
    CasePackageResult& out_result,
    std::string& error) {
  std::string case_raw;
  if (!read_bytes(case_path, case_raw, error)) {
    return false;
  }

  nlohmann::json cj;
  try {
    cj = nlohmann::json::parse(case_raw);
    if (!cj.is_object()) {
      error = "Case JSON must be an object";
      return false;
    }
  } catch (const std::exception& ex) {
    error = std::string("Malformed case JSON: ") + ex.what();
    return false;
  }

  out_result = CasePackageResult{};
  out_result.original_case_sha256 = replaydelta::core::sha256_hex(case_raw);
  out_result.case_schema_version = cj.value("schema_version", std::string{});
  out_result.case_id = cj.value("case_id", std::string{"unknown_case"});

  const std::filesystem::path src_base = case_path.parent_path();
  const bool is_genesis = (out_result.case_schema_version == "rd.genesis.case.v1");
  const bool is_timing = (out_result.case_schema_version == "rd.timing.case.v1");
  const bool is_orderbook = (out_result.case_schema_version == "rd.case.v1");
  if (!is_genesis && !is_timing && !is_orderbook) {
    error = "Unsupported case schema_version for export-case: " + out_result.case_schema_version;
    return false;
  }

  // Preflight ALL optional directories, bundle files, and referenced case assets BEFORE writing anything!
  if (report_dir.has_value()) {
    std::error_code dir_ec;
    if (!std::filesystem::exists(*report_dir, dir_ec) ||
        !std::filesystem::is_directory(*report_dir, dir_ec)) {
      error = "Supplied --report-dir does not exist or is not a directory: " + report_dir->string();
      return false;
    }
  }
  if (bundle_path.has_value()) {
    std::error_code b_ec;
    if (!std::filesystem::exists(*bundle_path, b_ec) ||
        !std::filesystem::is_regular_file(*bundle_path, b_ec)) {
      error = "Supplied --bundle does not exist or is not a regular file: " + bundle_path->string();
      return false;
    }
  }

  struct PlannedAssetCopy {
    std::filesystem::path src;
    std::string dst_rel;
    std::string role;
  };
  std::vector<PlannedAssetCopy> planned_assets;
  nlohmann::json packaged_cj = cj;

  if (is_orderbook) {
    if (!cj.contains("input_archive_path") || !cj["input_archive_path"].is_string()) {
      error = "OrderBook case JSON missing string input_archive_path";
      return false;
    }
    const std::string orig_ref = cj["input_archive_path"].get<std::string>();
    std::filesystem::path src_mcap;
    std::string base_name;
    if (!validate_case_asset_ref(orig_ref, src_base, src_mcap, base_name, error)) {
      return false;
    }
    std::string dst_rel;
    if (is_flat_relative_filename(orig_ref)) {
      dst_rel = orig_ref;
    } else {
      dst_rel = "assets/" + base_name;
      packaged_cj["input_archive_path"] = dst_rel;
      out_result.case_json_rewritten = true;
    }
    planned_assets.push_back(PlannedAssetCopy{src_mcap, dst_rel, "input_mcap"});
  } else {
    auto plan_trace_field = [&](const std::string& field, const std::string& role) -> bool {
      if (!cj.contains(field) || !cj[field].is_string()) {
        error = "Genesis case JSON missing string " + field;
        return false;
      }
      const std::string orig_ref = cj[field].get<std::string>();
      std::filesystem::path src_trace;
      std::string base_name;
      if (!validate_case_asset_ref(orig_ref, src_base, src_trace, base_name, error)) {
        return false;
      }
      std::string dst_rel;
      if (is_flat_relative_filename(orig_ref)) {
        dst_rel = orig_ref;
      } else {
        dst_rel = "assets/" + role + "_" + base_name;
        packaged_cj[field] = dst_rel;
        out_result.case_json_rewritten = true;
      }
      planned_assets.push_back(PlannedAssetCopy{src_trace, dst_rel, role});
      return true;
    };
    if (!plan_trace_field("baseline_trace_path", "baseline_trace") ||
        !plan_trace_field("candidate_trace_path", "candidate_trace")) {
      return false;
    }
  }

  // All preflight checks passed: now create out_dir and write package files cleanly.
  if (!ensure_dirs(out_dir, error)) {
    return false;
  }
  for (const auto& asset : planned_assets) {
    if (!copy_and_record_file(asset.src, out_dir, asset.dst_rel, asset.role, out_result.files, error)) {
      return false;
    }
  }

  // Write case.json verbatim whenever paths are already flat-relative so bundle case_sha256 stays exact!
  const std::string final_case_text =
      out_result.case_json_rewritten ? (packaged_cj.dump(2) + "\n") : case_raw;
  if (!atomic_write_text(out_dir / "case.json", final_case_text, error)) {
    return false;
  }
  out_result.packaged_case_sha256 = replaydelta::core::sha256_hex(final_case_text);
  out_result.files.push_back(CasePackageFileEntry{
      "case_json", "case.json", static_cast<uint64_t>(final_case_text.size()),
      out_result.packaged_case_sha256});

  if (out_result.case_json_rewritten) {
    if (!atomic_write_text(out_dir / "original_case.json", case_raw, error)) {
      return false;
    }
    out_result.files.push_back(CasePackageFileEntry{
        "original_case_json", "original_case.json", static_cast<uint64_t>(case_raw.size()),
        out_result.original_case_sha256});
  }

  if (report_dir.has_value()) {
    const std::vector<std::pair<std::string, std::string>> known_reports = {
        {"report.json", "report_json"},
        {"report.md", "report_md"},
        {"genesis_report.json", "genesis_report_json"},
        {"genesis_report.md", "genesis_report_md"},
        {"timing_report.json", "timing_report_json"},
        {"timing_report.md", "timing_report_md"}};
    for (const auto& [fname, role] : known_reports) {
      const std::filesystem::path p = *report_dir / fname;
      std::error_code ec;
      if (std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
        if (!copy_and_record_file(p, out_dir, "evidence/" + fname, role, out_result.files, error)) {
          return false;
        }
      }
    }
  }

  if (bundle_path.has_value()) {
    if (!copy_and_record_file(
            *bundle_path, out_dir, "evidence/bundle.json", "evidence_bundle", out_result.files, error)) {
      return false;
    }
  }

  std::ostringstream rerun;
  rerun << "# ReplayDelta 独立复现案例包 (`" << out_result.case_id << "`)\n\n";
  rerun << "- `case_schema_version`: `" << out_result.case_schema_version << "`\n";
  rerun << "- `original_case_sha256`: `" << out_result.original_case_sha256 << "`\n";
  rerun << "- `packaged_case_sha256`: `" << out_result.packaged_case_sha256 << "`\n";
  if (out_result.case_json_rewritten) {
    rerun << "- 注意：原案例包含跨目录路径，打包时已重写 `case.json` 为包内相对路径，并保留未改写的 `original_case.json` 供五元组摘要核对。\n";
  }
  rerun << "\n## 一键重跑命令\n\n```powershell\n";
  if (is_genesis) {
    rerun << "replaydelta genesis-audit --case case.json --out-dir rerun_out\n";
  } else if (is_timing) {
    rerun << "replaydelta timing-audit --case case.json --out-dir rerun_out\n";
  } else {
    rerun << "replaydelta pipeline --case case.json --out-dir rerun_out\n";
  }
  if (bundle_path.has_value()) {
    const std::string verify_case = out_result.case_json_rewritten ? "original_case.json" : "case.json";
    const std::string verify_rep = is_genesis
                                       ? "evidence/genesis_report.json"
                                       : (is_timing ? "evidence/timing_report.json" : "evidence/report.json");
    rerun << "replaydelta bundle-verify --bundle evidence/bundle.json --case " << verify_case
          << " --report " << verify_rep << " --out-dir verify_out\n";
  }
  rerun << "```\n";

  const std::string rerun_text = rerun.str();
  out_result.rerun_md_path = out_dir / "RERUN.md";
  if (!atomic_write_text(out_result.rerun_md_path, rerun_text, error)) {
    return false;
  }
  out_result.files.push_back(CasePackageFileEntry{
      "rerun_guide", "RERUN.md", static_cast<uint64_t>(rerun_text.size()),
      replaydelta::core::sha256_hex(rerun_text)});

  nlohmann::json files_arr = nlohmann::json::array();
  for (const auto& f : out_result.files) {
    files_arr.push_back(nlohmann::json{
        {"role", f.role},
        {"relative_path", f.relative_path},
        {"bytes", f.bytes},
        {"sha256", f.sha256}});
  }
  const nlohmann::json manifest_j{
      {"schema_version", "rd.case.package.v1"},
      {"case_schema_version", out_result.case_schema_version},
      {"case_id", out_result.case_id},
      {"case_json_rewritten", out_result.case_json_rewritten},
      {"original_case_sha256", out_result.original_case_sha256},
      {"packaged_case_sha256", out_result.packaged_case_sha256},
      {"files", std::move(files_arr)}};

  out_result.manifest_path = out_dir / "package_manifest.json";
  if (!atomic_write_text(out_result.manifest_path, manifest_j.dump(2) + "\n", error)) {
    return false;
  }

  return true;
}

} // namespace replaydelta::protocols::tracedesk

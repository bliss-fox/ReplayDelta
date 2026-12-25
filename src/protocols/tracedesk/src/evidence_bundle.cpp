#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"

#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <vector>

namespace replaydelta::protocols::tracedesk {
namespace {

int qualification_rank(std::string_view lvl) {
  if (lvl == "LevelA_ReadOnlyTraceAudit") return 1;
  if (lvl == "LevelB_FullInitialRerun") return 2;
  if (lvl == "LevelC_CheckpointResume") return 3;
  return 0;
}

bool is_valid_qualification_level(std::string_view lvl) {
  return qualification_rank(lvl) > 0;
}

struct ExtractedReportMeta {
  std::string case_id;
  std::string case_sha256;
  std::string verdict;
  int exit_code{0};
  bool has_verdict{false};
  std::string effective_qualification_level;
  bool synthetic_checkpoint_slice{false};
  std::string baseline_build_id;
  std::string candidate_build_id;
  std::vector<std::string> baseline_valid_build_ids;
  std::vector<std::string> candidate_valid_build_ids;
  std::string input_sha256;
};

ExtractedReportMeta extract_report_meta(const nlohmann::json& rj) {
  ExtractedReportMeta meta;
  if (rj.contains("case_id") && rj["case_id"].is_string()) {
    meta.case_id = rj["case_id"].get<std::string>();
  }
  if (rj.contains("case_sha256") && rj["case_sha256"].is_string()) {
    meta.case_sha256 = rj["case_sha256"].get<std::string>();
  }
  if (rj.contains("verdict") && rj["verdict"].is_object()) {
    meta.verdict = rj["verdict"].value("attribution_status", std::string{});
    meta.exit_code = rj["verdict"].value("exit_code", 0);
    meta.has_verdict = true;
  } else if (rj.contains("verdict") && rj["verdict"].is_string()) {
    meta.verdict = rj["verdict"].get<std::string>();
    meta.exit_code = rj.value("exit_code", 0);
    meta.has_verdict = true;
  }
  if (rj.contains("effective_qualification_level") &&
      rj["effective_qualification_level"].is_string()) {
    meta.effective_qualification_level = rj["effective_qualification_level"].get<std::string>();
  }
  meta.synthetic_checkpoint_slice = rj.value("synthetic_checkpoint_slice", false);

  auto extract_side_build = [&](const char* top_key,
                                const char* side_key,
                                std::string& out_default_id,
                                std::vector<std::string>& out_valid_ids) {
    if (rj.contains(top_key) && rj[top_key].is_string()) {
      out_default_id = rj[top_key].get<std::string>();
      if (!out_default_id.empty()) {
        out_valid_ids.push_back(out_default_id);
      }
      return;
    }
    if (rj.contains(side_key) && rj[side_key].is_object() &&
        rj[side_key].contains("build_info") && rj[side_key]["build_info"].is_object()) {
      const auto& bi = rj[side_key]["build_info"];
      const std::string commit = bi.value("git_commit", std::string{});
      const std::string engine = bi.value("engine_id", std::string{});
      if (!engine.empty() && !commit.empty() && commit != "unknown") {
        const std::string composite = engine + "@" + commit;
        out_default_id = composite;
        out_valid_ids.push_back(composite);
        out_valid_ids.push_back(engine);
        out_valid_ids.push_back(commit);
      } else if (!engine.empty()) {
        out_default_id = engine;
        out_valid_ids.push_back(engine);
      } else if (!commit.empty()) {
        out_default_id = commit;
        out_valid_ids.push_back(commit);
      }
    }
  };
  extract_side_build("baseline_build_id", "baseline", meta.baseline_build_id, meta.baseline_valid_build_ids);
  extract_side_build("candidate_build_id", "candidate", meta.candidate_build_id, meta.candidate_valid_build_ids);

  if (rj.contains("input_sha256") && rj["input_sha256"].is_string()) {
    meta.input_sha256 = rj["input_sha256"].get<std::string>();
  } else if (rj.contains("baseline_trace_sha256") && rj["baseline_trace_sha256"].is_string() &&
             rj.contains("candidate_trace_sha256") && rj["candidate_trace_sha256"].is_string()) {
    meta.input_sha256 = replaydelta::core::sha256_hex(
        rj["baseline_trace_sha256"].get<std::string>() + ":" +
        rj["candidate_trace_sha256"].get<std::string>());
  }
  return meta;
}

bool build_id_matches_meta(const std::string& candidate_id,
                           const std::vector<std::string>& valid_ids) {
  if (valid_ids.empty()) {
    return true;
  }
  bool any_concrete = false;
  for (const auto& v : valid_ids) {
    if (!v.empty() && v != "unknown") {
      any_concrete = true;
      if (v == candidate_id) {
        return true;
      }
    }
  }
  return !any_concrete;
}

nlohmann::json conditions_to_json(const ConditionSnapshot& c) {
  return nlohmann::json{
      {"initial_state", c.initial_state},
      {"rule_version", c.rule_version},
      {"read_order", c.read_order},
      {"physical_tolerance", c.physical_tolerance},
      {"input_sha256", c.input_sha256},
      {"baseline_build_id", c.baseline_build_id},
      {"candidate_build_id", c.candidate_build_id}};
}

bool conditions_from_json(const nlohmann::json& j, ConditionSnapshot& out, std::string& error) {
  if (!j.is_object()) {
    error = "ConditionSnapshot must be a JSON object";
    return false;
  }
  try {
    out.initial_state = j.value("initial_state", std::string{});
    out.rule_version = j.value("rule_version", std::string{});
    out.read_order = j.value("read_order", std::string{});
    out.physical_tolerance = j.value("physical_tolerance", std::string{});
    out.input_sha256 = j.value("input_sha256", std::string{});
    out.baseline_build_id = j.value("baseline_build_id", std::string{});
    out.candidate_build_id = j.value("candidate_build_id", std::string{});
    return true;
  } catch (const std::exception& ex) {
    error = std::string("Malformed ConditionSnapshot: ") + ex.what();
    return false;
  }
}

nlohmann::json bundle_to_json(const EvidenceBundle& b) {
  nlohmann::json locators = nlohmann::json::array();
  for (const auto& l : b.raw_evidence_locators) {
    locators.push_back(nlohmann::json{{"role", l.role}, {"path", l.path}, {"sha256", l.sha256}});
  }
  nlohmann::json hyps = nlohmann::json::array();
  for (const auto& h : b.advisory_hypotheses) {
    hyps.push_back(nlohmann::json{
        {"hypothesis_id", h.hypothesis_id},
        {"author_kind", h.author_kind},
        {"author_id", h.author_id},
        {"non_authoritative", h.non_authoritative},
        {"summary", h.summary},
        {"suggested_next_check", h.suggested_next_check},
        {"created_at_utc", h.created_at_utc}});
  }
  return nlohmann::json{
      {"schema_version", b.schema_version},
      {"integrity_model", b.integrity_model},
      {"five_tuple",
       {{"case_sha256", b.case_sha256},
        {"baseline_build_id", b.baseline_build_id},
        {"candidate_build_id", b.candidate_build_id},
        {"compare_policy_id", b.compare_policy_id},
        {"report_json_sha256", b.report_json_sha256}}},
      {"qualification_level", b.qualification_level},
      {"source_case_id", b.source_case_id},
      {"source_verdict", b.source_verdict},
      {"source_exit_code", b.source_exit_code},
      {"conditions", conditions_to_json(b.conditions)},
      {"condition_fingerprint", b.condition_fingerprint},
      {"bundle_core_sha256", b.bundle_core_sha256},
      {"raw_evidence_locators", std::move(locators)},
      {"advisory_hypotheses", std::move(hyps)},
      {"human_signoff",
       {{"status", std::string(to_string(b.human_signoff.status))},
        {"signer_kind", b.human_signoff.signer_kind},
        {"signer_id", b.human_signoff.signer_id},
        {"signed_at_utc", b.human_signoff.signed_at_utc},
        {"decision_note", b.human_signoff.decision_note},
        {"bundle_core_sha256_at_signoff", b.human_signoff.bundle_core_sha256_at_signoff},
        {"signoff_record_sha256", b.human_signoff.signoff_record_sha256}}}};
}

std::string path_filename_utf8(const std::filesystem::path& p) {
  return replaydelta::core::PathFilenameUtf8(p);
}

} // namespace

std::string_view to_string(BundleValidityStatus v) {
  switch (v) {
    case BundleValidityStatus::Valid: return "Valid";
    case BundleValidityStatus::StaleInvalidatedForNewCondition: return "StaleInvalidatedForNewCondition";
    case BundleValidityStatus::TamperedEvidence: return "TamperedEvidence";
  }
  return "Unknown";
}

std::string_view to_string(SignoffStatus v) {
  switch (v) {
    case SignoffStatus::PendingHumanSignoff: return "PendingHumanSignoff";
    case SignoffStatus::Approved: return "Approved";
    case SignoffStatus::Rejected: return "Rejected";
  }
  return "Unknown";
}

std::optional<SignoffStatus> parse_signoff_status(std::string_view s) {
  if (s == "PendingHumanSignoff") return SignoffStatus::PendingHumanSignoff;
  if (s == "Approved") return SignoffStatus::Approved;
  if (s == "Rejected") return SignoffStatus::Rejected;
  return std::nullopt;
}

int bundle_validity_exit_code(BundleValidityStatus v) {
  switch (v) {
    case BundleValidityStatus::Valid: return 0;
    case BundleValidityStatus::StaleInvalidatedForNewCondition: return 17;
    case BundleValidityStatus::TamperedEvidence: return 18;
  }
  return 2;
}

std::string EvidenceBundleManager::ComputeConditionFingerprint(const ConditionSnapshot& cond) {
  return replaydelta::core::sha256_hex(conditions_to_json(cond).dump());
}

std::string EvidenceBundleManager::ComputeBundleCoreDigest(const EvidenceBundle& bundle) {
  // Core digest binds the immutable 5-tuple, qualification level, source verdict, conditions,
  // and raw_evidence_locators (AI advisory hypotheses and human signoff do not alter core hash).
  nlohmann::json locators = nlohmann::json::array();
  for (const auto& l : bundle.raw_evidence_locators) {
    locators.push_back(nlohmann::json{{"role", l.role}, {"path", l.path}, {"sha256", l.sha256}});
  }
  nlohmann::json core{
      {"schema_version", bundle.schema_version},
      {"case_sha256", bundle.case_sha256},
      {"baseline_build_id", bundle.baseline_build_id},
      {"candidate_build_id", bundle.candidate_build_id},
      {"compare_policy_id", bundle.compare_policy_id},
      {"report_json_sha256", bundle.report_json_sha256},
      {"qualification_level", bundle.qualification_level},
      {"source_case_id", bundle.source_case_id},
      {"source_verdict", bundle.source_verdict},
      {"source_exit_code", bundle.source_exit_code},
      {"conditions", conditions_to_json(bundle.conditions)},
      {"raw_evidence_locators", std::move(locators)}};
  return replaydelta::core::sha256_hex(core.dump());
}

std::string EvidenceBundleManager::ComputeSignoffRecordDigest(const HumanSignoff& s) {
  const nlohmann::json sj{
      {"status", std::string(to_string(s.status))},
      {"signer_kind", s.signer_kind},
      {"signer_id", s.signer_id},
      {"signed_at_utc", s.signed_at_utc},
      {"decision_note", s.decision_note},
      {"bundle_core_sha256_at_signoff", s.bundle_core_sha256_at_signoff}};
  return replaydelta::core::sha256_hex(sj.dump());
}

bool EvidenceBundleManager::PackFromFiles(const std::filesystem::path& case_path,
                                          const std::filesystem::path& report_json_path,
                                          const std::string& compare_policy_id,
                                          const std::string& qualification_level,
                                          const ConditionSnapshot& conditions,
                                          EvidenceBundle& out_bundle,
                                          std::string& error) {
  if (compare_policy_id.empty()) {
    error = "compare_policy_id must not be empty";
    return false;
  }
  if (!is_valid_qualification_level(qualification_level)) {
    error = "Invalid qualification_level: " + qualification_level;
    return false;
  }

  const auto case_sha = replaydelta::core::sha256_file_hex(case_path, error);
  if (!case_sha.has_value()) {
    return false;
  }
  const auto report_sha = replaydelta::core::sha256_file_hex(report_json_path, error);
  if (!report_sha.has_value()) {
    return false;
  }

  std::ifstream rfs(report_json_path, std::ios::binary);
  if (!rfs.is_open()) {
    error = "Failed to open report JSON: " + replaydelta::core::PathToUtf8(report_json_path);
    return false;
  }
  std::ostringstream rss;
  rss << rfs.rdbuf();
  nlohmann::json rj;
  try {
    rj = nlohmann::json::parse(rss.str());
  } catch (const std::exception& ex) {
    error = std::string("Invalid report JSON: ") + ex.what();
    return false;
  }

  const ExtractedReportMeta meta = extract_report_meta(rj);

  // Enforce strict mandatory cross-file case_sha256 binding (fail closed when missing or mismatched!).
  if (meta.case_sha256.empty()) {
    error = "CaseSha256Missing: source report JSON is missing required case_sha256 binding field";
    return false;
  }
  if (meta.case_sha256 != *case_sha) {
    error = "CaseSha256Conflict: source report case_sha256 ('" + meta.case_sha256 +
            "') does not match supplied case file SHA-256 ('" + *case_sha + "')";
    return false;
  }

  // Also cross-check case.json["case_id"] against report case_id when present.
  {
    std::ifstream cfs(case_path, std::ios::binary);
    if (cfs.is_open()) {
      std::ostringstream css;
      css << cfs.rdbuf();
      try {
        const nlohmann::json cj = nlohmann::json::parse(css.str());
        if (cj.is_object() && cj.contains("case_id") && cj["case_id"].is_string()) {
          const std::string cid = cj["case_id"].get<std::string>();
          if (!cid.empty() && !meta.case_id.empty() && cid != meta.case_id) {
            error = "CaseIdConflict: case file case_id ('" + cid +
                    "') does not match source report case_id ('" + meta.case_id + "')";
            return false;
          }
        }
      } catch (...) {
      }
    }
  }

  // Refuse packing synthetic t=0 checkpoint slices as formal LevelC_CheckpointResume bundles.
  if (meta.synthetic_checkpoint_slice && qualification_level == "LevelC_CheckpointResume") {
    error = "SyntheticCheckpointSliceForbidden: source report was generated from a synthetic t=0 "
            "snapshot slice and cannot be packed as a formal LevelC_CheckpointResume EvidenceBundle";
    return false;
  }

  // Strictly forbid silent QualificationLevel upgrade above what the source report proved.
  if (!meta.effective_qualification_level.empty()) {
    const int src_rank = qualification_rank(meta.effective_qualification_level);
    if (src_rank == 0) {
      error = "Source report has invalid effective_qualification_level: " +
              meta.effective_qualification_level;
      return false;
    }
    if (qualification_rank(qualification_level) > src_rank) {
      error = "QualificationLevelUpgradeForbidden: requested '" + qualification_level +
              "' exceeds source report effective_qualification_level '" +
              meta.effective_qualification_level + "'";
      return false;
    }
  }

  out_bundle = EvidenceBundle{};
  out_bundle.case_sha256 = *case_sha;
  out_bundle.compare_policy_id = compare_policy_id;
  out_bundle.report_json_sha256 = *report_sha;
  out_bundle.qualification_level = qualification_level;
  out_bundle.conditions = conditions;
  out_bundle.source_case_id = meta.case_id;
  if (meta.has_verdict) {
    out_bundle.source_verdict = meta.verdict;
    out_bundle.source_exit_code = meta.exit_code;
  }

  // Enforce build ID consistency when report supplies concrete build IDs (reject silent mismatch!).
  auto resolve_build_id = [&](std::string_view label,
                              std::string& cond_id,
                              const std::string& default_report_id,
                              const std::vector<std::string>& valid_ids) -> bool {
    if (cond_id.empty()) {
      cond_id = default_report_id;
      return true;
    }
    if (!build_id_matches_meta(cond_id, valid_ids)) {
      error = "BuildIdConflict: conditions." + std::string(label) + " ('" + cond_id +
              "') disagrees with source report ('" + default_report_id + "')";
      return false;
    }
    return true;
  };
  if (!resolve_build_id("baseline_build_id", out_bundle.conditions.baseline_build_id,
                        meta.baseline_build_id, meta.baseline_valid_build_ids) ||
      !resolve_build_id("candidate_build_id", out_bundle.conditions.candidate_build_id,
                        meta.candidate_build_id, meta.candidate_valid_build_ids)) {
    return false;
  }
  if (out_bundle.conditions.input_sha256.empty() && !meta.input_sha256.empty()) {
    out_bundle.conditions.input_sha256 = meta.input_sha256;
  } else if (!out_bundle.conditions.input_sha256.empty() && !meta.input_sha256.empty() &&
             out_bundle.conditions.input_sha256 != meta.input_sha256) {
    error = "InputSha256Conflict: conditions.input_sha256 ('" + out_bundle.conditions.input_sha256 +
            "') disagrees with source report ('" + meta.input_sha256 + "')";
    return false;
  }

  out_bundle.baseline_build_id = out_bundle.conditions.baseline_build_id;
  out_bundle.candidate_build_id = out_bundle.conditions.candidate_build_id;
  if (out_bundle.baseline_build_id.empty() || out_bundle.candidate_build_id.empty()) {
    error = "baseline_build_id and candidate_build_id must be resolved for 5-tuple binding";
    return false;
  }

  out_bundle.condition_fingerprint = ComputeConditionFingerprint(out_bundle.conditions);
  out_bundle.raw_evidence_locators.push_back(
      RawEvidenceLocator{"case", path_filename_utf8(case_path), *case_sha});
  out_bundle.raw_evidence_locators.push_back(
      RawEvidenceLocator{"report_json", path_filename_utf8(report_json_path), *report_sha});
  out_bundle.bundle_core_sha256 = ComputeBundleCoreDigest(out_bundle);
  out_bundle.human_signoff.status = SignoffStatus::PendingHumanSignoff;
  return true;
}

bool EvidenceBundleManager::SaveBundle(const EvidenceBundle& bundle,
                                       const std::filesystem::path& out_path,
                                       std::string& error) {
  if (out_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
    if (ec) {
      error = "Failed to create bundle output directory: " + ec.message();
      return false;
    }
  }
  std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open bundle output file: " + replaydelta::core::PathToUtf8(out_path);
    return false;
  }
  const std::string text = bundle_to_json(bundle).dump(2) + "\n";
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  ofs.flush();
  if (!ofs.good()) {
    error = "Failed writing bundle file: " + replaydelta::core::PathToUtf8(out_path);
    return false;
  }
  return true;
}

bool EvidenceBundleManager::LoadBundle(const std::filesystem::path& bundle_path,
                                       EvidenceBundle& out_bundle,
                                       std::string& error) {
  std::ifstream ifs(bundle_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open EvidenceBundle: " + replaydelta::core::PathToUtf8(bundle_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  try {
    const nlohmann::json j = nlohmann::json::parse(ss.str());
    out_bundle = EvidenceBundle{};
    out_bundle.schema_version = j.at("schema_version").get<std::string>();
    if (out_bundle.schema_version != kEvidenceBundleSchemaVersion) {
      error = "Unsupported EvidenceBundle schema_version: " + out_bundle.schema_version;
      return false;
    }
    out_bundle.integrity_model =
        j.value("integrity_model", std::string("keyless_sha256_content_addressing"));
    const auto& ft = j.at("five_tuple");
    out_bundle.case_sha256 = ft.at("case_sha256").get<std::string>();
    out_bundle.baseline_build_id = ft.at("baseline_build_id").get<std::string>();
    out_bundle.candidate_build_id = ft.at("candidate_build_id").get<std::string>();
    out_bundle.compare_policy_id = ft.at("compare_policy_id").get<std::string>();
    out_bundle.report_json_sha256 = ft.at("report_json_sha256").get<std::string>();
    out_bundle.qualification_level = j.at("qualification_level").get<std::string>();
    out_bundle.source_case_id = j.value("source_case_id", std::string{});
    out_bundle.source_verdict = j.value("source_verdict", std::string{});
    out_bundle.source_exit_code = j.value("source_exit_code", 0);

    if (!conditions_from_json(j.at("conditions"), out_bundle.conditions, error)) {
      return false;
    }
    out_bundle.condition_fingerprint = j.at("condition_fingerprint").get<std::string>();
    out_bundle.bundle_core_sha256 = j.value("bundle_core_sha256", std::string{});

    if (j.contains("raw_evidence_locators") && j["raw_evidence_locators"].is_array()) {
      for (const auto& lj : j["raw_evidence_locators"]) {
        out_bundle.raw_evidence_locators.push_back(RawEvidenceLocator{
            lj.at("role").get<std::string>(),
            lj.at("path").get<std::string>(),
            lj.at("sha256").get<std::string>()});
      }
    }
    if (j.contains("advisory_hypotheses") && j["advisory_hypotheses"].is_array()) {
      for (const auto& hj : j["advisory_hypotheses"]) {
        AdvisoryHypothesis h;
        h.hypothesis_id = hj.at("hypothesis_id").get<std::string>();
        h.author_kind = hj.at("author_kind").get<std::string>();
        h.author_id = hj.at("author_id").get<std::string>();
        h.non_authoritative = hj.at("non_authoritative").get<bool>();
        h.summary = hj.at("summary").get<std::string>();
        h.suggested_next_check = hj.value("suggested_next_check", std::string{});
        h.created_at_utc = hj.value("created_at_utc", std::string{});
        out_bundle.advisory_hypotheses.push_back(std::move(h));
      }
    }
    if (j.contains("human_signoff") && j["human_signoff"].is_object()) {
      const auto& sj = j["human_signoff"];
      const auto st = parse_signoff_status(sj.at("status").get<std::string>());
      if (!st.has_value()) {
        error = "Invalid human_signoff.status in bundle";
        return false;
      }
      out_bundle.human_signoff.status = *st;
      out_bundle.human_signoff.signer_kind = sj.value("signer_kind", std::string{});
      out_bundle.human_signoff.signer_id = sj.value("signer_id", std::string{});
      out_bundle.human_signoff.signed_at_utc = sj.value("signed_at_utc", std::string{});
      out_bundle.human_signoff.decision_note = sj.value("decision_note", std::string{});
      out_bundle.human_signoff.bundle_core_sha256_at_signoff =
          sj.value("bundle_core_sha256_at_signoff", std::string{});
      out_bundle.human_signoff.signoff_record_sha256 =
          sj.value("signoff_record_sha256", std::string{});
    }
    return true;
  } catch (const std::exception& ex) {
    error = std::string("Malformed EvidenceBundle JSON: ") + ex.what();
    return false;
  }
}

bool EvidenceBundleManager::LoadConditionsJson(const std::filesystem::path& cond_path,
                                               ConditionSnapshot& out_cond,
                                               std::string& error) {
  std::ifstream ifs(cond_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open ConditionSnapshot JSON: " + replaydelta::core::PathToUtf8(cond_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  try {
    return conditions_from_json(nlohmann::json::parse(ss.str()), out_cond, error);
  } catch (const std::exception& ex) {
    error = std::string("Invalid ConditionSnapshot JSON: ") + ex.what();
    return false;
  }
}

bool EvidenceBundleManager::AttachAiAdvisoryHypothesis(EvidenceBundle& bundle,
                                                       const std::string& author_id,
                                                       const std::string& summary,
                                                       const std::string& suggested_next_check,
                                                       const std::string& created_at_utc,
                                                       std::string& error) {
  if (author_id.empty() || summary.empty()) {
    error = "AI advisory hypothesis requires non-empty author_id and summary";
    return false;
  }
  AdvisoryHypothesis h;
  h.hypothesis_id = "AI-HYP-" + std::to_string(bundle.advisory_hypotheses.size() + 1);
  h.author_kind = "ai_advisory";
  h.author_id = author_id;
  h.non_authoritative = true;
  h.summary = summary;
  h.suggested_next_check = suggested_next_check;
  h.created_at_utc = created_at_utc;
  bundle.advisory_hypotheses.push_back(std::move(h));
  return true;
}

bool EvidenceBundleManager::RecordHumanSignoff(EvidenceBundle& bundle,
                                               const std::string& signer_kind,
                                               const std::string& signer_id,
                                               SignoffStatus decision,
                                               const std::string& decision_note,
                                               const std::string& signed_at_utc,
                                               const std::optional<ConditionSnapshot>& active_conditions,
                                               std::string& error,
                                               BundleVerificationResult* out_verification) {
  if (signer_kind != "human_engineer") {
    error = "HumanSignoffRequired: signer_kind must be 'human_engineer' (got '" + signer_kind +
            "'); AI assistants may only attach AdvisoryHypothesis and cannot sign off decisions";
    return false;
  }
  if (signer_id.empty() || signed_at_utc.empty()) {
    error = "Human signoff requires non-empty signer_id and signed_at_utc";
    return false;
  }
  if (decision == SignoffStatus::PendingHumanSignoff) {
    error = "Human signoff decision must be Approved or Rejected";
    return false;
  }

  const BundleVerificationResult check = Verify(bundle, std::nullopt, std::nullopt, active_conditions);
  if (out_verification != nullptr) {
    *out_verification = check;
  }
  if (check.status != BundleValidityStatus::Valid) {
    error = "Cannot record human signoff (" + std::string(to_string(decision)) +
            ") on bundle with validity status '" + std::string(to_string(check.status)) + "'";
    return false;
  }

  bundle.human_signoff.status = decision;
  bundle.human_signoff.signer_kind = signer_kind;
  bundle.human_signoff.signer_id = signer_id;
  bundle.human_signoff.signed_at_utc = signed_at_utc;
  bundle.human_signoff.decision_note = decision_note;
  bundle.human_signoff.bundle_core_sha256_at_signoff = ComputeBundleCoreDigest(bundle);
  bundle.human_signoff.signoff_record_sha256 = ComputeSignoffRecordDigest(bundle.human_signoff);
  return true;
}

BundleVerificationResult EvidenceBundleManager::Verify(
    const EvidenceBundle& bundle,
    const std::optional<std::filesystem::path>& case_path,
    const std::optional<std::filesystem::path>& report_json_path,
    const std::optional<ConditionSnapshot>& new_conditions) {
  BundleVerificationResult res;
  res.effective_signoff_status = std::string(to_string(bundle.human_signoff.status));

  // 1. Internal cryptographic integrity, 5-tuple completeness, qualification validity, & core digest.
  if (bundle.schema_version != kEvidenceBundleSchemaVersion) {
    res.integrity_ok = false;
    res.integrity_errors.push_back("Unsupported bundle schema_version: " + bundle.schema_version);
  }
  if (bundle.case_sha256.empty() || bundle.baseline_build_id.empty() ||
      bundle.candidate_build_id.empty() || bundle.compare_policy_id.empty() ||
      bundle.report_json_sha256.empty()) {
    res.integrity_ok = false;
    res.integrity_errors.push_back("Incomplete cryptographic 5-tuple (one or more required fields empty)");
  }
  if (!is_valid_qualification_level(bundle.qualification_level)) {
    res.integrity_ok = false;
    res.integrity_errors.push_back("Invalid qualification_level: " + bundle.qualification_level);
  }

  const std::string recomputed_fp = ComputeConditionFingerprint(bundle.conditions);
  if (recomputed_fp != bundle.condition_fingerprint) {
    res.integrity_ok = false;
    res.integrity_errors.push_back(
        "condition_fingerprint mismatch (expected " + bundle.condition_fingerprint +
        ", recomputed " + recomputed_fp + ")");
  }
  if (bundle.baseline_build_id != bundle.conditions.baseline_build_id ||
      bundle.candidate_build_id != bundle.conditions.candidate_build_id) {
    res.integrity_ok = false;
    res.integrity_errors.push_back("five_tuple build IDs diverge from conditions build IDs");
  }

  const std::string cur_core = ComputeBundleCoreDigest(bundle);
  if (bundle.bundle_core_sha256.empty() || bundle.bundle_core_sha256 != cur_core) {
    res.integrity_ok = false;
    res.integrity_errors.push_back(
        "bundle_core_sha256 mismatch (stored=" + bundle.bundle_core_sha256 +
        ", recomputed=" + cur_core + ")");
  }

  bool has_case_locator = false;
  bool has_report_locator = false;
  for (const auto& loc : bundle.raw_evidence_locators) {
    if (loc.role == "case") {
      has_case_locator = true;
      if (loc.sha256 != bundle.case_sha256) {
        res.integrity_ok = false;
        res.integrity_errors.push_back("raw_evidence_locators[case].sha256 disagrees with five_tuple.case_sha256");
      }
    }
    if (loc.role == "report_json") {
      has_report_locator = true;
      if (loc.sha256 != bundle.report_json_sha256) {
        res.integrity_ok = false;
        res.integrity_errors.push_back(
            "raw_evidence_locators[report_json].sha256 disagrees with five_tuple.report_json_sha256");
      }
    }
  }
  if (!has_case_locator || !has_report_locator) {
    res.integrity_ok = false;
    res.integrity_errors.push_back(
        "raw_evidence_locators must contain both 'case' and 'report_json' entries");
  }

  // Enforce non-authoritative invariant on all AI hypotheses.
  for (const auto& h : bundle.advisory_hypotheses) {
    if (!h.non_authoritative || h.author_kind != "ai_advisory") {
      res.integrity_ok = false;
      res.integrity_errors.push_back(
          "Advisory hypothesis '" + h.hypothesis_id + "' violated non_authoritative/ai_advisory contract");
    }
  }

  // Enforce human_signoff integrity & core digest binding.
  if (bundle.human_signoff.status != SignoffStatus::PendingHumanSignoff) {
    if (bundle.human_signoff.signer_kind != "human_engineer") {
      res.integrity_ok = false;
      res.signoff_binding_ok = false;
      res.integrity_errors.push_back("Non-human signer_kind in human_signoff: " + bundle.human_signoff.signer_kind);
    }
    if (bundle.human_signoff.signer_id.empty() || bundle.human_signoff.signed_at_utc.empty()) {
      res.integrity_ok = false;
      res.signoff_binding_ok = false;
      res.integrity_errors.push_back("human_signoff missing signer_id or signed_at_utc");
    }
    if (bundle.human_signoff.bundle_core_sha256_at_signoff != cur_core) {
      res.integrity_ok = false;
      res.signoff_binding_ok = false;
      res.integrity_errors.push_back(
          "Bundle core digest changed after human signoff (signed=" +
          bundle.human_signoff.bundle_core_sha256_at_signoff + ", current=" + cur_core + ")");
    }
    const std::string recomputed_signoff = ComputeSignoffRecordDigest(bundle.human_signoff);
    if (bundle.human_signoff.signoff_record_sha256.empty() ||
        bundle.human_signoff.signoff_record_sha256 != recomputed_signoff) {
      res.integrity_ok = false;
      res.signoff_binding_ok = false;
      res.integrity_errors.push_back(
          bundle.human_signoff.signoff_record_sha256.empty()
              ? "human_signoff missing required signoff_record_sha256 digest"
              : "human_signoff record digest mismatch (signoff fields modified after recording)");
    }
  }

  // 2. External file SHA-256 readback & semantic cross-checks when file paths are supplied.
  if (case_path.has_value()) {
    std::string sha_err;
    const auto actual_case_sha = replaydelta::core::sha256_file_hex(*case_path, sha_err);
    if (!actual_case_sha.has_value()) {
      res.integrity_ok = false;
      res.integrity_errors.push_back("Failed hashing case file: " + sha_err);
    } else if (*actual_case_sha != bundle.case_sha256) {
      res.integrity_ok = false;
      res.integrity_errors.push_back(
          "case_sha256 mismatch on disk (bundle=" + bundle.case_sha256 +
          ", actual=" + *actual_case_sha + ")");
    }
  }
  if (report_json_path.has_value()) {
    std::string sha_err;
    const auto actual_rep_sha = replaydelta::core::sha256_file_hex(*report_json_path, sha_err);
    if (!actual_rep_sha.has_value()) {
      res.integrity_ok = false;
      res.integrity_errors.push_back("Failed hashing report JSON: " + sha_err);
    } else if (*actual_rep_sha != bundle.report_json_sha256) {
      res.integrity_ok = false;
      res.integrity_errors.push_back(
          "report_json_sha256 mismatch on disk (bundle=" + bundle.report_json_sha256 +
          ", actual=" + *actual_rep_sha + ")");
    } else {
      std::ifstream rfs(*report_json_path, std::ios::binary);
      if (!rfs.is_open()) {
        res.integrity_ok = false;
        res.integrity_errors.push_back("Failed reading report JSON for semantic cross-check");
      } else {
        std::ostringstream rss;
        rss << rfs.rdbuf();
        try {
          const nlohmann::json rj = nlohmann::json::parse(rss.str());
          const ExtractedReportMeta meta = extract_report_meta(rj);
          if (!meta.case_id.empty() && bundle.source_case_id != meta.case_id) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("source_case_id disagrees with report JSON on disk");
          }
          if (meta.case_sha256.empty()) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("report JSON on disk is missing required case_sha256 binding field");
          } else if (bundle.case_sha256 != meta.case_sha256) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("five_tuple.case_sha256 disagrees with report JSON case_sha256 on disk");
          }
          if (case_path.has_value() && !meta.case_id.empty()) {
            std::ifstream cfs(*case_path, std::ios::binary);
            if (cfs.is_open()) {
              std::ostringstream css;
              css << cfs.rdbuf();
              try {
                const nlohmann::json cj = nlohmann::json::parse(css.str());
                if (cj.is_object() && cj.contains("case_id") && cj["case_id"].is_string()) {
                  const std::string cid = cj["case_id"].get<std::string>();
                  if (!cid.empty() && cid != meta.case_id) {
                    res.integrity_ok = false;
                    res.integrity_errors.push_back("case JSON case_id on disk disagrees with report JSON case_id");
                  }
                }
              } catch (...) {
              }
            }
          }
          if (meta.synthetic_checkpoint_slice &&
              bundle.qualification_level == "LevelC_CheckpointResume") {
            res.integrity_ok = false;
            res.integrity_errors.push_back(
                "Synthetic t=0 checkpoint slice cannot carry formal LevelC_CheckpointResume qualification");
          }
          if (!meta.input_sha256.empty() && bundle.conditions.input_sha256 != meta.input_sha256) {
            res.integrity_ok = false;
            res.integrity_errors.push_back(
                "conditions.input_sha256 disagrees with report JSON input_sha256 on disk");
          }
          if (meta.has_verdict &&
              (bundle.source_verdict != meta.verdict || bundle.source_exit_code != meta.exit_code)) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("source_verdict/source_exit_code disagrees with report JSON on disk");
          }
          if (!meta.effective_qualification_level.empty() &&
              qualification_rank(bundle.qualification_level) >
                  qualification_rank(meta.effective_qualification_level)) {
            res.integrity_ok = false;
            res.integrity_errors.push_back(
                "bundle qualification_level exceeds report effective_qualification_level");
          }
          if (!build_id_matches_meta(bundle.baseline_build_id, meta.baseline_valid_build_ids)) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("baseline_build_id disagrees with report JSON on disk");
          }
          if (!build_id_matches_meta(bundle.candidate_build_id, meta.candidate_valid_build_ids)) {
            res.integrity_ok = false;
            res.integrity_errors.push_back("candidate_build_id disagrees with report JSON on disk");
          }
        } catch (const std::exception& ex) {
          res.integrity_ok = false;
          res.integrity_errors.push_back(std::string("Report JSON parse error during cross-check: ") + ex.what());
        }
      }
    }
  }

  if (!res.integrity_ok) {
    res.status = BundleValidityStatus::TamperedEvidence;
    res.exit_code = bundle_validity_exit_code(res.status);
    res.effective_signoff_status = "InvalidatedTampered";
    res.summary_note = "证据包完整性或签署绑定校验失败（TamperedEvidence），拒绝沿用任何结论。";
    return res;
  }

  // 3. Six-condition automatic StaleEvidence invalidation guard.
  if (new_conditions.has_value()) {
    const auto& old_c = bundle.conditions;
    const auto& new_c = *new_conditions;
    if (old_c.initial_state != new_c.initial_state) {
      res.invalidated_by_conditions.push_back("initial_state");
    }
    if (old_c.rule_version != new_c.rule_version) {
      res.invalidated_by_conditions.push_back("rule_version");
    }
    if (old_c.read_order != new_c.read_order) {
      res.invalidated_by_conditions.push_back("read_order");
    }
    if (old_c.physical_tolerance != new_c.physical_tolerance) {
      res.invalidated_by_conditions.push_back("physical_tolerance");
    }
    if (old_c.input_sha256 != new_c.input_sha256) {
      res.invalidated_by_conditions.push_back("input_sha256");
    }
    if (old_c.baseline_build_id != new_c.baseline_build_id ||
        old_c.candidate_build_id != new_c.candidate_build_id) {
      res.invalidated_by_conditions.push_back("build_ids");
    }
  }

  if (!res.invalidated_by_conditions.empty()) {
    res.status = BundleValidityStatus::StaleInvalidatedForNewCondition;
    res.exit_code = bundle_validity_exit_code(res.status);
    res.effective_signoff_status = "StaleInvalidatedForNewCondition";
    res.summary_note = "检测到关键执行条件发生变化，旧复验结论与旧签署自动降级为 StaleInvalidatedForNewCondition，必须针对新条件重跑。";
    return res;
  }

  res.status = BundleValidityStatus::Valid;
  res.exit_code = bundle_validity_exit_code(res.status);
  res.summary_note = "五元组完整性与 6 项关键条件核对全部一致；证据包有效。";
  return res;
}

std::string EvidenceBundleManager::SerializeVerifyReportJson(const EvidenceBundle& bundle,
                                                             const BundleVerificationResult& res,
                                                             int indent) {
  nlohmann::json j{
      {"schema_version", std::string(kBundleVerifyReportSchemaVersion)},
      {"source_case_id", bundle.source_case_id},
      {"qualification_level", bundle.qualification_level},
      {"compare_policy_id", bundle.compare_policy_id},
      {"validity_status", std::string(to_string(res.status))},
      {"exit_code", res.exit_code},
      {"integrity_ok", res.integrity_ok},
      {"signoff_binding_ok", res.signoff_binding_ok},
      {"effective_signoff_status", res.effective_signoff_status},
      {"integrity_errors", res.integrity_errors},
      {"invalidated_by_conditions", res.invalidated_by_conditions},
      {"advisory_hypothesis_count", bundle.advisory_hypotheses.size()},
      {"summary_note", res.summary_note}};
  return j.dump(indent) + "\n";
}

std::string EvidenceBundleManager::RenderVerifyReportMarkdown(const EvidenceBundle& bundle,
                                                              const BundleVerificationResult& res) {
  std::ostringstream md;
  md << "# ReplayDelta × TraceDesk 证据包核验报告 (`" << bundle.source_case_id << "`)\n\n";
  md << "| 项目 | 结果 |\n| --- | --- |\n";
  md << "| `validity_status` | `" << to_string(res.status) << "` |\n";
  md << "| `exit_code` | `" << res.exit_code << "` |\n";
  md << "| `qualification_level` | `" << bundle.qualification_level << "` |\n";
  md << "| `compare_policy_id` | `" << bundle.compare_policy_id << "` |\n";
  md << "| `effective_signoff_status` | `" << res.effective_signoff_status << "` |\n";
  md << "| `advisory_hypothesis_count` (非权威 AI 假设) | `" << bundle.advisory_hypotheses.size() << "` |\n";
  md << "| 说明 | " << res.summary_note << " |\n\n";

  if (!res.invalidated_by_conditions.empty()) {
    md << "## 触发失效的条件变更\n\n";
    for (const auto& c : res.invalidated_by_conditions) {
      md << "- `" << c << "`\n";
    }
    md << "\n";
  }
  if (!res.integrity_errors.empty()) {
    md << "## 完整性与签署绑定错误\n\n";
    for (const auto& e : res.integrity_errors) {
      md << "- " << e << "\n";
    }
    md << "\n";
  }
  return md.str();
}

} // namespace replaydelta::protocols::tracedesk

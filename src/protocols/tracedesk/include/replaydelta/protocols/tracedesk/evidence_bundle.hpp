#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::protocols::tracedesk {

inline constexpr std::string_view kEvidenceBundleSchemaVersion = "rd.tracedesk.bundle.v1";
inline constexpr std::string_view kBundleVerifyReportSchemaVersion = "rd.tracedesk.verify.v1";

enum class BundleValidityStatus {
  Valid,
  StaleInvalidatedForNewCondition,
  TamperedEvidence
};

enum class SignoffStatus {
  PendingHumanSignoff,
  Approved,
  Rejected
};

std::string_view to_string(BundleValidityStatus v);
std::string_view to_string(SignoffStatus v);
std::optional<SignoffStatus> parse_signoff_status(std::string_view s);

int bundle_validity_exit_code(BundleValidityStatus v);

// Six critical execution conditions tracked for automatic StaleEvidence invalidation.
struct ConditionSnapshot {
  std::string initial_state;
  std::string rule_version;
  std::string read_order;
  std::string physical_tolerance;
  std::string input_sha256;
  std::string baseline_build_id;
  std::string candidate_build_id;

  bool operator==(const ConditionSnapshot&) const = default;
};

struct RawEvidenceLocator {
  std::string role; // "case" | "report_json" | "report_md" | "baseline_trace" | "candidate_trace"
  std::string path;
  std::string sha256;

  bool operator==(const RawEvidenceLocator&) const = default;
};

struct AdvisoryHypothesis {
  std::string hypothesis_id;
  std::string author_kind{"ai_advisory"}; // Always non-authoritative
  std::string author_id;
  bool non_authoritative{true};
  std::string summary;
  std::string suggested_next_check;
  std::string created_at_utc;

  bool operator==(const AdvisoryHypothesis&) const = default;
};

struct HumanSignoff {
  SignoffStatus status{SignoffStatus::PendingHumanSignoff};
  std::string signer_kind; // Must be "human_engineer" when Approved/Rejected
  std::string signer_id;
  std::string signed_at_utc;
  std::string decision_note;
  std::string bundle_core_sha256_at_signoff;
  std::string signoff_record_sha256; // Keyless content-addressing digest over signoff fields

  bool operator==(const HumanSignoff&) const = default;
};

struct EvidenceBundle {
  std::string schema_version{std::string(kEvidenceBundleSchemaVersion)};
  // Explicitly documents that embedded digests are keyless SHA-256 content-addressing integrity checks
  // (protects against accidental corruption/mismatch; non-repudiation requires external asymmetric signing).
  std::string integrity_model{"keyless_sha256_content_addressing"};

  // Mandatory content-addressed 5-tuple binding:
  std::string case_sha256;
  std::string baseline_build_id;
  std::string candidate_build_id;
  std::string compare_policy_id;
  std::string report_json_sha256;

  std::string qualification_level; // LevelA_ReadOnlyTraceAudit | LevelB_FullInitialRerun | LevelC_CheckpointResume
  std::string source_case_id;
  std::string source_verdict;
  int source_exit_code{0};

  ConditionSnapshot conditions;
  std::string condition_fingerprint;
  std::string bundle_core_sha256; // Always persisted at pack time; verified even before human signoff
  std::vector<RawEvidenceLocator> raw_evidence_locators;
  std::vector<AdvisoryHypothesis> advisory_hypotheses;
  HumanSignoff human_signoff;
};

struct BundleVerificationResult {
  BundleValidityStatus status{BundleValidityStatus::Valid};
  int exit_code{0};
  bool integrity_ok{true};
  bool signoff_binding_ok{true};
  std::vector<std::string> integrity_errors;
  std::vector<std::string> invalidated_by_conditions;
  std::string effective_signoff_status;
  std::string summary_note;
};

class EvidenceBundleManager {
public:
  static std::string ComputeConditionFingerprint(const ConditionSnapshot& cond);
  static std::string ComputeBundleCoreDigest(const EvidenceBundle& bundle);
  static std::string ComputeSignoffRecordDigest(const HumanSignoff& signoff);

  static bool PackFromFiles(const std::filesystem::path& case_path,
                            const std::filesystem::path& report_json_path,
                            const std::string& compare_policy_id,
                            const std::string& qualification_level,
                            const ConditionSnapshot& conditions,
                            EvidenceBundle& out_bundle,
                            std::string& error);

  static bool SaveBundle(const EvidenceBundle& bundle,
                         const std::filesystem::path& out_path,
                         std::string& error);

  static bool LoadBundle(const std::filesystem::path& bundle_path,
                         EvidenceBundle& out_bundle,
                         std::string& error);

  static bool LoadConditionsJson(const std::filesystem::path& cond_path,
                                 ConditionSnapshot& out_cond,
                                 std::string& error);

  // AI assistants may attach non-authoritative advisory hypotheses; NEVER modifies signoff or verdict.
  static bool AttachAiAdvisoryHypothesis(EvidenceBundle& bundle,
                                         const std::string& author_id,
                                         const std::string& summary,
                                         const std::string& suggested_next_check,
                                         const std::string& created_at_utc,
                                         std::string& error);

  // Strictly enforces human_engineer signoff; rejects AI/agent signers and rejects tampered/stale bundles.
  static bool RecordHumanSignoff(EvidenceBundle& bundle,
                                 const std::string& signer_kind,
                                 const std::string& signer_id,
                                 SignoffStatus decision,
                                 const std::string& decision_note,
                                 const std::string& signed_at_utc,
                                 const std::optional<ConditionSnapshot>& active_conditions,
                                 std::string& error,
                                 BundleVerificationResult* out_verification = nullptr);

  static BundleVerificationResult Verify(
      const EvidenceBundle& bundle,
      const std::optional<std::filesystem::path>& case_path = std::nullopt,
      const std::optional<std::filesystem::path>& report_json_path = std::nullopt,
      const std::optional<ConditionSnapshot>& new_conditions = std::nullopt);

  static std::string SerializeVerifyReportJson(const EvidenceBundle& bundle,
                                               const BundleVerificationResult& res,
                                               int indent = 2);
  static std::string RenderVerifyReportMarkdown(const EvidenceBundle& bundle,
                                                const BundleVerificationResult& res);
};

} // namespace replaydelta::protocols::tracedesk

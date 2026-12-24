#pragma once

#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::protocols::tracedesk {

struct TraceDeskExportOptions {
  std::string round_id{"round-1"};
  std::string run_id{"run-1"};
  std::string review_id{"review-1"};
  std::string matcher_key{"command"}; // Strictly "command" or "command+step"
  bool emit_client_runs_json{true};   // Emit TraceDesk client domain.ts:decode()-compatible Genesis/runs.json when report has tracedesk_observations
  std::optional<ConditionSnapshot> new_conditions;
};

struct TraceDeskExportResult {
  BundleVerificationResult verification;
  std::filesystem::path plan_json_path;
  std::filesystem::path target_json_path;
  std::filesystem::path run_json_path;
  std::filesystem::path review_json_path;
  std::optional<std::filesystem::path> decision_json_path;
  std::filesystem::path matcher_json_path;
  std::optional<std::filesystem::path> client_runs_json_path;
};

struct CasePackageFileEntry {
  std::string role;
  std::string relative_path;
  uint64_t bytes{0};
  std::string sha256;
};

struct CasePackageResult {
  std::string case_schema_version;
  std::string case_id;
  bool case_json_rewritten{false};
  std::string original_case_sha256;
  std::string packaged_case_sha256;
  std::filesystem::path manifest_path;
  std::filesystem::path rerun_md_path;
  std::vector<CasePackageFileEntry> files;
};

// Exports verified ReplayDelta EvidenceBundles into TraceDesk v0.2 review-contract artifacts
// using atomic .part -> rename publication, and packages self-contained rerunnable cases.
class TraceDeskExporter {
public:
  // Refuses to export TamperedEvidence bundles (returns false, verification.exit_code == 18).
  // For StaleInvalidatedForNewCondition bundles, exports review with status="unverified" and
  // ownerDecision=null (no decisions/ file) and returns true with verification.exit_code == 17.
  static bool ExportReviewContract(const EvidenceBundle& bundle,
                                   const std::filesystem::path& case_path,
                                   const std::filesystem::path& report_json_path,
                                   const std::filesystem::path& out_dir,
                                   const TraceDeskExportOptions& options,
                                   TraceDeskExportResult& out_result,
                                   std::string& error);

  // Creates a self-contained, path-relative rerunnable case package supporting both
  // OrderBook (rd.case.v1) and Genesis (rd.genesis.case.v1) cases.
  static bool ExportStandaloneCasePackage(const std::filesystem::path& case_path,
                                          const std::optional<std::filesystem::path>& report_dir,
                                          const std::optional<std::filesystem::path>& bundle_path,
                                          const std::filesystem::path& out_dir,
                                          CasePackageResult& out_result,
                                          std::string& error);
};

} // namespace replaydelta::protocols::tracedesk

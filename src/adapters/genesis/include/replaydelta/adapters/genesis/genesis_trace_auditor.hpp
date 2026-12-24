#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::adapters::genesis {

inline constexpr std::string_view kGenesisCaseSchemaVersion = "rd.genesis.case.v1";
inline constexpr std::string_view kGenesisTraceSchemaVersion = "rd.genesis.trace.v1";
inline constexpr std::string_view kGenesisReportSchemaVersion = "rd.genesis.report.v1";

enum class QualificationLevel {
  LevelA_ReadOnlyTraceAudit,
  LevelB_FullInitialRerun,
  LevelC_CheckpointResume
};

enum class GenesisEventKind {
  ControlCommandIssued,
  ControlCommandCancelled,
  AsyncEvalResult,
  StateWriteback,
  PhysicsMetricSample,
  StepEndMarker
};

enum class GenesisEndStatus {
  Completed,
  Aborted,
  MissingEndMarker
};

enum class GenesisAuditVerdict {
  CleanComparable,
  StaleWritebackViolated,
  PhysicsToleranceExceeded,
  IncompleteEvidence,
  MultipleDeclaredVariablesChanged,
  FixedConditionViolated,
  PreflightError
};

std::string_view to_string(QualificationLevel v);
std::string_view to_string(GenesisEventKind v);
std::string_view to_string(GenesisEndStatus v);
std::string_view to_string(GenesisAuditVerdict v);

std::optional<QualificationLevel> parse_qualification_level(std::string_view s);
std::optional<GenesisEventKind> parse_genesis_event_kind(std::string_view s);
std::optional<GenesisEndStatus> parse_genesis_end_status(std::string_view s);

int genesis_verdict_exit_code(GenesisAuditVerdict v);

struct GenesisCausalKey {
  std::string session_id;
  std::string run_id;
  uint64_t revision{0};
  uint64_t generation{0};

  bool operator==(const GenesisCausalKey&) const = default;
};

struct GenesisMeasuredQuantity {
  std::string value; // Exact base-10 decimal string (zero float drift)
  std::string unit;  // Preserved verbatim from Genesis

  bool operator==(const GenesisMeasuredQuantity&) const = default;
};

struct GenesisRunHeader {
  std::string schema_version;
  QualificationLevel qualification_level{QualificationLevel::LevelA_ReadOnlyTraceAudit};
  std::string run_label;
  std::string build_id;
  std::string initial_state_id;
  std::string drive_profile;
  std::string solver_settings;
  std::string checkpoint_ref; // Required credential for LevelC_CheckpointResume
  std::map<std::string, GenesisMeasuredQuantity> declared_parameters;
};

struct GenesisTraceEvent {
  uint64_t step_pos{0};
  GenesisCausalKey causal_key;
  GenesisEventKind event_kind{GenesisEventKind::StepEndMarker};
  std::string metric_name;
  std::string metric_value;
  std::string metric_unit;
  std::string target_value;
  std::string tolerance_abs; // Declared by Genesis; ReplayDelta never alters units or tolerances.
  bool discarded{false};
  GenesisEndStatus end_status{GenesisEndStatus::Completed};
  std::string detail;
  std::string raw_locator;
};

struct GenesisTrace {
  GenesisRunHeader header;
  std::vector<GenesisTraceEvent> events;
  bool has_truncated_tail{false};
  std::string trace_sha256;
};

struct GenesisAuditCase {
  std::string schema_version;
  std::string case_id;
  std::string description;
  QualificationLevel required_qualification_level{QualificationLevel::LevelA_ReadOnlyTraceAudit};
  std::string baseline_trace_path;
  std::string candidate_trace_path;
  std::vector<std::string> pinned_parameters;
  std::string expected_varied_parameter;

  std::string case_sha256;
  std::filesystem::path resolved_baseline_path;
  std::filesystem::path resolved_candidate_path;
};

struct GenesisFinding {
  std::string finding_id;
  std::string side; // "Baseline" | "Candidate" | "Joint"
  std::string category;
  // Categories:
  // - "LateDiscardedAfterCancel" (healthy informational)
  // - "StaleGenerationWritebackViolation"
  // - "MissingEvidenceUnknownSpan"
  // - "MultipleDeclaredVariablesChanged"
  // - "PinnedParameterChanged"
  // - "FixedConditionDivergence"
  // - "UnexpectedVariedParameter"
  // - "PhysicsToleranceExceeded"
  GenesisCausalKey causal_key;
  uint64_t step_pos{0};
  std::string message;
  std::string raw_locator;
};

struct GenesisMetricComparison {
  std::string metric_name;
  std::string unit;
  std::string genesis_target;
  std::string genesis_tolerance_abs;
  std::string baseline_value;
  std::string candidate_value;
  std::string baseline_abs_err;
  std::string candidate_abs_err;
  std::string delta_candidate_minus_baseline;
  bool baseline_within_tolerance{false};
  bool candidate_within_tolerance{false};
};

struct GenesisAuditReport {
  std::string schema_version{std::string(kGenesisReportSchemaVersion)};
  std::string case_id;
  std::string case_sha256;
  std::string description;
  QualificationLevel effective_qualification_level{QualificationLevel::LevelA_ReadOnlyTraceAudit};
  GenesisAuditVerdict verdict{GenesisAuditVerdict::CleanComparable};
  int exit_code{0};

  std::string baseline_build_id;
  std::string candidate_build_id;
  std::string baseline_trace_sha256;
  std::string candidate_trace_sha256;

  std::vector<std::string> pinned_parameters;
  std::string expected_varied_parameter;
  std::vector<std::string> actual_varied_parameters;
  std::vector<std::string> missing_pinned_parameters;
  std::vector<std::string> violated_pinned_parameters;

  size_t baseline_late_discarded_count{0};
  size_t candidate_late_discarded_count{0};

  std::vector<GenesisFinding> findings;
  std::vector<GenesisMetricComparison> metric_comparisons;
  std::string authority_boundary_note;
  std::string recommended_next_experiment;
};

class GenesisTraceAuditor {
public:
  static bool LoadCase(const std::filesystem::path& case_json_path,
                       GenesisAuditCase& out_case,
                       std::string& error);

  static bool LoadTraceJsonl(const std::filesystem::path& trace_path,
                             GenesisTrace& out_trace,
                             std::string& error);

  // Audits both sides for discrete 4D causal correctness (late discard vs stale writeback vs unknown),
  // enforces pinned-parameter & single-variable isolation ("pivot vs load"), and evaluates exact
  // Genesis-declared physical tolerances without altering units or inventing tolerances.
  static bool AuditJointControlExperiment(const GenesisAuditCase& audit_case,
                                          const GenesisTrace& baseline,
                                          const GenesisTrace& candidate,
                                          GenesisAuditReport& out_report,
                                          std::string& preflight_error);

  static std::string SerializeReportJson(const GenesisAuditReport& report, int indent = 2);
  static std::string RenderReportMarkdown(const GenesisAuditReport& report);
};

} // namespace replaydelta::adapters::genesis

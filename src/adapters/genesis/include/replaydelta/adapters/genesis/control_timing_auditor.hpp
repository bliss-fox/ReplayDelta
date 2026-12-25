#pragma once

#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::adapters::genesis {

inline constexpr std::string_view kTimingCaseSchemaVersion = "rd.timing.case.v1";
inline constexpr std::string_view kTimingTraceSchemaVersion = "rd.timing.trace.v1";
inline constexpr std::string_view kTimingReportSchemaVersion = "rd.timing.report.v1";

enum class TimingAuditVerdict {
  CleanComparable,
  SuspendedInputMismatch,
  IncompleteEvidence,
  TimingViolated,
  EnergyBalanceViolated,
  TimingAndEnergyViolated,
  FixedConditionViolated,
  PreflightError
};

std::string_view to_string(TimingAuditVerdict v);
int timing_verdict_exit_code(TimingAuditVerdict v);

struct TimingRunHeader {
  std::string schema_version;
  QualificationLevel qualification_level{QualificationLevel::LevelB_FullInitialRerun};
  std::string run_id;
  std::string build_id;
  std::string loaded_artifact_sha256; // 64 lowercase hex chars (TraceDesk client contract)
  std::string rule_version;           // e.g. "delay-v1"
  std::string input_id;               // e.g. "fixed-A"
  std::string input_sha256;
  std::string clock_id;               // e.g. "physics-250us"
  uint64_t physics_step_us{250};
  uint64_t scan_period_steps{16};
  uint64_t expected_delay_steps{1};
  std::string initial_state_id;
  std::string checkpoint_ref;
  std::optional<uint64_t> checkpoint_step;
  std::string terminal_state;         // e.g. "idle"
  std::vector<std::string> external_commands;
};

struct TimingCommandObservation {
  std::string loop_id;       // e.g. "drive"
  uint64_t scan_index{0};    // e.g. 1
  std::string command_id;    // e.g. "A"
  uint64_t issued_step{0};   // e.g. 16
  std::string event_kind;    // e.g. "actuator.first-use"
  std::optional<uint64_t> effective_step; // nullopt => missing actuator observation!
  bool complete{true};
  std::string raw_locator;

  std::string CanonicalCommandKey() const {
    return loop_id + "/" + std::to_string(scan_index) + "/" + command_id;
  }
};

struct EnergyBalanceSample {
  uint64_t window_end_step{0};
  std::string drive_work;
  std::string load_work;
  std::string delta_mech_energy;
  std::string load_work_target;
  std::string load_work_tol;
  std::string energy_residual_budget;
  std::string unit{"J"};
  std::string raw_locator;
};

struct TimingTrace {
  TimingRunHeader header;
  std::vector<TimingCommandObservation> observations;
  std::optional<EnergyBalanceSample> energy_sample;
  bool has_cycle_end_marker{false};
  bool cycle_end_aborted{false};
  bool has_truncated_tail{false};
  std::string trace_sha256;
};

struct TimingAuditCase {
  std::string schema_version;
  std::string case_id;
  std::string description;
  QualificationLevel required_qualification_level{QualificationLevel::LevelB_FullInitialRerun};
  std::string matcher_key{"command"}; // Strictly "command" or "command+step"
  std::string baseline_trace_path;
  std::string candidate_trace_path;

  std::string case_sha256;
  std::filesystem::path resolved_baseline_path;
  std::filesystem::path resolved_candidate_path;
};

struct TimingFinding {
  std::string finding_id;
  std::string side;     // "Baseline" | "Candidate" | "Joint"
  std::string category;
  // Categories:
  // - "ExternalInputMismatch"
  // - "FixedConditionDivergence"
  // - "TimingViolation"
  // - "MissingActuatorObservation"
  // - "MissingEvidenceUnknownSpan"
  // - "EnergyResidualExceeded"
  // - "LoadWorkOutOfTolerance"
  // - "ComparatorKeySensitivity"
  std::string command_key;
  std::string message;
  std::string raw_locator;
};

struct TimingCommandComparison {
  std::string command_key;
  uint64_t issued_step{0};
  uint64_t expected_effective_step{0};
  std::optional<uint64_t> baseline_effective_step;
  std::optional<uint64_t> candidate_effective_step;
  std::string match_status;
  // "Matched" | "EffectiveStepShifted" | "MissingObservation" |
  // "UnmatchedExpectedUnderCommandPlusStep" | "UnexpectedObservedUnderCommandPlusStep"
  int64_t step_delta_candidate_minus_baseline{0};
  bool baseline_timing_ok{false};
  bool candidate_timing_ok{false};
};

struct EnergyBalanceEvaluation {
  std::string side;
  std::string unit;
  std::string drive_work;
  std::string load_work;
  std::string delta_mech_energy;
  std::string computed_residual; // drive_work - load_work - delta_mech_energy
  std::string abs_residual;
  std::string residual_budget;
  bool residual_within_budget{false};
  std::string load_work_target;
  std::string load_work_abs_err;
  std::string load_work_tol;
  bool load_work_within_tol{false};
};

// Exact projection compatible with TraceDesk client/src/core/domain.ts:decode()
struct TraceDeskClientObservation {
  std::string id;
  std::string loaded;
  std::string rule;
  std::string input;
  std::string clock;
  std::string command;
  uint64_t issued{0};
  std::string kind;
  std::optional<uint64_t> step;
  bool complete{true};
};

struct TimingAuditReport {
  std::string schema_version{std::string(kTimingReportSchemaVersion)};
  std::string case_id;
  std::string case_sha256;
  std::string description;
  std::string matcher_key;
  QualificationLevel effective_qualification_level{QualificationLevel::LevelB_FullInitialRerun};
  TimingAuditVerdict verdict{TimingAuditVerdict::CleanComparable};
  int exit_code{0};

  std::string baseline_build_id;
  std::string candidate_build_id;
  std::string baseline_trace_sha256;
  std::string candidate_trace_sha256;
  std::string input_sha256;

  bool terminal_states_identical{false};
  std::string baseline_terminal_state;
  std::string candidate_terminal_state;
  bool inputs_comparable{true};
  bool baseline_timing_all_ok{true};
  bool candidate_timing_all_ok{true};
  bool baseline_energy_observed{false};
  bool candidate_energy_observed{false};
  bool baseline_energy_ok{false};
  bool candidate_energy_ok{false};

  std::vector<TimingCommandComparison> command_comparisons;
  std::vector<EnergyBalanceEvaluation> energy_evaluations;
  std::vector<TimingFinding> findings;
  std::vector<TraceDeskClientObservation> tracedesk_observations;
  std::string authority_boundary_note;
  std::string recommended_next_experiment;
};

class ControlTimingAuditor {
public:
  static bool LoadCase(const std::filesystem::path& case_json_path,
                       TimingAuditCase& out_case,
                       std::string& error);

  static bool LoadTraceJsonl(const std::filesystem::path& trace_path,
                             TimingTrace& out_trace,
                             std::string& error);

  static bool Audit(const TimingAuditCase& audit_case,
                    const TimingTrace& baseline,
                    const TimingTrace& candidate,
                    TimingAuditReport& out_report,
                    std::string& preflight_error);

  static std::string SerializeReportJson(const TimingAuditReport& report, int indent = 2);
  static std::string RenderReportMarkdown(const TimingAuditReport& report);
};

} // namespace replaydelta::adapters::genesis

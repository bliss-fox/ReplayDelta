#pragma once

#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::adapters::orderbook {

inline constexpr int64_t kMaxSafePrice = std::numeric_limits<int32_t>::max();
inline constexpr int64_t kMaxSafeQty = std::numeric_limits<int32_t>::max();

inline constexpr std::string_view kCaseSchemaVersion = "rd.case.v1";
inline constexpr std::string_view kExecSchemaVersion = "rd.exec.v1";
inline constexpr std::string_view kReportSchemaVersion = "rd.report.v1";

enum class InitialStateKind {
  EmptyBook,
  SnapshotRef
};

enum class InputCodec {
  RdOrderMcapV1
};

enum class ReadOrder {
  FileOrder,
  LogTimeOrder,
  BizSeqOrder
};

enum class ClockMode {
  RecordedLogNs,
  FixedStep
};

enum class CommandType {
  NewLimit,
  Cancel,
  Checkpoint,
  Restore
};

enum class OrderSide {
  Buy,
  Sell,
  None
};

enum class RunSide {
  Baseline,
  Candidate
};

enum class TraceEventKind {
  OrderAccepted,
  OrderRejected,
  Trade,
  OrderCancelled,
  BookDiagnostic
};

enum class CommandEndStatus {
  Completed,
  Rejected,
  Aborted,
  MissingEndMarker
};

enum class SamplePoint {
  AfterCommand,
  AfterRestore,
  EndOfRun
};

enum class VisibilityScope {
  TotalsOnly,
  FullQueueOrder
};

enum class QueueOrderComparisonStatus {
  Matched,
  Diverged,
  UnknownTotalsOnly,
  NotSampled
};

enum class RepeatabilityStatus {
  NotChecked,
  Passed,
  Failed
};

enum class ConservationStatus {
  Satisfied,
  Violated,
  Indeterminate
};

enum class PrefixInputStatus {
  AllObservedMatch,
  PrefixInputMismatch,
  UnreadableInput
};

enum class EvidenceCompleteness {
  Complete,
  IncompleteEvidence
};

enum class ComparabilityVerdict {
  Comparable,
  InputOrderMismatch,
  IncompleteEvidence,
  InputMismatchAndIncompleteEvidence,
  SelfRepeatabilityFailed
};

enum class AttributionStatus {
  ComparableMatch,
  ComparableDivergence,
  SuspendedInputMismatch,
  InsufficientEvidence,
  InputMismatchAndInsufficientEvidence,
  BothBuildsViolatedInvariant,
  SingleBuildViolatedInvariant,
  SuspendedNonDeterministic
};

enum class UnknownReason {
  NoMessageIndex,
  TruncatedTail,
  MissingEndMarker,
  AbortedCommand
};

enum class InvariantViolationKind {
  FifoPriorityViolation,
  ConservationViolation,
  PriceRuleViolation,
  CancelCompletenessViolation,
  UnexpectedBookState,
  ProRataFormulaViolation
};

enum class SlotStatus {
  Matched,
  ValidZeroOutput,
  InputMismatch,
  OutputDiverged,
  IncompleteOrUnknown
};

std::string_view to_string(InitialStateKind v);
std::string_view to_string(InputCodec v);
std::string_view to_string(ReadOrder v);
std::string_view to_string(ClockMode v);
std::string_view to_string(CommandType v);
std::string_view to_string(OrderSide v);
std::string_view to_string(RunSide v);
std::string_view to_string(TraceEventKind v);
std::string_view to_string(CommandEndStatus v);
std::string_view to_string(SamplePoint v);
std::string_view to_string(VisibilityScope v);
std::string_view to_string(QueueOrderComparisonStatus v);
std::string_view to_string(RepeatabilityStatus v);
std::string_view to_string(ConservationStatus v);
std::string_view to_string(PrefixInputStatus v);
std::string_view to_string(EvidenceCompleteness v);
std::string_view to_string(ComparabilityVerdict v);
std::string_view to_string(AttributionStatus v);
std::string_view to_string(UnknownReason v);
std::string_view to_string(InvariantViolationKind v);
std::string_view to_string(SlotStatus v);

std::optional<InitialStateKind> parse_initial_state_kind(std::string_view s);
std::optional<InputCodec> parse_input_codec(std::string_view s);
std::optional<ReadOrder> parse_read_order(std::string_view s);
std::optional<ClockMode> parse_clock_mode(std::string_view s);
std::optional<CommandType> parse_command_type(std::string_view s);
std::optional<OrderSide> parse_order_side(std::string_view s);
std::optional<RunSide> parse_run_side(std::string_view s);
std::optional<TraceEventKind> parse_trace_event_kind(std::string_view s);
std::optional<CommandEndStatus> parse_command_end_status(std::string_view s);
std::optional<SamplePoint> parse_sample_point(std::string_view s);
std::optional<VisibilityScope> parse_visibility_scope(std::string_view s);
std::optional<QueueOrderComparisonStatus> parse_queue_order_comparison_status(std::string_view s);
std::optional<RepeatabilityStatus> parse_repeatability_status(std::string_view s);
std::optional<ConservationStatus> parse_conservation_status(std::string_view s);
std::optional<PrefixInputStatus> parse_prefix_input_status(std::string_view s);
std::optional<EvidenceCompleteness> parse_evidence_completeness(std::string_view s);
std::optional<ComparabilityVerdict> parse_comparability_verdict(std::string_view s);
std::optional<AttributionStatus> parse_attribution_status(std::string_view s);
std::optional<UnknownReason> parse_unknown_reason(std::string_view s);
std::optional<InvariantViolationKind> parse_invariant_violation_kind(std::string_view s);
std::optional<SlotStatus> parse_slot_status(std::string_view s);

int attribution_exit_code(AttributionStatus status);
bool is_valid_engine_id(std::string_view engine_id);
bool is_valid_rule_version(std::string_view rule_version);
bool is_valid_pro_rata_rounding_policy(std::string_view policy);
bool is_valid_fault_profile(std::string_view fault_profile);
bool is_valid_sha256_hex(std::string_view hex);

struct SideConfig {
  std::string engine_id;
  std::string rule_version{"price_time_fifo_v1"};
  ReadOrder read_order{ReadOrder::FileOrder};
  ClockMode clock_mode{ClockMode::RecordedLogNs};
  uint64_t rng_seed{0};
  std::string fault_profile{"none"};
  bool sample_full_queue{true};
  std::string pro_rata_rounding_policy;

  bool operator==(const SideConfig&) const = default;
};

struct CaseManifest {
  std::string schema_version;
  std::string case_id;
  std::string description;
  InitialStateKind initial_state_kind{InitialStateKind::EmptyBook};
  std::string input_archive_path;
  std::string input_sha256;
  std::string input_channel;
  InputCodec input_codec{InputCodec::RdOrderMcapV1};
  SideConfig baseline_spec;
  SideConfig candidate_spec;
  std::vector<std::string> declared_varied_keys;
  std::vector<std::string> expected_invariants;

  // Derived fields (not part of frozen input JSON)
  std::string case_sha256;
  std::filesystem::path resolved_input_path;
};

struct BuildMetadata {
  std::string git_commit;
  std::string compiler_ver;
  std::string cpp_std;
  std::string build_config;
  std::string engine_id;
  std::string rule_version;

  bool operator==(const BuildMetadata&) const = default;
};

struct OrderCommand {
  uint64_t input_pos{0};
  uint64_t biz_seq{0};
  std::string order_id;
  CommandType cmd_type{CommandType::NewLimit};
  OrderSide side{OrderSide::None};
  int64_t price_ticks{0};
  int64_t qty_lots{0};
  uint64_t raw_log_ns{0};
  uint32_t raw_mcap_seq{0};
  std::string raw_locator;

  bool operator==(const OrderCommand&) const = default;
};

struct TraceEvent {
  RunSide run_side{RunSide::Baseline};
  uint64_t input_pos{0};
  uint32_t output_ordinal{0};
  uint64_t biz_seq{0};
  TraceEventKind event_kind{TraceEventKind::BookDiagnostic};
  std::string subject_order_id;
  std::string counterparty_order_id;
  int64_t price_ticks{0};
  int64_t qty_lots{0};
  std::string detail;
  std::string raw_locator;

  bool operator==(const TraceEvent&) const = default;
};

struct CommandEndMarker {
  uint64_t input_pos{0};
  uint64_t biz_seq{0};
  CommandEndStatus end_status{CommandEndStatus::Completed};
  uint32_t emitted_event_count{0};
  std::string source_read_status{"ok"};

  bool operator==(const CommandEndMarker&) const = default;
};

struct RestingOrderEntry {
  std::string order_id;
  uint64_t biz_seq{0};
  int64_t active_qty{0};

  bool operator==(const RestingOrderEntry&) const = default;
};

struct PriceLevelSnapshot {
  int64_t price_ticks{0};
  int64_t total_qty{0};
  std::vector<RestingOrderEntry> orders;

  bool operator==(const PriceLevelSnapshot&) const = default;
};

struct StateSample {
  SamplePoint sample_point{SamplePoint::EndOfRun};
  uint64_t after_input_pos{0};
  VisibilityScope visibility_scope{VisibilityScope::FullQueueOrder};
  int64_t total_bid_qty{0};
  int64_t total_ask_qty{0};
  std::vector<PriceLevelSnapshot> bid_queue_levels;
  std::vector<PriceLevelSnapshot> ask_queue_levels;
  std::map<std::string, int64_t> reported_active_qty_by_order;
  std::map<std::string, int64_t> raw_open_qty_by_order;

  bool operator==(const StateSample&) const = default;
};

struct ExecutionRecord {
  std::string schema_version{std::string(kExecSchemaVersion)};
  std::string case_id;
  std::string input_sha256;
  BuildMetadata build_info;
  SideConfig effective_config;
  bool mcap_read_ok{true};
  std::string mcap_read_error;
  bool has_clean_eof_summary{false};
  bool has_truncated_tail{false};
  std::vector<OrderCommand> actual_consumed_sequence;
  std::vector<TraceEvent> events;
  std::vector<CommandEndMarker> end_markers;
  std::vector<StateSample> state_samples;
  std::map<std::string, int64_t> order_reported_active_qty;
  std::map<std::string, int64_t> order_raw_open_qty;
  RepeatabilityStatus repeatability_status{RepeatabilityStatus::NotChecked};
};

struct OrderAccounting {
  std::string order_id;
  uint64_t biz_seq{0};
  bool accepted{false};
  std::string reject_reason;
  int64_t q_accepted{0};
  int64_t q_filled{0};
  int64_t q_cancelled{0};
  int64_t reported_active_qty{0};
  int64_t independent_active_qty{0};
  int64_t raw_open_qty{0};
  ConservationStatus conservation_status{ConservationStatus::Indeterminate};
  bool cancel_completeness_ok{true};
  std::string mapping_discrepancy_note;

  bool operator==(const OrderAccounting&) const = default;
};

struct UnknownSpan {
  std::string finding_id;
  std::string side;
  uint64_t start_pos{1};
  uint64_t end_pos{1};
  UnknownReason reason{UnknownReason::MissingEndMarker};
  std::string detail;
  std::string raw_locator;

  bool operator==(const UnknownSpan&) const = default;
};

struct InvariantViolation {
  std::string finding_id;
  RunSide run_side{RunSide::Baseline};
  InvariantViolationKind kind{InvariantViolationKind::UnexpectedBookState};
  uint64_t input_pos{0};
  uint64_t biz_seq{0};
  std::string order_id;
  std::string message;
  std::string raw_locator;
  std::optional<OrderAccounting> accounting_snapshot;

  bool operator==(const InvariantViolation&) const = default;
};

struct InputDiff {
  std::string finding_id;
  uint64_t input_pos{0};
  OrderCommand baseline_cmd;
  OrderCommand candidate_cmd;
  std::string baseline_locator;
  std::string candidate_locator;

  bool operator==(const InputDiff&) const = default;
};

struct ObservableDiff {
  std::string finding_id;
  uint64_t input_pos{0};
  uint32_t output_ordinal{0};
  std::string field_name;
  std::string baseline_value;
  std::string candidate_value;
  std::vector<std::string> context_before;
  std::vector<std::string> context_after;
  std::string baseline_locator;
  std::string candidate_locator;

  bool operator==(const ObservableDiff&) const = default;
};

struct SideRunMetadata {
  BuildMetadata build_info;
  SideConfig effective_config;
  RepeatabilityStatus repeatability_status{RepeatabilityStatus::NotChecked};
  bool mcap_read_ok{false};
  std::string mcap_read_error;
  bool has_clean_eof_summary{false};
  bool has_truncated_tail{false};
  std::string exec_path;

  bool operator==(const SideRunMetadata&) const = default;
};

struct AlignedSlot {
  uint64_t input_pos{0};
  SlotStatus slot_status{SlotStatus::Matched};
  bool valid_zero_output{false};
  bool in_observed_prefix{false};

  std::optional<OrderCommand> baseline_cmd;
  std::vector<TraceEvent> baseline_events;
  std::optional<CommandEndMarker> baseline_end_marker;

  std::optional<OrderCommand> candidate_cmd;
  std::vector<TraceEvent> candidate_events;
  std::optional<CommandEndMarker> candidate_end_marker;

  std::vector<std::string> notes;

  bool operator==(const AlignedSlot&) const = default;
};

struct RepeatabilityConflict {
  std::string finding_id;
  RunSide run_side{RunSide::Baseline};
  std::string run1_path;
  std::string run2_path;
  std::string field_name;
  std::string run1_summary;
  std::string run2_summary;
  std::optional<uint64_t> input_pos;
  std::optional<uint32_t> output_ordinal;
  std::string run1_locator;
  std::string run2_locator;

  bool operator==(const RepeatabilityConflict&) const = default;
};

struct ReportModel {
  std::string schema_version{std::string(kReportSchemaVersion)};
  std::string case_id;
  std::string case_sha256;
  std::string input_sha256;
  std::string description;
  std::vector<std::string> declared_varied_keys;
  std::vector<std::string> expected_invariants;

  std::string baseline_exec_path;
  std::string candidate_exec_path;
  SideRunMetadata baseline_meta;
  SideRunMetadata candidate_meta;

  PrefixInputStatus prefix_input_status{PrefixInputStatus::AllObservedMatch};
  EvidenceCompleteness evidence_completeness{EvidenceCompleteness::Complete};
  uint64_t observed_prefix_start{0};
  uint64_t observed_prefix_end{0};
  QueueOrderComparisonStatus queue_order_comparison_status{QueueOrderComparisonStatus::NotSampled};
  ComparabilityVerdict comparability_verdict{ComparabilityVerdict::Comparable};
  AttributionStatus attribution_status{AttributionStatus::ComparableMatch};
  int exit_code{0};

  std::optional<InputDiff> first_input_diff;
  std::optional<ObservableDiff> first_observable_diff;
  std::vector<UnknownSpan> unknown_intervals;
  std::vector<OrderAccounting> baseline_accounting;
  std::vector<OrderAccounting> candidate_accounting;
  std::vector<InvariantViolation> baseline_violations;
  std::vector<InvariantViolation> candidate_violations;
  std::vector<AlignedSlot> aligned_slots;
  std::string recommended_next_experiment;
  std::string exploration_boundary_note;
  std::vector<RepeatabilityConflict> repeatability_conflicts;
};

} // namespace replaydelta::adapters::orderbook

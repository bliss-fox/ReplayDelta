#include "replaydelta/core/model/types.hpp"

#include <cctype>

namespace replaydelta::core {

std::string_view to_string(InitialStateKind v) {
  switch (v) {
    case InitialStateKind::EmptyBook: return "EmptyBook";
    case InitialStateKind::SnapshotRef: return "SnapshotRef";
  }
  return "Unknown";
}

std::string_view to_string(InputCodec v) {
  switch (v) {
    case InputCodec::LegacyCrossTextV1: return "legacy_cross_text_v1";
    case InputCodec::RdOrderMcapV1: return "rd_order_mcap_v1";
  }
  return "Unknown";
}

std::string_view to_string(ReadOrder v) {
  switch (v) {
    case ReadOrder::FileOrder: return "FileOrder";
    case ReadOrder::LogTimeOrder: return "LogTimeOrder";
    case ReadOrder::BizSeqOrder: return "BizSeqOrder";
  }
  return "Unknown";
}

std::string_view to_string(ClockMode v) {
  switch (v) {
    case ClockMode::RecordedLogNs: return "RecordedLogNs";
    case ClockMode::FixedStep: return "FixedStep";
  }
  return "Unknown";
}

std::string_view to_string(CommandType v) {
  switch (v) {
    case CommandType::NewLimit: return "NewLimit";
    case CommandType::Cancel: return "Cancel";
    case CommandType::Checkpoint: return "Checkpoint";
    case CommandType::Restore: return "Restore";
  }
  return "Unknown";
}

std::string_view to_string(OrderSide v) {
  switch (v) {
    case OrderSide::Buy: return "Buy";
    case OrderSide::Sell: return "Sell";
    case OrderSide::None: return "None";
  }
  return "Unknown";
}

std::string_view to_string(RunSide v) {
  switch (v) {
    case RunSide::Baseline: return "Baseline";
    case RunSide::Candidate: return "Candidate";
  }
  return "Unknown";
}

std::string_view to_string(TraceEventKind v) {
  switch (v) {
    case TraceEventKind::OrderAccepted: return "OrderAccepted";
    case TraceEventKind::OrderRejected: return "OrderRejected";
    case TraceEventKind::Trade: return "Trade";
    case TraceEventKind::OrderCancelled: return "OrderCancelled";
    case TraceEventKind::BookDiagnostic: return "BookDiagnostic";
  }
  return "Unknown";
}

std::string_view to_string(CommandEndStatus v) {
  switch (v) {
    case CommandEndStatus::Completed: return "Completed";
    case CommandEndStatus::Rejected: return "Rejected";
    case CommandEndStatus::Aborted: return "Aborted";
    case CommandEndStatus::MissingEndMarker: return "MissingEndMarker";
  }
  return "Unknown";
}

std::string_view to_string(SamplePoint v) {
  switch (v) {
    case SamplePoint::AfterCommand: return "AfterCommand";
    case SamplePoint::AfterRestore: return "AfterRestore";
    case SamplePoint::EndOfRun: return "EndOfRun";
  }
  return "Unknown";
}

std::string_view to_string(VisibilityScope v) {
  switch (v) {
    case VisibilityScope::TotalsOnly: return "TotalsOnly";
    case VisibilityScope::FullQueueOrder: return "FullQueueOrder";
  }
  return "Unknown";
}

std::string_view to_string(QueueOrderComparisonStatus v) {
  switch (v) {
    case QueueOrderComparisonStatus::Matched: return "Matched";
    case QueueOrderComparisonStatus::Diverged: return "Diverged";
    case QueueOrderComparisonStatus::UnknownTotalsOnly: return "UnknownTotalsOnly";
    case QueueOrderComparisonStatus::NotSampled: return "NotSampled";
  }
  return "Unknown";
}

std::string_view to_string(RepeatabilityStatus v) {
  switch (v) {
    case RepeatabilityStatus::NotChecked: return "NotChecked";
    case RepeatabilityStatus::Passed: return "Passed";
    case RepeatabilityStatus::Failed: return "Failed";
  }
  return "Unknown";
}

std::string_view to_string(ConservationStatus v) {
  switch (v) {
    case ConservationStatus::Satisfied: return "Satisfied";
    case ConservationStatus::Violated: return "Violated";
    case ConservationStatus::Indeterminate: return "Indeterminate";
  }
  return "Unknown";
}

std::string_view to_string(PrefixInputStatus v) {
  switch (v) {
    case PrefixInputStatus::AllObservedMatch: return "AllObservedMatch";
    case PrefixInputStatus::PrefixInputMismatch: return "PrefixInputMismatch";
    case PrefixInputStatus::UnreadableInput: return "UnreadableInput";
  }
  return "Unknown";
}

std::string_view to_string(EvidenceCompleteness v) {
  switch (v) {
    case EvidenceCompleteness::Complete: return "Complete";
    case EvidenceCompleteness::IncompleteEvidence: return "IncompleteEvidence";
  }
  return "Unknown";
}

std::string_view to_string(ComparabilityVerdict v) {
  switch (v) {
    case ComparabilityVerdict::Comparable: return "Comparable";
    case ComparabilityVerdict::InputOrderMismatch: return "InputOrderMismatch";
    case ComparabilityVerdict::IncompleteEvidence: return "IncompleteEvidence";
    case ComparabilityVerdict::InputMismatchAndIncompleteEvidence: return "InputMismatchAndIncompleteEvidence";
    case ComparabilityVerdict::SelfRepeatabilityFailed: return "SelfRepeatabilityFailed";
  }
  return "Unknown";
}

std::string_view to_string(AttributionStatus v) {
  switch (v) {
    case AttributionStatus::ComparableMatch: return "ComparableMatch";
    case AttributionStatus::ComparableDivergence: return "ComparableDivergence";
    case AttributionStatus::SuspendedInputMismatch: return "SuspendedInputMismatch";
    case AttributionStatus::InsufficientEvidence: return "InsufficientEvidence";
    case AttributionStatus::InputMismatchAndInsufficientEvidence: return "InputMismatchAndInsufficientEvidence";
    case AttributionStatus::BothBuildsViolatedInvariant: return "BothBuildsViolatedInvariant";
    case AttributionStatus::SingleBuildViolatedInvariant: return "SingleBuildViolatedInvariant";
    case AttributionStatus::SuspendedNonDeterministic: return "SuspendedNonDeterministic";
  }
  return "Unknown";
}

std::string_view to_string(UnknownReason v) {
  switch (v) {
    case UnknownReason::NoMessageIndex: return "NoMessageIndex";
    case UnknownReason::TruncatedTail: return "TruncatedTail";
    case UnknownReason::MissingEndMarker: return "MissingEndMarker";
    case UnknownReason::AbortedCommand: return "AbortedCommand";
  }
  return "Unknown";
}

std::string_view to_string(InvariantViolationKind v) {
  switch (v) {
    case InvariantViolationKind::FifoPriorityViolation: return "FifoPriorityViolation";
    case InvariantViolationKind::ConservationViolation: return "ConservationViolation";
    case InvariantViolationKind::PriceRuleViolation: return "PriceRuleViolation";
    case InvariantViolationKind::CancelCompletenessViolation: return "CancelCompletenessViolation";
    case InvariantViolationKind::UnexpectedBookState: return "UnexpectedBookState";
    case InvariantViolationKind::ProRataFormulaViolation: return "ProRataFormulaViolation";
  }
  return "Unknown";
}

std::string_view to_string(SlotStatus v) {
  switch (v) {
    case SlotStatus::Matched: return "Matched";
    case SlotStatus::ValidZeroOutput: return "ValidZeroOutput";
    case SlotStatus::InputMismatch: return "InputMismatch";
    case SlotStatus::OutputDiverged: return "OutputDiverged";
    case SlotStatus::IncompleteOrUnknown: return "IncompleteOrUnknown";
  }
  return "Unknown";
}

std::optional<InitialStateKind> parse_initial_state_kind(std::string_view s) {
  if (s == "EmptyBook") return InitialStateKind::EmptyBook;
  if (s == "SnapshotRef") return InitialStateKind::SnapshotRef;
  return std::nullopt;
}

std::optional<InputCodec> parse_input_codec(std::string_view s) {
  if (s == "legacy_cross_text_v1") return InputCodec::LegacyCrossTextV1;
  if (s == "rd_order_mcap_v1") return InputCodec::RdOrderMcapV1;
  return std::nullopt;
}

std::optional<ReadOrder> parse_read_order(std::string_view s) {
  if (s == "FileOrder") return ReadOrder::FileOrder;
  if (s == "LogTimeOrder") return ReadOrder::LogTimeOrder;
  if (s == "BizSeqOrder") return ReadOrder::BizSeqOrder;
  return std::nullopt;
}

std::optional<ClockMode> parse_clock_mode(std::string_view s) {
  if (s == "RecordedLogNs") return ClockMode::RecordedLogNs;
  if (s == "FixedStep") return ClockMode::FixedStep;
  return std::nullopt;
}

std::optional<CommandType> parse_command_type(std::string_view s) {
  if (s == "NewLimit") return CommandType::NewLimit;
  if (s == "Cancel") return CommandType::Cancel;
  if (s == "Checkpoint") return CommandType::Checkpoint;
  if (s == "Restore") return CommandType::Restore;
  return std::nullopt;
}

std::optional<OrderSide> parse_order_side(std::string_view s) {
  if (s == "Buy") return OrderSide::Buy;
  if (s == "Sell") return OrderSide::Sell;
  if (s == "None") return OrderSide::None;
  return std::nullopt;
}

std::optional<RunSide> parse_run_side(std::string_view s) {
  if (s == "Baseline") return RunSide::Baseline;
  if (s == "Candidate") return RunSide::Candidate;
  return std::nullopt;
}

std::optional<TraceEventKind> parse_trace_event_kind(std::string_view s) {
  if (s == "OrderAccepted") return TraceEventKind::OrderAccepted;
  if (s == "OrderRejected") return TraceEventKind::OrderRejected;
  if (s == "Trade") return TraceEventKind::Trade;
  if (s == "OrderCancelled") return TraceEventKind::OrderCancelled;
  if (s == "BookDiagnostic") return TraceEventKind::BookDiagnostic;
  return std::nullopt;
}

std::optional<CommandEndStatus> parse_command_end_status(std::string_view s) {
  if (s == "Completed") return CommandEndStatus::Completed;
  if (s == "Rejected") return CommandEndStatus::Rejected;
  if (s == "Aborted") return CommandEndStatus::Aborted;
  if (s == "MissingEndMarker") return CommandEndStatus::MissingEndMarker;
  return std::nullopt;
}

std::optional<SamplePoint> parse_sample_point(std::string_view s) {
  if (s == "AfterCommand") return SamplePoint::AfterCommand;
  if (s == "AfterRestore") return SamplePoint::AfterRestore;
  if (s == "EndOfRun") return SamplePoint::EndOfRun;
  return std::nullopt;
}

std::optional<VisibilityScope> parse_visibility_scope(std::string_view s) {
  if (s == "TotalsOnly") return VisibilityScope::TotalsOnly;
  if (s == "FullQueueOrder") return VisibilityScope::FullQueueOrder;
  return std::nullopt;
}

std::optional<QueueOrderComparisonStatus> parse_queue_order_comparison_status(std::string_view s) {
  if (s == "Matched") return QueueOrderComparisonStatus::Matched;
  if (s == "Diverged") return QueueOrderComparisonStatus::Diverged;
  if (s == "UnknownTotalsOnly") return QueueOrderComparisonStatus::UnknownTotalsOnly;
  if (s == "NotSampled") return QueueOrderComparisonStatus::NotSampled;
  return std::nullopt;
}

std::optional<RepeatabilityStatus> parse_repeatability_status(std::string_view s) {
  if (s == "NotChecked") return RepeatabilityStatus::NotChecked;
  if (s == "Passed") return RepeatabilityStatus::Passed;
  if (s == "Failed") return RepeatabilityStatus::Failed;
  return std::nullopt;
}

std::optional<ConservationStatus> parse_conservation_status(std::string_view s) {
  if (s == "Satisfied") return ConservationStatus::Satisfied;
  if (s == "Violated") return ConservationStatus::Violated;
  if (s == "Indeterminate") return ConservationStatus::Indeterminate;
  return std::nullopt;
}

std::optional<PrefixInputStatus> parse_prefix_input_status(std::string_view s) {
  if (s == "AllObservedMatch") return PrefixInputStatus::AllObservedMatch;
  if (s == "PrefixInputMismatch") return PrefixInputStatus::PrefixInputMismatch;
  if (s == "UnreadableInput") return PrefixInputStatus::UnreadableInput;
  return std::nullopt;
}

std::optional<EvidenceCompleteness> parse_evidence_completeness(std::string_view s) {
  if (s == "Complete") return EvidenceCompleteness::Complete;
  if (s == "IncompleteEvidence") return EvidenceCompleteness::IncompleteEvidence;
  return std::nullopt;
}

std::optional<ComparabilityVerdict> parse_comparability_verdict(std::string_view s) {
  if (s == "Comparable") return ComparabilityVerdict::Comparable;
  if (s == "InputOrderMismatch") return ComparabilityVerdict::InputOrderMismatch;
  if (s == "IncompleteEvidence") return ComparabilityVerdict::IncompleteEvidence;
  if (s == "InputMismatchAndIncompleteEvidence") return ComparabilityVerdict::InputMismatchAndIncompleteEvidence;
  if (s == "SelfRepeatabilityFailed") return ComparabilityVerdict::SelfRepeatabilityFailed;
  return std::nullopt;
}

std::optional<AttributionStatus> parse_attribution_status(std::string_view s) {
  if (s == "ComparableMatch") return AttributionStatus::ComparableMatch;
  if (s == "ComparableDivergence") return AttributionStatus::ComparableDivergence;
  if (s == "SuspendedInputMismatch") return AttributionStatus::SuspendedInputMismatch;
  if (s == "InsufficientEvidence") return AttributionStatus::InsufficientEvidence;
  if (s == "InputMismatchAndInsufficientEvidence") return AttributionStatus::InputMismatchAndInsufficientEvidence;
  if (s == "BothBuildsViolatedInvariant") return AttributionStatus::BothBuildsViolatedInvariant;
  if (s == "SingleBuildViolatedInvariant") return AttributionStatus::SingleBuildViolatedInvariant;
  if (s == "SuspendedNonDeterministic") return AttributionStatus::SuspendedNonDeterministic;
  return std::nullopt;
}

std::optional<UnknownReason> parse_unknown_reason(std::string_view s) {
  if (s == "NoMessageIndex") return UnknownReason::NoMessageIndex;
  if (s == "TruncatedTail") return UnknownReason::TruncatedTail;
  if (s == "MissingEndMarker") return UnknownReason::MissingEndMarker;
  if (s == "AbortedCommand") return UnknownReason::AbortedCommand;
  return std::nullopt;
}

std::optional<InvariantViolationKind> parse_invariant_violation_kind(std::string_view s) {
  if (s == "FifoPriorityViolation") return InvariantViolationKind::FifoPriorityViolation;
  if (s == "ConservationViolation") return InvariantViolationKind::ConservationViolation;
  if (s == "PriceRuleViolation") return InvariantViolationKind::PriceRuleViolation;
  if (s == "CancelCompletenessViolation") return InvariantViolationKind::CancelCompletenessViolation;
  if (s == "UnexpectedBookState") return InvariantViolationKind::UnexpectedBookState;
  if (s == "ProRataFormulaViolation") return InvariantViolationKind::ProRataFormulaViolation;
  return std::nullopt;
}

std::optional<SlotStatus> parse_slot_status(std::string_view s) {
  if (s == "Matched") return SlotStatus::Matched;
  if (s == "ValidZeroOutput") return SlotStatus::ValidZeroOutput;
  if (s == "InputMismatch") return SlotStatus::InputMismatch;
  if (s == "OutputDiverged") return SlotStatus::OutputDiverged;
  if (s == "IncompleteOrUnknown") return SlotStatus::IncompleteOrUnknown;
  return std::nullopt;
}

int attribution_exit_code(AttributionStatus status) {
  switch (status) {
    case AttributionStatus::ComparableMatch: return 0;
    case AttributionStatus::ComparableDivergence: return 10;
    case AttributionStatus::SuspendedInputMismatch: return 11;
    case AttributionStatus::InsufficientEvidence: return 12;
    case AttributionStatus::InputMismatchAndInsufficientEvidence: return 13;
    case AttributionStatus::BothBuildsViolatedInvariant: return 14;
    case AttributionStatus::SingleBuildViolatedInvariant: return 14;
    case AttributionStatus::SuspendedNonDeterministic: return 15;
  }
  return 2;
}

bool is_valid_engine_id(std::string_view engine_id) {
  return engine_id == "liquibook_v2" || engine_id == "reference_book";
}

bool is_valid_rule_version(std::string_view rule_version) {
  return rule_version == "price_time_fifo_v1" || rule_version == "pro_rata_by_resting_v1";
}

bool is_valid_pro_rata_rounding_policy(std::string_view policy) {
  return policy.empty() ||
         policy == "floor_plus_fifo_remainder" ||
         policy == "largest_remainder_fifo_tie";
}

bool is_valid_fault_profile(std::string_view fault_profile) {
  return fault_profile == "none" ||
         fault_profile == "trust-raw-open-qty-after-cancel" ||
         fault_profile == "swap-first-two-buyers" ||
         fault_profile == "abort-before-endmarker-at-pos-3" ||
         fault_profile == "pro-rata-equal-split" ||
         fault_profile == "corrupt-snapshot-swap-first-two-buyers";
}

bool is_valid_sha256_hex(std::string_view hex) {
  if (hex.size() != 64) {
    return false;
  }
  for (const char ch : hex) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    const bool is_digit = (uch >= '0' && uch <= '9');
    const bool is_lower_hex = (uch >= 'a' && uch <= 'f');
    if (!is_digit && !is_lower_hex) {
      return false;
    }
  }
  return true;
}

} // namespace replaydelta::core

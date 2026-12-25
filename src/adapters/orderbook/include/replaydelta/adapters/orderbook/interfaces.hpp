#pragma once

#include "replaydelta/adapters/orderbook/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace replaydelta::adapters::orderbook {

struct OrderBookStepResult {
  CommandEndStatus end_status{CommandEndStatus::Completed};
  std::vector<TraceEvent> events;
  std::string diagnostic;

  bool operator==(const OrderBookStepResult&) const = default;
};

class IOrderBookAdapter {
public:
  virtual ~IOrderBookAdapter() = default;
  virtual std::string EngineId() const = 0;
  virtual OrderBookStepResult ApplyCommand(const OrderCommand& cmd, RunSide run_side) = 0;
  virtual StateSample CaptureStateSample(SamplePoint point,
                                         uint64_t after_input_pos,
                                         VisibilityScope requested_scope) const = 0;
};

enum class ArchiveErrorKind {
  None,
  ContainerOrIndexError,
  ValidationError
};

struct ArchiveReadResult {
  bool mcap_read_ok{false};
  ArchiveErrorKind error_kind{ArchiveErrorKind::None};
  std::string error_code;
  std::string mcap_read_error;
  std::vector<OrderCommand> commands;
};

class IInputArchiveReader {
public:
  virtual ~IInputArchiveReader() = default;
  virtual ArchiveReadResult ReadCommands(const CaseManifest& manifest, ReadOrder read_order) = 0;
};

struct InvariantEvaluationResult {
  std::vector<OrderAccounting> order_accountings;
  std::vector<InvariantViolation> violations;
};

class IInvariantEvaluator {
public:
  virtual ~IInvariantEvaluator() = default;
  virtual InvariantEvaluationResult Evaluate(
      const ExecutionRecord& record,
      const std::vector<UnknownSpan>& side_unknown_spans) const = 0;
};

} // namespace replaydelta::adapters::orderbook

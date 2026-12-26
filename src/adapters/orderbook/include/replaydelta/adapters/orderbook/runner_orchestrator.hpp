#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"
#include "replaydelta/adapters/orderbook/types.hpp"

#include <string>
#include <vector>

namespace replaydelta::adapters::orderbook {

struct RunnerResult {
  int exit_code{0};
  bool preflight_failed{false};
  bool simulated_abort{false};
  std::string error_message;
  ExecutionRecord record;
};

class RunnerOrchestrator {
public:
  // Executes an in-memory sequence of commands through an adapter with identical
  // RoundingPolicyRequired, fault-profile abort, CommandEndMarker, and EndOfRun sampling logic.
  RunnerResult RunCommands(const CaseManifest& manifest,
                           RunSide run_side,
                           const SideConfig& effective_config,
                           const BuildMetadata& build_info,
                           const std::vector<OrderCommand>& commands,
                           IOrderBookAdapter& adapter,
                           bool sort_by_read_order = false) const;

  RunnerResult Run(const CaseManifest& manifest,
                   RunSide run_side,
                   const SideConfig& effective_config,
                   const BuildMetadata& build_info,
                   IInputArchiveReader& archive_reader,
                   IOrderBookAdapter& adapter) const;
};

} // namespace replaydelta::adapters::orderbook

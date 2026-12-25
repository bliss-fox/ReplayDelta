#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"
#include "replaydelta/adapters/orderbook/types.hpp"

#include <string>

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
  RunnerResult Run(const CaseManifest& manifest,
                   RunSide run_side,
                   const SideConfig& effective_config,
                   const BuildMetadata& build_info,
                   IInputArchiveReader& archive_reader,
                   IOrderBookAdapter& adapter) const;
};

} // namespace replaydelta::adapters::orderbook

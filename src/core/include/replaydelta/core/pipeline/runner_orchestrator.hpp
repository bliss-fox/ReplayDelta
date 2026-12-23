#pragma once

#include "replaydelta/core/interfaces/i_execution_record_sink.hpp"
#include "replaydelta/core/interfaces/i_input_archive_reader.hpp"
#include "replaydelta/core/interfaces/i_order_book_adapter.hpp"
#include "replaydelta/core/model/types.hpp"

#include <string>

namespace replaydelta::core {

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
                   IOrderBookAdapter& adapter,
                   IExecutionRecordSink& sink) const;
};

} // namespace replaydelta::core

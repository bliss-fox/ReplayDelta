#pragma once

#include "replaydelta/core/model/types.hpp"

#include <string>

namespace replaydelta::core {

class IExecutionRecordSink {
public:
  virtual ~IExecutionRecordSink() = default;
  virtual void WriteRunHeader(const ExecutionRecord& header_template) = 0;
  virtual void WriteConsumedCommand(const OrderCommand& cmd) = 0;
  virtual void WriteTraceEvent(const TraceEvent& ev) = 0;
  virtual void WriteCommandEndMarker(const CommandEndMarker& marker) = 0;
  virtual void WriteReadDiagnostic(bool mcap_read_ok, const std::string& error_msg) = 0;
  virtual void WriteEndOfRun(const StateSample& final_sample) = 0;
};

} // namespace replaydelta::core

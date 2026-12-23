#pragma once

#include "replaydelta/core/interfaces/i_execution_record_sink.hpp"
#include "replaydelta/core/model/types.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace replaydelta::core {

class ExecutionStreamWriter final : public IExecutionRecordSink {
public:
  explicit ExecutionStreamWriter(const std::filesystem::path& path);
  ~ExecutionStreamWriter() override = default;

  bool IsOpen() const;
  const std::string& LastError() const;

  void WriteRunHeader(const ExecutionRecord& header_template) override;
  void WriteConsumedCommand(const OrderCommand& cmd) override;
  void WriteTraceEvent(const TraceEvent& ev) override;
  void WriteCommandEndMarker(const CommandEndMarker& marker) override;
  void WriteReadDiagnostic(bool mcap_read_ok, const std::string& error_msg) override;
  void WriteEndOfRun(const StateSample& final_sample) override;

private:
  void WriteLine(const std::string& line);

  std::ofstream stream_;
  std::string last_error_;
};

class ExecutionStreamReader {
public:
  static bool Read(const std::filesystem::path& path,
                   ExecutionRecord& out_record,
                   std::string& error);
};

} // namespace replaydelta::core

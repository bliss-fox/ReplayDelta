#include "replaydelta/core/pipeline/execution_stream.hpp"

#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <set>
#include <sstream>
#include <system_error>
#include <vector>

namespace replaydelta::core {

ExecutionStreamWriter::ExecutionStreamWriter(const std::filesystem::path& path) {
  if (path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  stream_.open(path, std::ios::binary | std::ios::trunc);
  if (!stream_.is_open()) {
    last_error_ = "Failed to open execution stream for writing: " + PathToUtf8(path);
  }
}

bool ExecutionStreamWriter::IsOpen() const {
  return stream_.is_open() && !stream_.fail();
}

const std::string& ExecutionStreamWriter::LastError() const {
  return last_error_;
}

void ExecutionStreamWriter::WriteLine(const std::string& line) {
  if (!stream_.is_open()) {
    return;
  }
  stream_.write(line.data(), static_cast<std::streamsize>(line.size()));
  stream_.put('\n');
  stream_.flush();
  if (stream_.fail()) {
    last_error_ = "Failed while writing/flushing execution stream";
  }
}

void ExecutionStreamWriter::WriteRunHeader(const ExecutionRecord& header_template) {
  nlohmann::json j{
      {"record_type", "RunHeader"},
      {"schema_version", header_template.schema_version.empty() ? std::string(kExecSchemaVersion) : header_template.schema_version},
      {"case_id", header_template.case_id},
      {"input_sha256", header_template.input_sha256},
      {"build_info", to_json(header_template.build_info)},
      {"effective_config", to_json(header_template.effective_config)}};
  WriteLine(j.dump());
}

void ExecutionStreamWriter::WriteConsumedCommand(const OrderCommand& cmd) {
  nlohmann::json j{
      {"record_type", "ConsumedCommand"},
      {"command", to_json(cmd)}};
  WriteLine(j.dump());
}

void ExecutionStreamWriter::WriteTraceEvent(const TraceEvent& ev) {
  nlohmann::json j{
      {"record_type", "TraceEvent"},
      {"event", to_json(ev)}};
  WriteLine(j.dump());
}

void ExecutionStreamWriter::WriteCommandEndMarker(const CommandEndMarker& marker) {
  nlohmann::json j{
      {"record_type", "CommandEndMarker"},
      {"marker", to_json(marker)}};
  WriteLine(j.dump());
}

void ExecutionStreamWriter::WriteReadDiagnostic(bool mcap_read_ok, const std::string& error_msg) {
  nlohmann::json j{
      {"record_type", "ReadDiagnostic"},
      {"mcap_read_ok", mcap_read_ok},
      {"mcap_read_error", error_msg}};
  WriteLine(j.dump());
}

void ExecutionStreamWriter::WriteEndOfRun(const StateSample& final_sample) {
  nlohmann::json j{
      {"record_type", "EndOfRun"},
      {"sample", to_json(final_sample)}};
  WriteLine(j.dump());
}

bool ExecutionStreamReader::Read(const std::filesystem::path& path,
                                 ExecutionRecord& out_record,
                                 std::string& error) {
  out_record = ExecutionRecord{};
  out_record.mcap_read_ok = true;

  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open execution stream for reading: " + PathToUtf8(path);
    return false;
  }

  std::vector<std::string> lines;
  std::string line;
  while (std::getline(ifs, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    lines.push_back(std::move(line));
  }
  if (ifs.bad()) {
    error = "I/O error while reading execution stream: " + PathToUtf8(path);
    return false;
  }

  const std::string exec_filename = PathFilenameUtf8(path);
  bool saw_run_header = false;
  bool saw_end_of_run = false;
  std::set<uint64_t> seen_marker_positions;

  auto has_non_empty_after = [&lines](size_t idx) -> bool {
    for (size_t k = idx + 1; k < lines.size(); ++k) {
      if (!lines[k].empty()) {
        return true;
      }
    }
    return false;
  };

  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string& raw = lines[i];
    if (raw.empty()) {
      continue;
    }
    const size_t line_no = i + 1;

    nlohmann::json j;
    try {
      j = nlohmann::json::parse(raw);
    } catch (const std::exception& ex) {
      if (!has_non_empty_after(i)) {
        if (!saw_run_header) {
          error = "Truncated execution stream without RunHeader at line " + std::to_string(line_no) + ": " + ex.what();
          return false;
        }
        out_record.has_truncated_tail = true;
        out_record.has_clean_eof_summary = false;
        break;
      }
      error = "Corrupted JSON line in middle of execution stream at line " + std::to_string(line_no) + ": " + ex.what();
      return false;
    }

    if (!j.is_object()) {
      error = "Execution stream line is not a JSON object at line " + std::to_string(line_no);
      return false;
    }

    auto rt_it = j.find("record_type");
    if (rt_it == j.end() || !rt_it->is_string()) {
      error = "Missing or invalid record_type at line " + std::to_string(line_no);
      return false;
    }
    const std::string record_type = rt_it->get<std::string>();

    if (saw_end_of_run) {
      error = "Unexpected record '" + record_type + "' after EndOfRun at line " +
              std::to_string(line_no);
      return false;
    }

    if (record_type == "RunHeader") {
      if (saw_run_header) {
        error = "Duplicate RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("schema_version") || !j.at("schema_version").is_string()) {
        error = "RunHeader missing schema_version at line " + std::to_string(line_no);
        return false;
      }
      const std::string sv = j.at("schema_version").get<std::string>();
      if (sv != kExecSchemaVersion) {
        error = "Unsupported execution stream schema_version: " + sv;
        return false;
      }
      if (!j.contains("case_id") || !j.at("case_id").is_string() ||
          !j.contains("input_sha256") || !j.at("input_sha256").is_string() ||
          !j.contains("build_info") || !j.contains("effective_config")) {
        error = "Incomplete RunHeader at line " + std::to_string(line_no);
        return false;
      }
      out_record.schema_version = sv;
      out_record.case_id = j.at("case_id").get<std::string>();
      out_record.input_sha256 = j.at("input_sha256").get<std::string>();
      std::string sub_err;
      if (!from_json(j.at("build_info"), out_record.build_info, sub_err)) {
        error = "Invalid RunHeader.build_info at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      if (!from_json(j.at("effective_config"), out_record.effective_config, sub_err)) {
        error = "Invalid RunHeader.effective_config at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      saw_run_header = true;
    } else if (record_type == "ConsumedCommand") {
      if (!saw_run_header) {
        error = "ConsumedCommand before RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("command")) {
        error = "ConsumedCommand missing command at line " + std::to_string(line_no);
        return false;
      }
      OrderCommand cmd;
      std::string sub_err;
      if (!from_json(j.at("command"), cmd, sub_err)) {
        error = "Invalid ConsumedCommand at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      out_record.actual_consumed_sequence.push_back(std::move(cmd));
    } else if (record_type == "TraceEvent") {
      if (!saw_run_header) {
        error = "TraceEvent before RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("event")) {
        error = "TraceEvent missing event at line " + std::to_string(line_no);
        return false;
      }
      TraceEvent ev;
      std::string sub_err;
      if (!from_json(j.at("event"), ev, sub_err)) {
        error = "Invalid TraceEvent at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      ev.raw_locator = exec_filename + "#line=" + std::to_string(line_no) +
                       ",input_pos=" + std::to_string(ev.input_pos) +
                       ",output_ordinal=" + std::to_string(ev.output_ordinal);
      out_record.events.push_back(std::move(ev));
    } else if (record_type == "CommandEndMarker") {
      if (!saw_run_header) {
        error = "CommandEndMarker before RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("marker")) {
        error = "CommandEndMarker missing marker at line " + std::to_string(line_no);
        return false;
      }
      CommandEndMarker marker;
      std::string sub_err;
      if (!from_json(j.at("marker"), marker, sub_err)) {
        error = "Invalid CommandEndMarker at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      if (!seen_marker_positions.insert(marker.input_pos).second) {
        error = "Duplicate CommandEndMarker for input_pos=" + std::to_string(marker.input_pos) +
                " at line " + std::to_string(line_no);
        return false;
      }
      out_record.end_markers.push_back(std::move(marker));
    } else if (record_type == "ReadDiagnostic") {
      if (!saw_run_header) {
        error = "ReadDiagnostic before RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("mcap_read_ok") || !j.at("mcap_read_ok").is_boolean()) {
        error = "ReadDiagnostic missing boolean mcap_read_ok at line " + std::to_string(line_no);
        return false;
      }
      out_record.mcap_read_ok = j.at("mcap_read_ok").get<bool>();
      if (j.contains("mcap_read_error") && j.at("mcap_read_error").is_string()) {
        out_record.mcap_read_error = j.at("mcap_read_error").get<std::string>();
      }
    } else if (record_type == "EndOfRun") {
      if (!saw_run_header) {
        error = "EndOfRun before RunHeader at line " + std::to_string(line_no);
        return false;
      }
      if (!j.contains("sample")) {
        error = "EndOfRun missing sample at line " + std::to_string(line_no);
        return false;
      }
      StateSample sample;
      std::string sub_err;
      if (!from_json(j.at("sample"), sample, sub_err)) {
        error = "Invalid EndOfRun.sample at line " + std::to_string(line_no) + ": " + sub_err;
        return false;
      }
      out_record.order_reported_active_qty = sample.reported_active_qty_by_order;
      out_record.order_raw_open_qty = sample.raw_open_qty_by_order;
      out_record.state_samples.push_back(std::move(sample));
      saw_end_of_run = true;
      out_record.has_clean_eof_summary = !out_record.has_truncated_tail;
    } else {
      error = "Unknown record_type '" + record_type + "' at line " + std::to_string(line_no);
      return false;
    }
  }

  if (!saw_run_header) {
    error = "Execution stream contains no RunHeader: " + PathToUtf8(path);
    return false;
  }

  return true;
}

} // namespace replaydelta::core

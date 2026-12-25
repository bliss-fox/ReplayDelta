#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"

#include "replaydelta/core/report/html_report.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <system_error>

namespace replaydelta::protocols::tracedesk {

namespace {

using namespace replaydelta::core;

constexpr uint64_t kMaxJsSafeInt = 9007199254740991ULL;

bool is_lower_hex_sha256(std::string_view s) noexcept {
  if (s.size() != 64) return false;
  for (char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

std::string sanitize_run_id(std::string_view raw,
                            std::string_view suffix,
                            std::string_view fallback) {
  constexpr size_t kMaxRunIdLen = 48;
  const size_t max_prefix = (suffix.size() < kMaxRunIdLen) ? (kMaxRunIdLen - suffix.size()) : 0;
  std::string out;
  out.reserve(kMaxRunIdLen);
  for (char c : raw) {
    if (out.size() >= max_prefix) break;
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (ok) {
      out.push_back(c);
    } else if (!out.empty() && out.back() != '_') {
      out.push_back('_');
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  if (out.empty()) {
    return std::string(fallback);
  }
  out.append(suffix);
  return out;
}

std::string ensure_sha256(const std::string& candidate_sha, const std::string& seed) {
  if (is_lower_hex_sha256(candidate_sha)) {
    return candidate_sha;
  }
  return sha256_hex(seed);
}

bool validate_tracedesk_run(const nlohmann::json& r, std::string& error) {
  if (!r.is_object()) {
    error = "TraceDesk run entry must be a JSON object";
    return false;
  }
  if (!r.contains("id") || !r["id"].is_string() || r["id"].get<std::string>().empty() ||
      r["id"].get<std::string>().size() > 48) {
    error = "TraceDesk run missing valid id";
    return false;
  }
  if (!r.contains("loaded") || !r["loaded"].is_string() ||
      !is_lower_hex_sha256(r["loaded"].get<std::string>())) {
    error = "TraceDesk run missing valid 64-hex lowercase loaded SHA-256";
    return false;
  }
  for (const char* field : {"rule", "input", "clock", "command", "kind"}) {
    if (!r.contains(field) || !r[field].is_string() || r[field].get<std::string>().empty()) {
      error = std::string("TraceDesk run missing non-empty string field: ") + field;
      return false;
    }
  }
  if (!r.contains("complete") || !r["complete"].is_boolean()) {
    error = "TraceDesk run missing boolean field: complete";
    return false;
  }
  if (!r.contains("issued") || !r["issued"].is_number_unsigned() ||
      r["issued"].get<uint64_t>() > kMaxJsSafeInt) {
    error = "TraceDesk run missing safe non-negative integer field: issued";
    return false;
  }
  if (!r.contains("step") ||
      (!r["step"].is_null() &&
       (!r["step"].is_number_unsigned() || r["step"].get<uint64_t>() > kMaxJsSafeInt))) {
    error = "TraceDesk run field 'step' must be null or safe non-negative integer";
    return false;
  }
  return true;
}

bool write_text_file(const std::filesystem::path& path,
                     const std::string& content,
                     std::string& error) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      error = "Failed creating directory for '" + PathToUtf8(path) + "': " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "Failed opening file for write: " + PathToUtf8(path);
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  if (!out.good()) {
    error = "Failed writing file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

} // namespace

bool TraceDeskExporter::Export(const DiffReport& report,
                               const std::filesystem::path& out_dir,
                               TraceDeskExportResult& out_result,
                               std::string& error) {
  const std::string mode = report.mode.empty() ? "diff" : report.mode;
  const std::string base_prefix = report.case_id.empty() ? mode : report.case_id;

  const std::string base_id = sanitize_run_id(base_prefix, "_baseline", "baseline");
  const std::string cand_id = sanitize_run_id(base_prefix, "_candidate", "candidate");

  std::string rule_name = "replaydelta_" + mode;
  std::string clock_desc = "logical";
  if (report.metadata.contains("genesis") && report.metadata["genesis"].is_object()) {
    const auto& g = report.metadata["genesis"];
    if (g.contains("clock") && g["clock"].is_string() && !g["clock"].get<std::string>().empty()) {
      clock_desc = g["clock"].get<std::string>();
    } else {
      clock_desc = "recorded";
    }
    if (g.contains("backend") && g["backend"].is_string() && !g["backend"].get<std::string>().empty()) {
      rule_name = g["backend"].get<std::string>();
    } else {
      rule_name = "genesis";
    }
  } else if (report.metadata.contains("baseline_rule") && report.metadata["baseline_rule"].is_string() &&
             !report.metadata["baseline_rule"].get<std::string>().empty()) {
    rule_name = report.metadata["baseline_rule"].get<std::string>();
    clock_desc = "recorded_log_ns";
  }

  std::string cand_rule = rule_name;
  if (report.metadata.contains("candidate_rule") && report.metadata["candidate_rule"].is_string() &&
      !report.metadata["candidate_rule"].get<std::string>().empty()) {
    cand_rule = report.metadata["candidate_rule"].get<std::string>();
  }

  const std::string base_input = report.baseline_label.empty() ? "baseline" : report.baseline_label;
  const std::string cand_input = report.candidate_label.empty() ? "candidate" : report.candidate_label;
  const std::string base_cmd = report.baseline_command.empty() ? ("replaydelta " + mode + " baseline") : report.baseline_command;
  const std::string cand_cmd = report.candidate_command.empty() ? ("replaydelta " + mode + " candidate") : report.candidate_command;

  const bool base_complete =
      report.baseline_has_end_marker ||
      (report.verdict != Verdict::NotComparable && report.verdict != Verdict::Error);
  const bool cand_complete =
      report.candidate_has_end_marker ||
      (report.verdict != Verdict::NotComparable && report.verdict != Verdict::Error);

  nlohmann::json first_step = nullptr;
  if (report.first_output_diff.has_value()) {
    first_step = std::min<uint64_t>(report.first_output_diff->record_index, kMaxJsSafeInt);
  } else if (report.first_input_diff.has_value()) {
    first_step = std::min<uint64_t>(report.first_input_diff->record_index, kMaxJsSafeInt);
  } else if (!report.violations.empty()) {
    first_step = std::min<uint64_t>(report.violations.front().record_index, kMaxJsSafeInt);
  }

  const nlohmann::json base_run{
      {"id", base_id},
      {"loaded", ensure_sha256(report.baseline_sha256, base_id + ":" + base_input)},
      {"rule", rule_name},
      {"input", base_input},
      {"clock", clock_desc},
      {"command", base_cmd},
      {"kind", mode},
      {"complete", base_complete},
      {"issued", std::min<uint64_t>(report.baseline_record_count, kMaxJsSafeInt)},
      {"step", nullptr}};

  const nlohmann::json cand_run{
      {"id", cand_id},
      {"loaded", ensure_sha256(report.candidate_sha256, cand_id + ":" + cand_input)},
      {"rule", cand_rule},
      {"input", cand_input},
      {"clock", clock_desc},
      {"command", cand_cmd},
      {"kind", mode},
      {"complete", cand_complete},
      {"issued", std::min<uint64_t>(report.candidate_record_count, kMaxJsSafeInt)},
      {"step", first_step}};

  if (!validate_tracedesk_run(base_run, error) || !validate_tracedesk_run(cand_run, error)) {
    return false;
  }

  const nlohmann::json runs_manifest{
      {"schema", 1},
      {"closed", true},
      {"runs", nlohmann::json::array({base_run, cand_run})}};

  out_result.runs_json_path = out_dir / "Genesis" / "runs.json";
  out_result.report_json_path = out_dir / "ReplayDelta" / "report.json";
  out_result.report_html_path = out_dir / "ReplayDelta" / "report.html";

  if (!write_text_file(out_result.runs_json_path, runs_manifest.dump(2) + "\n", error)) {
    return false;
  }
  if (!WriteDiffReportJson(report, out_result.report_json_path, error)) {
    return false;
  }
  if (!HtmlReportGenerator::WriteToFile(report, out_result.report_html_path, error)) {
    return false;
  }

  return true;
}

} // namespace replaydelta::protocols::tracedesk

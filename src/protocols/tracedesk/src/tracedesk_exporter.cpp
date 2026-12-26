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

std::string string_or(const nlohmann::json& obj, const char* key, const std::string& fallback) {
  const auto value = obj.find(key);
  if (value == obj.end() || !value->is_string()) return fallback;
  const auto& text = value->get_ref<const std::string&>();
  return text.empty() ? fallback : text;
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
      !IsLowerHexSha256(r["loaded"].get<std::string>())) {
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
  std::string cand_rule;
  std::string cand_clock;
  if (report.metadata.contains("genesis") && report.metadata["genesis"].is_object()) {
    const auto& g = report.metadata["genesis"];
    rule_name = string_or(g, "backend", "genesis");
    clock_desc = string_or(g, "clock", "recorded");
    // Older reports only stored one backend and clock for both revisions.
    cand_rule = string_or(g, "candidate_backend", string_or(report.metadata, "candidate_rule", rule_name));
    cand_clock = string_or(g, "candidate_clock", clock_desc);
  } else {
    const auto baseline_rule = string_or(report.metadata, "baseline_rule", "");
    if (!baseline_rule.empty()) {
      rule_name = baseline_rule;
      clock_desc = "recorded_log_ns";
    }
    cand_rule = string_or(report.metadata, "candidate_rule", rule_name);
    cand_clock = clock_desc;
  }

  const std::string base_input = report.baseline_label.empty() ? "baseline" : report.baseline_label;
  const std::string cand_input = report.candidate_label.empty() ? "candidate" : report.candidate_label;
  const std::string base_cmd = report.baseline_command.empty() ? ("replaydelta " + mode + " baseline") : report.baseline_command;
  const std::string cand_cmd = report.candidate_command.empty() ? ("replaydelta " + mode + " candidate") : report.candidate_command;

  if (!IsLowerHexSha256(report.baseline_sha256)) {
    error = "TraceDesk export requires a valid 64-hex lowercase baseline_sha256 digest (got '" +
            report.baseline_sha256 + "')";
    return false;
  }
  if (!IsLowerHexSha256(report.candidate_sha256)) {
    error = "TraceDesk export requires a valid 64-hex lowercase candidate_sha256 digest (got '" +
            report.candidate_sha256 + "')";
    return false;
  }

  const bool comparable_ok =
      (report.verdict != Verdict::NotComparable && report.verdict != Verdict::Error);
  const bool base_stream_ok =
      report.baseline_stream_complete.value_or(report.baseline_has_end_marker);
  const bool cand_stream_ok =
      report.candidate_stream_complete.value_or(report.candidate_has_end_marker);
  const bool base_complete = base_stream_ok && comparable_ok;
  const bool cand_complete = cand_stream_ok && comparable_ok;
  const bool manifest_closed = base_complete && cand_complete;

  std::optional<uint64_t> first_base_viol_step;
  std::optional<uint64_t> first_cand_viol_step;
  for (const auto& v : report.violations) {
    if (v.side == "baseline" && !first_base_viol_step.has_value()) {
      first_base_viol_step = std::min<uint64_t>(v.record_index, kMaxJsSafeInt);
    } else if (v.side == "candidate" && !first_cand_viol_step.has_value()) {
      first_cand_viol_step = std::min<uint64_t>(v.record_index, kMaxJsSafeInt);
    }
  }

  nlohmann::json base_step = nullptr;
  if (first_base_viol_step.has_value()) {
    base_step = *first_base_viol_step;
  }

  nlohmann::json cand_step = nullptr;
  if (report.verdict == Verdict::RuleViolation) {
    if (first_cand_viol_step.has_value()) {
      cand_step = *first_cand_viol_step;
    } else if (report.first_output_diff.has_value()) {
      cand_step = std::min<uint64_t>(report.first_output_diff->record_index, kMaxJsSafeInt);
    }
  } else if (report.first_output_diff.has_value()) {
    cand_step = std::min<uint64_t>(report.first_output_diff->record_index, kMaxJsSafeInt);
  } else if (report.first_input_diff.has_value()) {
    cand_step = std::min<uint64_t>(report.first_input_diff->record_index, kMaxJsSafeInt);
  } else if (first_cand_viol_step.has_value()) {
    cand_step = *first_cand_viol_step;
  } else if (report.verdict == Verdict::Diff) {
    for (const auto& rec : report.records) {
      if (rec.status == "missing_candidate" || rec.status == "missing_baseline") {
        cand_step = std::min<uint64_t>(rec.record_index, kMaxJsSafeInt);
        break;
      }
    }
  }

  const nlohmann::json base_run{
      {"id", base_id},
      {"loaded", report.baseline_sha256},
      {"rule", rule_name},
      {"input", base_input},
      {"clock", clock_desc},
      {"command", base_cmd},
      {"kind", mode},
      {"complete", base_complete},
      {"issued", std::min<uint64_t>(report.baseline_record_count, kMaxJsSafeInt)},
      {"step", base_step}};

  const nlohmann::json cand_run{
      {"id", cand_id},
      {"loaded", report.candidate_sha256},
      {"rule", cand_rule},
      {"input", cand_input},
      {"clock", cand_clock},
      {"command", cand_cmd},
      {"kind", mode},
      {"complete", cand_complete},
      {"issued", std::min<uint64_t>(report.candidate_record_count, kMaxJsSafeInt)},
      {"step", cand_step}};

  if (!validate_tracedesk_run(base_run, error) || !validate_tracedesk_run(cand_run, error)) {
    return false;
  }

  const nlohmann::json runs_manifest{
      {"schema", 1},
      {"closed", manifest_closed},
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

#include "replaydelta/core/report/diff_report.hpp"

#include "replaydelta/core/util/utf8_path.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>

#ifndef REPLAYDELTA_VERSION
#define REPLAYDELTA_VERSION "0.7.0"
#endif

#ifndef REPLAYDELTA_GIT_COMMIT
#define REPLAYDELTA_GIT_COMMIT "unknown"
#endif

namespace replaydelta::core {

std::string_view to_string(Verdict v) noexcept {
  switch (v) {
    case Verdict::Match: return "MATCH";
    case Verdict::Diff: return "DIFF";
    case Verdict::RuleViolation: return "RULE_VIOLATION";
    case Verdict::NotComparable: return "NOT_COMPARABLE";
    case Verdict::Error: return "ERROR";
  }
  return "ERROR";
}

std::optional<Verdict> parse_verdict(std::string_view s) noexcept {
  if (s == "MATCH") return Verdict::Match;
  if (s == "DIFF") return Verdict::Diff;
  if (s == "RULE_VIOLATION") return Verdict::RuleViolation;
  if (s == "NOT_COMPARABLE") return Verdict::NotComparable;
  if (s == "ERROR") return Verdict::Error;
  return std::nullopt;
}

int verdict_exit_code(Verdict v) noexcept {
  switch (v) {
    case Verdict::Match: return 0;
    case Verdict::Diff: return 10;
    case Verdict::RuleViolation: return 11;
    case Verdict::NotComparable: return 12;
    case Verdict::Error: return 2;
  }
  return 2;
}

namespace {

nlohmann::json field_diff_to_json(const FieldDiff& d) {
  return nlohmann::json{
      {"record_index", d.record_index},
      {"baseline_line", d.baseline_line},
      {"candidate_line", d.candidate_line},
      {"key", d.key},
      {"field_path", d.field_path},
      {"baseline_value", d.baseline_value},
      {"candidate_value", d.candidate_value},
      {"abs_diff", d.abs_diff},
      {"tolerance", d.tolerance},
      {"is_input_field", d.is_input_field}};
}

FieldDiff field_diff_from_json(const nlohmann::json& j) {
  FieldDiff d;
  d.record_index = j.value("record_index", uint64_t{0});
  d.baseline_line = j.value("baseline_line", uint64_t{0});
  d.candidate_line = j.value("candidate_line", uint64_t{0});
  d.key = j.value("key", std::string{});
  d.field_path = j.value("field_path", std::string{});
  d.baseline_value = j.value("baseline_value", std::string{});
  d.candidate_value = j.value("candidate_value", std::string{});
  d.abs_diff = j.value("abs_diff", std::string{});
  d.tolerance = j.value("tolerance", std::string{});
  d.is_input_field = j.value("is_input_field", false);
  return d;
}

nlohmann::json violation_to_json(const RuleViolation& v) {
  return nlohmann::json{
      {"side", v.side},
      {"rule_id", v.rule_id},
      {"rule_kind", v.rule_kind},
      {"record_index", v.record_index},
      {"line_no", v.line_no},
      {"key", v.key},
      {"field", v.field},
      {"message", v.message},
      {"observed_value", v.observed_value},
      {"expected_desc", v.expected_desc}};
}

RuleViolation violation_from_json(const nlohmann::json& j) {
  RuleViolation v;
  v.side = j.value("side", std::string{});
  v.rule_id = j.value("rule_id", std::string{});
  v.rule_kind = j.value("rule_kind", std::string{});
  v.record_index = j.value("record_index", uint64_t{0});
  v.line_no = j.value("line_no", uint64_t{0});
  v.key = j.value("key", std::string{});
  v.field = j.value("field", std::string{});
  v.message = j.value("message", std::string{});
  v.observed_value = j.value("observed_value", std::string{});
  v.expected_desc = j.value("expected_desc", std::string{});
  return v;
}

} // namespace

nlohmann::json DiffReportToJson(const DiffReport& report) {
  nlohmann::json records_j = nlohmann::json::array();
  for (const auto& rec : report.records) {
    nlohmann::json fdiffs = nlohmann::json::array();
    for (const auto& fd : rec.field_diffs) {
      fdiffs.push_back(field_diff_to_json(fd));
    }
    records_j.push_back(nlohmann::json{
        {"record_index", rec.record_index},
        {"baseline_line", rec.baseline_line},
        {"candidate_line", rec.candidate_line},
        {"key", rec.key},
        {"status", rec.status},
        {"field_diffs", std::move(fdiffs)},
        {"baseline_json", rec.baseline_json},
        {"candidate_json", rec.candidate_json}});
  }

  nlohmann::json violations_j = nlohmann::json::array();
  for (const auto& v : report.violations) {
    violations_j.push_back(violation_to_json(v));
  }

  nlohmann::json base_obj{
      {"label", report.baseline_label},
      {"sha256", report.baseline_sha256},
      {"command", report.baseline_command},
      {"duration_ms", report.baseline_duration_ms},
      {"record_count", report.baseline_record_count},
      {"has_end_marker", report.baseline_has_end_marker}};
  if (report.baseline_stream_complete.has_value()) {
    base_obj["stream_complete"] = *report.baseline_stream_complete;
  }

  nlohmann::json cand_obj{
      {"label", report.candidate_label},
      {"sha256", report.candidate_sha256},
      {"command", report.candidate_command},
      {"duration_ms", report.candidate_duration_ms},
      {"record_count", report.candidate_record_count},
      {"has_end_marker", report.candidate_has_end_marker}};
  if (report.candidate_stream_complete.has_value()) {
    cand_obj["stream_complete"] = *report.candidate_stream_complete;
  }

  nlohmann::json j{
      {"schema_version", report.schema_version.empty() ? std::string(kReportSchemaVersion) : report.schema_version},
      {"tool_version", report.tool_version.empty() ? std::string(REPLAYDELTA_VERSION) : report.tool_version},
      {"git_commit", report.git_commit.empty() ? std::string(REPLAYDELTA_GIT_COMMIT) : report.git_commit},
      {"mode", report.mode},
      {"case_id", report.case_id},
      {"verdict", std::string(to_string(report.verdict))},
      {"exit_code", report.exit_code},
      {"summary", report.summary},
      {"baseline", std::move(base_obj)},
      {"candidate", std::move(cand_obj)},
      {"aligned_record_count", report.aligned_record_count},
      {"not_comparable_reasons", report.not_comparable_reasons},
      {"total_diff_records", report.total_diff_records},
      {"total_field_diffs", report.total_field_diffs},
      {"records_truncated", report.records_truncated},
      {"first_input_diff", report.first_input_diff.has_value() ? field_diff_to_json(*report.first_input_diff) : nlohmann::json(nullptr)},
      {"first_output_diff", report.first_output_diff.has_value() ? field_diff_to_json(*report.first_output_diff) : nlohmann::json(nullptr)},
      {"records", std::move(records_j)},
      {"violations", std::move(violations_j)},
      {"metadata", report.metadata.is_object() ? report.metadata : nlohmann::json::object()}};

  if (report.chunk_summary.has_value()) {
    nlohmann::json chunks_j = nlohmann::json::array();
    for (const auto& c : report.chunk_summary->chunks) {
      chunks_j.push_back(nlohmann::json{
          {"chunk_index", c.chunk_index},
          {"start_record", c.start_record},
          {"end_record", c.end_record},
          {"baseline_sha256", c.baseline_sha256},
          {"candidate_sha256", c.candidate_sha256},
          {"matched", c.matched}});
    }
    j["chunk_summary"] = nlohmann::json{
        {"chunk_size", report.chunk_summary->chunk_size},
        {"total_chunks", report.chunk_summary->total_chunks},
        {"divergent_chunks", report.chunk_summary->divergent_chunks},
        {"first_divergent_chunk",
         report.chunk_summary->first_divergent_chunk.has_value()
             ? nlohmann::json(*report.chunk_summary->first_divergent_chunk)
             : nlohmann::json(nullptr)},
        {"chunks", std::move(chunks_j)}};
  }

  if (report.reduction.has_value()) {
    j["reduction"] = nlohmann::json{
        {"reproduced_original", report.reduction->reproduced_original},
        {"reduced_verified", report.reduction->reduced_verified},
        {"original_record_count", report.reduction->original_record_count},
        {"reduced_record_count", report.reduction->reduced_record_count},
        {"evaluations", report.reduction->evaluations},
        {"reduced_output_path", report.reduction->reduced_output_path},
        {"kept_original_lines", report.reduction->kept_original_lines}};
  }

  return j;
}

bool DiffReportFromJson(const nlohmann::json& j, DiffReport& out_report, std::string& error) {
  if (!j.is_object()) {
    error = "DiffReport JSON root must be an object";
    return false;
  }
  try {
    const std::string schema = j.value("schema_version", std::string{});
    if (schema != kReportSchemaVersion) {
      error = "Unsupported report schema_version '" + schema + "' (expected '" +
              std::string(kReportSchemaVersion) + "')";
      return false;
    }
  const auto verdict = parse_verdict(j.value("verdict", std::string{}));
  if (!verdict.has_value()) {
    error = "Invalid or missing verdict in report JSON";
    return false;
  }

  DiffReport r;
  r.schema_version = schema;
  r.tool_version = j.value("tool_version", std::string{});
  r.git_commit = j.value("git_commit", std::string{});
  r.mode = j.value("mode", std::string{});
  r.case_id = j.value("case_id", std::string{});
  r.verdict = *verdict;
  r.exit_code = j.value("exit_code", verdict_exit_code(*verdict));
  r.summary = j.value("summary", std::string{});

  if (j.contains("baseline") && j["baseline"].is_object()) {
    const auto& b = j["baseline"];
    r.baseline_label = b.value("label", std::string{});
    r.baseline_sha256 = b.value("sha256", std::string{});
    r.baseline_command = b.value("command", std::string{});
    r.baseline_duration_ms = b.value("duration_ms", 0.0);
    r.baseline_record_count = b.value("record_count", size_t{0});
    r.baseline_has_end_marker = b.value("has_end_marker", false);
    if (b.contains("stream_complete") && b["stream_complete"].is_boolean()) {
      r.baseline_stream_complete = b["stream_complete"].get<bool>();
    }
  }
  if (j.contains("candidate") && j["candidate"].is_object()) {
    const auto& c = j["candidate"];
    r.candidate_label = c.value("label", std::string{});
    r.candidate_sha256 = c.value("sha256", std::string{});
    r.candidate_command = c.value("command", std::string{});
    r.candidate_duration_ms = c.value("duration_ms", 0.0);
    r.candidate_record_count = c.value("record_count", size_t{0});
    r.candidate_has_end_marker = c.value("has_end_marker", false);
    if (c.contains("stream_complete") && c["stream_complete"].is_boolean()) {
      r.candidate_stream_complete = c["stream_complete"].get<bool>();
    }
  }

  r.aligned_record_count = j.value("aligned_record_count", size_t{0});
  if (j.contains("not_comparable_reasons") && j["not_comparable_reasons"].is_array()) {
    for (const auto& item : j["not_comparable_reasons"]) {
      if (item.is_string()) {
        r.not_comparable_reasons.push_back(item.get<std::string>());
      }
    }
  }
  r.total_diff_records = j.value("total_diff_records", size_t{0});
  r.total_field_diffs = j.value("total_field_diffs", size_t{0});
  r.records_truncated = j.value("records_truncated", false);

  if (j.contains("first_input_diff") && j["first_input_diff"].is_object()) {
    r.first_input_diff = field_diff_from_json(j["first_input_diff"]);
  }
  if (j.contains("first_output_diff") && j["first_output_diff"].is_object()) {
    r.first_output_diff = field_diff_from_json(j["first_output_diff"]);
  }

  if (j.contains("records") && j["records"].is_array()) {
    for (const auto& rec_j : j["records"]) {
      if (!rec_j.is_object()) continue;
      RecordDiffEntry e;
      e.record_index = rec_j.value("record_index", uint64_t{0});
      e.baseline_line = rec_j.value("baseline_line", uint64_t{0});
      e.candidate_line = rec_j.value("candidate_line", uint64_t{0});
      e.key = rec_j.value("key", std::string{});
      e.status = rec_j.value("status", std::string{});
      if (rec_j.contains("field_diffs") && rec_j["field_diffs"].is_array()) {
        for (const auto& fd : rec_j["field_diffs"]) {
          if (fd.is_object()) e.field_diffs.push_back(field_diff_from_json(fd));
        }
      }
      if (rec_j.contains("baseline_json")) e.baseline_json = rec_j["baseline_json"];
      if (rec_j.contains("candidate_json")) e.candidate_json = rec_j["candidate_json"];
      r.records.push_back(std::move(e));
    }
  }

  if (j.contains("violations") && j["violations"].is_array()) {
    for (const auto& v : j["violations"]) {
      if (v.is_object()) r.violations.push_back(violation_from_json(v));
    }
  }

  if (j.contains("chunk_summary") && j["chunk_summary"].is_object()) {
    const auto& cs = j["chunk_summary"];
    ChunkDigestSummary s;
    s.chunk_size = cs.value("chunk_size", size_t{0});
    s.total_chunks = cs.value("total_chunks", size_t{0});
    s.divergent_chunks = cs.value("divergent_chunks", size_t{0});
    if (cs.contains("first_divergent_chunk")) {
      const auto& fdc = cs["first_divergent_chunk"];
      if (fdc.is_number_unsigned()) {
        s.first_divergent_chunk = fdc.get<uint64_t>();
      } else if (fdc.is_number_integer() && fdc.get<int64_t>() >= 0) {
        s.first_divergent_chunk = static_cast<uint64_t>(fdc.get<int64_t>());
      }
    }
    if (cs.contains("chunks") && cs["chunks"].is_array()) {
      for (const auto& c : cs["chunks"]) {
        if (!c.is_object()) continue;
        ChunkDigestEntry ce;
        ce.chunk_index = c.value("chunk_index", uint64_t{0});
        ce.start_record = c.value("start_record", uint64_t{0});
        ce.end_record = c.value("end_record", uint64_t{0});
        ce.baseline_sha256 = c.value("baseline_sha256", std::string{});
        ce.candidate_sha256 = c.value("candidate_sha256", std::string{});
        ce.matched = c.value("matched", true);
        s.chunks.push_back(std::move(ce));
      }
    }
    r.chunk_summary = std::move(s);
  }

  if (j.contains("reduction") && j["reduction"].is_object()) {
    const auto& red = j["reduction"];
    ReductionSummary rs;
    rs.reproduced_original = red.value("reproduced_original", false);
    rs.reduced_verified = red.value("reduced_verified", false);
    rs.original_record_count = red.value("original_record_count", size_t{0});
    rs.reduced_record_count = red.value("reduced_record_count", size_t{0});
    rs.evaluations = red.value("evaluations", size_t{0});
    rs.reduced_output_path = red.value("reduced_output_path", std::string{});
    if (red.contains("kept_original_lines") && red["kept_original_lines"].is_array()) {
      for (const auto& ln : red["kept_original_lines"]) {
        if (ln.is_number_unsigned()) {
          rs.kept_original_lines.push_back(ln.get<uint64_t>());
        } else if (ln.is_number_integer() && ln.get<int64_t>() >= 0) {
          rs.kept_original_lines.push_back(static_cast<uint64_t>(ln.get<int64_t>()));
        }
      }
    }
    r.reduction = std::move(rs);
  }

  if (j.contains("metadata") && j["metadata"].is_object()) {
    r.metadata = j["metadata"];
  }

  out_report = std::move(r);
  return true;
  } catch (const nlohmann::json::exception& ex) {
    error = std::string("Malformed DiffReport JSON field type: ") + ex.what();
    return false;
  }
}

bool WriteDiffReportJson(const DiffReport& report,
                         const std::filesystem::path& path,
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
    error = "Failed opening report JSON for write: " + PathToUtf8(path);
    return false;
  }
  const std::string body =
      DiffReportToJson(report).dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
  out.write(body.data(), static_cast<std::streamsize>(body.size()));
  out.flush();
  if (!out.good()) {
    error = "Failed writing report JSON: " + PathToUtf8(path);
    return false;
  }
  return true;
}

bool ReadDiffReportJson(const std::filesystem::path& path,
                        DiffReport& out_report,
                        std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Failed opening report JSON: " + PathToUtf8(path);
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  if (in.bad()) {
    error = "Failed reading report JSON: " + PathToUtf8(path);
    return false;
  }
  nlohmann::json parsed = nlohmann::json::parse(oss.str(), nullptr, false);
  if (parsed.is_discarded()) {
    error = "Invalid JSON syntax in report file: " + PathToUtf8(path);
    return false;
  }
  return DiffReportFromJson(parsed, out_report, error);
}

std::string RenderTerminalSummary(const DiffReport& report,
                                  const std::vector<std::string>& artifact_paths) {
  std::ostringstream oss;
  const std::string ver = report.tool_version.empty() ? std::string(REPLAYDELTA_VERSION) : report.tool_version;
  oss << "ReplayDelta v" << ver << "  [" << to_string(report.verdict) << "]  (exit " << report.exit_code << ")\n";
  if (!report.mode.empty()) {
    oss << "  Mode:       " << report.mode;
    if (!report.case_id.empty()) {
      oss << " (" << report.case_id << ")";
    }
    oss << "\n";
  }
  if (!report.baseline_label.empty() || !report.candidate_label.empty()) {
    oss << "  Baseline:   " << report.baseline_label << " (" << report.baseline_record_count << " records";
    if (report.baseline_duration_ms > 0.0) {
      oss << ", " << std::fixed << std::setprecision(1) << report.baseline_duration_ms << " ms";
    }
    oss << ")\n";
    oss << "  Candidate:  " << report.candidate_label << " (" << report.candidate_record_count << " records";
    if (report.candidate_duration_ms > 0.0) {
      oss << ", " << std::fixed << std::setprecision(1) << report.candidate_duration_ms << " ms";
    }
    oss << ")\n";
  }
  if (!report.summary.empty()) {
    oss << "  Summary:    " << report.summary << "\n";
  }
  if (!report.not_comparable_reasons.empty()) {
    oss << "  Blocked by: ";
    for (size_t i = 0; i < report.not_comparable_reasons.size(); ++i) {
      if (i > 0) oss << "; ";
      oss << report.not_comparable_reasons[i];
    }
    oss << "\n";
  }
  if (report.first_input_diff.has_value()) {
    const auto& d = *report.first_input_diff;
    oss << "  Input diff: record #" << d.record_index << " (" << d.key << ") field '" << d.field_path
        << "': baseline=" << d.baseline_value << " vs candidate=" << d.candidate_value << "\n";
  }
  if (report.first_output_diff.has_value()) {
    const auto& d = *report.first_output_diff;
    oss << "  First diff: record #" << d.record_index << " (" << d.key << ") field '" << d.field_path
        << "': baseline=" << d.baseline_value << " vs candidate=" << d.candidate_value;
    if (!d.abs_diff.empty()) {
      oss << " (|d|=" << d.abs_diff;
      if (!d.tolerance.empty()) {
        oss << ", " << d.tolerance;
      }
      oss << ")";
    }
    oss << "\n";
  }
  if (!report.violations.empty()) {
    const auto& v = report.violations.front();
    oss << "  Violations: " << report.violations.size() << " total; first=[" << v.side << "] "
        << v.rule_id << " (" << v.rule_kind << ") at record #" << v.record_index << ": " << v.message << "\n";
  }
  if (report.chunk_summary.has_value() && report.chunk_summary->first_divergent_chunk.has_value()) {
    oss << "  Chunks:     first divergence in chunk #" << *report.chunk_summary->first_divergent_chunk
        << " of " << report.chunk_summary->total_chunks << " (chunk_size=" << report.chunk_summary->chunk_size << ")\n";
  }
  if (report.reduction.has_value()) {
    const auto& red = *report.reduction;
    oss << "  Reduced:    " << red.original_record_count << " -> " << red.reduced_record_count
        << " records (" << red.evaluations << " evals, verified=" << (red.reduced_verified ? "yes" : "no") << ")";
    if (!red.reduced_output_path.empty()) {
      oss << " -> " << red.reduced_output_path;
    }
    oss << "\n";
  }
  if (!artifact_paths.empty()) {
    oss << "  Artifacts:  ";
    for (size_t i = 0; i < artifact_paths.size(); ++i) {
      if (i > 0) oss << ", ";
      oss << artifact_paths[i];
    }
    oss << "\n";
  }
  return oss.str();
}

} // namespace replaydelta::core

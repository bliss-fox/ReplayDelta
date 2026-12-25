#include <catch_amalgamated.hpp>

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/report/html_report.hpp"

#include <nlohmann/json.hpp>

using namespace replaydelta::core;

TEST_CASE("DiffReport JSON round-trip and terminal summary formatting", "[html_report]") {
  DiffReport r;
  r.mode = "diff";
  r.case_id = "roundtrip_demo";
  r.verdict = Verdict::RuleViolation;
  r.exit_code = verdict_exit_code(r.verdict);
  r.summary = "1 violation and 1 field diff";
  r.baseline_label = "base.jsonl";
  r.candidate_label = "cand.jsonl";
  r.baseline_record_count = 3;
  r.candidate_record_count = 3;
  r.aligned_record_count = 3;
  r.total_diff_records = 1;
  r.total_field_diffs = 1;
  r.first_output_diff = FieldDiff{2, 2, 2, "k2", "price", "10.0", "10.5", "0.5", "abs=0.01", false};
  r.violations.push_back(RuleViolation{
      "candidate", "cons_1", "conservation", 2, 2, "k2", "price", "residual exceeded", "0.5", "<= 0.01"});
  r.chunk_summary = ChunkDigestSummary{2, 2, 1, 1, {{1, 1, 2, "aaa", "bbb", false}}};
  r.reduction = ReductionSummary{true, true, 10, 2, 7, "min.jsonl", {3, 6}};
  r.metadata["custom"] = 42;

  const nlohmann::json j = DiffReportToJson(r);
  DiffReport parsed;
  std::string err;
  REQUIRE(DiffReportFromJson(j, parsed, err));

  CHECK(parsed.schema_version == kReportSchemaVersion);
  CHECK(parsed.verdict == Verdict::RuleViolation);
  CHECK(parsed.exit_code == 11);
  CHECK(parsed.case_id == "roundtrip_demo");
  REQUIRE(parsed.first_output_diff.has_value());
  CHECK(parsed.first_output_diff->abs_diff == "0.5");
  REQUIRE(parsed.chunk_summary.has_value());
  CHECK(parsed.chunk_summary->first_divergent_chunk == 1);
  REQUIRE(parsed.reduction.has_value());
  CHECK(parsed.reduction->reduced_record_count == 2);
  CHECK(parsed.metadata["custom"] == 42);

  const std::string term = RenderTerminalSummary(parsed, {"out/report.json", "out/report.html"});
  CHECK(term.find("[RULE_VIOLATION]") != std::string::npos);
  CHECK(term.find("First diff:") != std::string::npos);
  CHECK(term.find("Violations:") != std::string::npos);
  CHECK(term.find("Reduced:") != std::string::npos);
}

TEST_CASE("HtmlReportGenerator produces self-contained HTML with strict XSS/script-tag escaping", "[html_report]") {
  DiffReport r;
  r.mode = "diff";
  r.case_id = "</script><img src=x onerror=alert(1)>";
  r.verdict = Verdict::Diff;
  r.exit_code = 10;
  r.summary = "Adversarial </script> & <tag> payload\xE2\x80\xA8line";
  r.baseline_label = "a.jsonl";
  r.candidate_label = "b.jsonl";
  r.aligned_record_count = 1;
  r.total_diff_records = 1;
  r.total_field_diffs = 1;

  RecordDiffEntry rec;
  rec.record_index = 1;
  rec.key = "</script><script>alert(1)</script>";
  rec.status = "diff";
  rec.baseline_json = nlohmann::json{{"note", "</script><svg onload=alert(1)>"}};
  rec.candidate_json = nlohmann::json{{"note", "safe"}};
  rec.field_diffs.push_back(FieldDiff{
      1, 1, 1, rec.key, "note", "</script><svg onload=alert(1)>", "safe", "", "exact", false});
  r.records.push_back(std::move(rec));

  const std::string html = HtmlReportGenerator::Render(r);

  // Zero external network dependencies.
  CHECK(html.find("http://") == std::string::npos);
  CHECK(html.find("https://") == std::string::npos);
  CHECK(html.find("<!DOCTYPE html>") != std::string::npos);
  CHECK(html.find("id=\"rd-data\"") != std::string::npos);

  // Extract embedded JSON block between <script id="rd-data" type="application/json"> and </script>.
  const std::string start_tag = "<script id=\"rd-data\" type=\"application/json\">";
  const size_t pos = html.find(start_tag);
  REQUIRE(pos != std::string::npos);
  const size_t data_begin = pos + start_tag.size();
  const size_t data_end = html.find("</script>", data_begin);
  REQUIRE(data_end != std::string::npos);

  const std::string embedded = html.substr(data_begin, data_end - data_begin);
  // Raw '<' and '>' must never appear inside the embedded JSON script block.
  CHECK(embedded.find('<') == std::string::npos);
  CHECK(embedded.find('>') == std::string::npos);
  CHECK(embedded.find("\\u003c/script\\u003e") != std::string::npos);

  // Embedded JSON must still parse cleanly via nlohmann::json and recover original payload!
  const nlohmann::json parsed_embedded = nlohmann::json::parse(embedded, nullptr, false);
  REQUIRE_FALSE(parsed_embedded.is_discarded());
  CHECK(parsed_embedded["case_id"] == "</script><img src=x onerror=alert(1)>");
}

TEST_CASE("DiffReportFromJson rejects wrong-type JSON fields without throwing", "[html_report]") {
  DiffReport out;
  std::string err;

  CHECK_FALSE(DiffReportFromJson(nlohmann::json::parse(R"({"schema_version":123,"verdict":"MATCH"})"), out, err));
  CHECK_FALSE(DiffReportFromJson(nlohmann::json::parse(R"({"schema_version":"rd.report.v2","verdict":42})"), out, err));
  CHECK_FALSE(DiffReportFromJson(nlohmann::json::parse(R"({"schema_version":"rd.report.v2","verdict":"DIFF","exit_code":"ten"})"), out, err));
}

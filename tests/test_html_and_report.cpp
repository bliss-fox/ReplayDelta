#include <catch_amalgamated.hpp>

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/report/html_report.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>

using namespace replaydelta::core;

TEST_CASE("Report JSON and HTML preserve exact raw numbers and policy", "[html_report]") {
  DiffReport original;
  original.metadata["comparison_policy"] = {
      {"abs_tol", "0.1"}, {"max_records_in_report", 1}, {"chunk_size", 18446744073709551615ULL}};
  auto& record = original.records.emplace_back();
  record.baseline_json = ParseExactJson(R"({"x":1.00000000000000001,"msg":"</script>"})");
  record.candidate_json = ParseExactJson(R"({"id":9007199254740993})");
  auto& float_record = original.records.emplace_back();
  float_record.baseline_json = ParseExactJson(R"({"x":3.1246229650698248e+16})");
  REQUIRE(float_record.baseline_json.at("x").is_number_float());
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() / ("rd_exact_" + std::to_string(stamp) + ".json");
  std::string err;
  REQUIRE(WriteDiffReportJson(original, path, err));
  DiffReport loaded;
  REQUIRE(ReadDiffReportJson(path, loaded, err));
  std::filesystem::remove(path);
  REQUIRE(loaded.records.size() == 2);
  CHECK(loaded.metadata == original.metadata);
  CHECK(DumpExactJson(loaded.records[0].baseline_json.at("x")) == "1.00000000000000001");
  const auto html = HtmlReportGenerator::Render(loaded);
  const std::string start = R"(<script id="rd-data" type="application/json">)";
  REQUIRE(html.find(start) != std::string::npos);
  const size_t offset = html.find(start) + start.size();
  const auto data = nlohmann::json::parse(html.substr(offset, html.find("</script>", offset) - offset));
  const auto& row = data.at("records").at(0);
  CHECK(row.at("baseline_json_text").get<std::string>().find("1.00000000000000001") != std::string::npos);
  CHECK(row.at("candidate_json_text").get<std::string>().find("9007199254740993") != std::string::npos);
  CHECK(data.at("metadata") == original.metadata);
  const auto native_text = data.at("records").at(1).at("baseline_json_text").get<std::string>();
  CHECK(native_text == DumpExactJson(loaded.records.at(1).baseline_json, 2));
  CHECK(data.at("comparison_policy_text").at("chunk_size") == "18446744073709551615");
  CHECK_FALSE(data.at("comparison_policy_text").contains("max_records_in_report"));
}

TEST_CASE("DiffReport JSON round-trip and terminal summary formatting", "[html_report]") {
  DiffReport r;
  REQUIRE(r.metadata.is_object());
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
  r.baseline_has_end_marker = true;
  r.candidate_has_end_marker = true;
  r.baseline_stream_complete = true;
  r.candidate_stream_complete = false;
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
  CHECK(parsed.baseline_has_end_marker);
  CHECK(parsed.candidate_has_end_marker);
  REQUIRE(parsed.baseline_stream_complete.has_value());
  REQUIRE(parsed.candidate_stream_complete.has_value());
  CHECK(*parsed.baseline_stream_complete == true);
  CHECK(*parsed.candidate_stream_complete == false);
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

TEST_CASE("Stage 2B coverage: HTML metadata panel, Violations filter, lazy raw JSON, debounce, non-UTF-8 sanitization, signed ints", "[html_report]") {
  DiffReport r;
  r.mode = "diff";
  r.case_id = "stage2b_html";
  r.verdict = Verdict::RuleViolation;
  r.exit_code = 11;
  r.summary = "metadata & filter check";
  r.baseline_label = std::string("bad_\xFF\xFE_base.jsonl");
  r.candidate_label = "cand.jsonl";
  r.aligned_record_count = 1;
  r.metadata = nlohmann::json{
      {"genesis", {{"changed_params", {"pivot_x_mm"}}, {"confounded_params", nlohmann::json::array()}}},
      {"orderbook", {{"exploration_boundary_note", "External-feedback isolation <script>alert(1)</script>"}}},
      {"recovery", {{"all_checks_passed", true}}},
      {"custom_key", "custom_value"}};

  RecordDiffEntry rec;
  rec.record_index = 1;
  rec.key = "#1";
  rec.status = "input_mismatch";
  rec.baseline_json = nlohmann::json{{"input", {{"x", 1}}}, {"v", -5}};
  rec.candidate_json = nlohmann::json{{"input", {{"x", 2}}}, {"v", -5}};
  r.records.push_back(std::move(rec));
  r.violations.push_back(RuleViolation{
      "candidate", "nn_v", "non_negative", 1, 1, "#1", "v", "negative", "-5", ">= 0"});

  // 1. HtmlReportGenerator::Render succeeds without throwing on non-UTF-8 baseline_label
  //    and embeds metadata panel, Violations filter hook, lazy <details>, and debounced search.
  const std::string html = HtmlReportGenerator::Render(r);
  CHECK(html.find("id=\"metadata-section\"") != std::string::npos);
  CHECK(html.find("metadata-card") != std::string::npos);
  CHECK(html.find("exploration_boundary_note") != std::string::npos);
  CHECK(html.find("violationsByBaselineLine.has(rec.baseline_line)") != std::string::npos);
  CHECK(html.find("violationsByCandidateLine.has(rec.candidate_line)") != std::string::npos);
  CHECK(html.find("rec.violations.length > 0") != std::string::npos);
  CHECK(html.find("raw-details") != std::string::npos);
  CHECK(html.find("populateDrawer") != std::string::npos);
  CHECK(html.find("searchIndex") != std::string::npos);
  CHECK(html.find("setTimeout") != std::string::npos);
  CHECK(html.find("150") != std::string::npos);

  // Embedded JSON escapes adversarial metadata safely and replaces non-UTF-8 cleanly
  const std::string start_tag = "<script id=\"rd-data\" type=\"application/json\">";
  const size_t pos = html.find(start_tag);
  REQUIRE(pos != std::string::npos);
  const size_t data_begin = pos + start_tag.size();
  const size_t data_end = html.find("</script>", data_begin);
  REQUIRE(data_end != std::string::npos);
  const std::string embedded = html.substr(data_begin, data_end - data_begin);
  CHECK(embedded.find('<') == std::string::npos);
  const nlohmann::json parsed_embedded = nlohmann::json::parse(embedded, nullptr, false);
  REQUIRE_FALSE(parsed_embedded.is_discarded());
  CHECK(parsed_embedded["metadata"]["orderbook"]["exploration_boundary_note"] ==
        "External-feedback isolation <script>alert(1)</script>");

  // 2. WriteDiffReportJson tolerates non-UTF-8 strings cleanly via error_handler_t::replace
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto tmp_json = std::filesystem::temp_directory_path() /
                        PathFromUtf8("rd_utf8_test_" + std::to_string(stamp) + ".json");
  std::string err;
  REQUIRE(WriteDiffReportJson(r, tmp_json, err));
  std::error_code ec;
  std::filesystem::remove(tmp_json, ec);

  // 3. DiffReportFromJson accepts signed non-negative integers for first_divergent_chunk and kept_original_lines
  nlohmann::json signed_doc = DiffReportToJson(r);
  signed_doc["baseline_label"] = "clean_base.jsonl";
  signed_doc["chunk_summary"] = nlohmann::json{
      {"chunk_size", 10},
      {"total_chunks", 2},
      {"matching_chunks", 1},
      {"first_divergent_chunk", int64_t{2}},
      {"chunks", nlohmann::json::array()}};
  signed_doc["reduction"] = nlohmann::json{
      {"reproduced_original", true},
      {"reduced_verified", true},
      {"original_record_count", 5},
      {"reduced_record_count", 2},
      {"evaluations", 3},
      {"reduced_output_path", "min.jsonl"},
      {"kept_original_lines", nlohmann::json::array({int64_t{1}, int64_t{4}})}};
  DiffReport parsed_signed;
  REQUIRE(DiffReportFromJson(signed_doc, parsed_signed, err));
  REQUIRE(parsed_signed.chunk_summary.has_value());
  CHECK(parsed_signed.chunk_summary->first_divergent_chunk == 2);
  REQUIRE(parsed_signed.reduction.has_value());
  CHECK(parsed_signed.reduction->kept_original_lines == std::vector<uint64_t>{1, 4});
}

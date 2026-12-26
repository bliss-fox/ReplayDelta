#include <catch_amalgamated.hpp>

#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>

using namespace replaydelta::core;

namespace {

TraceStream must_load(std::string_view content, std::string label) {
  TraceStream s;
  std::string err;
  REQUIRE(LoadTraceFromString(content, std::move(label), s, err));
  return s;
}

} // namespace

TEST_CASE("DiffEngine handles empty traces, tolerances, ignore paths, and key alignment", "[diff_rules]") {
  // Empty vs empty -> MATCH
  {
    auto b = must_load("", "empty_b");
    auto c = must_load("", "empty_c");
    DiffReport rep;
    std::string err;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    CHECK(rep.exit_code == 0);
  }

  // Tolerances + ignored nested fields + out-of-order key alignment -> MATCH
  const std::string b_jsonl =
      "\xEF\xBB\xBF"
      "{\"id\":\"r1\",\"price\":100.00,\"qty\":10,\"meta\":{\"ts\":1}}\r\n"
      "{\"id\":\"r2\",\"price\":200.00,\"qty\":20,\"meta\":{\"ts\":2}}\r\n"
      "{\"_end\":true,\"count\":2}\r\n";
  const std::string c_jsonl =
      "{\"id\":\"r2\",\"price\":200.005,\"qty\":20,\"meta\":{\"ts\":999}}\n"
      "{\"id\":\"r1\",\"price\":100.004,\"qty\":10,\"meta\":{\"ts\":888}}\n"
      "{\"_end\":true,\"count\":2}\n";

  auto b = must_load(b_jsonl, "b.jsonl");
  auto c = must_load(c_jsonl, "c.jsonl");

  DiffConfig cfg;
  cfg.key_field = "id";
  cfg.field_abs_tols["price"] = "0.01";
  cfg.ignore_fields = {"meta"};

  DiffReport rep;
  std::string err;
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Match);
  CHECK(rep.aligned_record_count == 2);

  // Tighten tolerance -> DIFF (exit 10)
  cfg.field_abs_tols["price"] = "0.001";
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK(rep.exit_code == 10);
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->field_path == "price");
  CHECK(rep.first_output_diff->abs_diff == "0.004");
}

TEST_CASE("JSONL and JSON array decimals retain digits beyond binary64 precision", "[diff_rules]") {
  const auto b = must_load(R"({"x":1.00000000000000001})", "b.jsonl");
  const auto c = must_load(R"([{"x":1.00000000000000002}])", "c.json");
  DiffConfig cfg;
  cfg.chunk_size = 1;
  DiffReport rep;
  std::string err;
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->baseline_value == "1.00000000000000001");
  CHECK(rep.first_output_diff->candidate_value == "1.00000000000000002");
  CHECK(rep.first_output_diff->abs_diff == "0.00000000000000001");
  REQUIRE(rep.chunk_summary.has_value());
  REQUIRE(rep.chunk_summary->chunks.size() == 1);
  const auto& chunk = rep.chunk_summary->chunks.front();
  CHECK(chunk.baseline_sha256 != chunk.candidate_sha256);
  CHECK_FALSE(chunk.matched);

  cfg.abs_tol = "1e-17";
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Match);
  REQUIRE(rep.chunk_summary.has_value());
  CHECK(rep.chunk_summary->divergent_chunks == 0);
  cfg.input_fields = {"x"};
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  REQUIRE(rep.first_input_diff.has_value());
  CHECK(rep.first_input_diff->abs_diff == "0.00000000000000001");
  cfg.field_abs_tols["x"] = "1e-17";
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Match);

  const auto quoted = must_load(R"({"x":"1.00000000000000001"})", "quoted");
  REQUIRE(DiffEngine::Compare(b, quoted, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  REQUIRE(rep.first_input_diff.has_value());
  CHECK(rep.first_input_diff->candidate_value == R"("1.00000000000000001")");
}

TEST_CASE("Adjacent integers beyond uint64 remain distinct keys with canonical chunk digests", "[diff_rules]") {
  const auto b = must_load(R"([{"id":18446744073709551616},{"id":18446744073709551617},
                               {"id":"18446744073709551616"}])", "b");
  const auto c = must_load(R"([{"id":18446744073709551617.0},{"id":1.8446744073709551616e19},
                               {"id":"18446744073709551616"}])", "c");
  DiffConfig cfg;
  DiffReport rep;
  std::string err;
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->abs_diff == "1");

  cfg.key_field = "id";
  cfg.chunk_size = 1;
  REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Match);
  CHECK(rep.aligned_record_count == 3);
  REQUIRE(rep.chunk_summary.has_value());
  REQUIRE(rep.chunk_summary->chunks.size() == 3);
  for (const auto& chunk : rep.chunk_summary->chunks) {
    CHECK(chunk.baseline_sha256 == chunk.candidate_sha256);
  }
}

TEST_CASE("Rule violations keep source steps and disambiguated keys after reordering", "[diff_rules]") {
  const auto b = must_load(R"([{"id":18446744073709551616,"x":-1},{"id":"18446744073709551616","x":2}])", "b");
  const auto c = must_load(R"([{"id":"18446744073709551616","x":-1},{"id":18446744073709551616,"x":1}])", "c");
  DiffConfig cfg;
  cfg.key_field = "id";
  RuleSpec rule;
  rule.kind = RuleKind::NonNegative;
  rule.field = "x";
  DiffReport rep;
  std::string err;
  REQUIRE(DiffEngine::Compare(b, c, cfg, {rule}, rep, err));
  CHECK(rep.verdict == Verdict::RuleViolation);
  REQUIRE(rep.records.size() == 2);
  REQUIRE(rep.violations.size() == 2);
  CHECK(rep.violations[0].key == rep.records[0].key);
  CHECK(rep.violations[1].key == rep.records[1].key);
  CHECK(rep.violations[0].key != rep.violations[1].key);
  CHECK(rep.violations[1].record_index == 1);
  CHECK(rep.violations[1].line_no == rep.records[1].candidate_line);
}

TEST_CASE("Rule files preserve numeric bounds, exact when conditions and JSON number types", "[diff_rules]") {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() / ("rd_exact_rules_" + std::to_string(stamp) + ".json");
  {
    std::ofstream file(path);
    file << R"([
      {"id":"range","kind":"bounds","field":"x","min":1.00000000000000001,"max":1.00000000000000002},
      {"id":"gate","kind":"non_negative","field":"y","when":{"field":"x","equals":1.00000000000000002}},
      {"id":"type","kind":"required_fields","fields":["x"],"types":{"x":"number"}}
    ])";
  }
  std::vector<RuleSpec> rules;
  std::string err;
  const bool loaded = LoadRulesFromFile(path, rules, err);
  std::filesystem::remove(path);
  INFO(err);
  REQUIRE(loaded);
  const auto trace = must_load(R"([
    {"x":1,"y":-1}, {"x":1.00000000000000001,"y":-1}, {"x":100000000000000002e-17,"y":-1},
    {"x":1.00000000000000003,"y":-1}, {"x":"1.00000000000000002","y":-1}
  ])", "trace");
  const auto violations = EvaluateRules(trace, "candidate", rules);
  REQUIRE(violations.size() == 4);
  CHECK(violations[0].rule_id == "range");
  CHECK(violations[0].record_index == 1);
  CHECK(violations[1].rule_id == "range");
  CHECK(violations[1].observed_value == "1.00000000000000003");
  CHECK(violations[2].rule_id == "gate");
  CHECK(violations[2].record_index == 3);
  CHECK(violations[3].rule_id == "type");
  CHECK(violations[3].record_index == 5);
}

TEST_CASE("DiffEngine separates input mismatches, truncation, and chunk digests", "[diff_rules]") {
  // Input mismatch suspends attribution -> NOT_COMPARABLE (exit 12)
  {
    auto b = must_load("{\"input\":{\"x\":1},\"out\":10}\n{\"input\":{\"x\":2},\"out\":20}\n", "b");
    auto c = must_load("{\"input\":{\"x\":1},\"out\":10}\n{\"input\":{\"x\":9},\"out\":90}\n", "c");
    DiffReport rep;
    std::string err;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
    REQUIRE(rep.first_input_diff.has_value());
    CHECK(rep.first_input_diff->field_path == "input.x");
  }

  // Asymmetric end marker / missing tail -> NOT_COMPARABLE (exit 12)
  {
    auto b = must_load("{\"a\":1}\n{\"a\":2}\n{\"_end\":true,\"count\":2}\n", "b");
    auto c = must_load("{\"a\":1}\n{\"a\":2}\n", "c");
    DiffReport rep;
    std::string err;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
  }

  // Chunk digest localization identifies exact divergent chunk
  {
    auto b = must_load("{\"v\":1}\n{\"v\":2}\n{\"v\":3}\n{\"v\":4}\n{\"v\":5}\n", "b");
    auto c = must_load("{\"v\":1}\n{\"v\":2}\n{\"v\":3}\n{\"v\":99}\n{\"v\":5}\n", "c");
    DiffConfig cfg;
    cfg.chunk_size = 2;
    DiffReport rep;
    std::string err;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.chunk_summary.has_value());
    CHECK(rep.chunk_summary->total_chunks == 3);
    CHECK(rep.chunk_summary->first_divergent_chunk == 2);
  }
}

TEST_CASE("RuleEngine evaluates all 5 declarative rule kinds independently on both sides", "[diff_rules]") {
  const nlohmann::json rules_j = nlohmann::json::parse(R"JSON({
    "rules": [
      {"id": "cons", "kind": "conservation", "lhs": ["total"], "rhs": ["a", "b"], "tol": "0.01"},
      {"id": "bnd", "kind": "bounds", "field": "temp", "min": "0", "max": "100"},
      {"id": "mono", "kind": "monotonic", "field": "t", "direction": "strictly_increasing"},
      {"id": "nn", "kind": "non_negative", "field": "a"},
      {"id": "req", "kind": "required_fields", "fields": ["id", "t"], "types": {"id": "string", "t": "number"}}
    ]
  })JSON");

  std::vector<RuleSpec> rules;
  std::string err;
  REQUIRE(LoadRulesFromJson(rules_j, rules, err));
  REQUIRE(rules.size() == 5);

  // Identical streams where BOTH violate conservation and bounds -> RULE_VIOLATION (exit 11) even with 0 diffs!
  const std::string bad_both =
      "{\"id\":\"s1\",\"t\":10,\"total\":10.0,\"a\":6.0,\"b\":5.0,\"temp\":150}\n"
      "{\"id\":\"s2\",\"t\":10,\"total\":10.0,\"a\":-1.0,\"b\":11.0,\"temp\":20}\n";
  auto b = must_load(bad_both, "b");
  auto c = must_load(bad_both, "c");

  DiffReport rep;
  REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, rules, rep, err));
  CHECK(rep.verdict == Verdict::RuleViolation);
  CHECK(rep.exit_code == 11);
  CHECK(rep.total_field_diffs == 0);
  // Both sides independently report violations (cons, bnd, mono, nn = 4 per side = 8 total).
  CHECK(rep.violations.size() == 8);
}

TEST_CASE("DiffEngine rejects invalid negative tolerances and malformed JSONL", "[diff_rules]") {
  TraceStream s;
  std::string err;
  CHECK_FALSE(LoadTraceFromString("{not json}\n", "bad", s, err));
  CHECK_FALSE(LoadTraceFromString("[1, 2, 3]", "bad_arr", s, err));

  auto b = must_load("{\"x\":1}\n", "b");
  DiffConfig bad_cfg;
  bad_cfg.abs_tol = "-0.5";
  DiffReport rep;
  CHECK_FALSE(DiffEngine::Compare(b, b, bad_cfg, {}, rep, err));
}

TEST_CASE("DiffEngine handles end-marker anomalies, type mismatches, tolerance-aware chunks, truncation retention, and malformed rules", "[diff_rules]") {
  std::string err;

  // 1. Trailing/leading dot in ResolveJsonPath must return nullptr.
  const nlohmann::json sample_obj = nlohmann::json::parse(R"({"items":[10,20]})");
  CHECK(ResolveJsonPath(sample_obj, "items.0") != nullptr);
  CHECK(ResolveJsonPath(sample_obj, "items.") == nullptr);
  CHECK(ResolveJsonPath(sample_obj, ".items") == nullptr);

  // 2. Explicit {"_end":false} on both sides -> NOT_COMPARABLE (exit 12).
  {
    auto b = must_load("{\"x\":1}\n{\"_end\":false}\n", "b");
    auto c = must_load("{\"x\":1}\n{\"_end\":false}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
  }

  // 3. Trailing records after {"_end":true} -> NOT_COMPARABLE (exit 12).
  {
    auto b = must_load("{\"x\":1}\n{\"_end\":true}\n{\"x\":2}\n", "b");
    auto c = must_load("{\"x\":1}\n{\"x\":2}\n{\"_end\":true}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
  }

  // 4. Number vs string type mismatch must display distinct baseline/candidate values.
  {
    auto b = must_load("{\"x\":100}\n", "b");
    auto c = must_load("{\"x\":\"100\"}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.first_output_diff.has_value());
    CHECK(rep.first_output_diff->baseline_value == "100");
    CHECK(rep.first_output_diff->candidate_value == "\"100\"");
  }

  // 5. Chunk digest agrees with MATCH for 1 vs 1.0 and within-tolerance numeric diffs.
  {
    auto b = must_load("{\"x\":1}\n{\"x\":10.0}\n", "b");
    auto c = must_load("{\"x\":1.0}\n{\"x\":10.005}\n", "c");
    DiffConfig cfg;
    cfg.chunk_size = 1;
    cfg.abs_tol = "0.01";
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    REQUIRE(rep.chunk_summary.has_value());
    CHECK(rep.chunk_summary->divergent_chunks == 0);
    CHECK(rep.chunk_summary->chunks[0].baseline_sha256 == rep.chunk_summary->chunks[0].candidate_sha256);
    CHECK(rep.chunk_summary->chunks[1].matched);
  }

  // 6. Report record truncation prioritizes retaining late diff records over early matches.
  {
    std::string b_lines, c_lines;
    for (int i = 1; i <= 30; ++i) {
      b_lines += "{\"i\":" + std::to_string(i) + ",\"v\":1}\n";
      c_lines += "{\"i\":" + std::to_string(i) + ",\"v\":" + std::to_string(i == 28 ? 99 : 1) + "}\n";
    }
    auto b = must_load(b_lines, "b");
    auto c = must_load(c_lines, "c");
    DiffConfig cfg;
    cfg.max_records_in_report = 10;
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.records_truncated);
    CHECK(rep.records.size() == 10);
    bool found_28 = false;
    for (const auto& rec : rep.records) {
      if (rec.record_index == 28 && rec.status == "diff") found_28 = true;
    }
    CHECK(found_28);
  }

  // 7. Malformed rule field types & non-object when/types return false cleanly (never throw/silently ignore).
  {
    std::vector<RuleSpec> rules;
    CHECK_FALSE(LoadRulesFromJson(nlohmann::json::parse(R"([{"id":123,"kind":"non_negative","field":"x"}])"), rules, err));
    CHECK_FALSE(LoadRulesFromJson(nlohmann::json::parse(R"([{"kind":"non_negative","field":"x","when":"bad"}])"), rules, err));
    CHECK_FALSE(LoadRulesFromJson(nlohmann::json::parse(R"([{"kind":"required_fields","fields":["x"],"types":["bad"]}])"), rules, err));
  }
}

TEST_CASE("Stage 2A P1: input/output tolerance isolation and array/prefix field tolerances", "[diff_rules]") {
  std::string err;

  // 1. Global --tol / --rel-tol and leaf --field-tol MUST NOT mask input.* differences!
  {
    auto b = must_load(R"({"input":{"price":100.0},"output":{"price":200.0}})" "\n", "b");
    auto c = must_load(R"({"input":{"price":100.4},"output":{"price":200.0}})" "\n", "c");
    DiffConfig cfg;
    cfg.abs_tol = "0.5";
    cfg.rel_tol = "0.5";
    cfg.field_abs_tols["price"] = "0.5";
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
    REQUIRE(rep.first_input_diff.has_value());
    CHECK(rep.first_input_diff->field_path == "input.price");
    CHECK(rep.first_input_diff->tolerance == "exact");

    // Explicit full input path IS honored when requested by user.
    cfg.field_abs_tols["input.price"] = "0.5";
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    CHECK(rep.exit_code == 0);
  }

  // 2. Same isolation for explicit --input-fields.
  {
    auto b = must_load(R"({"req":{"vec":[1.0,2.0]},"out":10})" "\n", "b");
    auto c = must_load(R"({"req":{"vec":[1.05,2.0]},"out":10})" "\n", "c");
    DiffConfig cfg;
    cfg.input_fields = {"req"};
    cfg.abs_tol = "0.1";
    cfg.field_abs_tols["vec"] = "0.1";
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);

    // Explicit input prefix req.vec allows tolerance on req.vec.0.
    cfg.field_abs_tols["req.vec"] = "0.1";
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
  }

  // 3. Array elements and nested objects respect --field-tol and --field-rel-tol by prefix.
  {
    auto b = must_load(R"({"com_m":[1.0,2.0],"nested":{"sub":{"x":100.0}},"output":{"arr":[10.0,20.0]}})" "\n", "b");
    auto c = must_load(R"({"com_m":[1.005,2.0],"nested":{"sub":{"x":100.5}},"output":{"arr":[10.005,20.0]}})" "\n", "c");
    DiffConfig cfg;
    cfg.field_abs_tols["com_m"] = "0.01";
    cfg.field_rel_tols["nested"] = "0.01";
    cfg.field_abs_tols["arr"] = "0.01";
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    CHECK(rep.exit_code == 0);

    cfg.field_abs_tols["com_m"] = "0.001";
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    REQUIRE(rep.first_output_diff.has_value());
    CHECK(rep.first_output_diff->field_path == "com_m.0");
    CHECK(rep.first_output_diff->tolerance == "abs=0.001");
  }
}

TEST_CASE("Nested input fields retain their attribution when an ancestor disappears or changes type", "[diff_rules]") {
  const auto baseline = must_load(R"({"ctx":{"seed":1},"y":5})", "b");
  DiffConfig cfg;
  cfg.input_fields = {"ctx.seed"};
  cfg.field_abs_tols["ctx.seed"] = "10";
  DiffReport rep;
  std::string err;

  for (const auto* data : {R"({"y":5})", R"({"ctx":null,"y":5})", R"({"ctx":7,"y":5})",
                           R"({"ctx":[],"y":5})", R"({"ctx":{},"y":5})"}) {
    CAPTURE(data);
    const auto candidate = must_load(data, "c");
    REQUIRE(DiffEngine::Compare(baseline, candidate, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
    REQUIRE(rep.first_input_diff.has_value());
    CHECK(rep.first_input_diff->field_path == "ctx.seed");
    CHECK(rep.first_input_diff->baseline_value == "1");
    CHECK(rep.first_input_diff->candidate_value == "<missing>");
    CHECK_FALSE(rep.first_output_diff.has_value());
    CHECK(rep.total_field_diffs == 1);

    REQUIRE(DiffEngine::Compare(candidate, baseline, cfg, {}, rep, err));
    REQUIRE(rep.first_input_diff.has_value());
    CHECK(rep.first_input_diff->baseline_value == "<missing>");
    CHECK(rep.first_input_diff->candidate_value == "1");
  }

  // An absent array element can contain both an input and an unrelated output.
  cfg.input_fields = {"runs.1.ctx.seed"};
  const auto runs = must_load(R"({"runs":[{},{"ctx":{"seed":1,"score":3}}]})", "b");
  const auto shorter = must_load(R"({"runs":[{}]})", "c");
  REQUIRE(DiffEngine::Compare(runs, shorter, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  REQUIRE(rep.first_input_diff.has_value());
  CHECK(rep.first_input_diff->field_path == "runs.1.ctx.seed");
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->field_path == "runs.1.ctx.score");

  // Neither side supplies the declared input, so losing only a sibling remains an output diff.
  const auto scores = must_load(R"({"runs":[{},{"ctx":{"score":3}}]})", "b");
  REQUIRE(DiffEngine::Compare(scores, shorter, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK_FALSE(rep.first_input_diff.has_value());

  cfg.ignore_fields = {"runs.1.ctx.seed"};
  REQUIRE(DiffEngine::Compare(runs, shorter, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Diff);
  CHECK_FALSE(rep.first_input_diff.has_value());
  cfg.ignore_fields = {"runs.1"};
  REQUIRE(DiffEngine::Compare(runs, shorter, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::Match);

  cfg.ignore_fields.clear();
  cfg.input_fields = {"ctx.area.seed.id"};
  const auto dotted_key = must_load(R"({"ctx":{"area":{"seed.id":1,"score":3}}})", "b");
  const auto absent = must_load("{}", "c");
  REQUIRE(DiffEngine::Compare(dotted_key, absent, cfg, {}, rep, err));
  CHECK(rep.verdict == Verdict::NotComparable);
  REQUIRE(rep.first_input_diff.has_value());
  CHECK(rep.first_input_diff->field_path == "ctx.area.seed.id");
  REQUIRE(rep.first_output_diff.has_value());
  CHECK(rep.first_output_diff->field_path == "ctx.area.score");
}

TEST_CASE("An oversized chunk still covers the full trace", "[diff_rules]") {
  const auto baseline = must_load("{\"x\":1}\n{\"x\":2}\n", "b");
  const auto candidate = must_load("{\"x\":1}\n{\"x\":3}\n", "c");
  DiffConfig cfg;
  cfg.chunk_size = std::numeric_limits<size_t>::max();
  cfg.max_records_in_report = 0;
  DiffReport report;
  std::string err;
  REQUIRE(DiffEngine::Compare(baseline, candidate, cfg, {}, report, err));
  CHECK(report.verdict == Verdict::Diff);
  CHECK(report.records.empty());
  CHECK(report.records_truncated);
  const auto& policy = report.metadata.at("comparison_policy");
  CHECK(policy.at("chunk_size") == cfg.chunk_size);
  CHECK(policy.at("max_records_in_report") == 0);
  REQUIRE(report.chunk_summary.has_value());
  REQUIRE(report.chunk_summary->chunks.size() == 1);
  CHECK(report.chunk_summary->chunks.front().start_record == 1);
  CHECK(report.chunk_summary->chunks.front().end_record == 2);
  CHECK(report.chunk_summary->divergent_chunks == 1);
}

TEST_CASE("Stage 2A P1: clean dropped/extra records return DIFF while truncation stays NOT_COMPARABLE", "[diff_rules]") {
  std::string err;

  // 1. Positional mode WITH valid _end on both sides: dropped candidate record -> DIFF (10)
  {
    auto b = must_load("{\"v\":1}\n{\"v\":2}\n{\"_end\":true,\"count\":2}\n", "b");
    auto c = must_load("{\"v\":1}\n{\"_end\":true,\"count\":1}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    REQUIRE(rep.records.size() == 2);
    CHECK(rep.records[1].status == "missing_candidate");
  }

  // 2. Positional mode WITH valid _end on both sides: extra candidate record -> DIFF (10)
  {
    auto b = must_load("{\"v\":1}\n{\"_end\":true,\"count\":1}\n", "b");
    auto c = must_load("{\"v\":1}\n{\"v\":2}\n{\"_end\":true,\"count\":2}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    REQUIRE(rep.records.size() == 2);
    CHECK(rep.records[1].status == "missing_baseline");
  }

  // 3. Positional mode WITHOUT _end markers: length mismatch still indicates truncation -> NOT_COMPARABLE (12)
  {
    auto b = must_load("{\"v\":1}\n{\"v\":2}\n", "b");
    auto c = must_load("{\"v\":1}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);
  }

  // 4. Keyed mode WITHOUT _end: mid-stream missing/extra key -> DIFF (10); tail truncation -> NOT_COMPARABLE (12)
  {
    DiffConfig cfg;
    cfg.key_field = "id";
    DiffReport rep;

    auto b_mid = must_load("{\"id\":1,\"v\":10}\n{\"id\":2,\"v\":20}\n{\"id\":3,\"v\":30}\n", "b");
    auto c_mid = must_load("{\"id\":1,\"v\":10}\n{\"id\":3,\"v\":30}\n", "c");
    REQUIRE(DiffEngine::Compare(b_mid, c_mid, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
    CHECK(rep.records[1].status == "missing_candidate");

    auto c_extra = must_load("{\"id\":1,\"v\":10}\n{\"id\":2,\"v\":20}\n{\"id\":25,\"v\":25}\n{\"id\":3,\"v\":30}\n", "c_extra");
    REQUIRE(DiffEngine::Compare(b_mid, c_extra, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);

    // Tail truncation (no _end) -> NOT_COMPARABLE (12)
    auto c_trunc = must_load("{\"id\":1,\"v\":10}\n{\"id\":2,\"v\":20}\n", "c_trunc");
    REQUIRE(DiffEngine::Compare(b_mid, c_trunc, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK(rep.exit_code == 12);

    // Tail drop WITH clean _end on both sides -> DIFF (10)
    auto b_end = must_load("{\"id\":1,\"v\":10}\n{\"id\":2,\"v\":20}\n{\"_end\":true,\"count\":2}\n", "b_end");
    auto c_end = must_load("{\"id\":1,\"v\":10}\n{\"_end\":true,\"count\":1}\n", "c_end");
    REQUIRE(DiffEngine::Compare(b_end, c_end, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.exit_code == 10);
  }
}

TEST_CASE("Stage 2A P1: strict end-marker validation, typed --key canonicalization, and RuleEngine strictness", "[diff_rules]") {
  std::string err;

  // 1. Strict _end marker validation: malformed count, bad status, unvalidated checksum/sha256, sticky _end:false
  {
    const std::vector<std::string> bad_markers = {
        "{\"x\":1}\n{\"_end\":true,\"count\":-5}\n",
        "{\"x\":1}\n{\"_end\":true,\"count\":\"1\"}\n",
        "{\"x\":1}\n{\"_end\":true,\"count\":1.5}\n",
        "{\"x\":1}\n{\"_end\":true,\"status\":\"failed\"}\n",
        "{\"x\":1}\n{\"_end\":true,\"status\":200}\n",
        "{\"x\":1}\n{\"_end\":true,\"checksum\":\"deadbeef\"}\n",
        "{\"x\":1}\n{\"_end\":true,\"sha256\":\"deadbeef\"}\n",
        "{\"x\":1}\n{\"_end\":false}\n{\"_end\":true,\"count\":1}\n",
    };
    DiffConfig cfg;
    cfg.require_end_marker = true;
    for (const auto& payload : bad_markers) {
      auto s = must_load(payload, "bad_end");
      DiffReport rep;
      REQUIRE(DiffEngine::Compare(s, s, cfg, {}, rep, err));
      CHECK(rep.verdict == Verdict::NotComparable);
      CHECK(rep.exit_code == 12);
    }

    // Valid status values ("ok", "completed", "complete") succeed.
    for (const char* ok_status : {"ok", "completed", "complete"}) {
      auto s = must_load(std::string("{\"x\":1}\n{\"_end\":true,\"count\":1,\"status\":\"") + ok_status + "\"}\n", "ok");
      DiffReport rep;
      REQUIRE(DiffEngine::Compare(s, s, cfg, {}, rep, err));
      CHECK(rep.verdict == Verdict::Match);
      CHECK(rep.exit_code == 0);
    }
  }

  // 2. --key canonicalization: 1 == 1.0 == 1e0, while 1 != "1", true != "true", "" rejected consistently
  {
    const auto j_int = nlohmann::json::parse(R"({"id":1})");
    const auto j_flt = nlohmann::json::parse(R"({"id":1.0})");
    const auto j_sci = nlohmann::json::parse(R"({"id":1e0})");
    const auto j_str = nlohmann::json::parse(R"({"id":"1"})");
    const auto j_bool = nlohmann::json::parse(R"({"id":true})");
    const auto j_bstr = nlohmann::json::parse(R"({"id":"true"})");
    const auto j_empty = nlohmann::json::parse(R"({"id":""})");

    CHECK(ExtractScalarKey(j_int, "id") == ExtractScalarKey(j_flt, "id"));
    CHECK(ExtractScalarKey(j_int, "id") == ExtractScalarKey(j_sci, "id"));
    CHECK(ExtractScalarKey(j_int, "id") != ExtractScalarKey(j_str, "id"));
    CHECK(ExtractScalarKey(j_bool, "id") != ExtractScalarKey(j_bstr, "id"));
    CHECK_FALSE(ExtractScalarKey(j_empty, "id").has_value());

    DiffConfig cfg;
    cfg.key_field = "id";
    DiffReport rep;

    // 1 vs 1.0 aligns and matches with human-readable key "1"
    auto b_num = must_load("{\"id\":1,\"v\":10}\n{\"_end\":true,\"count\":1}\n", "b");
    auto c_flt = must_load("{\"id\":1.0,\"v\":10}\n{\"_end\":true,\"count\":1}\n", "c");
    REQUIRE(DiffEngine::Compare(b_num, c_flt, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);
    REQUIRE(rep.records.size() == 1);
    CHECK(rep.records[0].key == "1");

    // 1 vs "1" does NOT collide (clean DIFF with disambiguated keys "1" and "\"1\"")
    auto c_str = must_load("{\"id\":\"1\",\"v\":10}\n{\"_end\":true,\"count\":1}\n", "c_str");
    REQUIRE(DiffEngine::Compare(b_num, c_str, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.records.size() == 2);
    CHECK(rep.records[0].key == "1");
    CHECK(rep.records[1].key == "\"1\"");

    // Empty string key -> NOT_COMPARABLE (consistent with TraceReducer)
    auto b_emp = must_load("{\"id\":\"\",\"v\":10}\n", "b_emp");
    REQUIRE(DiffEngine::Compare(b_emp, b_emp, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
  }

  // 3. RuleEngine strictness: reject unknown types key, allow conservation tol:null, distinguish missing vs non-numeric
  {
    std::vector<RuleSpec> rules;
    CHECK_FALSE(LoadRulesFromJson(
        nlohmann::json::parse(R"([{"id":"r1","kind":"required_fields","fields":["a"],"types":{"a":"number","b_typo":"number"}}])"),
        rules, err));
    CHECK(err.find("b_typo") != std::string::npos);

    REQUIRE(LoadRulesFromJson(
        nlohmann::json::parse(R"([
          {"id":"cons_null","kind":"conservation","lhs":["a"],"rhs":["b"],"tol":null},
          {"id":"bnd","kind":"bounds","field":"x","min":0,"max":10}
        ])"),
        rules, err));
    REQUIRE(rules.size() == 2);
    CHECK(rules[0].parsed_tol.has_value());
    CHECK(rules[0].parsed_tol->ToString() == "0");
    CHECK(rules[1].parsed_min.has_value());
    CHECK(rules[1].parsed_max.has_value());

    // Reject non-numeric/non-string tol or min/max at load time.
    std::vector<RuleSpec> bad_rules;
    CHECK_FALSE(LoadRulesFromJson(
        nlohmann::json::parse(R"([{"id":"bad_tol","kind":"conservation","lhs":["a"],"rhs":["b"],"tol":true}])"),
        bad_rules, err));

    // Distinguish <missing> vs <non-numeric: ...> in violation observed_value.
    auto stream = must_load(
        "{\"a\":1,\"b\":1}\n"
        "{\"a\":1,\"b\":\"oops\",\"x\":\"not_num\"}\n",
        "s");
    const auto viols = EvaluateRules(stream, "candidate", rules);
    bool saw_missing = false;
    bool saw_non_numeric_str = false;
    for (const auto& v : viols) {
      if (v.rule_id == "bnd" && v.record_index == 1 && v.observed_value == "<missing>") {
        saw_missing = true;
      }
      if (v.rule_id == "bnd" && v.record_index == 2 && v.observed_value.find("<non-numeric:") == 0) {
        saw_non_numeric_str = true;
      }
    }
    CHECK(saw_missing);
    CHECK(saw_non_numeric_str);
  }
}

TEST_CASE("Stage 2B coverage: RuleEngine when/monotonic/one-sided-bounds/types/conservation-missing/array-paths", "[diff_rules]") {
  std::string err;
  std::vector<RuleSpec> rules;
  REQUIRE(LoadRulesFromJson(
      nlohmann::json::parse(R"([
        {"id":"when_nn","kind":"non_negative","field":"bal","when":{"field":"active","equals":true}},
        {"id":"mono_nd","kind":"monotonic","field":"nd","direction":"non_decreasing"},
        {"id":"mono_ni","kind":"monotonic","field":"ni","direction":"non_increasing"},
        {"id":"mono_sd","kind":"monotonic","field":"sd","direction":"strictly_decreasing"},
        {"id":"min_only","kind":"bounds","field":"lo","min":5},
        {"id":"max_only","kind":"bounds","field":"hi","max":10},
        {"id":"req_types","kind":"required_fields","fields":["tag","cnt"],"types":{"tag":"string","cnt":"number"}},
        {"id":"cons_miss","kind":"conservation","lhs":["in_a"],"rhs":["out_b"],"tol":"0"},
        {"id":"arr_bnd","kind":"bounds","field":"com_m.0","min":0,"max":1}
      ])"),
      rules, err));

  auto stream = must_load(
      R"({"active":false,"bal":-99,"nd":1,"ni":10,"sd":10,"lo":5,"hi":10,"tag":"ok","cnt":1,"in_a":5,"out_b":5,"com_m":[0.5,0.2]})" "\n"
      R"({"active":true,"bal":-1,"nd":1,"ni":10,"sd":10,"lo":4,"hi":11,"tag":42,"cnt":"bad","in_a":5,"com_m":[1.5,0.2]})" "\n"
      R"({"active":true,"bal":2,"nd":0,"ni":11,"sd":9,"lo":6,"hi":9,"tag":"ok","cnt":2,"in_a":5,"out_b":5,"com_m":[0.2,0.2]})" "\n",
      "s");

  const auto viols = EvaluateRules(stream, "candidate", rules);
  auto has_viol = [&](const std::string& id, uint64_t rec_idx) {
    for (const auto& v : viols) {
      if (v.rule_id == id && v.record_index == rec_idx) return true;
    }
    return false;
  };

  // when_nn skips record 1 (active=false), catches record 2 (active=true, bal=-1), passes record 3
  CHECK_FALSE(has_viol("when_nn", 1));
  CHECK(has_viol("when_nn", 2));
  CHECK_FALSE(has_viol("when_nn", 3));

  // monotonic directions
  CHECK_FALSE(has_viol("mono_nd", 2)); // 1 -> 1 ok for non_decreasing
  CHECK(has_viol("mono_nd", 3));       // 1 -> 0 fails non_decreasing
  CHECK_FALSE(has_viol("mono_ni", 2)); // 10 -> 10 ok for non_increasing
  CHECK(has_viol("mono_ni", 3));       // 10 -> 11 fails non_increasing
  CHECK(has_viol("mono_sd", 2));       // 10 -> 10 fails strictly_decreasing
  CHECK_FALSE(has_viol("mono_sd", 3)); // 10 -> 9 ok for strictly_decreasing

  // one-sided bounds
  CHECK_FALSE(has_viol("min_only", 1));
  CHECK(has_viol("min_only", 2));
  CHECK_FALSE(has_viol("max_only", 1));
  CHECK(has_viol("max_only", 2));

  // required_fields type mismatch on record 2
  CHECK(has_viol("req_types", 2));

  // conservation missing field (out_b absent on record 2)
  CHECK(has_viol("cons_miss", 2));

  // array-index dotted path com_m.0
  CHECK_FALSE(has_viol("arr_bnd", 1));
  CHECK(has_viol("arr_bnd", 2));
  CHECK_FALSE(has_viol("arr_bnd", 3));
}

TEST_CASE("Stage 2B coverage: DiffEngine JSON-array, rel-tol, input-fields, require-end-marker, keyed errors, nested arrays, bounded retention", "[diff_rules]") {
  std::string err;

  // 1. JSON array [...] input + global rel-tol & field-rel-tol
  {
    auto b = must_load(R"([{"id":1,"x":100,"y":100},{"_end":true,"count":1}])", "b_arr");
    auto c = must_load(R"([{"id":1,"x":100.5,"y":104.0},{"_end":true,"count":1}])", "c_arr");
    CHECK(b.was_json_array);
    CHECK(c.was_json_array);

    DiffConfig cfg;
    cfg.rel_tol = "0.01";               // 1% allows x=100 vs 100.5
    cfg.field_rel_tols["y"] = "0.05";   // 5% allows y=100 vs 104.0
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Match);

    cfg.field_rel_tols["y"] = "0.02";   // 2% rejects y=100 vs 104.0
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.first_output_diff.has_value());
    CHECK(rep.first_output_diff->field_path == "y");
  }

  // 2. Explicit --input-fields triggers NOT_COMPARABLE on mismatch
  {
    auto b = must_load("{\"param\":10,\"out\":1}\n{\"_end\":true,\"count\":1}\n", "b");
    auto c = must_load("{\"param\":11,\"out\":1}\n{\"_end\":true,\"count\":1}\n", "c");
    DiffConfig cfg;
    cfg.input_fields.push_back("param");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    REQUIRE(rep.first_input_diff.has_value());
    CHECK(rep.first_input_diff->field_path == "param");
  }

  // 3. --require-end-marker rejects streams lacking _end
  {
    auto b = must_load("{\"v\":1}\n", "b");
    auto c = must_load("{\"v\":1}\n", "c");
    DiffConfig cfg;
    cfg.require_end_marker = true;
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
    CHECK_FALSE(rep.not_comparable_reasons.empty());
  }

  // 4. Keyed errors: missing key field & duplicate key -> NOT_COMPARABLE
  {
    DiffConfig cfg;
    cfg.key_field = "k";
    DiffReport rep;

    auto b_miss = must_load("{\"v\":1}\n", "b_miss");
    REQUIRE(DiffEngine::Compare(b_miss, b_miss, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);

    auto b_dup = must_load("{\"k\":\"a\",\"v\":1}\n{\"k\":\"a\",\"v\":2}\n", "b_dup");
    REQUIRE(DiffEngine::Compare(b_dup, b_dup, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::NotComparable);
  }

  // 5. Nested array length & element diffs
  {
    auto b = must_load("{\"arr\":[[1,2],[3,4]]}\n{\"_end\":true,\"count\":1}\n", "b");
    auto c = must_load("{\"arr\":[[1,9],[3,4,5]]}\n{\"_end\":true,\"count\":1}\n", "c");
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, DiffConfig{}, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    REQUIRE(rep.records.size() == 1);
    bool saw_elem_diff = false;
    bool saw_len_diff = false;
    for (const auto& fd : rep.records[0].field_diffs) {
      if (fd.field_path == "arr.0.1") saw_elem_diff = true;
      if (fd.field_path == "arr.1.length" || fd.field_path == "arr.1.2") saw_len_diff = true;
    }
    CHECK(saw_elem_diff);
    CHECK(saw_len_diff);
  }

  // 6. Large-trace single-pass bounded retention: late diffs retained in order without dropping!
  {
    std::string b_raw;
    std::string c_raw;
    constexpr uint64_t kN = 1200;
    for (uint64_t i = 1; i <= kN; ++i) {
      b_raw += "{\"i\":" + std::to_string(i) + ",\"v\":" + std::to_string(i) + "}\n";
      const uint64_t cv = (i == 5 || i == 1195) ? (i + 100) : i;
      c_raw += "{\"i\":" + std::to_string(i) + ",\"v\":" + std::to_string(cv) + "}\n";
    }
    b_raw += "{\"_end\":true,\"count\":1200}\n";
    c_raw += "{\"_end\":true,\"count\":1200}\n";

    auto b = must_load(b_raw, "big_b");
    auto c = must_load(c_raw, "big_c");
    DiffConfig cfg;
    cfg.max_records_in_report = 20;
    DiffReport rep;
    REQUIRE(DiffEngine::Compare(b, c, cfg, {}, rep, err));
    CHECK(rep.verdict == Verdict::Diff);
    CHECK(rep.records_truncated);
    CHECK(rep.total_diff_records == 2);
    CHECK(rep.records.size() == 20);

    bool found_5 = false;
    bool found_1195 = false;
    uint64_t prev_idx = 0;
    for (const auto& rec : rep.records) {
      CHECK(rec.record_index > prev_idx);
      prev_idx = rec.record_index;
      if (rec.record_index == 5 && rec.status == "diff") found_5 = true;
      if (rec.record_index == 1195 && rec.status == "diff") found_1195 = true;
    }
    CHECK(found_5);
    CHECK(found_1195);
  }
}

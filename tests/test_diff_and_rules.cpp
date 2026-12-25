#include <catch_amalgamated.hpp>

#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/trace/trace_record.hpp"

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

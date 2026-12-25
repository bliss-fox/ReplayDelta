#include "replaydelta/core/trace/diff_engine.hpp"

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace replaydelta::core {

namespace {

struct ParsedTolerances {
  std::optional<BigDecimal> global_abs;
  std::optional<BigDecimal> global_rel;
  std::map<std::string, BigDecimal> field_abs;
  std::map<std::string, BigDecimal> field_rel;
};

bool parse_nonneg_tol(const std::string& raw,
                      const std::string& label,
                      BigDecimal& out,
                      std::string& error) {
  auto d = BigDecimal::Parse(raw);
  if (!d.has_value() || d->IsNegative()) {
    error = "Invalid non-negative tolerance for " + label + ": '" + raw + "'";
    return false;
  }
  out = std::move(*d);
  return true;
}

bool parse_all_tolerances(const DiffConfig& cfg, ParsedTolerances& out, std::string& error) {
  out = ParsedTolerances{};
  if (cfg.abs_tol.has_value()) {
    BigDecimal d;
    if (!parse_nonneg_tol(*cfg.abs_tol, "--tol", d, error)) return false;
    out.global_abs = std::move(d);
  }
  if (cfg.rel_tol.has_value()) {
    BigDecimal d;
    if (!parse_nonneg_tol(*cfg.rel_tol, "--rel-tol", d, error)) return false;
    out.global_rel = std::move(d);
  }
  for (const auto& [k, v] : cfg.field_abs_tols) {
    BigDecimal d;
    if (!parse_nonneg_tol(v, "--field-tol " + k, d, error)) return false;
    out.field_abs[k] = std::move(d);
  }
  for (const auto& [k, v] : cfg.field_rel_tols) {
    BigDecimal d;
    if (!parse_nonneg_tol(v, "--field-rel-tol " + k, d, error)) return false;
    out.field_rel[k] = std::move(d);
  }
  return true;
}

bool path_matches_prefix(std::string_view full_path, std::string_view prefix) noexcept {
  if (full_path == prefix) return true;
  if (full_path.size() > prefix.size() &&
      full_path.substr(0, prefix.size()) == prefix &&
      full_path[prefix.size()] == '.') {
    return true;
  }
  return false;
}

bool is_ignored(std::string_view full_path, const std::vector<std::string>& ignore_fields) noexcept {
  for (const auto& ig : ignore_fields) {
    if (!ig.empty() && path_matches_prefix(full_path, ig)) {
      return true;
    }
  }
  return false;
}

bool is_input_path(std::string_view full_path,
                   const std::vector<std::string>& explicit_input_fields,
                   bool auto_detect_input) noexcept {
  if (!explicit_input_fields.empty()) {
    for (const auto& f : explicit_input_fields) {
      if (!f.empty() && path_matches_prefix(full_path, f)) {
        return true;
      }
    }
    return false;
  }
  if (auto_detect_input) {
    return path_matches_prefix(full_path, "input");
  }
  return false;
}

std::optional<BigDecimal> lookup_field_tol(const std::map<std::string, BigDecimal>& table,
                                           const std::optional<BigDecimal>& global_tol,
                                           std::string_view field_path) {
  const std::string exact_key(field_path);
  if (auto it = table.find(exact_key); it != table.end()) {
    return it->second;
  }
  // If field_path is nested (e.g. "output.price"), allow unqualified rule "price" to apply.
  const size_t last_dot = field_path.rfind('.');
  if (last_dot != std::string_view::npos && last_dot + 1 < field_path.size()) {
    const std::string leaf(field_path.substr(last_dot + 1));
    if (auto it = table.find(leaf); it != table.end()) {
      return it->second;
    }
  }
  return global_tol;
}

std::string format_tol_desc(const std::optional<BigDecimal>& abs_tol,
                            const std::optional<BigDecimal>& rel_tol) {
  if (!abs_tol.has_value() && !rel_tol.has_value()) {
    return "exact";
  }
  std::string out;
  if (abs_tol.has_value()) {
    out += "abs=" + abs_tol->ToString();
  }
  if (rel_tol.has_value()) {
    if (!out.empty()) out += ", ";
    out += "rel=" + rel_tol->ToString();
  }
  return out;
}

std::string json_scalar_preview(const nlohmann::json& v, bool quote_strings = false) {
  if (v.is_string() && !quote_strings) return v.get<std::string>();
  return v.dump();
}

void diff_json_values(const nlohmann::json& b,
                      const nlohmann::json& c,
                      const std::string& path,
                      uint64_t record_index,
                      uint64_t b_line,
                      uint64_t c_line,
                      const std::string& key,
                      const DiffConfig& cfg,
                      const ParsedTolerances& tols,
                      bool auto_detect_input,
                      std::vector<FieldDiff>& out_diffs) {
  if (!path.empty() && is_ignored(path, cfg.ignore_fields)) {
    return;
  }

  const bool input_flag = !path.empty() && is_input_path(path, cfg.input_fields, auto_detect_input);

  // Numeric comparison via arbitrary-precision BigDecimal.
  if (b.is_number() && c.is_number()) {
    const auto bd = BigDecimal::FromJsonNumber(b);
    const auto cd = BigDecimal::FromJsonNumber(c);
    if (bd.has_value() && cd.has_value()) {
      const auto abs_tol = lookup_field_tol(tols.field_abs, tols.global_abs, path);
      const auto rel_tol = lookup_field_tol(tols.field_rel, tols.global_rel, path);
      if (BigDecimal::IsWithinTolerance(*bd, *cd, abs_tol, rel_tol)) {
        return;
      }
      FieldDiff fd;
      fd.record_index = record_index;
      fd.baseline_line = b_line;
      fd.candidate_line = c_line;
      fd.key = key;
      fd.field_path = path.empty() ? "<root>" : path;
      fd.baseline_value = bd->ToString();
      fd.candidate_value = cd->ToString();
      fd.abs_diff = BigDecimal::AbsDiff(*bd, *cd).ToString();
      fd.tolerance = format_tol_desc(abs_tol, rel_tol);
      fd.is_input_field = input_flag;
      out_diffs.push_back(std::move(fd));
      return;
    }
  }

  // Object comparison (sorted union of keys for deterministic output).
  if (b.is_object() && c.is_object()) {
    std::set<std::string> keys;
    for (auto it = b.begin(); it != b.end(); ++it) keys.insert(it.key());
    for (auto it = c.begin(); it != c.end(); ++it) keys.insert(it.key());

    for (const auto& k : keys) {
      const std::string child_path = path.empty() ? k : (path + "." + k);
      if (is_ignored(child_path, cfg.ignore_fields)) {
        continue;
      }
      const bool in_b = b.contains(k);
      const bool in_c = c.contains(k);
      const bool child_input = is_input_path(child_path, cfg.input_fields, auto_detect_input);
      if (in_b && !in_c) {
        out_diffs.push_back(FieldDiff{
            record_index, b_line, c_line, key, child_path,
            json_scalar_preview(b.at(k)), "<missing>", "", "exact", child_input});
      } else if (!in_b && in_c) {
        out_diffs.push_back(FieldDiff{
            record_index, b_line, c_line, key, child_path,
            "<missing>", json_scalar_preview(c.at(k)), "", "exact", child_input});
      } else {
        diff_json_values(b.at(k), c.at(k), child_path, record_index, b_line, c_line, key,
                         cfg, tols, auto_detect_input, out_diffs);
      }
    }
    return;
  }

  // Array comparison.
  if (b.is_array() && c.is_array()) {
    const size_t max_len = std::max(b.size(), c.size());
    for (size_t i = 0; i < max_len; ++i) {
      const std::string child_path = path.empty() ? std::to_string(i) : (path + "." + std::to_string(i));
      if (is_ignored(child_path, cfg.ignore_fields)) {
        continue;
      }
      const bool child_input = is_input_path(child_path, cfg.input_fields, auto_detect_input);
      if (i >= b.size()) {
        out_diffs.push_back(FieldDiff{
            record_index, b_line, c_line, key, child_path,
            "<missing>", json_scalar_preview(c[i]), "", "exact", child_input});
      } else if (i >= c.size()) {
        out_diffs.push_back(FieldDiff{
            record_index, b_line, c_line, key, child_path,
            json_scalar_preview(b[i]), "<missing>", "", "exact", child_input});
      } else {
        diff_json_values(b[i], c[i], child_path, record_index, b_line, c_line, key,
                         cfg, tols, auto_detect_input, out_diffs);
      }
    }
    return;
  }

  // Fallback exact equality for strings, booleans, nulls, and mismatched types.
  if (b != c) {
    const bool type_mismatch = (b.type() != c.type()) && !(b.is_number() && c.is_number());
    out_diffs.push_back(FieldDiff{
        record_index, b_line, c_line, key, path.empty() ? "<root>" : path,
        json_scalar_preview(b, type_mismatch), json_scalar_preview(c, type_mismatch),
        "", "exact", input_flag});
  }
}

nlohmann::json canonicalize_for_digest(const nlohmann::json& v,
                                       const std::string& path,
                                       const std::vector<std::string>& ignore_fields) {
  if (v.is_number()) {
    if (auto dec = BigDecimal::FromJsonNumber(v); dec.has_value()) {
      return nlohmann::json{{"$num", dec->ToString()}};
    }
    return v;
  }
  if (v.is_object()) {
    nlohmann::json out = nlohmann::json::object();
    for (auto it = v.begin(); it != v.end(); ++it) {
      const std::string child = path.empty() ? it.key() : (path + "." + it.key());
      if (is_ignored(child, ignore_fields)) {
        continue;
      }
      out[it.key()] = canonicalize_for_digest(it.value(), child, ignore_fields);
    }
    return out;
  }
  if (v.is_array()) {
    nlohmann::json out = nlohmann::json::array();
    for (size_t i = 0; i < v.size(); ++i) {
      const std::string child = path.empty() ? std::to_string(i) : (path + "." + std::to_string(i));
      if (is_ignored(child, ignore_fields)) {
        continue;
      }
      out.push_back(canonicalize_for_digest(v[i], child, ignore_fields));
    }
    return out;
  }
  return v;
}

struct AlignedPair {
  uint64_t record_index{0};
  std::string key;
  const TraceRecord* baseline{nullptr};
  const TraceRecord* candidate{nullptr};
};

ChunkDigestSummary compute_chunk_summary(const std::vector<AlignedPair>& pairs,
                                         const std::vector<bool>& record_has_diff,
                                         size_t chunk_size,
                                         const std::vector<std::string>& ignore_fields,
                                         bool has_tolerances) {
  ChunkDigestSummary summary;
  summary.chunk_size = chunk_size;
  if (chunk_size == 0 || pairs.empty()) {
    return summary;
  }
  const size_t total = (pairs.size() + chunk_size - 1) / chunk_size;
  summary.total_chunks = total;
  summary.chunks.reserve(total);

  for (size_t c = 0; c < total; ++c) {
    const size_t start = c * chunk_size;
    const size_t end = std::min(pairs.size(), start + chunk_size);
    std::string b_buf;
    std::string c_buf;
    bool chunk_semantic_diff = false;
    for (size_t i = start; i < end; ++i) {
      if (i < record_has_diff.size() && record_has_diff[i]) {
        chunk_semantic_diff = true;
      }
      if (pairs[i].baseline != nullptr) {
        b_buf += canonicalize_for_digest(pairs[i].baseline->data, "", ignore_fields).dump();
      } else {
        b_buf += "<missing>";
      }
      b_buf.push_back('\n');

      if (pairs[i].candidate != nullptr) {
        c_buf += canonicalize_for_digest(pairs[i].candidate->data, "", ignore_fields).dump();
      } else {
        c_buf += "<missing>";
      }
      c_buf.push_back('\n');
    }
    ChunkDigestEntry entry;
    entry.chunk_index = static_cast<uint64_t>(c + 1);
    entry.start_record = static_cast<uint64_t>(start + 1);
    entry.end_record = static_cast<uint64_t>(end);
    entry.baseline_sha256 = sha256_hex(b_buf);
    entry.candidate_sha256 = sha256_hex(c_buf);
    const bool digest_matched = (entry.baseline_sha256 == entry.candidate_sha256);
    entry.matched = has_tolerances ? (!chunk_semantic_diff) : (digest_matched && !chunk_semantic_diff);
    if (!entry.matched) {
      ++summary.divergent_chunks;
      if (!summary.first_divergent_chunk.has_value()) {
        summary.first_divergent_chunk = entry.chunk_index;
      }
    }
    summary.chunks.push_back(std::move(entry));
  }
  return summary;
}

void push_unique_reason(std::vector<std::string>& reasons, const std::string& r) {
  if (std::find(reasons.begin(), reasons.end(), r) == reasons.end()) {
    reasons.push_back(r);
  }
}

} // namespace

bool DiffEngine::Compare(const TraceStream& baseline,
                         const TraceStream& candidate,
                         const DiffConfig& config,
                         const std::vector<RuleSpec>& rules,
                         DiffReport& out_report,
                         std::string& error) {
  ParsedTolerances tols;
  if (!parse_all_tolerances(config, tols, error)) {
    return false;
  }

  DiffReport rep;
  rep.mode = "diff";
  rep.baseline_label = baseline.source_label;
  rep.candidate_label = candidate.source_label;
  rep.baseline_sha256 = baseline.source_sha256;
  rep.candidate_sha256 = candidate.source_sha256;
  rep.baseline_record_count = baseline.records.size();
  rep.candidate_record_count = candidate.records.size();
  rep.baseline_has_end_marker = baseline.has_end_marker;
  rep.candidate_has_end_marker = candidate.has_end_marker;

  // 1. End-marker and truncation checks.
  if (baseline.explicit_incomplete_end_marker) {
    push_unique_reason(rep.not_comparable_reasons, "baseline reported explicit incomplete _end=false marker");
  }
  if (candidate.explicit_incomplete_end_marker) {
    push_unique_reason(rep.not_comparable_reasons, "candidate reported explicit incomplete _end=false marker");
  }
  if (baseline.records_after_end_marker) {
    push_unique_reason(rep.not_comparable_reasons, "baseline contains trailing records or duplicate markers after _end");
  }
  if (candidate.records_after_end_marker) {
    push_unique_reason(rep.not_comparable_reasons, "candidate contains trailing records or duplicate markers after _end");
  }
  if (baseline.end_marker_count_mismatch) {
    push_unique_reason(rep.not_comparable_reasons,
                       "baseline end_marker count mismatch (declared " +
                           std::to_string(*baseline.declared_end_count) + ", actual " +
                           std::to_string(baseline.records.size()) + ")");
  }
  if (candidate.end_marker_count_mismatch) {
    push_unique_reason(rep.not_comparable_reasons,
                       "candidate end_marker count mismatch (declared " +
                           std::to_string(*candidate.declared_end_count) + ", actual " +
                           std::to_string(candidate.records.size()) + ")");
  }
  if (config.require_end_marker) {
    if (!baseline.has_end_marker) {
      push_unique_reason(rep.not_comparable_reasons, "baseline missing required _end marker");
    }
    if (!candidate.has_end_marker) {
      push_unique_reason(rep.not_comparable_reasons, "candidate missing required _end marker");
    }
  } else if (baseline.has_end_marker != candidate.has_end_marker) {
    push_unique_reason(rep.not_comparable_reasons,
                       baseline.has_end_marker
                           ? "candidate missing _end marker (possible truncation)"
                           : "baseline missing _end marker (possible truncation)");
  }

  // 2. Build aligned pairs (positional or keyed).
  std::vector<AlignedPair> pairs;
  if (!config.key_field.has_value() || config.key_field->empty()) {
    if (baseline.records.size() != candidate.records.size()) {
      push_unique_reason(rep.not_comparable_reasons,
                         "record count mismatch (baseline=" + std::to_string(baseline.records.size()) +
                             ", candidate=" + std::to_string(candidate.records.size()) + ")");
    }
    const size_t total = std::max(baseline.records.size(), candidate.records.size());
    pairs.reserve(total);
    for (size_t i = 0; i < total; ++i) {
      AlignedPair p;
      p.record_index = static_cast<uint64_t>(i + 1);
      p.key = "#" + std::to_string(i + 1);
      p.baseline = (i < baseline.records.size()) ? &baseline.records[i] : nullptr;
      p.candidate = (i < candidate.records.size()) ? &candidate.records[i] : nullptr;
      pairs.push_back(p);
    }
  } else {
    const std::string& kf = *config.key_field;
    std::vector<std::string> ordered_keys;
    std::unordered_map<std::string, const TraceRecord*> b_map;
    std::unordered_map<std::string, const TraceRecord*> c_map;

    for (const auto& rec : baseline.records) {
      auto k = ExtractScalarKey(rec.data, kf);
      if (!k.has_value()) {
        push_unique_reason(rep.not_comparable_reasons,
                           "baseline line " + std::to_string(rec.line_no) + " missing key field '" + kf + "'");
        continue;
      }
      if (!b_map.emplace(*k, &rec).second) {
        push_unique_reason(rep.not_comparable_reasons,
                           "duplicate baseline key '" + *k + "' on field '" + kf + "'");
        continue;
      }
      ordered_keys.push_back(*k);
    }

    for (const auto& rec : candidate.records) {
      auto k = ExtractScalarKey(rec.data, kf);
      if (!k.has_value()) {
        push_unique_reason(rep.not_comparable_reasons,
                           "candidate line " + std::to_string(rec.line_no) + " missing key field '" + kf + "'");
        continue;
      }
      if (!c_map.emplace(*k, &rec).second) {
        push_unique_reason(rep.not_comparable_reasons,
                           "duplicate candidate key '" + *k + "' on field '" + kf + "'");
        continue;
      }
      if (b_map.find(*k) == b_map.end()) {
        ordered_keys.push_back(*k);
      }
    }

    pairs.reserve(ordered_keys.size());
    uint64_t idx = 0;
    for (const auto& k : ordered_keys) {
      ++idx;
      AlignedPair p;
      p.record_index = idx;
      p.key = k;
      if (auto it = b_map.find(k); it != b_map.end()) p.baseline = it->second;
      if (auto it = c_map.find(k); it != c_map.end()) p.candidate = it->second;
      if (p.baseline == nullptr || p.candidate == nullptr) {
        push_unique_reason(rep.not_comparable_reasons,
                           "unmatched record key '" + k + "' (" +
                               (p.baseline == nullptr ? "missing in baseline" : "missing in candidate") + ")");
      }
      pairs.push_back(p);
    }
  }

  rep.aligned_record_count = pairs.size();

  // 3. Evaluate declarative rules independently on BOTH sides.
  auto b_viols = EvaluateRules(baseline, "baseline", rules, config.key_field);
  auto c_viols = EvaluateRules(candidate, "candidate", rules, config.key_field);
  std::unordered_set<uint64_t> viol_baseline_lines;
  std::unordered_set<uint64_t> viol_candidate_lines;
  for (auto& v : b_viols) {
    viol_baseline_lines.insert(v.line_no);
    rep.violations.push_back(std::move(v));
  }
  for (auto& v : c_viols) {
    viol_candidate_lines.insert(v.line_no);
    rep.violations.push_back(std::move(v));
  }

  // 4. Field-level diff with input/output attribution separation.
  bool auto_detect_input = false;
  if (config.input_fields.empty()) {
    for (const auto& p : pairs) {
      if ((p.baseline != nullptr && p.baseline->data.contains("input")) ||
          (p.candidate != nullptr && p.candidate->data.contains("input"))) {
        auto_detect_input = true;
        break;
      }
    }
  }

  std::vector<bool> record_has_diff(pairs.size(), false);
  std::vector<RecordDiffEntry> all_entries;
  all_entries.reserve(pairs.size());

  for (size_t pair_idx = 0; pair_idx < pairs.size(); ++pair_idx) {
    const auto& p = pairs[pair_idx];
    RecordDiffEntry entry;
    entry.record_index = p.record_index;
    entry.baseline_line = (p.baseline != nullptr) ? p.baseline->line_no : 0;
    entry.candidate_line = (p.candidate != nullptr) ? p.candidate->line_no : 0;
    entry.key = p.key;

    if (p.baseline == nullptr) {
      entry.status = "missing_baseline";
      entry.candidate_json = p.candidate->data;
      record_has_diff[pair_idx] = true;
      ++rep.total_diff_records;
    } else if (p.candidate == nullptr) {
      entry.status = "missing_candidate";
      entry.baseline_json = p.baseline->data;
      record_has_diff[pair_idx] = true;
      ++rep.total_diff_records;
    } else {
      entry.baseline_json = p.baseline->data;
      entry.candidate_json = p.candidate->data;

      diff_json_values(p.baseline->data, p.candidate->data, "",
                       p.record_index, p.baseline->line_no, p.candidate->line_no, p.key,
                       config, tols, auto_detect_input, entry.field_diffs);

      bool has_input_diff = false;
      bool has_output_diff = false;
      for (const auto& fd : entry.field_diffs) {
        if (fd.is_input_field) {
          has_input_diff = true;
          if (!rep.first_input_diff.has_value()) {
            rep.first_input_diff = fd;
          }
        } else {
          has_output_diff = true;
          if (!rep.first_output_diff.has_value()) {
            rep.first_output_diff = fd;
          }
        }
      }

      if (has_input_diff) {
        push_unique_reason(rep.not_comparable_reasons, "input_mismatch");
      }

      const bool has_viol = (viol_baseline_lines.count(p.baseline->line_no) > 0 ||
                             viol_candidate_lines.count(p.candidate->line_no) > 0);
      if (!entry.field_diffs.empty()) {
        record_has_diff[pair_idx] = true;
        ++rep.total_diff_records;
        rep.total_field_diffs += entry.field_diffs.size();
      }
      if (has_input_diff) {
        entry.status = "input_mismatch";
      } else if (has_viol) {
        entry.status = "violation";
      } else if (has_output_diff) {
        entry.status = "diff";
      } else {
        entry.status = "match";
      }
    }

    all_entries.push_back(std::move(entry));
  }

  // Prioritize retaining all non-match records (diffs/violations/input mismatches/missing)
  // before filling any remaining budget with matched records, preserving record order.
  if (all_entries.size() <= config.max_records_in_report) {
    rep.records = std::move(all_entries);
  } else {
    rep.records_truncated = true;
    size_t non_match_count = 0;
    for (const auto& e : all_entries) {
      if (e.status != "match") ++non_match_count;
    }
    const size_t match_budget =
        (config.max_records_in_report > non_match_count)
            ? (config.max_records_in_report - non_match_count)
            : 0;
    size_t kept_matches = 0;
    rep.records.reserve(config.max_records_in_report);
    for (auto& e : all_entries) {
      if (rep.records.size() >= config.max_records_in_report) break;
      if (e.status != "match") {
        rep.records.push_back(std::move(e));
      } else if (kept_matches < match_budget) {
        ++kept_matches;
        rep.records.push_back(std::move(e));
      }
    }
  }

  // 5. Optional chunk SHA-256 digest summary (canonicalized numbers + tolerance-aware match).
  if (config.chunk_size > 0) {
    const bool has_tolerances =
        tols.global_abs.has_value() || tols.global_rel.has_value() ||
        !tols.field_abs.empty() || !tols.field_rel.empty();
    rep.chunk_summary = compute_chunk_summary(
        pairs, record_has_diff, config.chunk_size, config.ignore_fields, has_tolerances);
  }

  // 6. Verdict determination (strict precedence).
  if (!rep.not_comparable_reasons.empty()) {
    rep.verdict = Verdict::NotComparable;
  } else if (!rep.violations.empty()) {
    rep.verdict = Verdict::RuleViolation;
  } else if (rep.total_diff_records > 0 || rep.total_field_diffs > 0) {
    rep.verdict = Verdict::Diff;
  } else {
    rep.verdict = Verdict::Match;
  }
  rep.exit_code = verdict_exit_code(rep.verdict);

  // Build crisp summary sentence.
  std::ostringstream sum;
  if (rep.verdict == Verdict::Match) {
    sum << "All " << rep.aligned_record_count << " aligned records match within tolerances; 0 rule violations";
  } else if (rep.verdict == Verdict::Diff) {
    sum << rep.total_field_diffs << " field difference(s) across " << rep.total_diff_records
        << " of " << rep.aligned_record_count << " records; 0 rule violations";
  } else if (rep.verdict == Verdict::RuleViolation) {
    sum << rep.violations.size() << " rule violation(s) detected; " << rep.total_field_diffs
        << " field difference(s) across " << rep.total_diff_records << " records";
  } else {
    sum << "Comparison suspended (" << rep.not_comparable_reasons.size()
        << " comparability blocker(s)); " << rep.total_field_diffs << " field difference(s), "
        << rep.violations.size() << " rule violation(s)";
  }
  rep.summary = sum.str();

  out_report = std::move(rep);
  return true;
}

} // namespace replaydelta::core

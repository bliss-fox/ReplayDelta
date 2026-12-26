#include "replaydelta/core/trace/diff_engine.hpp"

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/exact_json.hpp"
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

bool is_all_ascii_digits(std::string_view s) noexcept {
  if (s.empty()) return false;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
  }
  return true;
}

std::optional<BigDecimal> lookup_field_tol(const std::map<std::string, BigDecimal>& table,
                                           const std::optional<BigDecimal>& global_tol,
                                           std::string_view field_path,
                                           bool is_input_field,
                                           const std::vector<std::string>& explicit_input_fields,
                                           bool auto_detect_input) {
  // 1. Exact path match (works for both input and output paths, e.g. "input.price" or "com_m.0").
  const std::string exact_key(field_path);
  if (auto it = table.find(exact_key); it != table.end()) {
    return it->second;
  }

  // 2. Longest dot-prefix match (e.g. "com_m" -> "com_m.0", "com_m.nested.x").
  //    For input fields, only honor explicit input path prefixes (never relax via non-input parent).
  size_t pos = field_path.rfind('.');
  while (pos != std::string_view::npos) {
    const std::string_view prefix_sv = field_path.substr(0, pos);
    if (!is_input_field || is_input_path(prefix_sv, explicit_input_fields, auto_detect_input)) {
      const std::string prefix(prefix_sv);
      if (auto it = table.find(prefix); it != table.end()) {
        return it->second;
      }
    }
    if (pos == 0) break;
    pos = field_path.rfind('.', pos - 1);
  }

  // Input fields NEVER inherit leaf-name fallback or global tolerance.
  if (is_input_field) {
    return std::nullopt;
  }

  // 3. For non-input fields only: leaf segment match (e.g. "output.price" -> "price").
  //    When trailing segments are numeric array indices (e.g. "output.com_m.0"),
  //    also allow matching the owning non-numeric field name ("com_m").
  const size_t last_dot = field_path.rfind('.');
  if (last_dot != std::string_view::npos && last_dot + 1 < field_path.size()) {
    const std::string_view leaf_sv = field_path.substr(last_dot + 1);
    if (!is_all_ascii_digits(leaf_sv)) {
      const std::string leaf(leaf_sv);
      if (auto it = table.find(leaf); it != table.end()) {
        return it->second;
      }
    } else {
      std::string_view trimmed = field_path;
      while (true) {
        const size_t d = trimmed.rfind('.');
        if (d == std::string_view::npos) break;
        const std::string_view seg = trimmed.substr(d + 1);
        if (!is_all_ascii_digits(seg)) break;
        trimmed = trimmed.substr(0, d);
      }
      const size_t owner_dot = trimmed.rfind('.');
      const std::string_view owner_leaf =
          (owner_dot == std::string_view::npos) ? trimmed : trimmed.substr(owner_dot + 1);
      if (!owner_leaf.empty() && !is_all_ascii_digits(owner_leaf)) {
        const std::string owner_key(owner_leaf);
        if (auto it = table.find(owner_key); it != table.end()) {
          return it->second;
        }
      }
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
  return DumpExactJson(v);
}

bool contains_field_path(const nlohmann::json* node, std::string_view path,
                         std::string_view field) {
  if (!node || !path_matches_prefix(field, path)) return false;
  if (path == field) return true;
  if (!node->is_structured()) return false;
  // Use the same paths as the diff traversal, including literal dots in keys.
  for (const auto& [key, child] : node->items()) {
    if (contains_field_path(&child, std::string(path) + "." + key, field)) return true;
  }
  return false;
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
  if (IsJsonNumber(b) && IsJsonNumber(c)) {
    const auto bd = BigDecimal::FromJsonNumber(b);
    const auto cd = BigDecimal::FromJsonNumber(c);
    if (bd.has_value() && cd.has_value()) {
      const auto abs_tol = lookup_field_tol(
          tols.field_abs, tols.global_abs, path, input_flag, cfg.input_fields, auto_detect_input);
      const auto rel_tol = lookup_field_tol(
          tols.field_rel, tols.global_rel, path, input_flag, cfg.input_fields, auto_detect_input);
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

  // A removed or replaced container can hide an explicit input further down.
  // Expand only affected subtrees so output siblings keep their own attribution.
  const auto diff_child = [&](const auto& self, const std::string& child_path,
                              const nlohmann::json* bv, const nlohmann::json* cv) -> void {
    if (is_ignored(child_path, cfg.ignore_fields)) return;
    const auto contains_input = [&](std::string_view field) {
      if (field.size() <= child_path.size() || is_ignored(field, cfg.ignore_fields)) return false;
      return contains_field_path(bv, child_path, field) || contains_field_path(cv, child_path, field);
    };
    if ((!bv || !cv || bv->type() != cv->type()) &&
        !is_input_path(child_path, cfg.input_fields, auto_detect_input) &&
        std::any_of(cfg.input_fields.begin(), cfg.input_fields.end(), contains_input)) {
      std::map<std::string, std::pair<const nlohmann::json*, const nlohmann::json*>> children;
      if (bv && bv->is_structured()) {
        for (const auto& [k, v] : bv->items()) children[k].first = &v;
      }
      if (cv && cv->is_structured()) {
        for (const auto& [k, v] : cv->items()) children[k].second = &v;
      }
      const auto before = out_diffs.size();
      for (const auto& [k, values] : children) {
        self(self, child_path + "." + k, values.first, values.second);
      }
      if (out_diffs.size() != before) return;
    }
    if (bv && cv) {
      diff_json_values(*bv, *cv, child_path, record_index, b_line, c_line, key,
                       cfg, tols, auto_detect_input, out_diffs);
    } else {
      out_diffs.push_back(FieldDiff{
          record_index, b_line, c_line, key, child_path,
          bv ? json_scalar_preview(*bv) : "<missing>", cv ? json_scalar_preview(*cv) : "<missing>",
          "", "exact", is_input_path(child_path, cfg.input_fields, auto_detect_input)});
    }
  };

  // Object comparison (sorted union of keys for deterministic output).
  if (b.is_object() && c.is_object()) {
    std::set<std::string> keys;
    for (auto it = b.begin(); it != b.end(); ++it) keys.insert(it.key());
    for (auto it = c.begin(); it != c.end(); ++it) keys.insert(it.key());

    for (const auto& k : keys) {
      const std::string child_path = path.empty() ? k : (path + "." + k);
      diff_child(diff_child, child_path, b.contains(k) ? &b.at(k) : nullptr, c.contains(k) ? &c.at(k) : nullptr);
    }
    return;
  }

  // Array comparison.
  if (b.is_array() && c.is_array()) {
    const size_t max_len = std::max(b.size(), c.size());
    for (size_t i = 0; i < max_len; ++i) {
      const std::string child_path = path.empty() ? std::to_string(i) : (path + "." + std::to_string(i));
      diff_child(diff_child, child_path, i < b.size() ? &b[i] : nullptr, i < c.size() ? &c[i] : nullptr);
    }
    return;
  }

  // Fallback exact equality for strings, booleans, nulls, and mismatched types.
  if (b != c) {
    const bool type_mismatch = (b.type() != c.type()) && !(IsJsonNumber(b) && IsJsonNumber(c));
    out_diffs.push_back(FieldDiff{
        record_index, b_line, c_line, key, path.empty() ? "<root>" : path,
        json_scalar_preview(b, type_mismatch), json_scalar_preview(c, type_mismatch),
        "", "exact", input_flag});
  }
}

nlohmann::json canonicalize_for_digest(const nlohmann::json& v,
                                       const std::string& path,
                                       const std::vector<std::string>& ignore_fields) {
  if (IsJsonNumber(v)) {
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
  const size_t total = 1 + (pairs.size() - 1) / chunk_size;
  summary.total_chunks = total;
  summary.chunks.reserve(total);

  for (size_t c = 0; c < total; ++c) {
    const size_t start = c * chunk_size;
    const size_t end = start + std::min(chunk_size, pairs.size() - start);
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
  if (baseline.invalid_end_marker) {
    push_unique_reason(rep.not_comparable_reasons,
                       "baseline has invalid _end marker" +
                           (baseline.invalid_end_marker_reason.empty()
                                ? std::string{}
                                : (": " + baseline.invalid_end_marker_reason)));
  }
  if (candidate.invalid_end_marker) {
    push_unique_reason(rep.not_comparable_reasons,
                       "candidate has invalid _end marker" +
                           (candidate.invalid_end_marker_reason.empty()
                                ? std::string{}
                                : (": " + candidate.invalid_end_marker_reason)));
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

  const bool baseline_end_problem =
      baseline.explicit_incomplete_end_marker || baseline.invalid_end_marker ||
      baseline.records_after_end_marker || baseline.end_marker_count_mismatch;
  const bool candidate_end_problem =
      candidate.explicit_incomplete_end_marker || candidate.invalid_end_marker ||
      candidate.records_after_end_marker || candidate.end_marker_count_mismatch;

  rep.baseline_stream_complete = baseline.has_end_marker && !baseline_end_problem;
  rep.candidate_stream_complete = candidate.has_end_marker && !candidate_end_problem;
  const bool both_clean_end = *rep.baseline_stream_complete && *rep.candidate_stream_complete;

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
  std::unordered_map<const TraceRecord*, std::string> disambiguated_keys;
  if (!config.key_field.has_value() || config.key_field->empty()) {
    if (baseline.records.size() != candidate.records.size() && !both_clean_end) {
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
    std::unordered_map<std::string, size_t> b_pos;
    std::unordered_map<std::string, size_t> c_pos;
    std::unordered_map<std::string, std::string> key_display;

    for (size_t i = 0; i < baseline.records.size(); ++i) {
      const auto& rec = baseline.records[i];
      auto k = ExtractTypedScalarKey(rec.data, kf);
      if (!k.has_value()) {
        push_unique_reason(rep.not_comparable_reasons,
                           "baseline line " + std::to_string(rec.line_no) + " missing or empty key field '" + kf + "'");
        continue;
      }
      if (!b_map.emplace(k->canonical, &rec).second) {
        push_unique_reason(rep.not_comparable_reasons,
                           "duplicate baseline key '" + k->display + "' on field '" + kf + "'");
        continue;
      }
      b_pos[k->canonical] = i;
      key_display.emplace(k->canonical, k->display);
      ordered_keys.push_back(k->canonical);
    }

    for (size_t i = 0; i < candidate.records.size(); ++i) {
      const auto& rec = candidate.records[i];
      auto k = ExtractTypedScalarKey(rec.data, kf);
      if (!k.has_value()) {
        push_unique_reason(rep.not_comparable_reasons,
                           "candidate line " + std::to_string(rec.line_no) + " missing or empty key field '" + kf + "'");
        continue;
      }
      if (!c_map.emplace(k->canonical, &rec).second) {
        push_unique_reason(rep.not_comparable_reasons,
                           "duplicate candidate key '" + k->display + "' on field '" + kf + "'");
        continue;
      }
      c_pos[k->canonical] = i;
      key_display.emplace(k->canonical, k->display);
      if (b_map.find(k->canonical) == b_map.end()) {
        ordered_keys.push_back(k->canonical);
      }
    }

    // Disambiguate display labels only when distinct scalar types share the same text (e.g. 1 vs "1").
    std::unordered_map<std::string, size_t> display_counts;
    for (const auto& ck : ordered_keys) {
      ++display_counts[key_display[ck]];
    }
    auto format_key_label = [&](const std::string& canonical_key) -> std::string {
      const std::string& raw_disp = key_display[canonical_key];
      if (display_counts[raw_disp] > 1 && canonical_key.rfind("s:", 0) == 0) {
        return "\"" + raw_disp + "\"";
      }
      return raw_disp;
    };

    // Determine whether unmatched keys indicate asymmetric tail truncation (when neither side has _end).
    bool treat_unmatched_as_truncation = false;
    if (!both_clean_end && !config.require_end_marker &&
        !baseline.has_end_marker && !candidate.has_end_marker &&
        !baseline_end_problem && !candidate_end_problem) {
      bool has_b_only = false;
      bool has_c_only = false;
      int64_t max_matched_b = -1;
      int64_t max_matched_c = -1;
      for (const auto& ck : ordered_keys) {
        const bool in_b = (b_map.find(ck) != b_map.end());
        const bool in_c = (c_map.find(ck) != c_map.end());
        if (in_b && in_c) {
          max_matched_b = std::max(max_matched_b, static_cast<int64_t>(b_pos[ck]));
          max_matched_c = std::max(max_matched_c, static_cast<int64_t>(c_pos[ck]));
        } else if (in_b) {
          has_b_only = true;
        } else if (in_c) {
          has_c_only = true;
        }
      }
      if (has_b_only && !has_c_only) {
        bool all_after_last_match = true;
        for (const auto& ck : ordered_keys) {
          if (b_map.find(ck) != b_map.end() && c_map.find(ck) == c_map.end()) {
            if (static_cast<int64_t>(b_pos[ck]) < max_matched_b) {
              all_after_last_match = false;
              break;
            }
          }
        }
        treat_unmatched_as_truncation = all_after_last_match;
      } else if (has_c_only && !has_b_only) {
        bool all_after_last_match = true;
        for (const auto& ck : ordered_keys) {
          if (c_map.find(ck) != c_map.end() && b_map.find(ck) == b_map.end()) {
            if (static_cast<int64_t>(c_pos[ck]) < max_matched_c) {
              all_after_last_match = false;
              break;
            }
          }
        }
        treat_unmatched_as_truncation = all_after_last_match;
      }
    }

    pairs.reserve(ordered_keys.size());
    uint64_t idx = 0;
    for (const auto& ck : ordered_keys) {
      ++idx;
      AlignedPair p;
      p.record_index = idx;
      p.key = format_key_label(ck);
      if (auto it = b_map.find(ck); it != b_map.end()) p.baseline = it->second;
      if (auto it = c_map.find(ck); it != c_map.end()) p.candidate = it->second;
      if (!rules.empty() && p.key != key_display.at(ck)) {
        if (p.baseline) disambiguated_keys.emplace(p.baseline, p.key);
        if (p.candidate) disambiguated_keys.emplace(p.candidate, p.key);
      }
      if ((p.baseline == nullptr || p.candidate == nullptr) && treat_unmatched_as_truncation) {
        push_unique_reason(rep.not_comparable_reasons,
                           "unmatched record key '" + p.key + "' (" +
                               (p.baseline == nullptr ? "missing in baseline" : "missing in candidate") + ")");
      }
      pairs.push_back(p);
    }
  }

  rep.aligned_record_count = pairs.size();

  // 3. Evaluate declarative rules independently on BOTH sides.
  const auto collect_violations = [&](const TraceStream& stream, const std::string& side) {
    std::unordered_set<uint64_t> lines;
    for (auto& v : EvaluateRules(stream, side, rules, config.key_field)) {
      // Keep the source-side step and use the same typed label as the aligned row.
      if (!disambiguated_keys.empty() && v.record_index > 0) {
        const auto it = disambiguated_keys.find(&stream.records.at(v.record_index - 1));
        if (it != disambiguated_keys.end()) v.key = it->second;
      }
      lines.insert(v.line_no);
      rep.violations.push_back(std::move(v));
    }
    return lines;
  };
  const auto viol_baseline_lines = collect_violations(baseline, "baseline");
  const auto viol_candidate_lines = collect_violations(candidate, "candidate");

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

  using Json = nlohmann::json;
  const bool keyed = config.key_field && !config.key_field->empty();
  rep.metadata["comparison_policy"] = {
      {"key", keyed ? Json(*config.key_field) : Json(nullptr)},
      {"input_mode", config.input_fields.empty() ? "auto" : "explicit"},
      {"input_fields", auto_detect_input ? std::vector<std::string>{"input"} : config.input_fields},
      {"ignore_fields", config.ignore_fields},
      {"abs_tol", tols.global_abs ? Json(tols.global_abs->ToString()) : Json(nullptr)},
      {"rel_tol", tols.global_rel ? Json(tols.global_rel->ToString()) : Json(nullptr)},
      {"field_abs_tols", config.field_abs_tols},
      {"field_rel_tols", config.field_rel_tols},
      {"require_end_marker", config.require_end_marker},
      {"chunk_size", config.chunk_size},
      {"max_records_in_report", config.max_records_in_report},
      {"rule_count", rules.size()},
      {"rules_sha256", config.rules_sha256.empty() ? Json(nullptr) : Json(config.rules_sha256)}};

  std::vector<bool> record_has_diff(pairs.size(), false);
  // Bounded single-pass retention: never clone baseline_json/candidate_json for dropped rows,
  // while guaranteeing all non-match records (up to max_records_in_report) are prioritized
  // over matched rows in original chronological order.
  const size_t max_keep = config.max_records_in_report;
  rep.records_truncated = (pairs.size() > max_keep);
  std::vector<RecordDiffEntry> kept_non_matches;
  std::vector<RecordDiffEntry> kept_matches;
  kept_non_matches.reserve(std::min(pairs.size(), max_keep));
  kept_matches.reserve(std::min(pairs.size(), max_keep));

  for (size_t pair_idx = 0; pair_idx < pairs.size(); ++pair_idx) {
    const auto& p = pairs[pair_idx];
    RecordDiffEntry entry;
    entry.record_index = p.record_index;
    entry.baseline_line = (p.baseline != nullptr) ? p.baseline->line_no : 0;
    entry.candidate_line = (p.candidate != nullptr) ? p.candidate->line_no : 0;
    entry.key = p.key;

    if (p.baseline == nullptr) {
      entry.status = "missing_baseline";
      record_has_diff[pair_idx] = true;
      ++rep.total_diff_records;
      if (kept_non_matches.size() < max_keep) {
        entry.candidate_json = p.candidate->data;
        kept_non_matches.push_back(std::move(entry));
        if (kept_non_matches.size() + kept_matches.size() > max_keep && !kept_matches.empty()) {
          kept_matches.pop_back();
        }
      }
    } else if (p.candidate == nullptr) {
      entry.status = "missing_candidate";
      record_has_diff[pair_idx] = true;
      ++rep.total_diff_records;
      if (kept_non_matches.size() < max_keep) {
        entry.baseline_json = p.baseline->data;
        kept_non_matches.push_back(std::move(entry));
        if (kept_non_matches.size() + kept_matches.size() > max_keep && !kept_matches.empty()) {
          kept_matches.pop_back();
        }
      }
    } else {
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

      if (entry.status != "match") {
        if (kept_non_matches.size() < max_keep) {
          entry.baseline_json = p.baseline->data;
          entry.candidate_json = p.candidate->data;
          kept_non_matches.push_back(std::move(entry));
          if (kept_non_matches.size() + kept_matches.size() > max_keep && !kept_matches.empty()) {
            kept_matches.pop_back();
          }
        }
      } else if (kept_non_matches.size() + kept_matches.size() < max_keep) {
        entry.baseline_json = p.baseline->data;
        entry.candidate_json = p.candidate->data;
        kept_matches.push_back(std::move(entry));
      }
    }
  }

  // Merge kept_matches and kept_non_matches in ascending record_index order.
  rep.records.reserve(kept_matches.size() + kept_non_matches.size());
  size_t mi = 0;
  size_t ni = 0;
  while (mi < kept_matches.size() && ni < kept_non_matches.size()) {
    if (kept_matches[mi].record_index < kept_non_matches[ni].record_index) {
      rep.records.push_back(std::move(kept_matches[mi++]));
    } else {
      rep.records.push_back(std::move(kept_non_matches[ni++]));
    }
  }
  while (mi < kept_matches.size()) {
    rep.records.push_back(std::move(kept_matches[mi++]));
  }
  while (ni < kept_non_matches.size()) {
    rep.records.push_back(std::move(kept_non_matches[ni++]));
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

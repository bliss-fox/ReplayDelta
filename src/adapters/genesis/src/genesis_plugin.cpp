#include "replaydelta/adapters/genesis/genesis_plugin.hpp"

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace replaydelta::adapters::genesis {

namespace {

using namespace replaydelta::core;

bool load_json_file(const std::filesystem::path& path,
                    nlohmann::json& out_doc,
                    std::string& out_sha256,
                    std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Failed to open Genesis world JSON: " + PathToUtf8(path);
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  if (in.bad()) {
    error = "Failed reading Genesis world JSON: " + PathToUtf8(path);
    return false;
  }
  const std::string bytes = oss.str();
  out_sha256 = sha256_hex(bytes);
  out_doc = ParseExactJson(bytes);
  if (out_doc.is_discarded() || !out_doc.is_object()) {
    error = "Invalid JSON object in Genesis world file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

const nlohmann::json* find_revision_record(const nlohmann::json& doc, uint64_t target_rev) {
  if (!doc.contains("records") || !doc["records"].is_array()) {
    return nullptr;
  }
  for (const auto& rec : doc["records"]) {
    if (!rec.is_object() || !rec.contains("revision")) continue;
    const auto& r = rec["revision"];
    if (r.is_number_unsigned() && r.get<uint64_t>() == target_rev) {
      return &rec;
    }
    if (r.is_number_integer() && r.get<int64_t>() >= 0 &&
        static_cast<uint64_t>(r.get<int64_t>()) == target_rev) {
      return &rec;
    }
  }
  return nullptr;
}

bool is_metadata_only_param(std::string_view full_path, std::string_view key) noexcept {
  if (key == "density_source" || key == "description" || key == "note" ||
      key == "notes" || key == "comment") {
    return true;
  }
  // Only suppress direct revision tags on standard sections (e.g. "geometry.revision"),
  // never suppress model parameters like "simulation.source" or "design.timestamp".
  if (key == "revision" &&
      (full_path == "geometry.revision" || full_path == "design.revision" ||
       full_path == "simulation.revision")) {
    return true;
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

struct ParamScalar {
  std::string canonical_value;
  int type_group{0}; // 0=null, 1=bool, 2=number, 3=string, 4=container
  bool vector_component{false};
};

using Parameters = std::map<std::string, ParamScalar>;

int json_type_group(const nlohmann::json& v) noexcept {
  if (v.is_null()) return 0;
  if (v.is_boolean()) return 1;
  if (IsJsonNumber(v)) return 2;
  if (v.is_string()) return 3;
  return 4;
}

std::string canonical_scalar_value(const nlohmann::json& v) {
  if (IsJsonNumber(v)) {
    if (auto dec = BigDecimal::FromJsonNumber(v); dec.has_value()) {
      return dec->ToString();
    }
    return DumpExactJson(v);
  }
  if (v.is_string()) return v.get<std::string>();
  if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
  if (v.is_null()) return "null";
  return DumpExactJson(v);
}

// Recursively flattens arbitrary nested JSON objects/arrays into canonical dotted parameter paths.
bool flatten_parameters(const nlohmann::json& node,
                        const std::string& prefix,
                        Parameters& out_params,
                        std::string& error,
                        bool vector_component = false) {
  ParamScalar value{node.is_structured() ? node.type_name() : canonical_scalar_value(node),
                    json_type_group(node), vector_component};
  // A literal dotted key can otherwise silently overwrite a nested parameter.
  if (!out_params.emplace(prefix, std::move(value)).second) {
    error = "Ambiguous Genesis parameter path '" + prefix + "'";
    return false;
  }
  if (node.is_object()) {
    for (auto it = node.begin(); it != node.end(); ++it) {
      const std::string next = prefix + "." + it.key();
      if (is_metadata_only_param(next, it.key())) {
        continue;
      }
      if (!flatten_parameters(it.value(), next, out_params, error)) return false;
    }
  } else if (node.is_array()) {
    const bool vector3 = node.size() == 3 && std::all_of(node.begin(), node.end(), IsJsonNumber);
    for (size_t i = 0; i < node.size(); ++i) {
      const std::string next = prefix + "." + std::to_string(i);
      if (!flatten_parameters(node[i], next, out_params, error, vector3)) return false;
    }
  }
  return true;
}

bool extract_record_parameters(const nlohmann::json& rec, Parameters& params, std::string& error) {
  for (const char* section : {"design", "geometry", "simulation", "backend", "clock", "parameters", "frame"}) {
    if (const auto value = rec.find(section); value != rec.end()) {
      if (!flatten_parameters(*value, section, params, error)) return false;
    }
  }
  return true;
}

std::string scalar_label(const nlohmann::json& obj, const char* key, const std::string& fallback) {
  const auto value = obj.find(key);
  if (value == obj.end() || value->is_null() || value->is_structured()) return fallback;
  const std::string label = canonical_scalar_value(*value);
  return label.empty() ? fallback : label;
}

std::string backend_description(const nlohmann::json& rec) {
  const auto backend = rec.find("backend");
  if (backend != rec.end() && backend->is_object()) {
    return scalar_label(*backend, "name", "genesis") + "-" + scalar_label(*backend, "version", "unknown");
  }
  return scalar_label(rec, "backend", "genesis");
}

std::string clock_description(const nlohmann::json& rec) {
  const auto clock = rec.find("clock");
  if (clock != rec.end() && clock->is_object()) {
    const std::string step = scalar_label(*clock, "actual_step_us", "");
    if (!step.empty()) return "step_" + step + "us";
  }
  return scalar_label(rec, "clock", "recorded");
}

bool read_optional_string_member(const nlohmann::json& obj,
                                 const char* key,
                                 const std::string& default_val,
                                 std::string& out,
                                 std::string& error) {
  if (!obj.contains(key) || obj[key].is_null()) {
    out = default_val;
    return true;
  }
  if (!obj[key].is_string()) {
    error = std::string("Genesis record field '") + key + "' must be a string";
    return false;
  }
  out = obj[key].get<std::string>();
  return true;
}

// Generic selector matching for --vary:
// Supports exact path ("design.hinge.pivot_mm.0"), prefix ("design.hinge.pivot_mm"),
// leaf name ("density_kg_m3"), and 3D vector axis alias ("pivot_mm.0" <-> "pivot_x_mm").
bool param_matches_vary_selector(std::string_view param_path, std::string_view selector,
                                 bool section_selector, bool vector_component) {
  if (selector.empty()) return false;
  if (param_path == selector) return true;

  // Prefix match: selector="design.hinge.pivot_mm" matches "design.hinge.pivot_mm.0"
  if (param_path.size() > selector.size() &&
      param_path.substr(0, selector.size()) == selector &&
      param_path[selector.size()] == '.') {
    return true;
  }

  // An explicit section like "backend" must not also waive "geometry.backend".
  if (section_selector) return false;

  // Leaf segment match: selector="density_kg_m3" matches "design.part.density_kg_m3"
  // Never allow purely numeric array indices (like --vary 0 or --vary 1) to match via leaf fallback!
  const size_t last_dot = param_path.rfind('.');
  if (last_dot != std::string_view::npos) {
    const std::string_view leaf = param_path.substr(last_dot + 1);
    if (!is_all_ascii_digits(leaf) && leaf == selector) {
      return true;
    }

    // 3D vector axis alias: "...<stem>_<unit>.<0|1|2>" -> "<stem>_<x|y|z>_<unit>" and "<stem>_<x|y|z>"
    if (is_all_ascii_digits(leaf)) {
      const std::string_view parent_path = param_path.substr(0, last_dot);
      const size_t prev_dot = parent_path.rfind('.');
      const std::string_view parent_leaf =
          (prev_dot == std::string_view::npos) ? parent_path : parent_path.substr(prev_dot + 1);

      if (!is_all_ascii_digits(parent_leaf) && parent_leaf == selector) {
        return true;
      }
      if (!vector_component) return false;
      const char axis = (leaf == "0") ? 'x' : ((leaf == "1") ? 'y' : 'z');
      // e.g. parent_leaf = "pivot_mm" or "hinge_pivot_mm", axis = 'x' => "pivot_x_mm" / "hinge_pivot_x_mm"
      const size_t us = parent_leaf.rfind('_');
      if (us != std::string_view::npos && us > 0 && us + 1 < parent_leaf.size()) {
        const std::string alias =
            std::string(parent_leaf.substr(0, us)) + "_" + axis + "_" +
            std::string(parent_leaf.substr(us + 1));
        if (alias == selector) {
          return true;
        }
      }
      // Also allow "<parent_leaf>_<x|y|z>" (e.g. "pivot_x")
      if (std::string(parent_leaf) + "_" + axis == selector) {
        return true;
      }
    }
  }

  return false;
}

// Extracts trajectory frames from either "snapshots" or "trajectory" array; if neither exists,
// synthesizes a single summary record from top-level scalar outputs so single-shot worlds work too.
// Fails cleanly (returns false) if snapshots/trajectory is non-array/non-null or contains non-object elements.
bool extract_trajectory_stream(const nlohmann::json& rec,
                               const std::string& label,
                               const std::string& file_sha256,
                               const std::string& status,
                               TraceStream& out_stream,
                               std::optional<std::string>& out_detected_key,
                               std::string& error) {
  out_stream = TraceStream{};
  out_stream.source_label = label;
  out_stream.source_sha256 = file_sha256;
  out_detected_key.reset();

  if (rec.contains("snapshots") && !rec["snapshots"].is_null() && !rec["snapshots"].is_array()) {
    error = "Genesis record '" + label + "' field 'snapshots' must be a JSON array";
    return false;
  }
  if (rec.contains("trajectory") && !rec["trajectory"].is_null() && !rec["trajectory"].is_array()) {
    error = "Genesis record '" + label + "' field 'trajectory' must be a JSON array";
    return false;
  }

  const nlohmann::json* frames = nullptr;
  const char* frames_field = nullptr;
  const bool has_trajectory = rec.contains("trajectory") && rec["trajectory"].is_array();
  if (rec.contains("snapshots") && rec["snapshots"].is_array() &&
      (!rec["snapshots"].empty() || !has_trajectory)) {
    frames = &rec["snapshots"];
    frames_field = "snapshots";
  } else if (has_trajectory) {
    frames = &rec["trajectory"];
    frames_field = "trajectory";
  }

  if (frames != nullptr) {
    uint64_t idx = 0;
    for (const auto& frame : *frames) {
      ++idx;
      if (!frame.is_object()) {
        error = "Genesis record '" + label + "' " + std::string(frames_field) +
                " element #" + std::to_string(idx) + " must be a JSON object";
        return false;
      }
      TraceRecord tr;
      tr.line_no = idx;
      tr.data = frame;
      tr.raw_line = DumpExactJson(frame);
      out_stream.records.push_back(std::move(tr));
    }

    // Auto-detect frame alignment key if present on the first object.
    if (!out_stream.records.empty()) {
      const auto& first = out_stream.records[0].data;
      for (const char* candidate_key : {"time_us", "step", "frame_index", "t"}) {
        if (first.contains(candidate_key)) {
          out_detected_key = candidate_key;
          break;
        }
      }
    }
  } else {
    // Single-shot record: gather top-level output scalars (excluding config/meta sections).
    nlohmann::json summary = nlohmann::json::object();
    static const std::set<std::string> kNonOutputKeys{
        "design", "geometry", "simulation", "backend", "clock", "parameters",
        "snapshots", "trajectory", "revision", "status", "frame",
        "design_fingerprint", "simulation_fingerprint"};
    for (auto it = rec.begin(); it != rec.end(); ++it) {
      if (kNonOutputKeys.count(it.key()) == 0) {
        summary[it.key()] = it.value();
      }
    }
    TraceRecord tr;
    tr.line_no = 1;
    tr.data = summary;
    tr.raw_line = DumpExactJson(summary);
    out_stream.records.push_back(std::move(tr));
  }

  out_stream.has_end_marker = (status == "completed");
  return true;
}

std::optional<BigDecimal> parse_json_decimal(const nlohmann::json& v) {
  if (IsJsonNumber(v)) {
    return BigDecimal::FromJsonNumber(v);
  }
  if (v.is_string()) {
    return BigDecimal::Parse(v.get_ref<const std::string&>());
  }
  return std::nullopt;
}

// Checks whether a record has top-level scalar accuracy check (absolute_error_rad_s2 <= tolerance_rad_s2).
void check_record_solver_error_bound(const nlohmann::json& rec,
                                     const std::string& side_name,
                                     std::vector<RuleViolation>& out_violations) {
  if (!rec.contains("absolute_error_rad_s2") || !rec.contains("tolerance_rad_s2")) {
    return;
  }
  const auto err_d = parse_json_decimal(rec["absolute_error_rad_s2"]);
  const auto tol_d = parse_json_decimal(rec["tolerance_rad_s2"]);
  if (err_d.has_value() && tol_d.has_value() && err_d->Abs() > *tol_d) {
    out_violations.push_back(RuleViolation{
        side_name,
        "genesis_solver_error_bound",
        "bounds",
        0,
        0,
        "summary",
        "absolute_error_rad_s2",
        "Solver absolute_error_rad_s2=" + err_d->ToString() +
            " exceeds tolerance_rad_s2=" + tol_d->ToString(),
        err_d->ToString(),
        "<= " + tol_d->ToString()});
  }
}

} // namespace

bool GenesisPlugin::CompareWorldRevisions(const GenesisCompareOptions& options,
                                          DiffReport& out_report,
                                          std::string& error) {
  if (options.baseline_world_json.empty()) {
    error = "Missing baseline Genesis world JSON path";
    return false;
  }
  const std::filesystem::path cand_path =
      options.candidate_world_json.empty() ? options.baseline_world_json : options.candidate_world_json;

  nlohmann::json base_doc;
  std::string base_sha;
  if (!load_json_file(options.baseline_world_json, base_doc, base_sha, error)) {
    return false;
  }

  nlohmann::json cand_doc;
  std::string cand_sha;
  if (cand_path == options.baseline_world_json) {
    cand_doc = base_doc;
    cand_sha = base_sha;
  } else if (!load_json_file(cand_path, cand_doc, cand_sha, error)) {
    return false;
  }

  const nlohmann::json* base_rec = find_revision_record(base_doc, options.baseline_revision);
  if (base_rec == nullptr) {
    error = "Revision " + std::to_string(options.baseline_revision) +
            " not found in " + PathToUtf8(options.baseline_world_json);
    return false;
  }
  const nlohmann::json* cand_rec = find_revision_record(cand_doc, options.candidate_revision);
  if (cand_rec == nullptr) {
    error = "Revision " + std::to_string(options.candidate_revision) +
            " not found in " + PathToUtf8(cand_path);
    return false;
  }

  // 1. Check solver status and geometry validity gates on both sides.
  std::vector<std::string> genesis_blockers;
  std::string base_status;
  std::string cand_status;
  if (!read_optional_string_member(*base_rec, "status", "unknown", base_status, error) ||
      !read_optional_string_member(*cand_rec, "status", "unknown", cand_status, error)) {
    return false;
  }
  if (base_status != "completed") {
    genesis_blockers.push_back("baseline solver status='" + base_status + "' (expected 'completed')");
  }
  if (cand_status != "completed") {
    genesis_blockers.push_back("candidate solver status='" + cand_status + "' (expected 'completed')");
  }
  if (base_rec->contains("geometry") && (*base_rec)["geometry"].is_object() &&
      (*base_rec)["geometry"].contains("brep_valid") &&
      (*base_rec)["geometry"]["brep_valid"].is_boolean() &&
      !(*base_rec)["geometry"]["brep_valid"].get<bool>()) {
    genesis_blockers.push_back("baseline geometry brep_valid=false");
  }
  if (cand_rec->contains("geometry") && (*cand_rec)["geometry"].is_object() &&
      (*cand_rec)["geometry"].contains("brep_valid") &&
      (*cand_rec)["geometry"]["brep_valid"].is_boolean() &&
      !(*cand_rec)["geometry"]["brep_valid"].get<bool>()) {
    genesis_blockers.push_back("candidate geometry brep_valid=false");
  }

  // 2. Generic parameter extraction and causal isolation check against --vary.
  Parameters base_params;
  Parameters cand_params;
  if (!extract_record_parameters(*base_rec, base_params, error) ||
      !extract_record_parameters(*cand_rec, cand_params, error)) return false;
  std::set<std::string> all_param_keys;
  for (const auto& [k, _] : base_params) all_param_keys.insert(k);
  for (const auto& [k, _] : cand_params) all_param_keys.insert(k);
  std::set<std::string> sections;
  for (const auto& k : all_param_keys) sections.insert(k.substr(0, k.find('.')));

  std::vector<GenesisParameterDiff> param_diffs;
  std::vector<std::string> varied_observed;
  std::vector<std::string> confounded_params;

  for (const auto& k : all_param_keys) {
    const auto bit = base_params.find(k);
    const auto cit = cand_params.find(k);
    const bool in_b = (bit != base_params.end());
    const bool in_c = (cit != cand_params.end());
    // Leaf changes describe an added or removed container. Compare container
    // types at paths that exist in both revisions.
    if ((!in_b && cit->second.type_group == 4) || (!in_c && bit->second.type_group == 4)) continue;
    if (in_b && in_c && bit->second.type_group == cit->second.type_group &&
        bit->second.canonical_value == cit->second.canonical_value) {
      continue;
    }
    const bool type_mismatch = (in_b && in_c && bit->second.type_group != cit->second.type_group);
    auto fmt_val = [&](const ParamScalar& s) -> std::string {
      if (type_mismatch && s.type_group == 3) {
        return "\"" + s.canonical_value + "\"";
      }
      return s.canonical_value;
    };
    const std::string bv = in_b ? fmt_val(bit->second) : "<missing>";
    const std::string cv = in_c ? fmt_val(cit->second) : "<missing>";

    const bool vector_component = (!in_b || bit->second.vector_component) &&
                                  (!in_c || cit->second.vector_component);
    const bool declared = std::any_of(options.vary_params.begin(), options.vary_params.end(),
        [&](const std::string& sel) {
          return param_matches_vary_selector(k, sel, sections.contains(sel), vector_component);
        });
    param_diffs.push_back(GenesisParameterDiff{k, bv, cv, declared});
    if (declared) {
      varied_observed.push_back(k);
    } else {
      confounded_params.push_back(k);
      genesis_blockers.push_back("confounded_parameter '" + k + "' (" + bv + " -> " + cv + ")");
    }
  }

  // 3. Extract trajectory streams and compare via unified core::DiffEngine + RuleEngine.
  std::optional<std::string> base_detected_key;
  std::optional<std::string> cand_detected_key;
  const std::string base_label =
      PathFilenameUtf8(options.baseline_world_json) + "#rev=" + std::to_string(options.baseline_revision);
  const std::string cand_label =
      PathFilenameUtf8(cand_path) + "#rev=" + std::to_string(options.candidate_revision);

  TraceStream base_stream;
  TraceStream cand_stream;
  if (!extract_trajectory_stream(*base_rec, base_label, base_sha, base_status, base_stream, base_detected_key, error) ||
      !extract_trajectory_stream(*cand_rec, cand_label, cand_sha, cand_status, cand_stream, cand_detected_key, error)) {
    return false;
  }

  DiffConfig cfg = options.diff_config;
  if (!cfg.key_field.has_value()) {
    if (base_detected_key.has_value() && cand_detected_key.has_value()) {
      if (*base_detected_key == *cand_detected_key) {
        cfg.key_field = base_detected_key;
      }
    } else if (base_detected_key.has_value() && cand_stream.records.empty()) {
      cfg.key_field = base_detected_key;
    } else if (cand_detected_key.has_value() && base_stream.records.empty()) {
      cfg.key_field = cand_detected_key;
    }
  }

  DiffReport rep;
  if (!DiffEngine::Compare(base_stream, cand_stream, cfg, options.extra_rules, rep, error)) {
    return false;
  }

  // 4. Add top-level Genesis solver accuracy bound check & comparability blockers.
  check_record_solver_error_bound(*base_rec, "baseline", rep.violations);
  check_record_solver_error_bound(*cand_rec, "candidate", rep.violations);

  for (const auto& b : genesis_blockers) {
    if (std::find(rep.not_comparable_reasons.begin(), rep.not_comparable_reasons.end(), b) ==
        rep.not_comparable_reasons.end()) {
      rep.not_comparable_reasons.push_back(b);
    }
  }

  // Re-evaluate final verdict with Genesis blockers and solver error violations included.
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
  rep.mode = "genesis";
  rep.case_id = "genesis_rev" + std::to_string(options.baseline_revision) +
                "_vs_rev" + std::to_string(options.candidate_revision);

  nlohmann::json pdiffs_j = nlohmann::json::array();
  for (const auto& pd : param_diffs) {
    pdiffs_j.push_back(nlohmann::json{
        {"path", pd.path},
        {"baseline", pd.baseline_value},
        {"candidate", pd.candidate_value},
        {"declared_varied", pd.declared_varied}});
  }

  rep.metadata["genesis"] = nlohmann::json{
      {"baseline_revision", options.baseline_revision},
      {"candidate_revision", options.candidate_revision},
      {"baseline_status", base_status},
      {"candidate_status", cand_status},
      {"backend", backend_description(*base_rec)},
      {"clock", clock_description(*base_rec)},
      {"candidate_backend", backend_description(*cand_rec)},
      {"candidate_clock", clock_description(*cand_rec)},
      {"declared_vary", options.vary_params},
      {"observed_varied_params", varied_observed},
      {"confounded_params", confounded_params},
      {"parameter_diffs", std::move(pdiffs_j)},
      {"parameter_count_baseline", base_params.size()},
      {"parameter_count_candidate", cand_params.size()}};

  std::ostringstream sum;
  sum << "Genesis rev " << options.baseline_revision << " vs rev " << options.candidate_revision
      << ": " << param_diffs.size() << " param change(s) (" << confounded_params.size()
      << " confounded), " << rep.total_field_diffs << " trajectory diff(s) across "
      << rep.total_diff_records << "/" << rep.aligned_record_count << " frame(s), "
      << rep.violations.size() << " violation(s)";
  rep.summary = sum.str();

  out_report = std::move(rep);
  return true;
}

} // namespace replaydelta::adapters::genesis

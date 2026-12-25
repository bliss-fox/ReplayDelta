#include "replaydelta/adapters/genesis/genesis_world_importer.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <fstream>
#include <sstream>
#include <system_error>

namespace replaydelta::adapters::genesis {
namespace {

bool read_file_bytes(const std::filesystem::path& path, std::string& out, std::string& error) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open Genesis world_release JSON: " + replaydelta::core::PathToUtf8(path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  out = ss.str();
  return true;
}

bool write_file_bytes(const std::filesystem::path& path, const std::string& content, std::string& error) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open output file for writing: " + replaydelta::core::PathToUtf8(path);
    return false;
  }
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.flush();
  if (!ofs.good()) {
    error = "Failed writing output file: " + replaydelta::core::PathToUtf8(path);
    return false;
  }
  return true;
}

bool extract_decimal_field(const nlohmann::json& obj,
                           const std::string& field_label,
                           std::string& out_decimal,
                           std::string& error) {
  if (!obj.is_number()) {
    error = "Expected finite JSON number for Genesis field '" + field_label + "'";
    return false;
  }
  const auto dec = GenesisWorldImporter::JsonNumberToFixedDecimal(obj.dump());
  if (!dec.has_value()) {
    error = "Failed converting Genesis numeric field '" + field_label +
            "' to exact fixed-point decimal: " + obj.dump();
    return false;
  }
  out_decimal = *dec;
  return true;
}

const nlohmann::json* find_record_by_revision(const nlohmann::json& doc, uint64_t target_rev) {
  if (!doc.is_object() || !doc.contains("records") || !doc["records"].is_array()) {
    return nullptr;
  }
  for (const auto& rec : doc["records"]) {
    if (rec.is_object() && rec.contains("revision") && rec["revision"].is_number_unsigned() &&
        rec["revision"].get<uint64_t>() == target_rev) {
      return &rec;
    }
  }
  return nullptr;
}

bool build_trace_jsonl_from_world_record(const nlohmann::json& rec,
                                         const std::string& source_filename,
                                         const std::string& run_label,
                                         const std::string& run_id,
                                         QualificationLevel level,
                                         bool include_snapshots,
                                         const std::string& checkpoint_ref,
                                         std::optional<uint64_t> slice_from_time_us,
                                         std::optional<uint64_t> header_checkpoint_time_us,
                                         bool synthetic_checkpoint_slice,
                                         std::string& out_status,
                                         size_t& out_snapshots_emitted,
                                         std::string& out_jsonl,
                                         std::string& error) {
  out_snapshots_emitted = 0;
  try {
    const uint64_t rev = rec.at("revision").get<uint64_t>();
    out_status = rec.at("status").get<std::string>();
    const std::string frame = rec.value("frame", std::string{});
    const std::string sim_fp = rec.value("simulation_fingerprint", std::string{});

    const auto& design = rec.at("design");
    const auto& part = design.at("part");
    const auto& hinge = design.at("hinge");
    const auto& geom = rec.at("geometry");
    const auto& sim = rec.at("simulation");
    const auto& backend = rec.at("backend");
    const auto& clock = rec.at("clock");

    const std::string part_id = part.at("id").get<std::string>();
    const std::string hinge_id = hinge.at("id").get<std::string>();
    const std::string geom_backend = geom.value("backend", std::string{"OCCT"});
    const bool brep_valid = geom.value("brep_valid", false);
    const uint64_t geom_rev = geom.value("revision", uint64_t{0});

    const std::string be_name = backend.value("name", std::string{});
    const std::string be_ver = backend.value("version", std::string{});
    const std::string be_solver = backend.value("solver", std::string{});
    const std::string be_integrator = backend.value("integrator", std::string{});
    const uint64_t actual_step_us = clock.value("actual_step_us", uint64_t{0});

    if (be_name.empty() || be_ver.empty()) {
      error = "Genesis record backend missing non-empty name or version";
      return false;
    }
    const std::string build_id = be_name + "-" + be_ver + "+" + geom_backend;
    const std::string initial_state_id =
        frame.empty() ? std::string{} : (frame + ":" + part_id + ":hinge=" + hinge_id + ":rest_t0");
    const std::string drive_profile = sim_fp;
    const std::string solver_settings =
        (be_name.empty() || be_solver.empty() || actual_step_us == 0)
            ? std::string{}
            : (be_name + "/" + be_ver + "/" + be_solver + "/" + be_integrator +
               "/dt=" + std::to_string(actual_step_us) + "us");

    nlohmann::json params = nlohmann::json::object();
    auto add_param = [&](const std::string& key, const nlohmann::json& num_val, const std::string& unit) -> bool {
      std::string dec;
      if (!extract_decimal_field(num_val, key, dec, error)) {
        return false;
      }
      params[key] = nlohmann::json{{"value", dec}, {"unit", unit}};
      return true;
    };

    const auto& pivot = hinge.at("pivot_mm");
    if (!pivot.is_array() || pivot.size() != 3) {
      error = "Genesis record design.hinge.pivot_mm must be a 3-element array";
      return false;
    }
    if (!add_param("pivot_x_mm", pivot.at(0), "mm") ||
        !add_param("pivot_y_mm", pivot.at(1), "mm") ||
        !add_param("pivot_z_mm", pivot.at(2), "mm") ||
        !add_param("density_kg_m3", part.at("density_kg_m3"), "kg/m^3") ||
        !add_param("thickness_mm", part.at("thickness_mm"), "mm") ||
        !add_param("mass_kg", geom.at("mass_kg"), "kg") ||
        !add_param("volume_mm3", geom.at("volume_mm3"), "mm^3") ||
        !add_param("step_us", sim.at("step_us"), "us") ||
        !add_param("steps", sim.at("steps"), "count")) {
      return false;
    }
    params["geometry_revision"] = nlohmann::json{{"value", std::to_string(geom_rev)}, {"unit", "count"}};

    if (sim.contains("gravity_m_s2")) {
      if (!sim["gravity_m_s2"].is_array() || sim["gravity_m_s2"].size() != 3) {
        error = "Genesis record simulation.gravity_m_s2 must be a 3-element array";
        return false;
      }
      if (!add_param("gravity_x_m_s2", sim["gravity_m_s2"].at(0), "m/s^2") ||
          !add_param("gravity_y_m_s2", sim["gravity_m_s2"].at(1), "m/s^2") ||
          !add_param("gravity_z_m_s2", sim["gravity_m_s2"].at(2), "m/s^2")) {
        return false;
      }
    }

    nlohmann::json header{
        {"record_type", "RunHeader"},
        {"schema_version", std::string(kGenesisTraceSchemaVersion)},
        {"qualification_level", std::string(to_string(level))},
        {"run_label", run_label},
        {"build_id", build_id},
        {"initial_state_id", initial_state_id},
        {"drive_profile", drive_profile},
        {"solver_settings", solver_settings},
        {"declared_parameters", std::move(params)}};
    if (!checkpoint_ref.empty()) {
      header["checkpoint_ref"] = checkpoint_ref;
    }
    if (header_checkpoint_time_us.has_value()) {
      header["checkpoint_time_us"] = *header_checkpoint_time_us;
    }
    if (synthetic_checkpoint_slice) {
      header["synthetic_checkpoint_slice"] = true;
    }

    const nlohmann::json ckey{
        {"session_id", "genesis-world"},
        {"run_id", run_id},
        {"revision", rev},
        {"generation", uint64_t{1}}};

    const std::string base_locator =
        source_filename + "#records[revision=" + std::to_string(rev) + "]";

    std::ostringstream oss;
    oss << header.dump() << "\n";

    // Step 1: Control/solve dispatch for this revision.
    oss << nlohmann::json{
               {"record_type", "TraceEvent"},
               {"step_pos", uint64_t{1}},
               {"causal_key", ckey},
               {"event_kind", "ControlCommandIssued"},
               {"detail", "design_fingerprint=" + rec.value("design_fingerprint", std::string{})},
               {"raw_locator", base_locator + ".design_fingerprint"}}
               .dump()
        << "\n";

    // Emit initial_alpha_abs_error metric ONLY when Genesis actually computed non-null numeric values.
    if (rec.contains("absolute_error_rad_s2") && !rec["absolute_error_rad_s2"].is_null() &&
        rec.contains("tolerance_rad_s2") && !rec["tolerance_rad_s2"].is_null()) {
      std::string err_dec;
      std::string tol_dec;
      if (!extract_decimal_field(rec.at("absolute_error_rad_s2"), "absolute_error_rad_s2", err_dec, error) ||
          !extract_decimal_field(rec.at("tolerance_rad_s2"), "tolerance_rad_s2", tol_dec, error)) {
        return false;
      }
      std::string detail = "initial_alpha_rad_s2=" +
                           (rec.contains("initial_alpha_rad_s2") ? rec["initial_alpha_rad_s2"].dump() : "missing") +
                           ", reference_alpha_rad_s2=" +
                           (rec.contains("reference_alpha_rad_s2") ? rec["reference_alpha_rad_s2"].dump() : "missing");
      oss << nlohmann::json{
                 {"record_type", "TraceEvent"},
                 {"step_pos", uint64_t{1}},
                 {"causal_key", ckey},
                 {"event_kind", "PhysicsMetricSample"},
                 {"metric_name", "initial_alpha_abs_error"},
                 {"metric_value", err_dec},
                 {"metric_unit", "rad/s^2"},
                 {"target_value", "0"},
                 {"tolerance_abs", tol_dec},
                 {"detail", std::move(detail)},
                 {"raw_locator", base_locator + ".absolute_error_rad_s2"}}
                 .dump()
          << "\n";
    }

    // Faithful StepEndMarker mapping: non-completed or invalid B-Rep MUST be Aborted (never silently Completed!).
    const bool ok_complete = (out_status == "completed" && brep_valid);
    oss << nlohmann::json{
               {"record_type", "TraceEvent"},
               {"step_pos", uint64_t{1}},
               {"causal_key", ckey},
               {"event_kind", "StepEndMarker"},
               {"end_status", ok_complete ? "Completed" : "Aborted"},
               {"detail", "world_status=" + out_status + ", brep_valid=" + (brep_valid ? "true" : "false")},
               {"raw_locator", base_locator + ".status"}}
               .dump()
        << "\n";

    // Opt-in Phase 6A multi-step Chrono snapshot ingestion (raw observables without fabricating tolerances).
    if (include_snapshots && rec.contains("snapshots") && rec["snapshots"].is_array()) {
      const auto& snaps = rec["snapshots"];
      uint64_t next_step_pos = 2;
      bool found_slice_start = !slice_from_time_us.has_value();

      for (size_t idx = 0; idx < snaps.size(); ++idx) {
        const auto& snap = snaps.at(idx);
        const uint64_t t_us = snap.at("time_us").get<uint64_t>();
        if (slice_from_time_us.has_value()) {
          if (t_us < *slice_from_time_us) {
            continue;
          }
          if (t_us == *slice_from_time_us) {
            found_slice_start = true;
          }
        }
        const uint64_t step_pos = next_step_pos++;
        const std::string snap_loc = base_locator + ".snapshots[" + std::to_string(idx) + "]";

        auto emit_snap_metric = [&](const std::string& mname,
                                    const nlohmann::json& jval,
                                    const std::string& unit,
                                    const std::string& field_suffix) -> bool {
          std::string dec;
          if (!extract_decimal_field(jval, mname, dec, error)) {
            return false;
          }
          oss << nlohmann::json{
                     {"record_type", "TraceEvent"},
                     {"step_pos", step_pos},
                     {"time_us", t_us},
                     {"causal_key", ckey},
                     {"event_kind", "PhysicsMetricSample"},
                     {"metric_name", mname},
                     {"metric_value", dec},
                     {"metric_unit", unit},
                     {"raw_locator", snap_loc + "." + field_suffix}}
                     .dump()
              << "\n";
          return true;
        };

        if (!emit_snap_metric("omega_rad_s", snap.at("omega_rad_s"), "rad/s", "omega_rad_s")) {
          return false;
        }
        if (snap.contains("com_m") && snap["com_m"].is_array() && snap["com_m"].size() >= 2) {
          if (!emit_snap_metric("com_x_m", snap["com_m"].at(0), "m", "com_m[0]") ||
              !emit_snap_metric("com_y_m", snap["com_m"].at(1), "m", "com_m[1]")) {
            return false;
          }
          if (snap["com_m"].size() >= 3) {
            if (!emit_snap_metric("com_z_m", snap["com_m"].at(2), "m", "com_m[2]")) {
              return false;
            }
          }
        }
        if (snap.contains("velocity_m_s") && snap["velocity_m_s"].is_array() &&
            snap["velocity_m_s"].size() >= 2) {
          if (!emit_snap_metric("velocity_x_m_s", snap["velocity_m_s"].at(0), "m/s", "velocity_m_s[0]") ||
              !emit_snap_metric("velocity_y_m_s", snap["velocity_m_s"].at(1), "m/s", "velocity_m_s[1]")) {
            return false;
          }
          if (snap["velocity_m_s"].size() >= 3) {
            if (!emit_snap_metric("velocity_z_m_s", snap["velocity_m_s"].at(2), "m/s", "velocity_m_s[2]")) {
              return false;
            }
          }
        }
        if (snap.contains("rotation_wxyz") && snap["rotation_wxyz"].is_array() &&
            snap["rotation_wxyz"].size() >= 4) {
          if (!emit_snap_metric("rotation_w", snap["rotation_wxyz"].at(0), "1", "rotation_wxyz[0]") ||
              !emit_snap_metric("rotation_x", snap["rotation_wxyz"].at(1), "1", "rotation_wxyz[1]") ||
              !emit_snap_metric("rotation_y", snap["rotation_wxyz"].at(2), "1", "rotation_wxyz[2]") ||
              !emit_snap_metric("rotation_z", snap["rotation_wxyz"].at(3), "1", "rotation_wxyz[3]")) {
            return false;
          }
        }
        if (snap.contains("omega_body_rad_s") && snap["omega_body_rad_s"].is_array() &&
            snap["omega_body_rad_s"].size() >= 3) {
          if (!emit_snap_metric("omega_body_x_rad_s", snap["omega_body_rad_s"].at(0), "rad/s", "omega_body_rad_s[0]") ||
              !emit_snap_metric("omega_body_y_rad_s", snap["omega_body_rad_s"].at(1), "rad/s", "omega_body_rad_s[1]") ||
              !emit_snap_metric("omega_body_z_rad_s", snap["omega_body_rad_s"].at(2), "rad/s", "omega_body_rad_s[2]")) {
            return false;
          }
        }

        oss << nlohmann::json{
                   {"record_type", "TraceEvent"},
                   {"step_pos", step_pos},
                   {"time_us", t_us},
                   {"causal_key", ckey},
                   {"event_kind", "StepEndMarker"},
                   {"end_status", ok_complete ? "Completed" : "Aborted"},
                   {"detail", "snapshot_time_us=" + std::to_string(t_us)},
                   {"raw_locator", snap_loc + ".time_us"}}
                   .dump()
            << "\n";
        ++out_snapshots_emitted;
      }

      if (slice_from_time_us.has_value() && !found_slice_start) {
        error = "Checkpoint time_us=" + std::to_string(*slice_from_time_us) +
                " not found in Genesis world record snapshots";
        return false;
      }
    } else if (slice_from_time_us.has_value()) {
      error = "Checkpoint time_us=" + std::to_string(*slice_from_time_us) +
              " requested, but Genesis world record has no valid snapshots array";
      return false;
    }

    out_jsonl = oss.str();
    return true;
  } catch (const std::exception& ex) {
    error = std::string("Malformed Genesis world_release record: ") + ex.what();
    return false;
  }
}

std::string path_filename_utf8(const std::filesystem::path& p) {
  const auto u8 = p.filename().u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

} // namespace

std::optional<std::string> GenesisWorldImporter::JsonNumberToFixedDecimal(
    const std::string& json_number_token) {
  if (json_number_token.empty()) {
    return std::nullopt;
  }
  size_t i = 0;
  bool negative = false;
  if (json_number_token[i] == '-') {
    negative = true;
    ++i;
  } else if (json_number_token[i] == '+') {
    ++i;
  }
  if (i >= json_number_token.size()) {
    return std::nullopt;
  }

  size_t exp_pos = json_number_token.find_first_of("eE", i);
  const std::string mant_str = (exp_pos == std::string::npos)
                                   ? json_number_token.substr(i)
                                   : json_number_token.substr(i, exp_pos - i);
  int64_t exp10 = 0;
  if (exp_pos != std::string::npos) {
    const std::string exp_str = json_number_token.substr(exp_pos + 1);
    if (exp_str.empty()) {
      return std::nullopt;
    }
    bool exp_neg = false;
    size_t e_start = 0;
    if (exp_str[0] == '+') {
      e_start = 1;
    } else if (exp_str[0] == '-') {
      exp_neg = true;
      e_start = 1;
    }
    if (e_start >= exp_str.size()) {
      return std::nullopt;
    }
    for (size_t k = e_start; k < exp_str.size(); ++k) {
      if (exp_str[k] < '0' || exp_str[k] > '9') {
        return std::nullopt;
      }
    }
    uint64_t exp_mag = 0;
    const char* begin = exp_str.data() + e_start;
    const char* end = exp_str.data() + exp_str.size();
    const auto [ptr, ec] = std::from_chars(begin, end, exp_mag);
    if (ec != std::errc{} || ptr != end || exp_mag > 350) {
      return std::nullopt;
    }
    exp10 = exp_neg ? -static_cast<int64_t>(exp_mag) : static_cast<int64_t>(exp_mag);
  }

  size_t dot_pos = std::string::npos;
  bool seen_digit = false;
  for (size_t k = 0; k < mant_str.size(); ++k) {
    const char ch = mant_str[k];
    if (ch == '.') {
      if (dot_pos != std::string::npos) {
        return std::nullopt;
      }
      dot_pos = k;
    } else if (ch >= '0' && ch <= '9') {
      seen_digit = true;
    } else {
      return std::nullopt;
    }
  }
  if (!seen_digit) {
    return std::nullopt;
  }

  const std::string int_part = (dot_pos == std::string::npos) ? mant_str : mant_str.substr(0, dot_pos);
  const std::string frac_part = (dot_pos == std::string::npos) ? std::string{} : mant_str.substr(dot_pos + 1);

  std::string digits = int_part + frac_part;
  const int64_t shift = exp10 - static_cast<int64_t>(frac_part.size());

  size_t first_nonzero = digits.find_first_not_of('0');
  if (first_nonzero == std::string::npos) {
    return std::string("0");
  }
  digits.erase(0, first_nonzero);

  std::string out;
  if (shift >= 0) {
    if (digits.size() + static_cast<size_t>(shift) > 512) {
      return std::nullopt;
    }
    out = digits + std::string(static_cast<size_t>(shift), '0');
  } else {
    const size_t frac_len = static_cast<size_t>(-shift);
    if (frac_len > 512) {
      return std::nullopt;
    }
    if (digits.size() > frac_len) {
      const size_t split = digits.size() - frac_len;
      out = digits.substr(0, split) + "." + digits.substr(split);
    } else {
      out = "0." + std::string(frac_len - digits.size(), '0') + digits;
    }
    while (!out.empty() && out.back() == '0') {
      out.pop_back();
    }
    if (!out.empty() && out.back() == '.') {
      out.pop_back();
    }
  }

  if (out.empty() || out == "0") {
    return std::string("0");
  }
  if (negative) {
    out.insert(out.begin(), '-');
  }

  if (!ExactDecimal::DecimalNormalize(out).has_value()) {
    return std::nullopt;
  }
  return out;
}

bool GenesisWorldImporter::ImportWorldRunPair(const std::filesystem::path& baseline_world_json,
                                              const std::filesystem::path& candidate_world_json,
                                              const GenesisWorldImportOptions& options,
                                              const std::filesystem::path& out_dir,
                                              GenesisWorldImportResult& out_result,
                                              std::string& error) {
  bool is_synthetic_slice = false;
  if (options.requested_level == QualificationLevel::LevelC_CheckpointResume) {
    if (!options.allow_synthetic_checkpoint_slice) {
      error = "QualificationLevelUnsupported: authentic Genesis world_release JSON runs from rest (t=0) "
              "without native checkpoint metadata and cannot issue formal LevelC_CheckpointResume "
              "qualification; pass --allow-synthetic-checkpoint-slice only for non-authoritative "
              "synthetic slice demos (blocked from formal LevelC EvidenceBundle packing)";
      return false;
    }
    if (!options.include_snapshots || options.checkpoint_ref.empty() ||
        !options.checkpoint_time_us.has_value()) {
      error = "QualificationLevelUnsupported: synthetic LevelC slice demo requires explicit "
              "--include-snapshots, --checkpoint-ref, and --checkpoint-time-us";
      return false;
    }
    is_synthetic_slice = true;
  }

  std::string base_raw;
  std::string cand_raw;
  if (!read_file_bytes(baseline_world_json, base_raw, error)) {
    return false;
  }
  if (!read_file_bytes(candidate_world_json, cand_raw, error)) {
    return false;
  }

  nlohmann::json base_doc;
  nlohmann::json cand_doc;
  try {
    base_doc = nlohmann::json::parse(base_raw);
    cand_doc = nlohmann::json::parse(cand_raw);
  } catch (const std::exception& ex) {
    error = std::string("Invalid Genesis world_release JSON: ") + ex.what();
    return false;
  }

  const nlohmann::json* b_rec = find_record_by_revision(base_doc, options.baseline_revision);
  if (b_rec == nullptr) {
    error = "Baseline revision " + std::to_string(options.baseline_revision) +
            " not found in " + replaydelta::core::PathToUtf8(baseline_world_json);
    return false;
  }
  const nlohmann::json* c_rec = find_record_by_revision(cand_doc, options.candidate_revision);
  if (c_rec == nullptr) {
    error = "Candidate revision " + std::to_string(options.candidate_revision) +
            " not found in " + replaydelta::core::PathToUtf8(candidate_world_json);
    return false;
  }

  const bool dual_file = (baseline_world_json != candidate_world_json);
  const std::string b_src_label =
      (dual_file ? "baseline_world:" : "") + path_filename_utf8(baseline_world_json);
  const std::string c_src_label =
      (dual_file ? "candidate_world:" : "") + path_filename_utf8(candidate_world_json);
  const std::string b_run_label =
      (dual_file ? "baseline_rev" : "world_rev") + std::to_string(options.baseline_revision);
  const std::string c_run_label =
      (dual_file ? "candidate_rev" : "world_rev") + std::to_string(options.candidate_revision);

  std::string b_status;
  std::string c_status;
  std::string b_jsonl;
  std::string c_jsonl;
  size_t b_snaps_emitted = 0;
  size_t c_snaps_emitted = 0;

  // Verify checkpoint_time_us exists in baseline too when LevelC is requested.
  if (options.requested_level == QualificationLevel::LevelC_CheckpointResume &&
      options.checkpoint_time_us.has_value()) {
    bool b_has_cp = false;
    if (b_rec->contains("snapshots") && (*b_rec)["snapshots"].is_array()) {
      for (const auto& s : (*b_rec)["snapshots"]) {
        if (s.contains("time_us") && s["time_us"].is_number_unsigned() &&
            s["time_us"].get<uint64_t>() == *options.checkpoint_time_us) {
          b_has_cp = true;
          break;
        }
      }
    }
    if (!b_has_cp) {
      error = "Checkpoint time_us=" + std::to_string(*options.checkpoint_time_us) +
              " not found in baseline Genesis world record snapshots";
      return false;
    }
  }

  const std::optional<uint64_t> cand_slice =
      (options.requested_level == QualificationLevel::LevelC_CheckpointResume)
          ? options.checkpoint_time_us
          : std::nullopt;

  if (!build_trace_jsonl_from_world_record(
          *b_rec, b_src_label, b_run_label,
          "baseline", options.requested_level,
          options.include_snapshots, options.checkpoint_ref,
          std::nullopt, std::nullopt, is_synthetic_slice,
          b_status, b_snaps_emitted, b_jsonl, error)) {
    return false;
  }
  if (!build_trace_jsonl_from_world_record(
          *c_rec, c_src_label, c_run_label,
          "candidate", options.requested_level,
          options.include_snapshots, options.checkpoint_ref,
          cand_slice, cand_slice, is_synthetic_slice,
          c_status, c_snaps_emitted, c_jsonl, error)) {
    return false;
  }

  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  if (ec) {
    error = "Failed to create import output directory: " + ec.message();
    return false;
  }

  const std::filesystem::path b_trace_path = out_dir / "baseline_trace.jsonl";
  const std::filesystem::path c_trace_path = out_dir / "candidate_trace.jsonl";
  const std::filesystem::path case_path = out_dir / "case.json";

  if (!write_file_bytes(b_trace_path, b_jsonl, error) ||
      !write_file_bytes(c_trace_path, c_jsonl, error)) {
    return false;
  }

  const std::vector<std::string> pinned =
      options.pinned_parameters.empty()
          ? std::vector<std::string>{"mass_kg", "density_kg_m3", "thickness_mm", "step_us", "steps"}
          : options.pinned_parameters;

  const std::string case_id = options.case_id.empty() ? "genesis_world_imported" : options.case_id;
  const std::string description =
      options.description.empty()
          ? ("Imported read-only from Genesis world_release JSON (baseline_rev=" +
             std::to_string(options.baseline_revision) + ", candidate_rev=" +
             std::to_string(options.candidate_revision) + ")")
          : options.description;

  nlohmann::json case_j{
      {"schema_version", std::string(kGenesisCaseSchemaVersion)},
      {"case_id", case_id},
      {"description", description},
      {"required_qualification_level", std::string(to_string(options.requested_level))},
      {"baseline_trace_path", "baseline_trace.jsonl"},
      {"candidate_trace_path", "candidate_trace.jsonl"},
      {"pinned_parameters", pinned},
      {"expected_varied_parameter", options.expected_varied_parameter}};
  if (is_synthetic_slice) {
    case_j["synthetic_checkpoint_slice"] = true;
  }

  if (!write_file_bytes(case_path, case_j.dump(2) + "\n", error)) {
    return false;
  }

  out_result = GenesisWorldImportResult{};
  out_result.case_json_path = case_path;
  out_result.baseline_trace_path = b_trace_path;
  out_result.candidate_trace_path = c_trace_path;
  out_result.baseline_world_sha256 = replaydelta::core::sha256_hex(base_raw);
  out_result.candidate_world_sha256 = replaydelta::core::sha256_hex(cand_raw);
  out_result.baseline_status = b_status;
  out_result.candidate_status = c_status;
  out_result.effective_qualification_level = options.requested_level;
  out_result.synthetic_checkpoint_slice = is_synthetic_slice;
  out_result.baseline_snapshots_imported = b_snaps_emitted;
  out_result.candidate_snapshots_imported = c_snaps_emitted;
  return true;
}

} // namespace replaydelta::adapters::genesis

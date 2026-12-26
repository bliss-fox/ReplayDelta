#include "replaydelta/adapters/orderbook/json_codecs.hpp"

#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <fstream>
#include <limits>
#include <sstream>

namespace replaydelta::adapters::orderbook {
namespace {

bool require_object(const nlohmann::json& j, std::string_view ctx, std::string& error) {
  if (!j.is_object()) {
    error = std::string(ctx) + " must be a JSON object";
    return false;
  }
  return true;
}

bool require_string(const nlohmann::json& j, const char* key, std::string& out, std::string& error) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_string()) {
    error = std::string("Missing or non-string field: ") + key;
    return false;
  }
  out = it->get<std::string>();
  return true;
}

bool optional_string(const nlohmann::json& j,
                     const char* key,
                     const std::string& default_val,
                     std::string& out,
                     std::string& error) {
  auto it = j.find(key);
  if (it == j.end()) {
    out = default_val;
    return true;
  }
  if (!it->is_string()) {
    error = std::string("Field must be a string: ") + key;
    return false;
  }
  out = it->get<std::string>();
  return true;
}

bool optional_bool(const nlohmann::json& j,
                   const char* key,
                   bool default_val,
                   bool& out,
                   std::string& error) {
  auto it = j.find(key);
  if (it == j.end()) {
    out = default_val;
    return true;
  }
  if (!it->is_boolean()) {
    error = std::string("Field must be a boolean: ") + key;
    return false;
  }
  out = it->get<bool>();
  return true;
}

bool require_int64(const nlohmann::json& j, const char* key, int64_t& out, std::string& error) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer() || it->is_boolean()) {
    error = std::string("Missing or non-integer field: ") + key;
    return false;
  }
  if (it->is_number_unsigned()) {
    const uint64_t u = it->get<uint64_t>();
    if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      error = std::string("Integer overflow for int64 field: ") + key;
      return false;
    }
    out = static_cast<int64_t>(u);
    return true;
  }
  out = it->get<int64_t>();
  return true;
}

bool require_uint64(const nlohmann::json& j, const char* key, uint64_t& out, std::string& error) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer() || it->is_boolean()) {
    error = std::string("Missing or non-integer field: ") + key;
    return false;
  }
  if (it->is_number_unsigned()) {
    out = it->get<uint64_t>();
    return true;
  }
  const int64_t s = it->get<int64_t>();
  if (s < 0) {
    error = std::string("Negative value for unsigned field: ") + key;
    return false;
  }
  out = static_cast<uint64_t>(s);
  return true;
}

bool optional_uint64(const nlohmann::json& j,
                     const char* key,
                     uint64_t default_val,
                     uint64_t& out,
                     std::string& error) {
  auto it = j.find(key);
  if (it == j.end()) {
    out = default_val;
    return true;
  }
  return require_uint64(j, key, out, error);
}

bool require_uint32(const nlohmann::json& j, const char* key, uint32_t& out, std::string& error) {
  uint64_t tmp = 0;
  if (!require_uint64(j, key, tmp, error)) {
    return false;
  }
  if (tmp > std::numeric_limits<uint32_t>::max()) {
    error = std::string("Integer overflow for uint32 field: ") + key;
    return false;
  }
  out = static_cast<uint32_t>(tmp);
  return true;
}

bool optional_string_array(const nlohmann::json& j,
                           const char* key,
                           std::vector<std::string>& out,
                           std::string& error) {
  out.clear();
  auto it = j.find(key);
  if (it == j.end()) {
    return true;
  }
  if (!it->is_array()) {
    error = std::string("Field must be an array of strings: ") + key;
    return false;
  }
  for (const auto& elem : *it) {
    if (!elem.is_string()) {
      error = std::string("Array element must be a string in field: ") + key;
      return false;
    }
    out.push_back(elem.get<std::string>());
  }
  return true;
}

} // namespace

nlohmann::json to_json(const SideConfig& v) {
  nlohmann::json j{
      {"engine_id", v.engine_id},
      {"rule_version", v.rule_version},
      {"read_order", std::string(to_string(v.read_order))},
      {"clock_mode", std::string(to_string(v.clock_mode))},
      {"rng_seed", v.rng_seed},
      {"fault_profile", v.fault_profile},
      {"sample_full_queue", v.sample_full_queue}};
  if (!v.pro_rata_rounding_policy.empty()) {
    j["pro_rata_rounding_policy"] = v.pro_rata_rounding_policy;
  }
  return j;
}

bool from_json(const nlohmann::json& j, SideConfig& out, std::string& error) {
  if (!require_object(j, "SideConfig", error)) {
    return false;
  }
  std::string read_order_str;
  std::string clock_mode_str;
  if (!require_string(j, "engine_id", out.engine_id, error) ||
      !optional_string(j, "rule_version", "price_time_fifo_v1", out.rule_version, error) ||
      !require_string(j, "read_order", read_order_str, error) ||
      !optional_string(j, "clock_mode", "RecordedLogNs", clock_mode_str, error) ||
      !optional_uint64(j, "rng_seed", 0, out.rng_seed, error) ||
      !optional_string(j, "fault_profile", "none", out.fault_profile, error) ||
      !optional_bool(j, "sample_full_queue", true, out.sample_full_queue, error) ||
      !optional_string(j, "pro_rata_rounding_policy", "", out.pro_rata_rounding_policy, error)) {
    return false;
  }
  const auto ro = parse_read_order(read_order_str);
  if (!ro.has_value()) {
    error = "Invalid read_order: " + read_order_str;
    return false;
  }
  const auto cm = parse_clock_mode(clock_mode_str);
  if (!cm.has_value()) {
    error = "Invalid clock_mode: " + clock_mode_str;
    return false;
  }
  if (!is_valid_engine_id(out.engine_id)) {
    error = "Unsupported engine_id: " + out.engine_id;
    return false;
  }
  if (!is_valid_rule_version(out.rule_version)) {
    error = "Unsupported rule_version: " + out.rule_version;
    return false;
  }
  if (!is_valid_pro_rata_rounding_policy(out.pro_rata_rounding_policy)) {
    error = "Unsupported pro_rata_rounding_policy: " + out.pro_rata_rounding_policy;
    return false;
  }
  if (out.rule_version == "pro_rata_by_resting_v1" && out.engine_id == "liquibook_v2") {
    error = "pro_rata_by_resting_v1 is not supported by liquibook_v2 (use reference_book)";
    return false;
  }
  if (!is_valid_fault_profile(out.fault_profile)) {
    error = "Unsupported fault_profile: " + out.fault_profile;
    return false;
  }
  out.read_order = *ro;
  out.clock_mode = *cm;
  return true;
}

nlohmann::json to_json(const CaseManifest& v) {
  return nlohmann::json{
      {"schema_version", v.schema_version},
      {"case_id", v.case_id},
      {"description", v.description},
      {"initial_state_kind", std::string(to_string(v.initial_state_kind))},
      {"input_archive_path", v.input_archive_path},
      {"input_sha256", v.input_sha256},
      {"input_channel", v.input_channel},
      {"input_codec", std::string(to_string(v.input_codec))},
      {"baseline_spec", to_json(v.baseline_spec)},
      {"candidate_spec", to_json(v.candidate_spec)},
      {"declared_varied_keys", v.declared_varied_keys},
      {"expected_invariants", v.expected_invariants}};
}

bool parse_case_manifest_json(const nlohmann::json& j,
                              const std::filesystem::path& base_dir,
                              CaseManifest& out,
                              std::string& error) {
  if (!require_object(j, "CaseManifest", error)) {
    return false;
  }

  std::string initial_state_str;
  std::string input_codec_str;

  if (!require_string(j, "schema_version", out.schema_version, error) ||
      !require_string(j, "case_id", out.case_id, error) ||
      !optional_string(j, "description", "", out.description, error) ||
      !require_string(j, "initial_state_kind", initial_state_str, error) ||
      !require_string(j, "input_archive_path", out.input_archive_path, error) ||
      !require_string(j, "input_sha256", out.input_sha256, error) ||
      !require_string(j, "input_channel", out.input_channel, error) ||
      !require_string(j, "input_codec", input_codec_str, error) ||
      !optional_string_array(j, "declared_varied_keys", out.declared_varied_keys, error) ||
      !optional_string_array(j, "expected_invariants", out.expected_invariants, error)) {
    return false;
  }

  if (out.schema_version != kCaseSchemaVersion) {
    error = "Invalid CaseManifest schema_version: " + out.schema_version + " (expected rd.case.v1)";
    return false;
  }
  if (out.case_id.empty()) {
    error = "CaseManifest case_id must not be empty";
    return false;
  }
  const auto isk = parse_initial_state_kind(initial_state_str);
  if (!isk.has_value()) {
    error = "Invalid initial_state_kind: " + initial_state_str;
    return false;
  }
  if (*isk != InitialStateKind::EmptyBook) {
    error = "Unsupported initial_state_kind in Phase 1 (only EmptyBook is supported): " + initial_state_str;
    return false;
  }
  out.initial_state_kind = *isk;

  if (out.input_archive_path.empty()) {
    error = "input_archive_path must not be empty";
    return false;
  }
  if (!is_valid_sha256_hex(out.input_sha256)) {
    error = "Invalid input_sha256 (must be 64 lowercase hex chars): " + out.input_sha256;
    return false;
  }
  if (out.input_channel.empty()) {
    error = "input_channel must not be empty";
    return false;
  }

  const auto codec = parse_input_codec(input_codec_str);
  if (!codec.has_value()) {
    error = "Invalid input_codec: " + input_codec_str;
    return false;
  }
  out.input_codec = *codec;

  auto b_it = j.find("baseline_spec");
  if (b_it == j.end()) {
    error = "Missing baseline_spec";
    return false;
  }
  if (!from_json(*b_it, out.baseline_spec, error)) {
    error = "Invalid baseline_spec: " + error;
    return false;
  }

  auto c_it = j.find("candidate_spec");
  if (c_it == j.end()) {
    error = "Missing candidate_spec";
    return false;
  }
  if (!from_json(*c_it, out.candidate_spec, error)) {
    error = "Invalid candidate_spec: " + error;
    return false;
  }

  out.resolved_input_path = (base_dir / replaydelta::core::PathFromUtf8(out.input_archive_path)).lexically_normal();
  return true;
}

bool load_case_manifest(const std::filesystem::path& case_json_path,
                        CaseManifest& out,
                        std::string& error) {
  std::ifstream ifs(case_json_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open case manifest file: " + replaydelta::core::PathToUtf8(case_json_path);
    return false;
  }
  std::ostringstream oss;
  oss << ifs.rdbuf();
  if (ifs.bad()) {
    error = "Failed to read case manifest file: " + replaydelta::core::PathToUtf8(case_json_path);
    return false;
  }
  const std::string raw = oss.str();

  nlohmann::json j;
  try {
    j = nlohmann::json::parse(raw);
  } catch (const std::exception& ex) {
    error = std::string("Failed to parse case manifest JSON: ") + ex.what();
    return false;
  }

  if (!parse_case_manifest_json(j, case_json_path.parent_path(), out, error)) {
    return false;
  }
  out.case_sha256 = replaydelta::core::sha256_hex(raw);
  return true;
}

nlohmann::json to_json(const OrderCommand& v) {
  return nlohmann::json{
      {"input_pos", v.input_pos},
      {"biz_seq", v.biz_seq},
      {"order_id", v.order_id},
      {"cmd_type", std::string(to_string(v.cmd_type))},
      {"side", std::string(to_string(v.side))},
      {"price_ticks", v.price_ticks},
      {"qty_lots", v.qty_lots},
      {"raw_log_ns", v.raw_log_ns},
      {"raw_mcap_seq", v.raw_mcap_seq},
      {"raw_locator", v.raw_locator}};
}

bool from_json(const nlohmann::json& j, OrderCommand& out, std::string& error) {
  if (!require_object(j, "OrderCommand", error)) {
    return false;
  }
  std::string cmd_type_str;
  std::string side_str;
  if (!require_uint64(j, "input_pos", out.input_pos, error) ||
      !require_uint64(j, "biz_seq", out.biz_seq, error) ||
      !require_string(j, "order_id", out.order_id, error) ||
      !require_string(j, "cmd_type", cmd_type_str, error) ||
      !require_string(j, "side", side_str, error) ||
      !require_int64(j, "price_ticks", out.price_ticks, error) ||
      !require_int64(j, "qty_lots", out.qty_lots, error) ||
      !require_uint64(j, "raw_log_ns", out.raw_log_ns, error) ||
      !require_uint32(j, "raw_mcap_seq", out.raw_mcap_seq, error) ||
      !require_string(j, "raw_locator", out.raw_locator, error)) {
    return false;
  }
  const auto ct = parse_command_type(cmd_type_str);
  if (!ct.has_value()) {
    error = "Invalid cmd_type: " + cmd_type_str;
    return false;
  }
  const auto sd = parse_order_side(side_str);
  if (!sd.has_value()) {
    error = "Invalid side: " + side_str;
    return false;
  }
  out.cmd_type = *ct;
  out.side = *sd;
  return true;
}

nlohmann::json to_json(const TraceEvent& v) {
  return nlohmann::json{
      {"run_side", std::string(to_string(v.run_side))},
      {"input_pos", v.input_pos},
      {"output_ordinal", v.output_ordinal},
      {"biz_seq", v.biz_seq},
      {"event_kind", std::string(to_string(v.event_kind))},
      {"subject_order_id", v.subject_order_id},
      {"counterparty_order_id", v.counterparty_order_id},
      {"price_ticks", v.price_ticks},
      {"qty_lots", v.qty_lots},
      {"detail", v.detail},
      {"raw_locator", v.raw_locator}};
}

bool from_json(const nlohmann::json& j, TraceEvent& out, std::string& error) {
  if (!require_object(j, "TraceEvent", error)) {
    return false;
  }
  std::string run_side_str;
  std::string kind_str;
  if (!require_string(j, "run_side", run_side_str, error) ||
      !require_uint64(j, "input_pos", out.input_pos, error) ||
      !require_uint32(j, "output_ordinal", out.output_ordinal, error) ||
      !require_uint64(j, "biz_seq", out.biz_seq, error) ||
      !require_string(j, "event_kind", kind_str, error) ||
      !require_string(j, "subject_order_id", out.subject_order_id, error) ||
      !require_string(j, "counterparty_order_id", out.counterparty_order_id, error) ||
      !require_int64(j, "price_ticks", out.price_ticks, error) ||
      !require_int64(j, "qty_lots", out.qty_lots, error) ||
      !optional_string(j, "detail", "", out.detail, error) ||
      !optional_string(j, "raw_locator", "", out.raw_locator, error)) {
    return false;
  }
  const auto rs = parse_run_side(run_side_str);
  if (!rs.has_value()) {
    error = "Invalid run_side: " + run_side_str;
    return false;
  }
  const auto ek = parse_trace_event_kind(kind_str);
  if (!ek.has_value()) {
    error = "Invalid event_kind: " + kind_str;
    return false;
  }
  out.run_side = *rs;
  out.event_kind = *ek;
  return true;
}

} // namespace replaydelta::adapters::orderbook

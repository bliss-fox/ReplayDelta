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

nlohmann::json to_json(const BuildMetadata& v) {
  return nlohmann::json{
      {"git_commit", v.git_commit},
      {"compiler_ver", v.compiler_ver},
      {"cpp_std", v.cpp_std},
      {"build_config", v.build_config},
      {"engine_id", v.engine_id},
      {"rule_version", v.rule_version}};
}

bool from_json(const nlohmann::json& j, BuildMetadata& out, std::string& error) {
  if (!require_object(j, "BuildMetadata", error)) {
    return false;
  }
  return require_string(j, "git_commit", out.git_commit, error) &&
         require_string(j, "compiler_ver", out.compiler_ver, error) &&
         require_string(j, "cpp_std", out.cpp_std, error) &&
         require_string(j, "build_config", out.build_config, error) &&
         require_string(j, "engine_id", out.engine_id, error) &&
         require_string(j, "rule_version", out.rule_version, error);
}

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

nlohmann::json to_json(const CommandEndMarker& v) {
  return nlohmann::json{
      {"input_pos", v.input_pos},
      {"biz_seq", v.biz_seq},
      {"end_status", std::string(to_string(v.end_status))},
      {"emitted_event_count", v.emitted_event_count},
      {"source_read_status", v.source_read_status}};
}

bool from_json(const nlohmann::json& j, CommandEndMarker& out, std::string& error) {
  if (!require_object(j, "CommandEndMarker", error)) {
    return false;
  }
  std::string status_str;
  if (!require_uint64(j, "input_pos", out.input_pos, error) ||
      !require_uint64(j, "biz_seq", out.biz_seq, error) ||
      !require_string(j, "end_status", status_str, error) ||
      !require_uint32(j, "emitted_event_count", out.emitted_event_count, error) ||
      !optional_string(j, "source_read_status", "ok", out.source_read_status, error)) {
    return false;
  }
  const auto st = parse_command_end_status(status_str);
  if (!st.has_value()) {
    error = "Invalid end_status: " + status_str;
    return false;
  }
  out.end_status = *st;
  return true;
}

nlohmann::json to_json(const RestingOrderEntry& v) {
  return nlohmann::json{
      {"order_id", v.order_id},
      {"biz_seq", v.biz_seq},
      {"active_qty", v.active_qty}};
}

bool from_json(const nlohmann::json& j, RestingOrderEntry& out, std::string& error) {
  if (!require_object(j, "RestingOrderEntry", error)) {
    return false;
  }
  return require_string(j, "order_id", out.order_id, error) &&
         require_uint64(j, "biz_seq", out.biz_seq, error) &&
         require_int64(j, "active_qty", out.active_qty, error);
}

nlohmann::json to_json(const PriceLevelSnapshot& v) {
  nlohmann::json orders = nlohmann::json::array();
  for (const auto& o : v.orders) {
    orders.push_back(to_json(o));
  }
  return nlohmann::json{
      {"price_ticks", v.price_ticks},
      {"total_qty", v.total_qty},
      {"orders", std::move(orders)}};
}

bool from_json(const nlohmann::json& j, PriceLevelSnapshot& out, std::string& error) {
  if (!require_object(j, "PriceLevelSnapshot", error)) {
    return false;
  }
  if (!require_int64(j, "price_ticks", out.price_ticks, error) ||
      !require_int64(j, "total_qty", out.total_qty, error)) {
    return false;
  }
  out.orders.clear();
  auto it = j.find("orders");
  if (it == j.end() || !it->is_array()) {
    error = "Missing or non-array field: orders";
    return false;
  }
  for (const auto& elem : *it) {
    RestingOrderEntry entry;
    if (!from_json(elem, entry, error)) {
      return false;
    }
    out.orders.push_back(std::move(entry));
  }
  return true;
}

nlohmann::json to_json(const StateSample& v) {
  nlohmann::json bids = nlohmann::json::array();
  for (const auto& lvl : v.bid_queue_levels) {
    bids.push_back(to_json(lvl));
  }
  nlohmann::json asks = nlohmann::json::array();
  for (const auto& lvl : v.ask_queue_levels) {
    asks.push_back(to_json(lvl));
  }
  nlohmann::json reported = nlohmann::json::object();
  for (const auto& [k, val] : v.reported_active_qty_by_order) {
    reported[k] = val;
  }
  nlohmann::json raw_open = nlohmann::json::object();
  for (const auto& [k, val] : v.raw_open_qty_by_order) {
    raw_open[k] = val;
  }
  return nlohmann::json{
      {"sample_point", std::string(to_string(v.sample_point))},
      {"after_input_pos", v.after_input_pos},
      {"visibility_scope", std::string(to_string(v.visibility_scope))},
      {"total_bid_qty", v.total_bid_qty},
      {"total_ask_qty", v.total_ask_qty},
      {"bid_queue_levels", std::move(bids)},
      {"ask_queue_levels", std::move(asks)},
      {"reported_active_qty_by_order", std::move(reported)},
      {"raw_open_qty_by_order", std::move(raw_open)}};
}

bool from_json(const nlohmann::json& j, StateSample& out, std::string& error) {
  if (!require_object(j, "StateSample", error)) {
    return false;
  }
  std::string sp_str;
  std::string vs_str;
  if (!require_string(j, "sample_point", sp_str, error) ||
      !require_uint64(j, "after_input_pos", out.after_input_pos, error) ||
      !require_string(j, "visibility_scope", vs_str, error) ||
      !require_int64(j, "total_bid_qty", out.total_bid_qty, error) ||
      !require_int64(j, "total_ask_qty", out.total_ask_qty, error)) {
    return false;
  }
  const auto sp = parse_sample_point(sp_str);
  if (!sp.has_value()) {
    error = "Invalid sample_point: " + sp_str;
    return false;
  }
  const auto vs = parse_visibility_scope(vs_str);
  if (!vs.has_value()) {
    error = "Invalid visibility_scope: " + vs_str;
    return false;
  }
  out.sample_point = *sp;
  out.visibility_scope = *vs;

  out.bid_queue_levels.clear();
  auto b_it = j.find("bid_queue_levels");
  if (b_it == j.end() || !b_it->is_array()) {
    error = "Missing or non-array field: bid_queue_levels";
    return false;
  }
  for (const auto& elem : *b_it) {
    PriceLevelSnapshot lvl;
    if (!from_json(elem, lvl, error)) {
      return false;
    }
    out.bid_queue_levels.push_back(std::move(lvl));
  }

  out.ask_queue_levels.clear();
  auto a_it = j.find("ask_queue_levels");
  if (a_it == j.end() || !a_it->is_array()) {
    error = "Missing or non-array field: ask_queue_levels";
    return false;
  }
  for (const auto& elem : *a_it) {
    PriceLevelSnapshot lvl;
    if (!from_json(elem, lvl, error)) {
      return false;
    }
    out.ask_queue_levels.push_back(std::move(lvl));
  }

  out.reported_active_qty_by_order.clear();
  auto rep_it = j.find("reported_active_qty_by_order");
  if (rep_it == j.end() || !rep_it->is_object()) {
    error = "Missing or non-object field: reported_active_qty_by_order";
    return false;
  }
  for (const auto& [k, val] : rep_it->items()) {
    if (!val.is_number_integer() || val.is_boolean()) {
      error = "Non-integer value in reported_active_qty_by_order for key: " + k;
      return false;
    }
    if (val.is_number_unsigned() &&
        val.get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      error = "Out-of-range integer value in reported_active_qty_by_order for key: " + k;
      return false;
    }
    out.reported_active_qty_by_order[k] = val.get<int64_t>();
  }

  out.raw_open_qty_by_order.clear();
  auto raw_it = j.find("raw_open_qty_by_order");
  if (raw_it == j.end() || !raw_it->is_object()) {
    error = "Missing or non-object field: raw_open_qty_by_order";
    return false;
  }
  for (const auto& [k, val] : raw_it->items()) {
    if (!val.is_number_integer() || val.is_boolean()) {
      error = "Non-integer value in raw_open_qty_by_order for key: " + k;
      return false;
    }
    if (val.is_number_unsigned() &&
        val.get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      error = "Out-of-range integer value in raw_open_qty_by_order for key: " + k;
      return false;
    }
    out.raw_open_qty_by_order[k] = val.get<int64_t>();
  }

  return true;
}

nlohmann::json to_json(const OrderAccounting& v) {
  return nlohmann::json{
      {"order_id", v.order_id},
      {"biz_seq", v.biz_seq},
      {"accepted", v.accepted},
      {"reject_reason", v.reject_reason},
      {"q_accepted", v.q_accepted},
      {"q_filled", v.q_filled},
      {"q_cancelled", v.q_cancelled},
      {"reported_active_qty", v.reported_active_qty},
      {"independent_active_qty", v.independent_active_qty},
      {"raw_open_qty", v.raw_open_qty},
      {"conservation_status", std::string(to_string(v.conservation_status))},
      {"cancel_completeness_ok", v.cancel_completeness_ok},
      {"mapping_discrepancy_note", v.mapping_discrepancy_note}};
}

nlohmann::json to_json(const UnknownSpan& v) {
  return nlohmann::json{
      {"finding_id", v.finding_id},
      {"side", v.side},
      {"start_pos", v.start_pos},
      {"end_pos", v.end_pos},
      {"reason", std::string(to_string(v.reason))},
      {"detail", v.detail},
      {"raw_locator", v.raw_locator}};
}

nlohmann::json to_json(const InvariantViolation& v) {
  nlohmann::json j{
      {"finding_id", v.finding_id},
      {"run_side", std::string(to_string(v.run_side))},
      {"kind", std::string(to_string(v.kind))},
      {"input_pos", v.input_pos},
      {"biz_seq", v.biz_seq},
      {"order_id", v.order_id},
      {"message", v.message},
      {"raw_locator", v.raw_locator}};
  if (v.accounting_snapshot.has_value()) {
    j["accounting_snapshot"] = to_json(*v.accounting_snapshot);
  } else {
    j["accounting_snapshot"] = nullptr;
  }
  return j;
}

nlohmann::json to_json(const InputDiff& v) {
  return nlohmann::json{
      {"finding_id", v.finding_id},
      {"input_pos", v.input_pos},
      {"baseline_cmd", to_json(v.baseline_cmd)},
      {"candidate_cmd", to_json(v.candidate_cmd)},
      {"baseline_locator", v.baseline_locator},
      {"candidate_locator", v.candidate_locator}};
}

nlohmann::json to_json(const ObservableDiff& v) {
  return nlohmann::json{
      {"finding_id", v.finding_id},
      {"input_pos", v.input_pos},
      {"output_ordinal", v.output_ordinal},
      {"field_name", v.field_name},
      {"baseline_value", v.baseline_value},
      {"candidate_value", v.candidate_value},
      {"context_before", v.context_before},
      {"context_after", v.context_after},
      {"baseline_locator", v.baseline_locator},
      {"candidate_locator", v.candidate_locator}};
}

nlohmann::json to_json(const SideRunMetadata& v) {
  return nlohmann::json{
      {"build_info", to_json(v.build_info)},
      {"effective_config", to_json(v.effective_config)},
      {"repeatability_status", std::string(to_string(v.repeatability_status))},
      {"mcap_read_ok", v.mcap_read_ok},
      {"mcap_read_error", v.mcap_read_error},
      {"has_clean_eof_summary", v.has_clean_eof_summary},
      {"has_truncated_tail", v.has_truncated_tail},
      {"exec_path", v.exec_path}};
}

nlohmann::json to_json(const AlignedSlot& v) {
  nlohmann::json b_events = nlohmann::json::array();
  for (const auto& ev : v.baseline_events) {
    b_events.push_back(to_json(ev));
  }
  nlohmann::json c_events = nlohmann::json::array();
  for (const auto& ev : v.candidate_events) {
    c_events.push_back(to_json(ev));
  }
  return nlohmann::json{
      {"input_pos", v.input_pos},
      {"slot_status", std::string(to_string(v.slot_status))},
      {"valid_zero_output", v.valid_zero_output},
      {"in_observed_prefix", v.in_observed_prefix},
      {"baseline_cmd", v.baseline_cmd.has_value() ? to_json(*v.baseline_cmd) : nlohmann::json(nullptr)},
      {"baseline_events", std::move(b_events)},
      {"baseline_end_marker", v.baseline_end_marker.has_value() ? to_json(*v.baseline_end_marker) : nlohmann::json(nullptr)},
      {"candidate_cmd", v.candidate_cmd.has_value() ? to_json(*v.candidate_cmd) : nlohmann::json(nullptr)},
      {"candidate_events", std::move(c_events)},
      {"candidate_end_marker", v.candidate_end_marker.has_value() ? to_json(*v.candidate_end_marker) : nlohmann::json(nullptr)},
      {"notes", v.notes}};
}

nlohmann::json to_json(const RepeatabilityConflict& v) {
  return nlohmann::json{
      {"finding_id", v.finding_id},
      {"run_side", std::string(to_string(v.run_side))},
      {"run1_path", v.run1_path},
      {"run2_path", v.run2_path},
      {"field_name", v.field_name},
      {"run1_summary", v.run1_summary},
      {"run2_summary", v.run2_summary},
      {"input_pos", v.input_pos.has_value() ? nlohmann::json(*v.input_pos) : nlohmann::json(nullptr)},
      {"output_ordinal", v.output_ordinal.has_value() ? nlohmann::json(*v.output_ordinal) : nlohmann::json(nullptr)},
      {"run1_locator", v.run1_locator},
      {"run2_locator", v.run2_locator}};
}

nlohmann::json to_json(const ReportModel& v) {
  nlohmann::json unknown_arr = nlohmann::json::array();
  for (const auto& u : v.unknown_intervals) {
    unknown_arr.push_back(to_json(u));
  }
  nlohmann::json b_acc = nlohmann::json::array();
  for (const auto& a : v.baseline_accounting) {
    b_acc.push_back(to_json(a));
  }
  nlohmann::json c_acc = nlohmann::json::array();
  for (const auto& a : v.candidate_accounting) {
    c_acc.push_back(to_json(a));
  }
  nlohmann::json b_viol = nlohmann::json::array();
  for (const auto& x : v.baseline_violations) {
    b_viol.push_back(to_json(x));
  }
  nlohmann::json c_viol = nlohmann::json::array();
  for (const auto& x : v.candidate_violations) {
    c_viol.push_back(to_json(x));
  }
  nlohmann::json slots = nlohmann::json::array();
  for (const auto& s : v.aligned_slots) {
    slots.push_back(to_json(s));
  }
  nlohmann::json conflicts = nlohmann::json::array();
  for (const auto& r : v.repeatability_conflicts) {
    conflicts.push_back(to_json(r));
  }

  return nlohmann::json{
      {"schema_version", v.schema_version},
      {"case_id", v.case_id},
      {"case_sha256", v.case_sha256},
      {"input_sha256", v.input_sha256},
      {"description", v.description},
      {"declared_varied_keys", v.declared_varied_keys},
      {"expected_invariants", v.expected_invariants},
      {"baseline_exec_path", v.baseline_exec_path},
      {"candidate_exec_path", v.candidate_exec_path},
      {"baseline", to_json(v.baseline_meta)},
      {"candidate", to_json(v.candidate_meta)},
      {"verdict",
       {{"prefix_input_status", std::string(to_string(v.prefix_input_status))},
        {"evidence_completeness", std::string(to_string(v.evidence_completeness))},
        {"observed_prefix_start", v.observed_prefix_start},
        {"observed_prefix_end", v.observed_prefix_end},
        {"queue_order_comparison_status", std::string(to_string(v.queue_order_comparison_status))},
        {"comparability_verdict", std::string(to_string(v.comparability_verdict))},
        {"attribution_status", std::string(to_string(v.attribution_status))},
        {"exit_code", v.exit_code},
        {"recommended_next_experiment", v.recommended_next_experiment},
        {"exploration_boundary_note", v.exploration_boundary_note}}},
      {"first_input_diff", v.first_input_diff.has_value() ? to_json(*v.first_input_diff) : nlohmann::json(nullptr)},
      {"first_observable_diff", v.first_observable_diff.has_value() ? to_json(*v.first_observable_diff) : nlohmann::json(nullptr)},
      {"unknown_intervals", std::move(unknown_arr)},
      {"baseline_accounting", std::move(b_acc)},
      {"candidate_accounting", std::move(c_acc)},
      {"baseline_violations", std::move(b_viol)},
      {"candidate_violations", std::move(c_viol)},
      {"aligned_slots", std::move(slots)},
      {"repeatability_conflicts", std::move(conflicts)}};
}

} // namespace replaydelta::adapters::orderbook

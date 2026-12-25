#include "replaydelta/adapters/genesis/control_timing_auditor.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace replaydelta::adapters::genesis {
namespace {

constexpr uint64_t kMaxSafeStep = 9007199254740991ULL; // (1ULL << 53) - 1, matches JS Number.isSafeInteger

std::string path_filename_utf8(const std::filesystem::path& p) {
  return replaydelta::core::PathFilenameUtf8(p);
}

bool require_strict_uint64(const nlohmann::json& obj,
                           const char* key,
                           uint64_t& out,
                           std::string& error) {
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_number_integer() || it->is_boolean()) {
    error = std::string("Field '") + key + "' must be a non-negative integer";
    return false;
  }
  if (it->is_number_unsigned()) {
    out = it->get<uint64_t>();
    return true;
  }
  const int64_t sv = it->get<int64_t>();
  if (sv < 0) {
    error = std::string("Field '") + key + "' must not be negative (" + std::to_string(sv) + ")";
    return false;
  }
  out = static_cast<uint64_t>(sv);
  return true;
}

bool is_valid_command_part(std::string_view part) {
  if (part.empty() || part.size() > 64) {
    return false;
  }
  for (char c : part) {
    const auto uc = static_cast<unsigned char>(c);
    if (uc == '/' || uc == '\\' || uc <= 0x20 || uc >= 0x7f) {
      return false;
    }
  }
  return true;
}

int64_t safe_step_delta(uint64_t actual, uint64_t expected) noexcept {
  if (actual >= expected) {
    return static_cast<int64_t>(actual - expected);
  }
  return -static_cast<int64_t>(expected - actual);
}

std::string allocate_unique_tracedesk_id(std::set<std::string>& used_ids,
                                         const std::string& base_id,
                                         const std::string& preferred_suffix,
                                         const std::string& disambig_seed) {
  constexpr size_t kMaxLen = 48;
  const std::string preferred = base_id + preferred_suffix;
  if (!preferred.empty() && preferred.size() <= kMaxLen && used_ids.insert(preferred).second) {
    return preferred;
  }

  const std::string hash8 = replaydelta::core::sha256_hex(disambig_seed).substr(0, 8);
  for (size_t attempt = 0; attempt < 10000; ++attempt) {
    const std::string tag =
        (attempt == 0) ? ("_" + hash8) : ("_" + hash8 + "_" + std::to_string(attempt));
    const size_t keep = (kMaxLen > tag.size()) ? (kMaxLen - tag.size()) : 0;
    std::string candidate = base_id.substr(0, keep) + tag;
    if (candidate.empty()) {
      candidate = "r_" + hash8;
    }
    if (candidate.size() > kMaxLen) {
      candidate.resize(kMaxLen);
    }
    if (used_ids.insert(candidate).second) {
      return candidate;
    }
  }
  return "r_" + hash8;
}

bool is_valid_tracedesk_run_id(std::string_view id) {
  if (id.empty() || id.size() > 48) {
    return false;
  }
  for (char c : id) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool is_lower_hex_sha256(std::string_view s) {
  if (s.size() != 64) {
    return false;
  }
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

QualificationLevel min_qual(QualificationLevel a, QualificationLevel b) {
  return (static_cast<int>(a) <= static_cast<int>(b)) ? a : b;
}

} // namespace

std::string_view to_string(TimingAuditVerdict v) {
  switch (v) {
    case TimingAuditVerdict::CleanComparable: return "CleanComparable";
    case TimingAuditVerdict::SuspendedInputMismatch: return "SuspendedInputMismatch";
    case TimingAuditVerdict::IncompleteEvidence: return "IncompleteEvidence";
    case TimingAuditVerdict::TimingViolated: return "TimingViolated";
    case TimingAuditVerdict::EnergyBalanceViolated: return "EnergyBalanceViolated";
    case TimingAuditVerdict::TimingAndEnergyViolated: return "TimingAndEnergyViolated";
    case TimingAuditVerdict::FixedConditionViolated: return "FixedConditionViolated";
    case TimingAuditVerdict::PreflightError: return "PreflightError";
  }
  return "PreflightError";
}

int timing_verdict_exit_code(TimingAuditVerdict v) {
  switch (v) {
    case TimingAuditVerdict::CleanComparable: return 0;
    case TimingAuditVerdict::SuspendedInputMismatch: return 11;
    case TimingAuditVerdict::IncompleteEvidence: return 12;
    case TimingAuditVerdict::TimingViolated: return 14;
    case TimingAuditVerdict::EnergyBalanceViolated: return 14;
    case TimingAuditVerdict::TimingAndEnergyViolated: return 14;
    case TimingAuditVerdict::FixedConditionViolated: return 16;
    case TimingAuditVerdict::PreflightError: return 2;
  }
  return 2;
}

bool ControlTimingAuditor::LoadCase(const std::filesystem::path& case_json_path,
                                    TimingAuditCase& out_case,
                                    std::string& error) {
  std::ifstream ifs(case_json_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open timing audit case: " + replaydelta::core::PathToUtf8(case_json_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  const std::string raw = ss.str();

  try {
    const nlohmann::json j = nlohmann::json::parse(raw);
    if (!j.is_object()) {
      error = "Timing case JSON must be an object";
      return false;
    }
    out_case = TimingAuditCase{};
    out_case.schema_version = j.at("schema_version").get<std::string>();
    if (out_case.schema_version != kTimingCaseSchemaVersion) {
      error = "Unsupported timing case schema_version: " + out_case.schema_version;
      return false;
    }
    out_case.case_id = j.at("case_id").get<std::string>();
    out_case.description = j.value("description", std::string{});
    const auto ql = parse_qualification_level(
        j.value("required_qualification_level", std::string("LevelB_FullInitialRerun")));
    if (!ql.has_value()) {
      error = "Invalid required_qualification_level in timing case";
      return false;
    }
    out_case.required_qualification_level = *ql;
    out_case.matcher_key = j.value("matcher_key", std::string("command"));
    if (out_case.matcher_key != "command" && out_case.matcher_key != "command+step") {
      error = "Invalid matcher_key '" + out_case.matcher_key +
              "' (expected 'command' or 'command+step')";
      return false;
    }
    out_case.baseline_trace_path = j.at("baseline_trace_path").get<std::string>();
    out_case.candidate_trace_path = j.at("candidate_trace_path").get<std::string>();
  } catch (const std::exception& ex) {
    error = std::string("Malformed timing case JSON: ") + ex.what();
    return false;
  }

  out_case.case_sha256 = replaydelta::core::sha256_hex(raw);
  const auto base_dir = case_json_path.parent_path();
  out_case.resolved_baseline_path = base_dir / replaydelta::core::PathFromUtf8(out_case.baseline_trace_path);
  out_case.resolved_candidate_path = base_dir / replaydelta::core::PathFromUtf8(out_case.candidate_trace_path);
  return true;
}

bool ControlTimingAuditor::LoadTraceJsonl(const std::filesystem::path& trace_path,
                                          TimingTrace& out_trace,
                                          std::string& error) {
  std::ifstream ifs(trace_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open timing trace JSONL: " + replaydelta::core::PathToUtf8(trace_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  const std::string content = ss.str();

  out_trace = TimingTrace{};
  out_trace.trace_sha256 = replaydelta::core::sha256_hex(content);

  const std::string fname = path_filename_utf8(trace_path);
  std::vector<std::string> all_lines;
  {
    std::istringstream lines(content);
    std::string l;
    while (std::getline(lines, l)) {
      if (!l.empty() && l.back() == '\r') {
        l.pop_back();
      }
      all_lines.push_back(std::move(l));
    }
  }
  auto has_non_empty_after = [&all_lines](size_t idx) -> bool {
    for (size_t k = idx + 1; k < all_lines.size(); ++k) {
      if (!all_lines[k].empty()) {
        return true;
      }
    }
    return false;
  };

  bool got_header = false;
  bool got_energy = false;
  bool got_cycle_end = false;
  std::set<std::string> seen_cmd_keys;

  for (size_t i = 0; i < all_lines.size(); ++i) {
    const size_t line_no = i + 1;
    const std::string& line = all_lines[i];
    if (line.empty()) {
      continue;
    }

    nlohmann::json j;
    try {
      j = nlohmann::json::parse(line);
    } catch (const std::exception& ex) {
      if (!has_non_empty_after(i)) {
        if (!got_header) {
          error = "Truncated timing trace without RunHeader at line " + std::to_string(line_no) +
                  ": " + ex.what();
          return false;
        }
        out_trace.has_truncated_tail = true;
        break;
      }
      error = "Corrupted JSON line in middle of timing trace at line " + std::to_string(line_no) +
              ": " + ex.what();
      return false;
    }

    if (!j.is_object() || !j.contains("record_type") || !j["record_type"].is_string()) {
      error = "Timing trace line " + std::to_string(line_no) + " missing string record_type";
      return false;
    }

    const std::string rtype = j["record_type"].get<std::string>();
    try {
      if (rtype == "RunHeader") {
        if (got_header) {
          error = "Duplicate RunHeader at timing trace line " + std::to_string(line_no);
          return false;
        }
        auto& h = out_trace.header;
        h.schema_version = j.at("schema_version").get<std::string>();
        if (h.schema_version != kTimingTraceSchemaVersion) {
          error = "Unsupported timing trace schema_version: " + h.schema_version;
          return false;
        }
        const auto ql = parse_qualification_level(
            j.value("qualification_level", std::string("LevelB_FullInitialRerun")));
        if (!ql.has_value()) {
          error = "Invalid qualification_level in timing RunHeader";
          return false;
        }
        h.qualification_level = *ql;
        h.run_id = j.at("run_id").get<std::string>();
        if (!is_valid_tracedesk_run_id(h.run_id)) {
          error = "Invalid run_id '" + h.run_id + "' (expected [A-Za-z0-9_-]{1,48})";
          return false;
        }
        h.build_id = j.at("build_id").get<std::string>();
        h.loaded_artifact_sha256 = j.at("loaded_artifact_sha256").get<std::string>();
        if (!is_lower_hex_sha256(h.loaded_artifact_sha256)) {
          error = "Invalid loaded_artifact_sha256 (expected 64 lowercase hex chars)";
          return false;
        }
        h.rule_version = j.at("rule_version").get<std::string>();
        h.input_id = j.at("input_id").get<std::string>();
        h.input_sha256 = j.value("input_sha256", std::string{});
        h.clock_id = j.at("clock_id").get<std::string>();
        if (h.build_id.empty() || h.rule_version.empty() || h.input_id.empty() || h.clock_id.empty()) {
          error = "Timing RunHeader build_id, rule_version, input_id, and clock_id must be non-empty";
          return false;
        }
        if (!require_strict_uint64(j, "physics_step_us", h.physics_step_us, error) ||
            !require_strict_uint64(j, "scan_period_steps", h.scan_period_steps, error) ||
            !require_strict_uint64(j, "expected_delay_steps", h.expected_delay_steps, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }
        if (h.physics_step_us == 0 || h.scan_period_steps == 0) {
          error = "physics_step_us and scan_period_steps must be > 0 at line " +
                  std::to_string(line_no);
          return false;
        }
        if (h.expected_delay_steps > kMaxSafeStep) {
          error = "expected_delay_steps exceeds safe step bound (2^53-1) at line " +
                  std::to_string(line_no);
          return false;
        }
        h.initial_state_id = j.value("initial_state_id", std::string{});
        h.checkpoint_ref = j.value("checkpoint_ref", std::string{});
        if (j.contains("checkpoint_step") && !j["checkpoint_step"].is_null()) {
          uint64_t cp_step = 0;
          if (!require_strict_uint64(j, "checkpoint_step", cp_step, error)) {
            error += " at line " + std::to_string(line_no);
            return false;
          }
          if (cp_step > kMaxSafeStep) {
            error = "checkpoint_step exceeds safe step bound (2^53-1) at line " +
                    std::to_string(line_no);
            return false;
          }
          h.checkpoint_step = cp_step;
        }
        h.terminal_state = j.value("terminal_state", std::string{});
        if (j.contains("external_commands")) {
          h.external_commands = j.at("external_commands").get<std::vector<std::string>>();
        }
        got_header = true;
      } else if (rtype == "ControlCommandObservation") {
        TimingCommandObservation obs;
        obs.loop_id = j.at("loop_id").get<std::string>();
        if (!require_strict_uint64(j, "scan_index", obs.scan_index, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }
        obs.command_id = j.at("command_id").get<std::string>();
        if (!is_valid_command_part(obs.loop_id) || !is_valid_command_part(obs.command_id)) {
          error = "Malformed loop_id or command_id (empty or contains '/' or whitespace) at line " +
                  std::to_string(line_no);
          return false;
        }
        const std::string cmd_key = obs.CanonicalCommandKey();
        if (!seen_cmd_keys.insert(cmd_key).second) {
          error = "Duplicate ControlCommandObservation key '" + cmd_key + "' at line " +
                  std::to_string(line_no);
          return false;
        }
        if (!require_strict_uint64(j, "issued_step", obs.issued_step, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }
        if (obs.issued_step > kMaxSafeStep) {
          error = "issued_step exceeds safe step bound (2^53-1) at line " +
                  std::to_string(line_no);
          return false;
        }
        obs.event_kind = j.value("event_kind", std::string("actuator.first-use"));
        if (obs.event_kind.empty()) {
          error = "ControlCommandObservation event_kind must be non-empty at line " +
                  std::to_string(line_no);
          return false;
        }
        if (j.contains("effective_step") && !j["effective_step"].is_null()) {
          uint64_t eff_step = 0;
          if (!require_strict_uint64(j, "effective_step", eff_step, error)) {
            error += " at line " + std::to_string(line_no);
            return false;
          }
          if (eff_step > kMaxSafeStep) {
            error = "effective_step exceeds safe step bound (2^53-1) at line " +
                    std::to_string(line_no);
            return false;
          }
          obs.effective_step = eff_step;
        }
        obs.complete = j.value("complete", true);
        obs.raw_locator = j.value(
            "raw_locator",
            fname + "#line=" + std::to_string(line_no) + ",cmd=" + cmd_key);
        out_trace.observations.push_back(std::move(obs));
      } else if (rtype == "EnergyBalanceSample") {
        if (got_energy) {
          error = "Duplicate EnergyBalanceSample at timing trace line " + std::to_string(line_no);
          return false;
        }
        got_energy = true;
        EnergyBalanceSample e;
        if (!require_strict_uint64(j, "window_end_step", e.window_end_step, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }
        if (e.window_end_step > kMaxSafeStep) {
          error = "window_end_step exceeds safe step bound (2^53-1) at line " +
                  std::to_string(line_no);
          return false;
        }
        e.drive_work = j.at("drive_work").get<std::string>();
        e.load_work = j.at("load_work").get<std::string>();
        e.delta_mech_energy = j.at("delta_mech_energy").get<std::string>();
        e.load_work_target = j.at("load_work_target").get<std::string>();
        e.load_work_tol = j.at("load_work_tol").get<std::string>();
        e.energy_residual_budget = j.at("energy_residual_budget").get<std::string>();
        e.unit = j.value("unit", std::string("J"));
        e.raw_locator = j.value(
            "raw_locator",
            fname + "#line=" + std::to_string(line_no) + ",energy");
        out_trace.energy_sample = std::move(e);
      } else if (rtype == "CycleEndMarker") {
        if (got_cycle_end) {
          error = "Duplicate CycleEndMarker at timing trace line " + std::to_string(line_no);
          return false;
        }
        got_cycle_end = true;
        out_trace.has_cycle_end_marker = true;
        const std::string st = j.value("end_status", std::string("Completed"));
        if (st != "Completed") {
          out_trace.cycle_end_aborted = true;
        }
      } else {
        error = "Unknown timing trace record_type: " + rtype;
        return false;
      }
    } catch (const std::exception& ex) {
      error = "Malformed timing trace line " + std::to_string(line_no) + ": " + ex.what();
      return false;
    }
  }

  if (!got_header) {
    error = "Timing trace missing RunHeader: " + replaydelta::core::PathToUtf8(trace_path);
    return false;
  }
  return true;
}

bool ControlTimingAuditor::Audit(const TimingAuditCase& audit_case,
                                 const TimingTrace& baseline,
                                 const TimingTrace& candidate,
                                 TimingAuditReport& out_report,
                                 std::string& preflight_error) {
  out_report = TimingAuditReport{};
  out_report.case_id = audit_case.case_id;
  out_report.case_sha256 = audit_case.case_sha256;
  out_report.description = audit_case.description;
  out_report.matcher_key = audit_case.matcher_key;
  out_report.baseline_build_id = baseline.header.build_id;
  out_report.candidate_build_id = candidate.header.build_id;
  out_report.baseline_trace_sha256 = baseline.trace_sha256;
  out_report.candidate_trace_sha256 = candidate.trace_sha256;
  out_report.input_sha256 = replaydelta::core::sha256_hex(
      baseline.trace_sha256 + ":" + candidate.trace_sha256);
  out_report.baseline_terminal_state = baseline.header.terminal_state;
  out_report.candidate_terminal_state = candidate.header.terminal_state;
  out_report.terminal_states_identical =
      (!baseline.header.terminal_state.empty() &&
       baseline.header.terminal_state == candidate.header.terminal_state);
  out_report.effective_qualification_level =
      min_qual(baseline.header.qualification_level, candidate.header.qualification_level);

  out_report.authority_boundary_note =
      "多速率控制时序与能量独立核算边界：离散生效步号违例与连续功/能残差核算相互独立、"
      "互不掩盖；终态相同或能量残差达标绝不能抹除提前/滞后生效的时序违规，反之亦然。"
      "输入不可比时暂停跨版本归因，同时完整保留单侧规则违例与缺证定位。";

  if (audit_case.matcher_key != "command" && audit_case.matcher_key != "command+step") {
    preflight_error = "Invalid matcher_key '" + audit_case.matcher_key + "'";
    out_report.verdict = TimingAuditVerdict::PreflightError;
    out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
    return false;
  }

  if (static_cast<int>(out_report.effective_qualification_level) <
      static_cast<int>(audit_case.required_qualification_level)) {
    preflight_error = "QualificationLevelInsufficient for timing audit case";
    out_report.verdict = TimingAuditVerdict::PreflightError;
    out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
    return false;
  }

  // Preflight check credentials, step bounds, command identities, and duplicate keys on both sides.
  auto validate_trace_preflight = [&](const std::string& side_label, const TimingTrace& tr) -> bool {
    if (!is_valid_tracedesk_run_id(tr.header.run_id) ||
        !is_lower_hex_sha256(tr.header.loaded_artifact_sha256)) {
      preflight_error = "Invalid run_id or loaded_artifact_sha256 on " + side_label;
      return false;
    }
    if (tr.header.build_id.empty() || tr.header.rule_version.empty() ||
        tr.header.input_id.empty() || tr.header.clock_id.empty()) {
      preflight_error = "Empty build_id/rule_version/input_id/clock_id on " + side_label;
      return false;
    }
    if (tr.header.physics_step_us == 0 || tr.header.scan_period_steps == 0) {
      preflight_error = "physics_step_us and scan_period_steps must be > 0 on " + side_label;
      return false;
    }
    if (tr.header.qualification_level == QualificationLevel::LevelB_FullInitialRerun ||
        tr.header.qualification_level == QualificationLevel::LevelC_CheckpointResume) {
      if (tr.header.initial_state_id.empty()) {
        preflight_error = "QualificationCredentialMissing: " + side_label +
                          " claims LevelB/LevelC without non-empty initial_state_id";
        return false;
      }
    }
    if (tr.header.qualification_level == QualificationLevel::LevelC_CheckpointResume) {
      if (tr.header.checkpoint_ref.empty() || !tr.header.checkpoint_step.has_value()) {
        preflight_error = "QualificationCredentialMissing: " + side_label +
                          " claims LevelC_CheckpointResume without checkpoint_ref and checkpoint_step";
        return false;
      }
    }
    if (tr.header.expected_delay_steps > kMaxSafeStep) {
      preflight_error = "expected_delay_steps exceeds safe step bound on " + side_label;
      return false;
    }
    std::set<std::string> seen;
    for (const auto& obs : tr.observations) {
      if (!is_valid_command_part(obs.loop_id) || !is_valid_command_part(obs.command_id) ||
          obs.event_kind.empty()) {
        preflight_error = "Malformed loop_id, command_id, or empty event_kind on " + side_label;
        return false;
      }
      const std::string key = obs.CanonicalCommandKey();
      if (!seen.insert(key).second) {
        preflight_error = "Duplicate ControlCommandObservation key '" + key + "' on " + side_label;
        return false;
      }
      if (obs.issued_step > kMaxSafeStep ||
          obs.issued_step > kMaxSafeStep - tr.header.expected_delay_steps) {
        preflight_error = "Step overflow: issued_step + expected_delay_steps exceeds safe bound on '" +
                          key + "' (" + side_label + ")";
        return false;
      }
      if (obs.effective_step.has_value() && *obs.effective_step > kMaxSafeStep) {
        preflight_error = "effective_step exceeds safe bound on '" + key + "' (" + side_label + ")";
        return false;
      }
    }
    return true;
  };
  if (!validate_trace_preflight("Baseline", baseline) ||
      !validate_trace_preflight("Candidate", candidate)) {
    out_report.verdict = TimingAuditVerdict::PreflightError;
    out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
    return false;
  }

  size_t next_fid = 1;
  auto push_finding = [&](const std::string& prefix,
                          const std::string& side,
                          const std::string& category,
                          const std::string& cmd_key,
                          const std::string& msg,
                          const std::string& loc) {
    TimingFinding f;
    f.finding_id = prefix + "-" + std::to_string(next_fid++);
    f.side = side;
    f.category = category;
    f.command_key = cmd_key;
    f.message = msg;
    f.raw_locator = loc;
    out_report.findings.push_back(std::move(f));
  };

  // 1. Check fixed clock / rule contract consistency across both sides.
  bool fixed_condition_violated = false;
  if (baseline.header.rule_version != candidate.header.rule_version) {
    fixed_condition_violated = true;
    push_finding("TIM-FIX", "Joint", "FixedConditionDivergence", "",
                 "Rule version diverged: Baseline='" + baseline.header.rule_version +
                     "' != Candidate='" + candidate.header.rule_version + "'",
                 "RunHeader.rule_version");
  }
  if (baseline.header.clock_id != candidate.header.clock_id ||
      baseline.header.physics_step_us != candidate.header.physics_step_us ||
      baseline.header.scan_period_steps != candidate.header.scan_period_steps ||
      baseline.header.expected_delay_steps != candidate.header.expected_delay_steps) {
    fixed_condition_violated = true;
    push_finding("TIM-FIX", "Joint", "FixedConditionDivergence", "",
                 "Clock/schedule contract diverged between Baseline and Candidate",
                 "RunHeader.clock_id");
  }

  // 2. Check external input & initial state comparability (suspend version attribution on mismatch,
  //    WITHOUT skipping single-side timing & energy verification!).
  bool input_mismatch = false;
  if (baseline.header.initial_state_id != candidate.header.initial_state_id) {
    input_mismatch = true;
    push_finding("TIM-INP", "Joint", "ExternalInputMismatch", "",
                 "Initial state diverged: Baseline='" + baseline.header.initial_state_id +
                     "' != Candidate='" + candidate.header.initial_state_id + "'",
                 "RunHeader.initial_state_id");
  }
  if (baseline.header.input_id != candidate.header.input_id ||
      baseline.header.input_sha256 != candidate.header.input_sha256 ||
      baseline.header.external_commands != candidate.header.external_commands) {
    input_mismatch = true;
    push_finding("TIM-INP", "Joint", "ExternalInputMismatch", "",
                 "External input sequence diverged (Baseline input_id='" + baseline.header.input_id +
                     "' vs Candidate input_id='" + candidate.header.input_id +
                     "'); suspending cross-version regression attribution while preserving single-side checks",
                 "RunHeader.external_commands");
  }
  out_report.inputs_comparable = !input_mismatch;

  // 3. Single-side completeness & discrete control timing check (independent per side).
  bool any_missing_evidence = false;
  bool any_timing_violation = false;

  const bool same_run_id_across_sides = (baseline.header.run_id == candidate.header.run_id);
  std::set<std::string> used_tracedesk_ids;

  auto audit_side_completeness_and_timing =
      [&](const std::string& side_label, const TimingTrace& tr, bool& side_all_ok) {
        side_all_ok = true;
        if (tr.has_truncated_tail) {
          any_missing_evidence = true;
          side_all_ok = false;
          push_finding("TIM-UNK", side_label, "MissingEvidenceUnknownSpan", "",
                       "Trace ended with a truncated/invalid tail line; trailing observations UNKNOWN",
                       tr.header.run_id + "#EOF");
        }
        if (!tr.has_cycle_end_marker || tr.cycle_end_aborted) {
          any_missing_evidence = true;
          side_all_ok = false;
          push_finding("TIM-UNK", side_label, "MissingEvidenceUnknownSpan", "",
                       tr.cycle_end_aborted
                           ? "CycleEndMarker reported Aborted; cycle completeness UNKNOWN"
                           : "Missing CycleEndMarker; cannot confirm complete actuator observation window",
                       tr.header.run_id + "#CycleEndMarker");
        }
        if (tr.observations.empty()) {
          any_missing_evidence = true;
          side_all_ok = false;
          push_finding("TIM-UNK", side_label, "MissingEvidenceUnknownSpan", "",
                       "Zero ControlCommandObservation records found",
                       tr.header.run_id + "#EMPTY");
        }

        const bool trace_complete =
            (!tr.has_truncated_tail && tr.has_cycle_end_marker && !tr.cycle_end_aborted);
        const std::string side_suffix =
            same_run_id_across_sides ? (side_label == "Baseline" ? "_b" : "_c") : std::string{};

        for (size_t obs_idx = 0; obs_idx < tr.observations.size(); ++obs_idx) {
          const auto& obs = tr.observations[obs_idx];
          const std::string key = obs.CanonicalCommandKey();
          const uint64_t expected_step = obs.issued_step + tr.header.expected_delay_steps;

          // Project into TraceDesk client domain.ts:decode()-compatible observation with global ID uniqueness!
          std::string obs_suffix = side_suffix;
          if (tr.observations.size() > 1) {
            obs_suffix += "_" + std::to_string(obs_idx + 1);
          }
          const std::string disambig_seed =
              side_label + "|" + tr.header.run_id + "|" + tr.header.loaded_artifact_sha256 + "|" +
              key + "|" + std::to_string(obs_idx);
          TraceDeskClientObservation td_obs;
          td_obs.id = allocate_unique_tracedesk_id(
              used_tracedesk_ids, tr.header.run_id, obs_suffix, disambig_seed);
          td_obs.loaded = tr.header.loaded_artifact_sha256;
          td_obs.rule = tr.header.rule_version;
          td_obs.input = tr.header.input_id;
          td_obs.clock = tr.header.clock_id;
          td_obs.command = key;
          td_obs.issued = obs.issued_step;
          td_obs.kind = obs.event_kind;
          td_obs.step = obs.effective_step;
          td_obs.complete = (obs.complete && trace_complete);
          out_report.tracedesk_observations.push_back(std::move(td_obs));

          if (!obs.effective_step.has_value() || !obs.complete) {
            any_missing_evidence = true;
            side_all_ok = false;
            push_finding("TIM-MISS", side_label, "MissingActuatorObservation", key,
                         "Command '" + key + "' issued at step " + std::to_string(obs.issued_step) +
                             " lacks complete actuator effective_step observation (expected step " +
                             std::to_string(expected_step) + "); marked UNKNOWN, never assumed compliant",
                         obs.raw_locator);
            continue;
          }

          if (*obs.effective_step != expected_step) {
            any_timing_violation = true;
            side_all_ok = false;
            const bool is_early = (*obs.effective_step < expected_step);
            const uint64_t mag =
                is_early ? (expected_step - *obs.effective_step) : (*obs.effective_step - expected_step);
            const std::string direction =
                is_early ? ("early by " + std::to_string(mag) + " step(s)")
                         : ("late by " + std::to_string(mag) + " step(s)");
            push_finding("TIM-VIOL", side_label, "TimingViolation", key,
                         "Rule '" + tr.header.rule_version + "' violated on '" + key +
                             "': issued at step " + std::to_string(obs.issued_step) +
                             ", expected effective step " + std::to_string(expected_step) +
                             ", actual effective step " + std::to_string(*obs.effective_step) +
                             " (" + direction + ")",
                         obs.raw_locator);
          }
        }
      };

  audit_side_completeness_and_timing("Baseline", baseline, out_report.baseline_timing_all_ok);
  audit_side_completeness_and_timing("Candidate", candidate, out_report.candidate_timing_all_ok);

  // 3.5 Cross-side presence & issued_step consistency (never mask an omitted command or shifted trigger!).
  std::map<std::string, TimingCommandObservation> b_by_cmd;
  std::map<std::string, TimingCommandObservation> c_by_cmd;
  std::set<std::string> all_cmd_keys;
  for (const auto& obs : baseline.observations) {
    b_by_cmd[obs.CanonicalCommandKey()] = obs;
    all_cmd_keys.insert(obs.CanonicalCommandKey());
  }
  for (const auto& obs : candidate.observations) {
    c_by_cmd[obs.CanonicalCommandKey()] = obs;
    all_cmd_keys.insert(obs.CanonicalCommandKey());
  }
  for (const auto& key : all_cmd_keys) {
    const auto bit = b_by_cmd.find(key);
    const auto cit = c_by_cmd.find(key);
    if (bit == b_by_cmd.end() || cit == c_by_cmd.end()) {
      any_missing_evidence = true;
      const bool missing_b = (bit == b_by_cmd.end());
      if (missing_b) {
        out_report.baseline_timing_all_ok = false;
      } else {
        out_report.candidate_timing_all_ok = false;
      }
      push_finding("TIM-MISS", missing_b ? "Baseline" : "Candidate", "MissingActuatorObservation", key,
                   "Command '" + key + "' present on " + (missing_b ? "Candidate" : "Baseline") +
                       " but omitted on " + (missing_b ? "Baseline" : "Candidate") +
                       "; missing side marked UNKNOWN",
                   missing_b ? cit->second.raw_locator : bit->second.raw_locator);
    } else if (bit->second.issued_step != cit->second.issued_step) {
      fixed_condition_violated = true;
      push_finding("TIM-FIX", "Joint", "FixedConditionDivergence", key,
                   "Command '" + key + "' issued_step diverged: Baseline=" +
                       std::to_string(bit->second.issued_step) + " != Candidate=" +
                       std::to_string(cit->second.issued_step),
                   cit->second.raw_locator);
    }
  }

  // 4. Cross-side discrete command alignment under declared matcher_key ("command" vs "command+step").
  if (audit_case.matcher_key == "command") {
    for (const auto& key : all_cmd_keys) {
      const auto bit = b_by_cmd.find(key);
      const auto cit = c_by_cmd.find(key);
      TimingCommandComparison cmp;
      cmp.command_key = key;
      if (bit != b_by_cmd.end()) {
        cmp.issued_step = bit->second.issued_step;
        cmp.expected_effective_step = bit->second.issued_step + baseline.header.expected_delay_steps;
        cmp.baseline_effective_step = bit->second.effective_step;
        cmp.baseline_timing_ok =
            (bit->second.complete && bit->second.effective_step.has_value() &&
             *bit->second.effective_step == cmp.expected_effective_step);
      }
      if (cit != c_by_cmd.end()) {
        if (bit == b_by_cmd.end()) {
          cmp.issued_step = cit->second.issued_step;
          cmp.expected_effective_step = cit->second.issued_step + candidate.header.expected_delay_steps;
        }
        cmp.candidate_effective_step = cit->second.effective_step;
        cmp.candidate_timing_ok =
            (cit->second.complete && cit->second.effective_step.has_value() &&
             *cit->second.effective_step ==
                 (cit->second.issued_step + candidate.header.expected_delay_steps));
      }

      if (bit == b_by_cmd.end() || cit == c_by_cmd.end() ||
          !cmp.baseline_effective_step.has_value() || !cmp.candidate_effective_step.has_value()) {
        cmp.match_status = "MissingObservation";
      } else if (*cmp.baseline_effective_step == *cmp.candidate_effective_step) {
        cmp.match_status = "Matched";
        cmp.step_delta_candidate_minus_baseline = 0;
      } else {
        cmp.match_status = "EffectiveStepShifted";
        cmp.step_delta_candidate_minus_baseline =
            safe_step_delta(*cmp.candidate_effective_step, *cmp.baseline_effective_step);
      }
      out_report.command_comparisons.push_back(std::move(cmp));
    }
  } else {
    // matcher_key == "command+step": pair on (command_key, optional<effective_step>) without sentinel collision.
    using CmdStepKey = std::pair<std::string, std::optional<uint64_t>>;
    auto make_cs_key = [](const TimingCommandObservation& obs) -> CmdStepKey {
      return {obs.CanonicalCommandKey(), obs.effective_step};
    };
    std::map<CmdStepKey, TimingCommandObservation> b_map;
    std::map<CmdStepKey, TimingCommandObservation> c_map;
    std::set<CmdStepKey> all_keys;
    for (const auto& obs : baseline.observations) {
      const auto k = make_cs_key(obs);
      b_map[k] = obs;
      all_keys.insert(k);
    }
    for (const auto& obs : candidate.observations) {
      const auto k = make_cs_key(obs);
      c_map[k] = obs;
      all_keys.insert(k);
    }
    bool saw_split_shift = false;
    for (const auto& k : all_keys) {
      const auto bit = b_map.find(k);
      const auto cit = c_map.find(k);
      TimingCommandComparison cmp;
      cmp.command_key = k.first;
      if (bit != b_map.end() && cit != c_map.end()) {
        cmp.issued_step = bit->second.issued_step;
        cmp.expected_effective_step = bit->second.issued_step + baseline.header.expected_delay_steps;
        cmp.baseline_effective_step = bit->second.effective_step;
        cmp.candidate_effective_step = cit->second.effective_step;
        cmp.match_status = cmp.baseline_effective_step.has_value() ? "Matched" : "MissingObservation";
        cmp.baseline_timing_ok =
            (bit->second.complete && cmp.baseline_effective_step.has_value() &&
             *cmp.baseline_effective_step == cmp.expected_effective_step);
        cmp.candidate_timing_ok =
            (cit->second.complete && cmp.candidate_effective_step.has_value() &&
             *cmp.candidate_effective_step ==
                 (cit->second.issued_step + candidate.header.expected_delay_steps));
      } else if (bit != b_map.end()) {
        saw_split_shift = true;
        cmp.issued_step = bit->second.issued_step;
        cmp.expected_effective_step = bit->second.issued_step + baseline.header.expected_delay_steps;
        cmp.baseline_effective_step = bit->second.effective_step;
        cmp.match_status = "UnmatchedExpectedUnderCommandPlusStep";
        cmp.baseline_timing_ok =
            (bit->second.complete && cmp.baseline_effective_step.has_value() &&
             *cmp.baseline_effective_step == cmp.expected_effective_step);
      } else {
        saw_split_shift = true;
        cmp.issued_step = cit->second.issued_step;
        cmp.expected_effective_step = cit->second.issued_step + candidate.header.expected_delay_steps;
        cmp.candidate_effective_step = cit->second.effective_step;
        cmp.match_status = "UnexpectedObservedUnderCommandPlusStep";
        cmp.candidate_timing_ok =
            (cit->second.complete && cmp.candidate_effective_step.has_value() &&
             *cmp.candidate_effective_step == cmp.expected_effective_step);
      }
      out_report.command_comparisons.push_back(std::move(cmp));
    }
    if (saw_split_shift) {
      push_finding("TIM-KEY", "Joint", "ComparatorKeySensitivity", "",
                   "matcher_key='command+step' splits a shifted effective step into unmatched/unexpected "
                   "pairs; use matcher_key='command' to pair identical command identity across step shifts",
                   "Case.matcher_key");
    }
  }

  // 5. Independent exact work-energy residual verification (r_E = W_drive - W_load - dE_mech).
  // NEVER mark missing energy samples as PASS, and NEVER skip evaluating one side when the other is missing.
  bool any_energy_violation = false;
  out_report.baseline_energy_observed = baseline.energy_sample.has_value();
  out_report.candidate_energy_observed = candidate.energy_sample.has_value();
  out_report.baseline_energy_ok = false;
  out_report.candidate_energy_ok = false;

  if (!baseline.energy_sample.has_value()) {
    any_missing_evidence = true;
    push_finding("TIM-UNK", "Baseline", "MissingEvidenceUnknownSpan", "",
                 "EnergyBalanceSample missing on Baseline; work-energy balance is NOT_OBSERVED (never assumed PASS)",
                 "EnergyBalanceSample");
  }
  if (!candidate.energy_sample.has_value()) {
    any_missing_evidence = true;
    push_finding("TIM-UNK", "Candidate", "MissingEvidenceUnknownSpan", "",
                 "EnergyBalanceSample missing on Candidate; work-energy balance is NOT_OBSERVED (never assumed PASS)",
                 "EnergyBalanceSample");
  }

  if (baseline.energy_sample.has_value() && candidate.energy_sample.has_value()) {
    const auto& be = *baseline.energy_sample;
    const auto& ce = *candidate.energy_sample;
    if (be.unit != ce.unit) {
      preflight_error = "PhysicalUnitMismatch on EnergyBalanceSample: Baseline '" +
                        be.unit + "' != Candidate '" + ce.unit + "'";
      out_report.verdict = TimingAuditVerdict::PreflightError;
      out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
      return false;
    }
    if (be.window_end_step != ce.window_end_step) {
      fixed_condition_violated = true;
      push_finding("TIM-FIX", "Joint", "FixedConditionDivergence", "",
                   "EnergyBalanceSample window_end_step diverged: Baseline=" +
                       std::to_string(be.window_end_step) + " != Candidate=" +
                       std::to_string(ce.window_end_step),
                   "EnergyBalanceSample.window_end_step");
    }
    auto check_frozen_energy_dec = [&](const char* field_name,
                                       const std::string& b_raw,
                                       const std::string& c_raw) -> bool {
      const auto cmp = ExactDecimal::DecimalCompare(b_raw, c_raw);
      if (!cmp.has_value()) {
        preflight_error = std::string("Invalid decimal in EnergyBalanceSample.") + field_name;
        return false;
      }
      if (*cmp != 0) {
        fixed_condition_violated = true;
        push_finding("TIM-FIX", "Joint", "FixedConditionDivergence", "",
                     std::string("EnergyBalanceSample.") + field_name +
                         " diverged between Baseline ('" + b_raw + "') and Candidate ('" + c_raw +
                         "'); energy budget/target must remain frozen across comparison",
                     std::string("EnergyBalanceSample.") + field_name);
      }
      return true;
    };
    if (!check_frozen_energy_dec("energy_residual_budget", be.energy_residual_budget, ce.energy_residual_budget) ||
        !check_frozen_energy_dec("load_work_target", be.load_work_target, ce.load_work_target) ||
        !check_frozen_energy_dec("load_work_tol", be.load_work_tol, ce.load_work_tol)) {
      out_report.verdict = TimingAuditVerdict::PreflightError;
      out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
      return false;
    }
  }

  auto eval_energy = [&](const std::string& side_label,
                         const EnergyBalanceSample& s,
                         bool& out_side_ok) -> bool {
    const auto wd = ExactDecimal::DecimalNormalize(s.drive_work);
    const auto wl = ExactDecimal::DecimalNormalize(s.load_work);
    const auto de = ExactDecimal::DecimalNormalize(s.delta_mech_energy);
    const auto wt = ExactDecimal::DecimalNormalize(s.load_work_target);
    const auto wtol = ExactDecimal::DecimalNormalize(s.load_work_tol);
    const auto rbud = ExactDecimal::DecimalNormalize(s.energy_residual_budget);
    if (!wd.has_value() || !wl.has_value() || !de.has_value() || !wt.has_value() ||
        !wtol.has_value() || !rbud.has_value() ||
        (!wtol->empty() && wtol->front() == '-') ||
        (!rbud->empty() && rbud->front() == '-')) {
      preflight_error = "Invalid decimal values in EnergyBalanceSample on " + side_label;
      return false;
    }

    // r_E = W_drive - W_load - dE_mech
    const auto w_minus_load = ExactDecimal::DecimalSubtract(*wd, *wl);
    const auto residual = w_minus_load.has_value()
                              ? ExactDecimal::DecimalSubtract(*w_minus_load, *de)
                              : std::nullopt;
    const auto abs_res = residual.has_value()
                             ? ExactDecimal::DecimalAbsDiff(*residual, "0")
                             : std::nullopt;
    const auto load_err = ExactDecimal::DecimalAbsDiff(*wl, *wt);
    if (!residual.has_value() || !abs_res.has_value() || !load_err.has_value()) {
      preflight_error = "Decimal arithmetic failed evaluating EnergyBalanceSample on " + side_label;
      return false;
    }
    const auto res_cmp = ExactDecimal::DecimalCompare(*abs_res, *rbud);
    const auto load_cmp = ExactDecimal::DecimalCompare(*load_err, *wtol);
    if (!res_cmp.has_value() || !load_cmp.has_value()) {
      preflight_error = "Decimal comparison failed evaluating EnergyBalanceSample on " + side_label;
      return false;
    }

    EnergyBalanceEvaluation ev;
    ev.side = side_label;
    ev.unit = s.unit;
    ev.drive_work = *wd;
    ev.load_work = *wl;
    ev.delta_mech_energy = *de;
    ev.computed_residual = *residual;
    ev.abs_residual = *abs_res;
    ev.residual_budget = *rbud;
    ev.residual_within_budget = (*res_cmp <= 0);
    ev.load_work_target = *wt;
    ev.load_work_abs_err = *load_err;
    ev.load_work_tol = *wtol;
    ev.load_work_within_tol = (*load_cmp <= 0);
    out_side_ok = (ev.residual_within_budget && ev.load_work_within_tol);

    if (!ev.residual_within_budget) {
      any_energy_violation = true;
      push_finding("TIM-ENG", side_label, "EnergyResidualExceeded", "",
                   "Work-energy residual |r_E|=" + ev.abs_residual + " " + s.unit +
                       " exceeds budget " + ev.residual_budget + " " + s.unit +
                       " (W_drive=" + *wd + ", W_load=" + *wl + ", dE_mech=" + *de + ")",
                   s.raw_locator);
    }
    if (!ev.load_work_within_tol) {
      any_energy_violation = true;
      push_finding("TIM-LOAD", side_label, "LoadWorkOutOfTolerance", "",
                   "Load work W_load=" + *wl + " " + s.unit + " deviates by " +
                       ev.load_work_abs_err + " " + s.unit + " from target " + *wt +
                       " ± " + *wtol + " " + s.unit,
                   s.raw_locator);
    }
    out_report.energy_evaluations.push_back(std::move(ev));
    return true;
  };

  if (baseline.energy_sample.has_value()) {
    if (!eval_energy("Baseline", *baseline.energy_sample, out_report.baseline_energy_ok)) {
      out_report.verdict = TimingAuditVerdict::PreflightError;
      out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
      return false;
    }
  }
  if (candidate.energy_sample.has_value()) {
    if (!eval_energy("Candidate", *candidate.energy_sample, out_report.candidate_energy_ok)) {
      out_report.verdict = TimingAuditVerdict::PreflightError;
      out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
      return false;
    }
  }

  // 6. Synthesize non-masking verdict strictly preserving comparability, completeness, timing & energy.
  if (input_mismatch) {
    out_report.verdict = TimingAuditVerdict::SuspendedInputMismatch;
    out_report.recommended_next_experiment =
        "外部激励或初态已变化，已暂停跨版本回归归因；单侧检出的时序违规与能量核对均已独立保留，"
        "请恢复同一冻结外部输入与初态后重跑对比。";
  } else if (fixed_condition_violated) {
    out_report.verdict = TimingAuditVerdict::FixedConditionViolated;
    out_report.recommended_next_experiment =
        "规则版本或时钟/扫描周期设置两侧不一致；请固定统一的时钟与延迟契约后重跑。";
  } else if (any_missing_evidence) {
    out_report.verdict = TimingAuditVerdict::IncompleteEvidence;
    out_report.recommended_next_experiment =
        "缺少执行器实际生效步号、周期结束标记或能量样本；请补采执行器侧原始观测，切勿将缺证当作通过。";
  } else if (any_timing_violation && any_energy_violation) {
    out_report.verdict = TimingAuditVerdict::TimingAndEnergyViolated;
    out_report.recommended_next_experiment =
        "同时检出控制时序违规与功/能守恒或负载做功偏离；请先修复命令缓冲/调度生效时序并复核求解步长与施力模型。";
  } else if (any_timing_violation) {
    out_report.verdict = TimingAuditVerdict::TimingViolated;
    out_report.recommended_next_experiment =
        "尽管终态相同或能量残差在预算内，离散生效步号已违反延迟规则；请排查命令缓冲与调度写入顺序，并保留缩减反例、原始闭环与相邻正常对照。";
  } else if (any_energy_violation) {
    out_report.verdict = TimingAuditVerdict::EnergyBalanceViolated;
    out_report.recommended_next_experiment =
        "离散控制时序满足约定，但功/能残差或负载做功超出预算；请复核实际施力、阻尼负载模型与物理步长收敛性。";
  } else {
    out_report.verdict = TimingAuditVerdict::CleanComparable;
    out_report.recommended_next_experiment =
        "离散控制生效步号与独立功/能残差均在约定预算内；可打包为 TraceDesk 证据包并导出 Genesis/runs.json 交人类工程师复核。";
  }

  out_report.exit_code = timing_verdict_exit_code(out_report.verdict);
  return true;
}

std::string ControlTimingAuditor::SerializeReportJson(const TimingAuditReport& report, int indent) {
  nlohmann::json cmp_arr = nlohmann::json::array();
  for (const auto& c : report.command_comparisons) {
    cmp_arr.push_back(nlohmann::json{
        {"command_key", c.command_key},
        {"issued_step", c.issued_step},
        {"expected_effective_step", c.expected_effective_step},
        {"baseline_effective_step",
         c.baseline_effective_step.has_value() ? nlohmann::json(*c.baseline_effective_step) : nlohmann::json(nullptr)},
        {"candidate_effective_step",
         c.candidate_effective_step.has_value() ? nlohmann::json(*c.candidate_effective_step) : nlohmann::json(nullptr)},
        {"match_status", c.match_status},
        {"step_delta_candidate_minus_baseline", c.step_delta_candidate_minus_baseline},
        {"baseline_timing_ok", c.baseline_timing_ok},
        {"candidate_timing_ok", c.candidate_timing_ok}});
  }

  nlohmann::json eng_arr = nlohmann::json::array();
  for (const auto& e : report.energy_evaluations) {
    eng_arr.push_back(nlohmann::json{
        {"side", e.side},
        {"unit", e.unit},
        {"drive_work", e.drive_work},
        {"load_work", e.load_work},
        {"delta_mech_energy", e.delta_mech_energy},
        {"computed_residual", e.computed_residual},
        {"abs_residual", e.abs_residual},
        {"residual_budget", e.residual_budget},
        {"residual_within_budget", e.residual_within_budget},
        {"load_work_target", e.load_work_target},
        {"load_work_abs_err", e.load_work_abs_err},
        {"load_work_tol", e.load_work_tol},
        {"load_work_within_tol", e.load_work_within_tol}});
  }

  nlohmann::json f_arr = nlohmann::json::array();
  for (const auto& f : report.findings) {
    f_arr.push_back(nlohmann::json{
        {"finding_id", f.finding_id},
        {"side", f.side},
        {"category", f.category},
        {"command_key", f.command_key},
        {"message", f.message},
        {"raw_locator", f.raw_locator}});
  }

  nlohmann::json obs_arr = nlohmann::json::array();
  for (const auto& o : report.tracedesk_observations) {
    obs_arr.push_back(nlohmann::json{
        {"id", o.id},
        {"loaded", o.loaded},
        {"rule", o.rule},
        {"input", o.input},
        {"clock", o.clock},
        {"command", o.command},
        {"issued", o.issued},
        {"kind", o.kind},
        {"step", o.step.has_value() ? nlohmann::json(*o.step) : nlohmann::json(nullptr)},
        {"complete", o.complete}});
  }

  const nlohmann::json j{
      {"schema_version", report.schema_version},
      {"case_id", report.case_id},
      {"case_sha256", report.case_sha256},
      {"description", report.description},
      {"matcher_key", report.matcher_key},
      {"effective_qualification_level", std::string(to_string(report.effective_qualification_level))},
      {"verdict", std::string(to_string(report.verdict))},
      {"exit_code", report.exit_code},
      {"baseline_build_id", report.baseline_build_id},
      {"candidate_build_id", report.candidate_build_id},
      {"baseline_trace_sha256", report.baseline_trace_sha256},
      {"candidate_trace_sha256", report.candidate_trace_sha256},
      {"input_sha256", report.input_sha256},
      {"terminal_states_identical", report.terminal_states_identical},
      {"baseline_terminal_state", report.baseline_terminal_state},
      {"candidate_terminal_state", report.candidate_terminal_state},
      {"inputs_comparable", report.inputs_comparable},
      {"baseline_timing_all_ok", report.baseline_timing_all_ok},
      {"candidate_timing_all_ok", report.candidate_timing_all_ok},
      {"baseline_energy_observed", report.baseline_energy_observed},
      {"candidate_energy_observed", report.candidate_energy_observed},
      {"baseline_energy_ok", report.baseline_energy_ok},
      {"candidate_energy_ok", report.candidate_energy_ok},
      {"command_comparisons", std::move(cmp_arr)},
      {"energy_evaluations", std::move(eng_arr)},
      {"findings", std::move(f_arr)},
      {"tracedesk_observations", std::move(obs_arr)},
      {"authority_boundary_note", report.authority_boundary_note},
      {"recommended_next_experiment", report.recommended_next_experiment}};
  return j.dump(indent) + "\n";
}

std::string ControlTimingAuditor::RenderReportMarkdown(const TimingAuditReport& report) {
  std::ostringstream md;
  md << "# ReplayDelta 多速率控制时序与功/能独立审计报告 (`" << report.case_id << "`)\n\n";
  md << "> **独立核算边界**：" << report.authority_boundary_note << "\n\n";
  md << "## 1. 结论摘要\n\n";
  md << "| 项目 | 结果 |\n| --- | --- |\n";
  md << "| `verdict` | `" << to_string(report.verdict) << "` |\n";
  md << "| `exit_code` | `" << report.exit_code << "` |\n";
  md << "| `matcher_key` | `" << report.matcher_key << "` |\n";
  md << "| 外部输入可比 (`inputs_comparable`) | `" << (report.inputs_comparable ? "true" : "false") << "` |\n";
  md << "| 终态一致 (`terminal_states_identical`) | `" << (report.terminal_states_identical ? "true" : "false")
     << "` (`" << report.baseline_terminal_state << "` vs `" << report.candidate_terminal_state << "`) |\n";
  md << "| 离散时序合格 (Baseline / Candidate) | `" << (report.baseline_timing_all_ok ? "PASS" : "FAIL")
     << "` / `" << (report.candidate_timing_all_ok ? "PASS" : "FAIL") << "` |\n";
  auto energy_label = [](bool observed, bool ok) -> const char* {
    if (!observed) return "NOT_OBSERVED";
    return ok ? "PASS" : "FAIL";
  };
  md << "| 功/能残差合格 (Baseline / Candidate) | `"
     << energy_label(report.baseline_energy_observed, report.baseline_energy_ok)
     << "` / `"
     << energy_label(report.candidate_energy_observed, report.candidate_energy_ok) << "` |\n";
  md << "| 下一步建议 | " << report.recommended_next_experiment << " |\n\n";

  if (!report.command_comparisons.empty()) {
    md << "## 2. 离散控制生效步号对齐\n\n";
    md << "| 命令键 | 发令步 | 预期生效步 | Baseline 生效步 | Candidate 生效步 | 匹配状态 |\n";
    md << "| --- | ---: | ---: | ---: | ---: | --- |\n";
    for (const auto& c : report.command_comparisons) {
      md << "| `" << c.command_key << "` | " << c.issued_step << " | " << c.expected_effective_step
         << " | " << (c.baseline_effective_step.has_value() ? std::to_string(*c.baseline_effective_step) : "null")
         << " | " << (c.candidate_effective_step.has_value() ? std::to_string(*c.candidate_effective_step) : "null")
         << " | `" << c.match_status << "` |\n";
    }
    md << "\n";
  }

  if (!report.energy_evaluations.empty()) {
    md << "## 3. 独立功/能残差核算 ($r_E = W_d - W_L - \\Delta E$)\n\n";
    md << "| 侧 | 单位 | $W_{\\text{drive}}$ | $W_{\\text{load}}$ | $\\Delta E_{\\text{mech}}$ | $r_E$ | 预算 | 负载目标误差 | 结果 |\n";
    md << "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |\n";
    for (const auto& e : report.energy_evaluations) {
      md << "| " << e.side << " | `" << e.unit << "` | " << e.drive_work << " | " << e.load_work
         << " | " << e.delta_mech_energy << " | " << e.computed_residual << " | ±" << e.residual_budget
         << " | " << e.load_work_abs_err << " (≤" << e.load_work_tol << ") | "
         << ((e.residual_within_budget && e.load_work_within_tol) ? "PASS" : "FAIL") << " |\n";
    }
    md << "\n";
  }

  md << "## 4. 发现明细\n\n";
  if (report.findings.empty()) {
    md << "无异常发现。\n";
  } else {
    for (const auto& f : report.findings) {
      md << "- **`" << f.finding_id << "`** (`" << f.side << "` / `" << f.category << "`): "
         << f.message << " | `raw_locator`: `" << f.raw_locator << "`\n";
    }
  }
  return md.str();
}

} // namespace replaydelta::adapters::genesis

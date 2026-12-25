#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace replaydelta::adapters::genesis {
namespace {

using ScopeKey = std::tuple<std::string, std::string, uint64_t>;
using Causal4DKey = std::tuple<std::string, std::string, uint64_t, uint64_t>;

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

std::string format_causal_key(const GenesisCausalKey& k) {
  return "(" + k.session_id + ", " + k.run_id + ", rev=" + std::to_string(k.revision) +
         ", gen=" + std::to_string(k.generation) + ")";
}

ScopeKey make_scope_key(const GenesisCausalKey& k) {
  return ScopeKey{k.session_id, k.run_id, k.revision};
}

Causal4DKey make_4d_key(const GenesisCausalKey& k) {
  return Causal4DKey{k.session_id, k.run_id, k.revision, k.generation};
}

struct SideStepSnapshot {
  uint64_t step_pos{0};
  std::optional<uint64_t> time_us;
  std::map<std::string, GenesisTraceEvent> metrics;
  std::string locator;
};

struct SideAuditOutcome {
  size_t late_discarded_count{0};
  size_t stale_writeback_violations{0};
  size_t missing_evidence_count{0};
  std::map<std::string, GenesisTraceEvent> final_metrics; // metric_name -> latest sample
  std::map<uint64_t, SideStepSnapshot> step_snapshots;
  std::vector<GenesisTraceEvent> all_metric_events; // every PhysicsMetricSample in arrival order
  std::vector<std::string> duplicate_step_metric_errors;
  std::vector<GenesisFinding> findings;
};

SideAuditOutcome audit_single_side_trace(const std::string& side_label,
                                         const GenesisTrace& trace) {
  SideAuditOutcome out;
  size_t next_id = 1;
  auto make_id = [&](std::string_view prefix) {
    std::ostringstream oss;
    oss << prefix << "-" << (side_label == "Baseline" ? "B" : "C") << "-" << next_id++;
    return oss.str();
  };

  if (trace.has_truncated_tail) {
    ++out.missing_evidence_count;
    GenesisFinding f;
    f.finding_id = make_id("GEN-UNK");
    f.side = side_label;
    f.category = "MissingEvidenceUnknownSpan";
    f.message = "Genesis trace JSONL ended with a truncated/invalid tail line; trailing interval marked UNKNOWN";
    f.raw_locator = trace.header.run_label + "#EOF";
    out.findings.push_back(std::move(f));
  } else if (trace.events.empty()) {
    ++out.missing_evidence_count;
    GenesisFinding f;
    f.finding_id = make_id("GEN-UNK");
    f.side = side_label;
    f.category = "MissingEvidenceUnknownSpan";
    f.message = "Genesis trace contains zero TraceEvent records; execution completeness UNKNOWN";
    f.raw_locator = trace.header.run_label + "#EMPTY";
    out.findings.push_back(std::move(f));
  }

  std::map<ScopeKey, uint64_t> active_generation_by_scope;
  std::set<Causal4DKey> cancelled_4d_keys;
  std::set<uint64_t> seen_steps;
  std::set<uint64_t> completed_steps;
  std::set<uint64_t> non_completed_marked_steps;
  std::map<uint64_t, std::string> step_locator;

  for (const auto& ev : trace.events) {
    seen_steps.insert(ev.step_pos);
    if (step_locator.find(ev.step_pos) == step_locator.end()) {
      step_locator[ev.step_pos] = ev.raw_locator;
    }

    const ScopeKey scope = make_scope_key(ev.causal_key);
    const Causal4DKey key4 = make_4d_key(ev.causal_key);

    if (ev.event_kind == GenesisEventKind::ControlCommandIssued) {
      auto& cur = active_generation_by_scope[scope];
      if (ev.causal_key.generation > cur) {
        cur = ev.causal_key.generation;
      }
    } else if (ev.event_kind == GenesisEventKind::ControlCommandCancelled) {
      cancelled_4d_keys.insert(key4);
    } else if (ev.event_kind == GenesisEventKind::AsyncEvalResult) {
      const bool is_cancelled = (cancelled_4d_keys.count(key4) > 0);
      const auto it = active_generation_by_scope.find(scope);
      const bool is_older_gen =
          (it != active_generation_by_scope.end() && ev.causal_key.generation < it->second);
      if (is_cancelled || is_older_gen) {
        if (ev.discarded) {
          ++out.late_discarded_count;
          GenesisFinding f;
          f.finding_id = make_id("GEN-INFO");
          f.side = side_label;
          f.category = "LateDiscardedAfterCancel";
          f.causal_key = ev.causal_key;
          f.step_pos = ev.step_pos;
          f.message = "Late async evaluation result for cancelled/superseded key " +
                      format_causal_key(ev.causal_key) + " cleanly discarded without mutating state";
          f.raw_locator = ev.raw_locator;
          out.findings.push_back(std::move(f));
        } else {
          ++out.missing_evidence_count;
          GenesisFinding f;
          f.finding_id = make_id("GEN-UNK");
          f.side = side_label;
          f.category = "MissingEvidenceUnknownSpan";
          f.causal_key = ev.causal_key;
          f.step_pos = ev.step_pos;
          f.message = "Late AsyncEvalResult for cancelled/superseded key " +
                      format_causal_key(ev.causal_key) +
                      " recorded discarded=false without explicit discard confirmation; disposition UNKNOWN";
          f.raw_locator = ev.raw_locator;
          out.findings.push_back(std::move(f));
        }
      }
    } else if (ev.event_kind == GenesisEventKind::StateWriteback) {
      const bool is_cancelled = (cancelled_4d_keys.count(key4) > 0);
      const auto it = active_generation_by_scope.find(scope);
      const bool is_older_gen =
          (it != active_generation_by_scope.end() && ev.causal_key.generation < it->second);
      if (is_cancelled || is_older_gen) {
        ++out.stale_writeback_violations;
        GenesisFinding f;
        f.finding_id = make_id("GEN-VIOL");
        f.side = side_label;
        f.category = "StaleGenerationWritebackViolation";
        f.causal_key = ev.causal_key;
        f.step_pos = ev.step_pos;
        f.message = "Stale/cancelled generation " + format_causal_key(ev.causal_key) +
                    " illegally mutated active state via StateWriteback" +
                    (is_older_gen ? (" (active_generation=" + std::to_string(it->second) + ")") : " (cancelled)");
        f.raw_locator = ev.raw_locator;
        out.findings.push_back(std::move(f));
      }
    } else if (ev.event_kind == GenesisEventKind::PhysicsMetricSample) {
      if (!ev.metric_name.empty()) {
        out.all_metric_events.push_back(ev);
        auto& snap = out.step_snapshots[ev.step_pos];
        snap.step_pos = ev.step_pos;
        if (ev.time_us.has_value()) {
          snap.time_us = ev.time_us;
        }
        if (snap.locator.empty()) {
          snap.locator = ev.raw_locator;
        }
        if (snap.metrics.find(ev.metric_name) != snap.metrics.end()) {
          out.duplicate_step_metric_errors.push_back(
              "DuplicateMetricSampleConflict: metric '" + ev.metric_name + "' emitted more than once "
              "at step_pos=" + std::to_string(ev.step_pos) + " on " + side_label);
        }
        snap.metrics[ev.metric_name] = ev;
        if (!ev.target_value.empty() || !ev.tolerance_abs.empty()) {
          out.final_metrics[ev.metric_name] = ev;
        }
      }
    } else if (ev.event_kind == GenesisEventKind::StepEndMarker) {
      if (ev.end_status == GenesisEndStatus::Completed) {
        completed_steps.insert(ev.step_pos);
      } else {
        non_completed_marked_steps.insert(ev.step_pos);
        ++out.missing_evidence_count;
        GenesisFinding f;
        f.finding_id = make_id("GEN-UNK");
        f.side = side_label;
        f.category = "MissingEvidenceUnknownSpan";
        f.causal_key = ev.causal_key;
        f.step_pos = ev.step_pos;
        f.message = "Step " + std::to_string(ev.step_pos) + " ended with non-completed status '" +
                    std::string(to_string(ev.end_status)) + "'; interval marked UNKNOWN";
        f.raw_locator = ev.raw_locator;
        out.findings.push_back(std::move(f));
      }
    }
  }

  for (uint64_t step : seen_steps) {
    if (completed_steps.count(step) == 0 && non_completed_marked_steps.count(step) == 0) {
      ++out.missing_evidence_count;
      GenesisFinding f;
      f.finding_id = make_id("GEN-UNK");
      f.side = side_label;
      f.category = "MissingEvidenceUnknownSpan";
      f.step_pos = step;
      f.message = "Missing StepEndMarker(Completed) for step_pos=" + std::to_string(step) +
                  "; interval marked UNKNOWN (never assumed within tolerance or zero error)";
      f.raw_locator = step_locator[step];
      out.findings.push_back(std::move(f));
    }
  }

  return out;
}

QualificationLevel min_qualification(QualificationLevel a, QualificationLevel b) {
  return static_cast<int>(a) <= static_cast<int>(b) ? a : b;
}

} // namespace

std::string_view to_string(QualificationLevel v) {
  switch (v) {
    case QualificationLevel::LevelA_ReadOnlyTraceAudit: return "LevelA_ReadOnlyTraceAudit";
    case QualificationLevel::LevelB_FullInitialRerun: return "LevelB_FullInitialRerun";
    case QualificationLevel::LevelC_CheckpointResume: return "LevelC_CheckpointResume";
  }
  return "Unknown";
}

std::string_view to_string(GenesisEventKind v) {
  switch (v) {
    case GenesisEventKind::ControlCommandIssued: return "ControlCommandIssued";
    case GenesisEventKind::ControlCommandCancelled: return "ControlCommandCancelled";
    case GenesisEventKind::AsyncEvalResult: return "AsyncEvalResult";
    case GenesisEventKind::StateWriteback: return "StateWriteback";
    case GenesisEventKind::PhysicsMetricSample: return "PhysicsMetricSample";
    case GenesisEventKind::StepEndMarker: return "StepEndMarker";
  }
  return "Unknown";
}

std::string_view to_string(GenesisEndStatus v) {
  switch (v) {
    case GenesisEndStatus::Completed: return "Completed";
    case GenesisEndStatus::Aborted: return "Aborted";
    case GenesisEndStatus::MissingEndMarker: return "MissingEndMarker";
  }
  return "Unknown";
}

std::string_view to_string(GenesisAuditVerdict v) {
  switch (v) {
    case GenesisAuditVerdict::CleanComparable: return "CleanComparable";
    case GenesisAuditVerdict::TrajectoryDiverged: return "TrajectoryDiverged";
    case GenesisAuditVerdict::StaleWritebackViolated: return "StaleWritebackViolated";
    case GenesisAuditVerdict::PhysicsToleranceExceeded: return "PhysicsToleranceExceeded";
    case GenesisAuditVerdict::IncompleteEvidence: return "IncompleteEvidence";
    case GenesisAuditVerdict::MultipleDeclaredVariablesChanged: return "MultipleDeclaredVariablesChanged";
    case GenesisAuditVerdict::FixedConditionViolated: return "FixedConditionViolated";
    case GenesisAuditVerdict::PreflightError: return "PreflightError";
  }
  return "Unknown";
}

std::optional<QualificationLevel> parse_qualification_level(std::string_view s) {
  if (s == "LevelA" || s == "LevelA_ReadOnlyTraceAudit") return QualificationLevel::LevelA_ReadOnlyTraceAudit;
  if (s == "LevelB" || s == "LevelB_FullInitialRerun") return QualificationLevel::LevelB_FullInitialRerun;
  if (s == "LevelC" || s == "LevelC_CheckpointResume") return QualificationLevel::LevelC_CheckpointResume;
  return std::nullopt;
}

std::optional<GenesisEventKind> parse_genesis_event_kind(std::string_view s) {
  if (s == "ControlCommandIssued") return GenesisEventKind::ControlCommandIssued;
  if (s == "ControlCommandCancelled") return GenesisEventKind::ControlCommandCancelled;
  if (s == "AsyncEvalResult") return GenesisEventKind::AsyncEvalResult;
  if (s == "StateWriteback") return GenesisEventKind::StateWriteback;
  if (s == "PhysicsMetricSample") return GenesisEventKind::PhysicsMetricSample;
  if (s == "StepEndMarker") return GenesisEventKind::StepEndMarker;
  return std::nullopt;
}

std::optional<GenesisEndStatus> parse_genesis_end_status(std::string_view s) {
  if (s == "Completed") return GenesisEndStatus::Completed;
  if (s == "Aborted") return GenesisEndStatus::Aborted;
  if (s == "MissingEndMarker") return GenesisEndStatus::MissingEndMarker;
  return std::nullopt;
}

int genesis_verdict_exit_code(GenesisAuditVerdict v) {
  switch (v) {
    case GenesisAuditVerdict::CleanComparable: return 0;
    case GenesisAuditVerdict::PreflightError: return 2;
    case GenesisAuditVerdict::TrajectoryDiverged: return 10;
    case GenesisAuditVerdict::IncompleteEvidence: return 12;
    case GenesisAuditVerdict::StaleWritebackViolated: return 14;
    case GenesisAuditVerdict::PhysicsToleranceExceeded: return 14;
    case GenesisAuditVerdict::MultipleDeclaredVariablesChanged: return 16;
    case GenesisAuditVerdict::FixedConditionViolated: return 16;
  }
  return 2;
}

bool GenesisTraceAuditor::LoadCase(const std::filesystem::path& case_json_path,
                                   GenesisAuditCase& out_case,
                                   std::string& error) {
  std::ifstream ifs(case_json_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open Genesis audit case: " + replaydelta::core::PathToUtf8(case_json_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  const std::string raw = ss.str();

  nlohmann::json j;
  try {
    j = nlohmann::json::parse(raw);
    if (!j.is_object()) {
      error = "Genesis case JSON must be an object";
      return false;
    }
    out_case = GenesisAuditCase{};
    out_case.schema_version = j.at("schema_version").get<std::string>();
    if (out_case.schema_version != kGenesisCaseSchemaVersion) {
      error = "Unsupported Genesis case schema_version: " + out_case.schema_version;
      return false;
    }
    out_case.case_id = j.at("case_id").get<std::string>();
    out_case.description = j.value("description", std::string{});
    const auto ql = parse_qualification_level(
        j.value("required_qualification_level", std::string("LevelA_ReadOnlyTraceAudit")));
    if (!ql.has_value()) {
      error = "Invalid required_qualification_level in Genesis case";
      return false;
    }
    out_case.required_qualification_level = *ql;
    out_case.baseline_trace_path = j.at("baseline_trace_path").get<std::string>();
    out_case.candidate_trace_path = j.at("candidate_trace_path").get<std::string>();
    if (j.contains("pinned_parameters")) {
      out_case.pinned_parameters = j.at("pinned_parameters").get<std::vector<std::string>>();
    }
    out_case.expected_varied_parameter = j.value("expected_varied_parameter", std::string{});
  } catch (const std::exception& ex) {
    error = std::string("Malformed Genesis case JSON: ") + ex.what();
    return false;
  }

  out_case.case_sha256 = replaydelta::core::sha256_hex(raw);
  const auto base_dir = case_json_path.parent_path();
  out_case.resolved_baseline_path = base_dir / replaydelta::core::PathFromUtf8(out_case.baseline_trace_path);
  out_case.resolved_candidate_path = base_dir / replaydelta::core::PathFromUtf8(out_case.candidate_trace_path);
  return true;
}

bool GenesisTraceAuditor::LoadTraceJsonl(const std::filesystem::path& trace_path,
                                         GenesisTrace& out_trace,
                                         std::string& error) {
  std::ifstream ifs(trace_path, std::ios::binary);
  if (!ifs.is_open()) {
    error = "Failed to open Genesis trace JSONL: " + replaydelta::core::PathToUtf8(trace_path);
    return false;
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  const std::string content = ss.str();

  out_trace = GenesisTrace{};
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
          error = "Truncated Genesis trace without RunHeader at line " + std::to_string(line_no) +
                  ": " + ex.what();
          return false;
        }
        // Truncated/corrupt tail line is preserved as MissingEvidenceUnknownSpan instead of silent drop.
        out_trace.has_truncated_tail = true;
        break;
      }
      error = "Corrupted JSON line in middle of Genesis trace at line " + std::to_string(line_no) +
              ": " + ex.what();
      return false;
    }

    if (!j.is_object() || !j.contains("record_type") || !j["record_type"].is_string()) {
      error = "Genesis trace line " + std::to_string(line_no) + " missing string record_type";
      return false;
    }

    const std::string rtype = j["record_type"].get<std::string>();
    try {
      if (rtype == "RunHeader") {
        if (got_header) {
          error = "Duplicate RunHeader at Genesis trace line " + std::to_string(line_no);
          return false;
        }
        out_trace.header.schema_version = j.at("schema_version").get<std::string>();
        if (out_trace.header.schema_version != kGenesisTraceSchemaVersion) {
          error = "Unsupported Genesis trace schema_version: " + out_trace.header.schema_version;
          return false;
        }
        const auto ql = parse_qualification_level(j.at("qualification_level").get<std::string>());
        if (!ql.has_value()) {
          error = "Invalid qualification_level in Genesis RunHeader";
          return false;
        }
        out_trace.header.qualification_level = *ql;
        out_trace.header.run_label = j.at("run_label").get<std::string>();
        out_trace.header.build_id = j.at("build_id").get<std::string>();
        out_trace.header.initial_state_id = j.value("initial_state_id", std::string{});
        out_trace.header.drive_profile = j.value("drive_profile", std::string{});
        out_trace.header.solver_settings = j.value("solver_settings", std::string{});
        out_trace.header.checkpoint_ref = j.value("checkpoint_ref", std::string{});
        if (j.contains("checkpoint_time_us") && !j["checkpoint_time_us"].is_null()) {
          uint64_t cp_us = 0;
          if (!require_strict_uint64(j, "checkpoint_time_us", cp_us, error)) {
            error += " at line " + std::to_string(line_no);
            return false;
          }
          out_trace.header.checkpoint_time_us = cp_us;
        }
        out_trace.header.synthetic_checkpoint_slice =
            j.value("synthetic_checkpoint_slice", false);
        if (j.contains("declared_parameters") && j["declared_parameters"].is_object()) {
          for (const auto& [pname, qj] : j["declared_parameters"].items()) {
            GenesisMeasuredQuantity mq;
            mq.value = qj.at("value").get<std::string>();
            mq.unit = qj.at("unit").get<std::string>();
            if (!ExactDecimal::DecimalNormalize(mq.value).has_value()) {
              error = "Non-decimal value for Genesis parameter '" + pname + "': " + mq.value;
              return false;
            }
            out_trace.header.declared_parameters.emplace(pname, std::move(mq));
          }
        }
        got_header = true;
      } else if (rtype == "TraceEvent") {
        GenesisTraceEvent ev;
        if (!require_strict_uint64(j, "step_pos", ev.step_pos, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }
        if (j.contains("time_us") && !j["time_us"].is_null()) {
          uint64_t t_us = 0;
          if (!require_strict_uint64(j, "time_us", t_us, error)) {
            error += " at line " + std::to_string(line_no);
            return false;
          }
          ev.time_us = t_us;
        }
        const auto& ck = j.at("causal_key");
        ev.causal_key.session_id = ck.at("session_id").get<std::string>();
        ev.causal_key.run_id = ck.at("run_id").get<std::string>();
        if (!require_strict_uint64(ck, "revision", ev.causal_key.revision, error) ||
            !require_strict_uint64(ck, "generation", ev.causal_key.generation, error)) {
          error += " at line " + std::to_string(line_no);
          return false;
        }

        const auto ek = parse_genesis_event_kind(j.at("event_kind").get<std::string>());
        if (!ek.has_value()) {
          error = "Invalid Genesis event_kind at line " + std::to_string(line_no);
          return false;
        }
        ev.event_kind = *ek;
        ev.metric_name = j.value("metric_name", std::string{});
        ev.metric_value = j.value("metric_value", std::string{});
        ev.metric_unit = j.value("metric_unit", std::string{});
        ev.target_value = j.value("target_value", std::string{});
        ev.tolerance_abs = j.value("tolerance_abs", std::string{});
        ev.discarded = j.value("discarded", false);
        if (j.contains("end_status")) {
          const auto es = parse_genesis_end_status(j.at("end_status").get<std::string>());
          if (!es.has_value()) {
            error = "Invalid end_status at line " + std::to_string(line_no);
            return false;
          }
          ev.end_status = *es;
        }
        ev.detail = j.value("detail", std::string{});
        ev.raw_locator = j.value(
            "raw_locator",
            fname + "#line=" + std::to_string(line_no) + ",step=" + std::to_string(ev.step_pos));
        out_trace.events.push_back(std::move(ev));
      } else {
        error = "Unknown Genesis trace record_type: " + rtype;
        return false;
      }
    } catch (const std::exception& ex) {
      error = "Malformed Genesis trace line " + std::to_string(line_no) + ": " + ex.what();
      return false;
    }
  }

  if (!got_header) {
    error = "Genesis trace missing RunHeader: " + replaydelta::core::PathToUtf8(trace_path);
    return false;
  }
  return true;
}

bool GenesisTraceAuditor::AuditJointControlExperiment(const GenesisAuditCase& audit_case,
                                                      const GenesisTrace& baseline,
                                                      const GenesisTrace& candidate,
                                                      GenesisAuditReport& out_report,
                                                      std::string& preflight_error) {
  out_report = GenesisAuditReport{};
  out_report.case_id = audit_case.case_id;
  out_report.case_sha256 = audit_case.case_sha256;
  out_report.description = audit_case.description;
  out_report.baseline_build_id = baseline.header.build_id;
  out_report.candidate_build_id = candidate.header.build_id;
  out_report.baseline_trace_sha256 = baseline.trace_sha256;
  out_report.candidate_trace_sha256 = candidate.trace_sha256;
  out_report.pinned_parameters = audit_case.pinned_parameters;
  out_report.expected_varied_parameter = audit_case.expected_varied_parameter;

  // Effective qualification level NEVER exceeds the lower of the two runs (strict separation!).
  out_report.effective_qualification_level = min_qualification(
      baseline.header.qualification_level, candidate.header.qualification_level);
  out_report.synthetic_checkpoint_slice =
      (baseline.header.synthetic_checkpoint_slice || candidate.header.synthetic_checkpoint_slice);

  out_report.authority_boundary_note =
      "三方权责与资质边界声明：本报告有效验证资质为 " +
      std::string(to_string(out_report.effective_qualification_level)) +
      (out_report.synthetic_checkpoint_slice
           ? "（注意：本报告源自 t=0 轨迹的合成断点切片演示，非原生断点续跑证据，禁止打包为正式 LevelC 证据包）"
           : "（只读轨迹审计绝不自动升格为完整重跑或断点续跑保证）") +
      "；物理模型、单位与容差定义及物理达标签署权严格归属 Genesis，"
      "ReplayDelta 仅核对条件冻结、四维因果顺序、缺证区间与声明容差下的精确数值差。";

  // 1. Check QualificationLevel requirement and credentials strictly (no silent downgrade/upgrade).
  if (static_cast<int>(out_report.effective_qualification_level) <
      static_cast<int>(audit_case.required_qualification_level)) {
    preflight_error = "QualificationLevelInsufficient: case requires " +
                      std::string(to_string(audit_case.required_qualification_level)) +
                      ", but traces only provide " +
                      std::string(to_string(out_report.effective_qualification_level));
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }

  auto validate_level_credentials = [&](std::string_view side_name,
                                        const GenesisRunHeader& hdr,
                                        std::string& err_out) -> bool {
    if (hdr.qualification_level == QualificationLevel::LevelB_FullInitialRerun ||
        hdr.qualification_level == QualificationLevel::LevelC_CheckpointResume) {
      if (hdr.initial_state_id.empty() || hdr.drive_profile.empty() ||
          hdr.solver_settings.empty()) {
        err_out = "QualificationCredentialMissing: " + std::string(side_name) + " claims " +
                  std::string(to_string(hdr.qualification_level)) +
                  " without non-empty initial_state_id, drive_profile, and solver_settings "
                  "(silent qualification upgrade is forbidden)";
        return false;
      }
    }
    if (hdr.qualification_level == QualificationLevel::LevelC_CheckpointResume &&
        hdr.checkpoint_ref.empty()) {
      err_out = "QualificationCredentialMissing: " + std::string(side_name) +
                " claims LevelC_CheckpointResume without non-empty checkpoint_ref "
                "(silent qualification upgrade is forbidden)";
      return false;
    }
    return true;
  };
  if (!validate_level_credentials("Baseline", baseline.header, preflight_error) ||
      !validate_level_credentials("Candidate", candidate.header, preflight_error)) {
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }

  // 2. Discrete 4D trace audit on both sides independently.
  const SideAuditOutcome b_side = audit_single_side_trace("Baseline", baseline);
  const SideAuditOutcome c_side = audit_single_side_trace("Candidate", candidate);
  out_report.baseline_late_discarded_count = b_side.late_discarded_count;
  out_report.candidate_late_discarded_count = c_side.late_discarded_count;
  out_report.findings.insert(out_report.findings.end(), b_side.findings.begin(), b_side.findings.end());
  out_report.findings.insert(out_report.findings.end(), c_side.findings.begin(), c_side.findings.end());

  // 2.5 Check RunHeader fixed execution conditions (initial_state_id / drive_profile / solver_settings / checkpoint_ref).
  size_t header_missing_count = 0;
  size_t fixed_condition_violation_count = 0;
  auto check_header_condition = [&](std::string_view field_name,
                                    const std::string& b_val,
                                    const std::string& c_val) {
    if (b_val.empty() && c_val.empty()) {
      return;
    }
    if (b_val.empty() || c_val.empty()) {
      ++header_missing_count;
      GenesisFinding f;
      f.finding_id = "GEN-UNK-HDR-" + std::to_string(header_missing_count);
      f.side = "Joint";
      f.category = "MissingEvidenceUnknownSpan";
      f.message = "Fixed RunHeader field '" + std::string(field_name) + "' missing on " +
                  (b_val.empty() ? "Baseline" : "Candidate") + " trace; cannot verify identical execution condition";
      f.raw_locator = "RunHeader." + std::string(field_name);
      out_report.findings.push_back(std::move(f));
    } else if (b_val != c_val) {
      ++fixed_condition_violation_count;
      GenesisFinding f;
      f.finding_id = "GEN-FIX-" + std::to_string(fixed_condition_violation_count);
      f.side = "Joint";
      f.category = "FixedConditionDivergence";
      f.message = "Fixed RunHeader condition '" + std::string(field_name) + "' diverged: Baseline='" +
                  b_val + "' != Candidate='" + c_val + "'";
      f.raw_locator = "RunHeader." + std::string(field_name);
      out_report.findings.push_back(std::move(f));
    }
  };
  check_header_condition("initial_state_id", baseline.header.initial_state_id, candidate.header.initial_state_id);
  check_header_condition("drive_profile", baseline.header.drive_profile, candidate.header.drive_profile);
  check_header_condition("solver_settings", baseline.header.solver_settings, candidate.header.solver_settings);
  check_header_condition("checkpoint_ref", baseline.header.checkpoint_ref, candidate.header.checkpoint_ref);

  // 3. Check pinned_parameters presence & exact unit/value equality (never implicitly convert units!).
  std::set<std::string> all_param_names;
  for (const auto& [k, _] : baseline.header.declared_parameters) all_param_names.insert(k);
  for (const auto& [k, _] : candidate.header.declared_parameters) all_param_names.insert(k);
  const std::set<std::string> pinned_set(
      audit_case.pinned_parameters.begin(), audit_case.pinned_parameters.end());

  for (const auto& pinned : audit_case.pinned_parameters) {
    const bool in_b = baseline.header.declared_parameters.count(pinned) > 0;
    const bool in_c = candidate.header.declared_parameters.count(pinned) > 0;
    if (!in_b || !in_c) {
      out_report.missing_pinned_parameters.push_back(pinned);
      GenesisFinding f;
      f.finding_id = "GEN-UNK-PIN-" + std::to_string(out_report.missing_pinned_parameters.size());
      f.side = "Joint";
      f.category = "MissingEvidenceUnknownSpan";
      f.message = "Pinned parameter '" + pinned + "' missing from " +
                  (!in_b && !in_c ? "both traces" : (!in_b ? "Baseline trace" : "Candidate trace")) +
                  "; cannot verify fixed condition";
      f.raw_locator = "RunHeader.declared_parameters." + pinned;
      out_report.findings.push_back(std::move(f));
    }
  }

  size_t asymmetric_param_missing_count = 0;
  for (const auto& pname : all_param_names) {
    const auto bit = baseline.header.declared_parameters.find(pname);
    const auto cit = candidate.header.declared_parameters.find(pname);
    if (bit == baseline.header.declared_parameters.end() ||
        cit == candidate.header.declared_parameters.end()) {
      if (pinned_set.count(pname) == 0) {
        ++asymmetric_param_missing_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNK-PRM-" + std::to_string(asymmetric_param_missing_count);
        f.side = "Joint";
        f.category = "MissingEvidenceUnknownSpan";
        f.message = "Declared parameter '" + pname + "' missing from " +
                    (bit == baseline.header.declared_parameters.end() ? "Baseline trace" : "Candidate trace") +
                    "; cannot verify parameter comparability";
        f.raw_locator = "RunHeader.declared_parameters." + pname;
        out_report.findings.push_back(std::move(f));
      }
      continue;
    }
    if (bit->second.unit != cit->second.unit) {
      preflight_error = "PhysicalUnitMismatch for parameter '" + pname + "': Baseline unit '" +
                        bit->second.unit + "' != Candidate unit '" + cit->second.unit +
                        "' (ReplayDelta forbids implicit unit conversion; units belong to Genesis)";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    const auto bd = ExactDecimal::Parse(bit->second.value);
    const auto cd = ExactDecimal::Parse(cit->second.value);
    if (!bd.has_value() || !cd.has_value()) {
      preflight_error = "Invalid decimal representation for parameter '" + pname + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    if (*bd != *cd) {
      out_report.actual_varied_parameters.push_back(pname);
      if (pinned_set.count(pname) > 0) {
        out_report.violated_pinned_parameters.push_back(pname);
        ++fixed_condition_violation_count;
        GenesisFinding f;
        f.finding_id = "GEN-PIN-VIOL-" + std::to_string(out_report.violated_pinned_parameters.size());
        f.side = "Joint";
        f.category = "PinnedParameterChanged";
        f.message = "Pinned parameter '" + pname + "' changed between Baseline (" + bd->ToString() +
                    " " + bit->second.unit + ") and Candidate (" + cd->ToString() + " " +
                    cit->second.unit + "); fixed-condition assumption violated";
        f.raw_locator = "RunHeader.declared_parameters." + pname;
        out_report.findings.push_back(std::move(f));
      }
    }
  }

  // Enforce expected_varied_parameter isolation strictly.
  if (audit_case.expected_varied_parameter.empty()) {
    for (const auto& pname : out_report.actual_varied_parameters) {
      if (pinned_set.count(pname) == 0) {
        ++fixed_condition_violation_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNEXP-VAR-" + std::to_string(fixed_condition_violation_count);
        f.side = "Joint";
        f.category = "UnexpectedVariedParameter";
        f.message = "Declared parameter '" + pname +
                    "' changed while expected_varied_parameter is empty (no parameter change was declared)";
        f.raw_locator = "RunHeader.declared_parameters." + pname;
        out_report.findings.push_back(std::move(f));
      }
    }
  } else {
    const std::string& exp_var = audit_case.expected_varied_parameter;
    const bool exp_in_b = baseline.header.declared_parameters.count(exp_var) > 0;
    const bool exp_in_c = candidate.header.declared_parameters.count(exp_var) > 0;
    if (!exp_in_b || !exp_in_c) {
      if (pinned_set.count(exp_var) == 0 &&
          all_param_names.count(exp_var) == 0) {
        ++asymmetric_param_missing_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNK-EXP-" + std::to_string(asymmetric_param_missing_count);
        f.side = "Joint";
        f.category = "MissingEvidenceUnknownSpan";
        f.message = "Expected varied parameter '" + exp_var +
                    "' missing from both traces; cannot verify controlled experiment variable";
        f.raw_locator = "RunHeader.declared_parameters." + exp_var;
        out_report.findings.push_back(std::move(f));
      }
    } else {
      bool exp_varied = false;
      for (const auto& pname : out_report.actual_varied_parameters) {
        if (pname == exp_var) {
          exp_varied = true;
        } else if (pinned_set.count(pname) == 0) {
          ++fixed_condition_violation_count;
          GenesisFinding f;
          f.finding_id = "GEN-UNEXP-VAR-" + std::to_string(fixed_condition_violation_count);
          f.side = "Joint";
          f.category = "UnexpectedVariedParameter";
          f.message = "Parameter '" + pname + "' varied instead of declared expected_varied_parameter '" +
                      exp_var + "'";
          f.raw_locator = "RunHeader.declared_parameters." + pname;
          out_report.findings.push_back(std::move(f));
        }
      }
      if (!exp_varied) {
        ++fixed_condition_violation_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNEXP-VAR-" + std::to_string(fixed_condition_violation_count);
        f.side = "Joint";
        f.category = "UnexpectedVariedParameter";
        f.message = "Declared expected_varied_parameter '" + exp_var +
                    "' did not change between Baseline and Candidate";
        f.raw_locator = "RunHeader.declared_parameters." + exp_var;
        out_report.findings.push_back(std::move(f));
      }
    }
  }

  // 4. Exact metric comparison across the UNION of both sides' metrics (never skip missing metrics!).
  if (!b_side.duplicate_step_metric_errors.empty()) {
    preflight_error = b_side.duplicate_step_metric_errors.front();
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }
  if (!c_side.duplicate_step_metric_errors.empty()) {
    preflight_error = c_side.duplicate_step_metric_errors.front();
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }

  std::set<std::string> all_metric_names;
  for (const auto& [mname, _] : b_side.final_metrics) all_metric_names.insert(mname);
  for (const auto& [mname, _] : c_side.final_metrics) all_metric_names.insert(mname);

  bool any_tolerance_exceeded = false;
  const bool enforce_baseline_tol = audit_case.expected_varied_parameter.empty();
  size_t missing_metric_count = 0;
  for (const auto& mname : all_metric_names) {
    const auto bit = b_side.final_metrics.find(mname);
    const auto cit = c_side.final_metrics.find(mname);
    if (bit == b_side.final_metrics.end() || cit == c_side.final_metrics.end()) {
      ++missing_metric_count;
      const bool missing_b = (bit == b_side.final_metrics.end());
      GenesisFinding f;
      f.finding_id = "GEN-UNK-MET-" + std::to_string(missing_metric_count);
      f.side = missing_b ? "Baseline" : "Candidate";
      f.category = "MissingEvidenceUnknownSpan";
      f.message = "PhysicsMetricSample '" + mname + "' missing from " +
                  (missing_b ? "Baseline" : "Candidate") +
                  " trace; missing metric is marked UNKNOWN and never assumed within tolerance";
      f.raw_locator = missing_b ? cit->second.raw_locator : bit->second.raw_locator;
      out_report.findings.push_back(std::move(f));
      continue;
    }
    const auto& b_ev = bit->second;
    const auto& c_ev = cit->second;
    if (b_ev.metric_unit != c_ev.metric_unit) {
      preflight_error = "PhysicalUnitMismatch for metric '" + mname + "': Baseline '" +
                        b_ev.metric_unit + "' != Candidate '" + c_ev.metric_unit + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    if (b_ev.tolerance_abs.empty() || b_ev.target_value.empty() ||
        c_ev.tolerance_abs.empty() || c_ev.target_value.empty()) {
      preflight_error = "Incomplete target_value or tolerance_abs on Genesis metric '" + mname + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    const auto b_val = ExactDecimal::DecimalNormalize(b_ev.metric_value);
    const auto c_val = ExactDecimal::DecimalNormalize(c_ev.metric_value);
    const auto target = ExactDecimal::DecimalNormalize(b_ev.target_value);
    const auto tol = ExactDecimal::DecimalNormalize(b_ev.tolerance_abs);
    const auto c_target = ExactDecimal::DecimalNormalize(c_ev.target_value);
    const auto c_tol = ExactDecimal::DecimalNormalize(c_ev.tolerance_abs);
    if (!b_val.has_value() || !c_val.has_value() || !target.has_value() || !tol.has_value() ||
        !c_target.has_value() || !c_tol.has_value() ||
        (!tol->empty() && tol->front() == '-') || (!c_tol->empty() && c_tol->front() == '-')) {
      preflight_error = "Invalid exact decimal value/target/tolerance on metric '" + mname + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    if (*target != *c_target || *tol != *c_tol) {
      preflight_error = "GenesisToleranceMismatch for metric '" + mname +
                        "': target or tolerance_abs differs between Baseline and Candidate";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }

    const auto b_err = ExactDecimal::DecimalAbsDiff(*b_val, *target);
    const auto c_err = ExactDecimal::DecimalAbsDiff(*c_val, *target);
    const auto delta = ExactDecimal::DecimalSubtract(*c_val, *b_val);
    if (!b_err.has_value() || !c_err.has_value() || !delta.has_value()) {
      preflight_error = "Decimal arithmetic failed computing metric diff for '" + mname + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }

    const auto b_cmp = ExactDecimal::DecimalCompare(*b_err, *tol);
    const auto c_cmp = ExactDecimal::DecimalCompare(*c_err, *tol);
    if (!b_cmp.has_value() || !c_cmp.has_value()) {
      preflight_error = "Decimal comparison failed on metric '" + mname + "'";
      out_report.verdict = GenesisAuditVerdict::PreflightError;
      out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
      return false;
    }
    const bool b_ok = (*b_cmp <= 0);
    const bool c_ok = (*c_cmp <= 0);

    GenesisMetricComparison mc;
    mc.metric_name = mname;
    mc.unit = b_ev.metric_unit;
    mc.genesis_target = *target;
    mc.genesis_tolerance_abs = *tol;
    mc.baseline_value = *b_val;
    mc.candidate_value = *c_val;
    mc.baseline_abs_err = *b_err;
    mc.candidate_abs_err = *c_err;
    mc.delta_candidate_minus_baseline = *delta;
    mc.baseline_within_tolerance = b_ok;
    mc.candidate_within_tolerance = c_ok;
    out_report.metric_comparisons.push_back(std::move(mc));

    if (!b_ok && enforce_baseline_tol) {
      any_tolerance_exceeded = true;
      GenesisFinding f;
      f.finding_id = "GEN-TOL-" + std::to_string(out_report.findings.size() + 1);
      f.side = "Baseline";
      f.category = "PhysicsToleranceExceeded";
      f.causal_key = b_ev.causal_key;
      f.step_pos = b_ev.step_pos;
      f.message = "Baseline metric '" + mname + "' abs error " + *b_err + " " + b_ev.metric_unit +
                  " exceeds Genesis tolerance " + *tol + " " + b_ev.metric_unit;
      f.raw_locator = b_ev.raw_locator;
      out_report.findings.push_back(std::move(f));
    }
    if (!c_ok) {
      any_tolerance_exceeded = true;
      GenesisFinding f;
      f.finding_id = "GEN-TOL-" + std::to_string(out_report.findings.size() + 1);
      f.side = "Candidate";
      f.category = "PhysicsToleranceExceeded";
      f.causal_key = c_ev.causal_key;
      f.step_pos = c_ev.step_pos;
      f.message = "Metric '" + mname + "' abs error " + *c_err + " " + c_ev.metric_unit +
                  " exceeds Genesis tolerance " + *tol + " " + c_ev.metric_unit;
      f.raw_locator = c_ev.raw_locator;
      out_report.findings.push_back(std::move(f));
    }
  }

  // 4.2 Validate EVERY PhysicsMetricSample across BOTH sides symmetrically (never mask Baseline/untimed/same-step breaches or relaxed tolerances!).
  struct TolSpecRef {
    std::string unit;
    std::string target_norm;
    std::string tol_norm;
  };
  std::map<std::string, TolSpecRef> metric_tol_refs;
  std::set<std::string> already_reported_tol_locators;
  for (const auto& f : out_report.findings) {
    if (f.category == "PhysicsToleranceExceeded") {
      already_reported_tol_locators.insert(
          f.side + "|" + std::to_string(f.step_pos) + "|" + f.raw_locator);
    }
  }
  auto validate_all_side_metrics = [&](const std::string& side_label,
                                       const std::vector<GenesisTraceEvent>& events,
                                       bool check_side_tol) -> bool {
    for (const auto& ev : events) {
      const auto norm_val = ExactDecimal::DecimalNormalize(ev.metric_value);
      if (!norm_val.has_value()) {
        preflight_error = "Invalid decimal value '" + ev.metric_value + "' on metric '" +
                          ev.metric_name + "' (" + side_label + ")";
        return false;
      }
      const bool has_t = !ev.target_value.empty();
      const bool has_tol = !ev.tolerance_abs.empty();
      if (has_t != has_tol) {
        preflight_error = "Incomplete target_value or tolerance_abs on metric '" +
                          ev.metric_name + "' (" + side_label + ")";
        return false;
      }
      if (has_t && has_tol) {
        const auto tv = ExactDecimal::DecimalNormalize(ev.target_value);
        const auto tolv = ExactDecimal::DecimalNormalize(ev.tolerance_abs);
        if (!tv.has_value() || !tolv.has_value() || (!tolv->empty() && tolv->front() == '-')) {
          preflight_error = "Invalid target_value or tolerance_abs on metric '" +
                            ev.metric_name + "' (" + side_label + ")";
          return false;
        }
        auto ref_it = metric_tol_refs.find(ev.metric_name);
        if (ref_it == metric_tol_refs.end()) {
          metric_tol_refs.emplace(ev.metric_name, TolSpecRef{ev.metric_unit, *tv, *tolv});
        } else {
          if (ref_it->second.unit != ev.metric_unit) {
            preflight_error = "PhysicalUnitMismatch for metric '" + ev.metric_name + "'";
            return false;
          }
          if (ref_it->second.target_norm != *tv || ref_it->second.tol_norm != *tolv) {
            preflight_error = "GenesisToleranceMismatch for metric '" + ev.metric_name +
                              "' at step_pos=" + std::to_string(ev.step_pos) +
                              " (" + side_label + "): inconsistent target_value or tolerance_abs";
            return false;
          }
        }
        if (check_side_tol) {
          const auto err_abs = ExactDecimal::DecimalAbsDiff(*norm_val, *tv);
          const auto cmp_tol = err_abs.has_value() ? ExactDecimal::DecimalCompare(*err_abs, *tolv) : std::nullopt;
          if (!cmp_tol.has_value()) {
            preflight_error = "Decimal comparison failed on metric '" + ev.metric_name + "'";
            return false;
          }
          if (*cmp_tol > 0) {
            any_tolerance_exceeded = true;
            const std::string dedup_key =
                side_label + "|" + std::to_string(ev.step_pos) + "|" + ev.metric_name + "|" + ev.raw_locator;
            const std::string legacy_key =
                side_label + "|" + std::to_string(ev.step_pos) + "|" + ev.raw_locator;
            if (already_reported_tol_locators.count(legacy_key) == 0 &&
                already_reported_tol_locators.insert(dedup_key).second) {
              GenesisFinding f;
              f.finding_id = "GEN-STEP-TOL-" + std::to_string(out_report.findings.size() + 1);
              f.side = side_label;
              f.category = "PhysicsToleranceExceeded";
              f.causal_key = ev.causal_key;
              f.step_pos = ev.step_pos;
              f.message = "Sample metric '" + ev.metric_name + "' at step_pos=" +
                          std::to_string(ev.step_pos) +
                          (ev.time_us.has_value() ? (" (time_us=" + std::to_string(*ev.time_us) + ")") : "") +
                          " abs error " + *err_abs + " " + ev.metric_unit +
                          " exceeds Genesis tolerance " + *tolv + " " + ev.metric_unit;
              f.raw_locator = ev.raw_locator;
              out_report.findings.push_back(std::move(f));
            }
          }
        }
      }
    }
    return true;
  };
  if (!validate_all_side_metrics("Baseline", b_side.all_metric_events, enforce_baseline_tol) ||
      !validate_all_side_metrics("Candidate", c_side.all_metric_events, true)) {
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }

  // 4.5 Multi-step physical trajectory alignment, chunk digest scanning & LevelC checkpoint-resume audit.
  auto collect_trajectory_steps = [](const std::map<uint64_t, SideStepSnapshot>& snaps) {
    std::vector<const SideStepSnapshot*> timed;
    std::vector<const SideStepSnapshot*> all;
    for (const auto& [_, s] : snaps) {
      all.push_back(&s);
      if (s.time_us.has_value()) {
        timed.push_back(&s);
      }
    }
    return !timed.empty() ? timed : all;
  };

  const auto b_traj = collect_trajectory_steps(b_side.step_snapshots);
  const auto c_traj = collect_trajectory_steps(c_side.step_snapshots);
  const bool has_timed_steps =
      (!b_traj.empty() && b_traj.front()->time_us.has_value()) ||
      (!c_traj.empty() && c_traj.front()->time_us.has_value());
  const bool has_cp_time =
      baseline.header.checkpoint_time_us.has_value() || candidate.header.checkpoint_time_us.has_value();
  const bool has_multi_step_traj =
      (b_traj.size() > 1 || c_traj.size() > 1 || has_timed_steps || has_cp_time);

  // LevelC trajectory runs MUST declare checkpoint_time_us so post-checkpoint drift can never bypass checks.
  if (out_report.effective_qualification_level == QualificationLevel::LevelC_CheckpointResume &&
      has_multi_step_traj && !candidate.header.checkpoint_time_us.has_value()) {
    preflight_error =
        "QualificationCredentialMissing: LevelC_CheckpointResume trajectory trace requires "
        "non-null checkpoint_time_us on Candidate RunHeader";
    out_report.verdict = GenesisAuditVerdict::PreflightError;
    out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
    return false;
  }

  size_t trajectory_missing_count = 0;
  if (has_multi_step_traj) {
    auto& ts = out_report.trajectory_summary;
    ts.has_trajectory = true;
    ts.total_steps_baseline = b_traj.size();
    ts.total_steps_candidate = c_traj.size();

    size_t b_offset = 0;
    size_t c_offset = 0;
    bool align_ready = true;

    if (baseline.header.checkpoint_time_us.has_value()) {
      if (!candidate.header.checkpoint_time_us.has_value()) {
        align_ready = false;
        ++trajectory_missing_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNK-CP-" + std::to_string(trajectory_missing_count);
        f.side = "Candidate";
        f.category = "MissingEvidenceUnknownSpan";
        f.message = "Baseline RunHeader declared checkpoint_time_us=" +
                    std::to_string(*baseline.header.checkpoint_time_us) +
                    " but Candidate RunHeader omitted checkpoint_time_us";
        f.raw_locator = "RunHeader.checkpoint_time_us";
        out_report.findings.push_back(std::move(f));
      } else if (*baseline.header.checkpoint_time_us != *candidate.header.checkpoint_time_us) {
        align_ready = false;
        ++fixed_condition_violation_count;
        GenesisFinding f;
        f.finding_id = "GEN-FIX-" + std::to_string(fixed_condition_violation_count);
        f.side = "Joint";
        f.category = "FixedConditionDivergence";
        f.message = "RunHeader checkpoint_time_us diverged: Baseline=" +
                    std::to_string(*baseline.header.checkpoint_time_us) + " != Candidate=" +
                    std::to_string(*candidate.header.checkpoint_time_us);
        f.raw_locator = "RunHeader.checkpoint_time_us";
        out_report.findings.push_back(std::move(f));
      }
    }

    if (align_ready && candidate.header.checkpoint_time_us.has_value()) {
      ts.has_checkpoint_boundary = true;
      ts.checkpoint_time_us = candidate.header.checkpoint_time_us;
      const uint64_t t_cp = *candidate.header.checkpoint_time_us;

      bool found_b = false;
      for (size_t i = 0; i < b_traj.size(); ++i) {
        if (b_traj[i]->time_us.has_value() && *b_traj[i]->time_us == t_cp) {
          b_offset = i;
          found_b = true;
          break;
        }
      }
      bool found_c = false;
      for (size_t i = 0; i < c_traj.size(); ++i) {
        if (c_traj[i]->time_us.has_value() && *c_traj[i]->time_us == t_cp) {
          c_offset = i;
          found_c = true;
          break;
        }
      }
      if (!found_b || !found_c) {
        align_ready = false;
        ts.checkpoint_boundary_matched = false;
        ++trajectory_missing_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNK-CP-" + std::to_string(trajectory_missing_count);
        f.side = "Joint";
        f.category = "MissingEvidenceUnknownSpan";
        f.message = "LevelC checkpoint boundary time_us=" + std::to_string(t_cp) +
                    " missing from " + (!found_b && !found_c ? "both traces" : (!found_b ? "Baseline" : "Candidate"));
        f.raw_locator = "RunHeader.checkpoint_time_us";
        out_report.findings.push_back(std::move(f));
      }
    }

    if (align_ready) {
      const size_t b_rem = b_traj.size() - b_offset;
      const size_t c_rem = c_traj.size() - c_offset;
      const size_t common_n = std::min(b_rem, c_rem);
      ts.common_steps_compared = common_n;

      if (b_rem != c_rem) {
        ++trajectory_missing_count;
        GenesisFinding f;
        f.finding_id = "GEN-UNK-TRAJ-" + std::to_string(trajectory_missing_count);
        f.side = (c_rem < b_rem) ? "Candidate" : "Baseline";
        f.category = "MissingEvidenceUnknownSpan";
        f.message = "Trajectory step count mismatch in aligned window: Baseline has " +
                    std::to_string(b_rem) + " steps while Candidate has " + std::to_string(c_rem) +
                    " steps; missing suffix marked UNKNOWN";
        f.raw_locator = "TrajectoryWindow#length";
        out_report.findings.push_back(std::move(f));
      }

      // Compute step-boundary chunk digests (non-monotonic diverge-then-reconverge safe).
      auto canonical_step_repr = [](const SideStepSnapshot& s) {
        std::ostringstream oss;
        oss << "t=";
        if (s.time_us.has_value()) {
          oss << *s.time_us;
        } else {
          oss << "none:" << s.step_pos;
        }
        for (const auto& [mname, ev] : s.metrics) {
          const auto norm = ExactDecimal::DecimalNormalize(ev.metric_value);
          oss << "|" << mname << "=" << (norm.has_value() ? *norm : ev.metric_value)
              << "[" << ev.metric_unit << "]";
        }
        return oss.str();
      };

      const size_t chunk_sz = ts.chunk_size > 0 ? ts.chunk_size : 16;
      ts.total_chunks = (common_n == 0) ? 0 : ((common_n + chunk_sz - 1) / chunk_sz);
      bool prefix_matching = true;
      for (size_t ch = 0; ch < ts.total_chunks; ++ch) {
        const size_t start = ch * chunk_sz;
        const size_t end = std::min(common_n, start + chunk_sz);
        std::ostringstream bs;
        std::ostringstream cs;
        for (size_t k = start; k < end; ++k) {
          bs << canonical_step_repr(*b_traj[b_offset + k]) << "\n";
          cs << canonical_step_repr(*c_traj[c_offset + k]) << "\n";
        }
        const std::string bh = replaydelta::core::sha256_hex(bs.str());
        const std::string chash = replaydelta::core::sha256_hex(cs.str());
        if (prefix_matching && bh == chash) {
          ++ts.identical_prefix_chunks;
        } else {
          prefix_matching = false;
        }
      }

      bool boundary_ok = ts.has_checkpoint_boundary;
      for (size_t k = 0; k < common_n; ++k) {
        const SideStepSnapshot& bs = *b_traj[b_offset + k];
        const SideStepSnapshot& cs = *c_traj[c_offset + k];
        bool step_diverged = false;

        if (bs.time_us != cs.time_us) {
          step_diverged = true;
          ++fixed_condition_violation_count;
          if (!ts.first_divergent_step.has_value()) {
            GenesisStepDiff d;
            d.step_pos = cs.step_pos;
            d.time_us = cs.time_us;
            d.diff_kind = "TimestampMismatch";
            d.metric_name = "time_us";
            d.unit = "us";
            d.baseline_value = bs.time_us.has_value() ? std::to_string(*bs.time_us) : "missing";
            d.candidate_value = cs.time_us.has_value() ? std::to_string(*cs.time_us) : "missing";
            d.baseline_locator = bs.locator;
            d.candidate_locator = cs.locator;
            ts.first_divergent_step = std::move(d);
          }
          GenesisFinding f;
          f.finding_id = "GEN-TS-DIFF-" + std::to_string(out_report.findings.size() + 1);
          f.side = "Joint";
          f.category = "FixedConditionDivergence";
          f.step_pos = cs.step_pos;
          f.message = "Trajectory timestamp alignment mismatch at index " + std::to_string(k) +
                      ": Baseline time_us=" + (bs.time_us.has_value() ? std::to_string(*bs.time_us) : "none") +
                      " != Candidate time_us=" + (cs.time_us.has_value() ? std::to_string(*cs.time_us) : "none");
          f.raw_locator = cs.locator;
          out_report.findings.push_back(std::move(f));
        }

        std::set<std::string> step_metrics_union;
        for (const auto& [mname, _] : bs.metrics) step_metrics_union.insert(mname);
        for (const auto& [mname, _] : cs.metrics) step_metrics_union.insert(mname);

        for (const auto& mname : step_metrics_union) {
          const auto bit = bs.metrics.find(mname);
          const auto cit = cs.metrics.find(mname);
          if (bit == bs.metrics.end() || cit == cs.metrics.end()) {
            step_diverged = true;
            ++trajectory_missing_count;
            const bool missing_b = (bit == bs.metrics.end());
            if (!ts.first_divergent_step.has_value()) {
              GenesisStepDiff d;
              d.step_pos = cs.step_pos;
              d.time_us = cs.time_us;
              d.diff_kind = "MetricPresenceDiff";
              d.metric_name = mname;
              d.unit = missing_b ? cit->second.metric_unit : bit->second.metric_unit;
              d.baseline_value = missing_b ? "missing" : bit->second.metric_value;
              d.candidate_value = missing_b ? cit->second.metric_value : "missing";
              d.baseline_locator = missing_b ? bs.locator : bit->second.raw_locator;
              d.candidate_locator = missing_b ? cit->second.raw_locator : cs.locator;
              ts.first_divergent_step = std::move(d);
            }
            GenesisFinding f;
            f.finding_id = "GEN-UNK-STEP-" + std::to_string(trajectory_missing_count);
            f.side = missing_b ? "Baseline" : "Candidate";
            f.category = "MissingEvidenceUnknownSpan";
            f.step_pos = cs.step_pos;
            f.message = "Trajectory metric '" + mname + "' missing at step_pos=" +
                        std::to_string(cs.step_pos) + " on " + (missing_b ? "Baseline" : "Candidate");
            f.raw_locator = missing_b ? cit->second.raw_locator : bit->second.raw_locator;
            out_report.findings.push_back(std::move(f));
            continue;
          }

          const auto& bev = bit->second;
          const auto& cev = cit->second;
          if (bev.metric_unit != cev.metric_unit) {
            preflight_error = "PhysicalUnitMismatch for trajectory metric '" + mname +
                              "' at step_pos=" + std::to_string(cs.step_pos) + ": Baseline '" +
                              bev.metric_unit + "' != Candidate '" + cev.metric_unit + "'";
            out_report.verdict = GenesisAuditVerdict::PreflightError;
            out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
            return false;
          }
          const bool b_has_tol = !bev.target_value.empty() || !bev.tolerance_abs.empty();
          const bool c_has_tol = !cev.target_value.empty() || !cev.tolerance_abs.empty();
          if (b_has_tol != c_has_tol) {
            preflight_error = "GenesisToleranceMismatch for trajectory metric '" + mname +
                              "' at step_pos=" + std::to_string(cs.step_pos);
            out_report.verdict = GenesisAuditVerdict::PreflightError;
            out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
            return false;
          }

          const auto bv = ExactDecimal::DecimalNormalize(bev.metric_value);
          const auto cv = ExactDecimal::DecimalNormalize(cev.metric_value);
          if (!bv.has_value() || !cv.has_value()) {
            preflight_error = "Invalid decimal representation on trajectory metric '" + mname +
                              "' at step_pos=" + std::to_string(cs.step_pos);
            out_report.verdict = GenesisAuditVerdict::PreflightError;
            out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
            return false;
          }

          if (b_has_tol) {
            if (bev.target_value.empty() || bev.tolerance_abs.empty() ||
                cev.target_value.empty() || cev.tolerance_abs.empty()) {
              preflight_error = "GenesisToleranceMismatch for trajectory metric '" + mname +
                                "' at step_pos=" + std::to_string(cs.step_pos);
              out_report.verdict = GenesisAuditVerdict::PreflightError;
              out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
              return false;
            }
            const auto btv = ExactDecimal::DecimalNormalize(bev.target_value);
            const auto btolv = ExactDecimal::DecimalNormalize(bev.tolerance_abs);
            const auto tv = ExactDecimal::DecimalNormalize(cev.target_value);
            const auto tolv = ExactDecimal::DecimalNormalize(cev.tolerance_abs);
            if (!btv.has_value() || !btolv.has_value() || !tv.has_value() || !tolv.has_value() ||
                (!btolv->empty() && btolv->front() == '-') || (!tolv->empty() && tolv->front() == '-')) {
              preflight_error = "Invalid tolerance decimal on trajectory metric '" + mname + "'";
              out_report.verdict = GenesisAuditVerdict::PreflightError;
              out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
              return false;
            }
            if (*btv != *tv || *btolv != *tolv) {
              preflight_error = "GenesisToleranceMismatch for trajectory metric '" + mname +
                                "' at step_pos=" + std::to_string(cs.step_pos);
              out_report.verdict = GenesisAuditVerdict::PreflightError;
              out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
              return false;
            }
            const auto berr = ExactDecimal::DecimalAbsDiff(*bv, *tv);
            const auto bcmp = berr.has_value() ? ExactDecimal::DecimalCompare(*berr, *tolv) : std::nullopt;
            const auto cerr = ExactDecimal::DecimalAbsDiff(*cv, *tv);
            const auto ccmp = cerr.has_value() ? ExactDecimal::DecimalCompare(*cerr, *tolv) : std::nullopt;
            if (!bcmp.has_value() || !ccmp.has_value()) {
              preflight_error = "Decimal comparison failed on trajectory metric '" + mname + "'";
              out_report.verdict = GenesisAuditVerdict::PreflightError;
              out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
              return false;
            }
            if (*bcmp > 0 && enforce_baseline_tol) {
              any_tolerance_exceeded = true;
              const std::string dedup_key =
                  "Baseline|" + std::to_string(bev.step_pos) + "|" + mname + "|" + bev.raw_locator;
              const std::string legacy_key =
                  "Baseline|" + std::to_string(bev.step_pos) + "|" + bev.raw_locator;
              if (already_reported_tol_locators.count(legacy_key) == 0 &&
                  already_reported_tol_locators.insert(dedup_key).second) {
                GenesisFinding f;
                f.finding_id = "GEN-STEP-TOL-" + std::to_string(out_report.findings.size() + 1);
                f.side = "Baseline";
                f.category = "PhysicsToleranceExceeded";
                f.causal_key = bev.causal_key;
                f.step_pos = bev.step_pos;
                f.message = "Baseline mid-trajectory metric '" + mname + "' at step_pos=" +
                            std::to_string(bev.step_pos) +
                            (bev.time_us.has_value() ? (" (time_us=" + std::to_string(*bev.time_us) + ")") : "") +
                            " abs error " + *berr + " " + bev.metric_unit +
                            " exceeds Genesis tolerance " + *tolv + " " + bev.metric_unit;
                f.raw_locator = bev.raw_locator;
                out_report.findings.push_back(std::move(f));
              }
            }
            if (*ccmp > 0) {
              any_tolerance_exceeded = true;
              const std::string dedup_key =
                  "Candidate|" + std::to_string(cev.step_pos) + "|" + mname + "|" + cev.raw_locator;
              const std::string legacy_key =
                  "Candidate|" + std::to_string(cev.step_pos) + "|" + cev.raw_locator;
              if (already_reported_tol_locators.count(legacy_key) == 0 &&
                  already_reported_tol_locators.insert(dedup_key).second) {
                GenesisFinding f;
                f.finding_id = "GEN-STEP-TOL-" + std::to_string(out_report.findings.size() + 1);
                f.side = "Candidate";
                f.category = "PhysicsToleranceExceeded";
                f.causal_key = cev.causal_key;
                f.step_pos = cev.step_pos;
                f.message = "Mid-trajectory metric '" + mname + "' at step_pos=" +
                            std::to_string(cev.step_pos) +
                            (cev.time_us.has_value() ? (" (time_us=" + std::to_string(*cev.time_us) + ")") : "") +
                            " abs error " + *cerr + " " + cev.metric_unit +
                            " exceeds Genesis tolerance " + *tolv + " " + cev.metric_unit;
                f.raw_locator = cev.raw_locator;
                out_report.findings.push_back(std::move(f));
              }
            }
          }

          const auto cmp_bc = ExactDecimal::DecimalCompare(*bv, *cv);
          if (cmp_bc.has_value() && *cmp_bc != 0) {
            step_diverged = true;
            const auto delta_bc = ExactDecimal::DecimalSubtract(*cv, *bv);
            if (ts.has_checkpoint_boundary && k == 0) {
              boundary_ok = false;
              ++fixed_condition_violation_count;
              GenesisFinding f;
              f.finding_id = "GEN-CP-BOUND-" + std::to_string(out_report.findings.size() + 1);
              f.side = "Joint";
              f.category = "CheckpointBoundaryMismatch";
              f.step_pos = cs.step_pos;
              f.message = "LevelC checkpoint boundary mismatch at time_us=" +
                          std::to_string(*ts.checkpoint_time_us) + " on '" + mname +
                          "': Baseline=" + *bv + " vs Candidate=" + *cv + " (" + cev.metric_unit + ")";
              f.raw_locator = cev.raw_locator;
              out_report.findings.push_back(std::move(f));
            }
            if (!ts.first_divergent_step.has_value()) {
              GenesisStepDiff d;
              d.step_pos = cs.step_pos;
              d.time_us = cs.time_us;
              d.diff_kind = (ts.has_checkpoint_boundary && k == 0)
                                ? "CheckpointBoundaryMismatch"
                                : "MetricValueDiff";
              d.metric_name = mname;
              d.unit = cev.metric_unit;
              d.baseline_value = *bv;
              d.candidate_value = *cv;
              d.delta_candidate_minus_baseline = delta_bc.value_or("");
              d.baseline_locator = bev.raw_locator;
              d.candidate_locator = cev.raw_locator;
              ts.first_divergent_step = std::move(d);
            }
          }
        }
        if (step_diverged) {
          ++ts.divergent_step_count;
          if (ts.has_checkpoint_boundary && k == 0) {
            boundary_ok = false;
          }
        }
      }

      if (ts.has_checkpoint_boundary) {
        ts.checkpoint_boundary_matched = boundary_ok;
        if (boundary_ok && audit_case.expected_varied_parameter.empty() &&
            ts.divergent_step_count > 0 && ts.first_divergent_step.has_value()) {
          any_tolerance_exceeded = true;
          const auto& fd = *ts.first_divergent_step;
          GenesisFinding f;
          f.finding_id = "GEN-CP-DRIFT-" + std::to_string(out_report.findings.size() + 1);
          f.side = "Candidate";
          f.category = "CheckpointResumeDivergence";
          f.step_pos = fd.step_pos;
          f.message = "LevelC resumed suffix diverged from uninterrupted baseline at step_pos=" +
                      std::to_string(fd.step_pos) +
                      (fd.time_us.has_value() ? (" (time_us=" + std::to_string(*fd.time_us) + ")") : "") +
                      " on '" + fd.metric_name + "': Baseline=" + fd.baseline_value +
                      " vs Candidate=" + fd.candidate_value + " (delta=" +
                      fd.delta_candidate_minus_baseline + " " + fd.unit + ")";
          f.raw_locator = fd.candidate_locator;
          out_report.findings.push_back(std::move(f));
        }
      } else if (audit_case.expected_varied_parameter.empty() &&
                 out_report.actual_varied_parameters.empty() &&
                 ts.divergent_step_count > 0 && ts.first_divergent_step.has_value()) {
        const auto& fd = *ts.first_divergent_step;
        GenesisFinding f;
        f.finding_id = "GEN-TRAJ-DIV-" + std::to_string(out_report.findings.size() + 1);
        f.side = "Candidate";
        f.category = "TrajectoryDiverged";
        f.step_pos = fd.step_pos;
        f.message = "Fixed-parameter trajectory diverged with zero declared parameter changes at step_pos=" +
                    std::to_string(fd.step_pos) +
                    (fd.time_us.has_value() ? (" (time_us=" + std::to_string(*fd.time_us) + ")") : "") +
                    " on '" + fd.metric_name + "': Baseline=" + fd.baseline_value +
                    " vs Candidate=" + fd.candidate_value + " (delta=" +
                    fd.delta_candidate_minus_baseline + " " + fd.unit + ")";
        f.raw_locator = fd.candidate_locator;
        out_report.findings.push_back(std::move(f));
      }
    }
  }

  // 5. Synthesize final verdict strictly respecting non-masking precedence.
  const bool has_fixed_param_trajectory_divergence =
      (!out_report.trajectory_summary.has_checkpoint_boundary &&
       audit_case.expected_varied_parameter.empty() &&
       out_report.actual_varied_parameters.empty() &&
       out_report.trajectory_summary.divergent_step_count > 0);
  const bool has_stale_writeback =
      (b_side.stale_writeback_violations > 0 || c_side.stale_writeback_violations > 0);
  const bool has_missing_evidence =
      (b_side.missing_evidence_count > 0 || c_side.missing_evidence_count > 0 ||
       !out_report.missing_pinned_parameters.empty() || header_missing_count > 0 ||
       asymmetric_param_missing_count > 0 || missing_metric_count > 0 ||
       trajectory_missing_count > 0);
  const bool multiple_varied = (out_report.actual_varied_parameters.size() > 1);
  const bool has_fixed_condition_violation =
      (fixed_condition_violation_count > 0 || !out_report.violated_pinned_parameters.empty());

  if (multiple_varied) {
    std::ostringstream vars;
    for (size_t i = 0; i < out_report.actual_varied_parameters.size(); ++i) {
      if (i > 0) vars << ", ";
      vars << out_report.actual_varied_parameters[i];
    }
    GenesisFinding f;
    f.finding_id = "GEN-MULTIVAR-1";
    f.side = "Joint";
    f.category = "MultipleDeclaredVariablesChanged";
    f.message = "Multiple parameters changed simultaneously (" + vars.str() +
                "); cannot attribute observed change to a single design variable";
    f.raw_locator = "RunHeader.declared_parameters";
    out_report.findings.push_back(std::move(f));
  }

  if (has_stale_writeback) {
    out_report.verdict = GenesisAuditVerdict::StaleWritebackViolated;
    out_report.recommended_next_experiment =
        "排查 StaleGenerationWritebackViolation 指向的四维键 (session_id, run_id, revision, generation)，"
        "修复旧代次或已撤销控制指令结果的写回守卫并重跑对比。";
  } else if (has_missing_evidence) {
    out_report.verdict = GenesisAuditVerdict::IncompleteEvidence;
    out_report.recommended_next_experiment =
        "补齐缺失的 StepEndMarker、PhysicsMetricSample 或声明的固定条件参数/RunHeader 字段后重新采集完整轨迹，禁止将缺证当作达标。";
  } else if (multiple_varied) {
    out_report.verdict = GenesisAuditVerdict::MultipleDeclaredVariablesChanged;
    out_report.recommended_next_experiment =
        "当前证据仅证明双变量同时改变下的结果，无法将改善归因于单一改动（如移动支点）；"
        "请在 Genesis 隔离副本中固定原负载重算 OldPivot+OldLoad vs NewPivot+OldLoad，"
        "若需确认改善是否依赖减载再补 OldPivot+NewLoad vs NewPivot+NewLoad 对照。";
  } else if (has_fixed_condition_violation) {
    out_report.verdict = GenesisAuditVerdict::FixedConditionViolated;
    out_report.recommended_next_experiment =
        "检测到固定条件（pinned_parameters、RunHeader 初态/驱动/求解设置或 expected_varied_parameter 声明）被破坏，"
        "暂停归因；请重新冻结对照条件并在 Genesis 隔离副本中重跑单一变量对照实验。";
  } else if (any_tolerance_exceeded) {
    out_report.verdict = GenesisAuditVerdict::PhysicsToleranceExceeded;
    out_report.recommended_next_experiment =
        "轨迹存在超出 Genesis 声明容差的指标，请交由 Genesis 侧物理模型复核并确认是否调整设计。";
  } else if (has_fixed_param_trajectory_divergence) {
    out_report.verdict = GenesisAuditVerdict::TrajectoryDiverged;
    out_report.recommended_next_experiment =
        "全部声明参数与固定条件完全一致，但多步物理轨迹发生可观测偏离；"
        "请沿 first_divergent_step 定位求解器数值变化或未声明的隐式状态差异。";
  } else {
    out_report.verdict = GenesisAuditVerdict::CleanComparable;
    out_report.recommended_next_experiment =
        "固定条件核验一致且离散四维因果无违例；若需超越只读轨迹审计（LevelA），请按需安排 Genesis 完整初态重跑（LevelB）或断点续跑（LevelC）并由人类工程师在 TraceDesk 签署。";
  }

  out_report.exit_code = genesis_verdict_exit_code(out_report.verdict);
  return true;
}

std::string GenesisTraceAuditor::SerializeReportJson(const GenesisAuditReport& report, int indent) {
  nlohmann::json findings_arr = nlohmann::json::array();
  for (const auto& f : report.findings) {
    findings_arr.push_back(nlohmann::json{
        {"finding_id", f.finding_id},
        {"side", f.side},
        {"category", f.category},
        {"causal_key",
         {{"session_id", f.causal_key.session_id},
          {"run_id", f.causal_key.run_id},
          {"revision", f.causal_key.revision},
          {"generation", f.causal_key.generation}}},
        {"step_pos", f.step_pos},
        {"message", f.message},
        {"raw_locator", f.raw_locator}});
  }

  nlohmann::json metrics_arr = nlohmann::json::array();
  for (const auto& m : report.metric_comparisons) {
    metrics_arr.push_back(nlohmann::json{
        {"metric_name", m.metric_name},
        {"unit", m.unit},
        {"genesis_target", m.genesis_target},
        {"genesis_tolerance_abs", m.genesis_tolerance_abs},
        {"baseline_value", m.baseline_value},
        {"candidate_value", m.candidate_value},
        {"baseline_abs_err", m.baseline_abs_err},
        {"candidate_abs_err", m.candidate_abs_err},
        {"delta_candidate_minus_baseline", m.delta_candidate_minus_baseline},
        {"baseline_within_tolerance", m.baseline_within_tolerance},
        {"candidate_within_tolerance", m.candidate_within_tolerance}});
  }

  nlohmann::json traj_j{
      {"has_trajectory", report.trajectory_summary.has_trajectory},
      {"total_steps_baseline", report.trajectory_summary.total_steps_baseline},
      {"total_steps_candidate", report.trajectory_summary.total_steps_candidate},
      {"common_steps_compared", report.trajectory_summary.common_steps_compared},
      {"has_checkpoint_boundary", report.trajectory_summary.has_checkpoint_boundary},
      {"checkpoint_time_us",
       report.trajectory_summary.checkpoint_time_us.has_value()
           ? nlohmann::json(*report.trajectory_summary.checkpoint_time_us)
           : nlohmann::json(nullptr)},
      {"checkpoint_boundary_matched", report.trajectory_summary.checkpoint_boundary_matched},
      {"chunk_size", report.trajectory_summary.chunk_size},
      {"total_chunks", report.trajectory_summary.total_chunks},
      {"identical_prefix_chunks", report.trajectory_summary.identical_prefix_chunks},
      {"divergent_step_count", report.trajectory_summary.divergent_step_count},
      {"first_divergent_step", nullptr}};
  if (report.trajectory_summary.first_divergent_step.has_value()) {
    const auto& fd = *report.trajectory_summary.first_divergent_step;
    traj_j["first_divergent_step"] = nlohmann::json{
        {"step_pos", fd.step_pos},
        {"time_us", fd.time_us.has_value() ? nlohmann::json(*fd.time_us) : nlohmann::json(nullptr)},
        {"diff_kind", fd.diff_kind},
        {"metric_name", fd.metric_name},
        {"unit", fd.unit},
        {"baseline_value", fd.baseline_value},
        {"candidate_value", fd.candidate_value},
        {"delta_candidate_minus_baseline", fd.delta_candidate_minus_baseline},
        {"baseline_locator", fd.baseline_locator},
        {"candidate_locator", fd.candidate_locator}};
  }

  nlohmann::json j{
      {"schema_version", report.schema_version},
      {"case_id", report.case_id},
      {"case_sha256", report.case_sha256},
      {"description", report.description},
      {"effective_qualification_level", std::string(to_string(report.effective_qualification_level))},
      {"synthetic_checkpoint_slice", report.synthetic_checkpoint_slice},
      {"verdict", std::string(to_string(report.verdict))},
      {"exit_code", report.exit_code},
      {"baseline_build_id", report.baseline_build_id},
      {"candidate_build_id", report.candidate_build_id},
      {"baseline_trace_sha256", report.baseline_trace_sha256},
      {"candidate_trace_sha256", report.candidate_trace_sha256},
      {"pinned_parameters", report.pinned_parameters},
      {"expected_varied_parameter", report.expected_varied_parameter},
      {"actual_varied_parameters", report.actual_varied_parameters},
      {"missing_pinned_parameters", report.missing_pinned_parameters},
      {"violated_pinned_parameters", report.violated_pinned_parameters},
      {"baseline_late_discarded_count", report.baseline_late_discarded_count},
      {"candidate_late_discarded_count", report.candidate_late_discarded_count},
      {"findings", std::move(findings_arr)},
      {"metric_comparisons", std::move(metrics_arr)},
      {"trajectory_summary", std::move(traj_j)},
      {"authority_boundary_note", report.authority_boundary_note},
      {"recommended_next_experiment", report.recommended_next_experiment}};
  return j.dump(indent) + "\n";
}

std::string GenesisTraceAuditor::RenderReportMarkdown(const GenesisAuditReport& report) {
  std::ostringstream md;
  md << "# ReplayDelta × Genesis 只读轨迹与条件隔离审计报告 (`" << report.case_id << "`)\n\n";
  md << "> **权责与资质边界**：" << report.authority_boundary_note << "\n\n";
  md << "## 1. 结论摘要\n\n";
  md << "| 项目 | 结果 |\n| --- | --- |\n";
  md << "| `verdict` | `" << to_string(report.verdict) << "` |\n";
  md << "| `exit_code` | `" << report.exit_code << "` |\n";
  md << "| `effective_qualification_level` | `" << to_string(report.effective_qualification_level) << "` |\n";
  md << "| 实际变化参数 (`actual_varied_parameters`) | ";
  if (report.actual_varied_parameters.empty()) {
    md << "无";
  } else {
    for (size_t i = 0; i < report.actual_varied_parameters.size(); ++i) {
      if (i > 0) md << ", ";
      md << "`" << report.actual_varied_parameters[i] << "`";
    }
  }
  md << " |\n";
  md << "| 撤销后迟到正确丢弃次数 (Baseline / Candidate) | `" << report.baseline_late_discarded_count
     << "` / `" << report.candidate_late_discarded_count << "` |\n";
  md << "| 下一步建议 | " << report.recommended_next_experiment << " |\n\n";

  if (!report.metric_comparisons.empty()) {
    md << "## 2. 精确十进制指标与 Genesis 容差核对\n\n";
    md << "| 指标 | 单位 | 目标值 | Genesis 容差 | Baseline | Candidate | 差值 (C-B) | 达标 (B/C) |\n";
    md << "| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |\n";
    for (const auto& m : report.metric_comparisons) {
      md << "| `" << m.metric_name << "` | `" << m.unit << "` | " << m.genesis_target
         << " | ±" << m.genesis_tolerance_abs << " | " << m.baseline_value << " | " << m.candidate_value
         << " | " << m.delta_candidate_minus_baseline << " | "
         << (m.baseline_within_tolerance ? "PASS" : "FAIL") << " / "
         << (m.candidate_within_tolerance ? "PASS" : "FAIL") << " |\n";
    }
    md << "\n";
  }

  if (report.trajectory_summary.has_trajectory) {
    const auto& ts = report.trajectory_summary;
    md << "## 3. 多步物理时序对齐与首差定位\n\n";
    md << "| 项目 | 结果 |\n| --- | --- |\n";
    md << "| 步数 (Baseline / Candidate / 对齐比较) | `" << ts.total_steps_baseline << "` / `"
       << ts.total_steps_candidate << "` / `" << ts.common_steps_compared << "` |\n";
    md << "| 步边界分块摘要 (`chunk_size=" << ts.chunk_size << "`) | 共 `" << ts.total_chunks
       << "` 块，跳过相同前缀 `" << ts.identical_prefix_chunks << "` 块 |\n";
    if (ts.has_checkpoint_boundary && ts.checkpoint_time_us.has_value()) {
      md << "| `LevelC` 恢复点边界 (`time_us=" << *ts.checkpoint_time_us << "`) | `"
         << (ts.checkpoint_boundary_matched ? "Matched" : "Mismatch/Missing") << "` |\n";
    }
    md << "| 分歧步数 (`divergent_step_count`) | `" << ts.divergent_step_count << "` |\n";
    if (ts.first_divergent_step.has_value()) {
      const auto& fd = *ts.first_divergent_step;
      md << "| 首个偏离步 (`first_divergent_step`) | `step_pos=" << fd.step_pos << "`"
         << (fd.time_us.has_value() ? (" / `time_us=" + std::to_string(*fd.time_us) + " us`") : "")
         << " / `" << fd.diff_kind << "` / `" << fd.metric_name << "` (`" << fd.baseline_value
         << "` vs `" << fd.candidate_value << "` " << fd.unit << ", Δ=`"
         << fd.delta_candidate_minus_baseline << "`) |\n";
    }
    md << "\n";
  }

  md << "## 4. 离散四维因果与条件发现明细\n\n";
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

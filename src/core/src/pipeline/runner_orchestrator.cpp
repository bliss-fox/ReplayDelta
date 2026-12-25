#include "replaydelta/core/pipeline/runner_orchestrator.hpp"

#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <system_error>

namespace replaydelta::core {

RunnerResult RunnerOrchestrator::Run(const CaseManifest& manifest,
                                     RunSide run_side,
                                     const SideConfig& effective_config,
                                     const BuildMetadata& build_info,
                                     IInputArchiveReader& archive_reader,
                                     IOrderBookAdapter& adapter,
                                     IExecutionRecordSink& sink) const {
  RunnerResult result;

  if (manifest.schema_version != kCaseSchemaVersion) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Unsupported case schema_version: " + manifest.schema_version;
    return result;
  }

  if (manifest.initial_state_kind != InitialStateKind::EmptyBook) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Unsupported initial_state_kind in Phase 1 (only EmptyBook is supported)";
    return result;
  }

  if (!is_valid_sha256_hex(manifest.input_sha256)) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Invalid input_sha256 in CaseManifest";
    return result;
  }

  if (!is_valid_engine_id(effective_config.engine_id)) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Unsupported engine_id: " + effective_config.engine_id;
    return result;
  }

  if (effective_config.engine_id != adapter.EngineId()) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Adapter EngineId '" + adapter.EngineId() +
                           "' does not match effective_config.engine_id '" +
                           effective_config.engine_id + "'";
    return result;
  }

  if (!is_valid_fault_profile(effective_config.fault_profile)) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Unsupported fault_profile: " + effective_config.fault_profile;
    return result;
  }

  std::error_code ec;
  if (manifest.resolved_input_path.empty() ||
      !std::filesystem::exists(manifest.resolved_input_path, ec) ||
      !std::filesystem::is_regular_file(manifest.resolved_input_path, ec)) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Input archive does not exist: " + PathToUtf8(manifest.resolved_input_path);
    return result;
  }

  std::string sha_err;
  const auto actual_sha = sha256_file_hex(manifest.resolved_input_path, sha_err);
  if (!actual_sha.has_value()) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = sha_err;
    return result;
  }
  if (*actual_sha != manifest.input_sha256) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = "Input archive SHA-256 mismatch: expected " + manifest.input_sha256 +
                           ", got " + *actual_sha;
    return result;
  }

  ArchiveReadResult read_res = archive_reader.ReadCommands(manifest, effective_config.read_order);
  if (read_res.error_kind == ArchiveErrorKind::ValidationError) {
    result.exit_code = 2;
    result.preflight_failed = true;
    result.error_message = read_res.error_code.empty()
                               ? read_res.mcap_read_error
                               : (read_res.error_code + ": " + read_res.mcap_read_error);
    return result;
  }

  ExecutionRecord& rec = result.record;
  rec.schema_version = std::string(kExecSchemaVersion);
  rec.case_id = manifest.case_id;
  rec.input_sha256 = manifest.input_sha256;
  rec.build_info = build_info;
  rec.effective_config = effective_config;
  rec.mcap_read_ok = read_res.mcap_read_ok;
  rec.mcap_read_error = read_res.mcap_read_error;

  sink.WriteRunHeader(rec);

  if (!read_res.mcap_read_ok) {
    sink.WriteReadDiagnostic(false, read_res.mcap_read_error);
    result.exit_code = 0;
    return result;
  }

  uint64_t last_pos = 0;
  for (size_t idx = 0; idx < read_res.commands.size(); ++idx) {
    OrderCommand cmd = read_res.commands[idx];
    if (cmd.input_pos == 0) {
      cmd.input_pos = static_cast<uint64_t>(idx + 1);
    }
    last_pos = cmd.input_pos;

    sink.WriteConsumedCommand(cmd);
    rec.actual_consumed_sequence.push_back(cmd);

    OrderBookStepResult step = adapter.ApplyCommand(cmd, run_side);
    if (step.end_status == CommandEndStatus::Aborted &&
        step.diagnostic.rfind("RoundingPolicyRequired", 0) == 0) {
      result.exit_code = 2;
      result.preflight_failed = true;
      result.error_message = step.diagnostic;
      return result;
    }
    for (const auto& ev : step.events) {
      sink.WriteTraceEvent(ev);
      rec.events.push_back(ev);
    }

    if (effective_config.fault_profile == "abort-before-endmarker-at-pos-3" &&
        cmd.input_pos == 3) {
      result.simulated_abort = true;
      result.exit_code = 0;
      return result;
    }

    CommandEndMarker marker;
    marker.input_pos = cmd.input_pos;
    marker.biz_seq = cmd.biz_seq;
    marker.end_status = step.end_status;
    marker.emitted_event_count = static_cast<uint32_t>(step.events.size());
    marker.source_read_status = "ok";

    sink.WriteCommandEndMarker(marker);
    rec.end_markers.push_back(std::move(marker));
  }

  const VisibilityScope scope = effective_config.sample_full_queue
                                    ? VisibilityScope::FullQueueOrder
                                    : VisibilityScope::TotalsOnly;
  StateSample final_sample = adapter.CaptureStateSample(SamplePoint::EndOfRun, last_pos, scope);
  sink.WriteEndOfRun(final_sample);

  rec.order_reported_active_qty = final_sample.reported_active_qty_by_order;
  rec.order_raw_open_qty = final_sample.raw_open_qty_by_order;
  rec.state_samples.push_back(std::move(final_sample));
  rec.has_clean_eof_summary = true;

  result.exit_code = 0;
  return result;
}

} // namespace replaydelta::core

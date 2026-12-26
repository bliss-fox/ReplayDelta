#include "replaydelta/recovery/recovery_coordinator.hpp"

#include "replaydelta/adapters/orderbook/json_codecs.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/adapters/orderbook/mcap_fixture_writer.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <utility>

namespace replaydelta::recovery {
namespace {

using replaydelta::adapters::orderbook::kOrderBookSnapshotSchemaVersion;
using replaydelta::adapters::orderbook::CommandEndMarker;
using replaydelta::adapters::orderbook::CommandEndStatus;
using replaydelta::adapters::orderbook::OrderBookStepResult;
using replaydelta::adapters::orderbook::OrderCommand;
using replaydelta::adapters::orderbook::RunSide;
using replaydelta::adapters::orderbook::SamplePoint;
using replaydelta::adapters::orderbook::StateSample;
using replaydelta::adapters::orderbook::TraceEvent;
using replaydelta::adapters::orderbook::VisibilityScope;

std::string serialize_step_result(const OrderBookStepResult& r) {
  nlohmann::json evs = nlohmann::json::array();
  for (const auto& ev : r.events) {
    evs.push_back(replaydelta::adapters::orderbook::to_json(ev));
  }
  nlohmann::json j{
      {"end_status", std::string(replaydelta::adapters::orderbook::to_string(r.end_status))},
      {"diagnostic", r.diagnostic},
      {"events", std::move(evs)}};
  return j.dump();
}

bool deserialize_step_result(const std::string& blob,
                             OrderBookStepResult& out,
                             std::string& error) {
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(blob);
  } catch (const std::exception& ex) {
    error = std::string("Invalid result_blob JSON: ") + ex.what();
    return false;
  }
  if (!j.is_object() || !j.contains("end_status") || !j["end_status"].is_string() ||
      !j.contains("events") || !j["events"].is_array()) {
    error = "Malformed result_blob structure";
    return false;
  }
  const auto es = replaydelta::adapters::orderbook::parse_command_end_status(j["end_status"].get<std::string>());
  if (!es.has_value()) {
    error = "Invalid end_status in result_blob";
    return false;
  }
  out.end_status = *es;
  out.diagnostic = j.value("diagnostic", std::string{});
  out.events.clear();
  for (const auto& ej : j["events"]) {
    TraceEvent ev;
    if (!replaydelta::adapters::orderbook::from_json(ej, ev, error)) {
      return false;
    }
    out.events.push_back(std::move(ev));
  }
  return true;
}

bool deserialize_command_blob(const std::string& blob,
                              OrderCommand& out,
                              std::string& error) {
  nlohmann::json j;
  try {
    j = nlohmann::json::parse(blob);
  } catch (const std::exception& ex) {
    error = std::string("Invalid cmd_blob JSON: ") + ex.what();
    return false;
  }
  return replaydelta::adapters::orderbook::from_json(j, out, error);
}

int64_t steady_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

std::string_view to_string(SubmitStatus s) {
  switch (s) {
    case SubmitStatus::Committed: return "Committed";
    case SubmitStatus::ReusedExisting: return "ReusedExisting";
    case SubmitStatus::PayloadConflict: return "PayloadConflict";
    case SubmitStatus::FencedRecoveryRequired: return "FencedRecoveryRequired";
    case SubmitStatus::CommitFailedRetryable: return "CommitFailedRetryable";
    case SubmitStatus::StoreError: return "StoreError";
  }
  return "Unknown";
}

RecoveryCoordinator::RecoveryCoordinator(std::string engine_version,
                                         std::string rule_version,
                                         std::string fault_profile,
                                         std::string pro_rata_rounding_policy)
    : engine_version_(std::move(engine_version)),
      rule_version_(rule_version),
      fault_profile_(fault_profile),
      adapter_(std::move(fault_profile), std::move(rule_version), std::move(pro_rata_rounding_policy)) {}

std::string RecoveryCoordinator::ComputeCanonicalPayloadHash(const OrderCommand& cmd) {
  nlohmann::json canonical{
      {"biz_seq", cmd.biz_seq},
      {"order_id", cmd.order_id},
      {"cmd_type", std::string(replaydelta::adapters::orderbook::to_string(cmd.cmd_type))},
      {"side", std::string(replaydelta::adapters::orderbook::to_string(cmd.side))},
      {"price_ticks", cmd.price_ticks},
      {"qty_lots", cmd.qty_lots}};
  return replaydelta::core::sha256_hex(canonical.dump());
}

bool RecoveryCoordinator::OpenAndRecover(const std::filesystem::path& db_path,
                                         RecoverySummary& summary,
                                         std::string& error) {
  recovered_ready_ = false;
  if (!store_.Open(db_path, error)) {
    fenced_recovery_required_ = true;
    return false;
  }
  return RecoverFromStore(summary, error);
}

bool RecoveryCoordinator::RecoverFromStore(RecoverySummary& summary, std::string& error) {
  summary = RecoverySummary{};
  summary.sqlite_lib_version = JournalStore::SqliteLibVersion();

  recovered_ready_ = false;
  if (!store_.IsOpen()) {
    error = "JournalStore is not open";
    fenced_recovery_required_ = true;
    return false;
  }

  fenced_recovery_required_ = true;
  adapter_.Reset();

  RecoveryMeta meta;
  if (!store_.LoadMeta(meta, error)) {
    return false;
  }

  uint64_t restored_seq = 0;
  std::optional<StoredCheckpoint> cp;
  if (!store_.LoadLatestCheckpoint(cp, error)) {
    return false;
  }

  if (cp.has_value()) {
    if (cp->checkpoint_seq != meta.last_checkpoint_seq) {
      error = "RecoveryMetaMismatch: latest checkpoint_seq (" + std::to_string(cp->checkpoint_seq) +
              ") != recovery_meta.last_checkpoint_seq (" +
              std::to_string(meta.last_checkpoint_seq) + ")";
      return false;
    }
    if (cp->schema_version != kOrderBookSnapshotSchemaVersion) {
      error = "SnapshotIncompatible: schema_version '" + cp->schema_version +
              "' != expected '" + std::string(kOrderBookSnapshotSchemaVersion) + "'";
      return false;
    }
    if (cp->rule_version != rule_version_) {
      error = "SnapshotIncompatible: rule_version '" + cp->rule_version +
              "' != expected '" + rule_version_ + "'";
      return false;
    }
    if (cp->engine_version != engine_version_) {
      error = "SnapshotIncompatible: engine_version '" + cp->engine_version +
              "' != expected '" + engine_version_ + "'";
      return false;
    }
    const std::string actual_sha = replaydelta::core::sha256_hex(cp->state_blob);
    if (actual_sha != cp->state_sha256) {
      error = "SnapshotCorrupted: state_sha256 mismatch (expected " + cp->state_sha256 +
              ", got " + actual_sha + ")";
      return false;
    }
    uint64_t blob_at_seq = 0;
    if (!adapter_.RestoreFullSnapshot(cp->state_blob, blob_at_seq, error)) {
      return false;
    }
    if (blob_at_seq != cp->checkpoint_seq) {
      error = "SnapshotCorrupted: at_seq inside state_blob (" + std::to_string(blob_at_seq) +
              ") != checkpoint_seq (" + std::to_string(cp->checkpoint_seq) + ")";
      return false;
    }
    restored_seq = cp->checkpoint_seq;
  } else {
    if (meta.last_checkpoint_seq != 0) {
      error = "RecoveryMetaMismatch: checkpoints table is empty but recovery_meta.last_checkpoint_seq=" +
              std::to_string(meta.last_checkpoint_seq);
      return false;
    }
  }

  // Replay committed suffix strictly in seq ASC with external side-effect delivery disabled.
  std::vector<CommittedJournalEvent> suffix;
  if (!store_.LoadEventsAfter(restored_seq, suffix, error)) {
    return false;
  }

  uint64_t current_seq = restored_seq;
  for (const auto& ev : suffix) {
    if (ev.seq != current_seq + 1) {
      error = "Journal sequence gap during recovery: expected " +
              std::to_string(current_seq + 1) + ", found " + std::to_string(ev.seq);
      return false;
    }
    OrderCommand cmd;
    if (!deserialize_command_blob(ev.cmd_blob, cmd, error)) {
      return false;
    }
    OrderBookStepResult stored_res;
    if (!deserialize_step_result(ev.result_blob, stored_res, error)) {
      return false;
    }

    const RunSide replay_side =
        !stored_res.events.empty() ? stored_res.events.front().run_side : RunSide::Baseline;
    const OrderBookStepResult replayed_res = adapter_.ApplyCommand(cmd, replay_side);
    if (replayed_res.end_status != stored_res.end_status ||
        replayed_res.events.size() != stored_res.events.size()) {
      error = "RecoveryStepResultMismatch at seq=" + std::to_string(ev.seq) +
              ": replayed status/event_count differs from stored journal result";
      return false;
    }
    for (size_t k = 0; k < replayed_res.events.size(); ++k) {
      const auto& a = replayed_res.events[k];
      const auto& b = stored_res.events[k];
      if (a.output_ordinal != b.output_ordinal ||
          a.event_kind != b.event_kind ||
          a.subject_order_id != b.subject_order_id ||
          a.counterparty_order_id != b.counterparty_order_id ||
          a.price_ticks != b.price_ticks ||
          a.qty_lots != b.qty_lots) {
        error = "RecoveryStepEventMismatch at seq=" + std::to_string(ev.seq) +
                ", output_ordinal=" + std::to_string(k);
        return false;
      }
    }

    const std::string replayed_digest = adapter_.ComputeBookDigest();
    if (replayed_digest != ev.book_digest) {
      error = "RecoveryDigestMismatch at seq=" + std::to_string(ev.seq) +
              ": expected " + ev.book_digest + ", got " + replayed_digest;
      return false;
    }
    current_seq = ev.seq;
  }

  if (current_seq != meta.last_committed_seq) {
    error = "RecoveryMetaMismatch: replayed seq=" + std::to_string(current_seq) +
            " != recovery_meta.last_committed_seq=" + std::to_string(meta.last_committed_seq);
    return false;
  }

  last_committed_seq_ = current_seq;
  fenced_recovery_required_ = false;
  recovered_ready_ = true;

  summary.restored_checkpoint_seq = restored_seq;
  summary.replayed_suffix_events = static_cast<uint64_t>(suffix.size());
  summary.last_committed_seq = last_committed_seq_;
  summary.external_deliveries_during_replay = 0;
  summary.final_book_digest = adapter_.ComputeBookDigest();
  return true;
}

bool RecoveryCoordinator::TakeCheckpoint(uint64_t& out_checkpoint_seq, std::string& error) {
  if (fenced_recovery_required_) {
    error = "FencedRecoveryRequired: cannot take checkpoint before RecoverFromStore completes";
    return false;
  }
  if (!store_.IsOpen() || !recovered_ready_) {
    error = "RecoveryCoordinator is not open; call OpenAndRecover() first";
    return false;
  }
  if (!store_.BeginImmediate(error)) {
    return false;
  }

  StoredCheckpoint cp;
  cp.checkpoint_seq = last_committed_seq_;
  cp.schema_version = std::string(kOrderBookSnapshotSchemaVersion);
  cp.rule_version = rule_version_;
  cp.engine_version = engine_version_;
  cp.state_blob = adapter_.CaptureFullSnapshot(last_committed_seq_);
  cp.state_sha256 = replaydelta::core::sha256_hex(cp.state_blob);

  if (!store_.SaveCheckpointAndAdvanceMeta(cp, error) || !store_.Commit(error)) {
    store_.Rollback();
    return false;
  }

  out_checkpoint_seq = cp.checkpoint_seq;
  return true;
}

SubmitOutcome RecoveryCoordinator::SubmitCommand(const std::string& request_key,
                                                 const OrderCommand& cmd,
                                                 RunSide run_side,
                                                 const SubmitHooks& hooks) {
  SubmitOutcome out;
  if (fenced_recovery_required_) {
    out.status = SubmitStatus::FencedRecoveryRequired;
    out.error_message = "FencedRecoveryRequired: store commit failed previously; call RecoverFromStore() first";
    return out;
  }
  if (!store_.IsOpen() || !recovered_ready_) {
    out.status = SubmitStatus::StoreError;
    out.error_message = "RecoveryCoordinator is not open; call OpenAndRecover() first";
    return out;
  }
  if (request_key.empty()) {
    out.status = SubmitStatus::StoreError;
    out.error_message = "request_key must not be empty";
    return out;
  }

  const std::string payload_hash = ComputeCanonicalPayloadHash(cmd);

  std::string err;
  if (!store_.BeginImmediate(err)) {
    out.status = SubmitStatus::StoreError;
    out.error_message = err;
    return out;
  }

  // Always check authoritative SQLite journal inside BEGIN IMMEDIATE first.
  std::optional<CommittedJournalEvent> existing;
  if (!store_.FindEventByRequestKey(request_key, existing, err)) {
    store_.Rollback();
    out.status = SubmitStatus::StoreError;
    out.error_message = err;
    return out;
  }

  if (existing.has_value()) {
    store_.Rollback();
    if (existing->payload_hash != payload_hash) {
      out.status = SubmitStatus::PayloadConflict;
      out.seq = existing->seq;
      out.error_message = "PayloadConflict for request_key '" + request_key +
                          "': committed payload_hash=" + existing->payload_hash +
                          ", incoming payload_hash=" + payload_hash;
      return out;
    }
    OrderBookStepResult reused_res;
    if (!deserialize_step_result(existing->result_blob, reused_res, err)) {
      out.status = SubmitStatus::StoreError;
      out.error_message = err;
      return out;
    }
    out.status = SubmitStatus::ReusedExisting;
    out.seq = existing->seq;
    out.reused = true;
    out.step_result = std::move(reused_res);
    out.book_digest = existing->book_digest;
    return out;
  }

  RecoveryMeta meta;
  if (!store_.LoadMeta(meta, err)) {
    store_.Rollback();
    out.status = SubmitStatus::StoreError;
    out.error_message = err;
    return out;
  }

  const uint64_t next_seq = meta.last_committed_seq + 1;
  OrderCommand exec_cmd = cmd;
  exec_cmd.input_pos = next_seq;
  if (exec_cmd.raw_locator.empty()) {
    exec_cmd.raw_locator = "sqlite_journal#seq=" + std::to_string(next_seq) +
                           ",request_key=" + request_key;
  }

  // Mutate in-memory order book; from this point on, any commit failure MUST fence and rebuild.
  OrderBookStepResult step_res = adapter_.ApplyCommand(exec_cmd, run_side);
  if (step_res.end_status == replaydelta::adapters::orderbook::CommandEndStatus::Aborted) {
    store_.Rollback();
    fenced_recovery_required_ = true;
    out.status = SubmitStatus::StoreError;
    out.step_result = std::move(step_res);
    out.error_message =
        "CommandAborted: adapter aborted command execution (" +
        out.step_result.diagnostic +
        "); journal transaction rolled back and fenced until RecoverFromStore completes";
    return out;
  }
  const std::string book_digest = adapter_.ComputeBookDigest();

  CommittedJournalEvent journal_ev;
  journal_ev.seq = next_seq;
  journal_ev.request_key = request_key;
  journal_ev.payload_hash = payload_hash;
  journal_ev.cmd_blob = replaydelta::adapters::orderbook::to_json(exec_cmd).dump();
  journal_ev.result_blob = serialize_step_result(step_res);
  journal_ev.book_digest = book_digest;
  journal_ev.committed_at_ns = steady_now_ns();

  const bool inserted = store_.InsertEventAndAdvanceMeta(journal_ev, err);

  bool committed = false;
  if (inserted && !hooks.force_commit_failure) {
    committed = store_.Commit(err);
  } else if (hooks.force_commit_failure) {
    err = "Injected SQLite COMMIT failure";
  }

  if (!committed) {
    store_.Rollback();
    fenced_recovery_required_ = true;
    recovered_ready_ = false;
    out.status = SubmitStatus::CommitFailedRetryable;
    out.error_message = "CommitFailedRetryable: " + err + " (fenced until RecoverFromStore completes)";
    return out;
  }

  last_committed_seq_ = next_seq;

  out.status = SubmitStatus::Committed;
  out.seq = next_seq;
  out.reused = false;
  out.step_result = std::move(step_res);
  out.book_digest = book_digest;
  return out;
}

bool RecoveryCoordinator::CheckStoreIntegrity(std::string& result_out, std::string& error) const {
  return store_.IntegrityCheck(result_out, error);
}

bool RecoveryCoordinator::ExportCommittedToMcap(const std::filesystem::path& out_mcap_path,
                                                const std::string& channel_name,
                                                std::string& error) const {
  if (fenced_recovery_required_) {
    error = "FencedRecoveryRequired: cannot export committed MCAP while memory state is fenced; call RecoverFromStore() first";
    return false;
  }
  if (!store_.IsOpen() || !recovered_ready_) {
    error = "RecoveryCoordinator is not open; call OpenAndRecover() first";
    return false;
  }
  std::vector<CommittedJournalEvent> all_events;
  if (!store_.LoadAllEvents(all_events, error)) {
    return false;
  }

  std::vector<replaydelta::adapters::orderbook::RdOrderFixtureRecord> records;
  records.reserve(all_events.size());
  for (const auto& ev : all_events) {
    OrderCommand cmd;
    if (!deserialize_command_blob(ev.cmd_blob, cmd, error)) {
      return false;
    }
    replaydelta::adapters::orderbook::RdOrderFixtureRecord rec;
    rec.mcap_seq = static_cast<uint32_t>(ev.seq);
    rec.log_time_ns = cmd.raw_log_ns;
    rec.biz_seq = cmd.biz_seq;
    rec.cmd_type = cmd.cmd_type;
    rec.order_id = cmd.order_id;
    rec.side = cmd.side;
    rec.price_ticks = cmd.price_ticks;
    rec.qty_lots = cmd.qty_lots;
    records.push_back(std::move(rec));
  }

  replaydelta::adapters::orderbook::McapFixtureOptions opts;
  opts.channel_topic = channel_name;
  opts.no_message_index = false;
  return replaydelta::adapters::orderbook::McapFixtureWriter::WriteRdOrderMessages(
      out_mcap_path, opts, records, error);
}

bool RecoveryCoordinator::ExportCommittedExecutionRecord(
    const std::string& case_id,
    const std::string& input_sha256,
    const replaydelta::adapters::orderbook::BuildMetadata& build_info,
    const replaydelta::adapters::orderbook::SideConfig& effective_config,
    RunSide run_side,
    replaydelta::adapters::orderbook::ExecutionRecord& out_record,
    std::string& error) const {
  if (fenced_recovery_required_) {
    error = "FencedRecoveryRequired: cannot export ExecutionRecord while memory state is fenced; call RecoverFromStore() first";
    return false;
  }
  if (!store_.IsOpen() || !recovered_ready_) {
    error = "RecoveryCoordinator is not open; call OpenAndRecover() first";
    return false;
  }
  std::vector<CommittedJournalEvent> all_events;
  if (!store_.LoadAllEvents(all_events, error)) {
    return false;
  }

  out_record = replaydelta::adapters::orderbook::ExecutionRecord{};
  out_record.schema_version = std::string(replaydelta::adapters::orderbook::kExecSchemaVersion);
  out_record.case_id = case_id;
  out_record.input_sha256 = input_sha256;
  out_record.build_info = build_info;
  out_record.effective_config = effective_config;
  out_record.mcap_read_ok = true;
  out_record.has_clean_eof_summary = true;

  uint64_t last_pos = 0;
  for (const auto& ev : all_events) {
    OrderCommand cmd;
    if (!deserialize_command_blob(ev.cmd_blob, cmd, error)) {
      return false;
    }
    OrderBookStepResult step_res;
    if (!deserialize_step_result(ev.result_blob, step_res, error)) {
      return false;
    }
    cmd.input_pos = ev.seq;
    last_pos = cmd.input_pos;
    out_record.actual_consumed_sequence.push_back(cmd);

    for (auto& te : step_res.events) {
      te.run_side = run_side;
      te.input_pos = cmd.input_pos;
      if (te.raw_locator.empty()) {
        te.raw_locator = "sqlite_journal#seq=" + std::to_string(ev.seq) +
                         ",output_ordinal=" + std::to_string(te.output_ordinal);
      }
      out_record.events.push_back(te);
    }

    CommandEndMarker marker;
    marker.input_pos = cmd.input_pos;
    marker.biz_seq = cmd.biz_seq;
    marker.end_status = step_res.end_status;
    marker.emitted_event_count = static_cast<uint32_t>(step_res.events.size());
    marker.source_read_status = "ok";
    out_record.end_markers.push_back(std::move(marker));
  }

  const VisibilityScope scope = effective_config.sample_full_queue
                                    ? VisibilityScope::FullQueueOrder
                                    : VisibilityScope::TotalsOnly;
  StateSample final_sample = adapter_.CaptureStateSample(SamplePoint::EndOfRun, last_pos, scope);
  out_record.order_reported_active_qty = final_sample.reported_active_qty_by_order;
  out_record.order_raw_open_qty = final_sample.raw_open_qty_by_order;
  out_record.state_samples.push_back(std::move(final_sample));
  return true;
}

} // namespace replaydelta::recovery

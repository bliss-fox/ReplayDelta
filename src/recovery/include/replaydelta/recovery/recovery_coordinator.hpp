#pragma once

#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/model/types.hpp"
#include "replaydelta/recovery/journal_store.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace replaydelta::recovery {

enum class SubmitStatus {
  Committed,
  ReusedExisting,
  PayloadConflict,
  FencedRecoveryRequired,
  CommitFailedRetryable,
  StoreError
};

std::string_view to_string(SubmitStatus s);

struct SubmitHooks {
  // Invoked after in-memory book mutation and journal INSERT, right before COMMIT.
  std::function<void()> before_commit_hook;
  // Simulates a SQLite COMMIT failure to verify fencing and rebuild.
  bool force_commit_failure{false};
  // Invoked after SQLite COMMIT succeeds, before returning receipt to caller.
  std::function<void()> after_commit_before_receipt_hook;
};

struct SubmitOutcome {
  SubmitStatus status{SubmitStatus::StoreError};
  uint64_t seq{0};
  bool reused{false};
  replaydelta::core::OrderBookStepResult step_result;
  std::string book_digest;
  std::string error_message;
};

struct RecoverySummary {
  uint64_t restored_checkpoint_seq{0};
  uint64_t replayed_suffix_events{0};
  uint64_t last_committed_seq{0};
  uint64_t external_deliveries_during_replay{0};
  std::string final_book_digest;
  std::string sqlite_lib_version;
};

class RecoveryCoordinator {
public:
  explicit RecoveryCoordinator(
      std::string engine_version = "reference_book_v2",
      std::string rule_version = "price_time_fifo_v1",
      std::string fault_profile = "none",
      std::string pro_rata_rounding_policy = "");

  bool OpenAndRecover(const std::filesystem::path& db_path,
                      RecoverySummary& summary,
                      std::string& error);

  bool RecoverFromStore(RecoverySummary& summary, std::string& error);
  bool TakeCheckpoint(uint64_t& out_checkpoint_seq, std::string& error);

  SubmitOutcome SubmitCommand(const std::string& request_key,
                              const replaydelta::core::OrderCommand& cmd,
                              replaydelta::core::RunSide run_side = replaydelta::core::RunSide::Baseline,
                              const SubmitHooks& hooks = {});

  bool IsFenced() const noexcept { return fenced_recovery_required_; }
  uint64_t LastCommittedSeq() const noexcept { return last_committed_seq_; }
  uint64_t LastCheckpointSeq() const noexcept { return last_checkpoint_seq_; }
  uint64_t ExternalDeliveryCount() const noexcept { return external_delivery_count_; }

  const replaydelta::adapters::orderbook::ReferenceBookAdapter& Adapter() const noexcept {
    return adapter_;
  }
  const JournalStore& Store() const noexcept { return store_; }

  bool CheckStoreIntegrity(std::string& result_out, std::string& error) const;

  // Export ONLY committed SQLite journal_events to an MCAP archive (never used for recovery).
  bool ExportCommittedToMcap(const std::filesystem::path& out_mcap_path,
                             const std::string& channel_name,
                             std::string& error) const;

  // Build a complete Phase 1 ExecutionRecord from committed SQLite journal_events + final book state.
  bool ExportCommittedExecutionRecord(const std::string& case_id,
                                      const std::string& input_sha256,
                                      const replaydelta::core::BuildMetadata& build_info,
                                      const replaydelta::core::SideConfig& effective_config,
                                      replaydelta::core::RunSide run_side,
                                      replaydelta::core::ExecutionRecord& out_record,
                                      std::string& error) const;

  static std::string ComputeCanonicalPayloadHash(const replaydelta::core::OrderCommand& cmd);

private:
  struct CachedReceipt {
    uint64_t seq{0};
    std::string payload_hash;
    replaydelta::core::OrderBookStepResult step_result;
    std::string book_digest;
  };

  std::string engine_version_;
  std::string rule_version_;
  std::string fault_profile_;
  replaydelta::adapters::orderbook::ReferenceBookAdapter adapter_;
  JournalStore store_;
  bool fenced_recovery_required_{false};
  uint64_t last_committed_seq_{0};
  uint64_t last_checkpoint_seq_{0};
  uint64_t external_delivery_count_{0};
  std::unordered_map<std::string, CachedReceipt> dedup_cache_;
};

} // namespace replaydelta::recovery

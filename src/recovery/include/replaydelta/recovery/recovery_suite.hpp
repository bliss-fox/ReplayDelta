#pragma once

#include "replaydelta/core/report/diff_report.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace replaydelta::recovery {

struct RecoverySuiteSummary {
  bool all_checks_passed{false};
  std::string sqlite_lib_version;
  uint64_t before_commit_recovered_seq{0};
  uint64_t after_commit_checkpoint_seq{0};
  uint64_t after_commit_replayed_suffix{0};
  bool buyers_1_to_37_exact_order{false};
  bool resting_38_to_100_exact_order{false};
  bool retry_after_advance_reused{false};
  bool payload_conflict_rejected{false};
  std::string before_integrity;
  std::string after_integrity;
};

// Runs the full 100-equal-price-buys SQLite WAL recovery acceptance suite in-process
// (no subprocess self-spawning): pre-commit abort/rollback, post-commit lost receipt
// recovery from checkpoint + WAL suffix, idempotent retries across state advance,
// payload conflict rejection, MCAP export, and comparison against uninterrupted baseline.
bool RunOrderBookRecoverySuite(const std::filesystem::path& out_dir,
                               RecoverySuiteSummary& out_suite,
                               replaydelta::core::DiffReport& out_report,
                               std::string& error);

} // namespace replaydelta::recovery

#pragma once

#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::adapters::genesis {

struct GenesisWorldImportOptions {
  std::string case_id;
  std::string description;
  uint64_t baseline_revision{1};
  uint64_t candidate_revision{2};
  QualificationLevel requested_level{QualificationLevel::LevelB_FullInitialRerun};
  // If empty, defaults to {"mass_kg", "density_kg_m3", "thickness_mm", "step_us", "steps"}.
  std::vector<std::string> pinned_parameters;
  std::string expected_varied_parameter;
  // Opt-in Phase 6A multi-step Chrono snapshot ingestion (preserves Phase 4A default behavior).
  bool include_snapshots{false};
  // Required together with include_snapshots and allow_synthetic_checkpoint_slice when
  // requested_level == LevelC_CheckpointResume on a t=0 world_release JSON.
  bool allow_synthetic_checkpoint_slice{false};
  std::string checkpoint_ref;
  std::optional<uint64_t> checkpoint_time_us;
};

struct GenesisWorldImportResult {
  std::filesystem::path case_json_path;
  std::filesystem::path baseline_trace_path;
  std::filesystem::path candidate_trace_path;
  std::string baseline_world_sha256;
  std::string candidate_world_sha256;
  std::string baseline_status;
  std::string candidate_status;
  QualificationLevel effective_qualification_level{QualificationLevel::LevelA_ReadOnlyTraceAudit};
  bool synthetic_checkpoint_slice{false};
  size_t baseline_snapshots_imported{0};
  size_t candidate_snapshots_imported{0};
};

// Read-only importer projecting authentic Genesis `world_release.exe` JSON output into
// frozen `rd.genesis.case.v1` + `rd.genesis.trace.v1` artifacts without modifying Genesis.
class GenesisWorldImporter {
public:
  // Converts a finite JSON number token (including scientific notation like 1.42e-14)
  // into an exact canonical fixed-point base-10 decimal string accepted by ExactDecimal::Parse.
  static std::optional<std::string> JsonNumberToFixedDecimal(const std::string& json_number_token);

  static bool ImportWorldRunPair(const std::filesystem::path& baseline_world_json,
                                 const std::filesystem::path& candidate_world_json,
                                 const GenesisWorldImportOptions& options,
                                 const std::filesystem::path& out_dir,
                                 GenesisWorldImportResult& out_result,
                                 std::string& error);
};

} // namespace replaydelta::adapters::genesis

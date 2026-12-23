#pragma once

#include "replaydelta/core/model/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::core::analysis {

struct ChunkDigest {
  size_t chunk_index{0};
  uint64_t start_pos{0};
  uint64_t end_pos{0};
  size_t command_count{0};
  size_t event_count{0};
  bool has_end_state_sample{false};
  std::string digest_sha256;

  bool operator==(const ChunkDigest&) const = default;
};

struct ChunkDiffLocation {
  bool diverged{false};
  size_t total_baseline_chunks{0};
  size_t total_candidate_chunks{0};
  size_t chunks_skipped{0};
  std::optional<size_t> first_divergent_chunk_index;
  uint64_t chunk_start_pos{0};
  uint64_t chunk_end_pos{0};
  std::string baseline_chunk_sha256;
  std::string candidate_chunk_sha256;

  std::optional<uint64_t> first_diff_input_pos;
  std::optional<uint32_t> first_diff_output_ordinal;
  std::string diff_kind;   // "InputDiff" | "EventDiff" | "EndMarkerDiff" | "StateSampleDiff" | "ChunkLengthDiff"
  std::string field_name;
  std::string baseline_value;
  std::string candidate_value;
  std::string baseline_locator;
  std::string candidate_locator;
};

class ChunkDigester {
public:
  static constexpr size_t kDefaultChunkSize = 256;

  // Partitions commands strictly along complete command boundaries (never mid-command),
  // splitting when either `chunk_size` commands are accumulated or `input_pos` hits an
  // explicit checkpoint boundary.
  static std::vector<ChunkDigest> ComputeChunkDigests(
      const ExecutionRecord& record,
      size_t chunk_size = kDefaultChunkSize,
      const std::vector<uint64_t>& checkpoint_positions = {});
};

class BlockDiffLocator {
public:
  // Scans chunk digests sequentially (never binary-searching non-monotonic point states),
  // skips identical prefix chunks, and expands ONLY the first divergent chunk to locate
  // the exact first input/event/marker/state difference.
  static ChunkDiffLocation LocateFirstDivergentChunk(
      const ExecutionRecord& baseline,
      const ExecutionRecord& candidate,
      size_t chunk_size = ChunkDigester::kDefaultChunkSize,
      const std::vector<uint64_t>& checkpoint_positions = {});
};

} // namespace replaydelta::core::analysis

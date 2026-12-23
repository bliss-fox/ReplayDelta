#pragma once

#include "replaydelta/core/interfaces/i_order_book_adapter.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace replaydelta::adapters::orderbook {

inline constexpr std::string_view kOrderBookSnapshotSchemaVersion = "rd.snapshot.v1";

class ReferenceBookAdapter final : public replaydelta::core::IOrderBookAdapter {
public:
  explicit ReferenceBookAdapter(std::string fault_profile = "none",
                                std::string rule_version = "price_time_fifo_v1",
                                std::string pro_rata_rounding_policy = "");
  ~ReferenceBookAdapter() override;

  ReferenceBookAdapter(const ReferenceBookAdapter&) = delete;
  ReferenceBookAdapter& operator=(const ReferenceBookAdapter&) = delete;
  ReferenceBookAdapter(ReferenceBookAdapter&&) noexcept;
  ReferenceBookAdapter& operator=(ReferenceBookAdapter&&) noexcept;

  std::string EngineId() const override;
  const std::string& RuleVersion() const;
  const std::string& ProRataRoundingPolicy() const;

  void Reset();

  replaydelta::core::OrderBookStepResult ApplyCommand(
      const replaydelta::core::OrderCommand& cmd,
      replaydelta::core::RunSide run_side) override;

  replaydelta::core::StateSample CaptureStateSample(
      replaydelta::core::SamplePoint point,
      uint64_t after_input_pos,
      replaydelta::core::VisibilityScope requested_scope) const override;

  // Phase 2A: Deterministic full snapshot capture & restore (preserves ordered
  // per-price queues and full cross-snapshot OrderAccounting baseline).
  std::string CaptureFullSnapshot(uint64_t at_seq) const;
  bool RestoreFullSnapshot(const std::string& state_blob,
                           uint64_t& out_at_seq,
                           std::string& error);
  std::string ComputeBookDigest() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace replaydelta::adapters::orderbook

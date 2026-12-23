#pragma once

#include "replaydelta/core/interfaces/i_order_book_adapter.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace replaydelta::adapters::orderbook {

class ReferenceBookAdapter final : public replaydelta::core::IOrderBookAdapter {
public:
  explicit ReferenceBookAdapter(std::string fault_profile = "none");
  ~ReferenceBookAdapter() override;

  ReferenceBookAdapter(const ReferenceBookAdapter&) = delete;
  ReferenceBookAdapter& operator=(const ReferenceBookAdapter&) = delete;
  ReferenceBookAdapter(ReferenceBookAdapter&&) noexcept;
  ReferenceBookAdapter& operator=(ReferenceBookAdapter&&) noexcept;

  std::string EngineId() const override;

  replaydelta::core::OrderBookStepResult ApplyCommand(
      const replaydelta::core::OrderCommand& cmd,
      replaydelta::core::RunSide run_side) override;

  replaydelta::core::StateSample CaptureStateSample(
      replaydelta::core::SamplePoint point,
      uint64_t after_input_pos,
      replaydelta::core::VisibilityScope requested_scope) const override;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace replaydelta::adapters::orderbook

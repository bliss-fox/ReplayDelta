#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace replaydelta::adapters::orderbook {

class LiquibookAdapter final : public IOrderBookAdapter {
public:
  explicit LiquibookAdapter(std::string fault_profile = "none");
  ~LiquibookAdapter() override;

  LiquibookAdapter(const LiquibookAdapter&) = delete;
  LiquibookAdapter& operator=(const LiquibookAdapter&) = delete;
  LiquibookAdapter(LiquibookAdapter&&) noexcept;
  LiquibookAdapter& operator=(LiquibookAdapter&&) noexcept;

  std::string EngineId() const override;

  OrderBookStepResult ApplyCommand(
      const OrderCommand& cmd,
      RunSide run_side) override;

  StateSample CaptureStateSample(
      SamplePoint point,
      uint64_t after_input_pos,
      VisibilityScope requested_scope) const override;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace replaydelta::adapters::orderbook

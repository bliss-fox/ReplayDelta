#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace replaydelta::adapters::genesis {

// Exact fixed-point base-10 decimal arithmetic (zero IEEE-754 float drift).
// Preserves exact physical source values and Genesis-declared tolerances.
class ExactDecimal {
public:
  ExactDecimal() = default;
  ExactDecimal(int64_t mantissa, uint32_t scale) noexcept
      : mantissa_(mantissa), scale_(scale) {
    Normalize();
  }

  static std::optional<ExactDecimal> Parse(std::string_view text);

  int64_t Mantissa() const noexcept { return mantissa_; }
  uint32_t Scale() const noexcept { return scale_; }
  bool IsNegative() const noexcept { return mantissa_ < 0; }
  bool IsZero() const noexcept { return mantissa_ == 0; }

  // Returns std::nullopt on int64 overflow during scale alignment.
  static std::optional<int> Compare(const ExactDecimal& a, const ExactDecimal& b) noexcept;
  static std::optional<ExactDecimal> Add(const ExactDecimal& a, const ExactDecimal& b) noexcept;
  static std::optional<ExactDecimal> Subtract(const ExactDecimal& a, const ExactDecimal& b) noexcept;
  static std::optional<ExactDecimal> AbsDiff(const ExactDecimal& a, const ExactDecimal& b) noexcept;

  // Overflow-free exact base-10 string decimal arithmetic for arbitrary-scale physical
  // snapshots (e.g. Chrono time-series observables and work-energy residuals).
  static std::optional<std::string> DecimalNormalize(std::string_view text);
  static std::optional<int> DecimalCompare(std::string_view a, std::string_view b);
  static std::optional<std::string> DecimalAdd(std::string_view a, std::string_view b);
  static std::optional<std::string> DecimalSubtract(std::string_view a, std::string_view b);
  static std::optional<std::string> DecimalAbsDiff(std::string_view a, std::string_view b);

  std::string ToString() const;

  bool operator==(const ExactDecimal& other) const noexcept {
    const auto cmp = Compare(*this, other);
    return cmp.has_value() && *cmp == 0;
  }
  bool operator!=(const ExactDecimal& other) const noexcept { return !(*this == other); }

private:
  void Normalize() noexcept;

  int64_t mantissa_{0};
  uint32_t scale_{0};
};

} // namespace replaydelta::adapters::genesis

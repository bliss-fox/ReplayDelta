#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace replaydelta::core {

// Arbitrary-precision base-10 decimal value (no int64 overflow, no IEEE-754 rounding drift).
// Supports fixed decimal and scientific notation (e.g. "1.4210854715202004e-14", "-0.005").
class BigDecimal {
public:
  BigDecimal() = default;

  static std::optional<BigDecimal> Parse(std::string_view text);
  static std::optional<BigDecimal> FromJsonNumber(const nlohmann::json& value);

  bool IsZero() const noexcept { return digits_ == "0"; }
  bool IsNegative() const noexcept { return negative_ && digits_ != "0"; }

  BigDecimal Abs() const;
  BigDecimal Negated() const;
  std::string ToString() const;

  static int Compare(const BigDecimal& a, const BigDecimal& b) noexcept;
  static BigDecimal Add(const BigDecimal& a, const BigDecimal& b);
  static BigDecimal Subtract(const BigDecimal& a, const BigDecimal& b);
  static BigDecimal Multiply(const BigDecimal& a, const BigDecimal& b);
  static BigDecimal AbsDiff(const BigDecimal& a, const BigDecimal& b);

  // Symmetric tolerance check:
  //   |a - b| <= max(abs_tol, rel_tol * max(|a|, |b|))
  // If both abs_tol and rel_tol are absent, requires exact equality (|a - b| == 0).
  static bool IsWithinTolerance(const BigDecimal& a,
                                const BigDecimal& b,
                                const std::optional<BigDecimal>& abs_tol,
                                const std::optional<BigDecimal>& rel_tol);

  bool operator==(const BigDecimal& other) const noexcept { return Compare(*this, other) == 0; }
  bool operator!=(const BigDecimal& other) const noexcept { return Compare(*this, other) != 0; }
  bool operator<(const BigDecimal& other) const noexcept { return Compare(*this, other) < 0; }
  bool operator<=(const BigDecimal& other) const noexcept { return Compare(*this, other) <= 0; }
  bool operator>(const BigDecimal& other) const noexcept { return Compare(*this, other) > 0; }
  bool operator>=(const BigDecimal& other) const noexcept { return Compare(*this, other) >= 0; }

private:
  BigDecimal(bool negative, std::string digits, size_t scale);
  void Normalize();

  bool negative_{false};
  std::string digits_{"0"}; // Unscaled non-negative base-10 digits, no leading zeros ("0" for zero).
  size_t scale_{0};         // Number of digits after decimal point.
};

// Convenience string-based decimal operations.
std::optional<std::string> DecimalNormalize(std::string_view text);
std::optional<int> DecimalCompare(std::string_view a, std::string_view b);
std::optional<std::string> DecimalAdd(std::string_view a, std::string_view b);
std::optional<std::string> DecimalSubtract(std::string_view a, std::string_view b);
std::optional<std::string> DecimalAbsDiff(std::string_view a, std::string_view b);

} // namespace replaydelta::core

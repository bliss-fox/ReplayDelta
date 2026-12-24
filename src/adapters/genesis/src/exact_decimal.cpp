#include "replaydelta/adapters/genesis/exact_decimal.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

namespace replaydelta::adapters::genesis {
namespace {

bool checked_mul_pow10(int64_t value, uint32_t exp, int64_t& out) noexcept {
  out = value;
  if (out == 0 || exp == 0) {
    return true;
  }
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
  for (uint32_t i = 0; i < exp; ++i) {
    if (out > kMax / 10 || out < kMin / 10) {
      return false;
    }
    out *= 10;
  }
  return true;
}

bool align_scales(const ExactDecimal& a,
                  const ExactDecimal& b,
                  int64_t& ma,
                  int64_t& mb,
                  uint32_t& common_scale) noexcept {
  common_scale = std::max(a.Scale(), b.Scale());
  if (!checked_mul_pow10(a.Mantissa(), common_scale - a.Scale(), ma)) {
    return false;
  }
  if (!checked_mul_pow10(b.Mantissa(), common_scale - b.Scale(), mb)) {
    return false;
  }
  return true;
}

size_t uint64_to_digits(uint64_t v, char (&buf)[24]) noexcept {
  char tmp[24];
  size_t n = 0;
  do {
    tmp[n++] = static_cast<char>('0' + (v % 10));
    v /= 10;
  } while (v > 0);
  for (size_t i = 0; i < n; ++i) {
    buf[i] = tmp[n - 1 - i];
  }
  return n;
}

} // namespace

void ExactDecimal::Normalize() noexcept {
  if (mantissa_ == 0) {
    scale_ = 0;
    return;
  }
  while (scale_ > 0 && (mantissa_ % 10) == 0) {
    mantissa_ /= 10;
    --scale_;
  }
}

std::optional<ExactDecimal> ExactDecimal::Parse(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  size_t i = 0;
  bool negative = false;
  if (text[i] == '-') {
    negative = true;
    ++i;
  } else if (text[i] == '+') {
    ++i;
  }
  if (i >= text.size()) {
    return std::nullopt;
  }

  size_t dot_pos = std::string_view::npos;
  bool seen_digit = false;
  for (size_t k = i; k < text.size(); ++k) {
    const char ch = text[k];
    if (ch == '.') {
      if (dot_pos != std::string_view::npos) {
        return std::nullopt;
      }
      dot_pos = k;
    } else if (ch >= '0' && ch <= '9') {
      seen_digit = true;
    } else {
      return std::nullopt;
    }
  }
  if (!seen_digit) {
    return std::nullopt;
  }

  std::string_view int_part = (dot_pos == std::string_view::npos)
                                  ? text.substr(i)
                                  : text.substr(i, dot_pos - i);
  std::string_view frac_part = (dot_pos == std::string_view::npos)
                                   ? std::string_view{}
                                   : text.substr(dot_pos + 1);

  // Strip insignificant leading/trailing zeros before accumulating so values like
  // "1.0000000000000000000" never trigger spurious int64 overflow.
  while (!int_part.empty() && int_part.front() == '0') {
    int_part.remove_prefix(1);
  }
  while (!frac_part.empty() && frac_part.back() == '0') {
    frac_part.remove_suffix(1);
  }

  if (int_part.empty() && frac_part.empty()) {
    return ExactDecimal(0, 0);
  }

  uint32_t scale = 0;
  uint64_t accum = 0;
  constexpr uint64_t kMaxPos = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

  for (char ch : int_part) {
    const uint64_t digit = static_cast<uint64_t>(ch - '0');
    if (accum > (kMaxPos - digit) / 10) {
      return std::nullopt;
    }
    accum = accum * 10 + digit;
  }
  for (char ch : frac_part) {
    if (scale == std::numeric_limits<uint32_t>::max()) {
      return std::nullopt;
    }
    const uint64_t digit = static_cast<uint64_t>(ch - '0');
    if (accum > (kMaxPos - digit) / 10) {
      return std::nullopt;
    }
    accum = accum * 10 + digit;
    ++scale;
  }

  const int64_t signed_val = negative ? -static_cast<int64_t>(accum) : static_cast<int64_t>(accum);
  return ExactDecimal(signed_val, scale);
}

std::optional<int> ExactDecimal::Compare(const ExactDecimal& a, const ExactDecimal& b) noexcept {
  if (a.mantissa_ == 0 && b.mantissa_ == 0) {
    return 0;
  }
  if (a.mantissa_ < 0 && b.mantissa_ >= 0) {
    return -1;
  }
  if (a.mantissa_ >= 0 && b.mantissa_ < 0) {
    return 1;
  }
  if (a.mantissa_ == 0) {
    return b.mantissa_ > 0 ? -1 : 1;
  }
  if (b.mantissa_ == 0) {
    return a.mantissa_ > 0 ? 1 : -1;
  }

  const bool neg = (a.mantissa_ < 0);
  const uint64_t mag_a = neg ? static_cast<uint64_t>(-(a.mantissa_ + 1)) + 1ULL
                             : static_cast<uint64_t>(a.mantissa_);
  const uint64_t mag_b = neg ? static_cast<uint64_t>(-(b.mantissa_ + 1)) + 1ULL
                             : static_cast<uint64_t>(b.mantissa_);

  char da[24];
  char db[24];
  const size_t la = uint64_to_digits(mag_a, da);
  const size_t lb = uint64_to_digits(mag_b, db);

  const int64_t exp_a = static_cast<int64_t>(la) - 1 - static_cast<int64_t>(a.scale_);
  const int64_t exp_b = static_cast<int64_t>(lb) - 1 - static_cast<int64_t>(b.scale_);

  int mag_cmp = 0;
  if (exp_a != exp_b) {
    mag_cmp = (exp_a < exp_b) ? -1 : 1;
  } else {
    const size_t max_len = std::max(la, lb);
    for (size_t i = 0; i < max_len; ++i) {
      const char ca = (i < la) ? da[i] : '0';
      const char cb = (i < lb) ? db[i] : '0';
      if (ca != cb) {
        mag_cmp = (ca < cb) ? -1 : 1;
        break;
      }
    }
  }
  return neg ? -mag_cmp : mag_cmp;
}

std::optional<ExactDecimal> ExactDecimal::Subtract(const ExactDecimal& a,
                                                   const ExactDecimal& b) noexcept {
  int64_t ma = 0;
  int64_t mb = 0;
  uint32_t scale = 0;
  if (!align_scales(a, b, ma, mb, scale)) {
    return std::nullopt;
  }
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
  if ((mb < 0 && ma > kMax + mb) || (mb > 0 && ma < kMin + mb)) {
    return std::nullopt;
  }
  return ExactDecimal(ma - mb, scale);
}

std::optional<ExactDecimal> ExactDecimal::AbsDiff(const ExactDecimal& a,
                                                  const ExactDecimal& b) noexcept {
  auto diff = Subtract(a, b);
  if (!diff.has_value()) {
    return std::nullopt;
  }
  if (diff->mantissa_ == std::numeric_limits<int64_t>::min()) {
    return std::nullopt;
  }
  if (diff->mantissa_ < 0) {
    diff->mantissa_ = -diff->mantissa_;
  }
  return diff;
}

std::string ExactDecimal::ToString() const {
  if (mantissa_ == 0) {
    return "0";
  }
  const bool neg = mantissa_ < 0;
  const uint64_t mag = neg ? static_cast<uint64_t>(-(mantissa_ + 1)) + 1ULL
                           : static_cast<uint64_t>(mantissa_);
  std::string digits = std::to_string(mag);
  std::string out;
  if (neg) {
    out.push_back('-');
  }
  if (scale_ == 0) {
    out.append(digits);
    return out;
  }
  if (digits.size() <= scale_) {
    out.append("0.");
    out.append(scale_ - digits.size(), '0');
    out.append(digits);
    return out;
  }
  const size_t split = digits.size() - scale_;
  out.append(digits.substr(0, split));
  out.push_back('.');
  out.append(digits.substr(split));
  return out;
}

} // namespace replaydelta::adapters::genesis

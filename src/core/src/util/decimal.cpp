#include "replaydelta/core/util/decimal.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <vector>

namespace replaydelta::core {

namespace {

constexpr size_t kMaxDecimalDigits = 1024;
constexpr size_t kMaxDecimalScale = 1024;
constexpr uint64_t kMaxExponentMag = 512;

int compare_uint_digits(const std::string& a, const std::string& b) noexcept {
  if (a.size() != b.size()) {
    return a.size() < b.size() ? -1 : 1;
  }
  const int c = a.compare(b);
  return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

std::string add_uint_digits(const std::string& a, const std::string& b) {
  std::string res;
  res.reserve(std::max(a.size(), b.size()) + 1);
  size_t i = a.size();
  size_t j = b.size();
  int carry = 0;
  while (i > 0 || j > 0 || carry > 0) {
    const int da = (i > 0) ? (a[--i] - '0') : 0;
    const int db = (j > 0) ? (b[--j] - '0') : 0;
    const int s = da + db + carry;
    res.push_back(static_cast<char>('0' + (s % 10)));
    carry = s / 10;
  }
  std::reverse(res.begin(), res.end());
  return res;
}

// Assumes a >= b numerically.
std::string sub_uint_digits(const std::string& a, const std::string& b) {
  std::string res;
  res.reserve(a.size());
  size_t i = a.size();
  size_t j = b.size();
  int borrow = 0;
  while (i > 0) {
    int d = (a[--i] - '0') - borrow - ((j > 0) ? (b[--j] - '0') : 0);
    if (d < 0) {
      d += 10;
      borrow = 1;
    } else {
      borrow = 0;
    }
    res.push_back(static_cast<char>('0' + d));
  }
  std::reverse(res.begin(), res.end());
  return res;
}

std::string mul_uint_digits(const std::string& a, const std::string& b) {
  if (a == "0" || b == "0") {
    return "0";
  }
  std::vector<int> acc(a.size() + b.size(), 0);
  for (size_t i = a.size(); i > 0; --i) {
    const int da = a[i - 1] - '0';
    for (size_t j = b.size(); j > 0; --j) {
      const int db = b[j - 1] - '0';
      const size_t pos = (i - 1) + (j - 1) + 1;
      acc[pos] += da * db;
    }
  }
  for (size_t k = acc.size(); k > 1; --k) {
    acc[k - 2] += acc[k - 1] / 10;
    acc[k - 1] %= 10;
  }
  std::string out;
  out.reserve(acc.size());
  size_t first = 0;
  while (first < acc.size() && acc[first] == 0) {
    ++first;
  }
  if (first == acc.size()) {
    return "0";
  }
  for (size_t k = first; k < acc.size(); ++k) {
    out.push_back(static_cast<char>('0' + acc[k]));
  }
  return out;
}

} // namespace

BigDecimal::BigDecimal(bool negative, std::string digits, size_t scale)
    : negative_(negative), digits_(std::move(digits)), scale_(scale) {
  Normalize();
}

void BigDecimal::Normalize() {
  const size_t first_nz = digits_.find_first_not_of('0');
  if (first_nz == std::string::npos) {
    negative_ = false;
    digits_ = "0";
    scale_ = 0;
    return;
  }
  if (first_nz > 0) {
    digits_.erase(0, first_nz);
  }
  while (scale_ > 0 && !digits_.empty() && digits_.back() == '0') {
    digits_.pop_back();
    --scale_;
  }
  if (digits_.empty() || digits_ == "0") {
    negative_ = false;
    digits_ = "0";
    scale_ = 0;
  }
}

std::optional<BigDecimal> BigDecimal::Parse(std::string_view text) {
  // Trim surrounding ASCII whitespace.
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' ||
                           text.front() == '\r' || text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                           text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  if (text.empty() || text.size() > (kMaxDecimalDigits + 16)) {
    return std::nullopt;
  }

  size_t i = 0;
  bool neg = false;
  if (text[i] == '-') {
    neg = true;
    ++i;
  } else if (text[i] == '+') {
    ++i;
  }
  if (i >= text.size()) {
    return std::nullopt;
  }

  const size_t exp_pos = text.find_first_of("eE", i);
  const std::string_view mant = (exp_pos == std::string_view::npos)
                                    ? text.substr(i)
                                    : text.substr(i, exp_pos - i);
  if (mant.empty()) {
    return std::nullopt;
  }

  int64_t exp10 = 0;
  if (exp_pos != std::string_view::npos) {
    const std::string_view exp_sv = text.substr(exp_pos + 1);
    if (exp_sv.empty()) {
      return std::nullopt;
    }
    bool exp_neg = false;
    size_t e_start = 0;
    if (exp_sv[0] == '+') {
      e_start = 1;
    } else if (exp_sv[0] == '-') {
      exp_neg = true;
      e_start = 1;
    }
    if (e_start >= exp_sv.size()) {
      return std::nullopt;
    }
    for (size_t k = e_start; k < exp_sv.size(); ++k) {
      if (exp_sv[k] < '0' || exp_sv[k] > '9') {
        return std::nullopt;
      }
    }
    uint64_t exp_mag = 0;
    const char* begin = exp_sv.data() + e_start;
    const char* end = exp_sv.data() + exp_sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, exp_mag);
    if (ec != std::errc{} || ptr != end || exp_mag > kMaxExponentMag) {
      return std::nullopt;
    }
    exp10 = exp_neg ? -static_cast<int64_t>(exp_mag) : static_cast<int64_t>(exp_mag);
  }

  size_t dot_pos = std::string_view::npos;
  bool seen_digit = false;
  for (size_t k = 0; k < mant.size(); ++k) {
    const char ch = mant[k];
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

  const std::string_view int_part = (dot_pos == std::string_view::npos)
                                        ? mant
                                        : mant.substr(0, dot_pos);
  const std::string_view frac_part = (dot_pos == std::string_view::npos)
                                         ? std::string_view{}
                                         : mant.substr(dot_pos + 1);

  std::string digits;
  digits.reserve(int_part.size() + frac_part.size());
  digits.append(int_part);
  digits.append(frac_part);

  const size_t first_nz = digits.find_first_not_of('0');
  if (first_nz == std::string::npos) {
    return BigDecimal{};
  }
  digits.erase(0, first_nz);

  const int64_t shift = exp10 - static_cast<int64_t>(frac_part.size());
  size_t scale = 0;
  if (shift >= 0) {
    const size_t pad = static_cast<size_t>(shift);
    if (digits.size() + pad > kMaxDecimalDigits) {
      return std::nullopt;
    }
    digits.append(pad, '0');
    scale = 0;
  } else {
    scale = static_cast<size_t>(-shift);
    while (scale > 0 && !digits.empty() && digits.back() == '0') {
      digits.pop_back();
      --scale;
    }
    if (digits.size() > kMaxDecimalDigits || scale > kMaxDecimalScale) {
      return std::nullopt;
    }
  }

  return BigDecimal(neg, std::move(digits), scale);
}

std::optional<BigDecimal> BigDecimal::FromJsonNumber(const nlohmann::json& value) {
  if (!value.is_number()) {
    return std::nullopt;
  }
  return Parse(value.dump());
}

BigDecimal BigDecimal::Abs() const {
  return BigDecimal(false, digits_, scale_);
}

BigDecimal BigDecimal::Negated() const {
  if (IsZero()) {
    return BigDecimal{};
  }
  return BigDecimal(!negative_, digits_, scale_);
}

std::string BigDecimal::ToString() const {
  if (IsZero()) {
    return "0";
  }
  std::string out;
  if (negative_) {
    out.push_back('-');
  }
  if (scale_ == 0) {
    out.append(digits_);
    return out;
  }
  if (digits_.size() <= scale_) {
    out.append("0.");
    out.append(scale_ - digits_.size(), '0');
    out.append(digits_);
    return out;
  }
  const size_t split = digits_.size() - scale_;
  out.append(digits_.substr(0, split));
  out.push_back('.');
  out.append(digits_.substr(split));
  return out;
}

int BigDecimal::Compare(const BigDecimal& a, const BigDecimal& b) noexcept {
  const bool az = a.IsZero();
  const bool bz = b.IsZero();
  if (az && bz) return 0;
  if (a.negative_ && !b.negative_) return -1;
  if (!a.negative_ && b.negative_) return 1;
  if (az) return b.negative_ ? 1 : -1;
  if (bz) return a.negative_ ? -1 : 1;

  // Both values are normalized (no leading zeros, no trailing fractional zeros).
  // Compare most-significant-digit position first, then lexicographically by digit.
  const int64_t a_msd = static_cast<int64_t>(a.digits_.size()) - static_cast<int64_t>(a.scale_);
  const int64_t b_msd = static_cast<int64_t>(b.digits_.size()) - static_cast<int64_t>(b.scale_);
  int mag_cmp = 0;
  if (a_msd != b_msd) {
    mag_cmp = (a_msd < b_msd) ? -1 : 1;
  } else {
    const size_t max_len = std::max(a.digits_.size(), b.digits_.size());
    for (size_t i = 0; i < max_len; ++i) {
      const char da = (i < a.digits_.size()) ? a.digits_[i] : '0';
      const char db = (i < b.digits_.size()) ? b.digits_[i] : '0';
      if (da != db) {
        mag_cmp = (da < db) ? -1 : 1;
        break;
      }
    }
  }
  return a.negative_ ? -mag_cmp : mag_cmp;
}

BigDecimal BigDecimal::Add(const BigDecimal& a, const BigDecimal& b) {
  if (a.IsZero()) return b;
  if (b.IsZero()) return a;

  const size_t common_scale = std::max(a.scale_, b.scale_);
  const std::string da = a.digits_ + std::string(common_scale - a.scale_, '0');
  const std::string db = b.digits_ + std::string(common_scale - b.scale_, '0');

  if (a.negative_ == b.negative_) {
    return BigDecimal(a.negative_, add_uint_digits(da, db), common_scale);
  }
  const int cmp = compare_uint_digits(da, db);
  if (cmp == 0) {
    return BigDecimal{};
  }
  if (cmp > 0) {
    return BigDecimal(a.negative_, sub_uint_digits(da, db), common_scale);
  }
  return BigDecimal(b.negative_, sub_uint_digits(db, da), common_scale);
}

BigDecimal BigDecimal::Subtract(const BigDecimal& a, const BigDecimal& b) {
  return Add(a, b.Negated());
}

BigDecimal BigDecimal::Multiply(const BigDecimal& a, const BigDecimal& b) {
  if (a.IsZero() || b.IsZero()) {
    return BigDecimal{};
  }
  const bool neg = (a.negative_ != b.negative_);
  return BigDecimal(neg, mul_uint_digits(a.digits_, b.digits_), a.scale_ + b.scale_);
}

BigDecimal BigDecimal::AbsDiff(const BigDecimal& a, const BigDecimal& b) {
  return Subtract(a, b).Abs();
}

bool BigDecimal::IsWithinTolerance(const BigDecimal& a,
                                   const BigDecimal& b,
                                   const std::optional<BigDecimal>& abs_tol,
                                   const std::optional<BigDecimal>& rel_tol) {
  const BigDecimal diff = AbsDiff(a, b);
  if (diff.IsZero()) {
    return true;
  }
  if (!abs_tol.has_value() && !rel_tol.has_value()) {
    return false;
  }
  BigDecimal limit;
  if (abs_tol.has_value()) {
    limit = *abs_tol;
  }
  if (rel_tol.has_value()) {
    const BigDecimal aa = a.Abs();
    const BigDecimal bb = b.Abs();
    const BigDecimal max_mag = (Compare(aa, bb) >= 0) ? aa : bb;
    const BigDecimal rel_limit = Multiply(*rel_tol, max_mag);
    if (!abs_tol.has_value() || Compare(rel_limit, limit) > 0) {
      limit = rel_limit;
    }
  }
  return Compare(diff, limit) <= 0;
}

std::optional<std::string> DecimalNormalize(std::string_view text) {
  const auto parsed = BigDecimal::Parse(text);
  if (!parsed.has_value()) {
    return std::nullopt;
  }
  return parsed->ToString();
}

std::optional<int> DecimalCompare(std::string_view a, std::string_view b) {
  const auto pa = BigDecimal::Parse(a);
  const auto pb = BigDecimal::Parse(b);
  if (!pa.has_value() || !pb.has_value()) {
    return std::nullopt;
  }
  return BigDecimal::Compare(*pa, *pb);
}

std::optional<std::string> DecimalAdd(std::string_view a, std::string_view b) {
  const auto pa = BigDecimal::Parse(a);
  const auto pb = BigDecimal::Parse(b);
  if (!pa.has_value() || !pb.has_value()) {
    return std::nullopt;
  }
  return BigDecimal::Add(*pa, *pb).ToString();
}

std::optional<std::string> DecimalSubtract(std::string_view a, std::string_view b) {
  const auto pa = BigDecimal::Parse(a);
  const auto pb = BigDecimal::Parse(b);
  if (!pa.has_value() || !pb.has_value()) {
    return std::nullopt;
  }
  return BigDecimal::Subtract(*pa, *pb).ToString();
}

std::optional<std::string> DecimalAbsDiff(std::string_view a, std::string_view b) {
  const auto pa = BigDecimal::Parse(a);
  const auto pb = BigDecimal::Parse(b);
  if (!pa.has_value() || !pb.has_value()) {
    return std::nullopt;
  }
  return BigDecimal::AbsDiff(*pa, *pb).ToString();
}

} // namespace replaydelta::core

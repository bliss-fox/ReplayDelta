#include "replaydelta/core/util/exact_json.hpp"

#include "replaydelta/core/util/decimal.hpp"

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace replaydelta::core {
namespace {

using Json = nlohmann::json;

// JSON text cannot construct binary values. Reserve a subtype for decimal tokens
// that the ordinary DOM would round, without colliding with user strings/objects.
constexpr uint64_t kDecimalToken = 1;

bool is_decimal_token(const Json& v) noexcept {
  return v.is_binary() && v.get_binary().subtype() == kDecimalToken;
}

bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

// BigDecimal also accepts forms such as +1, .5 and 01 in CLI options. JSON
// requires an integer part without leading zeros and digits after a decimal point.
Json parse_number(std::string_view token) {
  const auto dec = BigDecimal::Parse(token);
  const auto body = token.substr(token.front() == '-' ? 1 : 0);
  const size_t dot = body.find('.');
  if (!dec || body.empty() || !is_digit(body.front()) ||
      (body.size() > 1 && body.front() == '0' && is_digit(body[1])) ||
      (dot != std::string_view::npos && (dot + 1 == body.size() || !is_digit(body[dot + 1])))) {
    return Json::value_t::discarded;
  }
  Json native = Json::parse(token, nullptr, false);
  if (native.is_number_integer() ||
      (native.is_number_float() && BigDecimal::Parse(native.dump()) == dec)) {
    return native;
  }
  return Json::binary(std::vector<uint8_t>(token.begin(), token.end()), kDecimalToken);
}

void append_json(const Json& v, int indent, size_t depth, std::string& out) {
  if (is_decimal_token(v)) {
    const auto& token = v.get_binary();
    out.append(token.begin(), token.end());
    return;
  }
  if (!v.is_structured()) {
    out += v.dump(-1, ' ', false, Json::error_handler_t::replace);
    return;
  }
  const auto newline = [&](size_t level) {
    if (indent >= 0) {
      out.push_back('\n');
      out.append(level * static_cast<size_t>(indent), ' ');
    }
  };
  out.push_back(v.is_object() ? '{' : '[');
  for (auto it = v.begin(); it != v.end(); ++it) {
    if (it != v.begin()) out.push_back(',');
    newline(depth + 1);
    if (v.is_object()) {
      out += Json(it.key()).dump(-1, ' ', false, Json::error_handler_t::replace);
      out += indent >= 0 ? ": " : ":";
    }
    append_json(it.value(), indent, depth + 1, out);
  }
  if (!v.empty()) newline(depth);
  out.push_back(v.is_object() ? '}' : ']');
}

} // namespace

static Json parse_document(std::string_view text, bool unique_keys) {
  if (text.find('\0') != std::string_view::npos) return Json::value_t::discarded;
  // Keep native integer parsing on the fast path. Feed one finite float to the
  // DOM parser per decimal or wide integer, then restore the corresponding
  // value in source order, before object key sorting or duplicate resolution.
  std::vector<Json> numbers;
  std::string masked;
  size_t copied = 0;
  for (size_t i = 0; i < text.size();) {
    if (text[i] == '"') {
      ++i;
      while (i < text.size()) {
        const char c = text[i++];
        if (c == '"') break;
        if (c == '\\' && i < text.size()) ++i;
      }
    } else if (text[i] == '-' || is_digit(text[i])) {
      const size_t start = i++;
      while (i < text.size() && (is_digit(text[i]) || text[i] == '-' || text[i] == '+' ||
             text[i] == '.' || text[i] == 'e' || text[i] == 'E')) ++i;
      const auto token = text.substr(start, i - start);
      if (token.size() < 19 && token.find_first_of(".eE") == std::string_view::npos) continue;
      numbers.push_back(parse_number(token));
      if (numbers.back().is_discarded()) return Json::value_t::discarded;
      masked.append(text.substr(copied, start - copied));
      masked += "0.0";
      copied = i;
    } else {
      ++i;
    }
  }
  if (numbers.empty() && !unique_keys) return Json::parse(text, nullptr, false);
  masked.append(text.substr(copied));
  size_t next = 0;
  std::vector<std::set<std::string>> keys;
  struct InvalidDocument {};
  auto restore = [&](int depth, Json::parse_event_t event, Json& v) {
    if (unique_keys) {
      if (depth > 128) throw InvalidDocument{};
      if (event == Json::parse_event_t::object_start) keys.emplace_back();
      if (event == Json::parse_event_t::object_end) keys.pop_back();
      if (event == Json::parse_event_t::key && !keys.back().insert(v.get<std::string>()).second) {
        throw InvalidDocument{};
      }
    }
    if (event == Json::parse_event_t::value && v.is_number_float()) {
      v = std::move(numbers.at(next++));
    }
    return true;
  };
  try {
    return Json::parse(masked, restore, false);
  } catch (const InvalidDocument&) {
    return Json::value_t::discarded;
  }
}

Json ParseExactJson(std::string_view text) {
  return parse_document(text, false);
}

Json ParseUniqueJson(std::string_view text) {
  return parse_document(text, true);
}

bool IsJsonNumber(const Json& value) noexcept {
  return value.is_number() || is_decimal_token(value);
}

std::string DumpExactJson(const Json& value, int indent) {
  std::string out;
  append_json(value, indent, 0, out);
  return out;
}

bool EqualExactJson(const Json& lhs, const Json& rhs) {
  if (IsJsonNumber(lhs) && IsJsonNumber(rhs)) {
    const auto number = BigDecimal::FromJsonNumber(lhs);
    return number && number == BigDecimal::FromJsonNumber(rhs);
  }
  if (!lhs.is_structured()) return lhs == rhs;
  if (lhs.type() != rhs.type() || lhs.size() != rhs.size()) return false;
  auto right = rhs.begin();
  for (auto left = lhs.begin(); left != lhs.end(); ++left, ++right) {
    if ((lhs.is_object() && left.key() != right.key()) || !EqualExactJson(*left, *right)) return false;
  }
  return true;
}

} // namespace replaydelta::core

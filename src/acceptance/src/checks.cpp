#include "checks.hpp"

#include "replaydelta/core/trace/rule_engine.hpp"
#include "replaydelta/core/util/exact_json.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace replaydelta::acceptance {

void Require(bool valid, const std::string& message) {
  if (!valid) throw std::invalid_argument(message);
}

void AllowOnly(const Json& object, std::initializer_list<std::string_view> fields,
               const std::string& where) {
  Require(object.is_object(), where + " must be an object");
  for (const auto& item : object.items()) {
    Require(std::find(fields.begin(), fields.end(), item.key()) != fields.end(),
            "Unsupported field in " + where + ": " + item.key());
  }
}

bool IsLabel(const Json& value) {
  if (!value.is_string()) return false;
  const auto& s = value.get_ref<const std::string&>();
  return s.find_first_not_of(' ') != std::string::npos &&
         std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

std::string Label(const Json& object, const char* key) {
  const auto it = object.find(key);
  Require(it != object.end() && IsLabel(*it), std::string("Missing or invalid ") + key);
  return it->get<std::string>();
}

Json Result(const std::string& id, std::string_view status, std::string_view reason) {
  return {{"id", id}, {"status", status}, {"reason", reason}};
}

void ValidateChecks(const Json& checks) {
  Require(checks.is_array() && !checks.empty(), "Each case needs at least one check");
  std::set<std::string> ids;
  for (const auto& spec : checks) {
    AllowOnly(spec, {"id", "path", "equals", "min", "max"}, "check");
    Require(ids.insert(Label(spec, "id")).second, "Duplicate check id");
    const auto path = Label(spec, "path");
    Require(path.front() == '/', "Use a JSON pointer starting with / for check.path");
    try {
      (void)Json::json_pointer(path);
    } catch (const Json::parse_error&) {
      throw std::invalid_argument("Invalid JSON pointer for check.path");
    }
    Require(spec.contains("equals") != (spec.contains("min") || spec.contains("max")),
            "Specify either equals or numeric min/max");
    if (spec.contains("equals")) {
      Require(!spec.at("equals").is_null(), "A null value cannot satisfy a required observation");
      continue;
    }
    for (const char* limit : {"min", "max"}) {
      if (spec.contains(limit)) {
        Require(core::IsJsonNumber(spec.at(limit)), "Bounds must be JSON numbers");
      }
    }
    if (spec.contains("min") && spec.contains("max")) {
      Require(core::BigDecimal::FromJsonNumber(spec.at("min")) <=
              core::BigDecimal::FromJsonNumber(spec.at("max")), "Reversed bounds");
    }
  }
}

// A valid pointer may point at an array with a non-index token, or an index
// beyond size_t. Both are absent observations, not a malformed plan.
static const Json* Lookup(const Json& observed, const Json::json_pointer& pointer) {
  try {
    return &observed.at(pointer);
  } catch (const Json::out_of_range&) {
    return nullptr;
  } catch (const Json::parse_error&) {
    return nullptr;
  }
}

Checks EvaluateChecks(const Json& checks, const Json& observed) {
  Checks results;
  for (const auto& spec : checks) {
    const auto id = Label(spec, "id");
    const Json::json_pointer pointer(Label(spec, "path"));
    const Json* found = Lookup(observed, pointer);
    if (!found || found->is_null()) {
      results.push_back(Result(id, "UNKNOWN", "Required observation missing"));
      continue;
    }
    const auto& value = *found;
    if (spec.contains("equals")) {
      const bool ok = core::EqualExactJson(value, spec.at("equals"));
      results.push_back(Result(id, ok ? "PASS" : "FAIL", ok ? "Equal" : "Unexpected value"));
    } else if (!core::IsJsonNumber(value)) {
      results.push_back(Result(id, "UNKNOWN", "Numeric observation required"));
    } else {
      // Apply the existing exact single-side rule evaluator, without a synthetic baseline.
      core::RuleSpec rule;
      rule.id = id;
      rule.kind = core::RuleKind::Bounds;
      rule.field = "observation";
      if (spec.contains("min")) rule.parsed_min = core::BigDecimal::FromJsonNumber(spec.at("min"));
      if (spec.contains("max")) rule.parsed_max = core::BigDecimal::FromJsonNumber(spec.at("max"));
      core::TraceStream stream;
      stream.records.push_back({1, {}, {{"observation", value}}});
      const bool ok = core::EvaluateRules(stream, "observation", {rule}, std::nullopt).empty();
      results.push_back(Result(id, ok ? "PASS" : "FAIL", ok ? "In bounds" : "Outside bounds"));
    }
  }
  return results;
}

} // namespace replaydelta::acceptance

#include "replaydelta/core/trace/rule_engine.hpp"

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <cstdint>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace replaydelta::core {

namespace {

std::string_view rule_kind_str(RuleKind k) noexcept {
  switch (k) {
    case RuleKind::Conservation: return "conservation";
    case RuleKind::Bounds: return "bounds";
    case RuleKind::Monotonic: return "monotonic";
    case RuleKind::NonNegative: return "non_negative";
    case RuleKind::RequiredFields: return "required_fields";
  }
  return "unknown";
}

struct DecimalExtractResult {
  std::optional<BigDecimal> value;
  std::string observed_error;
};

DecimalExtractResult extract_decimal_detailed(const nlohmann::json& root, std::string_view path) {
  const nlohmann::json* v = ResolveJsonPath(root, path);
  if (v == nullptr || v->is_null()) {
    return {std::nullopt, "<missing>"};
  }
  if (IsJsonNumber(*v)) {
    if (auto d = BigDecimal::FromJsonNumber(*v); d.has_value()) {
      return {std::move(d), {}};
    }
    return {std::nullopt, "<non-numeric: " + v->dump() + ">"};
  }
  if (v->is_string()) {
    if (auto d = BigDecimal::Parse(v->get_ref<const std::string&>()); d.has_value()) {
      return {std::move(d), {}};
    }
    return {std::nullopt, "<non-numeric: " + v->dump() + ">"};
  }
  return {std::nullopt, "<non-numeric: " + std::string(v->type_name()) + ">"};
}

bool check_json_type(const nlohmann::json& v, std::string_view expected_type) noexcept {
  if (expected_type == "number") return IsJsonNumber(v);
  if (expected_type == "string") return v.is_string();
  if (expected_type == "bool" || expected_type == "boolean") return v.is_boolean();
  if (expected_type == "object") return v.is_object();
  if (expected_type == "array") return v.is_array();
  return false;
}

std::string make_record_key(const TraceRecord& rec,
                            uint64_t idx,
                            const std::optional<std::string>& key_field) {
  if (key_field.has_value()) {
    if (auto k = ExtractTypedScalarKey(rec.data, *key_field); k.has_value()) {
      return k->display;
    }
  }
  return "#" + std::to_string(idx);
}

bool matches_when(const nlohmann::json& obj, const std::optional<RuleCondition>& when) {
  if (!when.has_value()) {
    return true;
  }
  const nlohmann::json* v = ResolveJsonPath(obj, when->field);
  if (v == nullptr) {
    return false;
  }
  return EqualExactJson(*v, when->equals_value);
}

bool get_optional_string_field(const nlohmann::json& obj,
                               const char* key,
                               const std::string& default_val,
                               std::string& out,
                               std::string& error) {
  if (!obj.contains(key) || obj[key].is_null()) {
    out = default_val;
    return true;
  }
  if (!obj[key].is_string()) {
    error = std::string("Rule field '") + key + "' must be a string";
    return false;
  }
  out = obj[key].get<std::string>();
  return true;
}

bool parse_single_rule(const nlohmann::json& item, size_t index, RuleSpec& out, std::string& error) {
  if (!item.is_object()) {
    error = "Rule #" + std::to_string(index + 1) + " must be a JSON object";
    return false;
  }
  out = RuleSpec{};
  if (!get_optional_string_field(item, "id", "rule_" + std::to_string(index + 1), out.id, error) ||
      !get_optional_string_field(item, "description", std::string{}, out.description, error)) {
    return false;
  }

  std::string kind_s;
  if (!get_optional_string_field(item, "kind", std::string{}, kind_s, error)) {
    return false;
  }
  if (kind_s == "conservation") {
    out.kind = RuleKind::Conservation;
  } else if (kind_s == "bounds") {
    out.kind = RuleKind::Bounds;
  } else if (kind_s == "monotonic") {
    out.kind = RuleKind::Monotonic;
  } else if (kind_s == "non_negative") {
    out.kind = RuleKind::NonNegative;
  } else if (kind_s == "required_fields") {
    out.kind = RuleKind::RequiredFields;
  } else {
    error = "Unknown rule kind '" + kind_s + "' in rule '" + out.id + "'";
    return false;
  }

  if (item.contains("when") && !item["when"].is_null()) {
    if (!item["when"].is_object()) {
      error = "Rule '" + out.id + "' field 'when' must be a JSON object";
      return false;
    }
    const auto& w = item["when"];
    if (!w.contains("field") || !w["field"].is_string() || w["field"].get<std::string>().empty() ||
        !w.contains("equals")) {
      error = "Rule '" + out.id + "' has invalid 'when' filter (requires non-empty string 'field' and 'equals')";
      return false;
    }
    out.when = RuleCondition{w["field"].get<std::string>(), w["equals"]};
  }

  switch (out.kind) {
    case RuleKind::Conservation: {
      if (!item.contains("lhs") || !item["lhs"].is_array() || item["lhs"].empty() ||
          !item.contains("rhs") || !item["rhs"].is_array() || item["rhs"].empty()) {
        error = "Conservation rule '" + out.id + "' requires non-empty string arrays 'lhs' and 'rhs'";
        return false;
      }
      for (const auto& s : item["lhs"]) {
        if (!s.is_string() || s.get<std::string>().empty()) {
          error = "Conservation rule '" + out.id + "' lhs entries must be non-empty strings";
          return false;
        }
        out.lhs_fields.push_back(s.get<std::string>());
      }
      for (const auto& s : item["rhs"]) {
        if (!s.is_string() || s.get<std::string>().empty()) {
          error = "Conservation rule '" + out.id + "' rhs entries must be non-empty strings";
          return false;
        }
        out.rhs_fields.push_back(s.get<std::string>());
      }
      if (item.contains("tol") && !item["tol"].is_null()) {
        if (!item["tol"].is_string() && !IsJsonNumber(item["tol"])) {
          error = "Conservation rule '" + out.id + "' field 'tol' must be a number, string, or null";
          return false;
        }
        out.tol = item["tol"].is_string() ? item["tol"].get<std::string>() : DumpExactJson(item["tol"]);
      } else {
        out.tol = "0";
      }
      const auto tol_dec = BigDecimal::Parse(out.tol);
      if (!tol_dec.has_value() || tol_dec->IsNegative()) {
        error = "Conservation rule '" + out.id + "' has invalid non-negative tol: " + out.tol;
        return false;
      }
      out.parsed_tol = *tol_dec;
      break;
    }
    case RuleKind::Bounds: {
      if (!get_optional_string_field(item, "field", std::string{}, out.field, error) || out.field.empty()) {
        if (error.empty()) error = "Bounds rule '" + out.id + "' requires non-empty 'field'";
        return false;
      }
      if (item.contains("min") && !item["min"].is_null()) {
        if (!item["min"].is_string() && !IsJsonNumber(item["min"])) {
          error = "Bounds rule '" + out.id + "' field 'min' must be a number, string, or null";
          return false;
        }
        out.min_value = item["min"].is_string() ? item["min"].get<std::string>() : DumpExactJson(item["min"]);
        const auto d = BigDecimal::Parse(*out.min_value);
        if (!d.has_value()) {
          error = "Bounds rule '" + out.id + "' has invalid min value: " + *out.min_value;
          return false;
        }
        out.parsed_min = *d;
      }
      if (item.contains("max") && !item["max"].is_null()) {
        if (!item["max"].is_string() && !IsJsonNumber(item["max"])) {
          error = "Bounds rule '" + out.id + "' field 'max' must be a number, string, or null";
          return false;
        }
        out.max_value = item["max"].is_string() ? item["max"].get<std::string>() : DumpExactJson(item["max"]);
        const auto d = BigDecimal::Parse(*out.max_value);
        if (!d.has_value()) {
          error = "Bounds rule '" + out.id + "' has invalid max value: " + *out.max_value;
          return false;
        }
        out.parsed_max = *d;
      }
      if (!out.parsed_min.has_value() && !out.parsed_max.has_value()) {
        error = "Bounds rule '" + out.id + "' requires at least one of 'min' or 'max'";
        return false;
      }
      if (out.parsed_min.has_value() && out.parsed_max.has_value() &&
          *out.parsed_min > *out.parsed_max) {
        error = "Bounds rule '" + out.id + "' has min > max";
        return false;
      }
      break;
    }
    case RuleKind::Monotonic: {
      if (!get_optional_string_field(item, "field", std::string{}, out.field, error) || out.field.empty()) {
        if (error.empty()) error = "Monotonic rule '" + out.id + "' requires non-empty 'field'";
        return false;
      }
      std::string dir;
      if (!get_optional_string_field(item, "direction", std::string("non_decreasing"), dir, error)) {
        return false;
      }
      if (dir == "non_decreasing") {
        out.direction = MonotonicDirection::NonDecreasing;
      } else if (dir == "strictly_increasing") {
        out.direction = MonotonicDirection::StrictlyIncreasing;
      } else if (dir == "non_increasing") {
        out.direction = MonotonicDirection::NonIncreasing;
      } else if (dir == "strictly_decreasing") {
        out.direction = MonotonicDirection::StrictlyDecreasing;
      } else {
        error = "Monotonic rule '" + out.id + "' has invalid direction: " + dir;
        return false;
      }
      break;
    }
    case RuleKind::NonNegative: {
      if (!get_optional_string_field(item, "field", std::string{}, out.field, error) || out.field.empty()) {
        if (error.empty()) error = "NonNegative rule '" + out.id + "' requires non-empty 'field'";
        return false;
      }
      break;
    }
    case RuleKind::RequiredFields: {
      if (!item.contains("fields") || !item["fields"].is_array() || item["fields"].empty()) {
        error = "RequiredFields rule '" + out.id + "' requires non-empty 'fields' array";
        return false;
      }
      for (const auto& f : item["fields"]) {
        if (!f.is_string() || f.get<std::string>().empty()) {
          error = "RequiredFields rule '" + out.id + "' field names must be non-empty strings";
          return false;
        }
        out.required_fields.push_back(f.get<std::string>());
      }
      if (item.contains("types") && !item["types"].is_null()) {
        if (!item["types"].is_object()) {
          error = "RequiredFields rule '" + out.id + "' field 'types' must be a JSON object";
          return false;
        }
        const std::unordered_set<std::string> field_set(
            out.required_fields.begin(), out.required_fields.end());
        for (auto it = item["types"].begin(); it != item["types"].end(); ++it) {
          if (field_set.find(it.key()) == field_set.end()) {
            error = "RequiredFields rule '" + out.id + "' specifies type for '" + it.key() +
                    "' which is not listed in 'fields'";
            return false;
          }
          if (!it.value().is_string()) {
            error = "RequiredFields rule '" + out.id + "' types values must be strings";
            return false;
          }
          const std::string t = it.value().get<std::string>();
          if (t != "number" && t != "string" && t != "bool" && t != "boolean" &&
              t != "object" && t != "array") {
            error = "RequiredFields rule '" + out.id + "' unsupported type '" + t + "'";
            return false;
          }
          out.field_types[it.key()] = t;
        }
      }
      break;
    }
  }
  return true;
}

} // namespace

bool LoadRulesFromJson(const nlohmann::json& j,
                       std::vector<RuleSpec>& out_rules,
                       std::string& error) {
  out_rules.clear();
  const nlohmann::json* arr = nullptr;
  if (j.is_array()) {
    arr = &j;
  } else if (j.is_object() && j.contains("rules") && j["rules"].is_array()) {
    arr = &j["rules"];
  } else {
    error = "Rules JSON must be an array or an object containing a 'rules' array";
    return false;
  }

  for (size_t i = 0; i < arr->size(); ++i) {
    RuleSpec spec;
    if (!parse_single_rule((*arr)[i], i, spec, error)) {
      return false;
    }
    out_rules.push_back(std::move(spec));
  }
  return true;
}

bool LoadRulesFromFile(const std::filesystem::path& path,
                       std::vector<RuleSpec>& out_rules,
                       std::string& error,
                       std::string* source_sha256) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Failed to open rules file: " + PathToUtf8(path);
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  if (in.bad()) {
    error = "Failed reading rules file: " + PathToUtf8(path);
    return false;
  }
  const std::string bytes = oss.str();
  nlohmann::json parsed = ParseExactJson(bytes);
  if (parsed.is_discarded()) {
    error = "Invalid JSON syntax in rules file: " + PathToUtf8(path);
    return false;
  }
  if (!LoadRulesFromJson(parsed, out_rules, error)) return false;
  if (source_sha256) *source_sha256 = sha256_hex(bytes);
  return true;
}

std::vector<RuleViolation> EvaluateRules(const TraceStream& stream,
                                         const std::string& side_name,
                                         const std::vector<RuleSpec>& rules,
                                         const std::optional<std::string>& key_field) {
  std::vector<RuleViolation> violations;
  const BigDecimal zero;

  for (const auto& rule : rules) {
    std::optional<BigDecimal> prev_mono;

    // Use cached pre-parsed BigDecimal parameters (parsed once per rule, never reparsed per record).
    std::optional<BigDecimal> cached_tol = rule.parsed_tol;
    if (rule.kind == RuleKind::Conservation && !cached_tol.has_value()) {
      cached_tol = BigDecimal::Parse(rule.tol).value_or(zero);
    }
    std::optional<BigDecimal> cached_min = rule.parsed_min;
    if (rule.kind == RuleKind::Bounds && !cached_min.has_value() && rule.min_value.has_value()) {
      cached_min = BigDecimal::Parse(*rule.min_value);
    }
    std::optional<BigDecimal> cached_max = rule.parsed_max;
    if (rule.kind == RuleKind::Bounds && !cached_max.has_value() && rule.max_value.has_value()) {
      cached_max = BigDecimal::Parse(*rule.max_value);
    }

    for (size_t i = 0; i < stream.records.size(); ++i) {
      const auto& rec = stream.records[i];
      if (!matches_when(rec.data, rule.when)) {
        continue;
      }
      const uint64_t rec_idx = static_cast<uint64_t>(i + 1);
      const std::string key = make_record_key(rec, rec_idx, key_field);

      switch (rule.kind) {
        case RuleKind::Conservation: {
          BigDecimal lhs_sum;
          BigDecimal rhs_sum;
          bool ok = true;
          std::string bad_field;
          std::string bad_observed;
          for (const auto& f : rule.lhs_fields) {
            auto d = extract_decimal_detailed(rec.data, f);
            if (!d.value.has_value()) {
              ok = false;
              bad_field = f;
              bad_observed = std::move(d.observed_error);
              break;
            }
            lhs_sum = BigDecimal::Add(lhs_sum, *d.value);
          }
          if (ok) {
            for (const auto& f : rule.rhs_fields) {
              auto d = extract_decimal_detailed(rec.data, f);
              if (!d.value.has_value()) {
                ok = false;
                bad_field = f;
                bad_observed = std::move(d.observed_error);
                break;
              }
              rhs_sum = BigDecimal::Add(rhs_sum, *d.value);
            }
          }
          if (!ok) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, bad_field,
                "Missing or non-numeric conservation operand '" + bad_field + "'",
                bad_observed, "numeric value"});
            break;
          }
          const BigDecimal residual = BigDecimal::AbsDiff(lhs_sum, rhs_sum);
          const BigDecimal& tol = *cached_tol;
          if (BigDecimal::Compare(residual, tol) > 0) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.lhs_fields.front(),
                "Conservation residual |lhs - rhs| = " + residual.ToString() +
                    " exceeds tol " + tol.ToString() +
                    " (lhs=" + lhs_sum.ToString() + ", rhs=" + rhs_sum.ToString() + ")",
                residual.ToString(), "<= " + tol.ToString()});
          }
          break;
        }
        case RuleKind::Bounds: {
          auto val = extract_decimal_detailed(rec.data, rule.field);
          if (!val.value.has_value()) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.field,
                "Missing or non-numeric field '" + rule.field + "' for bounds check",
                val.observed_error, "numeric value"});
            break;
          }
          if ((cached_min.has_value() && *val.value < *cached_min) ||
              (cached_max.has_value() && *val.value > *cached_max)) {
            std::string range = "[" + (cached_min ? cached_min->ToString() : "-inf") + ", " +
                                (cached_max ? cached_max->ToString() : "+inf") + "]";
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.field,
                "Field '" + rule.field + "' = " + val.value->ToString() + " outside bounds " + range,
                val.value->ToString(), range});
          }
          break;
        }
        case RuleKind::NonNegative: {
          auto val = extract_decimal_detailed(rec.data, rule.field);
          if (!val.value.has_value()) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.field,
                "Missing or non-numeric field '" + rule.field + "' for non-negative check",
                val.observed_error, ">= 0"});
            break;
          }
          if (*val.value < zero) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.field,
                "Field '" + rule.field + "' = " + val.value->ToString() + " is negative",
                val.value->ToString(), ">= 0"});
          }
          break;
        }
        case RuleKind::Monotonic: {
          auto val = extract_decimal_detailed(rec.data, rule.field);
          if (!val.value.has_value()) {
            violations.push_back(RuleViolation{
                side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                rec_idx, rec.line_no, key, rule.field,
                "Missing or non-numeric field '" + rule.field + "' for monotonic check",
                val.observed_error, "numeric value"});
            break;
          }
          if (prev_mono.has_value()) {
            const int cmp = BigDecimal::Compare(*val.value, *prev_mono);
            bool ok = true;
            std::string op_desc;
            switch (rule.direction) {
              case MonotonicDirection::NonDecreasing:
                ok = (cmp >= 0);
                op_desc = ">= " + prev_mono->ToString();
                break;
              case MonotonicDirection::StrictlyIncreasing:
                ok = (cmp > 0);
                op_desc = "> " + prev_mono->ToString();
                break;
              case MonotonicDirection::NonIncreasing:
                ok = (cmp <= 0);
                op_desc = "<= " + prev_mono->ToString();
                break;
              case MonotonicDirection::StrictlyDecreasing:
                ok = (cmp < 0);
                op_desc = "< " + prev_mono->ToString();
                break;
            }
            if (!ok) {
              violations.push_back(RuleViolation{
                  side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                  rec_idx, rec.line_no, key, rule.field,
                  "Monotonicity violated on '" + rule.field + "': " + val.value->ToString() +
                      " (expected " + op_desc + ")",
                  val.value->ToString(), op_desc});
            }
          }
          prev_mono = *val.value;
          break;
        }
        case RuleKind::RequiredFields: {
          for (const auto& rf : rule.required_fields) {
            const nlohmann::json* v = ResolveJsonPath(rec.data, rf);
            if (v == nullptr || v->is_null()) {
              violations.push_back(RuleViolation{
                  side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                  rec_idx, rec.line_no, key, rf,
                  "Required field '" + rf + "' is missing or null",
                  "<missing>", "present"});
              continue;
            }
            auto tit = rule.field_types.find(rf);
            if (tit != rule.field_types.end() && !check_json_type(*v, tit->second)) {
              violations.push_back(RuleViolation{
                  side_name, rule.id, std::string(rule_kind_str(rule.kind)),
                  rec_idx, rec.line_no, key, rf,
                  "Required field '" + rf + "' has wrong type (expected " + tit->second + ")",
                  IsJsonNumber(*v) ? "number" : v->type_name(), tit->second});
            }
          }
          break;
        }
      }
    }
  }

  return violations;
}

} // namespace replaydelta::core

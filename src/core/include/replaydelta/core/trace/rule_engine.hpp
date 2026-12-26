#pragma once

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/trace/trace_record.hpp"
#include "replaydelta/core/util/decimal.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::core {

enum class RuleKind {
  Conservation,
  Bounds,
  Monotonic,
  NonNegative,
  RequiredFields
};

enum class MonotonicDirection {
  NonDecreasing,
  StrictlyIncreasing,
  NonIncreasing,
  StrictlyDecreasing
};

struct RuleCondition {
  std::string field;
  nlohmann::json equals_value;
};

struct RuleSpec {
  std::string id;
  RuleKind kind{RuleKind::NonNegative};
  std::string description;
  std::optional<RuleCondition> when;

  // Conservation: |sum(lhs_fields) - sum(rhs_fields)| <= tol
  std::vector<std::string> lhs_fields;
  std::vector<std::string> rhs_fields;
  std::string tol{"0"};
  std::optional<BigDecimal> parsed_tol;

  // Bounds / NonNegative / Monotonic
  std::string field;
  std::optional<std::string> min_value;
  std::optional<std::string> max_value;
  std::optional<BigDecimal> parsed_min;
  std::optional<BigDecimal> parsed_max;
  MonotonicDirection direction{MonotonicDirection::NonDecreasing};

  // RequiredFields
  std::vector<std::string> required_fields;
  std::map<std::string, std::string> field_types; // "number" | "string" | "bool" | "object" | "array"
};

bool LoadRulesFromJson(const nlohmann::json& j,
                       std::vector<RuleSpec>& out_rules,
                       std::string& error);

bool LoadRulesFromFile(const std::filesystem::path& path,
                       std::vector<RuleSpec>& out_rules,
                       std::string& error,
                       std::string* source_sha256 = nullptr);

// Evaluates all rules independently on a single side's trace stream.
std::vector<RuleViolation> EvaluateRules(const TraceStream& stream,
                                         const std::string& side_name,
                                         const std::vector<RuleSpec>& rules,
                                         const std::optional<std::string>& key_field = std::nullopt);

} // namespace replaydelta::core

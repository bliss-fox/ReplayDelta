#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace replaydelta::core {

// Parse JSON without rounding decimal tokens to binary64. Invalid syntax and numbers
// outside BigDecimal's limits return a discarded value. Use these helpers together
// at trace, rule, world and report boundaries, including for nested values.
nlohmann::json ParseExactJson(std::string_view text);
// For contracts and selectors where accepting the last of two keys changes meaning.
nlohmann::json ParseUniqueJson(std::string_view text);
bool IsJsonNumber(const nlohmann::json& value) noexcept;
std::string DumpExactJson(const nlohmann::json& value, int indent = -1);
bool EqualExactJson(const nlohmann::json& lhs, const nlohmann::json& rhs);

} // namespace replaydelta::core

#pragma once

#include <nlohmann/json.hpp>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::acceptance {

using Json = nlohmann::json;
using Checks = std::vector<Json>;

void Require(bool valid, const std::string& message);
void AllowOnly(const Json& object, std::initializer_list<std::string_view> fields,
               const std::string& where);
bool IsLabel(const Json& value);
std::string Label(const Json& object, const char* key);

void ValidateChecks(const Json& checks);
Checks EvaluateChecks(const Json& checks, const Json& observed);
Json Result(const std::string& id, std::string_view status, std::string_view reason);

} // namespace replaydelta::acceptance

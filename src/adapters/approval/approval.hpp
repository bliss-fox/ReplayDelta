#pragma once

#include "acceptance/src/checks.hpp"

namespace replaydelta::approval {

void ValidateInput(const nlohmann::json& input);
bool NeedsReconfirmation(const nlohmann::json& input);
acceptance::Checks Evaluate(const nlohmann::json& input, const nlohmann::json& observed);
nlohmann::json Routes(const nlohmann::json& tasks, const nlohmann::json& results);

} // namespace replaydelta::approval

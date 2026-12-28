#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace replaydelta::acceptance {

struct Options {
  std::optional<std::string> plan_sha256;
  bool bundle{false};
};

// All digests refer to the exact bytes supplied here. A baseline is explanatory only.
// Throws std::invalid_argument for malformed contracts, never for a failed observation.
nlohmann::json Verify(std::string_view plan, std::string_view candidate,
                      std::optional<std::string_view> baseline = std::nullopt,
                      const Options& options = {});

std::string RenderHtml(const nlohmann::json& report);

} // namespace replaydelta::acceptance

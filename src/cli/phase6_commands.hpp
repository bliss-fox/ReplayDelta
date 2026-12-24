#pragma once

#include <string>
#include <vector>

namespace replaydelta::cli {

int handle_timing_audit(const std::vector<std::string>& args);
int handle_genesis_pipeline(const std::vector<std::string>& args);

} // namespace replaydelta::cli

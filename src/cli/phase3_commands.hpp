#pragma once

#include <string>
#include <vector>

namespace replaydelta::cli {

int handle_genesis_audit(const std::vector<std::string>& args);
int handle_bundle_pack(const std::vector<std::string>& args);
int handle_bundle_verify(const std::vector<std::string>& args);

} // namespace replaydelta::cli

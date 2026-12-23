#pragma once

#include <string>
#include <vector>

namespace replaydelta::cli {

int handle_recovery_worker(const std::vector<std::string>& args);
int handle_recovery_demo(const std::vector<std::string>& args);
int handle_chunk_diff(const std::vector<std::string>& args);
int handle_reduce(const std::vector<std::string>& args);

} // namespace replaydelta::cli

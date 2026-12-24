#pragma once

#include <string>
#include <vector>

namespace replaydelta::cli {

int handle_genesis_import(const std::vector<std::string>& args);
int handle_bundle_advise(const std::vector<std::string>& args);
int handle_bundle_signoff(const std::vector<std::string>& args);
int handle_tracedesk_export(const std::vector<std::string>& args);
int handle_export_case(const std::vector<std::string>& args);
int handle_bench(const std::vector<std::string>& args);

} // namespace replaydelta::cli

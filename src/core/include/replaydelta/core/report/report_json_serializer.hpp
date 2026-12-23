#pragma once

#include "replaydelta/core/model/types.hpp"

#include <filesystem>
#include <string>

namespace replaydelta::core {

class ReportJsonSerializer {
public:
  static std::string Serialize(const ReportModel& model, int indent = 2);
  static bool WriteToFile(const ReportModel& model,
                          const std::filesystem::path& path,
                          std::string& error,
                          int indent = 2);
};

} // namespace replaydelta::core

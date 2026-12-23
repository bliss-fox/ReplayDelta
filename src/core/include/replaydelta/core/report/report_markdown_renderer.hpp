#pragma once

#include "replaydelta/core/model/types.hpp"

#include <filesystem>
#include <string>

namespace replaydelta::core {

class ReportMarkdownRenderer {
public:
  static std::string Render(const ReportModel& model);
  static bool WriteToFile(const ReportModel& model,
                          const std::filesystem::path& path,
                          std::string& error);
};

} // namespace replaydelta::core

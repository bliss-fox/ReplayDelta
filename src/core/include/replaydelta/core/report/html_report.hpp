#pragma once

#include "replaydelta/core/report/diff_report.hpp"

#include <filesystem>
#include <string>

namespace replaydelta::core {

class HtmlReportGenerator {
public:
  // Renders a zero-dependency, self-contained interactive single-file HTML report.
  // All JSON and text content is strictly escaped against </script> breakouts and XSS.
  static std::string Render(const DiffReport& report);

  static bool WriteToFile(const DiffReport& report,
                          const std::filesystem::path& path,
                          std::string& error);
};

} // namespace replaydelta::core

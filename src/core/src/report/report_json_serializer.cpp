#include "replaydelta/core/report/report_json_serializer.hpp"

#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <fstream>
#include <system_error>

namespace replaydelta::core {

std::string ReportJsonSerializer::Serialize(const ReportModel& model, int indent) {
  const nlohmann::json j = to_json(model);
  return j.dump(indent) + "\n";
}

bool ReportJsonSerializer::WriteToFile(const ReportModel& model,
                                       const std::filesystem::path& path,
                                       std::string& error,
                                       int indent) {
  if (path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open report JSON file for writing: " + PathToUtf8(path);
    return false;
  }
  const std::string content = Serialize(model, indent);
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  ofs.flush();
  if (ofs.fail()) {
    error = "Failed while writing report JSON file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

} // namespace replaydelta::core

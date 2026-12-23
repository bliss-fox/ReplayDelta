#pragma once

#include "replaydelta/core/model/types.hpp"

#include <string>
#include <vector>

namespace replaydelta::core {

enum class ArchiveErrorKind {
  None,
  ContainerOrIndexError,
  ValidationError
};

struct ArchiveReadResult {
  bool mcap_read_ok{false};
  ArchiveErrorKind error_kind{ArchiveErrorKind::None};
  std::string error_code;
  std::string mcap_read_error;
  std::vector<OrderCommand> commands;
};

class IInputArchiveReader {
public:
  virtual ~IInputArchiveReader() = default;
  virtual ArchiveReadResult ReadCommands(const CaseManifest& manifest, ReadOrder read_order) = 0;
};

} // namespace replaydelta::core

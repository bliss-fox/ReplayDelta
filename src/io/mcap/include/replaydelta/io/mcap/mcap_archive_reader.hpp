#pragma once

#include "replaydelta/core/interfaces/i_input_archive_reader.hpp"

namespace replaydelta::io::mcap {

class McapArchiveReader final : public replaydelta::core::IInputArchiveReader {
public:
  replaydelta::core::ArchiveReadResult ReadCommands(
      const replaydelta::core::CaseManifest& manifest,
      replaydelta::core::ReadOrder read_order) override;
};

} // namespace replaydelta::io::mcap

#pragma once

#include "replaydelta/adapters/orderbook/interfaces.hpp"

namespace replaydelta::adapters::orderbook {

class McapArchiveReader final : public IInputArchiveReader {
public:
  ArchiveReadResult ReadCommands(const CaseManifest& manifest,
                                 ReadOrder read_order) override;
};

} // namespace replaydelta::adapters::orderbook

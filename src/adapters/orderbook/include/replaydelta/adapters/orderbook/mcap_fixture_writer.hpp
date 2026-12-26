#pragma once

#include "replaydelta/adapters/orderbook/types.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replaydelta::adapters::orderbook {

struct McapFixtureOptions {
  std::string channel_topic{"rd/orders"};
  std::string message_encoding{"application/json"};
  std::string profile;
  bool no_message_index{false};
  bool no_chunk_index{false};
  bool no_chunking{false};
};

struct McapFixtureMessage {
  uint32_t sequence{0};
  uint64_t log_time_ns{0};
  uint64_t publish_time_ns{0};
  std::string payload;
};

struct RdOrderFixtureRecord {
  uint32_t mcap_seq{0};
  uint64_t log_time_ns{0};
  uint64_t biz_seq{0};
  CommandType cmd_type{CommandType::NewLimit};
  std::string order_id;
  OrderSide side{OrderSide::Buy};
  int64_t price_ticks{0};
  int64_t qty_lots{0};
};

class McapFixtureWriter final {
public:
  static std::string EncodeRdOrderPayload(const RdOrderFixtureRecord& record);

  static bool WriteRawMessages(const std::filesystem::path& output_path,
                               const McapFixtureOptions& options,
                               const std::vector<McapFixtureMessage>& messages,
                               std::string& error);

  static bool WriteRdOrderMessages(const std::filesystem::path& output_path,
                                   const McapFixtureOptions& options,
                                   const std::vector<RdOrderFixtureRecord>& records,
                                   std::string& error);
};

} // namespace replaydelta::adapters::orderbook

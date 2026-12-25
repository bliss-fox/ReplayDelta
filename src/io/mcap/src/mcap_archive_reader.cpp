#include "replaydelta/io/mcap/mcap_archive_reader.hpp"

#include "replaydelta/core/util/utf8_path.hpp"

#ifndef MCAP_PUBLIC
#define MCAP_PUBLIC
#endif
#include <mcap/mcap.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace replaydelta::io::mcap {
namespace {

using replaydelta::core::ArchiveErrorKind;
using replaydelta::core::ArchiveReadResult;
using replaydelta::core::CaseManifest;
using replaydelta::core::CommandType;
using replaydelta::core::InputCodec;
using replaydelta::core::kMaxSafePrice;
using replaydelta::core::kMaxSafeQty;
using replaydelta::core::OrderCommand;
using replaydelta::core::OrderSide;
using replaydelta::core::parse_command_type;
using replaydelta::core::parse_order_side;
using replaydelta::core::ReadOrder;

struct RawMessageItem {
  std::string channel_name;
  uint32_t sequence{0};
  uint64_t log_time_ns{0};
  std::string payload_bytes;
  uint64_t file_ord{0};
};

struct RawLocatorKey {
  std::string channel_name;
  uint32_t sequence{0};
  uint64_t log_time_ns{0};
  std::string payload_bytes;

  bool operator==(const RawLocatorKey&) const = default;
};

struct RawLocatorKeyHash {
  static void hash_combine(std::size_t& seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
  }

  std::size_t operator()(const RawLocatorKey& key) const noexcept {
    std::size_t seed = std::hash<std::string>{}(key.channel_name);
    hash_combine(seed, std::hash<uint32_t>{}(key.sequence));
    hash_combine(seed, std::hash<uint64_t>{}(key.log_time_ns));
    hash_combine(seed, std::hash<std::string>{}(key.payload_bytes));
    return seed;
  }
};

struct FileCloser {
  void operator()(std::FILE* f) const noexcept {
    if (f != nullptr) {
      std::fclose(f);
    }
  }
};

using UniqueFile = std::unique_ptr<std::FILE, FileCloser>;

UniqueFile open_binary_read(const std::filesystem::path& path) {
#if defined(_WIN32)
  std::FILE* f = nullptr;
  if (_wfopen_s(&f, path.wstring().c_str(), L"rb") != 0) {
    return nullptr;
  }
  return UniqueFile(f);
#else
  return UniqueFile(std::fopen(path.string().c_str(), "rb"));
#endif
}

ArchiveReadResult make_container_error(std::string message) {
  ArchiveReadResult res;
  res.mcap_read_ok = false;
  res.error_kind = ArchiveErrorKind::ContainerOrIndexError;
  res.error_code = "ContainerOrIndexError";
  res.mcap_read_error = std::move(message);
  return res;
}

ArchiveReadResult make_validation_error(std::string error_code, std::string message) {
  ArchiveReadResult res;
  res.mcap_read_ok = false;
  res.error_kind = ArchiveErrorKind::ValidationError;
  res.error_code = std::move(error_code);
  res.mcap_read_error = std::move(message);
  return res;
}

std::string format_raw_locator(std::string_view archive_filename,
                               std::string_view channel_name,
                               uint32_t sequence,
                               uint64_t log_ns,
                               uint64_t file_ord) {
  std::string out;
  out.reserve(archive_filename.size() + channel_name.size() + 64);
  out.append(archive_filename);
  out.append("#channel=");
  out.append(channel_name);
  out.append(",seq=");
  out.append(std::to_string(sequence));
  out.append(",log_ns=");
  out.append(std::to_string(log_ns));
  out.append(",file_ord=");
  out.append(std::to_string(file_ord));
  return out;
}

bool is_ascii_whitespace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::vector<std::string_view> split_ascii_whitespace(std::string_view text) {
  std::vector<std::string_view> tokens;
  std::size_t i = 0;
  const std::size_t n = text.size();
  while (i < n) {
    while (i < n && is_ascii_whitespace(text[i])) {
      ++i;
    }
    if (i >= n) {
      break;
    }
    std::size_t j = i;
    while (j < n && !is_ascii_whitespace(text[j])) {
      ++j;
    }
    tokens.push_back(text.substr(i, j - i));
    i = j;
  }
  return tokens;
}

bool parse_strict_int64_token(std::string_view token, int64_t& out) noexcept {
  if (token.empty()) {
    return false;
  }
  int64_t value = 0;
  const char* begin = token.data();
  const char* end = begin + token.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
  if (ec != std::errc{} || ptr != end) {
    return false;
  }
  out = value;
  return true;
}

bool extract_strict_int64(const nlohmann::json& j,
                          const char* key,
                          int64_t& out,
                          std::string& error) {
  const auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer() || it->is_boolean()) {
    error = std::string("Missing or non-integer field '") + key + "'";
    return false;
  }
  if (it->is_number_unsigned()) {
    const uint64_t u = it->get<uint64_t>();
    if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      error = std::string("Integer overflow for int64 field '") + key + "'";
      return false;
    }
    out = static_cast<int64_t>(u);
    return true;
  }
  out = it->get<int64_t>();
  return true;
}

bool extract_strict_uint64(const nlohmann::json& j,
                           const char* key,
                           uint64_t& out,
                           std::string& error) {
  const auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer() || it->is_boolean()) {
    error = std::string("Missing or non-integer field '") + key + "'";
    return false;
  }
  if (it->is_number_unsigned()) {
    out = it->get<uint64_t>();
    return true;
  }
  const int64_t s = it->get<int64_t>();
  if (s < 0) {
    error = std::string("Negative value for unsigned field '") + key + "'";
    return false;
  }
  out = static_cast<uint64_t>(s);
  return true;
}

bool extract_strict_string(const nlohmann::json& j,
                           const char* key,
                           std::string& out,
                           std::string& error) {
  const auto it = j.find(key);
  if (it == j.end() || !it->is_string()) {
    error = std::string("Missing or non-string field '") + key + "'";
    return false;
  }
  out = it->get<std::string>();
  return true;
}

bool decode_legacy_cross_text_v1(const RawMessageItem& raw,
                                 const std::string& raw_locator,
                                 OrderCommand& out,
                                 std::string& error_code,
                                 std::string& error_msg) {
  if (raw.sequence == 0) {
    error_code = "InvalidInputRecord";
    error_msg = "legacy_cross_text_v1 requires MCAP message.sequence > 0 at " + raw_locator;
    return false;
  }

  const auto tokens = split_ascii_whitespace(raw.payload_bytes);
  if (tokens.size() != 4) {
    error_code = "InvalidInputRecord";
    error_msg = "legacy_cross_text_v1 requires exactly 4 whitespace-separated tokens at " + raw_locator;
    return false;
  }

  if (tokens[0].empty()) {
    error_code = "InvalidInputRecord";
    error_msg = "Empty order_id in legacy_cross_text_v1 at " + raw_locator;
    return false;
  }

  OrderSide side = OrderSide::None;
  if (tokens[1] == "buy") {
    side = OrderSide::Buy;
  } else if (tokens[1] == "sell") {
    side = OrderSide::Sell;
  } else {
    error_code = "InvalidInputRecord";
    error_msg = "Invalid side '" + std::string(tokens[1]) + "' in legacy_cross_text_v1 at " + raw_locator;
    return false;
  }

  int64_t price_ticks = 0;
  int64_t qty_lots = 0;
  if (!parse_strict_int64_token(tokens[2], price_ticks) ||
      !parse_strict_int64_token(tokens[3], qty_lots)) {
    error_code = "InvalidInputRecord";
    error_msg = "Invalid integer price or qty in legacy_cross_text_v1 at " + raw_locator;
    return false;
  }

  if (price_ticks < 1 || price_ticks > kMaxSafePrice) {
    error_code = "InvalidInputRecord";
    error_msg = "price_ticks out of [1, kMaxSafePrice] at " + raw_locator;
    return false;
  }
  if (qty_lots < 1 || qty_lots > kMaxSafeQty) {
    error_code = "InvalidInputRecord";
    error_msg = "qty_lots out of [1, kMaxSafeQty] at " + raw_locator;
    return false;
  }

  out.input_pos = 0;
  out.biz_seq = static_cast<uint64_t>(raw.sequence);
  out.order_id = std::string(tokens[0]);
  out.cmd_type = CommandType::NewLimit;
  out.side = side;
  out.price_ticks = price_ticks;
  out.qty_lots = qty_lots;
  out.raw_log_ns = raw.log_time_ns;
  out.raw_mcap_seq = raw.sequence;
  out.raw_locator = raw_locator;
  return true;
}

bool decode_rd_order_mcap_v1(const RawMessageItem& raw,
                             const std::string& raw_locator,
                             OrderCommand& out,
                             std::string& error_code,
                             std::string& error_msg) {
  const nlohmann::json j = nlohmann::json::parse(raw.payload_bytes, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    error_code = "InvalidInputRecord";
    error_msg = "Invalid JSON object payload in rd_order_mcap_v1 at " + raw_locator;
    return false;
  }

  std::string field_err;
  std::string cmd_type_str;
  if (!extract_strict_string(j, "cmd_type", cmd_type_str, field_err)) {
    error_code = "InvalidInputRecord";
    error_msg = field_err + " at " + raw_locator;
    return false;
  }
  const auto cmd_type_opt = parse_command_type(cmd_type_str);
  if (!cmd_type_opt.has_value()) {
    error_code = "InvalidInputRecord";
    error_msg = "Invalid cmd_type '" + cmd_type_str + "' at " + raw_locator;
    return false;
  }
  if (*cmd_type_opt == CommandType::Checkpoint || *cmd_type_opt == CommandType::Restore) {
    error_code = "UnsupportedCommandInPhase1";
    error_msg = "Command '" + cmd_type_str + "' is unsupported in Phase 1 at " + raw_locator;
    return false;
  }

  uint64_t biz_seq = 0;
  if (!extract_strict_uint64(j, "biz_seq", biz_seq, field_err)) {
    error_code = "InvalidInputRecord";
    error_msg = field_err + " at " + raw_locator;
    return false;
  }
  if (biz_seq == 0) {
    error_code = "InvalidInputRecord";
    error_msg = "biz_seq must be > 0 at " + raw_locator;
    return false;
  }

  std::string order_id;
  if (!extract_strict_string(j, "order_id", order_id, field_err) || order_id.empty()) {
    error_code = "InvalidInputRecord";
    error_msg = (order_id.empty() ? "order_id must not be empty" : field_err) + " at " + raw_locator;
    return false;
  }

  std::string side_str;
  if (!extract_strict_string(j, "side", side_str, field_err)) {
    error_code = "InvalidInputRecord";
    error_msg = field_err + " at " + raw_locator;
    return false;
  }
  const auto side_opt = parse_order_side(side_str);
  if (!side_opt.has_value()) {
    error_code = "InvalidInputRecord";
    error_msg = "Invalid side '" + side_str + "' at " + raw_locator;
    return false;
  }

  int64_t price_ticks = 0;
  if (!extract_strict_int64(j, "price_ticks", price_ticks, field_err)) {
    error_code = "InvalidInputRecord";
    error_msg = field_err + " at " + raw_locator;
    return false;
  }

  int64_t qty_lots = 0;
  if (!extract_strict_int64(j, "qty_lots", qty_lots, field_err)) {
    error_code = "InvalidInputRecord";
    error_msg = field_err + " at " + raw_locator;
    return false;
  }

  if (*cmd_type_opt == CommandType::NewLimit) {
    if (*side_opt != OrderSide::Buy && *side_opt != OrderSide::Sell) {
      error_code = "InvalidInputRecord";
      error_msg = "NewLimit side must be Buy or Sell at " + raw_locator;
      return false;
    }
    if (price_ticks < 1 || price_ticks > kMaxSafePrice) {
      error_code = "InvalidInputRecord";
      error_msg = "NewLimit price_ticks out of [1, kMaxSafePrice] at " + raw_locator;
      return false;
    }
    if (qty_lots < 1 || qty_lots > kMaxSafeQty) {
      error_code = "InvalidInputRecord";
      error_msg = "NewLimit qty_lots out of [1, kMaxSafeQty] at " + raw_locator;
      return false;
    }
  } else if (*cmd_type_opt == CommandType::Cancel) {
    if (*side_opt != OrderSide::None) {
      error_code = "InvalidInputRecord";
      error_msg = "Cancel side must be None at " + raw_locator;
      return false;
    }
    if (price_ticks != 0) {
      error_code = "InvalidInputRecord";
      error_msg = "Cancel price_ticks must be 0 at " + raw_locator;
      return false;
    }
    if (qty_lots > 0) {
      error_code = "UnsupportedPartialCancelInPhase1";
      error_msg = "Partial cancel (qty_lots > 0) is unsupported in Phase 1 at " + raw_locator;
      return false;
    }
    if (qty_lots < 0) {
      error_code = "InvalidInputRecord";
      error_msg = "Cancel qty_lots must be 0 (negative value invalid) at " + raw_locator;
      return false;
    }
  }

  out.input_pos = 0;
  out.biz_seq = biz_seq;
  out.order_id = std::move(order_id);
  out.cmd_type = *cmd_type_opt;
  out.side = *side_opt;
  out.price_ticks = price_ticks;
  out.qty_lots = qty_lots;
  out.raw_log_ns = raw.log_time_ns;
  out.raw_mcap_seq = raw.sequence;
  out.raw_locator = raw_locator;
  return true;
}

bool read_mcap_messages_pass(const std::filesystem::path& archive_path,
                              const std::string& input_channel,
                              ::mcap::ReadMessageOptions::ReadOrder mcap_order,
                              std::vector<RawMessageItem>& out_items,
                              std::string& out_error) {
  out_items.clear();

  UniqueFile file = open_binary_read(archive_path);
  if (!file) {
    out_error = "Failed to open MCAP archive: " + replaydelta::core::PathToUtf8(archive_path);
    return false;
  }

  try {
    ::mcap::FileReader file_reader(file.get());
    ::mcap::McapReader reader;
    const ::mcap::Status open_status = reader.open(file_reader);
    if (!open_status.ok()) {
      out_error = open_status.message.empty() ? "McapReader::open failed" : open_status.message;
      return false;
    }

    ::mcap::ReadMessageOptions options;
    options.readOrder = mcap_order;
    auto view = reader.readMessages(options);

    uint64_t ord = 0;
    for (const auto& msg_view : view) {
      if (!msg_view.channel || msg_view.channel->topic != input_channel) {
        continue;
      }
      const ::mcap::Message& msg = msg_view.message;
      RawMessageItem item;
      item.channel_name = msg_view.channel->topic;
      item.sequence = msg.sequence;
      item.log_time_ns = msg.logTime;
      if (msg.dataSize > 0 && msg.data != nullptr) {
        item.payload_bytes.assign(reinterpret_cast<const char*>(msg.data),
                                  static_cast<std::size_t>(msg.dataSize));
      }
      item.file_ord = ord++;
      out_items.push_back(std::move(item));
    }

    const ::mcap::Status view_status = view.status();
    if (!view_status.ok()) {
      out_items.clear();
      out_error = view_status.message.empty() ? "MCAP readMessages failed" : view_status.message;
      return false;
    }
  } catch (const std::exception& ex) {
    out_items.clear();
    out_error = ex.what();
    return false;
  }

  return true;
}

} // namespace

ArchiveReadResult McapArchiveReader::ReadCommands(const CaseManifest& manifest,
                                                  ReadOrder read_order) {
  const std::filesystem::path archive_path =
      !manifest.resolved_input_path.empty()
          ? manifest.resolved_input_path
          : replaydelta::core::PathFromUtf8(manifest.input_archive_path);
  const std::string archive_filename = replaydelta::core::PathFilenameUtf8(archive_path);

  std::vector<RawMessageItem> file_order_items;
  std::string container_err;
  if (!read_mcap_messages_pass(archive_path,
                               manifest.input_channel,
                               ::mcap::ReadMessageOptions::ReadOrder::FileOrder,
                               file_order_items,
                               container_err)) {
    return make_container_error(std::move(container_err));
  }

  std::vector<RawMessageItem> ordered_items;
  if (read_order == ReadOrder::LogTimeOrder) {
    std::unordered_map<RawLocatorKey, std::deque<uint64_t>, RawLocatorKeyHash> file_ord_queues;
    file_ord_queues.reserve(file_order_items.size());
    for (const auto& item : file_order_items) {
      RawLocatorKey key{item.channel_name, item.sequence, item.log_time_ns, item.payload_bytes};
      file_ord_queues[std::move(key)].push_back(item.file_ord);
    }

    if (!read_mcap_messages_pass(archive_path,
                                 manifest.input_channel,
                                 ::mcap::ReadMessageOptions::ReadOrder::LogTimeOrder,
                                 ordered_items,
                                 container_err)) {
      return make_container_error(std::move(container_err));
    }

    for (auto& item : ordered_items) {
      RawLocatorKey key{item.channel_name, item.sequence, item.log_time_ns, item.payload_bytes};
      auto it = file_ord_queues.find(key);
      if (it == file_ord_queues.end() || it->second.empty()) {
        return make_container_error(
            "MCAP index inconsistency: LogTimeOrder message missing from FileOrder pass");
      }
      item.file_ord = it->second.front();
      it->second.pop_front();
    }
  } else {
    ordered_items = std::move(file_order_items);
  }

  std::vector<OrderCommand> commands;
  commands.reserve(ordered_items.size());

  std::unordered_set<uint64_t> seen_biz_seqs;
  std::unordered_set<std::string> seen_new_order_ids;
  seen_biz_seqs.reserve(ordered_items.size());
  seen_new_order_ids.reserve(ordered_items.size());

  for (const auto& raw : ordered_items) {
    const std::string raw_locator = format_raw_locator(
        archive_filename, raw.channel_name, raw.sequence, raw.log_time_ns, raw.file_ord);

    OrderCommand cmd;
    std::string error_code;
    std::string error_msg;
    bool decoded = false;
    if (manifest.input_codec == InputCodec::LegacyCrossTextV1) {
      decoded = decode_legacy_cross_text_v1(raw, raw_locator, cmd, error_code, error_msg);
    } else if (manifest.input_codec == InputCodec::RdOrderMcapV1) {
      decoded = decode_rd_order_mcap_v1(raw, raw_locator, cmd, error_code, error_msg);
    } else {
      return make_validation_error("InvalidInputRecord", "Unsupported input_codec");
    }

    if (!decoded) {
      return make_validation_error(std::move(error_code), std::move(error_msg));
    }

    if (!seen_biz_seqs.insert(cmd.biz_seq).second) {
      return make_validation_error(
          "InvalidInputRecord",
          "Duplicate biz_seq " + std::to_string(cmd.biz_seq) + " at " + raw_locator);
    }

    if (cmd.cmd_type == CommandType::NewLimit &&
        !seen_new_order_ids.insert(cmd.order_id).second) {
      return make_validation_error(
          "InvalidInputRecord",
          "Duplicate NewLimit order_id '" + cmd.order_id + "' at " + raw_locator);
    }

    commands.push_back(std::move(cmd));
  }

  if (read_order == ReadOrder::BizSeqOrder) {
    std::stable_sort(commands.begin(), commands.end(),
                     [](const OrderCommand& a, const OrderCommand& b) {
                       return a.biz_seq < b.biz_seq;
                     });
  }

  for (std::size_t i = 0; i < commands.size(); ++i) {
    commands[i].input_pos = static_cast<uint64_t>(i + 1);
  }

  ArchiveReadResult result;
  result.mcap_read_ok = true;
  result.error_kind = ArchiveErrorKind::None;
  result.commands = std::move(commands);
  return result;
}

} // namespace replaydelta::io::mcap

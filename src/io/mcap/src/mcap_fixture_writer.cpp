#include "replaydelta/io/mcap/mcap_fixture_writer.hpp"

#include "replaydelta/core/util/utf8_path.hpp"

#ifndef MCAP_PUBLIC
#define MCAP_PUBLIC
#endif
#include <mcap/writer.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <exception>
#include <fstream>
#include <string>
#include <system_error>

namespace replaydelta::io::mcap {

std::string McapFixtureWriter::EncodeRdOrderPayload(const RdOrderFixtureRecord& record) {
  const nlohmann::json j{
      {"biz_seq", record.biz_seq},
      {"cmd_type", std::string(replaydelta::core::to_string(record.cmd_type))},
      {"order_id", record.order_id},
      {"side", std::string(replaydelta::core::to_string(record.side))},
      {"price_ticks", record.price_ticks},
      {"qty_lots", record.qty_lots}};
  return j.dump();
}

bool McapFixtureWriter::WriteRawMessages(const std::filesystem::path& output_path,
                                         const McapFixtureOptions& options,
                                         const std::vector<McapFixtureMessage>& messages,
                                         std::string& error) {
  if (options.channel_topic.empty()) {
    error = "McapFixtureOptions::channel_topic must not be empty";
    return false;
  }

  if (output_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(output_path.parent_path(), ec);
    if (ec) {
      error = "Failed to create parent directory for " + replaydelta::core::PathToUtf8(output_path) + ": " + ec.message();
      return false;
    }
  }

  std::ofstream ofs(output_path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "Failed to open output MCAP file for writing: " + replaydelta::core::PathToUtf8(output_path);
    return false;
  }

  try {
    ::mcap::McapWriter writer;
    ::mcap::McapWriterOptions writer_opts(options.profile);
    writer_opts.compression = ::mcap::Compression::None;
    writer_opts.noMessageIndex = options.no_message_index;
    writer_opts.noChunkIndex = options.no_chunk_index;
    writer_opts.noChunking = options.no_chunking;

    writer.open(ofs, writer_opts);

    ::mcap::Channel channel(options.channel_topic, options.message_encoding, 0);
    writer.addChannel(channel);

    for (const auto& m : messages) {
      ::mcap::Message msg{};
      msg.channelId = channel.id;
      msg.sequence = m.sequence;
      msg.logTime = m.log_time_ns;
      msg.publishTime = (m.publish_time_ns != 0) ? m.publish_time_ns : m.log_time_ns;
      msg.dataSize = m.payload.size();
      msg.data = m.payload.empty()
                     ? nullptr
                     : reinterpret_cast<const std::byte*>(m.payload.data());
      const ::mcap::Status status = writer.write(msg);
      if (!status.ok()) {
        writer.terminate();
        error = status.message.empty() ? "McapWriter::write failed" : status.message;
        return false;
      }
    }

    writer.close();
  } catch (const std::exception& ex) {
    error = ex.what();
    return false;
  }

  ofs.flush();
  if (!ofs.good()) {
    error = "Failed while flushing output MCAP file: " + replaydelta::core::PathToUtf8(output_path);
    return false;
  }

  return true;
}

bool McapFixtureWriter::WriteRdOrderMessages(const std::filesystem::path& output_path,
                                             const McapFixtureOptions& options,
                                             const std::vector<RdOrderFixtureRecord>& records,
                                             std::string& error) {
  std::vector<McapFixtureMessage> raw_messages;
  raw_messages.reserve(records.size());
  for (const auto& rec : records) {
    McapFixtureMessage msg;
    msg.sequence = rec.mcap_seq;
    msg.log_time_ns = rec.log_time_ns;
    msg.publish_time_ns = rec.log_time_ns;
    msg.payload = EncodeRdOrderPayload(rec);
    raw_messages.push_back(std::move(msg));
  }
  return WriteRawMessages(output_path, options, raw_messages, error);
}

} // namespace replaydelta::io::mcap

#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::core {

struct TraceRecord {
  uint64_t line_no{0}; // 1-based line number in JSONL or 1-based index in JSON array.
  std::string raw_line;
  nlohmann::json data;
};

struct TraceStream {
  std::string source_label;
  std::string source_sha256;
  std::vector<TraceRecord> records;
  bool has_end_marker{false};
  bool explicit_incomplete_end_marker{false};
  bool records_after_end_marker{false};
  std::optional<uint64_t> declared_end_count;
  bool end_marker_count_mismatch{false};
  bool invalid_end_marker{false};
  std::string invalid_end_marker_reason;
  bool was_json_array{false};
  nlohmann::json raw_end_marker;
};

struct ScalarKey {
  std::string canonical; // Type-tagged canonical key (e.g. "n:1", "s:1", "b:true").
  std::string display;   // Human-readable scalar label for reports/messages.
};

// Loads either a JSONL file (one JSON object per non-empty line) or a JSON array of objects.
// Pure end-marker records (e.g. {"_end": true, "count": N}) are extracted into TraceStream metadata.
bool LoadTraceFromFile(const std::filesystem::path& path,
                       TraceStream& out_stream,
                       std::string& error);

bool LoadTraceFromString(std::string_view content,
                         std::string source_label,
                         TraceStream& out_stream,
                         std::string& error);

// Writes records as compact JSONL (or JSON array when as_json_array=true),
// optionally appending {"_end":true,"count":N}.
bool WriteTraceToFile(const std::filesystem::path& path,
                      const std::vector<TraceRecord>& records,
                      bool append_end_marker,
                      std::string& error,
                      bool as_json_array = false);

std::string SerializeTraceToJsonl(const std::vector<TraceRecord>& records,
                                  bool append_end_marker);

std::string SerializeTraceToJsonArray(const std::vector<TraceRecord>& records,
                                      bool append_end_marker);

// Resolves a dotted path like "meta.timestamp" or "com_m.0" inside a JSON value.
const nlohmann::json* ResolveJsonPath(const nlohmann::json& root, std::string_view dotted_path);

// Extracts a type-tagged canonical scalar key plus human-readable display string
// (returns std::nullopt if missing, null, complex, or empty string).
std::optional<ScalarKey> ExtractTypedScalarKey(const nlohmann::json& root, std::string_view dotted_path);

// Converts a scalar JSON value at dotted_path to a type-tagged canonical string key
// (returns std::nullopt if missing, null, complex, or empty string).
std::optional<std::string> ExtractScalarKey(const nlohmann::json& root, std::string_view dotted_path);

} // namespace replaydelta::core

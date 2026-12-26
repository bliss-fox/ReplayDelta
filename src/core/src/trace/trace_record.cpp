#include "replaydelta/core/trace/trace_record.hpp"

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <charconv>
#include <fstream>
#include <sstream>

namespace replaydelta::core {

namespace {

bool is_ascii_ws(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string_view trim_ws(std::string_view s) noexcept {
  while (!s.empty() && is_ascii_ws(s.front())) {
    s.remove_prefix(1);
  }
  while (!s.empty() && is_ascii_ws(s.back())) {
    s.remove_suffix(1);
  }
  return s;
}

bool is_end_marker_key(std::string_view k) noexcept {
  return k == "_end" || k == "end_marker" || k == "count" ||
         k == "status" || k == "checksum" || k == "sha256";
}

void set_invalid_end_marker(TraceStream& stream, std::string reason) {
  stream.invalid_end_marker = true;
  if (stream.invalid_end_marker_reason.empty()) {
    stream.invalid_end_marker_reason = std::move(reason);
  }
}

bool try_consume_end_marker(const nlohmann::json& obj, TraceStream& stream) {
  if (!obj.is_object()) {
    return false;
  }
  bool has_marker_key = false;
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    if (!is_end_marker_key(it.key())) {
      return false;
    }
    if (it.key() == "_end" || it.key() == "end_marker") {
      has_marker_key = true;
    }
  }
  if (!has_marker_key) {
    return false;
  }

  stream.raw_end_marker = obj;

  bool has_bool_flag = false;
  bool seen_true = false;
  bool seen_false = false;
  for (const char* k : {"_end", "end_marker"}) {
    if (!obj.contains(k)) {
      continue;
    }
    if (!obj[k].is_boolean()) {
      set_invalid_end_marker(stream, std::string("end_marker field '") + k + "' must be a boolean");
    } else {
      has_bool_flag = true;
      if (obj[k].get<bool>()) {
        seen_true = true;
      } else {
        seen_false = true;
      }
    }
  }

  if (seen_true && seen_false) {
    set_invalid_end_marker(stream, "conflicting '_end' and 'end_marker' boolean values");
  }

  if (obj.contains("checksum")) {
    set_invalid_end_marker(stream, "unvalidated end_marker field 'checksum' is not supported");
  }
  if (obj.contains("sha256")) {
    set_invalid_end_marker(stream, "unvalidated end_marker field 'sha256' is not supported");
  }

  if (obj.contains("status")) {
    const auto& st = obj["status"];
    if (!st.is_string()) {
      set_invalid_end_marker(stream, "end_marker 'status' must be a string");
    } else {
      const std::string& s = st.get_ref<const std::string&>();
      if (s != "ok" && s != "completed" && s != "complete") {
        set_invalid_end_marker(stream, "end_marker reported non-success status '" + s + "'");
      }
    }
  }

  if (obj.contains("count")) {
    const auto& c = obj["count"];
    if (c.is_number_unsigned()) {
      if (!stream.declared_end_count.has_value()) {
        stream.declared_end_count = c.get<uint64_t>();
      }
    } else if (c.is_number_integer() && c.get<int64_t>() >= 0) {
      if (!stream.declared_end_count.has_value()) {
        stream.declared_end_count = static_cast<uint64_t>(c.get<int64_t>());
      }
    } else {
      set_invalid_end_marker(stream, "end_marker 'count' must be a non-negative integer");
    }
  }

  if (seen_false) {
    // Sticky: never allow a subsequent {"_end":true} to clear an earlier incomplete marker.
    stream.explicit_incomplete_end_marker = true;
    stream.has_end_marker = false;
  } else if (has_bool_flag && seen_true) {
    if (!stream.explicit_incomplete_end_marker) {
      stream.has_end_marker = true;
    }
  }
  return true;
}

} // namespace

bool LoadTraceFromString(std::string_view content,
                         std::string source_label,
                         TraceStream& out_stream,
                         std::string& error) {
  out_stream = TraceStream{};
  out_stream.source_label = std::move(source_label);
  out_stream.source_sha256 = sha256_hex(content);

  // Strip UTF-8 BOM if present.
  if (content.size() >= 3 &&
      static_cast<unsigned char>(content[0]) == 0xEF &&
      static_cast<unsigned char>(content[1]) == 0xBB &&
      static_cast<unsigned char>(content[2]) == 0xBF) {
    content.remove_prefix(3);
  }

  const std::string_view trimmed = trim_ws(content);
  if (trimmed.empty()) {
    return true;
  }

  // Support standard JSON array of objects as well as JSONL.
  if (trimmed.front() == '[') {
    out_stream.was_json_array = true;
    nlohmann::json parsed = ParseExactJson(trimmed);
    if (parsed.is_discarded() || !parsed.is_array()) {
      error = "Invalid JSON array trace in '" + out_stream.source_label + "'";
      return false;
    }
    uint64_t idx = 0;
    bool seen_end_marker = false;
    for (const auto& item : parsed) {
      ++idx;
      if (!item.is_object()) {
        error = "Trace element #" + std::to_string(idx) + " in '" +
                out_stream.source_label + "' must be a JSON object";
        return false;
      }
      if (try_consume_end_marker(item, out_stream)) {
        if (seen_end_marker) {
          out_stream.records_after_end_marker = true;
        }
        seen_end_marker = true;
        continue;
      }
      if (seen_end_marker) {
        out_stream.records_after_end_marker = true;
      }
      TraceRecord rec;
      rec.line_no = idx;
      rec.raw_line = DumpExactJson(item);
      rec.data = item;
      out_stream.records.push_back(std::move(rec));
    }
  } else {
    size_t pos = 0;
    uint64_t line_no = 0;
    bool seen_end_marker = false;
    while (pos <= content.size()) {
      const size_t nl = content.find('\n', pos);
      const std::string_view raw_line =
          (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
      ++line_no;
      const std::string_view clean = trim_ws(raw_line);
      if (!clean.empty()) {
        nlohmann::json parsed = ParseExactJson(clean);
        if (parsed.is_discarded() || !parsed.is_object()) {
          error = "Invalid JSON object at line " + std::to_string(line_no) + " in '" +
                  out_stream.source_label + "'";
          return false;
        }
        if (try_consume_end_marker(parsed, out_stream)) {
          if (seen_end_marker) {
            out_stream.records_after_end_marker = true;
          }
          seen_end_marker = true;
        } else {
          if (seen_end_marker) {
            out_stream.records_after_end_marker = true;
          }
          TraceRecord rec;
          rec.line_no = line_no;
          rec.raw_line = std::string(clean);
          rec.data = std::move(parsed);
          out_stream.records.push_back(std::move(rec));
        }
      }
      if (nl == std::string_view::npos) {
        break;
      }
      pos = nl + 1;
    }
  }

  if (out_stream.has_end_marker && out_stream.declared_end_count.has_value() &&
      *out_stream.declared_end_count != out_stream.records.size()) {
    out_stream.end_marker_count_mismatch = true;
  }

  return true;
}

bool LoadTraceFromFile(const std::filesystem::path& path,
                       TraceStream& out_stream,
                       std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Failed to open trace file: " + PathToUtf8(path);
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  if (in.bad()) {
    error = "Failed reading trace file: " + PathToUtf8(path);
    return false;
  }
  return LoadTraceFromString(oss.str(), PathToUtf8(path), out_stream, error);
}

std::string SerializeTraceToJsonl(const std::vector<TraceRecord>& records,
                                  bool append_end_marker) {
  std::string out;
  for (const auto& rec : records) {
    if (!rec.raw_line.empty() && rec.raw_line.find('\n') == std::string::npos &&
        rec.raw_line.find('\r') == std::string::npos) {
      out.append(rec.raw_line);
    } else {
      out.append(DumpExactJson(rec.data));
    }
    out.push_back('\n');
  }
  if (append_end_marker) {
    nlohmann::json marker{
        {"_end", true},
        {"count", records.size()}};
    out.append(marker.dump());
    out.push_back('\n');
  }
  return out;
}

std::string SerializeTraceToJsonArray(const std::vector<TraceRecord>& records,
                                      bool append_end_marker) {
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& rec : records) {
    arr.push_back(rec.data);
  }
  if (append_end_marker) {
    arr.push_back(nlohmann::json{{"_end", true}, {"count", records.size()}});
  }
  return DumpExactJson(arr, 2) + "\n";
}

bool WriteTraceToFile(const std::filesystem::path& path,
                      const std::vector<TraceRecord>& records,
                      bool append_end_marker,
                      std::string& error,
                      bool as_json_array) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      error = "Failed creating directory for '" + PathToUtf8(path) + "': " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "Failed opening trace output file for write: " + PathToUtf8(path);
    return false;
  }
  const std::string serialized = as_json_array
                                     ? SerializeTraceToJsonArray(records, append_end_marker)
                                     : SerializeTraceToJsonl(records, append_end_marker);
  out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
  out.flush();
  if (!out.good()) {
    error = "Failed writing trace output file: " + PathToUtf8(path);
    return false;
  }
  return true;
}

const nlohmann::json* ResolveJsonPath(const nlohmann::json& root, std::string_view dotted_path) {
  if (dotted_path.empty()) {
    return &root;
  }
  // Direct key match first (supports keys that literally contain a dot).
  if (root.is_object()) {
    const std::string direct(dotted_path);
    auto it = root.find(direct);
    if (it != root.end()) {
      return &(*it);
    }
  }

  if (dotted_path.front() == '.' || dotted_path.back() == '.') {
    return nullptr;
  }

  const nlohmann::json* cur = &root;
  size_t pos = 0;
  while (pos < dotted_path.size()) {
    const size_t dot = dotted_path.find('.', pos);
    const std::string_view seg =
        (dot == std::string_view::npos) ? dotted_path.substr(pos) : dotted_path.substr(pos, dot - pos);
    if (seg.empty()) {
      return nullptr;
    }
    if (cur->is_object()) {
      const std::string key(seg);
      auto it = cur->find(key);
      if (it == cur->end()) {
        return nullptr;
      }
      cur = &(*it);
    } else if (cur->is_array()) {
      size_t idx = 0;
      const auto [ptr, ec] = std::from_chars(seg.data(), seg.data() + seg.size(), idx);
      if (ec != std::errc{} || ptr != seg.data() + seg.size() || idx >= cur->size()) {
        return nullptr;
      }
      cur = &((*cur)[idx]);
    } else {
      return nullptr;
    }
    if (dot == std::string_view::npos) {
      break;
    }
    pos = dot + 1;
  }
  return cur;
}

std::optional<ScalarKey> ExtractTypedScalarKey(const nlohmann::json& root, std::string_view dotted_path) {
  const nlohmann::json* v = ResolveJsonPath(root, dotted_path);
  if (v == nullptr || v->is_null() || v->is_object() || v->is_array()) {
    return std::nullopt;
  }
  if (v->is_string()) {
    const std::string& s = v->get_ref<const std::string&>();
    if (s.empty()) {
      return std::nullopt;
    }
    return ScalarKey{"s:" + s, s};
  }
  if (v->is_boolean()) {
    const std::string label = v->get<bool>() ? "true" : "false";
    return ScalarKey{"b:" + label, label};
  }
  if (IsJsonNumber(*v)) {
    if (auto dec = BigDecimal::FromJsonNumber(*v); dec.has_value()) {
      const std::string norm = dec->ToString();
      return ScalarKey{"n:" + norm, norm};
    }
    const std::string raw = DumpExactJson(*v);
    return ScalarKey{"n:" + raw, raw};
  }
  return std::nullopt;
}

std::optional<std::string> ExtractScalarKey(const nlohmann::json& root, std::string_view dotted_path) {
  auto k = ExtractTypedScalarKey(root, dotted_path);
  if (!k.has_value()) {
    return std::nullopt;
  }
  return std::move(k->canonical);
}

} // namespace replaydelta::core

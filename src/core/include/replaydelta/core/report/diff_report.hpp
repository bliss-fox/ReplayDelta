#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::core {

inline constexpr std::string_view kReportSchemaVersion = "rd.report.v2";

enum class Verdict {
  Match,         // exit 0
  Diff,          // exit 10
  RuleViolation, // exit 11
  NotComparable, // exit 12
  Error          // exit 2
};

std::string_view to_string(Verdict v) noexcept;
std::optional<Verdict> parse_verdict(std::string_view s) noexcept;
int verdict_exit_code(Verdict v) noexcept;

struct FieldDiff {
  uint64_t record_index{0}; // 1-based aligned record index
  uint64_t baseline_line{0};
  uint64_t candidate_line{0};
  std::string key;          // alignment key value if keyed, else "#<index>"
  std::string field_path;   // e.g. "price" or "com_m.0"
  std::string baseline_value;
  std::string candidate_value;
  std::string abs_diff;     // exact BigDecimal |b - c| for numeric diffs, empty otherwise
  std::string tolerance;    // e.g. "abs=0.01" or "exact"
  bool is_input_field{false};
};

struct RuleViolation {
  std::string side;         // "baseline" | "candidate"
  std::string rule_id;
  std::string rule_kind;    // "conservation" | "bounds" | "monotonic" | "non_negative" | "required_fields" | domain-specific
  uint64_t record_index{0}; // 1-based record index (0 for stream-level)
  uint64_t line_no{0};
  std::string key;
  std::string field;
  std::string message;
  std::string observed_value;
  std::string expected_desc;
};

struct RecordDiffEntry {
  uint64_t record_index{0}; // 1-based
  uint64_t baseline_line{0};
  uint64_t candidate_line{0};
  std::string key;
  std::string status;       // "match" | "diff" | "violation" | "input_mismatch" | "missing_candidate" | "missing_baseline"
  std::vector<FieldDiff> field_diffs;
  nlohmann::json baseline_json;
  nlohmann::json candidate_json;
};

struct ChunkDigestEntry {
  uint64_t chunk_index{0}; // 1-based
  uint64_t start_record{0};
  uint64_t end_record{0};
  std::string baseline_sha256;
  std::string candidate_sha256;
  bool matched{true};
};

struct ChunkDigestSummary {
  size_t chunk_size{0};
  size_t total_chunks{0};
  size_t divergent_chunks{0};
  std::optional<uint64_t> first_divergent_chunk;
  std::vector<ChunkDigestEntry> chunks;
};

struct ReductionSummary {
  bool reproduced_original{false};
  bool reduced_verified{false};
  size_t original_record_count{0};
  size_t reduced_record_count{0};
  size_t evaluations{0};
  std::string reduced_output_path;
  std::vector<uint64_t> kept_original_lines;
};

struct DiffReport {
  std::string schema_version{std::string(kReportSchemaVersion)};
  std::string tool_version;
  std::string git_commit;
  std::string mode; // "diff" | "run" | "reduce" | "orderbook" | "orderbook-recover" | "genesis"
  std::string case_id;

  Verdict verdict{Verdict::Match};
  int exit_code{0};
  std::string summary;

  std::string baseline_label;
  std::string candidate_label;
  std::string baseline_sha256;
  std::string candidate_sha256;
  std::string baseline_command;
  std::string candidate_command;
  double baseline_duration_ms{0.0};
  double candidate_duration_ms{0.0};

  size_t baseline_record_count{0};
  size_t candidate_record_count{0};
  size_t aligned_record_count{0};
  bool baseline_has_end_marker{false};
  bool candidate_has_end_marker{false};
  std::optional<bool> baseline_stream_complete;
  std::optional<bool> candidate_stream_complete;

  std::vector<std::string> not_comparable_reasons;
  size_t total_diff_records{0};
  size_t total_field_diffs{0};
  bool records_truncated{false};

  std::optional<FieldDiff> first_input_diff;
  std::optional<FieldDiff> first_output_diff;
  std::optional<ChunkDigestSummary> chunk_summary;
  std::optional<ReductionSummary> reduction;

  std::vector<RecordDiffEntry> records;
  std::vector<RuleViolation> violations;
  nlohmann::json metadata = nlohmann::json::object();
};

nlohmann::json DiffReportToJson(const DiffReport& report);
bool DiffReportFromJson(const nlohmann::json& j, DiffReport& out_report, std::string& error);

bool WriteDiffReportJson(const DiffReport& report,
                         const std::filesystem::path& path,
                         std::string& error);

bool ReadDiffReportJson(const std::filesystem::path& path,
                        DiffReport& out_report,
                        std::string& error);

std::string RenderTerminalSummary(const DiffReport& report,
                                  const std::vector<std::string>& artifact_paths = {});

} // namespace replaydelta::core

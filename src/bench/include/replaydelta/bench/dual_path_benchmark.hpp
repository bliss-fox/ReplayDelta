#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace replaydelta::bench {

inline constexpr std::string_view kBenchReportSchemaVersion = "rd.bench.v1";

struct LatencySummary {
  double p50{0.0};
  double p95{0.0};
  double p99{0.0};
  double p999{0.0};
  double max{0.0};
};

struct MemoryPathResult {
  std::string engine_id;
  std::string rule_version;
  size_t warmup_commands{0};
  size_t timed_commands{0};
  size_t fills_count{0};
  size_t rejections_count{0};
  double total_ms{0.0};
  double throughput_ops_sec{0.0};
  LatencySummary latency_ns;
};

struct RecoverablePathResult {
  std::string engine_id{"reference_book"};
  std::string rule_version{"price_time_fifo_v1"};
  std::string sqlite_lib_version;
  std::string journal_mode{"WAL"};
  std::string synchronous_mode{"FULL"};
  size_t warmup_commands{0};
  size_t timed_committed{0};
  size_t reused_retries{0};
  size_t conflict_rejections{0};
  size_t max_queue_backlog{0};
  std::string integrity_check;
  double total_ms{0.0};
  double throughput_ops_sec{0.0};
  LatencySummary latency_us;
};

struct DualPathBenchmarkConfig {
  uint64_t seed{20261224ULL};
  size_t warmup_orders{200};
  size_t memory_orders{2000};
  size_t recoverable_orders{200};
  bool include_recoverable{true};
  std::string git_commit{"unknown"};
  std::string build_config{"unknown"};
  std::string compiler_ver{"unknown"};
};

struct DualPathBenchmarkReport {
  std::string schema_version{std::string(kBenchReportSchemaVersion)};
  uint64_t seed{0};
  std::string workload_sha256;
  std::string git_commit;
  std::string build_config;
  std::string compiler_ver;
  uint32_t hardware_concurrency{0};
  std::vector<MemoryPathResult> memory_paths;
  std::optional<RecoverablePathResult> recoverable_path;
  std::string comparability_disclaimer;
};

class DualPathBenchmark {
public:
  static bool Run(const DualPathBenchmarkConfig& config,
                  const std::filesystem::path& scratch_dir,
                  DualPathBenchmarkReport& out_report,
                  std::string& error);

  static std::string SerializeReportJson(const DualPathBenchmarkReport& report, int indent = 2);
  static std::string RenderReportMarkdown(const DualPathBenchmarkReport& report);
};

} // namespace replaydelta::bench

#include "replaydelta/bench/dual_path_benchmark.hpp"

#include "replaydelta/adapters/orderbook/liquibook_adapter.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/model/types.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <random>
#include <sstream>
#include <system_error>
#include <thread>

namespace replaydelta::bench {
namespace {

using namespace replaydelta::core;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::recovery;

std::vector<OrderCommand> generate_synthetic_workload(uint64_t seed,
                                                      size_t count,
                                                      std::string& out_sha256) {
  std::mt19937_64 rng(seed);
  std::vector<OrderCommand> cmds;
  cmds.reserve(count);

  std::vector<std::string> live_ids;
  live_ids.reserve(count);

  std::ostringstream canonical;
  uint64_t next_id = 1;
  for (size_t i = 0; i < count; ++i) {
    OrderCommand cmd;
    cmd.input_pos = static_cast<uint64_t>(i + 1);
    cmd.biz_seq = static_cast<uint64_t>(i + 1);
    cmd.raw_log_ns = static_cast<uint64_t>((i + 1) * 1000ULL);
    cmd.raw_mcap_seq = static_cast<uint32_t>(i + 1);

    const uint64_t roll = rng() % 100;
    if (roll < 10 && !live_ids.empty()) {
      const size_t pick = static_cast<size_t>(rng() % live_ids.size());
      cmd.cmd_type = CommandType::Cancel;
      cmd.order_id = live_ids[pick];
      cmd.side = OrderSide::None;
      cmd.price_ticks = 0;
      cmd.qty_lots = 0;
      live_ids.erase(live_ids.begin() + static_cast<std::ptrdiff_t>(pick));
    } else {
      cmd.cmd_type = CommandType::NewLimit;
      cmd.order_id = "ORD_" + std::to_string(next_id++);
      cmd.side = (roll < 55) ? OrderSide::Buy : OrderSide::Sell;
      cmd.price_ticks = 98 + static_cast<int64_t>(rng() % 5); // Tight book 98..102 -> active matching
      cmd.qty_lots = 1 + static_cast<int64_t>(rng() % 10);
      live_ids.push_back(cmd.order_id);
      if (live_ids.size() > 256) {
        live_ids.erase(live_ids.begin());
      }
    }
    cmd.raw_locator = "bench#" + std::to_string(cmd.biz_seq);
    canonical << cmd.biz_seq << ":" << static_cast<int>(cmd.cmd_type) << ":" << cmd.order_id
              << ":" << static_cast<int>(cmd.side) << ":" << cmd.price_ticks << ":" << cmd.qty_lots
              << "\n";
    cmds.push_back(std::move(cmd));
  }

  out_sha256 = sha256_hex(canonical.str());
  return cmds;
}

LatencySummary compute_percentiles(std::vector<double> samples) {
  LatencySummary out;
  if (samples.empty()) {
    return out;
  }
  std::sort(samples.begin(), samples.end());
  auto pick = [&](double q) -> double {
    const double idx_f = q * static_cast<double>(samples.size() - 1);
    const size_t idx = static_cast<size_t>(std::ceil(idx_f));
    return samples[std::min(idx, samples.size() - 1)];
  };
  out.p50 = pick(0.50);
  out.p95 = pick(0.95);
  out.p99 = pick(0.99);
  out.p999 = pick(0.999);
  out.max = samples.back();
  return out;
}

template <typename MakeAdapterFn>
bool run_memory_path(const std::string& engine_id,
                     const std::string& rule_version,
                     const std::vector<OrderCommand>& warmup_cmds,
                     const std::vector<OrderCommand>& timed_cmds,
                     MakeAdapterFn make_adapter,
                     MemoryPathResult& out_res,
                     std::string& error) {
  // 1. Warmup on an isolated adapter so instruction/data caches are primed cleanly.
  if (!warmup_cmds.empty()) {
    auto warm_book = make_adapter();
    for (const auto& cmd : warmup_cmds) {
      const OrderBookStepResult step = warm_book->ApplyCommand(cmd, RunSide::Baseline);
      if (step.end_status == CommandEndStatus::Aborted) {
        error = "Memory benchmark warmup aborted on " + engine_id + "/" + rule_version + ": " +
                step.diagnostic;
        return false;
      }
    }
  }

  // 2. Timed run strictly from pre-decoded OrderCommand to OrderBookStepResult.
  auto book = make_adapter();
  std::vector<double> latencies_ns;
  latencies_ns.reserve(timed_cmds.size());

  size_t fills = 0;
  size_t rejections = 0;
  const auto t_start = std::chrono::steady_clock::now();
  for (const auto& cmd : timed_cmds) {
    const auto c0 = std::chrono::steady_clock::now();
    const OrderBookStepResult step = book->ApplyCommand(cmd, RunSide::Baseline);
    const auto c1 = std::chrono::steady_clock::now();
    if (step.end_status == CommandEndStatus::Aborted) {
      error = "Memory benchmark command aborted on " + engine_id + "/" + rule_version + ": " +
              step.diagnostic;
      return false;
    }
    latencies_ns.push_back(
        std::chrono::duration<double, std::nano>(c1 - c0).count());

    for (const auto& ev : step.events) {
      if (ev.event_kind == TraceEventKind::Trade) {
        ++fills;
      } else if (ev.event_kind == TraceEventKind::OrderRejected) {
        ++rejections;
      }
    }
  }
  const auto t_end = std::chrono::steady_clock::now();

  out_res = MemoryPathResult{};
  out_res.engine_id = engine_id;
  out_res.rule_version = rule_version;
  out_res.warmup_commands = warmup_cmds.size();
  out_res.timed_commands = timed_cmds.size();
  out_res.fills_count = fills;
  out_res.rejections_count = rejections;
  out_res.total_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
  out_res.throughput_ops_sec =
      (out_res.total_ms > 0.0) ? (static_cast<double>(timed_cmds.size()) / (out_res.total_ms / 1000.0)) : 0.0;
  out_res.latency_ns = compute_percentiles(std::move(latencies_ns));
  return true;
}

std::string fmt2(double v) {
  std::ostringstream oss;
  oss << std::fixed << std::setprecision(2) << v;
  return oss.str();
}

} // namespace

bool DualPathBenchmark::Run(const DualPathBenchmarkConfig& config,
                            const std::filesystem::path& scratch_dir,
                            DualPathBenchmarkReport& out_report,
                            std::string& error) {
  if (config.memory_orders == 0) {
    error = "Benchmark memory_orders must be > 0";
    return false;
  }
  if (config.include_recoverable && config.recoverable_orders == 0) {
    error = "Benchmark recoverable_orders must be > 0 when include_recoverable is enabled";
    return false;
  }

  std::string warmup_sha;
  const std::vector<OrderCommand> warmup_cmds =
      generate_synthetic_workload(config.seed ^ 0x9E3779B97F4A7C15ULL, config.warmup_orders, warmup_sha);
  std::string workload_sha;
  const std::vector<OrderCommand> timed_cmds =
      generate_synthetic_workload(config.seed, config.memory_orders, workload_sha);

  out_report = DualPathBenchmarkReport{};
  out_report.seed = config.seed;
  out_report.workload_sha256 = workload_sha;
  out_report.git_commit = config.git_commit;
  out_report.build_config = config.build_config;
  out_report.compiler_ver = config.compiler_ver;
  out_report.hardware_concurrency = std::thread::hardware_concurrency();

  // Path 1: Pure In-Memory Matching Path (pre-decoded OrderCommand -> OrderBookStepResult).
  MemoryPathResult m_fifo;
  if (!run_memory_path(
          "reference_book", "price_time_fifo_v1", warmup_cmds, timed_cmds,
          []() { return std::make_unique<ReferenceBookAdapter>("none", "price_time_fifo_v1", ""); },
          m_fifo, error)) {
    return false;
  }
  out_report.memory_paths.push_back(std::move(m_fifo));

  MemoryPathResult m_prorata;
  if (!run_memory_path(
          "reference_book", "pro_rata_by_resting_v1", warmup_cmds, timed_cmds,
          []() {
            return std::make_unique<ReferenceBookAdapter>(
                "none", "pro_rata_by_resting_v1", "floor_plus_fifo_remainder");
          },
          m_prorata, error)) {
    return false;
  }
  out_report.memory_paths.push_back(std::move(m_prorata));

  MemoryPathResult m_lb;
  if (!run_memory_path(
          "liquibook_v2", "price_time_fifo_v1", warmup_cmds, timed_cmds,
          []() { return std::make_unique<LiquibookAdapter>("none"); },
          m_lb, error)) {
    return false;
  }
  out_report.memory_paths.push_back(std::move(m_lb));

  // Path 2: Recoverable Single-Writer SQLite WAL (synchronous=FULL) Path.
  if (config.include_recoverable) {
    std::error_code ec;
    std::filesystem::create_directories(scratch_dir, ec);
    if (ec) {
      error = "Failed creating benchmark scratch directory: " + ec.message();
      return false;
    }

    auto remove_sqlite_triplet = [](const std::filesystem::path& db) {
      std::error_code rm_ec;
      std::filesystem::path wal = db;
      wal += "-wal";
      std::filesystem::path shm = db;
      shm += "-shm";
      std::filesystem::remove(db, rm_ec);
      std::filesystem::remove(wal, rm_ec);
      std::filesystem::remove(shm, rm_ec);
    };
    struct SqliteTripletGuard {
      std::filesystem::path db;
      decltype(remove_sqlite_triplet)& cleaner;
      ~SqliteTripletGuard() { cleaner(db); }
    };

    const std::filesystem::path warm_db = scratch_dir / "bench_warmup_tmp.sqlite";
    const std::filesystem::path main_db = scratch_dir / "bench_recoverable_tmp.sqlite";
    remove_sqlite_triplet(warm_db);
    remove_sqlite_triplet(main_db);

    const size_t rec_warmup = std::min<size_t>(config.warmup_orders, 20);
    if (rec_warmup > 0) {
      SqliteTripletGuard warm_guard{warm_db, remove_sqlite_triplet};
      RecoveryCoordinator warm_coord("reference_book_v2", "price_time_fifo_v1");
      RecoverySummary ws;
      if (!warm_coord.OpenAndRecover(warm_db, ws, error)) {
        return false;
      }
      for (size_t i = 0; i < rec_warmup; ++i) {
        (void)warm_coord.SubmitCommand("WARM_" + std::to_string(i + 1), warmup_cmds[i]);
      }
    }

    std::string rec_sha;
    const std::vector<OrderCommand> rec_cmds =
        (config.recoverable_orders <= timed_cmds.size())
            ? std::vector<OrderCommand>(
                  timed_cmds.begin(),
                  timed_cmds.begin() + static_cast<std::ptrdiff_t>(config.recoverable_orders))
            : generate_synthetic_workload(config.seed, config.recoverable_orders, rec_sha);

    RecoverablePathResult rec_res;
    {
      SqliteTripletGuard main_guard{main_db, remove_sqlite_triplet};
      RecoveryCoordinator coord("reference_book_v2", "price_time_fifo_v1");
      RecoverySummary summary;
      if (!coord.OpenAndRecover(main_db, summary, error)) {
        return false;
      }
      rec_res.sqlite_lib_version = summary.sqlite_lib_version;
      rec_res.warmup_commands = rec_warmup;
      rec_res.max_queue_backlog = 0; // Synchronous single-writer queue depth is strictly 0.

      std::vector<double> latencies_us;
      latencies_us.reserve(rec_cmds.size());

      const auto t0 = std::chrono::steady_clock::now();
      for (size_t i = 0; i < rec_cmds.size(); ++i) {
        const std::string req_key = "BENCH_REQ_" + std::to_string(i + 1);
        const auto c0 = std::chrono::steady_clock::now();
        const SubmitOutcome out = coord.SubmitCommand(req_key, rec_cmds[i]);
        const auto c1 = std::chrono::steady_clock::now();
        if (out.status != SubmitStatus::Committed) {
          error = "Recoverable benchmark commit failed at index " + std::to_string(i) + ": " +
                  out.error_message;
          return false;
        }
        ++rec_res.timed_committed;
        latencies_us.push_back(std::chrono::duration<double, std::micro>(c1 - c0).count());
      }
      const auto t1 = std::chrono::steady_clock::now();

      rec_res.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
      rec_res.throughput_ops_sec =
          (rec_res.total_ms > 0.0)
              ? (static_cast<double>(rec_res.timed_committed) / (rec_res.total_ms / 1000.0))
              : 0.0;
      rec_res.latency_us = compute_percentiles(std::move(latencies_us));

      // Verify idempotent retry reuse & payload conflict rejection explicitly.
      const size_t retry_probes = std::min<size_t>(5, rec_cmds.size());
      for (size_t i = 0; i < retry_probes; ++i) {
        const SubmitOutcome retry_out =
            coord.SubmitCommand("BENCH_REQ_" + std::to_string(i + 1), rec_cmds[i]);
        if (retry_out.status == SubmitStatus::ReusedExisting) {
          ++rec_res.reused_retries;
        }
      }
      if (!rec_cmds.empty()) {
        OrderCommand altered = rec_cmds[0];
        altered.qty_lots += 1;
        const SubmitOutcome conf_out = coord.SubmitCommand("BENCH_REQ_1", altered);
        if (conf_out.status == SubmitStatus::PayloadConflict) {
          ++rec_res.conflict_rejections;
        }
      }

      if (!coord.CheckStoreIntegrity(rec_res.integrity_check, error)) {
        return false;
      }
    }
    out_report.recoverable_path = std::move(rec_res);
  }

  out_report.comparability_disclaimer =
      "双路径性能分离声明（对齐 docs/engineering-notes.md）："
      "路径 1（纯内存撮合路径）仅计时已解码 OrderCommand 至生成成交结果，不含磁盘/JSON/MCAP 解码与持久化；"
      "路径 2（可恢复单写者路径）计时单请求入队、撮合、SQLite WAL synchronous=FULL 原子事务提交与回执返回。"
      "两条路径衡量不同语义边界，严禁跨路径直接对比吞吐或延迟；跨构建对比须保持相同 seed、workload_sha256、硬件与 Release 构建配置。";
  if (out_report.build_config != "Release") {
    out_report.comparability_disclaimer +=
        " [警告：当前构建配置为 '" + out_report.build_config + "' 而非 Release，数据仅供功能回归，不作为发布级性能基准。]";
  }

  return true;
}

std::string DualPathBenchmark::SerializeReportJson(const DualPathBenchmarkReport& report, int indent) {
  nlohmann::json mem_arr = nlohmann::json::array();
  for (const auto& m : report.memory_paths) {
    mem_arr.push_back(nlohmann::json{
        {"engine_id", m.engine_id},
        {"rule_version", m.rule_version},
        {"warmup_commands", m.warmup_commands},
        {"timed_commands", m.timed_commands},
        {"fills_count", m.fills_count},
        {"rejections_count", m.rejections_count},
        {"total_ms", m.total_ms},
        {"throughput_ops_sec", m.throughput_ops_sec},
        {"latency_ns",
         {{"p50", m.latency_ns.p50},
          {"p95", m.latency_ns.p95},
          {"p99", m.latency_ns.p99},
          {"p999", m.latency_ns.p999},
          {"max", m.latency_ns.max}}}});
  }

  nlohmann::json rec_j = nullptr;
  if (report.recoverable_path.has_value()) {
    const auto& r = *report.recoverable_path;
    rec_j = nlohmann::json{
        {"engine_id", r.engine_id},
        {"rule_version", r.rule_version},
        {"sqlite_lib_version", r.sqlite_lib_version},
        {"journal_mode", r.journal_mode},
        {"synchronous_mode", r.synchronous_mode},
        {"warmup_commands", r.warmup_commands},
        {"timed_committed", r.timed_committed},
        {"reused_retries", r.reused_retries},
        {"conflict_rejections", r.conflict_rejections},
        {"max_queue_backlog", r.max_queue_backlog},
        {"integrity_check", r.integrity_check},
        {"total_ms", r.total_ms},
        {"throughput_ops_sec", r.throughput_ops_sec},
        {"latency_us",
         {{"p50", r.latency_us.p50},
          {"p95", r.latency_us.p95},
          {"p99", r.latency_us.p99},
          {"p999", r.latency_us.p999},
          {"max", r.latency_us.max}}}};
  }

  const nlohmann::json j{
      {"schema_version", report.schema_version},
      {"seed", report.seed},
      {"workload_sha256", report.workload_sha256},
      {"environment",
       {{"git_commit", report.git_commit},
        {"build_config", report.build_config},
        {"compiler_ver", report.compiler_ver},
        {"hardware_concurrency", report.hardware_concurrency}}},
      {"memory_paths", std::move(mem_arr)},
      {"recoverable_path", std::move(rec_j)},
      {"comparability_disclaimer", report.comparability_disclaimer}};
  return j.dump(indent) + "\n";
}

std::string DualPathBenchmark::RenderReportMarkdown(const DualPathBenchmarkReport& report) {
  std::ostringstream md;
  md << "# ReplayDelta 双路径性能基准报告\n\n";
  md << "> **可比性声明**：" << report.comparability_disclaimer << "\n\n";
  md << "## 1. 固定输入与运行环境\n\n";
  md << "| 项目 | 实测值 |\n| --- | --- |\n";
  md << "| `seed` | `" << report.seed << "` |\n";
  md << "| `workload_sha256` | `" << report.workload_sha256 << "` |\n";
  md << "| `git_commit` | `" << report.git_commit << "` |\n";
  md << "| `build_config` | `" << report.build_config << "` |\n";
  md << "| `compiler_ver` | `" << report.compiler_ver << "` |\n";
  md << "| `hardware_concurrency` | `" << report.hardware_concurrency << "` |\n\n";

  md << "## 2. 路径 1：纯内存撮合路径（已解码命令 → 成交结果）\n\n";
  md << "| 引擎 | 规则 | 预热 | 计次 | 成交数 | 拒单数 | 总耗时 (ms) | 吞吐 (ops/s) | P50 (ns) | P95 (ns) | P99 (ns) | Max (ns) |\n";
  md << "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n";
  for (const auto& m : report.memory_paths) {
    md << "| `" << m.engine_id << "` | `" << m.rule_version << "` | " << m.warmup_commands
       << " | " << m.timed_commands << " | " << m.fills_count << " | " << m.rejections_count
       << " | " << fmt2(m.total_ms) << " | " << fmt2(m.throughput_ops_sec)
       << " | " << fmt2(m.latency_ns.p50) << " | " << fmt2(m.latency_ns.p95)
       << " | " << fmt2(m.latency_ns.p99) << " | " << fmt2(m.latency_ns.max) << " |\n";
  }
  md << "\n";

  md << "## 3. 路径 2：可恢复单写者路径（撮合 + SQLite WAL `synchronous=FULL` 提交 + 回执）\n\n";
  if (!report.recoverable_path.has_value()) {
    md << "本次以 `--memory-only` 模式运行，未测量可恢复持久化路径。\n";
  } else {
    const auto& r = *report.recoverable_path;
    md << "| 项目 | 实测值 |\n| --- | --- |\n";
    md << "| SQLite 版本 / 日志模式 / 同步级别 | `" << r.sqlite_lib_version << "` / `"
       << r.journal_mode << "` / `" << r.synchronous_mode << "` |\n";
    md << "| 预热 / 计次提交 | `" << r.warmup_commands << "` / `" << r.timed_committed << "` |\n";
    md << "| 幂等重试复用 / 异载荷冲突拦截 | `" << r.reused_retries << "` / `" << r.conflict_rejections << "` |\n";
    md << "| 最大队列积压 (`max_queue_backlog`) | `" << r.max_queue_backlog << "` |\n";
    md << "| `PRAGMA integrity_check` | `" << r.integrity_check << "` |\n";
    md << "| 总耗时 (ms) / 吞吐 (ops/s) | `" << fmt2(r.total_ms) << " ms` / `" << fmt2(r.throughput_ops_sec) << " ops/s` |\n";
    md << "| 延迟分位 P50 / P95 / P99 / Max (µs) | `" << fmt2(r.latency_us.p50) << "` / `"
       << fmt2(r.latency_us.p95) << "` / `" << fmt2(r.latency_us.p99) << "` / `"
       << fmt2(r.latency_us.max) << "` |\n";
  }
  return md.str();
}

} // namespace replaydelta::bench

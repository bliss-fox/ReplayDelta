#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/bench/dual_path_benchmark.hpp"

#include <string>

using namespace replaydelta::bench;
using namespace replaydelta::tests;

TEST_CASE("Phase 4C: Dual-path benchmark separates pure in-memory and recoverable SQLite WAL paths",
          "[phase4c]") {
  TempDir tmp("rd_p4c_bench_");
  const auto out_dir = tmp.child("bench_out");

  const CliRunResult res = run_cli({
      "bench",
      "--orders", "500",
      "--warmup", "50",
      "--recoverable-orders", "40",
      "--seed", "20261224",
      "--out-dir", out_dir.string()});
  INFO("bench stderr: " << res.stderr_text);
  REQUIRE(res.exit_code == 0);

  const auto j = read_json_file(out_dir / "bench_report.json");
  const std::string md = read_text_file(out_dir / "bench_report.md");

  REQUIRE(j["schema_version"] == "rd.bench.v1");
  REQUIRE(j["workload_sha256"].get<std::string>().size() == 64);
  REQUIRE(j["memory_paths"].size() == 3);
  for (const auto& mp : j["memory_paths"]) {
    REQUIRE(mp["timed_commands"] == 500);
    REQUIRE(mp["fills_count"].get<size_t>() > 50);
    REQUIRE(mp["throughput_ops_sec"].get<double>() > 0.0);
    const auto& lat = mp["latency_ns"];
    REQUIRE(lat["p50"].get<double>() <= lat["p95"].get<double>());
    REQUIRE(lat["p95"].get<double>() <= lat["p99"].get<double>());
    REQUIRE(lat["p99"].get<double>() <= lat["p999"].get<double>());
    REQUIRE(lat["p999"].get<double>() <= lat["max"].get<double>());
  }

  REQUIRE(j["recoverable_path"].is_object());
  const auto& rp = j["recoverable_path"];
  REQUIRE(rp["journal_mode"] == "WAL");
  REQUIRE(rp["synchronous_mode"] == "FULL");
  REQUIRE(rp["timed_committed"] == 40);
  REQUIRE(rp["reused_retries"] == 5);
  REQUIRE(rp["conflict_rejections"] == 1);
  REQUIRE(rp["max_queue_backlog"] == 0);
  REQUIRE(rp["integrity_check"] == "ok");
  REQUIRE(rp["throughput_ops_sec"].get<double>() > 0.0);
  const auto& rlat = rp["latency_us"];
  REQUIRE(rlat["p50"].get<double>() <= rlat["p95"].get<double>());
  REQUIRE(rlat["p95"].get<double>() <= rlat["p99"].get<double>());
  REQUIRE(rlat["p99"].get<double>() <= rlat["max"].get<double>());

  // Deterministic workload fingerprint check across two independent runs with same seed.
  const auto out_dir2 = tmp.child("bench_out2");
  REQUIRE(run_cli({
              "bench",
              "--orders", "500",
              "--warmup", "10",
              "--memory-only",
              "--seed", "20261224",
              "--out-dir", out_dir2.string()})
              .exit_code == 0);
  const auto j2 = read_json_file(out_dir2 / "bench_report.json");
  REQUIRE(j2["workload_sha256"] == j["workload_sha256"]);
  REQUIRE(j2["recoverable_path"].is_null());

  REQUIRE(md.find("双路径性能分离声明") != std::string::npos);
}

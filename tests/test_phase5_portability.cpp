#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <filesystem>
#include <string>

using namespace replaydelta::tests;

TEST_CASE("Phase 5: Cross-platform CLI subprocess argument quoting, spaces, UTF-8 paths, and exact exit codes",
          "[phase5]") {
  TempDir tmp("rd_p5_portability_");

  // 1. Subprocess invocation with spaces & non-ASCII UTF-8 directory names works cleanly without shell mangling.
  const std::filesystem::path spaced_dir = tmp.path() / path_from_utf8("space dir/测试目录_utf8");
  std::filesystem::create_directories(spaced_dir);

  const auto gen_case = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");
  const CliRunResult aud = run_cli({
      "genesis-audit",
      "--case", path_to_utf8(gen_case),
      "--out-dir", path_to_utf8(spaced_dir)});
  INFO("stderr: " << aud.stderr_text);
  REQUIRE(aud.exit_code == 0);
  REQUIRE(std::filesystem::exists(spaced_dir / "genesis_report.json"));
  REQUIRE(std::filesystem::exists(spaced_dir / "genesis_report.md"));

  // 2. Bundle pack + advise (with spaces & quotes in summary) + signoff + verify inside spaced UTF-8 path.
  const auto bundle_path = spaced_dir / "evidence bundle.json";
  REQUIRE(run_cli({
              "bundle-pack",
              "--case", path_to_utf8(gen_case),
              "--report", path_to_utf8(spaced_dir / "genesis_report.json"),
              "--policy-id", "policy.portability.v1",
              "--level", "LevelB",
              "--out", path_to_utf8(bundle_path)})
              .exit_code == 0);

  const CliRunResult adv = run_cli({
      "bundle-advise",
      "--bundle", path_to_utf8(bundle_path),
      "--author-id", "ai-agent",
      "--summary", "Check \"quoted\" arg & spaces across OS subprocess",
      "--timestamp", "2026-12-24T10:00:00Z"});
  INFO("advise stderr: " << adv.stderr_text);
  REQUIRE(adv.exit_code == 0);

  const auto bj = read_json_file(bundle_path);
  REQUIRE(bj["advisory_hypotheses"].size() == 1);
  REQUIRE(bj["advisory_hypotheses"][0]["summary"] ==
          "Check \"quoted\" arg & spaces across OS subprocess");

  // 3. Nested self-subprocess orchestration (`pipeline`) inside spaced UTF-8 directory preserves exact exit 11!
  const auto pipe_dir = spaced_dir / "pipeline out";
  const CliRunResult pipe_res = run_cli({
      "pipeline",
      "--case", path_to_utf8(case_path("four_orders_reordered/case.json")),
      "--out-dir", path_to_utf8(pipe_dir)});
  INFO("pipeline stderr: " << pipe_res.stderr_text);
  REQUIRE(pipe_res.exit_code == 11);
  REQUIRE(std::filesystem::exists(pipe_dir / "report.json"));
}

TEST_CASE("Phase 5: Cross-platform build presets and GitHub Actions CI workflow contracts",
          "[phase5]") {
  const auto presets_path = source_dir() / "CMakePresets.json";
  REQUIRE(std::filesystem::exists(presets_path));
  const auto presets = read_json_file(presets_path);
  REQUIRE(presets["configurePresets"].is_array());

  bool has_win = false;
  bool has_linux = false;
  bool has_macos = false;
  for (const auto& p : presets["configurePresets"]) {
    const std::string name = p.at("name").get<std::string>();
    if (name == "win-x64-ninja-release") has_win = true;
    if (name == "linux-ninja-release") has_linux = true;
    if (name == "macos-ninja-release") has_macos = true;
  }
  REQUIRE(has_win);
  REQUIRE(has_linux);
  REQUIRE(has_macos);

  const auto build_sh = source_dir() / "scripts/build.sh";
  REQUIRE(std::filesystem::exists(build_sh));
  const std::string sh_text = read_text_file(build_sh);
  REQUIRE(sh_text.find("set -euo pipefail") != std::string::npos);

  const auto ci_yml = source_dir() / ".github/workflows/ci.yml";
  REQUIRE(std::filesystem::exists(ci_yml));
  const std::string ci_text = read_text_file(ci_yml);
  REQUIRE(ci_text.find("windows-latest") != std::string::npos);
  REQUIRE(ci_text.find("ubuntu-latest") != std::string::npos);
  REQUIRE((ci_text.find("macos-15") != std::string::npos ||
           ci_text.find("macos-latest") != std::string::npos));
  REQUIRE(ci_text.find("linux-sanitizers") != std::string::npos);
  REQUIRE(ci_text.find("--sanitizers") != std::string::npos);
  REQUIRE(ci_text.find("b8bb0c7bd52ce7178407a791972c55c4c3d77548") != std::string::npos);

  REQUIRE(std::filesystem::exists(source_dir() / "LICENSE"));
  REQUIRE(std::filesystem::exists(source_dir() / "CHANGELOG.md"));
  const auto release_yml = source_dir() / ".github/workflows/release.yml";
  REQUIRE(std::filesystem::exists(release_yml));
  const std::string release_text = read_text_file(release_yml);
  REQUIRE(release_text.find("b8bb0c7bd52ce7178407a791972c55c4c3d77548") != std::string::npos);
  REQUIRE(release_text.find("SHA256SUMS.txt") != std::string::npos);
}

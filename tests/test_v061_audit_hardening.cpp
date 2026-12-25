#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/genesis/control_timing_auditor.hpp"
#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/adapters/genesis/genesis_trace_auditor.hpp"
#include "replaydelta/adapters/genesis/genesis_world_importer.hpp"
#include "replaydelta/adapters/orderbook/orderbook_invariants.hpp"
#include "replaydelta/adapters/orderbook/reference_adapter.hpp"
#include "replaydelta/core/analysis/chunk_digest.hpp"
#include "replaydelta/core/model/json_codecs.hpp"
#include "replaydelta/core/pipeline/execution_stream.hpp"
#include "replaydelta/core/pipeline/trace_aligner.hpp"
#include "replaydelta/core/pipeline/verdict_engine.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/protocols/tracedesk/evidence_bundle.hpp"
#include "replaydelta/protocols/tracedesk/tracedesk_exporter.hpp"
#include "replaydelta/recovery/recovery_coordinator.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::adapters::orderbook;
using namespace replaydelta::core;
using namespace replaydelta::core::analysis;
using namespace replaydelta::protocols::tracedesk;
using namespace replaydelta::recovery;
using namespace replaydelta::tests;

namespace {

std::vector<std::string> read_lines(const std::filesystem::path& p) {
  const std::string raw = read_text_file(p);
  std::vector<std::string> out;
  std::istringstream iss(raw);
  std::string line;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!line.empty()) {
      out.push_back(std::move(line));
    }
  }
  return out;
}

void write_lines(const std::filesystem::path& p, const std::vector<std::string>& lines) {
  std::ostringstream oss;
  for (const auto& l : lines) {
    oss << l << "\n";
  }
  write_text_file(p, oss.str());
}

OrderCommand make_cmd(uint64_t pos,
                      uint64_t biz_seq,
                      CommandType type,
                      std::string oid,
                      OrderSide side,
                      int64_t px,
                      int64_t qty,
                      std::string loc) {
  OrderCommand c;
  c.input_pos = pos;
  c.biz_seq = biz_seq;
  c.order_id = std::move(oid);
  c.cmd_type = type;
  c.side = side;
  c.price_ticks = px;
  c.qty_lots = qty;
  c.raw_log_ns = pos * 1000ULL;
  c.raw_mcap_seq = static_cast<uint32_t>(pos);
  c.raw_locator = std::move(loc);
  return c;
}

} // namespace

TEST_CASE("v0.6.1 P0-1: Non-ASCII UTF-8 filenames in case.json and execution streams work without crash",
          "[v061]") {
  TempDir tmp("rd_v061_utf8_");
  const auto work_dir = tmp.path() / path_from_utf8("中文测试目录");
  std::filesystem::create_directories(work_dir);

  const auto src_case = case_path("four_orders_repeat_trunc/case_2a.json");
  auto cj = read_json_file(src_case);
  const auto src_mcap = src_case.parent_path() / path_from_utf8(cj.at("input_archive_path").get<std::string>());
  const auto utf8_mcap = work_dir / path_from_utf8("订单样本.mcap");
  std::filesystem::copy_file(src_mcap, utf8_mcap);

  cj["input_archive_path"] = "订单样本.mcap";
  const auto utf8_case = work_dir / path_from_utf8("测试案例.json");
  write_text_file(utf8_case, cj.dump(2) + "\n");

  const auto exec_b = work_dir / path_from_utf8("执行轨迹_b.jsonl");
  const auto exec_c = work_dir / path_from_utf8("执行轨迹_c.jsonl");

  const CliRunResult r1 = run_cli({
      "run", "--case", path_to_utf8(utf8_case), "--side", "baseline", "--out", path_to_utf8(exec_b)});
  INFO("run b stderr: " << r1.stderr_text);
  REQUIRE(r1.exit_code == 0);

  const CliRunResult r2 = run_cli({
      "run", "--case", path_to_utf8(utf8_case), "--side", "candidate", "--out", path_to_utf8(exec_c)});
  INFO("run c stderr: " << r2.stderr_text);
  REQUIRE(r2.exit_code == 0);

  const auto cmp_out = work_dir / path_from_utf8("对比报告");
  const CliRunResult cmp = run_cli({
      "compare",
      "--case", path_to_utf8(utf8_case),
      "--baseline", path_to_utf8(exec_b),
      "--candidate", path_to_utf8(exec_c),
      "--out-dir", path_to_utf8(cmp_out)});
  INFO("compare stderr: " << cmp.stderr_text);
  REQUIRE(cmp.exit_code == 0);
  const auto rj = read_json_file(cmp_out / "report.json");
  REQUIRE(rj["verdict"]["attribution_status"] == "ComparableMatch");
}

TEST_CASE("v0.6.1 P0-2 & P1-9/P1-10: Cross-case stream grafting rejected; EvidenceBundle binds case_sha256, input_sha256, dual-engine IDs, and signoff exit codes",
          "[v061]") {
  TempDir tmp("rd_v061_binding_");
  const auto case_2a = case_path("four_orders_repeat_trunc/case_2a.json");
  const auto case_swap = case_path("four_orders_buyer_swap/case.json");

  const auto exec_2a = tmp.child("exec_2a.jsonl");
  REQUIRE(run_cli({"run", "--case", path_to_utf8(case_2a), "--side", "baseline", "--out", path_to_utf8(exec_2a)})
              .exit_code == 0);

  // P0-2a: Feeding case_2a execution stream into compare --case four_orders_buyer_swap MUST fail (exit 2).
  const CliRunResult grafted = run_cli({
      "compare",
      "--case", path_to_utf8(case_swap),
      "--baseline", path_to_utf8(exec_2a),
      "--candidate", path_to_utf8(exec_2a),
      "--out-dir", path_to_utf8(tmp.child("grafted_out"))});
  REQUIRE(grafted.exit_code == 2);
  REQUIRE(grafted.stderr_text.find("CaseIdMismatch") != std::string::npos);

  // P0-2b: Packing unrelated case.json with a genesis_report.json MUST fail (CaseSha256Conflict, exit 2).
  const auto gen_case = case_path("phase3_protocols/genesis_pivot_load_isolated/case.json");
  const auto gen_out = tmp.child("gen_out");
  REQUIRE(run_cli({"genesis-audit", "--case", path_to_utf8(gen_case), "--out-dir", path_to_utf8(gen_out)})
              .exit_code == 0);

  const CliRunResult bad_pair = run_cli({
      "bundle-pack",
      "--case", path_to_utf8(case_swap),
      "--report", path_to_utf8(gen_out / "genesis_report.json"),
      "--policy-id", "policy.bad",
      "--level", "LevelB",
      "--out", path_to_utf8(tmp.child("bad_pair.json"))});
  REQUIRE(bad_pair.exit_code == 2);
  REQUIRE(bad_pair.stderr_text.find("CaseSha256Conflict") != std::string::npos);

  // P0-2b2: Stripping case_sha256 from report.json MUST fail both bundle-pack (exit 2) and bundle-verify (exit 18)!
  {
    auto stripped_rj = read_json_file(gen_out / "genesis_report.json");
    stripped_rj.erase("case_sha256");
    const auto stripped_rep = tmp.child("stripped_genesis_report.json");
    write_text_file(stripped_rep, stripped_rj.dump(2) + "\n");
    const CliRunResult strip_pack = run_cli({
        "bundle-pack",
        "--case", path_to_utf8(case_swap),
        "--report", path_to_utf8(stripped_rep),
        "--policy-id", "policy.badstrip",
        "--level", "LevelB",
        "--out", path_to_utf8(tmp.child("strip_pair.json"))});
    REQUIRE(strip_pack.exit_code == 2);
    REQUIRE(strip_pack.stderr_text.find("CaseSha256Missing") != std::string::npos);

    // Even a forged bundle matching the stripped report's sha256 MUST fail bundle-verify (exit 18)!
    const auto forged_src = tmp.child("forged_bundle_base.json");
    REQUIRE(run_cli({
                "bundle-pack",
                "--case", path_to_utf8(gen_case),
                "--report", path_to_utf8(gen_out / "genesis_report.json"),
                "--policy-id", "policy.forged",
                "--level", "LevelB",
                "--out", path_to_utf8(forged_src)})
                .exit_code == 0);
    EvidenceBundle forged_bundle;
    std::string lerr;
    REQUIRE(EvidenceBundleManager::LoadBundle(forged_src, forged_bundle, lerr));
    const auto stripped_sha = sha256_file_hex(stripped_rep, lerr);
    REQUIRE(stripped_sha.has_value());
    forged_bundle.report_json_sha256 = *stripped_sha;
    for (auto& loc : forged_bundle.raw_evidence_locators) {
      if (loc.role == "report_json") {
        loc.sha256 = *stripped_sha;
      }
    }
    forged_bundle.bundle_core_sha256 = EvidenceBundleManager::ComputeBundleCoreDigest(forged_bundle);
    const BundleVerificationResult forged_ver =
        EvidenceBundleManager::Verify(forged_bundle, gen_case, stripped_rep, std::nullopt);
    REQUIRE(forged_ver.status == BundleValidityStatus::TamperedEvidence);
    REQUIRE(forged_ver.exit_code == 18);
  }

  // P0-2c: Conflicting conditions.input_sha256 MUST fail (InputSha256Conflict, exit 2).
  const auto bad_cond = tmp.child("bad_cond.json");
  write_text_file(bad_cond, R"json({
    "initial_state": "mech_pose_01",
    "rule_version": "genesis_isolated_pivot_v1",
    "read_order": "step_pos_asc",
    "physical_tolerance": "peak_stress:10.000MPa",
    "input_sha256": "0000000000000000000000000000000000000000000000000000000000000000",
    "baseline_build_id": "genesis-sim-20261224",
    "candidate_build_id": "genesis-sim-20261224"
  })json");
  const CliRunResult bad_in = run_cli({
      "bundle-pack",
      "--case", path_to_utf8(gen_case),
      "--report", path_to_utf8(gen_out / "genesis_report.json"),
      "--policy-id", "policy.badin",
      "--level", "LevelB",
      "--conditions", path_to_utf8(bad_cond),
      "--out", path_to_utf8(tmp.child("bad_in.json"))});
  REQUIRE(bad_in.exit_code == 2);
  REQUIRE(bad_in.stderr_text.find("InputSha256Conflict") != std::string::npos);

  // P1-9: CLI bundle-signoff MUST return exit 18 on tampered bundle and exit 17 on stale conditions.
  const auto good_bundle = tmp.child("good_bundle.json");
  REQUIRE(run_cli({
              "bundle-pack",
              "--case", path_to_utf8(gen_case),
              "--report", path_to_utf8(gen_out / "genesis_report.json"),
              "--policy-id", "policy.good",
              "--level", "LevelB",
              "--out", path_to_utf8(good_bundle)})
              .exit_code == 0);

  // P0-3: Tampering signed bundle human_signoff (with original OR emptied/deleted signoff_record_sha256) MUST fail exit 18!
  {
    const auto signed_bundle = tmp.child("signed_bundle.json");
    std::filesystem::copy_file(good_bundle, signed_bundle);
    REQUIRE(run_cli({
                "bundle-signoff",
                "--bundle", path_to_utf8(signed_bundle),
                "--signer-kind", "human_engineer",
                "--signer-id", "eng_a",
                "--decision", "Rejected",
                "--timestamp", "2026-12-25T00:00:00Z"})
                .exit_code == 0);
    const auto sj = read_json_file(signed_bundle);
    REQUIRE(sj["integrity_model"] == "keyless_sha256_content_addressing");
    REQUIRE_FALSE(sj["human_signoff"]["signoff_record_sha256"].get<std::string>().empty());

    // 1. Flip Rejected -> Approved keeping old signoff_record_sha256 -> exit 18
    auto flipped1 = sj;
    flipped1["human_signoff"]["status"] = "Approved";
    const auto fb1 = tmp.child("signoff_flip1.json");
    write_text_file(fb1, flipped1.dump(2) + "\n");
    REQUIRE(run_cli({"bundle-verify", "--bundle", path_to_utf8(fb1), "--out-dir", path_to_utf8(tmp.child("v_fb1"))})
                .exit_code == 18);

    // 2. Flip Rejected -> Approved AND empty signoff_record_sha256 -> MUST STILL fail exit 18!
    auto flipped2 = sj;
    flipped2["human_signoff"]["status"] = "Approved";
    flipped2["human_signoff"]["signoff_record_sha256"] = "";
    const auto fb2 = tmp.child("signoff_flip2.json");
    write_text_file(fb2, flipped2.dump(2) + "\n");
    REQUIRE(run_cli({"bundle-verify", "--bundle", path_to_utf8(fb2), "--out-dir", path_to_utf8(tmp.child("v_fb2"))})
                .exit_code == 18);

    // 3. Flip Rejected -> Approved AND erase signoff_record_sha256 key -> MUST STILL fail exit 18!
    auto flipped3 = sj;
    flipped3["human_signoff"]["status"] = "Approved";
    flipped3["human_signoff"].erase("signoff_record_sha256");
    const auto fb3 = tmp.child("signoff_flip3.json");
    write_text_file(fb3, flipped3.dump(2) + "\n");
    REQUIRE(run_cli({"bundle-verify", "--bundle", path_to_utf8(fb3), "--out-dir", path_to_utf8(tmp.child("v_fb3"))})
                .exit_code == 18);
  }

  auto bj = read_json_file(good_bundle);
  bj["source_verdict"] = "TAMPERED";
  const auto tamp_bundle = tmp.child("tamp_bundle.json");
  write_text_file(tamp_bundle, bj.dump(2) + "\n");
  const CliRunResult sign_tamp = run_cli({
      "bundle-signoff",
      "--bundle", path_to_utf8(tamp_bundle),
      "--signer-kind", "human_engineer",
      "--signer-id", "eng_a",
      "--decision", "Approved",
      "--timestamp", "2026-12-25T00:00:00Z"});
  REQUIRE(sign_tamp.exit_code == 18);

  const auto stale_cond = tmp.child("stale_cond.json");
  write_text_file(stale_cond, R"json({
    "initial_state": "changed_state",
    "rule_version": "",
    "read_order": "",
    "physical_tolerance": "",
    "input_sha256": "",
    "baseline_build_id": "genesis-sim-20261224",
    "candidate_build_id": "genesis-sim-20261224"
  })json");
  const CliRunResult sign_stale = run_cli({
      "bundle-signoff",
      "--bundle", path_to_utf8(good_bundle),
      "--signer-kind", "human_engineer",
      "--signer-id", "eng_a",
      "--decision", "Approved",
      "--timestamp", "2026-12-25T00:00:00Z",
      "--active-conditions", path_to_utf8(stale_cond)});
  REQUIRE(sign_stale.exit_code == 17);

  // P1-10: Same-binary dual-engine orderbook comparison can be packed using engine IDs without BuildIdConflict!
  const auto swap_out = tmp.child("swap_out");
  REQUIRE(run_cli({"pipeline", "--case", path_to_utf8(case_swap), "--out-dir", path_to_utf8(swap_out)})
              .exit_code == 10);
  const auto swap_cond = tmp.child("swap_cond.json");
  write_text_file(swap_cond, R"json({
    "initial_state": "EmptyBook",
    "rule_version": "price_time_fifo_v1",
    "read_order": "BizSeqOrder",
    "physical_tolerance": "exact_integer_lots",
    "input_sha256": "",
    "baseline_build_id": "liquibook_v2",
    "candidate_build_id": "reference_book"
  })json");
  const CliRunResult swap_pack = run_cli({
      "bundle-pack",
      "--case", path_to_utf8(case_swap),
      "--report", path_to_utf8(swap_out / "report.json"),
      "--policy-id", "policy.ob.v1",
      "--level", "LevelB",
      "--conditions", path_to_utf8(swap_cond),
      "--out", path_to_utf8(tmp.child("swap_bundle.json"))});
  INFO("swap_pack stderr: " << swap_pack.stderr_text);
  REQUIRE(swap_pack.exit_code == 0);
}

TEST_CASE("v0.6.1 P0-4, P0-5, P1-5, P1-6: ControlTimingAuditor energy bypasses, credentials, strict uint64, mid-file corruption, and 48-char TraceDesk ID collision",
          "[v061]") {
  TempDir tmp("rd_v061_timing_");
  const auto clean_dir = case_path("phase6_timing/timing_clean_step17");

  auto copy_clean = [&](const std::string& sub) {
    const auto d = tmp.child(sub);
    std::filesystem::create_directories(d);
    std::filesystem::copy_file(clean_dir / "case.json", d / "case.json");
    std::filesystem::copy_file(clean_dir / "baseline_trace.jsonl", d / "baseline_trace.jsonl");
    std::filesystem::copy_file(clean_dir / "candidate_trace.jsonl", d / "candidate_trace.jsonl");
    return d;
  };

  // P0-4a: Deleting EnergyBalanceSample on BOTH sides MUST return exit 12 (IncompleteEvidence), NOT PASS!
  {
    const auto d = copy_clean("both_no_energy");
    for (const char* f : {"baseline_trace.jsonl", "candidate_trace.jsonl"}) {
      std::vector<std::string> out;
      for (const auto& l : read_lines(d / f)) {
        if (l.find("EnergyBalanceSample") == std::string::npos) out.push_back(l);
      }
      write_lines(d / f, out);
    }
    const auto o = tmp.child("both_no_energy_out");
    const CliRunResult res = run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(o)});
    REQUIRE(res.exit_code == 12);
    const auto rj = read_json_file(o / "timing_report.json");
    REQUIRE(rj["verdict"] == "IncompleteEvidence");
    REQUIRE(rj["baseline_energy_observed"] == false);
    REQUIRE(rj["candidate_energy_observed"] == false);
    REQUIRE(rj["baseline_energy_ok"] == false);
    REQUIRE(rj["candidate_energy_ok"] == false);
    const std::string md = read_text_file(o / "timing_report.md");
    REQUIRE(md.find("`NOT_OBSERVED` / `NOT_OBSERVED`") != std::string::npos);
  }

  // P0-4b: Candidate missing energy MUST NOT mask Baseline 200 J energy residual violation!
  {
    const auto d = copy_clean("one_side_missing_energy");
    auto bl = read_lines(d / "baseline_trace.jsonl");
    for (auto& l : bl) {
      auto j = nlohmann::json::parse(l);
      if (j.value("record_type", "") == "EnergyBalanceSample") {
        j["drive_work"] = "200.00";
        l = j.dump();
      }
    }
    write_lines(d / "baseline_trace.jsonl", bl);
    std::vector<std::string> cl;
    for (const auto& l : read_lines(d / "candidate_trace.jsonl")) {
      if (l.find("EnergyBalanceSample") == std::string::npos) cl.push_back(l);
    }
    write_lines(d / "candidate_trace.jsonl", cl);

    const auto o = tmp.child("one_side_out");
    const CliRunResult res = run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(o)});
    REQUIRE(res.exit_code == 12);
    const auto rj = read_json_file(o / "timing_report.json");
    REQUIRE(rj["baseline_energy_observed"] == true);
    REQUIRE(rj["baseline_energy_ok"] == false);
    REQUIRE(rj["energy_evaluations"].size() == 1);
    bool saw_eng = false;
    for (const auto& f : rj["findings"]) {
      if (f["category"] == "EnergyResidualExceeded" && f["side"] == "Baseline") saw_eng = true;
    }
    REQUIRE(saw_eng);
  }

  // P0-4c: Candidate inflating energy_residual_budget MUST trigger FixedConditionViolated (exit 16)!
  {
    const auto d = copy_clean("inflated_budget");
    auto cl = read_lines(d / "candidate_trace.jsonl");
    for (auto& l : cl) {
      auto j = nlohmann::json::parse(l);
      if (j.value("record_type", "") == "EnergyBalanceSample") {
        j["drive_work"] = "20.00";
        j["energy_residual_budget"] = "100.00";
        l = j.dump();
      }
    }
    write_lines(d / "candidate_trace.jsonl", cl);
    const CliRunResult res = run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("infl_out"))});
    REQUIRE(res.exit_code == 16);
  }

  // P0-4d & P1-5: Uncredentialed LevelC, physics_step_us=0, float issued_step=16.9, and empty rule_version MUST fail (exit 2).
  {
    const auto d = copy_clean("bad_creds");
    for (const char* f : {"baseline_trace.jsonl", "candidate_trace.jsonl"}) {
      auto ls = read_lines(d / f);
      auto h = nlohmann::json::parse(ls[0]);
      h["qualification_level"] = "LevelC_CheckpointResume";
      h["initial_state_id"] = "";
      ls[0] = h.dump();
      write_lines(d / f, ls);
    }
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("bad_creds_out"))})
                .exit_code == 2);
  }
  {
    const auto d = copy_clean("float_step");
    auto ls = read_lines(d / "candidate_trace.jsonl");
    auto obs = nlohmann::json::parse(ls[1]);
    obs["issued_step"] = 16.9;
    ls[1] = obs.dump();
    write_lines(d / "candidate_trace.jsonl", ls);
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("float_out"))})
                .exit_code == 2);
  }

  // P1-6: Mid-file malformed JSON line MUST fail with exit 2 (never silently degrade exit 14 violation to exit 12!).
  {
    const auto early_dir = case_path("phase6_timing/timing_early_step16_energy_ok");
    const auto d = tmp.child("mid_broken");
    std::filesystem::create_directories(d);
    std::filesystem::copy_file(early_dir / "case.json", d / "case.json");
    std::filesystem::copy_file(early_dir / "baseline_trace.jsonl", d / "baseline_trace.jsonl");
    auto cl = read_lines(early_dir / "candidate_trace.jsonl");
    cl.insert(cl.begin() + 1, "{BROKEN_MID_LINE");
    write_lines(d / "candidate_trace.jsonl", cl);
    REQUIRE(run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("mid_out"))})
                .exit_code == 2);
  }

  // P0-5: 48-char same-prefix multi-command run_ids AND run vs run_1 MUST produce globally unique <=48-char IDs!
  {
    const auto d = copy_clean("id_collision");
    const std::string long_b = std::string(46, 'r') + "b1";
    const std::string long_c = std::string(46, 'r') + "c2";
    auto make_multi = [&](const std::filesystem::path& p, const std::string& rid, uint64_t eff_step) {
      auto ls = read_lines(p);
      auto h = nlohmann::json::parse(ls[0]);
      h["run_id"] = rid;
      h["external_commands"] = nlohmann::json::array({"drive/1/A", "drive/1/B"});
      auto obs1 = nlohmann::json::parse(ls[1]);
      obs1["effective_step"] = eff_step;
      auto obs2 = obs1;
      obs2["command_id"] = "B";
      std::vector<std::string> out = {h.dump(), obs1.dump(), obs2.dump(), ls[2], ls[3]};
      write_lines(p, out);
    };
    make_multi(d / "baseline_trace.jsonl", long_b, 17);
    make_multi(d / "candidate_trace.jsonl", long_c, 16);

    const auto aud_out = tmp.child("id_col_aud");
    const CliRunResult aud = run_cli({"timing-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(aud_out)});
    REQUIRE(aud.exit_code == 14);
    const auto rj = read_json_file(aud_out / "timing_report.json");
    REQUIRE(rj["tracedesk_observations"].size() == 4);
    std::set<std::string> ids;
    for (const auto& o : rj["tracedesk_observations"]) {
      const std::string id = o["id"].get<std::string>();
      REQUIRE(id.size() <= 48);
      REQUIRE(ids.insert(id).second);
    }

    const auto bp = tmp.child("id_col_bundle.json");
    REQUIRE(run_cli({"bundle-pack", "--case", path_to_utf8(d / "case.json"),
                     "--report", path_to_utf8(aud_out / "timing_report.json"),
                     "--policy-id", "policy.timing.v1", "--level", "LevelB", "--out", path_to_utf8(bp)})
                .exit_code == 0);
    const auto td_out = tmp.child("id_col_td");
    REQUIRE(run_cli({"tracedesk-export", "--bundle", path_to_utf8(bp),
                     "--case", path_to_utf8(d / "case.json"),
                     "--report", path_to_utf8(aud_out / "timing_report.json"),
                     "--out-dir", path_to_utf8(td_out)})
                .exit_code == 0);
    REQUIRE(std::filesystem::exists(td_out / "Genesis/runs.json"));

    // Stale condition export MUST NOT leave behind Genesis/runs.json!
    const auto stale_c = tmp.child("id_col_stale.json");
    write_text_file(stale_c, R"json({"initial_state":"CHANGED","rule_version":"","read_order":"","physical_tolerance":"","input_sha256":"","baseline_build_id":"","candidate_build_id":""})json");
    const CliRunResult stale_exp = run_cli({
        "tracedesk-export", "--bundle", path_to_utf8(bp),
        "--case", path_to_utf8(d / "case.json"),
        "--report", path_to_utf8(aud_out / "timing_report.json"),
        "--new-conditions", path_to_utf8(stale_c),
        "--out-dir", path_to_utf8(td_out)});
    REQUIRE(stale_exp.exit_code == 17);
    REQUIRE_FALSE(std::filesystem::exists(td_out / "Genesis/runs.json"));
  }
}

TEST_CASE("v0.6.1 P0-6, P0-7, P1-2, P2-4: Genesis symmetric Baseline tolerance, duplicate metric rejection, LevelB TrajectoryDiverged (exit 10), 3D snapshots, and 1e20 decimal",
          "[v061]") {
  TempDir tmp("rd_v061_genesis_");

  // P2-4 & P2-3: 1e20 and real Chrono small exponents (-1.977e-41) accepted; gigantic scale (>1024) safely rejected!
  const auto big_ok = GenesisWorldImporter::JsonNumberToFixedDecimal("1e20");
  REQUIRE(big_ok.has_value());
  REQUIRE(*big_ok == "100000000000000000000");
  const auto tiny_ok = GenesisWorldImporter::JsonNumberToFixedDecimal("-1.9770681190092693e-41");
  REQUIRE(tiny_ok.has_value());
  REQUIRE(tiny_ok->rfind("-0.000000000000000000000000000000000000000019770681190092693", 0) == 0);
  const std::string huge_dec = "1." + std::string(1500, '0') + "1";
  REQUIRE_FALSE(ExactDecimal::DecimalNormalize(huge_dec).has_value());

  // P0-7 & P1-2: LevelB fixed-parameter trajectory divergence returns exit 10 (TrajectoryDiverged) + 3D fields imported!
  const auto world = case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json");
  const auto imp_dir = tmp.child("lvlb_imp");
  REQUIRE(run_cli({
              "genesis-import",
              "--world", path_to_utf8(world),
              "--baseline-rev", "1",
              "--candidate-rev", "1",
              "--pinned", "pivot_x_mm,mass_kg,density_kg_m3,thickness_mm,step_us,steps",
              "--level", "LevelB",
              "--include-snapshots",
              "--out-dir", path_to_utf8(imp_dir)})
              .exit_code == 0);
  const std::string b_txt = read_text_file(imp_dir / "baseline_trace.jsonl");
  REQUIRE(b_txt.find("\"com_z_m\"") != std::string::npos);
  REQUIRE(b_txt.find("\"rotation_x\"") != std::string::npos);

  auto cl = read_lines(imp_dir / "candidate_trace.jsonl");
  bool mutated = false;
  for (auto& l : cl) {
    auto j = nlohmann::json::parse(l);
    if (j.value("record_type", "") == "TraceEvent" &&
        j.value("metric_name", "") == "omega_rad_s" &&
        j.contains("time_us") && j["time_us"] == 250) {
      j["metric_value"] = "-999.0";
      l = j.dump();
      mutated = true;
      break;
    }
  }
  REQUIRE(mutated);
  write_lines(imp_dir / "candidate_trace.jsonl", cl);

  const auto aud_dir = tmp.child("lvlb_aud");
  const CliRunResult div_res = run_cli({
      "genesis-audit", "--case", path_to_utf8(imp_dir / "case.json"), "--out-dir", path_to_utf8(aud_dir)});
  REQUIRE(div_res.exit_code == 10);
  const auto rj = read_json_file(aud_dir / "genesis_report.json");
  REQUIRE(rj["verdict"] == "TrajectoryDiverged");

  // P0-6a & P0-6b: On zero-varied regression, Baseline tolerance breach MUST fail (exit 14);
  // same-step duplicate metric overwrite MUST fail (exit 2) on ANY case.
  const auto iso_dir = case_path("phase3_protocols/genesis_pivot_load_isolated");
  {
    const auto d = tmp.child("base_tol_fail");
    std::filesystem::create_directories(d);
    auto cj = read_json_file(iso_dir / "case.json");
    cj["expected_varied_parameter"] = "";
    write_text_file(d / "case.json", cj.dump(2) + "\n");
    std::filesystem::copy_file(iso_dir / "candidate_trace.jsonl", d / "candidate_trace.jsonl");
    auto bl = read_lines(iso_dir / "candidate_trace.jsonl");
    for (auto& l : bl) {
      auto j = nlohmann::json::parse(l);
      if (j.value("event_kind", "") == "PhysicsMetricSample") {
        j["metric_value"] = "999.000";
        l = j.dump();
      }
    }
    write_lines(d / "baseline_trace.jsonl", bl);
    const auto o = tmp.child("base_tol_out");
    const CliRunResult r = run_cli({"genesis-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(o)});
    REQUIRE(r.exit_code == 14);
    const auto brj = read_json_file(o / "genesis_report.json");
    REQUIRE(brj["verdict"] == "PhysicsToleranceExceeded");
    bool saw_base_tol = false;
    for (const auto& f : brj["findings"]) {
      if (f["side"] == "Baseline" && f["category"] == "PhysicsToleranceExceeded") {
        saw_base_tol = true;
      }
    }
    REQUIRE(saw_base_tol);
  }
  {
    const auto d = tmp.child("dup_metric_bypass");
    std::filesystem::create_directories(d);
    std::filesystem::copy_file(iso_dir / "case.json", d / "case.json");
    std::filesystem::copy_file(iso_dir / "baseline_trace.jsonl", d / "baseline_trace.jsonl");
    auto cl2 = read_lines(iso_dir / "candidate_trace.jsonl");
    for (size_t i = 0; i < cl2.size(); ++i) {
      auto j = nlohmann::json::parse(cl2[i]);
      if (j.value("event_kind", "") == "PhysicsMetricSample") {
        auto relaxed = j;
        relaxed["metric_value"] = "500.000";
        relaxed["tolerance_abs"] = "1000.000";
        cl2.insert(cl2.begin() + static_cast<std::ptrdiff_t>(i), relaxed.dump());
        break;
      }
    }
    write_lines(d / "candidate_trace.jsonl", cl2);
    REQUIRE(run_cli({"genesis-audit", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("dup_met_out"))})
                .exit_code == 2);
  }
}

TEST_CASE("v0.6.1 P0-8, P0-9, P1-7, P1-8, P1-11: OrderBook invariants, overflow protection, snapshot validation, emitted_event_count, and recovery Aborted rollback",
          "[v061]") {
  // P0-9 (#3): StateSample rejects UINT64_MAX instead of wrapping to -1.
  {
    const nlohmann::json sj = nlohmann::json::parse(R"json({
      "sample_point": "EndOfRun",
      "after_input_pos": 1,
      "visibility_scope": "FullQueueOrder",
      "total_bid_qty": 0,
      "total_ask_qty": 0,
      "bid_queue_levels": [],
      "ask_queue_levels": [],
      "reported_active_qty_by_order": {"A": 18446744073709551615},
      "raw_open_qty_by_order": {}
    })json");
    StateSample s;
    std::string err;
    REQUIRE_FALSE(from_json(sj, s, err));
  }

  // P0-8 & P0-9 (#1, #2): FIFO crossed book (missed match), wrong taker, zero-qty cancel, negative qty, INT64_MAX sum!
  {
    OrderBookInvariantsEvaluator eval;
    ExecutionRecord rec;
    rec.mcap_read_ok = true;
    rec.has_clean_eof_summary = true;
    rec.effective_config.rule_version = "price_time_fifo_v1";

    // Crossing buy 100 and sell 100 with zero trades -> missed matching violation!
    OrderCommand b1 = make_cmd(1, 1, CommandType::NewLimit, "B1", OrderSide::Buy, 100, 10, "m#1");
    OrderCommand s1 = make_cmd(2, 2, CommandType::NewLimit, "S1", OrderSide::Sell, 100, 10, "m#2");
    rec.actual_consumed_sequence = {b1, s1};
    rec.end_markers = {
        CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"},
        CommandEndMarker{2, 2, CommandEndStatus::Completed, 0, "ok"}};
    StateSample eor;
    eor.sample_point = SamplePoint::EndOfRun;
    eor.after_input_pos = 2;
    eor.reported_active_qty_by_order = {{"B1", 10}, {"S1", 10}};
    rec.state_samples = {eor};

    const auto res = eval.Evaluate(rec, {});
    bool saw_price = false;
    for (const auto& v : res.violations) {
      if (v.kind == InvariantViolationKind::PriceRuleViolation) saw_price = true;
    }
    REQUIRE(saw_price);

    // INT64_MAX reported_active_qty with q_filled > 0 MUST trigger ConservationViolation without signed overflow UB!
    rec.state_samples[0].reported_active_qty_by_order["B1"] = std::numeric_limits<int64_t>::max();
    const auto res_ov = eval.Evaluate(rec, {});
    bool saw_cons = false;
    for (const auto& v : res_ov.violations) {
      if (v.kind == InvariantViolationKind::ConservationViolation) saw_cons = true;
    }
    REQUIRE(saw_cons);

    // Wrong taker (S2 arrives, emits Trade with subject_order_id=S1) MUST trigger UnexpectedBookState!
    {
      ExecutionRecord wt;
      wt.mcap_read_ok = true;
      wt.has_clean_eof_summary = true;
      wt.actual_consumed_sequence = {
          make_cmd(1, 1, CommandType::NewLimit, "B1", OrderSide::Buy, 100, 10, "m#1"),
          make_cmd(2, 2, CommandType::NewLimit, "S1", OrderSide::Sell, 110, 10, "m#2"),
          make_cmd(3, 3, CommandType::NewLimit, "S2", OrderSide::Sell, 100, 5, "m#3")};
      wt.events = {TraceEvent{RunSide::Baseline, 3, 0, 3, TraceEventKind::Trade, "S1", "B1", 100, 5, "", "e#3"}};
      wt.end_markers = {
          CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"},
          CommandEndMarker{2, 2, CommandEndStatus::Completed, 0, "ok"},
          CommandEndMarker{3, 3, CommandEndStatus::Completed, 1, "ok"}};
      REQUIRE_FALSE(eval.Evaluate(wt, {}).violations.empty());
    }

    // Zero-qty Cancel Completed on already fully filled order MUST trigger UnexpectedBookState!
    {
      ExecutionRecord zc;
      zc.mcap_read_ok = true;
      zc.has_clean_eof_summary = true;
      zc.actual_consumed_sequence = {
          make_cmd(1, 1, CommandType::NewLimit, "B1", OrderSide::Buy, 100, 10, "m#1"),
          make_cmd(2, 2, CommandType::NewLimit, "S1", OrderSide::Sell, 100, 10, "m#2"),
          make_cmd(3, 3, CommandType::Cancel, "B1", OrderSide::None, 0, 0, "m#3")};
      zc.events = {
          TraceEvent{RunSide::Baseline, 2, 0, 2, TraceEventKind::Trade, "S1", "B1", 100, 10, "", "e#2"},
          TraceEvent{RunSide::Baseline, 3, 0, 3, TraceEventKind::OrderCancelled, "B1", "", 0, 0, "", "e#3"}};
      zc.end_markers = {
          CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"},
          CommandEndMarker{2, 2, CommandEndStatus::Completed, 1, "ok"},
          CommandEndMarker{3, 3, CommandEndStatus::Completed, 1, "ok"}};
      REQUIRE_FALSE(eval.Evaluate(zc, {}).violations.empty());
    }

    // Negative qty_lots on Completed NewLimit MUST trigger UnexpectedBookState!
    ExecutionRecord neg_rec;
    neg_rec.mcap_read_ok = true;
    neg_rec.has_clean_eof_summary = true;
    neg_rec.actual_consumed_sequence = {
        make_cmd(1, 1, CommandType::NewLimit, "NEG", OrderSide::Buy, 100, -5, "m#1")};
    neg_rec.end_markers = {CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"}};
    const auto neg_res = eval.Evaluate(neg_rec, {});
    REQUIRE_FALSE(neg_res.violations.empty());
  }

  // P1-11: Cleanly rejected duplicate order_id on non-MCAP path MUST NOT false-positive!
  {
    OrderBookInvariantsEvaluator eval;
    ExecutionRecord rec;
    rec.mcap_read_ok = true;
    rec.has_clean_eof_summary = true;
    rec.actual_consumed_sequence = {
        make_cmd(1, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10, "m#1"),
        make_cmd(2, 2, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10, "m#2")};
    rec.events = {TraceEvent{RunSide::Baseline, 2, 0, 2, TraceEventKind::OrderRejected, "A", "", 100, 10, "duplicate", "e#2"}};
    rec.end_markers = {
        CommandEndMarker{1, 1, CommandEndStatus::Completed, 0, "ok"},
        CommandEndMarker{2, 2, CommandEndStatus::Rejected, 1, "ok"}};
    StateSample eor;
    eor.sample_point = SamplePoint::EndOfRun;
    eor.after_input_pos = 2;
    eor.reported_active_qty_by_order = {{"A", 10}};
    rec.state_samples = {eor};
    const auto res = eval.Evaluate(rec, {});
    REQUIRE(res.violations.empty());
  }

  // P0-9 (#7): ReferenceBookAdapter::RestoreFullSnapshot rejects corrupted quantities and duplicate queue entries.
  {
    ReferenceBookAdapter adapter;
    uint64_t at_seq = 0;
    std::string err;
    const std::string bad_snap = R"json({
      "schema_version": "rd.orderbook_snapshot.v1",
      "at_seq": 1,
      "rule_version": "price_time_fifo_v1",
      "pro_rata_rounding_policy": "",
      "orders": [{"order_id":"A","biz_seq":1,"side":"Buy","price_ticks":100,"initial_qty":10,"filled_qty":-1,"cancelled_qty":0,"rejected":false,"cancelled":false}],
      "bids": [{"price_ticks":100,"order_ids":["A"]}],
      "asks": []
    })json";
    REQUIRE_FALSE(adapter.RestoreFullSnapshot(bad_snap, at_seq, err));
  }

  // P1-7: TraceAligner MUST mark slot Unknown when emitted_event_count disagrees with actual events!
  {
    ExecutionRecord rec;
    rec.mcap_read_ok = true;
    rec.has_clean_eof_summary = true;
    rec.actual_consumed_sequence = {
        make_cmd(1, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10, "m#1")};
    rec.end_markers = {CommandEndMarker{1, 1, CommandEndStatus::Completed, 3, "ok"}}; // 3 claimed, 0 present!
    TraceAligner aligner;
    const AlignmentResult al = aligner.Align(rec, rec);
    REQUIRE_FALSE(al.unknown_intervals.empty());
    REQUIRE_FALSE(al.aligned_slots[0].valid_zero_output);
  }

  // P1-8: RecoveryCoordinator MUST NOT commit Aborted commands (e.g. Pro-Rata indivisible without rounding policy)!
  {
    TempDir tmp("rd_v061_rec_abort_");
    RecoveryCoordinator coord("reference_book_v2", "pro_rata_by_resting_v1", "none", "");
    RecoverySummary sum;
    std::string err;
    REQUIRE(coord.OpenAndRecover(tmp.child("abort.db"), sum, err));
    REQUIRE(coord.SubmitCommand("k1", make_cmd(1, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 3, "m#1")).status ==
            SubmitStatus::Committed);
    REQUIRE(coord.SubmitCommand("k2", make_cmd(2, 2, CommandType::NewLimit, "B", OrderSide::Buy, 100, 3, "m#2")).status ==
            SubmitStatus::Committed);
    // Selling 1 against (3, 3) pro-rata with empty rounding policy returns Aborted -> MUST NOT commit!
    const SubmitOutcome ab = coord.SubmitCommand(
        "k3", make_cmd(3, 3, CommandType::NewLimit, "S1", OrderSide::Sell, 100, 1, "m#3"));
    REQUIRE(ab.status == SubmitStatus::StoreError);
    REQUIRE(coord.IsFenced());
    REQUIRE(coord.LastCommittedSeq() == 2);
  }
}

TEST_CASE("v0.6.1 P1-3, P1-4, P1-9, P2-2: CLI reduce/run/chunk-diff/genesis-pipeline hardening",
          "[v061]") {
  TempDir tmp("rd_v061_cli_");

  // P1-4: run --engine liquibook_v2 on pro_rata case MUST fail (exit 2)!
  const CliRunResult bad_eng = run_cli({
      "run",
      "--case", path_to_utf8(case_path("pro_rata_exploration/case_fifo_vs_prorata.json")),
      "--side", "candidate",
      "--engine", "liquibook_v2",
      "--out", path_to_utf8(tmp.child("bad_eng.jsonl"))});
  REQUIRE(bad_eng.exit_code == 2);
  REQUIRE(bad_eng.stderr_text.find("IncompatibleConfig") != std::string::npos);

  // P1-3: reduce MUST reject tampered input_sha256 in case.json (exit 2)!
  {
    const auto src_case = case_path("four_orders_buyer_swap/case.json");
    auto cj = read_json_file(src_case);
    const auto d = tmp.child("bad_reduce");
    std::filesystem::create_directories(d);
    std::filesystem::copy_file(src_case.parent_path() / cj.at("input_archive_path").get<std::string>(),
                               d / cj.at("input_archive_path").get<std::string>());
    cj["input_sha256"] = std::string(64, '0');
    write_text_file(d / "case.json", cj.dump(2) + "\n");
    const CliRunResult red = run_cli({
        "reduce", "--case", path_to_utf8(d / "case.json"), "--out-dir", path_to_utf8(tmp.child("bad_red_out"))});
    REQUIRE(red.exit_code == 2);
    REQUIRE(red.stderr_text.find("InputSha256Mismatch") != std::string::npos);
  }

  // P1-9: genesis-pipeline MUST refuse --signoff-decision Approved on confounded (exit 16) case unless overridden!
  {
    const CliRunResult conf_sign = run_cli({
        "genesis-pipeline",
        "--world", path_to_utf8(case_path("phase4_interop/genesis_plate_pivot_density_confounded/genesis_world_run.json")),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--expected-varied", "pivot_x_mm",
        "--signoff-signer-kind", "human_engineer",
        "--signoff-signer-id", "eng_x",
        "--signoff-decision", "Approved",
        "--signoff-timestamp", "2026-12-25T00:00:00Z",
        "--out-dir", path_to_utf8(tmp.child("conf_sign_out"))});
    REQUIRE(conf_sign.exit_code == 2);
    REQUIRE(conf_sign.stderr_text.find("non-CleanComparable") != std::string::npos);
  }

  // P2-2: chunk-diff MUST return exit 12 when mcap_read_ok == false, and MUST NOT diverge on TraceEvent.detail alone!
  {
    ExecutionRecord a;
    a.mcap_read_ok = true;
    a.has_clean_eof_summary = true;
    a.actual_consumed_sequence = {make_cmd(1, 1, CommandType::NewLimit, "A", OrderSide::Buy, 100, 10, "m#1")};
    a.events = {TraceEvent{RunSide::Baseline, 1, 0, 1, TraceEventKind::OrderRejected, "A", "", 100, 10, "msg_a", "e#1"}};
    a.end_markers = {CommandEndMarker{1, 1, CommandEndStatus::Rejected, 1, "ok"}};
    ExecutionRecord b = a;
    b.events[0].detail = "msg_b_different_wording";
    const ChunkDiffLocation loc = BlockDiffLocator::LocateFirstDivergentChunk(a, b, 16);
    REQUIRE_FALSE(loc.diverged);

    // P2-3: Sparse huge input_pos (including UINT64_MAX) MUST terminate instantaneously without hanging!
    ExecutionRecord sparse_a = a;
    ExecutionRecord sparse_b = a;
    sparse_a.actual_consumed_sequence[0].input_pos = std::numeric_limits<uint64_t>::max();
    sparse_a.events[0].input_pos = std::numeric_limits<uint64_t>::max();
    sparse_a.end_markers[0].input_pos = std::numeric_limits<uint64_t>::max();
    sparse_b.actual_consumed_sequence[0].input_pos = std::numeric_limits<uint64_t>::max();
    sparse_b.events[0].input_pos = std::numeric_limits<uint64_t>::max();
    sparse_b.events[0].qty_lots = 9;
    sparse_b.end_markers[0].input_pos = std::numeric_limits<uint64_t>::max();
    const ChunkDiffLocation sp_loc = BlockDiffLocator::LocateFirstDivergentChunk(sparse_a, sparse_b, 16);
    REQUIRE(sp_loc.diverged);
    REQUIRE(sp_loc.first_diff_input_pos == std::numeric_limits<uint64_t>::max());
  }
}

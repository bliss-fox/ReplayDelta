#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace replaydelta::core;
using namespace replaydelta::tests;

TEST_CASE("SHA-256 matches FIPS 180-4 vectors and binary file reads", "[sha256]") {
  CHECK(sha256_hex(std::string_view("")) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex(std::string_view("abc")) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(sha256_hex(std::string_view(
            "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  const std::string one_million_a(1000000, 'a');
  CHECK(sha256_hex(one_million_a) ==
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

  const std::array<uint8_t, 3> abc_bytes{'a', 'b', 'c'};
  CHECK(sha256_hex(std::span<const uint8_t>(abc_bytes)) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  TempDir tmp;
  const auto crlf_file = tmp.child("crlf.bin");
  write_text_file(crlf_file, "abc\r\n");
  std::string err;
  const auto crlf_hash = sha256_file_hex(crlf_file, err);
  REQUIRE(crlf_hash.has_value());
  CHECK(*crlf_hash == sha256_hex(std::string_view("abc\r\n")));
  CHECK(*crlf_hash != sha256_hex(std::string_view("abc\n")));

  const auto missing_hash = sha256_file_hex(tmp.child("does_not_exist.bin"), err);
  CHECK_FALSE(missing_hash.has_value());
  CHECK_FALSE(err.empty());
}

TEST_CASE("Case archive files match pinned SHA-256 digests", "[sha256]") {
  std::string err;
  const auto cross_hash = sha256_file_hex(case_path("four_orders_reordered/cross.mcap"), err);
  REQUIRE(cross_hash.has_value());
  CHECK(*cross_hash == "a908055fb47a615166816c48e720aa96778039e18e8f7e2b85a751684ad62a1b");

  const auto orders_hash = sha256_file_hex(case_path("four_orders_repeat_trunc/orders_4.mcap"), err);
  REQUIRE(orders_hash.has_value());
  CHECK(*orders_hash == "7b79d0239269d70d062714185d7d08d2abf74119df947bafcbfe18aa9bc1a9e4");

  const auto noindex_hash =
      sha256_file_hex(case_path("four_orders_repeat_trunc/noindex_orders.mcap"), err);
  REQUIRE(noindex_hash.has_value());
  CHECK(*noindex_hash == "76fc82ff1c62f1980a8eedb65a140d1910f1297d569cc321f64efcbe7486138a");

  const auto cancel_hash = sha256_file_hex(case_path("partial_cancel_both_wrong/cancel_4.mcap"), err);
  REQUIRE(cancel_hash.has_value());
  CHECK(*cancel_hash == "d6f6d6c7312385ebdf09a437a1160522612700443d3b6d662780f5ad85c7d167");
}

TEST_CASE("CaseManifest loading validates schema, SHA-256, and Phase 1 boundaries", "[sha256]") {
  CaseManifest manifest;
  std::string err;
  REQUIRE(load_case_manifest(case_path("four_orders_reordered/case.json"), manifest, err));
  CHECK(manifest.schema_version == "rd.case.v1");
  CHECK(manifest.case_id == "four_orders_reordered");
  CHECK(is_valid_sha256_hex(manifest.case_sha256));
  CHECK(std::filesystem::exists(manifest.resolved_input_path));

  const nlohmann::json valid_json = to_json(manifest);
  TempDir tmp;

  struct InvalidMutation {
    std::string name;
    nlohmann::json mutated;
  };

  auto mutate = [&](auto fn) {
    nlohmann::json j = valid_json;
    fn(j);
    return j;
  };

  const std::vector<InvalidMutation> cases = {
      {"bad schema_version", mutate([](nlohmann::json& j) { j["schema_version"] = "rd.case.v0"; })},
      {"SnapshotRef rejected", mutate([](nlohmann::json& j) { j["initial_state_kind"] = "SnapshotRef"; })},
      {"uppercase input_sha256",
       mutate([](nlohmann::json& j) {
         j["input_sha256"] = "A908055FB47A615166816C48E720AA96778039E18E8F7E2B85A751684AD62A1B";
       })},
      {"short input_sha256", mutate([](nlohmann::json& j) { j["input_sha256"] = "deadbeef"; })},
      {"empty input_channel", mutate([](nlohmann::json& j) { j["input_channel"] = ""; })},
      {"unsupported engine_id",
       mutate([](nlohmann::json& j) { j["candidate_spec"]["engine_id"] = "unknown_engine"; })},
      {"unsupported fault_profile",
       mutate([](nlohmann::json& j) { j["candidate_spec"]["fault_profile"] = "unknown-fault"; })},
      {"missing baseline_spec", mutate([](nlohmann::json& j) { j.erase("baseline_spec"); })},
  };

  for (const auto& tc : cases) {
    DYNAMIC_SECTION("Rejects: " << tc.name) {
      CaseManifest bad;
      std::string parse_err;
      CHECK_FALSE(parse_case_manifest_json(tc.mutated, tmp.path(), bad, parse_err));
      CHECK_FALSE(parse_err.empty());
    }
  }
}

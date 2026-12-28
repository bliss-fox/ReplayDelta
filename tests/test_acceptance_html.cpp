#include <catch_amalgamated.hpp>

#include "replaydelta/acceptance/verify.hpp"

#include <string>

namespace {
using Json = nlohmann::json;
using replaydelta::acceptance::RenderHtml;

Json sample() {
  return Json::parse(R"({
    "schema_version":"rd.acceptance.v1","tool_version":"1","git_commit":"test",
    "verdict":"UNKNOWN","exit_code":12,"bundle":false,
    "plan":{"id":"release","revision":"2026.1","profile":"generic","sha256":"plan-digest"},
    "baseline":null,"candidate":{"run_id":"test","sha256":"digest","status":"UNKNOWN",
      "issues":["Incomplete batch"]},
    "cases":[{"id":"检查一","relation":"CANDIDATE_ONLY","disposition":"NEED_EVIDENCE",
              "baseline":null,"candidate":{"status":"UNKNOWN","issues":[],
                "checks":[{"id":"delivered","status":"UNKNOWN","reason":"Missing observation"}]}}]
  })");
}

Json embedded(const std::string& html) {
  const std::string start = R"(<script id="rd-data" type="application/json">)";
  const auto tag = html.find(start);
  REQUIRE(tag != std::string::npos);
  const auto from = tag + start.size();
  const auto end = html.find("</script>", from);
  REQUIRE(end != std::string::npos);
  const auto payload = html.substr(from, end - from);
  CHECK(payload.find_first_of("<>&") == std::string::npos);
  return Json::parse(payload);
}
} // namespace

TEST_CASE("Acceptance report can be opened offline with one side and no raw evidence", "[acceptance]") {
  const auto report = sample();
  const auto html = RenderHtml(report);
  CHECK(embedded(html) == report);
  CHECK(html.find("https://") == std::string::npos);
  CHECK(html.find("http://") == std::string::npos);
  CHECK(html.find("default-src 'none'") != std::string::npos);
  CHECK(html.find("innerHTML") == std::string::npos);
  CHECK(html.find("id=\"search\"") != std::string::npos);
  CHECK(html.find("id=\"disposition\"") != std::string::npos);
}

TEST_CASE("Acceptance report limits shared fields and safely renders both sides", "[acceptance]") {
  auto report = sample();
  const std::string payload = "</script><script>bad()</script> & \xE2\x80\xA8\xE2\x80\xA9";
  report["plan"]["id"] = payload;
  report["baseline"] = Json{{"run_id", "old"}, {"sha256", "old-digest"},
                            {"status", "FAIL"}, {"issues", Json::array({payload})}};
  auto& row = report["cases"][0];
  row["relation"] = "UNRESOLVED";
  row["baseline"] = Json{{"status", "FAIL"}, {"issues", Json::array()}, {"checks", Json::array()}};
  row["candidate"]["checks"][0]["reason"] = payload;
  const auto expected = report;
  report["plan"]["cases"] = "hidden-fixture";
  report["baseline"]["private_path"] = "hidden-fixture";
  row["input"] = "hidden-fixture";
  row["candidate"]["observed"] = "hidden-fixture";
  row["candidate"]["checks"][0]["raw"] = "hidden-fixture";
  const auto html = RenderHtml(report);
  CHECK(embedded(html) == expected);
  CHECK(html.find("</script><script>bad") == std::string::npos);
  CHECK(html.find("hidden-fixture") == std::string::npos);
  CHECK(html.find("\xE2\x80\xA8") == std::string::npos);
  CHECK(html.find("\xE2\x80\xA9") == std::string::npos);
}

#include <catch_amalgamated.hpp>

#include "replaydelta/acceptance/verify.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
using Json = nlohmann::json;
using replaydelta::acceptance::RenderHtml;
using replaydelta::acceptance::Verify;

struct DecisionFixture {
  Json receipt = {{"revision","private-version"}, {"recipient","private-destination"},
                  {"content_sha256",std::string(64,'a')}};
  Json plan = {{"schema_version","rd.plan.v1"},{"id","review"},{"revision","1"},
               {"profile","approval"},{"cases",Json::array()}};
  Json run = {{"schema_version","rd.evidence.v1"},{"plan_id","review"},{"revision","1"},
              {"run_id","candidate"},{"complete",true},{"cases",Json::array()}};

  DecisionFixture() {
    for (const auto* key : {"approve","reject"}) {
      const bool accept = std::string(key) == "approve";
      Json input = {{"checkpoint","private-checkpoint"},{"decision",key},{"receipt",receipt},
                    {"business_id","private-field"}};
      Json observation = {{"status",accept ? "done" : "declined"},
                          {"effects",accept ? Json::array({receipt}) : Json::array()}};
      plan["cases"].push_back({{"id",key},{"input",input},{"business_id","CRM-90"}});
      run["cases"].push_back({{"id",key},{"input",input},{"observed",observation}});
    }
  }

  Json report(Json old = nullptr) {
    run["plan_sha256"] = replaydelta::core::sha256_hex(plan.dump());
    if (old.is_null()) return Verify(plan.dump(),run.dump());
    old["plan_sha256"] = run.at("plan_sha256");
    old["run_id"] = "before";
    return Verify(plan.dump(),run.dump(),old.dump());
  }
};

bool has_reason(const Json& route, const std::string& code) {
  const auto& reasons = route.at("reasons");
  return std::find(reasons.begin(),reasons.end(),code) != reasons.end();
}
} // namespace

TEST_CASE_METHOD(DecisionFixture, "Disputed deliveries must be reconciled even on a regression",
                 "[acceptance]") {
  const auto old = run;
  auto& approve = run["cases"][0]["observed"]["effects"];
  approve.push_back(receipt);
  run["cases"][1]["observed"]["effects"].push_back(receipt);
  const auto result = report(old);
  const auto& route = result.at("routes")[0];
  CHECK(route.at("business_id") == "CRM-90");
  CHECK(route.at("next_step") == "RECONCILE");
  CHECK(route.at("disposition") == "KEEP_BASELINE");
  CHECK(has_reason(route, "EXTRA_ACTIONS"));
  CHECK(has_reason(route, "ACTION_AFTER_REJECTION"));
  CHECK(route.at("branches")[0].at("expected_effects") == 1);
  CHECK(route.at("branches")[0].at("observed_effects") == 2);
  CHECK(route.at("branches")[0].at("baseline_effects") == 1);
  CHECK(route.at("branches")[1].at("expected_effects") == 0);
  CHECK(route.at("branches")[1].at("observed_effects") == 1);
  const auto& summary = result.at("triage");
  CHECK(summary.at("total") == 1);
  CHECK(summary.at("review_required") == 1);
  CHECK(summary.at("by_next_step").at("RECONCILE") == 1);
  CHECK(summary.at("by_relation").at("REGRESSION") == 2);
  CHECK(summary.at("by_reason").at("EXTRA_ACTIONS") == 1);
  const auto html = RenderHtml(result);
  CHECK(html.find("CRM-90") != std::string::npos);
  CHECK(html.find("private-") == std::string::npos);
  CHECK(result.dump().find("private-") == std::string::npos);
}

TEST_CASE_METHOD(DecisionFixture, "Unknown delivery counts are distinct from zero and double writes",
                 "[acceptance]") {
  auto& obs = run["cases"][0]["observed"];
  SECTION("no observation") {
    obs.erase("effects");
    const auto row = report().at("routes")[0];
    CHECK(row.at("branches")[0].at("observed_effects").is_null());
    CHECK(row.at("next_step") == "COLLECT_EVIDENCE");
    CHECK(has_reason(row,"UNOBSERVED"));
  }
  SECTION("missing approved action") {
    obs["effects"].clear();
    const auto row = report().at("routes")[0];
    CHECK(row.at("branches")[0].at("observed_effects") == 0);
    CHECK(has_reason(row,"MISSING_ACTION"));
    CHECK(row.at("next_step") == "RECONCILE");
  }
  SECTION("incomplete run with actual duplicate") {
    run["complete"] = false;
    obs["effects"].push_back(receipt);
    const auto r = report();
    CHECK(r.at("verdict") == "UNKNOWN");
    CHECK(r.at("routes")[0].at("next_step") == "RECONCILE");
    CHECK(r.at("routes")[0].at("disposition") == "NEED_EVIDENCE");
  }
  SECTION("only one decision") {
    plan["cases"].erase(1);
    run["cases"].erase(1);
    const auto r = report();
    CHECK(r.at("verdict") == "PASS");
    CHECK(r.at("triage").at("review_required") == 1);
    CHECK(has_reason(r.at("routes")[0],"MISSING_BRANCH"));
  }
  SECTION("wrong recipient on both builds") {
    obs["effects"][0]["recipient"] = "private-wrong-destination";
    const auto r = report(run);
    CHECK(r.at("routes")[0].at("disposition") == "HOLD");
    CHECK(has_reason(r.at("routes")[0],"WRONG_RECIPIENT"));
    CHECK(r.dump().find("private-") == std::string::npos);
  }
}

TEST_CASE_METHOD(DecisionFixture, "Business labels are public only when explicitly enabled and unambiguous",
                 "[acceptance]") {
  SECTION("private inputs never become public labels") {
    for (auto& spec : plan["cases"]) spec.erase("business_id");
    const auto r = report();
    CHECK_FALSE(r.at("routes")[0].contains("business_id"));
    CHECK(r.at("triage").at("review_required") == 0);
    CHECK(r.at("routes")[0].at("next_step") == "REVIEW_SCOPE");
    CHECK(RenderHtml(r).find("private-") == std::string::npos);
  }
  SECTION("malformed alias") {
    for (const std::string& name : {std::string{},std::string("x/y"),std::string(" sales "),
                                    std::string(65,'x'),std::string("<a>")}) {
      for (auto& spec : plan["cases"]) spec["business_id"] = name;
      CHECK_THROWS_AS(report(),std::invalid_argument);
    }
  }
  SECTION("one branch without alias") {
    plan["cases"][1].erase("business_id");
    CHECK_THROWS_AS(report(),std::invalid_argument);
  }
  SECTION("same public id for two checkpoints") {
    plan["cases"][1]["input"]["checkpoint"] = "another";
    CHECK_THROWS_AS(report(),std::invalid_argument);
  }
}

TEST_CASE_METHOD(DecisionFixture, "Generic routes identify divergences without exposing object keys or values",
                 "[acceptance]") {
  plan["profile"] = "generic";
  plan["cases"][1]["business_id"] = "CRM-91";
  const auto checks = Json::parse(R"([
    {"id":"choice","path":"/private-path","equals":[1,2,3]},
    {"id":"labels","path":"/fields","equals":{"a":true,"private-key":"private-expected"}},
    {"id":"limit","path":"/level","min":1,"max":2}])");
  for (auto& task : plan["cases"]) task["checks"] = checks;
  auto& first = run["cases"][0]["observed"];
  first = Json::parse(R"({"private-path":[1,2],"fields":{"a":true,"private-key":"private-actual"},"level":3})");
  auto& second = run["cases"][1]["observed"];
  second = first;
  second["level"] = 0;
  auto old = run;
  old["cases"][0]["observed"] = Json::parse(
      R"({"private-path":[1,2,3],"fields":{"a":true,"private-key":"private-expected"},"level":1})");
  const auto result = report(old);
  CHECK(result.at("triage").at("by_reason").at("UNMET_CHECK") == 2);
  CHECK(result.at("routes")[0].at("next_step") == "KEEP_AND_RETEST");
  CHECK(result.at("routes")[1].at("next_step") == "REPAIR_AND_RETEST");
  const auto& findings = result.at("cases")[0].at("candidate").at("checks");
  CHECK(findings[0].at("difference").at("first_index") == 2);
  CHECK(findings[0].at("difference").at("observed_size") == 2);
  CHECK(findings[0].at("difference").at("expected_size") == 3);
  CHECK(findings[1].at("difference").at("kind") == "OBJECT");
  CHECK(findings[1].at("difference").at("first_index") == 1);
  CHECK(findings[2].at("difference").at("kind") == "ABOVE_MAX");
  CHECK(result.at("cases")[1].at("candidate").at("checks")[2].at("difference").at("kind") == "BELOW_MIN");
  CHECK(result.dump().find("private-") == std::string::npos);
  CHECK(RenderHtml(result).find("private-") == std::string::npos);
  plan["cases"][1]["business_id"] = "CRM-90";
  CHECK_THROWS_AS(report(),std::invalid_argument);
}

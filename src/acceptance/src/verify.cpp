#include "replaydelta/acceptance/verify.hpp"

#include "adapters/approval/approval.hpp"
#include "checks.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace replaydelta::acceptance {
namespace {

Json Parse(std::string_view bytes, const char* schema) {
  auto doc = core::ParseUniqueJson(bytes);
  Require(doc.is_object() && doc.contains("schema_version") && doc.at("schema_version") == schema,
          std::string("Expected valid ") + schema + " JSON with unique keys");
  Require(doc.contains("cases") && doc.at("cases").is_array(), "Missing cases array");
  return doc;
}

// Only a deliberately published alias on the plan may appear in a route.
// In particular, never infer an identifier from input fields or observations.
std::string BusinessId(const Json& spec) {
  const auto id = Label(spec, "business_id");
  const auto alnum = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
  };
  Require(id.size() <= 64 && alnum(id.front()) && std::all_of(id.begin(), id.end(), [&](char c) {
    return alnum(c) || c == '-' || c == '_' || c == '.';
  }), "Expected public business_id matching [A-Za-z0-9][A-Za-z0-9_.-]{0,63}");
  return id;
}

struct Plan {
  Json data;
  std::string sha;
  bool approval_profile;
  std::set<std::string> ids;

  explicit Plan(std::string_view bytes)
      : data(Parse(bytes, "rd.plan.v1")), sha(core::sha256_hex(bytes)),
        approval_profile(Label(data, "profile") == "approval") {
    AllowOnly(data, {"schema_version","id","revision","profile","cases"}, "plan");
    Label(data, "id");
    Label(data, "revision");
    Require(approval_profile || data.at("profile") == "generic", "Unknown profile");
    Require(!data.at("cases").empty(), "Plan cannot be empty");
    std::set<std::string> references;
    for (const auto& spec : data.at("cases")) {
      Require(ids.insert(Label(spec, "id")).second, "Duplicate case in plan");
      Require(spec.contains("input") && spec.at("input").is_object(), "Case requires input object");
      if (spec.contains("business_id")) {
        const auto id = BusinessId(spec);
        if (!approval_profile) Require(references.insert(id).second, "Duplicate business_id in plan");
      }
      if (approval_profile) {
        AllowOnly(spec, {"id","input","business_id"}, "approval case");
        approval::ValidateInput(spec.at("input"));
      } else {
        AllowOnly(spec, {"id","input","checks","business_id"}, "generic case");
        Require(spec.contains("checks"), "Missing generic checks");
        ValidateChecks(spec.at("checks"));
      }
    }
  }
};

// The summary reflects eligibility. Findings remain in the evidence even if the
// entire side is held for a different requirement or a coverage gap.
void Merge(std::string& total, const std::string& value) {
  if (value == "CHANGED" || (value == "UNKNOWN" && total != "CHANGED") || total == "PASS") {
    total = value;
  }
}

struct Side {
  Json data;
  std::map<std::string, const Json*> rows;
  std::string sha;
  std::string binding = "PASS";
  std::string status = "PASS";
  std::vector<std::string> issues;
  std::map<std::string, size_t> counts;

  Side(std::string_view bytes, const Plan& plan, const Options& opts)
      : data(Parse(bytes, "rd.evidence.v1")), sha(core::sha256_hex(bytes)) {
    AllowOnly(data, {"schema_version","plan_id","revision","plan_sha256","run_id","complete","cases"},
              "evidence");
    Label(data, "run_id");
    if (!data.contains("complete") || data.at("complete") != true) {
      issues.emplace_back("Evidence stream not confirmed complete");
      status = "UNKNOWN";
    }
    if (opts.plan_sha256 && *opts.plan_sha256 != plan.sha) {
      binding = "CHANGED";
      issues.emplace_back("Plan differs from the receiver's pinned digest");
    }
    for (const char* key : {"plan_id","revision","plan_sha256"}) {
      const auto field = data.find(key);
      const std::string_view name = key;
      if (field == data.end() || !IsLabel(*field) ||
          (name == "plan_sha256" && !core::IsLowerHexSha256(field->get_ref<const std::string&>()))) {
        Merge(binding, "UNKNOWN");
        issues.push_back(std::string("Missing or invalid ") + key);
      } else if (name == "plan_sha256" ? *field != plan.sha :
                 *field != plan.data.at(name == "plan_id" ? "id" : "revision")) {
        Merge(binding, "CHANGED");
        issues.push_back(std::string("Different ") + key);
      }
    }
    Merge(status, binding);
    for (const auto& row : data.at("cases")) {
      AllowOnly(row, {"id","input","observed"}, "evidence case");
      const auto id = Label(row, "id");
      if (!plan.ids.contains(id)) {
        issues.push_back("Unexpected case: " + id);
        Merge(status, "UNKNOWN");
      }
      auto [it, fresh] = rows.emplace(id, &row);
      if (!fresh) it->second = nullptr;
    }
  }

  Side(const Side&) = delete;
  Side& operator=(const Side&) = delete;

  Json Evaluate(const Plan& plan, const Json& spec) {
    const auto id = Label(spec, "id");
    const auto it = rows.find(id);
    std::string state = binding;
    std::vector<std::string> problems;
    Checks checks;
    if (binding != "PASS") {
      problems.emplace_back("Cannot bind evidence to this plan");
    } else if (it == rows.end() || !it->second) {
      state = "UNKNOWN";
      problems.emplace_back(it == rows.end() ? "Missing case" : "Duplicate case id");
    } else {
      const auto& row = *it->second;
      const auto& input = spec.at("input");
      if (!row.contains("input") || !row.at("input").is_object()) {
        state = "UNKNOWN";
        problems.emplace_back("Missing input");
      } else if (!core::EqualExactJson(input, row.at("input"))) {
        state = "CHANGED";
        problems.emplace_back("Input differs from the original requirement");
      } else if (!row.contains("observed") || !row.at("observed").is_object()) {
        state = "UNKNOWN";
        problems.emplace_back("No observation");
      } else {
        const auto& observation = row.at("observed");
        checks = plan.approval_profile ? approval::Evaluate(input, observation)
                                      : EvaluateChecks(spec.at("checks"), observation);
        for (const auto& check : checks) Merge(state, check.at("status").get<std::string>());
      }
    }
    ++counts[state];
    Merge(status, state);
    return {{"status",state},{"issues",problems},{"checks",checks}};
  }

  Json Summary() const {
    return {{"run_id",data.at("run_id")},{"sha256",sha},{"status",status},
            {"counts",counts},{"issues",issues},{"received",data.at("cases").size()}};
  }
};

std::string Relation(const Json& baseline, const std::string& state) {
  if (baseline.is_null()) return "CANDIDATE_ONLY";
  const auto& before = baseline.at("status");
  if (before == "PASS" && state == "FAIL") return "REGRESSION";
  if (before == "FAIL" && state == "PASS") return "RECOVERED";
  if (before == "FAIL" && state == "FAIL") return "BOTH_FAIL";
  if (before == "PASS" && state == "PASS") return "BOTH_PASS";
  return "UNRESOLVED";
}

std::string Disposition(const std::string& state, bool no_receipt, const std::string& relation) {
  if (no_receipt || state == "CHANGED") return "RECONFIRM";
  if (state == "UNKNOWN") return "NEED_EVIDENCE";
  if (state == "PASS") return "ELIGIBLE";
  return relation == "REGRESSION" ? "KEEP_BASELINE" : "HOLD";
}

Json GenericRoutes(const Json& tasks, const Json& cases) {
  Json routes = Json::array();
  for (size_t i = 0; i < cases.size(); ++i) {
    const auto& result = cases.at(i);
    const auto& action = result.at("disposition");
    Json reasons = Json::array();
    if (action == "RECONFIRM") reasons.push_back("INPUT_CHANGED");
    if (action == "NEED_EVIDENCE") reasons.push_back("INCOMPLETE_EVIDENCE");
    for (const auto& check : result.at("candidate").at("checks")) {
      if (check.at("status") == "FAIL") {
        reasons.push_back("UNMET_CHECK");
        break;
      }
    }
    Json route = {{"cases", Json::array({result.at("id")})}, {"disposition", action},
                  {"reasons", std::move(reasons)}};
    if (tasks.at(i).contains("business_id")) route["business_id"] = tasks.at(i).at("business_id");
    routes.push_back(std::move(route));
  }
  return routes;
}

// A disposition concerns routing. A next step concerns work still needed
// before acting, even if the baseline could handle future requests.
const char* NextStep(const Json& route) {
  if (route.value("reconcile", false)) return "RECONCILE";
  const auto& action = route.at("disposition");
  if (action == "RECONFIRM") return "RECONFIRM";
  if (action == "NEED_EVIDENCE") return "COLLECT_EVIDENCE";
  if (action == "KEEP_BASELINE") return "KEEP_AND_RETEST";
  if (action == "HOLD") return "REPAIR_AND_RETEST";
  return "REVIEW_SCOPE";
}

Json Triage(Json& routes, const Json& cases) {
  std::map<std::string, size_t> dispositions, reasons, steps, relations;
  size_t review = 0;
  for (auto& route : routes) {
    const auto step = NextStep(route);
    route["next_step"] = step;
    ++steps[step];
    ++dispositions[route.at("disposition").get<std::string>()];
    if (route.at("disposition") != "ELIGIBLE") ++review;
    for (const auto& reason : route.at("reasons")) ++reasons[reason.get<std::string>()];
  }
  for (const auto& item : cases) ++relations[item.at("relation").get<std::string>()];
  return {{"total", routes.size()}, {"review_required", review}, {"by_disposition", dispositions},
          {"by_reason", reasons}, {"by_next_step", steps}, {"by_relation", relations}};
}

} // namespace

Json Verify(std::string_view plan, std::string_view candidate,
            std::optional<std::string_view> baseline, const Options& options) {
  Require(!options.plan_sha256 || core::IsLowerHexSha256(*options.plan_sha256),
          "Expected lowercase SHA-256 digest");
  const Plan spec(plan);
  Side after(candidate, spec, options);
  std::optional<Side> before;
  if (baseline) before.emplace(*baseline, spec, options);
  Json cases = Json::array();
  for (const auto& task : spec.data.at("cases")) {
    Json old = before ? before->Evaluate(spec, task) : Json(nullptr);
    Json next = after.Evaluate(spec, task);
    const auto state = next.at("status").get<std::string>();
    const bool no_receipt = spec.approval_profile && approval::NeedsReconfirmation(task.at("input"));
    auto relation = Relation(old, state);
    if (before && (!before->issues.empty() || !after.issues.empty())) relation = "UNRESOLVED";
    const auto action = after.issues.empty() ? Disposition(state, no_receipt, relation)
        : (after.binding == "CHANGED" ? "RECONFIRM" : "NEED_EVIDENCE");
    cases.push_back({{"id",task.at("id")},{"baseline",std::move(old)},{"candidate",std::move(next)},
                     {"relation",relation},{"disposition",action}});
  }
  const auto exit_code = after.status == "PASS" ? 0 : (after.status == "FAIL" ? 11 : 12);
  Json report = {{"schema_version","rd.acceptance.v1"},{"tool_version",REPLAYDELTA_VERSION},
          {"git_commit",REPLAYDELTA_GIT_COMMIT},{"verdict",after.status},{"exit_code",exit_code},
          {"plan",{{"id",spec.data.at("id")},{"revision",spec.data.at("revision")},
                   {"profile",spec.data.at("profile")},{"sha256",spec.sha},{"required",spec.ids.size()}}},
          {"pinned",options.plan_sha256.has_value()},{"bundle",options.bundle},
          {"baseline",before ? before->Summary() : Json(nullptr)},
          {"candidate",after.Summary()},{"cases",std::move(cases)}};
  const auto& tasks = spec.data.at("cases");
  report["routes"] = spec.approval_profile ? approval::Routes(tasks, report.at("cases"))
                                           : GenericRoutes(tasks, report.at("cases"));
  report["triage"] = Triage(report.at("routes"), report.at("cases"));
  return report;
}

} // namespace replaydelta::acceptance

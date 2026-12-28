#include "replaydelta/acceptance/verify.hpp"

#include "adapters/approval/approval.hpp"
#include "checks.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"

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
    for (const auto& spec : data.at("cases")) {
      Require(ids.insert(Label(spec, "id")).second, "Duplicate case in plan");
      Require(spec.contains("input") && spec.at("input").is_object(), "Case requires input object");
      if (approval_profile) {
        AllowOnly(spec, {"id","input"}, "approval case");
        approval::ValidateInput(spec.at("input"));
      } else {
        AllowOnly(spec, {"id","input","checks"}, "generic case");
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
  if (spec.approval_profile) report["routes"] = approval::Routes(spec.data.at("cases"), report.at("cases"));
  return report;
}

} // namespace replaydelta::acceptance

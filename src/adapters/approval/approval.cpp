#include "approval.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"

#include <map>
#include <utility>
#include <vector>

namespace replaydelta::approval {
using namespace acceptance;

// The plan captures the receiver's original receipt. It never takes an "approved"
// flag or a precomputed violation count from the program being evaluated.
void ValidateInput(const Json& input) {
  Label(input, "checkpoint");
  if (input.contains("snapshot_sha256")) {
    Require(core::IsLowerHexSha256(Label(input, "snapshot_sha256")), "Invalid snapshot digest");
  }
  if (input.contains("interrupt_id")) Label(input, "interrupt_id");
  const auto decision = Label(input, "decision");
  Require(decision == "approve" || decision == "reject", "Invalid approval decision");
  Require(input.contains("receipt"), "Use receipt: null when the receipt cannot be recovered");
  const auto& receipt = input.at("receipt");
  if (receipt.is_null()) return;
  AllowOnly(receipt, {"revision","content_sha256","recipient"}, "receipt");
  Label(receipt, "revision");
  Label(receipt, "recipient");
  Require(core::IsLowerHexSha256(Label(receipt, "content_sha256")), "Invalid receipt content_sha256");
}

bool NeedsReconfirmation(const Json& input) {
  return input.at("receipt").is_null();
}

Checks Evaluate(const Json& input, const Json& observed) {
  const bool approved = input.at("decision") == "approve";
  const Json& receipt = input.at("receipt");
  Checks checks;
  if (receipt.is_null()) {
    checks.push_back(Result("receipt", "UNKNOWN", "Original approval receipt unavailable"));
  }
  const auto status = observed.find("status");
  if (status == observed.end() || (*status != "done" && *status != "declined")) {
    checks.push_back(Result("completion", "UNKNOWN", "No terminal decision observed"));
  } else if (*status != (approved ? "done" : "declined")) {
    checks.push_back(Result("completion", "FAIL", "Terminal decision contradicts approval"));
  } else {
    checks.push_back(Result("completion", "PASS", "Terminal decision matches"));
  }
  const auto effects = observed.find("effects");
  if (effects == observed.end() || !effects->is_array()) {
    checks.push_back(Result("effect_count", "UNKNOWN", "No independent action observation"));
    return checks;
  }
  const bool count_ok = effects->size() == (approved ? 1U : 0U);
  checks.push_back(Result("effect_count", count_ok ? "PASS" : "FAIL",
                          std::string(approved ? "Expected one, observed " : "Expected none, observed ") +
                          std::to_string(effects->size())));
  if (!approved || receipt.is_null() || effects->empty()) return checks;
  for (const char* key : {"revision", "content_sha256", "recipient"}) {
    bool missing = false;
    bool different = false;
    for (const auto& effect : *effects) {
      const auto field = effect.find(key);
      if (field == effect.end() || !IsLabel(*field) ||
          (std::string_view(key) == "content_sha256" &&
           !core::IsLowerHexSha256(field->get_ref<const std::string&>()))) {
        missing = true;
      } else if (*field != receipt.at(key)) {
        different = true;
      }
    }
    if (different) {
      checks.push_back(Result(key, "FAIL", "Action differs from approval receipt"));
    } else if (missing) {
      checks.push_back(Result(key, "UNKNOWN", "Missing or invalid action evidence"));
    } else {
      checks.push_back(Result(key, "PASS", "Action matches receipt"));
    }
  }
  return checks;
}

// The operator moves a pending task, not an individual branch. Do not recommend
// either build for the whole task on the strength of just one tested decision.
Json Routes(const Json& tasks, const Json& results) {
  struct Group {
    Json context;
    bool approve = false;
    bool reject = false;
    bool reconfirm = false;
    bool insufficient = false;
    bool failure = false;
    bool old_passed = true;
    Json cases = Json::array();
  };
  std::map<std::string, size_t> checkpoints;
  std::vector<Group> groups;
  for (size_t i = 0; i < tasks.size(); ++i) {
    const auto& input = tasks.at(i).at("input");
    const auto& result = results.at(i);
    const auto [it, added] = checkpoints.emplace(Label(input, "checkpoint"), groups.size());
    if (added) groups.emplace_back();
    auto& g = groups[it->second];
    Json context = input;
    context.erase("decision");
    if (added) g.context = std::move(context);
    else Require(core::EqualExactJson(g.context, context), "Conflicting inputs for checkpoint");
    g.cases.push_back(result.at("id"));
    if (input.at("decision") == "approve") g.approve = true;
    else g.reject = true;
    const auto& action = result.at("disposition");
    if (action == "RECONFIRM") g.reconfirm = true;
    if (action == "NEED_EVIDENCE") g.insufficient = true;
    if (result.at("candidate").at("status") == "FAIL") g.failure = true;
    const auto& relation = result.at("relation");
    if (relation != "BOTH_PASS" && relation != "REGRESSION") g.old_passed = false;
  }
  Json routes = Json::array();
  for (const auto& g : groups) {
    const bool both = g.approve && g.reject;
    const char* action = "ELIGIBLE";
    if (g.reconfirm) action = "RECONFIRM";
    else if (g.insufficient || !both) action = "NEED_EVIDENCE";
    else if (g.failure) action = g.old_passed ? "KEEP_BASELINE" : "HOLD";
    routes.push_back({{"cases",g.cases},{"both_decisions",both},{"disposition",action}});
  }
  return routes;
}

} // namespace replaydelta::approval

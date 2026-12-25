#pragma once

#include "replaydelta/core/report/diff_report.hpp"
#include "replaydelta/core/trace/diff_engine.hpp"
#include "replaydelta/core/trace/rule_engine.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace replaydelta::adapters::genesis {

struct GenesisCompareOptions {
  std::filesystem::path baseline_world_json;
  std::filesystem::path candidate_world_json; // Optional: defaults to baseline_world_json if empty.
  uint64_t baseline_revision{1};
  uint64_t candidate_revision{2};
  std::vector<std::string> vary_params;       // Declared varied parameter selectors (e.g. "pivot_x_mm" or "design.hinge.pivot_mm.0").
  replaydelta::core::DiffConfig diff_config;  // Optional tolerances / ignored fields / chunking.
  std::vector<replaydelta::core::RuleSpec> extra_rules;
};

struct GenesisParameterDiff {
  std::string path;
  std::string baseline_value;
  std::string candidate_value;
  bool declared_varied{false};
};

// Generalized Genesis world_release comparison plugin:
// - Extracts arbitrary nested parameters from design/geometry/simulation/backend/clock/frame
//   without mechanism-specific hardcoding.
// - Enforces causal isolation against --vary (undeclared parameter drift -> NOT_COMPARABLE).
// - Extracts arbitrary trajectory/snapshots frames into canonical TraceStreams and compares
//   via core::DiffEngine + core::RuleEngine, producing a unified core::DiffReport.
class GenesisPlugin {
public:
  static bool CompareWorldRevisions(const GenesisCompareOptions& options,
                                    replaydelta::core::DiffReport& out_report,
                                    std::string& error);
};

} // namespace replaydelta::adapters::genesis

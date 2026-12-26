#include "replaydelta/core/trace/trace_reducer.hpp"

#include <algorithm>
#include <cstddef>
#include <unordered_map>

namespace replaydelta::core {

namespace {

using Unit = std::vector<size_t>; // Original record indices belonging to one atomic dependency unit.

std::vector<Unit> build_units(const std::vector<TraceRecord>& records,
                              const std::optional<std::string>& dep_key_field) {
  std::vector<Unit> units;
  if (!dep_key_field.has_value() || dep_key_field->empty()) {
    units.reserve(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
      units.push_back({i});
    }
    return units;
  }

  std::unordered_map<std::string, size_t> key_to_unit;
  for (size_t i = 0; i < records.size(); ++i) {
    const auto key = ExtractScalarKey(records[i].data, *dep_key_field);
    if (!key.has_value()) {
      units.push_back({i});
      continue;
    }
    auto it = key_to_unit.find(*key);
    if (it == key_to_unit.end()) {
      key_to_unit.emplace(*key, units.size());
      units.push_back({i});
    } else {
      units[it->second].push_back(i);
    }
  }
  return units;
}

std::vector<TraceRecord> materialize_units(const std::vector<TraceRecord>& original,
                                           const std::vector<Unit>& active_units) {
  std::vector<size_t> indices;
  for (const auto& u : active_units) {
    indices.insert(indices.end(), u.begin(), u.end());
  }
  std::sort(indices.begin(), indices.end());

  std::vector<TraceRecord> out;
  out.reserve(indices.size());
  for (size_t idx : indices) {
    out.push_back(original[idx]);
  }
  return out;
}

} // namespace

TraceReduceResult TraceReducer::Reduce(const std::vector<TraceRecord>& original_records,
                                       const TraceReduceConfig& config,
                                       const Predicate& reproduces_fn) {
  TraceReduceResult res;
  res.original_record_count = original_records.size();

  if (original_records.empty()) {
    res.error_message = "Input trace has zero records";
    return res;
  }

  const size_t ddmin_budget =
      (config.max_evaluations >= 2) ? (config.max_evaluations - 1) : config.max_evaluations;

  auto eval = [&](const std::vector<Unit>& units) -> bool {
    if (units.empty()) {
      return false;
    }
    if (ddmin_budget > 0 && res.evaluations >= ddmin_budget) {
      return false;
    }
    ++res.evaluations;
    return reproduces_fn(materialize_units(original_records, units));
  };

  std::vector<Unit> current = build_units(original_records, config.dep_key_field);
  res.reproduced_original = eval(current);
  if (!res.reproduced_original) {
    res.error_message = "Original trace did not reproduce target divergence/violation";
    res.reduced_records = original_records;
    res.reduced_record_count = original_records.size();
    return res;
  }

  // Standard Zeller ddmin over atomic dependency units.
  size_t n = 2;
  while (current.size() >= 2 && (ddmin_budget == 0 || res.evaluations < ddmin_budget)) {
    const size_t len = current.size();
    const size_t chunk_count = std::min(n, len);
    bool reduced_this_round = false;

    // 1. Try each subset of size ~len/n.
    for (size_t i = 0; i < chunk_count; ++i) {
      const size_t start = (i * len) / chunk_count;
      const size_t end = ((i + 1) * len) / chunk_count;
      if (start >= end || (end - start) == len) continue;

      std::vector<Unit> subset(current.begin() + static_cast<std::ptrdiff_t>(start),
                               current.begin() + static_cast<std::ptrdiff_t>(end));
      if (eval(subset)) {
        current = std::move(subset);
        n = 2;
        reduced_this_round = true;
        break;
      }
      if (ddmin_budget > 0 && res.evaluations >= ddmin_budget) {
        break;
      }
    }
    if (reduced_this_round) {
      continue;
    }
    if (ddmin_budget > 0 && res.evaluations >= ddmin_budget) {
      break;
    }

    // 2. Try each complement (remove one chunk).
    // When chunk_count == 2, complements are identical to the two subsets just tested above.
    if (chunk_count > 2) {
      for (size_t i = 0; i < chunk_count; ++i) {
        const size_t start = (i * len) / chunk_count;
        const size_t end = ((i + 1) * len) / chunk_count;
        if (start >= end) continue;

        std::vector<Unit> complement;
        complement.reserve(len - (end - start));
        complement.insert(complement.end(), current.begin(),
                          current.begin() + static_cast<std::ptrdiff_t>(start));
        complement.insert(complement.end(), current.begin() + static_cast<std::ptrdiff_t>(end),
                          current.end());
        if (!complement.empty() && eval(complement)) {
          current = std::move(complement);
          n = std::max<size_t>(chunk_count - 1, 2);
          reduced_this_round = true;
          break;
        }
        if (ddmin_budget > 0 && res.evaluations >= ddmin_budget) {
          break;
        }
      }
      if (reduced_this_round) {
        continue;
      }
    }

    if (chunk_count >= len) {
      break;
    }
    n = std::min(len, chunk_count * 2);
  }

  res.reduced_records = materialize_units(original_records, current);
  res.reduced_record_count = res.reduced_records.size();
  res.kept_original_lines.reserve(res.reduced_records.size());
  for (const auto& rec : res.reduced_records) {
    res.kept_original_lines.push_back(rec.line_no);
  }

  // Final verification pass on the minimized sequence (strictly honoring max_evaluations).
  if (config.max_evaluations == 0 || res.evaluations < config.max_evaluations) {
    ++res.evaluations;
    res.reduced_verified = reproduces_fn(res.reduced_records);
  } else {
    res.reduced_verified = res.reproduced_original &&
                           res.reduced_record_count == res.original_record_count;
  }
  return res;
}

} // namespace replaydelta::core

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// Minimal cross-platform external process target used ONLY during CTest (BUILD_TESTING=ON)
// to exercise `replaydelta run` and `replaydelta reduce` with real external executables.
int main(int argc, char** argv) {
  std::string in_path;
  std::string out_path;
  std::string mode = "match";
  int sleep_ms = 0;

  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--in" && i + 1 < argc) {
      in_path = argv[++i];
    } else if (a == "--out" && i + 1 < argc) {
      out_path = argv[++i];
    } else if (a == "--mode" && i + 1 < argc) {
      mode = argv[++i];
    } else if (a == "--sleep-ms" && i + 1 < argc) {
      sleep_ms = std::stoi(argv[++i]);
    }
  }

  if (sleep_ms > 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
  }
  if (mode == "fail") {
    std::cerr << "dummy_target simulated failure\n";
    return 7;
  }

  std::vector<nlohmann::json> records;
  bool saw_end = false;
  if (!in_path.empty()) {
    std::ifstream in(in_path, std::ios::binary);
    if (!in) {
      std::cerr << "dummy_target failed to open input: " << in_path << "\n";
      return 3;
    }
    std::string line;
    while (std::getline(in, line)) {
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
      }
      if (line.empty()) continue;
      auto j = nlohmann::json::parse(line, nullptr, false);
      if (j.is_discarded() || !j.is_object()) {
        std::cerr << "dummy_target bad json line\n";
        return 4;
      }
      if (j.value("_end", false)) {
        saw_end = true;
        continue;
      }
      records.push_back(std::move(j));
    }
  } else {
    records.push_back(nlohmann::json{{"id", "default-1"}, {"val", 10}});
  }

  // Track created entities for dependency-aware reduction testing (order_id create -> trigger bug on exec).
  std::unordered_set<std::string> created_entities;
  std::ostringstream oss;

  for (const auto& rec : records) {
    nlohmann::json out = rec;
    const std::string op = rec.value("op", std::string{});
    const std::string ent = rec.value("entity", std::string{});
    if (op == "create" && !ent.empty()) {
      created_entities.insert(ent);
    }

    int val = rec.value("val", 0);
    if (mode == "diverge") {
      // Diverge either on explicit trigger=true or on (op=="exec" after entity was created).
      const bool dep_trigger = (op == "exec" && !ent.empty() && created_entities.count(ent) > 0);
      if (rec.value("trigger", false) || dep_trigger) {
        val += 5;
      }
    } else if (mode == "violate") {
      if (rec.value("trigger", false)) {
        val = -10;
      }
    }
    out["result"] = val * 2;
    oss << out.dump() << "\n";
  }

  if (saw_end) {
    oss << nlohmann::json{{"_end", true}, {"count", records.size()}}.dump() << "\n";
  }

  if (!out_path.empty()) {
    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    if (!f) {
      std::cerr << "dummy_target failed to open output: " << out_path << "\n";
      return 5;
    }
    f << oss.str();
  } else {
    std::cout << oss.str();
  }
  return 0;
}

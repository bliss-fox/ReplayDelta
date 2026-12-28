#include "cmd_verify.hpp"

#include "replaydelta/acceptance/verify.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

namespace replaydelta::cli {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr char usage[] = R"(Usage:
  replaydelta verify --plan plan.json --candidate run.json [--baseline old.json] --out-dir DIR
  replaydelta verify --recheck DIR/bundle --out-dir FRESH_DIR

Evaluate each side independently. Plans: generic or approval. Evidence binds to the
SHA-256 of the original plan bytes. Output requires a new or empty directory.

  --plan-sha256 HEX    Check a receiver-held pin (lowercase) as well
  --bundle             Include the raw plan and evidence for offline re-evaluation
  --json               Also print the acceptance report on stdout

Exit: 0 candidate PASS, 11 FAIL, 12 UNKNOWN/CHANGED, 2 malformed input or I/O error.
Recheck evaluates captured evidence. It never invokes a workflow or an external tool.
)";

std::string Read(const fs::path& file) {
  if (!fs::is_regular_file(file)) throw std::runtime_error("Not a file: " + core::PathToUtf8(file));
  std::ifstream in(file, std::ios::binary);
  if (!in) throw std::runtime_error("Cannot read " + core::PathToUtf8(file));
  std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  if (in.bad()) throw std::runtime_error("Read failed: " + core::PathToUtf8(file));
  return bytes;
}

void Write(const fs::path& file, std::string_view bytes) {
  std::ofstream out(file, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  if (!out) throw std::runtime_error("Write failed: " + core::PathToUtf8(file));
}

struct Inputs {
  std::string plan;
  std::string candidate;
  std::optional<std::string> baseline;

  Json Manifest(const std::optional<std::string>& pin) const {
    return {{"schema_version","rd.bundle.v1"},{"plan_sha256",core::sha256_hex(plan)},
            {"receiver_pin",pin ? Json(*pin) : Json(nullptr)},
            {"candidate_sha256",core::sha256_hex(candidate)},
            {"baseline_sha256",baseline ? Json(core::sha256_hex(*baseline)) : Json(nullptr)}};
  }
  void Save(const fs::path& dir, const std::optional<std::string>& pin) const {
    if (!fs::create_directory(dir)) throw std::runtime_error("Cannot create evidence bundle");
    Write(dir / "plan.json",plan);
    Write(dir / "candidate.json",candidate);
    if (baseline) Write(dir / "baseline.json",*baseline);
    Write(dir / "manifest.json", Manifest(pin).dump(2) + "\n");
  }
};

void CheckSeparateOutput(const fs::path& dir, const fs::path& out) {
  auto path = fs::weakly_canonical(fs::absolute(out));
  for (;;) {
    if (fs::exists(path) && fs::equivalent(dir, path)) {
      throw std::invalid_argument("Choose an output directory outside the source bundle");
    }
    if (path == path.root_path()) break;
    path = path.parent_path();
  }
}

// Only fixed data files are accepted. A bundle cannot specify commands or file paths.
Inputs Recheck(const fs::path& dir, acceptance::Options& options) {
  const std::set<fs::path> names{"plan.json","candidate.json","baseline.json","manifest.json"};
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!names.contains(entry.path().filename()) || entry.is_symlink() || !entry.is_regular_file()) {
      throw std::invalid_argument("Unexpected bundle entry");
    }
  }
  const auto manifest = core::ParseUniqueJson(Read(dir / "manifest.json"));
  std::optional<std::string> pin;
  if (manifest.contains("receiver_pin") && !manifest.at("receiver_pin").is_null()) {
    pin = manifest.at("receiver_pin").get<std::string>();
    if (options.plan_sha256 && options.plan_sha256 != pin) {
      throw std::invalid_argument("Receiver pin conflicts with recorded pin");
    }
    options.plan_sha256 = pin;
  }
  Inputs files{Read(dir / "plan.json"),Read(dir / "candidate.json"),std::nullopt};
  if (fs::exists(dir / "baseline.json")) files.baseline = Read(dir / "baseline.json");
  if (manifest.is_discarded() || manifest != files.Manifest(pin)) {
    throw std::invalid_argument("Invalid bundle or modified evidence");
  }
  return files;
}

int Execute(const std::vector<std::string>& args) {
  std::map<std::string,std::string> values;
  std::set<std::string> flags;
  for (size_t i = 2; i < args.size(); ++i) {
    const auto& option = args[i];
    if (option == "-h" || option == "--help") {
      std::cout << usage;
      return 0;
    }
    if (option == "--bundle" || option == "--json") {
      if (!flags.insert(option).second) throw std::invalid_argument("Duplicate " + option);
    } else if (option == "--plan" || option == "--candidate" || option == "--baseline" ||
               option == "--out-dir" || option == "--plan-sha256" || option == "--recheck") {
      if (++i >= args.size() || args[i].empty() || args[i].starts_with("--")) {
        throw std::invalid_argument("Missing value for " + option);
      }
      if (!values.emplace(option,args[i]).second) throw std::invalid_argument("Duplicate " + option);
    } else {
      throw std::invalid_argument("Unknown option: " + option);
    }
  }
  const auto path = [&](const char* key) {
    if (!values.contains(key)) throw std::invalid_argument(std::string("Missing ") + key);
    return core::PathFromUtf8(values.at(key));
  };
  const auto out = path("--out-dir");
  acceptance::Options options;
  options.bundle = flags.contains("--bundle");
  if (values.contains("--plan-sha256")) options.plan_sha256 = values.at("--plan-sha256");
  Inputs files;
  if (values.contains("--recheck")) {
    if (values.contains("--plan") || values.contains("--candidate") || values.contains("--baseline")) {
      throw std::invalid_argument("Do not mix --recheck with individual inputs");
    }
    const auto source = path("--recheck");
    CheckSeparateOutput(source, out);
    files = Recheck(source, options);
  } else {
    files.plan = Read(path("--plan"));
    files.candidate = Read(path("--candidate"));
    if (values.contains("--baseline")) files.baseline = Read(path("--baseline"));
  }
  auto report = acceptance::Verify(files.plan, files.candidate, files.baseline, options);
  if (options.plan_sha256 && !values.contains("--plan-sha256")) {
    report["pinned"] = false;
    report["recorded_pin_only"] = true;
  }
  const auto summary = report.dump(2) + "\n";
  const auto html = acceptance::RenderHtml(report);

  fs::create_directories(out);
  if (!fs::is_empty(out) || !fs::create_directory(out / ".writing")) {
    throw std::invalid_argument("--out-dir must be a new or empty directory");
  }
  // Publish the machine-readable result last. A failed export leaves no stale PASS.
  if (options.bundle) files.Save(out / "bundle", options.plan_sha256);
  Write(out / "report.html", html);
  Write(out / ".writing" / "report.json",summary);
  fs::rename(out / ".writing" / "report.json", out / "report.json");
  fs::remove(out / ".writing");
  if (flags.contains("--json")) {
    std::cout << summary;
  } else {
    std::cout << "Candidate " << report.at("verdict").get<std::string>()
              << " | " << report.at("cases").size() << " required case(s)"
              << " | " << core::PathToUtf8(out / "report.html") << '\n';
  }
  return report.at("exit_code").get<int>();
}

} // namespace

int HandleVerifyCommand(const std::vector<std::string>& args) {
  try {
    return Execute(args);
  } catch (const std::exception& error) {
    std::cerr << "verify: " << error.what() << "\nUse 'replaydelta verify --help' for usage.\n";
    return 2;
  }
}
} // namespace replaydelta::cli

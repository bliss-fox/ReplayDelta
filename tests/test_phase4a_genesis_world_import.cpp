#include <catch_amalgamated.hpp>

#include "test_helpers.hpp"

#include "replaydelta/adapters/genesis/exact_decimal.hpp"
#include "replaydelta/adapters/genesis/genesis_world_importer.hpp"

#include <string>

using namespace replaydelta::adapters::genesis;
using namespace replaydelta::tests;

TEST_CASE("Phase 4A: JsonNumberToFixedDecimal expands scientific notation cleanly without precision loss",
          "[phase4a]") {
  const auto e14 = GenesisWorldImporter::JsonNumberToFixedDecimal("1.4210854715202004e-14");
  REQUIRE(e14.has_value());
  REQUIRE(*e14 == "0.000000000000014210854715202004");
  REQUIRE(ExactDecimal::Parse(*e14).has_value());

  const auto e12 = GenesisWorldImporter::JsonNumberToFixedDecimal("1e-12");
  REQUIRE(e12.has_value());
  REQUIRE(*e12 == "0.000000000001");

  const auto e17 = GenesisWorldImporter::JsonNumberToFixedDecimal("7.200000000000001e-17");
  REQUIRE(e17.has_value());
  REQUIRE(ExactDecimal::Parse(*e17).has_value());

  const auto neg = GenesisWorldImporter::JsonNumberToFixedDecimal("-105.02189781021897");
  REQUIRE(neg.has_value());
  REQUIRE(*neg == "-105.02189781021897");

  const auto zero = GenesisWorldImporter::JsonNumberToFixedDecimal("-0.0");
  REQUIRE(zero.has_value());
  REQUIRE(*zero == "0");

  // Phase 6A / v0.6.1 (P2-4 & P1-2): values exceeding int64 or 1e-30 (e.g. 9223372036854775808,
  // 1e50, or Chrono 3D -1.977e-41) are accepted via bounded arbitrary-scale DecimalNormalize.
  const auto big_int64_plus = GenesisWorldImporter::JsonNumberToFixedDecimal("9223372036854775808");
  REQUIRE(big_int64_plus.has_value());
  REQUIRE(*big_int64_plus == "9223372036854775808");
  REQUIRE(ExactDecimal::DecimalNormalize(*big_int64_plus).has_value());

  const auto e50 = GenesisWorldImporter::JsonNumberToFixedDecimal("1e50");
  REQUIRE(e50.has_value());
  REQUIRE(e50->size() == 51);
  REQUIRE(ExactDecimal::DecimalNormalize(*e50).has_value());

  // Reject NaN/Inf/absurd exponents (> 350)/malformed scientific notation.
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("NaN").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e400").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e-400").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e9999").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e+-2").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1E+-0").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e+").has_value());
  REQUIRE_FALSE(GenesisWorldImporter::JsonNumberToFixedDecimal("1e--2").has_value());
}

TEST_CASE("Phase 4A: Authentic Genesis world_release JSON ingestion and audit end-to-end via CLI",
          "[phase4a]") {
  TempDir tmp("rd_p4a_world_");

  // 1. Authentic plate.json (rev 1 x=60 mm vs rev 2 x=120 mm, mass_kg=0.1944 pinned) -> CleanComparable (exit 0)!
  {
    const auto world_json = case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json");
    const auto imp_dir = tmp.child("imp_isolated");
    const auto aud_dir = tmp.child("aud_isolated");

    const CliRunResult imp = run_cli({
        "genesis-import",
        "--world", world_json.string(),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--pinned", "mass_kg,density_kg_m3,thickness_mm,step_us,steps",
        "--expected-varied", "pivot_x_mm",
        "--case-id", "plate_pivot_isolated",
        "--level", "LevelB",
        "--out-dir", imp_dir.string()});
    INFO("import stderr: " << imp.stderr_text);
    REQUIRE(imp.exit_code == 0);

    const CliRunResult aud = run_cli({
        "genesis-audit",
        "--case", (imp_dir / "case.json").string(),
        "--out-dir", aud_dir.string()});
    INFO("audit stderr: " << aud.stderr_text);
    REQUIRE(aud.exit_code == 0);

    const auto j = read_json_file(aud_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "CleanComparable");
    REQUIRE(j["effective_qualification_level"] == "LevelB_FullInitialRerun");
    REQUIRE(j["actual_varied_parameters"].size() == 1);
    REQUIRE(j["actual_varied_parameters"][0] == "pivot_x_mm");
    REQUIRE(j["metric_comparisons"].size() == 1);
    REQUIRE(j["metric_comparisons"][0]["metric_name"] == "initial_alpha_abs_error");
    REQUIRE(j["metric_comparisons"][0]["baseline_within_tolerance"] == true);
    REQUIRE(j["metric_comparisons"][0]["candidate_within_tolerance"] == true);
  }

  // 2. Authentic confounded run (pivot_mm AND density_kg_m3 changed -> mass_kg & geometry_revision also changed)
  //    -> MultipleDeclaredVariablesChanged (exit 16)!
  {
    const auto world_json = case_path("phase4_interop/genesis_plate_pivot_density_confounded/genesis_world_run.json");
    const auto imp_dir = tmp.child("imp_confounded");
    const auto aud_dir = tmp.child("aud_confounded");

    const CliRunResult imp = run_cli({
        "genesis-import",
        "--world", world_json.string(),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--pinned", "mass_kg,density_kg_m3,thickness_mm,step_us,steps",
        "--expected-varied", "pivot_x_mm",
        "--case-id", "plate_pivot_density_confounded",
        "--out-dir", imp_dir.string()});
    REQUIRE(imp.exit_code == 0);

    const CliRunResult aud = run_cli({
        "genesis-audit",
        "--case", (imp_dir / "case.json").string(),
        "--out-dir", aud_dir.string()});
    REQUIRE(aud.exit_code == 16);

    const auto j = read_json_file(aud_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "MultipleDeclaredVariablesChanged");
    REQUIRE(j["actual_varied_parameters"].size() >= 3); // pivot_x_mm, density_kg_m3, mass_kg, geometry_revision
    REQUIRE(j["violated_pinned_parameters"].size() >= 2); // mass_kg, density_kg_m3
  }

  // 3. Authentic numerical stress failure (density=1e-12 -> status="computation_failed")
  //    -> IncompleteEvidence (exit 12)!
  {
    const auto world_json = case_path("phase4_interop/genesis_plate_solver_failed/genesis_world_run.json");
    const auto imp_dir = tmp.child("imp_failed");
    const auto aud_dir = tmp.child("aud_failed");

    const CliRunResult imp = run_cli({
        "genesis-import",
        "--world", world_json.string(),
        "--baseline-rev", "1",
        "--candidate-rev", "2",
        "--case-id", "plate_solver_failed",
        "--out-dir", imp_dir.string()});
    REQUIRE(imp.exit_code == 0);

    const CliRunResult aud = run_cli({
        "genesis-audit",
        "--case", (imp_dir / "case.json").string(),
        "--out-dir", aud_dir.string()});
    REQUIRE(aud.exit_code == 12);

    const auto j = read_json_file(aud_dir / "genesis_report.json");
    REQUIRE(j["verdict"] == "IncompleteEvidence");
  }

  // 4. Requesting LevelC on world_release import MUST be rejected cleanly (exit 2).
  {
    const auto world_json = case_path("phase4_interop/genesis_plate_pivot_isolated/genesis_world_run.json");
    const CliRunResult imp = run_cli({
        "genesis-import",
        "--world", world_json.string(),
        "--level", "LevelC",
        "--out-dir", tmp.child("imp_levelc").string()});
    REQUIRE(imp.exit_code == 2);
    REQUIRE(imp.stderr_text.find("QualificationLevelUnsupported") != std::string::npos);
  }
}

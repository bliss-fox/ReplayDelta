#include <catch_amalgamated.hpp>

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <fstream>

using namespace replaydelta::core;

TEST_CASE("BigDecimal parses fixed, scientific, negative, and huge numbers", "[decimal_util]") {
  CHECK(DecimalNormalize("0") == "0");
  CHECK(DecimalNormalize("-0.0000") == "0");
  CHECK(DecimalNormalize("+00123.4500") == "123.45");
  CHECK(DecimalNormalize("1.4210854715202004e-14") == "0.000000000000014210854715202004");
  CHECK(DecimalNormalize("-2.5E+3") == "-2500");
  CHECK(DecimalNormalize("  42.0  ") == "42");

  // Exceeds int64_t range cleanly with zero overflow.
  const std::string huge = "99999999999999999999999999999999999999.1234567890123456789";
  CHECK(DecimalNormalize(huge) == huge);
  CHECK(DecimalAdd(huge, "0.8765432109876543211") == "100000000000000000000000000000000000000");

  // Invalid inputs rejected.
  CHECK_FALSE(BigDecimal::Parse("").has_value());
  CHECK_FALSE(BigDecimal::Parse("abc").has_value());
  CHECK_FALSE(BigDecimal::Parse("1.2.3").has_value());
  CHECK_FALSE(BigDecimal::Parse("1e").has_value());
  CHECK_FALSE(BigDecimal::Parse("1e9999").has_value());
  CHECK_FALSE(BigDecimal::Parse("-").has_value());
}

TEST_CASE("BigDecimal arithmetic and symmetric tolerance checks", "[decimal_util]") {
  CHECK(DecimalCompare("0.1", "0.100") == 0);
  CHECK(DecimalCompare("-1.5", "-1.4") == -1);
  CHECK(DecimalSubtract("10.00", "9.99") == "0.01");
  CHECK(DecimalAbsDiff("9.99", "10.00") == "0.01");

  const auto a = *BigDecimal::Parse("100.00");
  const auto b = *BigDecimal::Parse("100.05");
  const auto c = *BigDecimal::Parse("100.0500000001");
  const auto abs_tol = *BigDecimal::Parse("0.05");
  const auto rel_tol = *BigDecimal::Parse("0.001"); // 0.1% of 100.05 = 0.10005

  // Exact equality when no tolerance provided.
  CHECK(BigDecimal::IsWithinTolerance(a, *BigDecimal::Parse("100"), std::nullopt, std::nullopt));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, b, std::nullopt, std::nullopt));

  // Boundary check for absolute tolerance.
  CHECK(BigDecimal::IsWithinTolerance(a, b, abs_tol, std::nullopt));
  CHECK(BigDecimal::IsWithinTolerance(b, a, abs_tol, std::nullopt));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, c, abs_tol, std::nullopt));

  // Relative tolerance check.
  CHECK(BigDecimal::IsWithinTolerance(a, c, std::nullopt, rel_tol));
  CHECK(BigDecimal::IsWithinTolerance(c, a, std::nullopt, rel_tol));

  // Zero-handling with abs + rel combined.
  const auto z = *BigDecimal::Parse("0");
  const auto tiny = *BigDecimal::Parse("1e-9");
  CHECK(BigDecimal::IsWithinTolerance(z, tiny, *BigDecimal::Parse("1e-8"), *BigDecimal::Parse("1e-12")));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(z, tiny, *BigDecimal::Parse("1e-10"), *BigDecimal::Parse("1e-12")));

  // Extreme scales & allocation-free Compare edge cases.
  CHECK(DecimalCompare("1e-500", "2e-500") == -1);
  CHECK(DecimalCompare("1e500", "9.999999999999999e499") == 1);
  CHECK(DecimalCompare("-1e-500", "1e-500") == -1);
  CHECK(DecimalCompare("-0.00010", "-0.0001") == 0);
  CHECK(DecimalCompare("1.999999999999999999999999", "2") == -1);
  CHECK(DecimalCompare("0.099", "0.1") == -1);
}

TEST_CASE("SHA-256 NIST vectors and UTF-8 path round-trip", "[decimal_util]") {
  CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const std::filesystem::path tmp_dir =
      std::filesystem::temp_directory_path() / PathFromUtf8("replaydelta_utf8_测试目录");
  std::error_code ec;
  std::filesystem::create_directories(tmp_dir, ec);
  REQUIRE_FALSE(ec);

  const std::filesystem::path fpath = tmp_dir / PathFromUtf8("样本_trace.txt");
  {
    std::ofstream out(fpath, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out << "abc";
  }
  std::string err;
  const auto file_hash = sha256_file_hex(fpath, err);
  REQUIRE(file_hash.has_value());
  CHECK(*file_hash == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(PathFilenameUtf8(fpath) == "样本_trace.txt");

  std::filesystem::remove_all(tmp_dir, ec);
}

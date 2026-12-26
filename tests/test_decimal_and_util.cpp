#include <catch_amalgamated.hpp>

#include "replaydelta/core/util/decimal.hpp"
#include "replaydelta/core/util/exact_json.hpp"
#include "replaydelta/core/util/sha256.hpp"
#include "replaydelta/core/util/utf8_path.hpp"

#include <filesystem>
#include <fstream>

using namespace replaydelta::core;

TEST_CASE("Exact JSON keeps numeric tokens separate from JSON strings and objects", "[decimal_util]") {
  const auto doc = ParseExactJson(R"({"z":1e-500,"a":[1e500,-0.25,18446744073709551615],
      "s":"quoted \"1.01\" \\ end","x":1.1,"x":1.00000000000000002,
      "b":{"bytes":[49],"subtype":1}})");
  REQUIRE(doc.is_object());
  CHECK(doc.at("a").at(2).is_number_unsigned());
  CHECK_FALSE(IsJsonNumber(doc.at("b")));
  CHECK(doc.at("s") == "quoted \"1.01\" \\ end");
  CHECK(BigDecimal::FromJsonNumber(doc.at("z")) == BigDecimal::Parse("1e-500"));
  CHECK(BigDecimal::FromJsonNumber(doc.at("a").at(0)) == BigDecimal::Parse("1e500"));
  CHECK(DumpExactJson(doc.at("x")) == "1.00000000000000002");
  CHECK(EqualExactJson(doc, ParseExactJson(DumpExactJson(doc, 2))));
  CHECK(EqualExactJson(ParseExactJson(R"([1,{"a":1.00000000000000001}])"),
                       ParseExactJson(R"([1.0,{"a":100000000000000001e-17}])")));
  for (const auto* bad : {"+1.0", ".5", "1.", "01.0", "-.2", "1.e1", "1.1e+", "1e-1025",
                          "1.2.3", "1e2000", "0e-1e1", "1.0 2.0", "00", "1.2-1"}) {
    CAPTURE(bad);
    CHECK(ParseExactJson(std::string("[") + bad + "]").is_discarded());
  }
}

TEST_CASE("Exact JSON round-trips boundary values and rejects unsupported numeric tokens", "[decimal_util]") {
  const std::string largest(1024, '9');
  const std::string smallest = "0." + std::string(1023, '0') + "1";
  const auto doc = ParseExactJson("[" + largest + ",-" + smallest + ",1e+1023,1e-1024]");
  REQUIRE(doc.is_array());
  CHECK(DumpExactJson(doc[0]) == largest);
  CHECK(EqualExactJson(doc[1], ParseExactJson("-1e-1024")));
  CHECK(EqualExactJson(doc[2], ParseExactJson("1" + std::string(1023, '0'))));
  CHECK(EqualExactJson(doc[3], ParseExactJson(smallest)));
  CHECK(EqualExactJson(doc, ParseExactJson(DumpExactJson(doc))));
  CHECK(ParseExactJson(largest + "9").is_discarded());
  CHECK(ParseExactJson(smallest + "1").is_discarded());
  CHECK(ParseExactJson(std::string("[1.25]") + '\0' + "[2]").is_discarded());
}

TEST_CASE("BigDecimal parses fixed, scientific, negative, and huge numbers", "[decimal_util]") {
  auto norm = [](std::string_view s) {
    const auto p = BigDecimal::Parse(s);
    REQUIRE(p.has_value());
    return p->ToString();
  };
  CHECK(norm("0") == "0");
  CHECK(norm("-0.0000") == "0");
  CHECK(norm("+00123.4500") == "123.45");
  CHECK(norm("1.4210854715202004e-14") == "0.000000000000014210854715202004");
  CHECK(norm("-2.5E+3") == "-2500");
  CHECK(norm("  42.0  ") == "42");

  // Exceeds int64_t range cleanly with zero overflow.
  const std::string huge = "99999999999999999999999999999999999999.1234567890123456789";
  CHECK(norm(huge) == huge);
  CHECK(BigDecimal::Add(*BigDecimal::Parse(huge), *BigDecimal::Parse("0.8765432109876543211")).ToString() ==
        "100000000000000000000000000000000000000");

  // Invalid inputs rejected.
  CHECK_FALSE(BigDecimal::Parse("").has_value());
  CHECK_FALSE(BigDecimal::Parse("abc").has_value());
  CHECK_FALSE(BigDecimal::Parse("1.2.3").has_value());
  CHECK_FALSE(BigDecimal::Parse("1e").has_value());
  CHECK_FALSE(BigDecimal::Parse("1e9999").has_value());
  CHECK_FALSE(BigDecimal::Parse("-").has_value());
}

TEST_CASE("BigDecimal arithmetic and symmetric tolerance checks", "[decimal_util]") {
  auto cmp = [](std::string_view x, std::string_view y) {
    return BigDecimal::Compare(*BigDecimal::Parse(x), *BigDecimal::Parse(y));
  };
  CHECK(cmp("0.1", "0.100") == 0);
  CHECK(cmp("-1.5", "-1.4") == -1);
  CHECK(BigDecimal::Subtract(*BigDecimal::Parse("10.00"), *BigDecimal::Parse("9.99")).ToString() == "0.01");
  CHECK(BigDecimal::AbsDiff(*BigDecimal::Parse("9.99"), *BigDecimal::Parse("10.00")).ToString() == "0.01");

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
  CHECK(cmp("1e-500", "2e-500") == -1);
  CHECK(cmp("1e500", "9.999999999999999e499") == 1);
  CHECK(cmp("-1e-500", "1e-500") == -1);
  CHECK(cmp("-0.00010", "-0.0001") == 0);
  CHECK(cmp("1.999999999999999999999999", "2") == -1);
  CHECK(cmp("0.099", "0.1") == -1);

  // Exponent limit aligned with kMaxDecimalScale (1024): 1e-513 == 0.<512 zeros>1.
  const std::string fixed_513 = "0." + std::string(512, '0') + "1";
  REQUIRE(BigDecimal::Parse("1e-513").has_value());
  REQUIRE(BigDecimal::Parse(fixed_513).has_value());
  CHECK(cmp("1e-513", fixed_513) == 0);
  CHECK(BigDecimal::Parse("1e-513")->ToString() == fixed_513);

  const std::string fixed_1024 = "0." + std::string(1023, '0') + "1";
  REQUIRE(BigDecimal::Parse("1e-1024").has_value());
  REQUIRE(BigDecimal::Parse(fixed_1024).has_value());
  CHECK(cmp("1e-1024", fixed_1024) == 0);
  CHECK_FALSE(BigDecimal::Parse("1e-1025").has_value());

  // Negative tolerances must always be rejected (even when a == b).
  const auto neg_tol = *BigDecimal::Parse("-0.01");
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, a, neg_tol, std::nullopt));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, a, std::nullopt, neg_tol));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, a, neg_tol, rel_tol));
  CHECK_FALSE(BigDecimal::IsWithinTolerance(a, a, abs_tol, neg_tol));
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

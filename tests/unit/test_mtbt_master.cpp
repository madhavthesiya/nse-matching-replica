// Contract master file (cm_contract_stream_info.csv) and stream assignment tests.

#include "mtbt/master.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <stdexcept>
#include <string>

using namespace nse::mtbt;
using Catch::Matchers::ContainsSubstring;

namespace {

ContractMaster sample_master() {
    ContractMaster m;
    m.generated_at = 1'397'181'600; // 10 Apr 2024 02:00 (IST), in seconds since 1980
    m.contracts = {
        Contract{1, 1, "ACC", "EQ"},
        Contract{1, 2, "M&M", "EQ"},
        Contract{2, 3, "ALUWIND", "ST"},
    };
    return m;
}

constexpr const char* kSampleText = "1397181600,3,\n"
                                    "C,1,1,EQUITY,ACC,0,0,EQ,\n"
                                    "C,1,2,EQUITY,M&M,0,0,EQ,\n"
                                    "C,2,3,EQUITY,ALUWIND,0,0,ST,\n";

} // namespace

TEST_CASE("master file: every field followed by a comma, as the spec shows", "[mtbt]") {
    CHECK(format_contract_master(sample_master()) == kSampleText);
}

TEST_CASE("master file: parse is the inverse of format", "[mtbt]") {
    const auto parsed = parse_contract_master(kSampleText);
    REQUIRE(parsed.has_value());
    CHECK(*parsed == sample_master());

    std::string crlf;
    for (const char c : std::string(kSampleText)) {
        if (c == '\n') {
            crlf += '\r';
        }
        crlf += c;
    }
    CHECK(parse_contract_master(crlf) == sample_master());

    const ContractMaster empty{5, {}};
    CHECK(parse_contract_master(format_contract_master(empty)) == empty);
}

TEST_CASE("master file: damaged input names the line", "[mtbt]") {
    std::string error;
    auto rejects = [&](const std::string& text, const char* why) {
        error.clear();
        CHECK_FALSE(parse_contract_master(text, &error).has_value());
        CHECK_THAT(error, ContainsSubstring(why));
    };
    rejects("", "empty file");
    rejects("1,1,\nC,1,1,EQUITY,ACC,0,0,EQ,", "missing line end");
    rejects("1,1\n", "end with a comma");
    rejects("x,1,\n", "header");
    rejects("1,2,\nC,1,1,EQUITY,ACC,0,0,EQ,\n", "count");
    rejects("1,1,\nP,1,1,EQUITY,ACC,0,0,EQ,\n", "line 2: expected 8 fields");
    rejects("1,1,\nC,one,1,EQUITY,ACC,0,0,EQ,\n", "numbers");
    rejects("1,1,\nC,1,1,FUTIDX,ACC,0,0,EQ,\n", "EQUITY");
    rejects("1,1,\nC,1,1,EQUITY,ACC,0,5,EQ,\n", "strike");
    rejects("1,1,\nC,1,1,EQUITY,ELEVENCHARS,0,0,EQ,\n", "symbol");
    rejects("1,1,\nC,1,1,EQUITY,ACC,0,0,E,\n", "series");
    rejects("1,1,\nC,99999,1,EQUITY,ACC,0,0,EQ,\n", "numbers"); // stream must fit a SHORT
}

TEST_CASE("master file: the writer refuses what the file can't hold", "[mtbt]") {
    ContractMaster m = sample_master();
    m.contracts[0].symbol = "";
    CHECK_THROWS_AS(format_contract_master(m), std::invalid_argument);
    m = sample_master();
    m.contracts[0].symbol = "A,B";
    CHECK_THROWS_AS(format_contract_master(m), std::invalid_argument);
    m = sample_master();
    m.contracts[0].series = "EQX";
    CHECK_THROWS_AS(format_contract_master(m), std::invalid_argument);
}

TEST_CASE("streams: contiguous blocks, as in the spec's example", "[mtbt]") {
    // "Contracts 1-4 will be on stream 1, contracts 5-8 on stream 2 and so on."
    CHECK(block_streams(8, 2) == std::vector<std::int16_t>{1, 1, 1, 1, 2, 2, 2, 2});
    CHECK(block_streams(7, 3) == std::vector<std::int16_t>{1, 1, 1, 2, 2, 3, 3});
    CHECK(block_streams(2, 4) == std::vector<std::int16_t>{1, 3});
    CHECK(block_streams(0, 4).empty());

    // 561 stocks over 4 streams: every stream used, sizes differ by at most one, in order.
    const auto s = block_streams(561, 4);
    std::vector<int> sizes(5, 0);
    for (std::size_t i = 0; i < s.size(); ++i) {
        REQUIRE((i == 0 || s[i] >= s[i - 1]));
        ++sizes[static_cast<std::size_t>(s[i])];
    }
    CHECK(sizes == std::vector<int>{0, 141, 140, 140, 140});

    CHECK_THROWS_AS(block_streams(10, 0), std::invalid_argument);
    CHECK_THROWS_AS(block_streams(10, 40'000), std::invalid_argument);
}

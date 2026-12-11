// Session 07a: a qualified scalar subquery in WHERE comes up even under an outer aggregate — the shape of Q17,
// `sum(...) ... where l_quantity < (select 0.2 * avg(...) from lineitem l2 where l2.l_partkey = part.p_partkey)`.
// The pull-up lifts the subquery into a LEFT JOIN grouped by the correlation key, which leaves the ungrouped
// outer SUM's row multiset alone, so its answer is exact. References: DuckDB 1.5.5 answers these (measured
// 2026-12-05); the mini data makes every control non-empty and one group empty.

#include "integration_fixture_path.hpp"
#include "test_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace test_helpers;

namespace {

    configuration::config config_for(const char* leaf) {
        auto config = make_test_config(integration_fixture_path(std::string("test_q17_outer_sum/") + leaf));
        config.log.level = log_t::level::off;
        return config;
    }

    // Three parts; part 1's group goes empty when the subquery filters l2.l_quantity >= 45.
    // l_quantity < 0.2 * avg(...) passes exactly one row per part: parts 1–3 give 100.00, 200.00, 300.00.
    void seed(otterbrix::wrapper_dispatcher_t* d) {
        REQUIRE(ok(d, "CREATE DATABASE g;"));
        REQUIRE(ok(d, "CREATE SCHEMA g;"));
        REQUIRE(ok(d, "CREATE TABLE g.part (p_partkey INT, p_name TEXT, p_container TEXT);"));
        REQUIRE(ok(d, "INSERT INTO g.part VALUES (1,'x','box'),(2,'x','box'),(3,'x','box');"));
        REQUIRE(ok(d, "CREATE TABLE g.lineitem (l_orderkey INT, l_partkey INT, l_quantity INT, l_extendedprice DECIMAL(15,2));"));
        REQUIRE(ok(d,
                   "INSERT INTO g.lineitem VALUES (1,1,1,100.00),(2,1,40,4000.00),(3,1,40,4000.00),"
                   "(4,2,2,200.00),(5,2,50,5000.00),(6,2,50,5000.00),(7,2,50,5000.00),"
                   "(8,3,1,300.00),(9,3,99,9900.00);"));
    }

    std::string count_sum(otterbrix::wrapper_dispatcher_t* d, const std::string& predicate) {
        const std::string sql = "SELECT COUNT(*), CAST(SUM(l_extendedprice) AS TEXT) FROM g.lineitem, g.part "
                                "WHERE p_partkey = l_partkey AND l_quantity < (SELECT 0.2 * AVG(l2.l_quantity) "
                                "FROM g.lineitem l2 WHERE l2.l_partkey = part.p_partkey" +
                                predicate + ");";
        auto cur = exec(d, sql);
        INFO("statement: " << sql);
        INFO("error: " << (cur->is_error() ? std::string{cur->get_error().what} : std::string{"none"}));
        REQUIRE(cur->is_success());
        REQUIRE(cur->size() == 1);
        return std::to_string(cur->chunks().front().get_value<int64_t>(0, 0)) + ":" +
               std::string(cur->chunks().front().get_value<std::string_view>(1, 0));
    }

} // namespace

TEST_CASE("integration::cpp::test_q17_outer_sum::qualified_scalar_in_where_under_outer_sum") {
    test_spaces space(config_for("qualified"));
    auto* d = space.dispatcher();
    seed(d);

    // R1: every group has rows — parts 1..3 each pass their one low-quantity row.
    CHECK(count_sum(d, "") == "3:600.00");
    // R2: part 1's group is empty — the NULL average drops its outer row instead of failing the query.
    CHECK(count_sum(d, " AND l2.l_quantity >= 45") == "2:500.00");
    // The same shape without the outer aggregate keeps answering rows.
    auto plain = exec(d,
                      "SELECT l_extendedprice FROM g.lineitem, g.part WHERE p_partkey = l_partkey AND "
                      "l_quantity < (SELECT 0.2 * AVG(l2.l_quantity) FROM g.lineitem l2 WHERE "
                      "l2.l_partkey = part.p_partkey);");
    REQUIRE(plain->is_success());
    REQUIRE(plain->size() == 3);
}

// Session 07c: the standard Q2/Q17 shapes — a scalar subquery in WHERE correlated by a BARE outer name,
// `p_partkey`, against a body whose FROM does not hold that table. Expected rows are DuckDB 1.5.5 answers
// (measured 2026-12-05): duplicates of the minimum pass together, an empty group's NULL comparison drops the
// row, and a group where nothing passes leaves the outer SUM NULL. The qualified twins of every statement
// answer the same rows and stay green — the red, if any, is the bare-name binding alone.

#include "integration_fixture_path.hpp"
#include "test_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace test_helpers;

namespace {

    configuration::config config_for(const char* leaf) {
        auto config = make_test_config(integration_fixture_path(std::string("test_q2_q17_bare_scalar/") + leaf));
        config.log.level = log_t::level::off;
        return config;
    }

    // Q17 seed: part 1 holds quantities 1 and 100 — avg 50.5, only 1 < 0.2*avg; part 4 (B#3) holds 10 and
    // 12 — avg 11, nothing passes, so its SUM stays NULL. Parts 2 and 5 leave the brand/container filter.
    // Q2 seed: part 1 has two EUROPE suppliers at the minimum 100.00; part 2's only supplier is in ASIA, so
    // its group is empty and the NULL minimum drops the row; part 3's minimum 70.00 belongs to supplier 30.
    void seed(otterbrix::wrapper_dispatcher_t* d) {
        REQUIRE(ok(d, "CREATE DATABASE g;"));
        REQUIRE(ok(d, "CREATE SCHEMA g;"));
        REQUIRE(ok(d, "CREATE TABLE g.part (p_partkey INT, p_brand TEXT, p_container TEXT);"));
        REQUIRE(ok(d, "INSERT INTO g.part VALUES (1,'B#1','BOX'),(2,'B#2','BOX'),(4,'B#3','BOX'),(5,'B#1','JAR');"));
        REQUIRE(ok(d, "CREATE TABLE g.lineitem (l_orderkey INT, l_partkey INT, l_quantity INT, "
                      "l_extendedprice DECIMAL(15,2));"));
        REQUIRE(ok(d,
                   "INSERT INTO g.lineitem VALUES (1,1,1,100.00),(2,1,100,1000.00),(3,2,10,200.00),"
                   "(4,4,10,200.00),(5,4,12,300.00),(6,5,7,70.00);"));
        REQUIRE(ok(d, "CREATE TABLE g.part2 (p_partkey INT, p_size INT);"));
        REQUIRE(ok(d, "INSERT INTO g.part2 VALUES (1,5),(2,5),(3,5);"));
        REQUIRE(ok(d, "CREATE TABLE g.partsupp (ps_partkey INT, ps_suppkey INT, ps_supplycost DECIMAL(15,2));"));
        REQUIRE(ok(d,
                   "INSERT INTO g.partsupp VALUES (1,10,100.00),(1,11,100.00),(2,20,50.00),"
                   "(3,30,70.00),(3,31,80.00);"));
        REQUIRE(ok(d, "CREATE TABLE g.supplier (s_suppkey INT, s_nationkey INT);"));
        REQUIRE(ok(d, "INSERT INTO g.supplier VALUES (10,1),(11,1),(20,2),(30,1),(31,1);"));
        REQUIRE(ok(d, "CREATE TABLE g.nation (n_nationkey INT, n_regionkey INT);"));
        REQUIRE(ok(d, "INSERT INTO g.nation VALUES (1,1),(2,2);"));
        REQUIRE(ok(d, "CREATE TABLE g.region (r_regionkey INT, r_name TEXT);"));
        REQUIRE(ok(d, "INSERT INTO g.region VALUES (1,'EUROPE'),(2,'ASIA');"));
        REQUIRE(ok(d, "CREATE TABLE g.vals (value INT);"));
        REQUIRE(ok(d, "INSERT INTO g.vals VALUES (30),(50);"));
    }

    std::string info_of(const components::cursor::cursor_t_ptr& cur) {
        return cur->is_error() ? std::string{cur->get_error().what} : std::string{"none"};
    }

    // "count:sum-as-text" ("<null>" for the SUM cell); the /7.0 of the canonical text stays out of the
    // projection — it does not change which rows pass, and the canonical probe keeps its own oracle.
    std::string q17_sum(otterbrix::wrapper_dispatcher_t* d, const char* brand, bool qualified) {
        const std::string correlation = qualified ? "l2.l_partkey = part.p_partkey" : "l2.l_partkey = p_partkey";
        const std::string sql = "SELECT COUNT(*), CAST(SUM(l_extendedprice) AS TEXT) FROM g.lineitem, g.part "
                                "WHERE p_partkey = l_partkey AND p_brand = '" + std::string{brand} +
                                "' AND p_container = 'BOX' AND l_quantity < (SELECT 0.2 * AVG(l_quantity) "
                                "FROM g.lineitem l2 WHERE " +
                                correlation + std::string{");"};
        auto cur = exec(d, sql);
        INFO("statement: " << sql);
        INFO("error: " << info_of(cur.get()));
        REQUIRE(cur->is_success());
        REQUIRE(cur->size() == 1);
        auto& chunk = cur->chunks().front();
        if (chunk.is_null(1, 0)) {
            return std::to_string(chunk.get_value<int64_t>(0, 0)) + ":<null>";
        }
        return std::to_string(chunk.get_value<int64_t>(0, 0)) + ":" +
               std::string(chunk.get_value<std::string_view>(1, 0));
    }

    std::string q2_rows(otterbrix::wrapper_dispatcher_t* d, bool qualified) {
        const std::string correlation = qualified ? "part2.p_partkey = ps2.ps_partkey" : "p_partkey = ps2.ps_partkey";
        const std::string sql = std::string{"SELECT CAST(p_partkey AS TEXT), CAST(ps_suppkey AS TEXT), "
                                "CAST(ps_supplycost AS TEXT) FROM g.part2, g.partsupp "
                                "WHERE p_partkey = ps_partkey AND p_size = 5 AND ps_supplycost = "
                                "(SELECT MIN(ps_supplycost) FROM g.partsupp ps2, g.supplier, g.nation, g.region "
                                "WHERE "} +
                                correlation + " AND ps2.ps_suppkey = s_suppkey AND s_nationkey = n_nationkey "
                                "AND n_regionkey = r_regionkey AND r_name = 'EUROPE') ORDER BY 1, 2;";
        auto cur = exec(d, sql);
        INFO("statement: " << sql);
        INFO("error: " << info_of(cur.get()));
        REQUIRE(cur->is_success());
        std::string rows;
        for (uint64_t i = 0; i < cur->size(); ++i) {
            auto& chunk = cur->chunks().front();
            rows += std::string(chunk.get_value<std::string_view>(0, i)) + ":" +
                    std::string(chunk.get_value<std::string_view>(1, i)) + ":" +
                    std::string(chunk.get_value<std::string_view>(2, i)) + ";";
        }
        return rows;
    }

} // namespace

TEST_CASE("integration::cpp::test_q2_q17_bare_scalar::standard_shapes_on_mini_data") {
    test_spaces space(config_for("mini"));
    auto* d = space.dispatcher();
    seed(d);

    // Qualified twins first: the passing mechanics of 07a on this seed.
    CHECK(q17_sum(d, "B#1", true) == "1:100.00");
    CHECK(q17_sum(d, "B#3", true) == "0:<null>");

    // The bare correlation answers the same rows — the standard Q17 text.
    CHECK(q17_sum(d, "B#1", false) == "1:100.00");
    CHECK(q17_sum(d, "B#3", false) == "0:<null>");

    // Qualified Q2 twin: duplicates of the minimum pass together, part 2's empty group drops its row.
    CHECK(q2_rows(d, true) == "1:10:100.00;1:11:100.00;3:30:70.00;");

    // The bare correlation answers the same rows — the standard Q2 text.
    CHECK(q2_rows(d, false) == "1:10:100.00;1:11:100.00;3:30:70.00;");

    // ORDER BY a source column reads the projected row like any other statement (DuckDB 1.5.5: the
    // same three rows).
    auto ordered = exec(d,
                        "SELECT CAST(p_partkey AS TEXT), CAST(ps_suppkey AS TEXT), CAST(ps_supplycost AS "
                        "TEXT) FROM g.part2, g.partsupp WHERE p_partkey = ps_partkey AND p_size = 5 AND "
                        "ps_supplycost = (SELECT MIN(ps_supplycost) FROM g.partsupp ps2, g.supplier, "
                        "g.nation, g.region WHERE p_partkey = ps2.ps_partkey AND ps2.ps_suppkey = s_suppkey "
                        "AND s_nationkey = n_nationkey AND n_regionkey = r_regionkey AND r_name = "
                        "'EUROPE') ORDER BY ps_suppkey;");
    INFO("error: " << (ordered->is_error() ? std::string{ordered->get_error().what} : std::string{"none"}));
    REQUIRE(ordered->is_success());
    REQUIRE(ordered->chunks().size() == 1);
    REQUIRE(ordered->size() == 3);
    CHECK(std::string(ordered->chunks().front().get_value<std::string_view>(1, 0)) == "10");
    CHECK(std::string(ordered->chunks().front().get_value<std::string_view>(1, 1)) == "11");
    CHECK(std::string(ordered->chunks().front().get_value<std::string_view>(1, 2)) == "30");

    // A user column named "value" keeps its own meaning: the rewrite's value is a service name the
    // row never shows (DuckDB 1.5.5: 30 only — the 50's empty group reads NULL).
    auto same_named = exec(d,
                           "SELECT CAST(value AS TEXT) FROM g.vals WHERE value < (SELECT MIN(ps_supplycost) "
                           "FROM g.partsupp ps2, g.supplier, g.nation, g.region WHERE value = ps2.ps_suppkey "
                           "AND s_nationkey = n_nationkey AND n_regionkey = r_regionkey AND r_name = "
                           "'EUROPE');");
    INFO("error: " << (same_named->is_error() ? std::string{same_named->get_error().what} : std::string{"none"}));
    REQUIRE(same_named->is_success());
    REQUIRE(same_named->size() == 1);
    CHECK(std::string(same_named->chunks().front().get_value<std::string_view>(0, 0)) == "30");

    // SELECT * shows the statement's own columns only — the rewrite's service names never surface.
    auto star = exec(d,
                     "SELECT * FROM g.part2, g.partsupp WHERE p_partkey = ps_partkey AND p_size = 5 AND "
                     "ps_supplycost = (SELECT MIN(ps_supplycost) FROM g.partsupp ps2, g.supplier, g.nation, "
                     "g.region WHERE p_partkey = ps2.ps_partkey AND ps2.ps_suppkey = s_suppkey AND "
                     "s_nationkey = n_nationkey AND n_regionkey = r_regionkey AND r_name = 'EUROPE');");
    INFO("error: " << (star->is_error() ? std::string{star->get_error().what} : std::string{"none"}));
    REQUIRE(star->is_success());
    REQUIRE(star->size() == 3);
    CHECK(star->chunks().front().data.size() == 5);
}

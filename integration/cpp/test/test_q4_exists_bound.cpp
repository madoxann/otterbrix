// Session 07b: the standard Q4 shape — EXISTS with a bare outer column, `l_orderkey = o_orderkey` inside the
// body — bound by the ordinary name binding over both schemas, the way the plain join of the same tables
// already binds (checked against DuckDB 1.5.5 on the mini data and on SF 0.01). The test is written against
// the SQL, not against any particular plan: whatever comes out must answer what DuckDB answers.

#include "integration_fixture_path.hpp"
#include "test_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace test_helpers;

namespace {

    configuration::config config_for(const char* leaf) {
        auto config = make_test_config(integration_fixture_path(std::string("test_q4_exists_bound/") + leaf));
        config.log.level = log_t::level::off;
        return config;
    }

    // DuckDB 1.5.5 over the same rows: priorities 1-URGENT:1, 2-HIGH:1, 5-LOW:2.
    void seed(otterbrix::wrapper_dispatcher_t* d) {
        REQUIRE(ok(d, "CREATE DATABASE g;"));
        REQUIRE(ok(d, "CREATE SCHEMA g;"));
        REQUIRE(ok(d,
                   "CREATE TABLE g.orders (o_orderkey INT, o_custkey INT, o_orderstatus TEXT, "
                   "o_totalprice DECIMAL(15,2), o_orderdate DATE, o_orderpriority TEXT, o_clerk TEXT, "
                   "o_shippriority INT, o_comment TEXT);"));
        REQUIRE(ok(d,
                   "INSERT INTO g.orders VALUES (1,1,'O',1000.00,DATE '1993-07-15','1-URGENT','c',0,'x'),"
                   "(2,2,'F',2000.00,DATE '1993-08-01','2-HIGH','c',0,'x'),"
                   "(3,3,'O',3000.00,DATE '1994-01-01','3-MEDIUM','c',0,'x'),"
                   "(4,4,'P',4000.00,DATE '1993-09-20','5-LOW','c',0,'x'),"
                   "(5,5,'F',5000.00,DATE '1993-07-02','5-LOW','c',0,'x');"));
        REQUIRE(ok(d,
                   "CREATE TABLE g.lineitem (l_orderkey INT, l_partkey INT, l_suppkey INT, l_linenumber INT, "
                   "l_quantity DECIMAL(15,2), l_extendedprice DECIMAL(15,2), l_discount DECIMAL(15,2), "
                   "l_tax DECIMAL(15,2), l_returnflag TEXT, l_linestatus TEXT, l_shipdate DATE, "
                   "l_commitdate DATE, l_receiptdate DATE, l_shipinstruct TEXT, l_shipmode TEXT, "
                   "l_comment TEXT);"));
        REQUIRE(ok(d,
                   "INSERT INTO g.lineitem VALUES (1,1,1,1,10,100.00,0.05,0.02,'A','F',DATE '1993-08-01',"
                   "DATE '1993-07-25',DATE '1993-08-05','a','AIR','x'),"
                   "(1,2,2,2,20,200.00,0.02,0.02,'A','F',DATE '1993-08-10',DATE '1993-08-20',"
                   "DATE '1993-08-05','a','AIR','x'),"
                   "(2,1,1,1,5,50.00,0.01,0.02,'A','F',DATE '1993-09-01',DATE '1993-08-25',"
                   "DATE '1993-09-05','a','AIR','x'),"
                   "(4,3,3,1,7,70.00,0.03,0.02,'A','F',DATE '1993-10-01',DATE '1993-09-25',"
                   "DATE '1993-10-05','a','AIR','x'),"
                   "(5,1,1,1,9,90.00,0.04,0.02,'A','F',DATE '1993-07-20',DATE '1993-07-25',"
                   "DATE '1993-07-30','a','AIR','x'),"
                   "(NULL,1,1,1,9,90.00,0.04,0.02,'A','F',DATE '1993-07-20',DATE '1993-07-25',"
                   "DATE '1993-07-30','a','AIR','x');"));
    }

    std::string priority_at(otterbrix::wrapper_dispatcher_t* d, uint64_t row) {
        auto cur = exec(d,
                        "SELECT CAST(o_orderpriority AS TEXT), CAST(order_count AS TEXT) FROM "
                        "(SELECT o_orderpriority, COUNT(*) AS order_count FROM g.orders "
                        "WHERE o_orderdate >= DATE '1993-07-01' AND o_orderdate < DATE '1993-07-01' + "
                        "INTERVAL '3' MONTH AND EXISTS (SELECT * FROM g.lineitem WHERE l_orderkey = "
                        "o_orderkey AND l_commitdate < l_receiptdate) GROUP BY o_orderpriority "
                        "ORDER BY o_orderpriority) AS q;");
        INFO("error: " << (cur->is_error() ? std::string{cur->get_error().what} : std::string{"none"}));
        REQUIRE(cur->is_success());
        REQUIRE(cur->size() == 3);
        return std::string(cur->chunks().front().get_value<std::string_view>(0, row)) + ":" +
               std::string(cur->chunks().front().get_value<std::string_view>(1, row));
    }

} // namespace

TEST_CASE("integration::cpp::test_q4_exists_bound::standard_shape_on_mini_data") {
    test_spaces space(config_for("mini"));
    auto* d = space.dispatcher();
    seed(d);

    CHECK(priority_at(d, 0) == "1-URGENT:1");
    CHECK(priority_at(d, 1) == "2-HIGH:1");
    CHECK(priority_at(d, 2) == "5-LOW:2");

    // Overlap: `o_orderpriority` lives in both levels; the inner one wins, so the EXISTS keeps its row
    // through the inner column's value, never reading the outer column of the same name.
    REQUIRE(ok(d, "CREATE TABLE g.innero (l_orderkey INT, o_orderpriority TEXT);"));
    REQUIRE(ok(d, "INSERT INTO g.innero VALUES (3, 'inner-match');"));
    auto overlapped = exec(d,
                            "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.innero "
                            "WHERE l_orderkey = o_orderkey AND o_orderpriority = 'inner-match');");
    INFO("error: " << (overlapped->is_error() ? std::string{overlapped->get_error().what} : std::string{"none"}));
    REQUIRE(overlapped->is_success());
    REQUIRE(overlapped->size() == 1);
    CHECK(std::string(overlapped->chunks().front().get_value<std::string_view>(0, 0)) == "1");

    // Ambiguity inside the inner level is that level's own error, kept as is.
    auto ambiguous = exec(d,
                           "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.lineitem a, "
                           "g.lineitem b WHERE l_orderkey = o_orderkey);");
    REQUIRE(ambiguous->is_error());

    // Permutation: the EXISTS between the two date filters answers the same rows — the AND spine keeps
    // every remaining conjunct whichever arm the leaf came out of.
    auto permuted = exec(d,
                          "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE o_orderdate >= DATE '1993-07-01' "
                          "AND EXISTS (SELECT * FROM g.lineitem WHERE l_orderkey = o_orderkey AND "
                          "l_commitdate < l_receiptdate) AND o_orderdate < DATE '1993-07-01' + INTERVAL '3' "
                          "MONTH;");
    INFO("error: " << (permuted->is_error() ? std::string{permuted->get_error().what} : std::string{"none"}));
    REQUIRE(permuted->is_success());
    REQUIRE(permuted->size() == 1);
    CHECK(std::string(permuted->chunks().front().get_value<std::string_view>(0, 0)) == "4");

    // The plain join of the same tables with the same bare names answers the same rows joined — the
    // ordinary binding both shapes stand on.
    auto joined = exec(d,
                       "SELECT COUNT(*) FROM g.orders, g.lineitem WHERE l_orderkey = o_orderkey AND "
                       "l_commitdate < l_receiptdate AND o_orderdate >= DATE '1993-07-01' AND "
                       "o_orderdate < DATE '1993-07-01' + INTERVAL '3' MONTH;");
    REQUIRE(joined->is_success());
    REQUIRE(joined->chunks().front().get_value<int64_t>(0, 0) == 4);

    // A purely LOCAL column equality in the body is not a correlation: the uncorrelated EXISTS keeps
    // its plain semantics — the body's own filter decides, every order passes (DuckDB 1.5.5 answers 5;
    // the gate-only revision answered a silent 0). The NULL key row never equals anything.
    auto local_eq = exec(d,
                         "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM "
                         "g.lineitem WHERE l_orderkey = l_linenumber);");
    INFO("error: " << (local_eq->is_error() ? std::string{local_eq->get_error().what} : std::string{"none"}));
    REQUIRE(local_eq->is_success());
    REQUIRE(local_eq->size() == 1);
    CHECK(std::string(local_eq->chunks().front().get_value<std::string_view>(0, 0)) == "5");

    // SELECT 1 in the body answers existence the same way.
    auto one = exec(d,
                    "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT 1 FROM g.lineitem "
                    "WHERE l_orderkey = l_linenumber);");
    INFO("error: " << (one->is_error() ? std::string{one->get_error().what} : std::string{"none"}));
    REQUIRE(one->is_success());
    REQUIRE(one->size() == 1);
    CHECK(std::string(one->chunks().front().get_value<std::string_view>(0, 0)) == "5");

    // LIMIT/OFFSET bind per outer row in SQL; a join evaluates the body once, which would make them
    // global — a silent wrong answer (DuckDB answers 4 where the lifted body would answer 1 on this
    // seed). A bare correlation with such a modifier keeps the plain refusal — except a LIMIT of
    // literal zero: that body is provably empty and the accepted base answered it with 0. The
    // qualified form runs its per-row LATERAL path, where LIMIT 1 keeps every order that has a row.
    auto limit0_bare = exec(d,
                            "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.lineitem "
                            "WHERE l_orderkey = o_orderkey LIMIT 0);");
    INFO("error: " << (limit0_bare->is_error() ? std::string{limit0_bare->get_error().what} : std::string{"none"}));
    REQUIRE(limit0_bare->is_success());
    REQUIRE(limit0_bare->size() == 1);
    CHECK(std::string(limit0_bare->chunks().front().get_value<std::string_view>(0, 0)) == "0");
    auto limit1_bare = exec(d,
                            "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.lineitem "
                            "WHERE l_orderkey = o_orderkey LIMIT 1);");
    CHECK(limit1_bare->is_error());
    auto limit1 = exec(d,
                       "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.lineitem "
                       "WHERE l_orderkey = orders.o_orderkey LIMIT 1);");
    INFO("error: " << (limit1->is_error() ? std::string{limit1->get_error().what} : std::string{"none"}));
    REQUIRE(limit1->is_success());
    REQUIRE(limit1->size() == 1);
    CHECK(std::string(limit1->chunks().front().get_value<std::string_view>(0, 0)) == "4");

    // A LIMIT 0 nested in a FROM sub-query of the body empties that branch, not the whole body: it
    // does not open the provably-empty exemption, and the correlated shape stays refused (DuckDB
    // answers 0 — a cartesian with an empty branch — outside the rewrite's boundary).
    auto nested_limit0 = exec(d,
                              "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM "
                              "(SELECT * FROM g.lineitem LIMIT 0) AS sub, g.lineitem WHERE l_orderkey = "
                              "o_orderkey);");
    CHECK(nested_limit0->is_error());

    // A bare outer name OUTSIDE an equality the lift can take is not a supported shape: the statement
    // is refused rather than answered with the outer key read as a local one.
    auto mixed = exec(d,
                      "SELECT CAST(COUNT(*) AS TEXT) FROM g.orders WHERE EXISTS (SELECT * FROM g.lineitem "
                      "WHERE l_orderkey = l_linenumber AND l_linenumber < o_orderkey);");
    CHECK(mixed->is_error());
}

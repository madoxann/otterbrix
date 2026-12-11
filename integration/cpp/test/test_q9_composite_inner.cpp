// The Q9 shape: an INNER join of lineitem with partsupp carries TWO bare column equalities
// (ps_partkey = l_partkey AND ps_suppkey = l_suppkey). A single-key hash of the first equality
// inflates the intermediate cardinality (SF 0.01/0.1/1: 257 840 / 2 572 800 / 25 552 320 rows
// before the second equality filters), the way DuckDB lowers the same statement by a composite
// hash key. Answers below are DuckDB 1.5.5 answers measured on this seed (2026-12-10); the plan
// assertions are the red/green of the composite-key recognition on INNER joins.

#include "session_sql_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;
using strings = std::vector<std::string>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // partsupp(partkey, suppkey, cost): key (1,10) doubled, a NULL in each key column alone;
    // lineitem(partkey, suppkey, qty): (1,10) doubled on the other side, a NULL key, a missed key.
    void seed(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE partsupp (ps_partkey BIGINT, ps_suppkey BIGINT, ps_cost BIGINT);");
        db.ok(any(),
              "INSERT INTO partsupp VALUES (1, 10, 100), (1, 10, 101), (2, 20, 200), (NULL, 30, 300), "
              "(3, NULL, 301), (4, 40, 400);");
        db.ok(any(), "CREATE TABLE lineitem (l_partkey BIGINT, l_suppkey BIGINT, l_qty BIGINT);");
        db.ok(any(),
              "INSERT INTO lineitem VALUES (1, 10, 7), (1, 10, 8), (1, 20, 9), (2, 20, 1), "
              "(NULL, 10, 5), (5, 10, 6), (4, 40, 3);");
    }

    rows_t rows_of(session_sql::fixture_t& db, const std::string& sql) {
        auto cursor = db.ok(any(), sql);
        rows_t rows;
        for (const auto& chunk : cursor->chunks()) {
            for (std::uint64_t row = 0; row < chunk.size(); ++row) {
                std::vector<std::string> cells;
                for (std::uint64_t column = 0; column < chunk.column_count(); ++column) {
                    const auto& cell = chunk.data[column];
                    if (cell.is_null(row)) {
                        cells.emplace_back("null");
                    } else {
                        cells.push_back(std::to_string(cell.get_value<std::int64_t>(row)));
                    }
                }
                rows.push_back(std::move(cells));
            }
        }
        std::sort(rows.begin(), rows.end());
        return rows;
    }

    strings plan_of(session_sql::fixture_t& db, const std::string& sql) {
        auto cursor = db.ok(any(), "EXPLAIN " + sql);
        strings lines;
        for (const auto& chunk : cursor->chunks()) {
            for (std::uint64_t row = 0; row < chunk.size(); ++row) {
                lines.emplace_back(chunk.get_value<std::string_view>(0, row));
            }
        }
        return lines;
    }

    bool has_line(const strings& lines, const std::string& part) {
        return std::any_of(lines.begin(), lines.end(), [&part](const std::string& line) {
            return line.find(part) != std::string::npos;
        });
    }

    std::string joined(const strings& lines) {
        std::string out;
        for (const auto& line : lines) {
            out += line;
            out += '\n';
        }
        return out;
    }

    const char* const two_eq =
        "SELECT ps_cost, l_qty FROM partsupp, lineitem "
        "WHERE ps_partkey = l_partkey AND ps_suppkey = l_suppkey";

} // namespace

TEST_CASE("integration::cpp::q9_composite_inner::an_inner_comma_join_on_two_eqs_hashes_by_composite_key") {
    session_sql::fixture_t db("test_q9_composite_inner/hash");
    seed(db);
    const std::string q = std::string{two_eq} + " ORDER BY ps_cost, l_qty;";
    // DuckDB: the doubled (1,10) group on both sides cross-multiplies to four rows.
    CHECK(rows_of(db, q) == rows_t{{"100", "7"}, {"100", "8"}, {"101", "7"}, {"101", "8"},
                                   {"200", "1"}, {"400", "3"}});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Join"));
    CHECK_FALSE(has_line(plan, "Nested Loop"));
    // The query has no WHERE predicate beyond the two join equalities: a Filter line here is
    // the second equality demoted above the join — the single-key plan this test rejects.
    CHECK_FALSE(has_line(plan, "Filter"));
}

TEST_CASE("integration::cpp::q9_composite_inner::nulls_empty_sides_and_duplicates_of_the_inner_keys") {
    session_sql::fixture_t db("test_q9_composite_inner/nulls");
    seed(db);
    // A NULL in either key column matches nothing (the (NULL,30) and (3,NULL) build rows and the
    // (NULL,10) probe row all stay out); a key missing on the other side stays out too.
    CHECK(rows_of(db, std::string{two_eq} + " ORDER BY ps_cost, l_qty;") ==
          rows_t{{"100", "7"}, {"100", "8"}, {"101", "7"}, {"101", "8"}, {"200", "1"}, {"400", "3"}});
    CHECK(rows_of(db, std::string{two_eq} + " AND ps_cost > 999;").empty()); // empty build
    CHECK(rows_of(db, std::string{two_eq} + " AND l_qty > 999;").empty());  // empty probe
}

TEST_CASE("integration::cpp::q9_composite_inner::a_straddling_residual_survives_the_composite_hash") {
    session_sql::fixture_t db("test_q9_composite_inner/residual");
    seed(db);
    const std::string q = std::string{two_eq} + " AND l_qty > 5 ORDER BY ps_cost, l_qty;";
    // DuckDB: the residual keeps the four doubled-group rows and drops qty 1 and 3.
    CHECK(rows_of(db, q) == rows_t{{"100", "7"}, {"100", "8"}, {"101", "7"}, {"101", "8"}});
}

TEST_CASE("integration::cpp::q9_composite_inner::a_computed_key_operand_keeps_the_old_path") {
    session_sql::fixture_t db("test_q9_composite_inner/computed");
    seed(db);
    const std::string q =
        "SELECT ps_cost, l_qty FROM partsupp, lineitem "
        "WHERE ps_partkey + 0 = l_partkey AND ps_suppkey = l_suppkey ORDER BY ps_cost, l_qty;";
    // Same six rows by value. A computed operand is outside the bare-key contract: the composite
    // key is not built for it, so the second equality stays a Filter above the (single-key) hash —
    // the pre-composite plan this test pins as the old path.
    CHECK(rows_of(db, q) == rows_t{{"100", "7"}, {"100", "8"}, {"101", "7"}, {"101", "8"},
                                   {"200", "1"}, {"400", "3"}});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Join"));
    CHECK(has_line(plan, "Filter"));
}

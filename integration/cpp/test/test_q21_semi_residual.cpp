// An EXISTS / NOT EXISTS whose body correlates with an equality AND a residual (Q21 shape:
// l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey) becomes a hash semi/anti join on the
// equality, with the residual checked against each same-key candidate: semi keeps the outer row at
// the first TRUE candidate, anti keeps it only when no candidate is TRUE. FALSE and UNKNOWN both
// mean "keep looking". Answers follow SQL's three-valued logic; a NULL key matches nothing.

#include "session_sql_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;
using strings = std::vector<std::string>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // line_l(orderkey, suppkey, flag): self-joined line items; one row without an order key.
    void lines(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE line_l (orderkey BIGINT, suppkey BIGINT, flag BIGINT);");
        db.ok(any(),
              "INSERT INTO line_l (orderkey, suppkey, flag) VALUES (1, 10, 0), (1, 20, 1), (1, 30, 1), "
              "(2, 10, 0), (2, 10, 0), (3, 20, 1), (4, 10, 0), (4, 20, 0), (NULL, 10, 1);");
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

} // namespace

TEST_CASE("integration::cpp::q21_semi_residual::semi_stops_at_the_first_candidate_that_passes") {
    session_sql::fixture_t db("test_q21_semi_residual/semi");
    lines(db);
    const std::string q =
        "SELECT orderkey FROM line_l l1 WHERE EXISTS (SELECT 1 FROM line_l l2 "
        "WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);";
    // orderkey 2 has no other supplier; orderkey 4 has 10 and 20, so each of its rows sees the other.
    CHECK(rows_of(db, q) == rows_t{{"1"}, {"1"}, {"1"}, {"4"}, {"4"}});
    const auto lines_plan = plan_of(db, q);
    CHECK(has_line(lines_plan, "Hash Semi Join"));
    CHECK_FALSE(has_line(lines_plan, "Nested Loop"));
}

TEST_CASE("integration::cpp::q21_semi_residual::an_expression_residual_keeps_the_nested_loop_path") {
    session_sql::fixture_t db("test_q21_semi_residual/expression");
    lines(db);
    // Arithmetic can error on a row the candidate check would not look at, so it stays on the nested loop.
    const std::string q =
        "SELECT orderkey FROM line_l l1 WHERE EXISTS (SELECT 1 FROM line_l l2 "
        "WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey + 0);";
    CHECK(rows_of(db, q) == rows_t{{"1"}, {"1"}, {"1"}, {"4"}, {"4"}});
    CHECK_FALSE(has_line(plan_of(db, q), "Hash Semi Join"));
}

TEST_CASE("integration::cpp::q21_semi_residual::a_probe_filter_goes_below_the_semi") {
    session_sql::fixture_t db("test_q21_semi_residual/pushdown");
    lines(db);
    // row-preserving filter on the outer (probe) side of a semi must be applied before the semi,
    // otherwise the semi scans the whole probe input (the Q21 SF1 shape).
    const std::string q =
        "SELECT orderkey FROM line_l l1 WHERE l1.flag = 1 AND EXISTS (SELECT 1 FROM line_l l2 "
        "WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);";
    CHECK(rows_of(db, q) == rows_t{{"1"}, {"1"}});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Semi Join"));
    // Pushed below the semi, the probe predicate fuses into the Seq Scan and leaves no "Filter" node;
    // left above it (the Q21 SF1 shape) it stays a standalone Filter and the semi scans the whole probe.
    CHECK_FALSE(has_line(plan, "Filter"));
}

TEST_CASE("integration::cpp::q21_semi_residual::a_probe_filter_goes_below_the_anti") {
    session_sql::fixture_t db("test_q21_semi_residual/pushdown_anti");
    lines(db);
    // The same row-preserving push applies to NOT EXISTS: the probe-side filter must sit under the anti join.
    const std::string q =
        "SELECT orderkey FROM line_l l1 WHERE l1.flag = 1 AND NOT EXISTS (SELECT 1 FROM line_l l2 "
        "WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);";
    // flag=1 keeps orderkey 3 (no same-key candidate) and the NULL key (matches nothing); orderkey 1's
    // flagged rows each have another supplier, so the anti drops them.
    CHECK(rows_of(db, q) == rows_t{{"3"}, {"null"}});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Anti Join"));
    CHECK_FALSE(has_line(plan, "Filter"));
}

TEST_CASE("integration::cpp::q21_semi_residual::anti_keeps_the_row_only_when_no_candidate_passes") {
    session_sql::fixture_t db("test_q21_semi_residual/anti");
    lines(db);
    // orderkey 4 has a same-key candidate, but its flag fails the residual: the outer row stays.
    // The NULL order key matches nothing, so it stays too.
    const std::string q =
        "SELECT orderkey FROM line_l l1 WHERE NOT EXISTS (SELECT 1 FROM line_l l2 "
        "WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey AND l2.flag = 1);";
    CHECK(rows_of(db, q) == rows_t{{"2"}, {"2"}, {"3"}, {"4"}, {"4"}, {"null"}});
    const auto lines_plan = plan_of(db, q);
    CHECK(has_line(lines_plan, "Hash Anti Join"));
    CHECK_FALSE(has_line(lines_plan, "Nested Loop"));
}

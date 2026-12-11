// An equality shared by every branch of a top-level OR is pulled out of the disjunction:
//   (E AND A) OR (E AND B)  =>  E AND (A OR B)
// so the comma-join pair it straddles is promoted to an inner join instead of a cartesian product. The rest of
// each branch stays in the filter; a branch that does not share the equality, a NULL key and overlapping
// branches keep their answers.

#include "session_sql_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;
using strings = std::vector<std::string>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // l(orderkey, partkey, quantity, price): line items, one without a part; p(partkey, brand, container, size).
    void parts(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE l (orderkey BIGINT, partkey BIGINT, quantity BIGINT, price BIGINT);");
        db.ok(any(), "CREATE TABLE p (partkey BIGINT, brand TEXT, container TEXT, size BIGINT);");
        db.ok(any(),
              "INSERT INTO l (orderkey, partkey, quantity, price) VALUES (1, 10, 1, 100), (2, 10, 12, 200), "
              "(3, 20, 1, 400), (4, 20, 12, 800), (5, NULL, 1, 1600), (6, 30, 1, 3200);");
        db.ok(any(),
              "INSERT INTO p (partkey, brand, container, size) VALUES (10, 'B12', 'S', 3), (20, 'B23', 'M', 8), "
              "(30, 'B99', 'L', 9), (NULL, 'B12', 'S', 1);");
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
                    } else if (cell.type().type() == components::types::logical_type::TEXT) {
                        cells.emplace_back(cell.get_value<std::string_view>(row));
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

} // namespace

TEST_CASE("integration::cpp::q19_common_equi::shared_equality_leaves_the_cartesian_pair") {
    session_sql::fixture_t db("test_q19_common_equi/shared");
    parts(db);
    const std::string q =
        "SELECT sum(l.price) FROM l, p WHERE "
        "(p.partkey = l.partkey AND p.brand = 'B12' AND l.quantity BETWEEN 1 AND 2 AND p.size <= 5) OR "
        "(p.partkey = l.partkey AND p.brand = 'B23' AND l.quantity BETWEEN 10 AND 20 AND p.size <= 10);";
    CHECK(rows_of(db, q) == rows_t{{"900"}});
    const auto lines = plan_of(db, q);
    CHECK(has_line(lines, "Hash Join"));
    CHECK_FALSE(has_line(lines, "Nested Loop"));
}

TEST_CASE("integration::cpp::q19_common_equi::a_branch_without_the_shared_equality_keeps_the_scan_shape") {
    session_sql::fixture_t db("test_q19_common_equi/branchless");
    parts(db);
    const std::string q =
        "SELECT sum(l.price) FROM l, p WHERE "
        "(p.partkey = l.partkey AND p.brand = 'B12') OR (l.quantity = 1);";
    const auto lines = plan_of(db, q);
    CHECK_FALSE(has_line(lines, "Hash Join"));
}

TEST_CASE("integration::cpp::q19_common_equi::reversed_operands_and_overlapping_branches") {
    session_sql::fixture_t db("test_q19_common_equi/overlap");
    parts(db);
    // The third branch repeats the first; a filter predicate never duplicates a row, so the answer is unchanged.
    const std::string q =
        "SELECT sum(l.price) FROM l, p WHERE "
        "(l.partkey = p.partkey AND p.brand = 'B12' AND l.quantity BETWEEN 1 AND 2 AND p.size <= 5) OR "
        "(l.partkey = p.partkey AND p.brand = 'B23' AND l.quantity BETWEEN 10 AND 20 AND p.size <= 10) OR "
        "(l.partkey = p.partkey AND p.brand = 'B12' AND l.quantity BETWEEN 1 AND 2 AND p.size <= 5);";
    CHECK(rows_of(db, q) == rows_t{{"900"}});
    const auto lines = plan_of(db, q);
    CHECK(has_line(lines, "Hash Join"));
    CHECK_FALSE(has_line(lines, "Nested Loop"));
}

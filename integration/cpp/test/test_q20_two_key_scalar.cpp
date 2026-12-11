// The Q20 shape: a scalar sub-query correlated by a CONJUNCTION of two bare column equalities
// (l_partkey = ps_partkey AND l_suppkey = ps_suppkey) under a comparison in WHERE. The decorrelated
// LEFT join carries both equalities in its ON; with them recognized as a composite hash key the join
// lowers to a hash join, the way DuckDB 1.5.5 lowers the same statement (SF 1: the nested-loop form
// pairs 8508 x 543210 rows for 349 s). Answers below are DuckDB 1.5.5 answers measured on this seed
// (2026-12-07); the plan assertions are the red/green of the composite-key recognition.

#include "session_sql_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;
using strings = std::vector<std::string>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // supply(suppkey, partkey, qty); lots(partkey, suppkey, qty, flag). Groups keyed (partkey, suppkey):
    // (1,10) sums 20, (2,10) sums 8, (2,20) sums 100, (3,10) sums 7; a NULL-keyed group matches nothing.
    void seed(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE supply (suppkey BIGINT, partkey BIGINT, qty BIGINT);");
        db.ok(any(),
              "INSERT INTO supply VALUES (10, 1, 40), (20, 1, 5), (30, 2, 7), (40, 2, 3), (50, 3, 6), "
              "(60, NULL, 9), (NULL, 2, 8), (80, 2, 100), (10, 2, 8);");
        db.ok(any(), "CREATE TABLE lots (partkey BIGINT, suppkey BIGINT, qty BIGINT, flag BIGINT);");
        db.ok(any(),
              "INSERT INTO lots VALUES (1, 10, 12, 0), (1, 10, 8, 0), (2, 10, 8, 0), (2, 20, 100, 0), "
              "(NULL, 10, 5, 0), (3, 10, 7, 0);");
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

    const char* const scalar_two_key =
        "(SELECT 0.5 * SUM(l.qty) FROM lots l WHERE l.partkey = s.partkey AND l.suppkey = s.suppkey)";

} // namespace

TEST_CASE("integration::cpp::q20_two_key_scalar::the_decorrelated_left_joins_on_a_composite_hash_key") {
    session_sql::fixture_t db("test_q20_two_key_scalar/hash");
    seed(db);
    const std::string q = std::string{"SELECT suppkey FROM supply s WHERE s.qty > "} + scalar_two_key +
                          " ORDER BY suppkey;";
    // DuckDB: suppkey 10 wins twice (partkey 1 against sum 20 -> 10; partkey 2 against sum 8 -> 4);
    // every other row sees no matching group or fails the comparison.
    CHECK(rows_of(db, q) == rows_t{{"10"}, {"10"}});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Join"));
    CHECK_FALSE(has_line(plan, "Nested Loop"));
}

TEST_CASE("integration::cpp::q20_two_key_scalar::permuted_key_operands_answer_the_same_rows") {
    session_sql::fixture_t db("test_q20_two_key_scalar/permuted");
    seed(db);
    const std::string q = "SELECT suppkey FROM supply s WHERE s.qty > (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE s.partkey = l.partkey AND l.suppkey = s.suppkey) ORDER BY suppkey;";
    CHECK(rows_of(db, q) == rows_t{{"10"}, {"10"}});
    CHECK(has_line(plan_of(db, q), "Hash Join"));
}

TEST_CASE("integration::cpp::q20_two_key_scalar::null_keys_and_the_left_null_extension") {
    session_sql::fixture_t db("test_q20_two_key_scalar/nulls");
    seed(db);
    // A NULL in either outer key never equals a group key; the inner NULL-keyed group (NULL,10)
    // matches nothing. Every unmatched outer row survives the join as a NULL extension and the
    // comparison drops it — seven of the nine rows see a NULL scalar.
    const std::string q = std::string{"SELECT COUNT(*) FROM supply s WHERE "} + scalar_two_key + " IS NULL;";
    CHECK(rows_of(db, q) == rows_t{{"7"}});
}

TEST_CASE("integration::cpp::q20_two_key_scalar::an_empty_build_side_answers_all_null") {
    session_sql::fixture_t db("test_q20_two_key_scalar/empty");
    seed(db);
    // The body filter empties the aggregate; every comparison is NULL and no row survives.
    const std::string q = "SELECT suppkey FROM supply s WHERE s.qty > (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE l.partkey = s.partkey AND l.suppkey = s.suppkey AND l.flag = 99) "
                          "ORDER BY suppkey;";
    CHECK(rows_of(db, q).empty());
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_single_key_stays_on_its_own_hash_path") {
    session_sql::fixture_t db("test_q20_two_key_scalar/single_key");
    seed(db);
    // One correlation key: the plain single-eq hash path that already worked.
    const std::string q = "SELECT suppkey FROM supply s WHERE s.qty > (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE l.suppkey = s.suppkey) ORDER BY suppkey;";
    CHECK(rows_of(db, q) == rows_t{{"10"}});
    CHECK(has_line(plan_of(db, q), "Hash Join"));
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_non_aggregated_scalar_keeps_single_match") {
    session_sql::fixture_t db("test_q20_two_key_scalar/single_match");
    seed(db);
    // Without an aggregate the sub-query must return at most one row per outer row: suppkey 10 with
    // partkey 2 matches the single lots row 8; zero matches answer NULL and drop the row.
    const std::string q = "SELECT suppkey FROM supply s WHERE s.partkey = 2 AND s.qty = "
                          "(SELECT l.qty FROM lots l WHERE l.partkey = s.partkey AND l.suppkey = s.suppkey) "
                          "ORDER BY suppkey;";
    CHECK(rows_of(db, q) == rows_t{{"10"}});
    // Two candidate rows for one outer row is SQL's scalar-subquery error, on the hash path too.
    const std::string two = "SELECT COUNT(*) FROM supply s WHERE s.partkey = 1 AND s.qty = "
                            "(SELECT l.qty FROM lots l WHERE l.partkey = s.partkey AND l.suppkey = s.suppkey);";
    const auto too_many = db.refused(any(), two);
    INFO("error: " << too_many.what);
    CHECK(too_many.type == core::error_code_t::cardinality_violation);
    CHECK(too_many.what == std::string_view{"more than one row returned by a subquery used as an expression"});
}

TEST_CASE("integration::cpp::q20_two_key_scalar::an_empty_build_side_keeps_the_left_null_extension") {
    session_sql::fixture_t db("test_q20_two_key_scalar/empty_build");
    seed(db);
    // The emptied body empties the BUILD side (the wrapper's grouped aggregate yields zero chunks);
    // the LEFT join must still null-extend all nine rows — visible because the query asks for the
    // NULLs themselves, not for the comparison the emptiness already answers.
    const std::string q = "SELECT COUNT(*) FROM supply s WHERE (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE l.partkey = s.partkey AND l.suppkey = s.suppkey AND l.flag = 99) IS NULL;";
    CHECK(rows_of(db, q) == rows_t{{"9"}});
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_plain_left_join_with_two_eqs_hashes_too") {
    session_sql::fixture_t db("test_q20_two_key_scalar/plain_left");
    seed(db);
    // The FROM-level form: a plain LEFT JOIN whose ON is the same two-eq conjunction. DuckDB keeps
    // every outer row (null qty when no group matches) — three matched rows plus seven extensions.
    const std::string q = "SELECT CAST(s.suppkey AS TEXT), CAST(l.qty AS TEXT) FROM supply s "
                          "LEFT JOIN lots l ON l.partkey = s.partkey AND l.suppkey = s.suppkey "
                          "ORDER BY 1, 2;";
    auto cursor = db.ok(any(), q);
    std::vector<std::string> cells;
    for (const auto& chunk : cursor->chunks()) {
        for (std::uint64_t row = 0; row < chunk.size(); ++row) {
            const auto cell = [&](std::uint64_t column) -> std::string {
                return chunk.data[column].is_null(row) ? std::string{"null"}
                                                       : std::string{chunk.data[column].get_value<std::string_view>(row)};
            };
            cells.push_back(cell(0) + ":" + cell(1));
        }
    }
    std::sort(cells.begin(), cells.end());
    CHECK(cells == std::vector<std::string>{"10:12", "10:8", "10:8", "20:null", "30:null", "40:null",
                                            "50:null", "60:null", "80:null", "null:null"});
    const auto plan = plan_of(db, q);
    INFO(joined(plan));
    CHECK(has_line(plan, "Hash Join"));
    CHECK_FALSE(has_line(plan, "Nested Loop"));
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_computed_outer_key_stays_on_the_nested_loop") {
    session_sql::fixture_t db("test_q20_two_key_scalar/computed_key");
    seed(db);
    // ABS(s.suppkey) is not a bare column: the composite rule takes bare keys only (an expression
    // operand reached the old check through operand_input's expression walk), so the shape keeps
    // the nested loop — the rows are the same as the bare correlation (suppkeys are positive).
    const std::string q = "SELECT suppkey FROM supply s WHERE s.qty > (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE l.partkey = s.partkey AND l.suppkey = ABS(s.suppkey)) ORDER BY suppkey;";
    CHECK(rows_of(db, q) == rows_t{{"10"}, {"10"}});
    CHECK_FALSE(has_line(plan_of(db, q), "Hash Join"));
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_non_equality_correlation_keeps_the_old_path") {
    session_sql::fixture_t db("test_q20_two_key_scalar/mixed");
    seed(db);
    // `l.qty > s.qty` cannot become join keys at all (DuckDB answers suppkey 50): the statement
    // keeps its pre-existing refusal instead of a silent composite rewrite.
    const std::string q = "SELECT suppkey FROM supply s WHERE s.qty > (SELECT 0.5 * SUM(l.qty) FROM lots l "
                          "WHERE l.partkey = s.partkey AND l.qty > s.qty) ORDER BY suppkey;";
    (void)db.refused(any(), q);
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_left_over_an_empty_table_keeps_every_row") {
    session_sql::fixture_t db("test_q20_two_key_scalar/empty_table");
    seed(db);
    // The build side is a bare scan of a table with zero rows: whatever the scan's operator_data
    // holds (a typed empty chunk or none), the LEFT must keep all nine rows null-extended.
    db.ok(any(), "CREATE TABLE empty_lots (partkey BIGINT, suppkey BIGINT, qty BIGINT);");
    const std::string q = "SELECT COUNT(*) FROM supply s LEFT JOIN empty_lots l "
                          "ON l.partkey = s.partkey AND l.suppkey = s.suppkey;";
    CHECK(rows_of(db, q) == rows_t{{"9"}});
}

TEST_CASE("integration::cpp::q20_two_key_scalar::a_computed_key_stays_on_the_nested_loop") {
    session_sql::fixture_t db("test_q20_two_key_scalar/computed_key_nl");
    seed(db);
    // The composite rule takes BARE keys only: a computed equality (`*2` on both sides) keeps the
    // nested loop (the rows are the same as the bare composite).
    const std::string q = "SELECT COUNT(*) FROM supply s LEFT JOIN lots l "
                          "ON l.partkey = s.partkey AND l.suppkey * 2 = s.suppkey * 2;";
    CHECK(rows_of(db, q) == rows_t{{"10"}});
    CHECK_FALSE(has_line(plan_of(db, q), "Hash Join"));
}

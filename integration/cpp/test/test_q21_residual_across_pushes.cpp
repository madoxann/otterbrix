// The residual mask of a hash semi/anti is valid for one probe row of one probe batch only: the probe
// row index restarts in every input chunk, so a mask cached across push() calls could answer a later
// row with an earlier row's residual. Two probe batches whose only key-equal row sits at the same local
// index must be evaluated independently — one TRUE, one FALSE. Empty build and a UNKNOWN residual keep
// SQL's answers as well.

#include "session_sql_fixture.hpp"

#include <string>

using rows_t = std::vector<std::vector<std::string>>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // p(id, orderkey, flag): 2048 rows, so the probe runs in two batches of 1024. Only id 5 (batch 1)
    // and id 1029 (batch 2) match b.orderkey; their flags differ, and each sits at local index 5.
    void probe_and_build(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE p (id BIGINT, orderkey BIGINT, flag BIGINT);");
        db.ok(any(), "CREATE TABLE b (orderkey BIGINT, flag BIGINT);");
        std::string values;
        for (long id = 0; id < 2048; ++id) {
            const long orderkey = (id == 5 || id == 1029) ? 1 : 2;
            const long flag = id == 5 ? 1 : 0;
            values += (values.empty() ? "(" : ", (") + std::to_string(id) + ", " + std::to_string(orderkey) + ", " +
                      std::to_string(flag) + ")";
        }
        db.ok(any(), "INSERT INTO p (id, orderkey, flag) VALUES " + values + ";");
        db.ok(any(), "INSERT INTO b (orderkey, flag) VALUES (1, 1);");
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
        return rows;
    }

} // namespace

TEST_CASE("integration::cpp::q21_residual_across_pushes::a_later_batch_does_not_reuse_an_earlier_mask") {
    session_sql::fixture_t db("test_q21_residual_across_pushes/mask");
    probe_and_build(db);
    const std::string exists = "EXISTS (SELECT 1 FROM b WHERE b.orderkey = p.orderkey AND b.flag = p.flag)";
    // Only id 5 passes (flag 1 = 1); id 1029 has the same local index and key but flag 0.
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE " + exists + ";") == rows_t{{"1"}});
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE NOT " + exists + ";") == rows_t{{"2047"}});
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE id = 1029 AND NOT " + exists + ";") == rows_t{{"1"}});
}

TEST_CASE("integration::cpp::q21_residual_across_pushes::empty_build_and_unknown_residual") {
    session_sql::fixture_t db("test_q21_residual_across_pushes/empty");
    probe_and_build(db);
    const std::string exists = "EXISTS (SELECT 1 FROM b WHERE b.orderkey = p.orderkey AND b.flag = p.flag)";
    db.ok(any(), "DELETE FROM b;");
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE " + exists + ";") == rows_t{{"0"}});
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE NOT " + exists + ";") == rows_t{{"2048"}});
    // A NULL flag in the build side makes the residual UNKNOWN, which is not TRUE: no match either way.
    db.ok(any(), "INSERT INTO b (orderkey, flag) VALUES (1, NULL);");
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE " + exists + ";") == rows_t{{"0"}});
    CHECK(rows_of(db, "SELECT count(*) FROM p WHERE NOT " + exists + ";") == rows_t{{"2048"}});
}

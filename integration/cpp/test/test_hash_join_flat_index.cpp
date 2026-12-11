// The hash join index over the build side: one key with MANY rows (thousands of duplicates on
// one hash), a build over many chunks, and collisions of distinct keys are all answered by the
// same key-verified walk. Answers are DuckDB 1.5.5 semantics measured on this seed (2026-12-10);
// the test pins the invariant table the flat index must keep while replacing the multimap.
#include "session_sql_fixture.hpp"

#include <algorithm>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    void seed(session_sql::fixture_t& db) {
        // 4096 rows of ONE key (a big build over several chunks, all on one hash), plus two
        // colliding-key rows (hash collisions of distinct keys are verified by typed equality).
        db.ok(any(), "CREATE TABLE build_side (k BIGINT, v BIGINT);");
        db.ok(any(), "INSERT INTO build_side VALUES (7, 1), (7, 2), (7, 3), (7, 4);");
        for (const char* step : {"4", "8", "16", "32", "64", "128", "256", "512", "1024", "2048"}) {
            db.ok(any(), std::string{"INSERT INTO build_side SELECT k, v + "} + step + " FROM build_side;");
        }
        db.ok(any(), "INSERT INTO build_side VALUES (8, 100), (9, 200);");
        db.ok(any(), "CREATE TABLE probe_side (k BIGINT, tag BIGINT);");
        db.ok(any(), "INSERT INTO probe_side VALUES (7, 1), (8, 2), (9, 3), (NULL, 4), (7, 5);");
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

} // namespace

TEST_CASE("integration::cpp::hash_join_flat_index::many_duplicates_of_one_key_over_many_chunks") {
    session_sql::fixture_t db("test_hash_join_flat/many");
    seed(db);
    // 4096 rows of key 7; two probe rows with key 7 cross them all: 8192 pairs.
    CHECK(rows_of(db, "SELECT COUNT(*) FROM probe_side p, build_side b WHERE p.k = b.k;") ==
          rows_t{{"8194"}}); // 4096 x 2 of key 7 + one each of 8 and 9
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe_side p WHERE EXISTS (SELECT 1 FROM build_side b WHERE b.k = p.k);")
              == rows_t{{"4"}});
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe_side p WHERE NOT EXISTS (SELECT 1 FROM build_side b WHERE b.k = p.k);")
              == rows_t{{"1"}}); // the NULL key only
    // LEFT keeps the NULL-key probe row NULL-padded; every other row matches.
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe_side p LEFT JOIN build_side b ON p.k = b.k;")
              == rows_t{{"8195"}});
    // Anti against an empty candidate set: every probe row survives.
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe_side p WHERE NOT EXISTS "
                  "(SELECT 1 FROM build_side b WHERE b.k = p.k AND b.v = 12345);")
              == rows_t{{"5"}});
    // Distinct keys collide in the hash space but verify by typed equality.
    CHECK(rows_of(db, "SELECT tag, v FROM probe_side p, build_side b WHERE p.k = b.k AND b.v IN (100, 200);") ==
          rows_t{{"1", "100"}, {"1", "200"}, {"2", "100"}, {"3", "200"}, {"5", "100"}, {"5", "200"}});
}

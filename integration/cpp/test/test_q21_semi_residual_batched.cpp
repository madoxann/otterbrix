// A+ (Q21): the semi/anti residual is evaluated over DENSE batches of the verified key-equal
// pairs of one probe chunk — one residual_graph_->process per dense chunk of up to the vector
// capacity — instead of once per (probe row, build chunk) over the WHOLE build chunk. The
// answers below are the SQL-semantics invariants of the old path (they must not move); the
// process-call counter is the red/green of the batching itself: a probe of 1025 rows whose key
// matches two build rows in one chunk used to cost 1025 process calls (one per row), the dense
// batch costs 2-3.
#include "session_sql_fixture.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

using rows_t = std::vector<std::vector<std::string>>;

// Provided by operator_hash_join.cpp (added with the A+ implementation; the test does not link
// before that, which is its red state).
extern "C" std::uint64_t otterbrix_debug_residual_process_calls();

namespace {

    otterbrix::session_id_t any() { return otterbrix::session_id_t(); }

    // big(orderkey, suppkey): 4096 rows, keys 0..4095, suppkey 10 + key % 2 — the two same-key
    // rows of every key live in DIFFERENT build chunks for keys far apart; key 5000 has exactly
    // two rows (suppkeys 10 and 11); key 6000 has one NULL-suppkey row.
    void big(session_sql::fixture_t& db) {
        db.ok(any(), "CREATE TABLE big (orderkey BIGINT, suppkey BIGINT);");
        db.ok(any(), "INSERT INTO big VALUES (0, 10), (1, 11), (2, 10), (3, 11);");
        for (const char* step : {"4", "8", "16", "32", "64", "128", "256", "512", "1024", "2048"}) {
            db.ok(any(), std::string{"INSERT INTO big SELECT orderkey + "} + step + ", suppkey FROM big;");
        }
        db.ok(any(), "INSERT INTO big VALUES (5000, 10), (5000, 11), (6000, NULL), (1, 10), (4090, 11);");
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

    std::string plan_of(session_sql::fixture_t& db, const std::string& sql) {
        auto cursor = db.ok(any(), "EXPLAIN " + sql);
        std::string out;
        for (const auto& chunk : cursor->chunks()) {
            for (std::uint64_t row = 0; row < chunk.size(); ++row) {
                out += chunk.get_value<std::string_view>(0, row);
                out += '\n';
            }
        }
        return out;
    }

    const char* const exists =
        "SELECT orderkey FROM big l1 WHERE {gate} AND EXISTS "
        "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey)";
    const char* const not_exists =
        "SELECT orderkey FROM big l1 WHERE {gate} AND NOT EXISTS "
        "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey)";

    std::string with_gate(const char* shape, const char* gate) {
        std::string q{shape};
        return q.replace(q.find("{gate}"), 6, gate);
    }

} // namespace

TEST_CASE("integration::cpp::q21_residual_batched::matches_spread_over_build_chunks_answer_the_same") {
    session_sql::fixture_t db("test_q21_batched/spread");
    big(db);
    // Keys 1 and 4090 each gained a second, opposite-suppkey row in a LATER build chunk; both
    // base rows and both late rows of the two keys pass (four probe rows in total).
    CHECK(rows_of(db, with_gate(exists, "l1.orderkey IN (1, 4090)")) ==
          rows_t{{"1"}, {"1"}, {"4090"}, {"4090"}});
    CHECK(rows_of(db, with_gate(not_exists, "l1.orderkey IN (1, 4090)")).empty());
}

TEST_CASE("integration::cpp::q21_residual_batched::more_pairs_than_one_chunk_splits_into_dense_batches") {
    session_sql::fixture_t db("test_q21_batched/split");
    big(db);
    db.ok(any(), "CREATE TABLE probe2 (orderkey BIGINT, suppkey BIGINT);");
    db.ok(any(), "INSERT INTO probe2 VALUES (5000, 10);");
    for (int i = 0; i < 10; ++i) {
        db.ok(any(), "INSERT INTO probe2 SELECT orderkey, suppkey FROM probe2;");
    }
    db.ok(any(), "INSERT INTO probe2 VALUES (5000, 10);"); // 1025 rows, key 5000 x 2 build rows = 2050 pairs
    const auto before = otterbrix_debug_residual_process_calls();
    auto cursor = db.ok(any(),
                         "SELECT COUNT(*) FROM probe2 l1 WHERE EXISTS "
                         "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);");
    const auto after = otterbrix_debug_residual_process_calls();
    std::vector<std::string> count;
    for (const auto& chunk : cursor->chunks()) {
        for (std::uint64_t row = 0; row < chunk.size(); ++row) {
            count.push_back(std::to_string(chunk.data[0].get_value<std::int64_t>(row)));
        }
    }
    CHECK(count == std::vector<std::string>{"1025"}); // every row's partner qualifies
    INFO("residual process calls: " << (after - before));
    CHECK((after - before) <= 4); // dense batches: ceil(2050 / capacity) + slack, not one per row
}

TEST_CASE("integration::cpp::q21_residual_batched::several_probe_chunks_null_keys_and_null_residual") {
    session_sql::fixture_t db("test_q21_batched/logic");
    big(db);
    db.ok(any(), "CREATE TABLE probe3 (orderkey BIGINT, suppkey BIGINT);");
    db.ok(any(), "INSERT INTO probe3 VALUES (0, 10), (1, 11);");
    for (int i = 0; i < 11; ++i) { // 4096 rows over several probe chunks
        db.ok(any(), "INSERT INTO probe3 SELECT orderkey, suppkey FROM probe3;");
    }
    db.ok(any(), "INSERT INTO probe3 VALUES (NULL, 10), (6000, 10);"); // a NULL key; the NULL-residual key
    // The NULL key matches nothing: EXISTS drops it, NOT EXISTS keeps it.
    {
        const std::string q =
            "SELECT COUNT(*) FROM probe3 l1 WHERE l1.orderkey IS NULL AND EXISTS "
            "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);";
        INFO(plan_of(db, q));
        CHECK(rows_of(db, q) == rows_t{{"0"}});
    }
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe3 l1 WHERE l1.orderkey IS NULL AND NOT EXISTS "
                  "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);")
              == rows_t{{"1"}});
    // Key 6000's only build row has a NULL suppkey: the residual is UNKNOWN, so EXISTS keeps
    // nothing and NOT EXISTS keeps the row.
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe3 l1 WHERE l1.orderkey = 6000 AND EXISTS "
                  "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);")
              == rows_t{{"0"}});
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe3 l1 WHERE l1.orderkey = 6000 AND NOT EXISTS "
                  "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);")
              == rows_t{{"1"}});
    // The doubled probe rows are keys 0 and 1; only key 1 has an opposite-suppkey partner.
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM probe3 l1 WHERE l1.orderkey IS NOT NULL AND l1.orderkey < 4096 AND "
                  "EXISTS (SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);")
              == rows_t{{"2048"}});
}

TEST_CASE("integration::cpp::q21_residual_batched::an_empty_build_side_and_an_empty_probe") {
    session_sql::fixture_t db("test_q21_batched/empty");
    big(db);
    // No build candidate ever passes the right-side filter: NOT EXISTS keeps every probe row.
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM big l1 WHERE l1.orderkey < 3 AND NOT EXISTS "
                  "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey = 999);")
              == rows_t{{"4"}}); // keys 0, 1, 2 plus key 1's late second row
    CHECK(rows_of(db,
                  "SELECT COUNT(*) FROM big l1 WHERE 1 = 0 AND EXISTS "
                  "(SELECT 1 FROM big l2 WHERE l2.orderkey = l1.orderkey AND l2.suppkey <> l1.suppkey);")
              == rows_t{{"0"}});
}

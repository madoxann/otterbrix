#include "integration_fixture_path.hpp"
#include "test_config.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// Проба покрытия TPC-H на CPU-пути: загружает SF из каталога .tbl, исполняет тексты запросов q<N>.sql (и
// q<N>.otterbrix.sql — вариант под диалект, если он есть) и пишет по каждому файл <out>/q<N>.<вариант>.tsv:
//   status <ok|error> <мс> <текст ошибки>
//   <имена колонок>
//   <строки: ячейки "<тип>:<значение>">
// Ничего не утверждает: сверку с DuckDB делает compare.py. Источник — ~/dip-gpu/research/tpc-h/harness.
//
// Окружение: TPCH_DATA — каталог .tbl (первая строка — заголовок download_data.sh), TPCH_TEXTS — каталог текстов
// (gen_queries.py), TPCH_OUT — куда писать, TPCH_ONLY — номера через запятую (по умолчанию все 22).
namespace {

    struct table_t {
        const char* name;
        const char* ddl;
        const char* kinds; // n — число как есть, s — текст, d — дата
    };

    const std::vector<table_t>& tables() {
        static const std::vector<table_t> all = {
            {"region", "r_regionkey INT, r_name TEXT, r_comment TEXT", "nss"},
            {"nation", "n_nationkey INT, n_name TEXT, n_regionkey INT, n_comment TEXT", "nsns"},
            {"supplier",
             "s_suppkey INT, s_name TEXT, s_address TEXT, s_nationkey INT, s_phone TEXT, s_acctbal DECIMAL(15,2), "
             "s_comment TEXT",
             "nssnsns"},
            {"part",
             "p_partkey INT, p_name TEXT, p_mfgr TEXT, p_brand TEXT, p_type TEXT, p_size INT, p_container TEXT, "
             "p_retailprice DECIMAL(15,2), p_comment TEXT",
             "nssssnsns"},
            {"partsupp", "ps_partkey INT, ps_suppkey INT, ps_availqty INT, ps_supplycost DECIMAL(15,2), ps_comment TEXT",
             "nnnns"},
            {"customer",
             "c_custkey INT, c_name TEXT, c_address TEXT, c_nationkey INT, c_phone TEXT, c_acctbal DECIMAL(15,2), "
             "c_mktsegment TEXT, c_comment TEXT",
             "nssnsnss"},
            {"orders",
             "o_orderkey INT, o_custkey INT, o_orderstatus TEXT, o_totalprice DECIMAL(15,2), o_orderdate DATE, "
             "o_orderpriority TEXT, o_clerk TEXT, o_shippriority INT, o_comment TEXT",
             "nnsndssns"},
            {"lineitem",
             "l_orderkey INT, l_partkey INT, l_suppkey INT, l_linenumber INT, l_quantity DECIMAL(15,2), "
             "l_extendedprice DECIMAL(15,2), l_discount DECIMAL(15,2), l_tax DECIMAL(15,2), l_returnflag TEXT, "
             "l_linestatus TEXT, l_shipdate DATE, l_commitdate DATE, l_receiptdate DATE, l_shipinstruct TEXT, "
             "l_shipmode TEXT, l_comment TEXT",
             "nnnnnnnnssdddsss"},
        };
        return all;
    }

    std::string env(const char* name) {
        const char* value = std::getenv(name);
        return value ? value : "";
    }

    std::string sql_text(const std::string& field) {
        std::string out = "'";
        for (char c : field) {
            out += c;
            if (c == '\'') {
                out += '\'';
            }
        }
        return out + "'";
    }

    std::string tuple_of(const std::string& line, const std::string& kinds) {
        std::stringstream fields(line);
        std::string field;
        std::string out = "(";
        for (size_t i = 0; i < kinds.size(); ++i) {
            if (!std::getline(fields, field, '|')) {
                return {};
            }
            out += i == 0 ? "" : ", ";
            out += kinds[i] == 'n' ? field : kinds[i] == 'd' ? "DATE " + sql_text(field) : sql_text(field);
        }
        return out + ")";
    }

    std::string error_of(otterbrix::wrapper_dispatcher_t* d, const std::string& sql) {
        auto c = d->execute_sql(otterbrix::session_id_t(), sql);
        return c->is_error() ? std::string(c->get_error().what) : std::string{};
    }

    // Rows per INSERT: TPCH_BATCH overrides the reproducible default of 500 (SF 10/30 load throughput).
    std::size_t batch_rows() {
        const char* value = std::getenv("TPCH_BATCH");
        if (!value) {
            return 500;
        }
        const long parsed = std::strtol(value, nullptr, 10);
        return parsed > 0 ? static_cast<std::size_t>(parsed) : std::size_t{500};
    }

    std::string load_all(otterbrix::wrapper_dispatcher_t* d, const std::string& dir) {
        const std::size_t batch = batch_rows();
        for (const auto& table : tables()) {
            if (auto e = error_of(d, std::string("CREATE TABLE ") + table.name + " (" + table.ddl + ");"); !e.empty()) {
                return std::string(table.name) + ": " + e;
            }
            std::ifstream file(dir + "/" + table.name + ".tbl");
            if (!file.is_open()) {
                return "no data file " + dir + "/" + table.name + ".tbl";
            }
            std::string line;
            std::getline(file, line); // заголовок download_data.sh
            while (true) {
                std::string values;
                size_t rows = 0;
                while (rows < batch && std::getline(file, line)) {
                    if (auto tuple = tuple_of(line, table.kinds); !tuple.empty()) {
                        values += (rows == 0 ? "" : ", ") + tuple;
                        ++rows;
                    }
                }
                if (rows == 0) {
                    break;
                }
                if (auto e = error_of(d, std::string("INSERT INTO ") + table.name + " VALUES " + values + ";");
                    !e.empty()) {
                    return std::string(table.name) + ": " + e;
                }
            }
        }
        return {};
    }

    std::string flat(std::string text) {
        for (char& c : text) {
            if (c == '\t' || c == '\n' || c == '\r') {
                c = ' ';
            }
        }
        return text;
    }

    // Ячейка как "<тип>:<значение>"; DECIMAL — масштабированное целое с шириной и масштабом, дата — дни от 2000-01-01.
    std::string cell(const components::cursor::cursor_t_ptr& c, uint64_t column, uint64_t row) {
        using components::types::logical_type;
        const auto& type = c->type_data()[column];
        if (auto null = c->is_null(column, row); null.has_error() || null.value()) {
            return null.has_error() ? "ERR:is_null" : "NULL";
        }
        char buffer[64];
        const auto integer = [&](auto tag, const char* prefix) -> std::string {
            auto value = c->template get<decltype(tag)>(column, row);
            return value.has_error() ? std::string("ERR:") + prefix : prefix + std::to_string(value.value());
        };
        switch (type.type()) {
            case logical_type::BOOLEAN: {
                auto value = c->get<bool>(column, row);
                return value.has_error() ? "ERR:bool" : value.value() ? "bool:true" : "bool:false";
            }
            case logical_type::TINYINT:
                return integer(int8_t{}, "i8:");
            case logical_type::SMALLINT:
                return integer(int16_t{}, "i16:");
            case logical_type::INTEGER:
                return integer(int32_t{}, "i32:");
            case logical_type::BIGINT:
                return integer(int64_t{}, "i64:");
            case logical_type::UBIGINT:
                return integer(uint64_t{}, "u64:");
            case logical_type::FLOAT: {
                auto value = c->get<float>(column, row);
                if (value.has_error()) {
                    return "ERR:f32";
                }
                std::snprintf(buffer, sizeof(buffer), "f32:%.9g", static_cast<double>(value.value()));
                return buffer;
            }
            case logical_type::DOUBLE: {
                auto value = c->get<double>(column, row);
                if (value.has_error()) {
                    return "ERR:f64";
                }
                std::snprintf(buffer, sizeof(buffer), "f64:%.17g", value.value());
                return buffer;
            }
            case logical_type::STRING_LITERAL:
            case logical_type::TEXT: {
                auto value = c->get<std::string_view>(column, row);
                return value.has_error() ? "ERR:str" : "str:" + flat(std::string(value.value()));
            }
            case logical_type::DATE: {
                auto value = c->get<core::date::date_t>(column, row);
                return value.has_error() ? "ERR:date" : "date:" + std::to_string(value.value().value.count());
            }
            case logical_type::TIMESTAMP: {
                auto value = c->get<core::date::timestamp_t>(column, row);
                return value.has_error() ? "ERR:ts" : "ts:" + std::to_string(value.value().value.count());
            }
            case logical_type::DECIMAL: {
                auto value = c->get<components::types::int128_t>(column, row);
                if (value.has_error()) {
                    return "ERR:dec";
                }
                const auto* decimal = type.extension_as<components::types::decimal_logical_type_extension>();
                std::ostringstream out;
                out << "dec(" << int{decimal->width()} << "," << int{decimal->scale()} << "):" << value.value();
                return out.str();
            }
            default:
                return "ERR:type#" + std::to_string(static_cast<int>(type.type()));
        }
    }

    std::vector<std::string> statements(const std::string& text) {
        std::vector<std::string> out;
        std::stringstream in(text);
        std::string piece;
        while (std::getline(in, piece, ';')) {
            if (piece.find_first_not_of(" \t\r\n") != std::string::npos) {
                out.push_back(piece + ";");
            }
        }
        return out;
    }

    bool returns_rows(const std::string& statement) {
        auto start = statement.find_first_not_of(" \t\r\n");
        auto word = statement.substr(start, 6);
        for (char& c : word) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return word == "select";
    }

    // Все предложения текста по порядку; строки отдаёт то, что начинается с SELECT.
    void probe(otterbrix::wrapper_dispatcher_t* d, const std::string& text, const std::filesystem::path& out) {
        std::ostringstream body;
        std::string error;
        const auto start = std::chrono::steady_clock::now();
        for (const auto& statement : statements(text)) {
            auto c = d->execute_sql(otterbrix::session_id_t(), statement);
            if (c->is_error()) {
                error = c->get_error().what;
                break;
            }
            if (!returns_rows(statement)) {
                continue;
            }
            for (uint64_t column = 0; column < c->type_data().size(); ++column) {
                body << (column == 0 ? "" : "\t") << flat(std::string(c->type_data()[column].alias()));
            }
            body << "\n";
            for (uint64_t row = 0; row < c->size(); ++row) {
                for (uint64_t column = 0; column < c->type_data().size(); ++column) {
                    body << (column == 0 ? "" : "\t") << cell(c, column, row);
                }
                body << "\n";
            }
        }
        const auto ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::ofstream file(out);
        file << "status\t" << (error.empty() ? "ok" : "error") << "\t" << ms << "\t" << flat(error) << "\n";
        if (error.empty()) {
            file << body.str();
        }
    }

    std::vector<int> selected() {
        std::vector<int> out;
        std::stringstream in(env("TPCH_ONLY"));
        std::string item;
        while (std::getline(in, item, ',')) {
            out.push_back(std::stoi(item));
        }
        if (out.empty()) {
            for (int q = 1; q <= 22; ++q) {
                out.push_back(q);
            }
        }
        return out;
    }

} // namespace

TEST_CASE("tpch::cpu::probe") {
    const std::filesystem::path texts = env("TPCH_TEXTS");
    const std::filesystem::path out = env("TPCH_OUT");
    REQUIRE(!texts.empty());
    REQUIRE(!out.empty());
    std::filesystem::create_directories(out);

    auto config = test_helpers::make_test_config(integration_fixture_path("tpch/probe"));
    test_spaces space(config);
    auto* d = space.dispatcher();

    const auto start = std::chrono::steady_clock::now();
    const auto loaded = load_all(d, env("TPCH_DATA"));
    std::ofstream(out / "load.txt")
        << (loaded.empty() ? "ok" : loaded) << "\t"
        << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() << " ms\n";
    REQUIRE(loaded == "");

    for (int q : selected()) {
        for (const char* variant : {"", ".otterbrix"}) {
            const auto file = texts / ("q" + std::to_string(q) + variant + ".sql");
            if (!std::filesystem::exists(file)) {
                continue;
            }
            std::ifstream in(file);
            std::stringstream text;
            text << in.rdbuf();
            probe(d, text.str(), out / ("q" + std::to_string(q) + (*variant ? variant : ".std") + ".tsv"));
        }
    }
}

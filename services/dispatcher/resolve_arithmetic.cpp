#include "resolve_arithmetic.hpp"

#include <core/tracy/tracy.hpp>

#include <optional>

namespace services::dispatcher {

    using components::casts::cast_registry_t;
    using components::operators::operator_code;
    using components::operators::resolve_operator;
    using components::types::complex_logical_type;
    using components::types::logical_type;

    inline resolved_arithmetic_t not_defined() {
        return resolved_arithmetic_t{{}, {}, {}, {}, {complex_logical_type{logical_type::INVALID}}};
    }

    namespace {

        // Целый вход при DECIMAL участвует как DECIMAL ширины целого с нулевым масштабом: дробной точности он не
        // добавляет. HUGEINT уходит на общий путь — его собственная ширина уже 38.
        core::result_wrapper_t<std::optional<complex_logical_type>>
        as_decimal(std::pmr::memory_resource* resource, const complex_logical_type& type) {
            if (type.type() == logical_type::DECIMAL) {
                return std::optional<complex_logical_type>{type};
            }
            uint8_t width = 0;
            switch (type.type()) {
                case logical_type::TINYINT:
                    width = 3;
                    break;
                case logical_type::SMALLINT:
                    width = 5;
                    break;
                case logical_type::INTEGER:
                    width = 10;
                    break;
                case logical_type::BIGINT:
                    width = 19;
                    break;
                default:
                    return std::optional<complex_logical_type>{};
            }
            VALUE_OR_RETURN(auto decimal,
                            complex_logical_type::create_decimal(resource, width, 0));
            return std::optional<complex_logical_type>{std::move(decimal)};
        }

    } // namespace

    resolved_arithmetic_t resolve_arithmetic(std::pmr::memory_resource* resource,
                                             const cast_registry_t& registry,
                                             operator_code code,
                                             const complex_logical_type& lhs,
                                             const complex_logical_type& rhs) {
        OTB_ZONE_N("dispatcher::resolve_arithmetic");
        // Произведение держит масштабы обоих операндов: операнды идут при исходных масштабах, без приведения к
        // общему типу, результат выводит resolve_decimal_multiply. Целые без DECIMAL остаются целыми.
        if (code == operator_code::multiply &&
            (lhs.type() == logical_type::DECIMAL || rhs.type() == logical_type::DECIMAL)) {
            const auto left = as_decimal(resource, lhs);
            if (left.has_error()) {
                resolved_arithmetic_t refused;
                refused.error = left.error();
                return refused;
            }
            const auto right = as_decimal(resource, rhs);
            if (right.has_error()) {
                resolved_arithmetic_t refused;
                refused.error = right.error();
                return refused;
            }
            if (left.value().has_value() && right.value().has_value()) {
                auto product = components::operators::resolve_decimal_multiply(resource,
                                                                               *left.value(),
                                                                               *right.value());
                if (product.has_error()) {
                    resolved_arithmetic_t refused;
                    refused.error = product.error();
                    return refused;
                }
                // Целый операнд получает каст в свой DECIMAL(w, 0); дробные идут при исходном типе без каста.
                auto int_cast = [&registry](const complex_logical_type& source,
                                            const complex_logical_type& target) -> components::casts::cast_t {
                    if (source.type() == logical_type::DECIMAL) {
                        return {};
                    }
                    return registry.resolve(source, target, components::casts::cast_type::implicit)
                        .value_or(components::casts::cast_t{});
                };
                resolved_arithmetic_t out;
                out.lhs_cast = int_cast(lhs, *left.value());
                out.rhs_cast = int_cast(rhs, *right.value());
                out.lhs_target = *left.value();
                out.rhs_target = *right.value();
                out.op = product.value();
                return out;
            }
        }
        if (auto exact = resolve_operator(code, lhs, rhs)) {
            return resolved_arithmetic_t{{}, {}, lhs, rhs, *exact};
        }

        auto common = registry.find_best_common_type(lhs, rhs);
        if (!common.has_value()) {
            return not_defined();
        }

        auto unified = resolve_operator(code, common->type, common->type);
        if (!unified.has_value()) {
            return not_defined();
        }

        return resolved_arithmetic_t{std::move(common->left_cast),
                                     std::move(common->right_cast),
                                     common->type,
                                     common->type,
                                     *unified};
    }

    resolved_arithmetic_t
    resolve_arithmetic(std::pmr::memory_resource*, const cast_registry_t&, operator_code code,
                       const complex_logical_type& operand) {
        auto exact = resolve_operator(code, operand);
        if (!exact.has_value()) {
            return not_defined();
        }
        return resolved_arithmetic_t{{}, {}, operand, operand, *exact};
    }

} // namespace services::dispatcher

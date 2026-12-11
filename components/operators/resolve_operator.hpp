#pragma once

#include <components/operators/operator_code.hpp>
#include <components/types/types.hpp>
#include <core/result_wrapper.hpp>

#include <optional>

namespace components::operators {

    // TODO: include actual operator function
    struct resolved_operator_t {
        types::complex_logical_type result;
    };

    [[nodiscard]] std::optional<resolved_operator_t> resolve_operator(operator_code code,
                                                                      const types::complex_logical_type& operand);

    [[nodiscard]] std::optional<resolved_operator_t> resolve_operator(operator_code code,
                                                                      const types::complex_logical_type& lhs,
                                                                      const types::complex_logical_type& rhs);

    // Произведение двух DECIMAL: DECIMAL(min(38, w1+w2), s1+s2) с точным произведением масштабированных целых.
    // Обе стороны — DECIMAL; целый вход вызывающий приводит к DECIMAL(ширины целого, 0). Сумма масштабов сверх 38
    // непредставима и отказывает здесь же, класс numeric_value_out_of_range.
    [[nodiscard]] core::result_wrapper_t<resolved_operator_t>
    resolve_decimal_multiply(std::pmr::memory_resource* resource,
                             const types::complex_logical_type& lhs,
                             const types::complex_logical_type& rhs);

} // namespace components::operators
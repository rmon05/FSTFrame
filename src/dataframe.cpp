#include "dataframe.h"
#include "task_graph.h"
#include <functional>

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <limits>
#include <iterator>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace {

constexpr std::size_t parallel_grain = 64 * 1024;

// Values of the same type can be compared directly.
template <typename T>
std::partial_ordering compare_values(const T& left, const T& right) {
    return left <=> right;
}

// Avoid rounding int64 values to double before comparing mixed numeric types.
std::partial_ordering compare_values(std::int64_t integer, double floating) {
    constexpr double int64_lower_bound = static_cast<double>(std::numeric_limits<std::int64_t>::min());
    // int64 covers [-2^63, 2^63). Both bounds are exact doubles.
    constexpr double int64_upper_bound_exclusive = -int64_lower_bound;

    // NaN has no ordering relative to any integer.
    if (std::isnan(floating)) return std::partial_ordering::unordered;
    // Every int64 value is smaller than a float at or above the upper bound.
    if (floating >= int64_upper_bound_exclusive) return std::partial_ordering::less;
    // Every int64 value is greater than a float below the lower bound.
    if (floating < int64_lower_bound) return std::partial_ordering::greater;

    // The bounds checks make this cast safe; it discards the fractional part.
    const auto floating_integer_part = static_cast<std::int64_t>(floating);
    // A smaller integer part establishes the ordering without rounding the integer to double.
    if (integer < floating_integer_part) return std::partial_ordering::less;
    // A larger integer part likewise establishes the ordering exactly.
    if (integer > floating_integer_part) return std::partial_ordering::greater;
    // The integer parts match; the fractional part decides the ordering.
    return static_cast<double>(floating_integer_part) <=> floating;
}

std::partial_ordering compare_values(double left, std::int64_t right) {
    // Reverse the ordering because the floating operand is on the left.
    return 0 <=> compare_values(right, left);
}

template <typename Cell, typename Value>
constexpr bool is_comparison_valid() {
    constexpr bool cell_is_string = std::is_same_v<Cell, std::string>;
    constexpr bool value_is_string = std::is_same_v<Value, std::string>;
    return cell_is_string == value_is_string;
}

template <typename Cell, typename Value>
bool matches(const Cell& cell, const Value& value, CompareOp op) {
    // Invalid variant combinations must compile, but cannot compare their values.
    if constexpr (is_comparison_valid<Cell, Value>()) {
        const auto order = compare_values(cell, value);
        switch (op) {
            case CompareOp::Equal: return order == 0;
            case CompareOp::NotEqual: return order != 0;
            case CompareOp::Less: return order < 0;
            case CompareOp::LessEqual: return order <= 0;
            case CompareOp::Greater: return order > 0;
            case CompareOp::GreaterEqual: return order >= 0;
        }
        throw std::invalid_argument("Unknown comparison operator");
    } else {
        throw std::invalid_argument("Incompatible comparison types");
    }
}

#if defined(__aarch64__) && defined(__ARM_NEON)
template <CompareOp Op>
uint64x2_t compare_lanes(int64x2_t cells, int64x2_t value) {
    if constexpr (Op == CompareOp::Equal) return vceqq_s64(cells, value);
    if constexpr (Op == CompareOp::NotEqual) return veorq_u64(vceqq_s64(cells, value), vdupq_n_u64(UINT64_MAX));
    if constexpr (Op == CompareOp::Less) return vcltq_s64(cells, value);
    if constexpr (Op == CompareOp::LessEqual) return vcleq_s64(cells, value);
    if constexpr (Op == CompareOp::Greater) return vcgtq_s64(cells, value);
    if constexpr (Op == CompareOp::GreaterEqual) return vcgeq_s64(cells, value);
}

template <CompareOp Op>
uint64x2_t compare_lanes(float64x2_t cells, float64x2_t value) {
    if constexpr (Op == CompareOp::Equal) return vceqq_f64(cells, value);
    if constexpr (Op == CompareOp::NotEqual) return veorq_u64(vceqq_f64(cells, value), vdupq_n_u64(UINT64_MAX));
    if constexpr (Op == CompareOp::Less) return vcltq_f64(cells, value);
    if constexpr (Op == CompareOp::LessEqual) return vcleq_f64(cells, value);
    if constexpr (Op == CompareOp::Greater) return vcgtq_f64(cells, value);
    if constexpr (Op == CompareOp::GreaterEqual) return vcgeq_f64(cells, value);
}
#endif

template <typename Cell, CompareOp Op>
std::uint64_t numeric_mask(const std::vector<std::optional<Cell>>& column, Cell value,
                          std::size_t begin, std::size_t count, const std::size_t* indices) {
    std::uint64_t mask = 0;
    std::size_t lane = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    const auto broadcast = [&] {
        if constexpr (std::is_same_v<Cell, std::int64_t>) return vdupq_n_s64(value);
        else return vdupq_n_f64(value);
    }();
    for (; lane + 1 < count; lane += 2) {
        const auto& first = column[indices ? indices[begin + lane] : begin + lane];
        const auto& second = column[indices ? indices[begin + lane + 1] : begin + lane + 1];
        // Read optionals through their public API; never assume their physical layout.
        const Cell values[] = {first.value_or(Cell{}), second.value_or(Cell{})};
        const auto cells = [&] {
            if constexpr (std::is_same_v<Cell, std::int64_t>) return vld1q_s64(values);
            else return vld1q_f64(values);
        }();
        const auto compared = compare_lanes<Op>(cells, broadcast);
        mask |= (std::uint64_t(first.has_value()) & vgetq_lane_u64(compared, 0) & 1) << lane;
        mask |= (std::uint64_t(second.has_value()) & vgetq_lane_u64(compared, 1) & 1) << (lane + 1);
    }
#endif
    // Portable fallback and the final unpaired lane preserve the same comparisons.
    for (; lane < count; ++lane) {
        const auto& cell = column[indices ? indices[begin + lane] : begin + lane];
        if (cell && matches(*cell, value, Op)) mask |= std::uint64_t{1} << lane;
    }
    return mask;
}

bool is_valid_comparison_operator(CompareOp op) {
    switch (op) {
        case CompareOp::Equal:
        case CompareOp::NotEqual:
        case CompareOp::Less:
        case CompareOp::LessEqual:
        case CompareOp::Greater:
        case CompareOp::GreaterEqual:
            return true;
    }
    return false;
}

template <typename Cell>
DataFrame::Column aggregate_count(const std::vector<std::optional<Cell>>& column) {
    const auto count = std::count_if(column.begin(), column.end(), [](const auto& cell) {
        return cell.has_value();
    });
    return DataFrame::IntColumn{std::optional<std::int64_t>{static_cast<std::int64_t>(count)}};
}

template <typename Cell>
DataFrame::Column aggregate_min(const std::vector<std::optional<Cell>>& column) {
    std::optional<Cell> minimum; // Null if no non-null values exist.
    for (const auto& cell : column) {
        if (!cell) continue;
        if (!minimum || compare_values(*cell, *minimum) < 0) minimum = cell;
    }
    return std::vector<std::optional<Cell>>{minimum};
}

template <typename Cell>
DataFrame::Column aggregate_max(const std::vector<std::optional<Cell>>& column) {
    std::optional<Cell> maximum; // Null if no non-null values exist.
    for (const auto& cell : column) {
        if (!cell) continue;
        if (!maximum || compare_values(*cell, *maximum) > 0) maximum = cell;
    }
    return std::vector<std::optional<Cell>>{maximum};
}

template <typename Cell>
DataFrame::Column aggregate_sum(const std::vector<std::optional<Cell>>& column) {
    if constexpr (std::is_same_v<Cell, std::string>) {
        throw std::invalid_argument("Sum requires a numeric column");
    } else {
        Cell sum = 0;
        for (const auto& cell : column) {
            if (!cell) continue;
            if constexpr (std::is_same_v<Cell, std::int64_t>) {
                const bool exceeds_max = *cell > 0 && sum > std::numeric_limits<Cell>::max() - *cell;
                const bool below_min = *cell < 0 && sum < std::numeric_limits<Cell>::min() - *cell;
                if (exceeds_max || below_min) throw std::overflow_error("Integer Sum overflow");
            }
            sum += *cell;
            if constexpr (std::is_same_v<Cell, double>) {
                if (!std::isfinite(sum)) throw std::overflow_error("Floating Sum overflow");
            }
        }
        return std::vector<std::optional<Cell>>{sum};
    }
}

template <typename Cell>
DataFrame::Column aggregate_average(const std::vector<std::optional<Cell>>& column) {
    if constexpr (std::is_same_v<Cell, std::string>) {
        throw std::invalid_argument("Avg requires a numeric column");
    } else if constexpr (std::is_same_v<Cell, std::int64_t>) {
        const auto count = std::count_if(column.begin(), column.end(), [](const auto& cell) {
            return cell.has_value();
        });
        if (count == 0) return DataFrame::FloatColumn{std::nullopt};

        const auto divisor = static_cast<std::int64_t>(count);
        std::int64_t whole = 0;
        std::int64_t remainder = 0;
        for (const auto& cell : column) {
            if (!cell) continue;
            // Divide before adding: the quotient sum fits even when the raw sum would overflow.
            whole += *cell / divisor;
            const auto cell_remainder = *cell % divisor;
            // Carry full divisors into whole without overflowing the remainder sum.
            if (cell_remainder > 0 && remainder >= divisor - cell_remainder) {
                ++whole;
                remainder -= divisor - cell_remainder;
            } else if (cell_remainder < 0 && remainder <= -divisor - cell_remainder) {
                --whole;
                remainder += divisor + cell_remainder;
            } else {
                remainder += cell_remainder;
            }
        }
        // Keep integer cancellation exact until the final conversion to the floating result.
        const double average = static_cast<double>(whole)
            + static_cast<double>(remainder) / static_cast<double>(divisor);
        return DataFrame::FloatColumn{std::optional<double>{average}};
    } else {
        std::optional<double> average;
        std::size_t count = 0;
        for (const auto& cell : column) {
            if (!cell) continue;
            const double value = static_cast<double>(*cell);
            ++count;
            if (!average) {
                average = value;
            } else {
                // Update the mean without constructing a potentially overflowing sum.
                const double weight = 1.0 / static_cast<double>(count);
                average = std::lerp(*average, value, weight);
            }
        }
        return DataFrame::FloatColumn{average};
    }
}

} // namespace

DataFrame DataFrame::filter(const Predicate& predicate) const {
    return filter(FilterExpression(predicate));
}

DataFrame DataFrame::filter(const FilterExpression& expression) const {
    validate_expression(expression);
    DataFrame result = *this;
    result.plan_ = std::make_shared<const QueryNode>(FilterQuery{expression}, plan_);
    return result;
}

DataFrame DataFrame::select(const std::vector<std::string>& columns) const {
    std::unordered_set<std::string> names;
    std::vector<ColumnInfo> column_info;
    column_info.reserve(columns.size());
    for (const auto& name : columns) {
        const auto index = get_column_index(name);
        if (!names.insert(name).second) {
            throw std::invalid_argument("Duplicate selected column: " + name);
        }
        column_info.push_back(selected_column_info_[index]);
    }
    DataFrame result = *this;
    result.selected_column_info_ = std::move(column_info);
    result.plan_ = std::make_shared<const QueryNode>(SelectQuery{columns}, plan_);
    return result;
}

DataFrame DataFrame::aggregate(const std::string& column, AggregateFn function,
                               const std::string& output_name) const {
    const auto index = get_column_index(column);
    switch (function) {
        case AggregateFn::Count:
        case AggregateFn::Sum:
        case AggregateFn::Min:
        case AggregateFn::Max:
        case AggregateFn::Avg:
            break;
        default:
            throw std::invalid_argument("Unknown aggregate function");
    }
    const bool requires_numeric_column = function == AggregateFn::Sum || function == AggregateFn::Avg;
    const bool column_is_string = selected_column_info_[index].type == ColumnInfo::Type::String;
    if (requires_numeric_column && column_is_string) {
        throw std::invalid_argument("Sum and Avg require a numeric column");
    }
    const std::string aggregate_column_name = output_name.empty()
        ? get_default_name(column, function) : output_name;
    auto result_info = selected_column_info_[index];
    result_info.name = aggregate_column_name;
    result_info.storage_index = std::nullopt;
    if (function == AggregateFn::Count) result_info.type = ColumnInfo::Type::Int64;
    if (function == AggregateFn::Avg) result_info.type = ColumnInfo::Type::Float64;
    DataFrame result = *this;
    result.selected_column_info_ = {result_info};
    result.plan_ = std::make_shared<const QueryNode>(
        AggregateQuery{column, function, aggregate_column_name}, plan_);
    return result;
}

std::string DataFrame::get_default_name(const std::string& column, AggregateFn function) const {
    switch (function) {
        case AggregateFn::Count: return "count_" + column;
        case AggregateFn::Min: return "min_" + column;
        case AggregateFn::Max: return "max_" + column;
        case AggregateFn::Sum: return "sum_" + column;
        case AggregateFn::Avg: return "avg_" + column;
        default: throw std::invalid_argument("Unknown aggregate function");
    }
}

DataFrame DataFrame::limit(std::size_t count) const {
    DataFrame result = *this;
    result.plan_ = std::make_shared<const QueryNode>(LimitQuery{count}, plan_);
    return result;
}

DataFrame DataFrame::execute() const {
    DataFrame result = *this;
    result.plan_.reset();
    result.reset_selected_columns();

    const auto queries = query_plan(true);
    for (std::size_t begin = 0; begin < queries.size();) {
        if (const auto* aggregate = std::get_if<AggregateQuery>(&queries[begin])) {
            result.data_ = result.execute_query(*aggregate);
            ++begin;
        } else {
            auto end = begin;
            while (end < queries.size() && !std::holds_alternative<AggregateQuery>(queries[end])) ++end;
            const auto* next_aggregate = end < queries.size() ? std::get_if<AggregateQuery>(&queries[end]) : nullptr;
            result.data_ = result.execute_pipeline(
                std::span<const Query>(queries).subspan(begin, end - begin), next_aggregate);
            begin = end;
        }
        result.reset_selected_columns();
    }

    return result;
}

std::vector<DataFrame::Query> DataFrame::query_plan(bool optimized) const {
    std::vector<Query> queries;
    for (auto node = plan_; node; node = node->input) {
        queries.push_back(node->operation);
    }
    std::reverse(queries.begin(), queries.end());
    if (!optimized) return queries;

    queries = simplify_queries(std::move(queries));
    queries = schedule_queries(std::move(queries));
    return simplify_queries(std::move(queries));
}

std::vector<DataFrame::Query> DataFrame::schedule_queries(std::vector<Query> queries) const {
    if (queries.size() < 2) return queries;
    struct DependencyNode {
        std::vector<std::size_t> successors;
        std::size_t remaining_dependencies = 0;
    };
    std::vector<DependencyNode> dag(queries.size());
    const auto depend = [&](std::optional<std::size_t> before, std::size_t after) {
        if (before) {
            dag[*before].successors.push_back(after);
            ++dag[after].remaining_dependencies;
        }
    };
    std::optional<std::size_t> last_row_operation, last_selection, last_aggregate;
    std::unordered_map<std::string, std::size_t> last_read;
    auto available_columns = data_->names;
    for (std::size_t index = 0; index < queries.size(); ++index) {
        depend(last_aggregate, index);
        if (const auto* select = std::get_if<SelectQuery>(&queries[index])) {
            depend(last_selection, index);
            const std::unordered_set<std::string> kept(select->columns.begin(), select->columns.end());
            std::optional<std::size_t> last_conflict;
            for (const auto& name : available_columns) {
                if (kept.contains(name)) continue;
                if (const auto read = last_read.find(name); read != last_read.end()) {
                    if (!last_conflict || read->second > *last_conflict) last_conflict = read->second;
                    last_read.erase(read);
                }
            }
            // The row-operation chain also orders every earlier conflicting filter.
            depend(last_conflict, index);
            last_selection = index;
            available_columns = select->columns;
        } else if (const auto* filter = std::get_if<FilterQuery>(&queries[index])) {
            depend(last_row_operation, index);
            last_row_operation = index;
            const auto record_reads = [&](const auto& self, const FilterExpression& expression) -> void {
                if (expression.kind() == FilterExpression::Kind::Comparison) {
                    last_read[expression.predicate().column] = index;
                } else {
                    self(self, expression.left());
                    if (expression.kind() != FilterExpression::Kind::Not) self(self, expression.right());
                }
            };
            record_reads(record_reads, filter->expression);
        } else if (std::holds_alternative<LimitQuery>(queries[index])) {
            depend(last_row_operation, index);
            last_row_operation = index;
        } else {
            depend(last_row_operation, index);
            depend(last_selection, index);
            last_aggregate = index;
            last_row_operation.reset();
            last_selection.reset();
            last_read.clear();
            available_columns = {std::get<AggregateQuery>(queries[index]).output_name};
        }
    }

    // shortcut: static priorities; use measured costs/selectivity when choosing competing plans.
    const auto priority = [&](std::size_t index) -> std::tuple<int, std::size_t, std::size_t> {
        if (const auto* limit = std::get_if<LimitQuery>(&queries[index])) {
            return {0, limit->count, index};
        }
        if (const auto* select = std::get_if<SelectQuery>(&queries[index])) {
            return {1, select->columns.size(), index};
        }
        return {std::holds_alternative<FilterQuery>(queries[index]) ? 2 : 3, 0, index};
    };
    const auto later = [&](std::size_t left, std::size_t right) {
        return priority(left) > priority(right);
    };
    std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(later)> ready(later);
    for (std::size_t index = 0; index < dag.size(); ++index) {
        if (dag[index].remaining_dependencies == 0) ready.push(index);
    }

    std::vector<Query> scheduled;
    scheduled.reserve(queries.size());
    while (!ready.empty()) {
        const auto index = ready.top();
        ready.pop();
        scheduled.push_back(std::move(queries[index]));
        for (const auto successor : dag[index].successors) {
            if (--dag[successor].remaining_dependencies == 0) ready.push(successor);
        }
    }
    if (scheduled.size() != queries.size()) {
        throw std::logic_error("Cyclic query dependencies");
    }
    return scheduled;
}

std::vector<DataFrame::Query> DataFrame::simplify_queries(std::vector<Query> queries) {
    std::size_t output = 0;
    for (std::size_t input = 0; input < queries.size(); ++input) {
        auto& current = queries[input];
        if (output != 0) {
            auto& previous = queries[output - 1];
            if (std::holds_alternative<SelectQuery>(previous)
                && (std::holds_alternative<SelectQuery>(current)
                    || std::holds_alternative<AggregateQuery>(current))) {
                // Names and types were validated while constructing the original plan.
                previous = std::move(current);
                continue;
            }
            if (auto* left = std::get_if<FilterQuery>(&previous)) {
                if (const auto* right = std::get_if<FilterQuery>(&current)) {
                    previous = FilterQuery{left->expression & right->expression};
                    continue;
                }
            } else if (auto* left = std::get_if<LimitQuery>(&previous)) {
                if (const auto* right = std::get_if<LimitQuery>(&current)) {
                    left->count = std::min(left->count, right->count);
                    continue;
                }
            }
        }
        if (output != input) queries[output] = std::move(current);
        ++output;
    }
    queries.erase(queries.begin() + output, queries.end());
    return queries;
}

std::string DataFrame::explain(bool optimized) const {
    std::ostringstream output;
    output << "SOURCE\n";
    for (const auto& query : query_plan(optimized)) {
        std::visit([&](const auto& operation) {
            using Operation = std::decay_t<decltype(operation)>;
            if constexpr (std::is_same_v<Operation, SelectQuery>) {
                output << "SELECT [";
                for (std::size_t i = 0; i < operation.columns.size(); ++i) {
                    if (i) output << ", ";
                    output << operation.columns[i];
                }
                output << "]\n";
            } else if constexpr (std::is_same_v<Operation, FilterQuery>) {
                output << "FILTER\n";
            } else if constexpr (std::is_same_v<Operation, LimitQuery>) {
                output << "LIMIT " << operation.count << '\n';
            } else {
                output << "AGGREGATE " << get_default_name(operation.column, operation.function)
                       << " -> " << operation.output_name << '\n';
            }
        }, query);
    }
    return output.str();
}

DataFrame::RowMatcher DataFrame::compile_filter(const FilterExpression& expression) const {
    // Compile column lookups once per expression, rather than once per row.
    if (expression.kind() == FilterExpression::Kind::Comparison) {
        const auto& predicate = expression.predicate();
        const auto index = get_column_index(predicate.column);
        return std::visit([&]<typename Cell, typename Value>(
            const std::vector<std::optional<Cell>>& column, const Value& value) -> RowMatcher {
            return [values = &column, value, op = predicate.op](std::size_t row) -> std::optional<bool> {
                const auto& cell = (*values)[row];
                if (!cell) return std::nullopt;
                return matches(*cell, value, op);
            };
        }, data_->columns[index], predicate.value);
    }
    auto left = compile_filter(expression.left());
    if (expression.kind() == FilterExpression::Kind::Not) {
        return [left = std::move(left)](std::size_t row) -> std::optional<bool> {
            const auto value = left(row);
            return value ? std::optional<bool>(!*value) : std::nullopt;
        };
    }
    auto right = compile_filter(expression.right());
    return [left = std::move(left), right = std::move(right), kind = expression.kind()](std::size_t row)
        -> std::optional<bool> {
        const auto a = left(row);
        if (kind == FilterExpression::Kind::And) {
            if (a == false) return false;
            const auto b = right(row);
            if (b == false) return false;
            if (!a || !b) return std::nullopt;
            return true;
        }
        if (a == true) return true;
        const auto b = right(row);
        if (b == true) return true;
        if (!a || !b) return std::nullopt;
        return false;
    };
}

DataFrame::BatchMatcher DataFrame::compile_batch_filter(const FilterExpression& expression) const {
    if (expression.kind() == FilterExpression::Kind::Not) return {};
    if (expression.kind() != FilterExpression::Kind::Comparison) {
        auto left = compile_batch_filter(expression.left());
        if (!left) return {};
        auto right = compile_batch_filter(expression.right());
        if (!right) return {};
        return [left = std::move(left), right = std::move(right), kind = expression.kind()]
            (std::size_t begin, std::size_t count, const std::size_t* indices) {
            const auto a = left(begin, count, indices);
            if (kind == FilterExpression::Kind::And) return a ? a & right(begin, count, indices) : 0;
            const auto full = count == 64 ? UINT64_MAX : (std::uint64_t{1} << count) - 1;
            return a == full ? a : a | right(begin, count, indices);
        };
    }
    const auto& predicate = expression.predicate();
    const auto index = get_column_index(predicate.column);
    return std::visit([&]<typename Cell, typename Value>(
        const std::vector<std::optional<Cell>>& column, const Value& value) -> BatchMatcher {
        if constexpr (std::is_same_v<Cell, Value>
                      && (std::is_same_v<Cell, std::int64_t> || std::is_same_v<Cell, double>)) {
            const auto build = [&]<CompareOp Op>() -> BatchMatcher {
                return [values = &column, value](std::size_t begin, std::size_t count, const std::size_t* indices) {
                    return numeric_mask<Cell, Op>(*values, value, begin, count, indices);
                };
            };
            switch (predicate.op) {
                case CompareOp::Equal: return build.template operator()<CompareOp::Equal>();
                case CompareOp::NotEqual: return build.template operator()<CompareOp::NotEqual>();
                case CompareOp::Less: return build.template operator()<CompareOp::Less>();
                case CompareOp::LessEqual: return build.template operator()<CompareOp::LessEqual>();
                case CompareOp::Greater: return build.template operator()<CompareOp::Greater>();
                case CompareOp::GreaterEqual: return build.template operator()<CompareOp::GreaterEqual>();
            }
            throw std::invalid_argument("Unknown comparison operator");
        } else {
            // Keep mixed numeric comparisons exact and retain nullable NOT semantics.
            return {};
        }
    }, data_->columns[index], predicate.value);
}

void DataFrame::append_batch_matches(const BatchMatcher& match, std::size_t begin, std::size_t end,
                                    const std::size_t* indices, std::size_t cap,
                                    std::vector<std::size_t>& output) {
    while (begin < end && output.size() < cap) {
        const auto count = std::min(std::size_t{64}, end - begin);
        auto mask = match(begin, count, indices);
        while (mask && output.size() < cap) {
            const auto candidate = begin + std::countr_zero(mask);
            output.push_back(indices ? indices[candidate] : candidate);
            mask &= mask - 1;
        }
        begin += count;
    }
}

std::size_t DataFrame::filter_limit(std::span<const Query> queries, std::size_t operation, std::size_t count) {
    for (auto next = operation + 1; next < queries.size(); ++next) {
        if (std::holds_alternative<FilterQuery>(queries[next])) break;
        if (const auto* limit = std::get_if<LimitQuery>(&queries[next])) count = std::min(count, limit->count);
    }
    return count;
}

std::shared_ptr<const DataFrame::Storage> DataFrame::execute_pipeline(
    std::span<const Query> queries, const AggregateQuery* next_aggregate) const {
    const std::vector<std::string>* columns = &data_->names;
    std::size_t upper_bound = data_->rows;
    bool parallel_filter = false;
    for (std::size_t operation = 0; operation < queries.size(); ++operation) {
        const auto& query = queries[operation];
        if (const auto* select = std::get_if<SelectQuery>(&query)) {
            columns = &select->columns;
        } else if (const auto* limit = std::get_if<LimitQuery>(&query)) {
            upper_bound = std::min(upper_bound, limit->count);
        } else {
            const auto maximum_matches = filter_limit(queries, operation, upper_bound);
            parallel_filter |= upper_bound >= 2 * parallel_grain && maximum_matches >= upper_bound / 2;
            upper_bound = maximum_matches;
        }
    }
    std::vector<std::string> aggregate_columns;
    if (next_aggregate) {
        aggregate_columns = {next_aggregate->column};
        columns = &aggregate_columns;
    }
    const bool parallel_copy = upper_bound >= parallel_grain && columns->size() >= 2
        && columns->size() >= (4 * parallel_grain + upper_bound - 1) / upper_bound;
    if ((parallel_filter || parallel_copy) && TaskScheduler::default_worker_count() > 1) {
        return execute_parallel_pipeline(queries, *columns);
    }

    std::optional<std::vector<std::size_t>> selected_rows;
    std::size_t count = data_->rows;
    for (std::size_t operation = 0; operation < queries.size(); ++operation) {
        const auto& query = queries[operation];
        if (std::holds_alternative<SelectQuery>(query)) {
            continue;
        } else if (const auto* limit = std::get_if<LimitQuery>(&query)) {
            count = std::min(count, limit->count);
            if (selected_rows) selected_rows->resize(count);
        } else {
            const auto& filter = std::get<FilterQuery>(query);
            if (count == 0) continue;
            const auto maximum_matches = filter_limit(queries, operation, count);
            const auto batch = maximum_matches >= 64 ? compile_batch_filter(filter.expression) : BatchMatcher{};
            if (batch) {
                std::vector<std::size_t> output;
                output.reserve(maximum_matches);
                append_batch_matches(batch, 0, count, selected_rows ? selected_rows->data() : nullptr,
                                     maximum_matches, output);
                count = output.size();
                selected_rows = std::move(output);
                continue;
            }
            const auto match = compile_filter(filter.expression);
            if (selected_rows) {
                std::size_t retained = 0;
                for (std::size_t index = 0; index < count && retained < maximum_matches; ++index) {
                    const auto row = (*selected_rows)[index];
                    if (match(row) == true) (*selected_rows)[retained++] = row;
                }
                selected_rows->resize(retained);
            } else {
                selected_rows.emplace();
                selected_rows->reserve(maximum_matches);
                for (std::size_t row = 0; row < count && selected_rows->size() < maximum_matches; ++row) {
                    if (match(row) == true) selected_rows->push_back(row);
                }
            }
            count = selected_rows->size();
        }
    }
    auto output_storage = create_storage(*columns);
    auto& output = *output_storage;
    output.rows = count;
    for (std::size_t column = 0; column < columns->size(); ++column) {
        const auto index = get_column_index((*columns)[column]);
        std::visit([&](const auto& values) {
            using TypedColumn = std::decay_t<decltype(values)>;
            auto& destination = std::get<TypedColumn>(output.columns[column]);
            destination.reserve(count);
            if (selected_rows) {
                for (const auto row : *selected_rows) destination.push_back(values[row]);
            } else {
                std::copy_n(values.begin(), count, std::back_inserter(destination));
            }
        }, data_->columns[index]);
    }
    return output_storage;
}

std::shared_ptr<const DataFrame::Storage> DataFrame::execute_parallel_pipeline(
    std::span<const Query> queries, const std::vector<std::string>& columns) const {
    struct RowSelection {
        std::size_t count = 0;
        std::shared_ptr<const std::vector<std::size_t>> indices;
    };
    TaskGraph graph;
    auto& scheduler = TaskScheduler::shared();
    std::shared_ptr<const RowSelection> rows = std::make_shared<RowSelection>(data_->rows, nullptr);
    std::vector<TaskGraph::Id> dependencies;
    auto upper_bound = data_->rows;
    for (std::size_t operation = 0; operation < queries.size(); ++operation) {
        const auto& query = queries[operation];
        if (std::holds_alternative<SelectQuery>(query)) continue;
        if (const auto* limit = std::get_if<LimitQuery>(&query)) {
            if (limit->count >= upper_bound) continue;
            upper_bound = limit->count;
            auto output = std::make_shared<RowSelection>();
            const auto id = graph.add([input = rows, output, count = limit->count] {
                output->count = std::min(count, input->count);
                output->indices = input->indices;
            }, dependencies);
            rows = output;
            dependencies = {id};
            continue;
        }
        if (upper_bound == 0) continue;
        const auto& filter = std::get<FilterQuery>(query);
        const auto maximum_matches = filter_limit(queries, operation, upper_bound);
        const auto chunks = upper_bound >= 2 * parallel_grain && maximum_matches >= upper_bound / 2
            ? std::min(scheduler.worker_count() * 4, (upper_bound + parallel_grain - 1) / parallel_grain)
            : std::size_t{1};
        auto parts = std::make_shared<std::vector<std::vector<std::size_t>>>(chunks);
        auto batch = std::make_shared<const BatchMatcher>(
            maximum_matches >= 64 ? compile_batch_filter(filter.expression) : BatchMatcher{});
        auto match = *batch ? nullptr : std::make_shared<const RowMatcher>(compile_filter(filter.expression));
        std::vector<TaskGraph::Id> scans;
        for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
            scans.push_back(graph.add([input = rows, parts, match, batch, chunk, chunks, maximum_matches] {
                const auto count = input->count;
                const auto cap = std::min(count, maximum_matches);
                const bool serial = count < 2 * parallel_grain || cap < count / 2;
                if (serial && chunk != 0) return;
                const auto begin = serial ? 0 : (count / chunks) * chunk + std::min(count % chunks, chunk);
                const auto end = serial ? count : begin + count / chunks + (chunk < count % chunks);
                std::vector<std::size_t> matches;
                matches.reserve(std::min(end - begin, cap));
                if (*batch) {
                    append_batch_matches(*batch, begin, end, input->indices ? input->indices->data() : nullptr,
                                         cap, matches);
                } else {
                    for (auto candidate = begin; candidate < end && matches.size() < cap; ++candidate) {
                        const auto row = input->indices ? (*input->indices)[candidate] : candidate;
                        if ((*match)(row) == true) matches.push_back(row);
                    }
                }
                (*parts)[chunk] = std::move(matches);
            }, dependencies));
        }
        auto output = std::make_shared<RowSelection>();
        const auto merge = graph.add([parts, output, maximum_matches] {
            std::size_t count = 0;
            for (const auto& part : *parts) count = std::min(maximum_matches, count + part.size());
            auto indices = std::make_shared<std::vector<std::size_t>>();
            indices->reserve(count);
            for (const auto& part : *parts) {
                const auto take = std::min(count - indices->size(), part.size());
                indices->insert(indices->end(), part.begin(), part.begin() + take);
                if (indices->size() == count) break;
            }
            output->count = count;
            output->indices = std::move(indices);
        }, scans);
        rows = output;
        dependencies = {merge};
        upper_bound = maximum_matches;
    }
    auto output = create_storage(columns);
    for (std::size_t column = 0; column < columns.size(); ++column) {
        const auto index = get_column_index(columns[column]);
        graph.add([this, rows, output, column, index] {
            std::visit([&](const auto& values) {
                using TypedColumn = std::decay_t<decltype(values)>;
                TypedColumn destination;
                destination.reserve(rows->count);
                if (rows->indices) {
                    for (std::size_t i = 0; i < rows->count; ++i) destination.push_back(values[(*rows->indices)[i]]);
                } else {
                    std::copy_n(values.begin(), rows->count, std::back_inserter(destination));
                }
                output->columns[column] = std::move(destination);
            }, data_->columns[index]);
        }, dependencies);
    }
    graph.run(scheduler);
    output->rows = rows->count;
    return output;
}

std::shared_ptr<DataFrame::Storage> DataFrame::create_storage(
    const std::vector<std::string>& columns) const {
    auto storage = std::make_shared<Storage>();
    storage->names = columns;
    storage->columns.reserve(columns.size());

    for (const auto& name : columns) {
        const auto index = get_column_index(name);
        storage->columns.push_back(std::visit([](const auto& values) -> Column {
            using TypedColumn = std::decay_t<decltype(values)>;
            return TypedColumn{};
        }, data_->columns[index]));
    }
    return storage;
}

std::shared_ptr<const DataFrame::Storage> DataFrame::execute_query(const AggregateQuery& query) const {
    const auto index = get_column_index(query.column);
    auto output = std::make_shared<Storage>();
    output->names = {query.output_name};
    output->rows = 1;
    auto aggregate_column = std::visit([&](const auto& column) -> Column {
        switch (query.function) {
            case AggregateFn::Count: return aggregate_count(column);
            case AggregateFn::Min: return aggregate_min(column);
            case AggregateFn::Max: return aggregate_max(column);
            case AggregateFn::Sum: return aggregate_sum(column);
            case AggregateFn::Avg: return aggregate_average(column);
            default:
                throw std::invalid_argument("Unknown aggregate function");
        }
    }, data_->columns[index]);
    output->columns.push_back(std::move(aggregate_column));
    return output;
}

void DataFrame::validate_expression(const FilterExpression& expression) const {
    if (expression.kind() == FilterExpression::Kind::Comparison) {
        validate_predicate(expression.predicate());
        return;
    }
    validate_expression(expression.left());
    if (expression.kind() != FilterExpression::Kind::Not) {
        validate_expression(expression.right());
    }
}

void DataFrame::validate_predicate(const Predicate& predicate) const {
    const bool has_valid_operator = is_valid_comparison_operator(predicate.op);
    if (!has_valid_operator) {
        throw std::invalid_argument("Unknown comparison operator");
    }
    const auto index = get_column_index(predicate.column);
    const bool column_is_string = selected_column_info_[index].type == ColumnInfo::Type::String;
    const bool predicate_is_string = std::holds_alternative<std::string>(predicate.value);
    const bool types_are_compatible = column_is_string == predicate_is_string;
    if (!types_are_compatible) {
        throw std::invalid_argument("Incompatible predicate type for column: " + predicate.column);
    }
}

std::size_t DataFrame::get_column_index(const std::string& column) const {
    const auto selected = std::find_if(selected_column_info_.begin(), selected_column_info_.end(),
        [&](const ColumnInfo& info) { return info.name == column; });
    if (selected == selected_column_info_.end()) {
        throw std::invalid_argument("Unknown column: " + column);
    }
    return static_cast<std::size_t>(selected - selected_column_info_.begin());
}

std::vector<std::string> DataFrame::column_names() const {
    std::vector<std::string> names;
    names.reserve(selected_column_info_.size());
    for (const auto& info : selected_column_info_) {
        names.push_back(info.name);
    }
    return names;
}

const DataFrame::Column& DataFrame::column(std::size_t index) const {
    const auto& info = selected_column_info_.at(index);
    if (!info.storage_index) {
        throw std::logic_error("Aggregate values are not materialized; call execute() first");
    }
    return data_->columns.at(*info.storage_index);
}

void DataFrame::reset_selected_columns() {
    selected_column_info_.clear();
    selected_column_info_.reserve(data_->columns.size());
    for (std::size_t index = 0; index < data_->columns.size(); ++index) {
        const auto& column = data_->columns[index];
        const auto type = std::holds_alternative<StringColumn>(column) ? ColumnInfo::Type::String
            : std::holds_alternative<IntColumn>(column) ? ColumnInfo::Type::Int64
            : ColumnInfo::Type::Float64;
        selected_column_info_.push_back(ColumnInfo{data_->names[index], type, index});
    }
}

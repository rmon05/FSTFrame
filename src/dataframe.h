#pragma once

#include <memory>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <variant>
#include "predicate.h"

enum class AggregateFn {
    Count,
    Sum,
    Min,
    Max,
    Avg
};

/*
- Support 4 core query functionalities for the dataframe to start,
plus the execute function to materialize a query
- Dataframes underlying storage should be column oriented
- Dataframes should be immutable, and queries should return a new
dataframe each time to allow chaining (EG df.filter(...).select(...))
- Dataframes should be lazy by default, so queries are not to be executed 
immediately, but rather stored in some internal query plan and only materialized
once DataFrame::execute() is called. This makes handling query optimization
and plugging in indexes much easier in the future compared to eager query
execution
- Dataframes should be lightweight and NOT hold its own unique copy of 
the underlying data. Instead they should have some shared pointer to the 
underlying data, and only on execute should the newly returned dataframe
point to a different buffer of data (which is now modified compared to the
original). This is kinda similar conceptually to Copy-On-Write (CoW) since 
only on a execute ("write/modification") you materialize the query into a 
new data buffer
- Calling execute on a dataframe with no query should just return a new dataframe
that points to the same buffer of data 
- We are implementing aggregate on a single column at a time for now, it should
return a one-row, one-column DataFrame.
*/
class DataFrame {
public:
    // PUBLIC INTERFACE (DO NOT CHANGE SIGNATURE)
    DataFrame filter(const Predicate& predicate) const;
    DataFrame filter(const FilterExpression& expression) const;
    DataFrame select(const std::vector<std::string>& columns) const;
    // An empty output_name defaults to <function>_<column>, e.g. avg_points.
    // Count returns the number of non-null values as int64.
    // Min/Max preserve the input type and return null for empty/all-null input.
    // Sum/Avg require numeric input. Sum preserves its type (empty -> 0); Avg returns double (empty -> null).
    DataFrame aggregate(const std::string& column, AggregateFn function,
                        const std::string& output_name = "") const;
    DataFrame limit(std::size_t count) const;
    DataFrame execute() const;
    // Operations in source-to-result order, before or after optimization.
    std::string explain(bool optimized = true) const;

    using StringColumn = std::vector<std::optional<std::string>>;
    using IntColumn = std::vector<std::optional<std::int64_t>>;
    using FloatColumn = std::vector<std::optional<double>>;
    using Column = std::variant<StringColumn, IntColumn, FloatColumn>;

    std::vector<std::string> column_names() const;
    const Column& column(std::size_t index) const;
    std::size_t row_count() const { return data_->rows; }
private:
    struct SelectQuery {
        std::vector<std::string> columns;
    };

    struct FilterQuery {
        FilterExpression expression;
    };

    struct LimitQuery {
        std::size_t count;
    };

    struct AggregateQuery {
        std::string column;
        AggregateFn function;
        std::string output_name;
    };

    using Query = std::variant<SelectQuery, FilterQuery, LimitQuery, AggregateQuery>;

    struct QueryNode {
        Query operation;
        std::shared_ptr<const QueryNode> input;
    };

    struct ColumnInfo {
        enum class Type { String, Int64, Float64 };
        std::string name;
        Type type;
        // Generated aggregate values have no backing column until execution.
        std::optional<std::size_t> storage_index;
    };

    struct Storage {
        std::vector<std::string> names;
        std::vector<Column> columns;
        std::size_t rows = 0;
    };

    std::shared_ptr<const Storage> execute_pipeline(std::span<const Query> queries,
                                                   const AggregateQuery* next_aggregate) const;
    std::shared_ptr<const Storage> execute_parallel_pipeline(std::span<const Query> queries,
                                                            const std::vector<std::string>& columns) const;
    using RowMatcher = std::function<std::optional<bool>(std::size_t)>;
    using BatchMatcher = std::function<std::uint64_t(std::size_t, std::size_t, const std::size_t*)>;
    RowMatcher compile_filter(const FilterExpression& expression) const;
    BatchMatcher compile_batch_filter(const FilterExpression& expression) const;
    static void append_batch_matches(const BatchMatcher& match, std::size_t begin, std::size_t end,
                                     const std::size_t* indices, std::size_t cap,
                                     std::vector<std::size_t>& output);
    static std::size_t filter_limit(std::span<const Query> queries, std::size_t operation, std::size_t count);
    std::shared_ptr<const Storage> execute_query(const AggregateQuery& query) const;
    std::shared_ptr<Storage> create_storage(const std::vector<std::string>& columns) const;
    std::string get_default_name(const std::string& column, AggregateFn function) const;
    void validate_predicate(const Predicate& predicate) const;
    void validate_expression(const FilterExpression& expression) const;
    std::size_t get_column_index(const std::string& column) const;
    void reset_selected_columns();
    std::vector<Query> query_plan(bool optimized) const;
    static std::vector<Query> simplify_queries(std::vector<Query> queries);
    std::vector<Query> schedule_queries(std::vector<Query> queries) const;

    std::shared_ptr<const Storage> data_ = std::make_shared<const Storage>();
    std::vector<ColumnInfo> selected_column_info_;
    // Immutable query history; query_plan builds the ordering-constraint DAG.
    std::shared_ptr<const QueryNode> plan_;
    friend DataFrame read_csv(const std::string& file);
};

#include "read_csv.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {

class SelectTest : public testing::Test {
protected:
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("fstframe-select-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    DataFrame frame;

    void SetUp() override {
        ASSERT_TRUE(std::filesystem::create_directory(directory));
        std::ofstream output(directory / "input.csv");
        output << "id,name,score\n1,Alice,1.5\n2,Bob,\n";
        output.close();
        ASSERT_TRUE(output);
        frame = read_csv((directory / "input.csv").string());
    }

    void TearDown() override {
        std::error_code error;
        std::filesystem::remove(directory / "input.csv", error);
        std::filesystem::remove(directory, error);
    }
};

TEST_F(SelectTest, QueuesSelectionAndSharesOriginalStorage) {
    const auto pending = frame.select({"name"});
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"name"}));
    EXPECT_EQ(&pending.column(0), &frame.column(1));

    const auto selected = pending.execute();
    EXPECT_EQ(selected.column_names(), (std::vector<std::string>{"name"}));
    EXPECT_EQ(selected.row_count(), 2);
    EXPECT_EQ(selected.column(0), frame.column(1));
    EXPECT_NE(&selected.column(0), &frame.column(1));
    EXPECT_EQ(frame.column_names(), (std::vector<std::string>{"id", "name", "score"}));
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"name"}));
    EXPECT_EQ(&pending.column(0), &frame.column(1));
}

TEST_F(SelectTest, PreservesRequestedOrderTypesAndNulls) {
    const auto selected = frame.select({"score", "id", "name"}).execute();
    EXPECT_EQ(selected.column_names(), (std::vector<std::string>{"score", "id", "name"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(selected.column(0)),
              (DataFrame::FloatColumn{1.5, std::nullopt}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(selected.column(1)), (DataFrame::IntColumn{1, 2}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(selected.column(2)),
              (DataFrame::StringColumn{"Alice", "Bob"}));
}

TEST_F(SelectTest, ExecutesChainedSelectionsInOrder) {
    const auto pending = frame.select({"score", "id"});
    const auto selected = pending.select({"id"}).execute();
    EXPECT_EQ(selected.column_names(), (std::vector<std::string>{"id"}));
    EXPECT_EQ(selected.column(0), frame.column(0));
    EXPECT_EQ(pending.execute().column_names(), (std::vector<std::string>{"score", "id"}));
    EXPECT_THROW(pending.select({"name"}).execute(), std::invalid_argument);
}

TEST_F(SelectTest, BranchingDoesNotChangeExistingPlans) {
    const auto pending = frame.select({"id", "name"});
    const auto ids = pending.select({"id"});
    const auto names = pending.select({"name"});
    EXPECT_EQ(ids.execute().column_names(), (std::vector<std::string>{"id"}));
    EXPECT_EQ(names.execute().column_names(), (std::vector<std::string>{"name"}));
    EXPECT_EQ(pending.execute().column_names(), (std::vector<std::string>{"id", "name"}));
}

TEST_F(SelectTest, ExecutionClearsPlanAndNoQueryExecutionSharesStorage) {
    const auto no_queries = frame.execute();
    EXPECT_EQ(&no_queries.column(0), &frame.column(0));

    const auto selected = frame.select({"name"}).execute();
    const auto executed_again = selected.execute();
    EXPECT_EQ(&executed_again.column(0), &selected.column(0));
    EXPECT_EQ(executed_again.column_names(), selected.column_names());
}

TEST_F(SelectTest, PendingPlanCanBeExecutedMoreThanOnce) {
    const auto pending = frame.select({"name"});
    const auto first = pending.execute();
    const auto second = pending.execute();
    EXPECT_EQ(first.column(0), second.column(0));
    EXPECT_NE(&first.column(0), &second.column(0));
}

TEST_F(SelectTest, ValidatesNamesImmediatelyWithoutChangingSource) {
    EXPECT_THROW(frame.select({"missing"}), std::invalid_argument);
    EXPECT_THROW(frame.select({"name", "name"}), std::invalid_argument);
    EXPECT_EQ(frame.column_names(), (std::vector<std::string>{"id", "name", "score"}));
    EXPECT_EQ(frame.select({"id"}).execute().column(0), frame.column(0));
}

TEST_F(SelectTest, EmptySelectionPreservesRowCount) {
    const auto selected = frame.select({}).execute();
    EXPECT_TRUE(selected.column_names().empty());
    EXPECT_EQ(selected.row_count(), frame.row_count());
    EXPECT_THROW(selected.column(0), std::out_of_range);
    EXPECT_THROW(selected.select({"id"}).execute(), std::invalid_argument);
    EXPECT_TRUE(DataFrame{}.select({}).execute().column_names().empty());
}

TEST_F(SelectTest, TracksPendingColumnOrderWithoutCopyingValues) {
    const auto pending = frame.select({"score", "name", "id"});
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"score", "name", "id"}));
    EXPECT_EQ(&pending.column(0), &frame.column(2));
    EXPECT_EQ(&pending.column(1), &frame.column(1));
    EXPECT_EQ(&pending.column(2), &frame.column(0));

    const auto narrowed = pending.select({"id", "score"});
    EXPECT_EQ(narrowed.column_names(), (std::vector<std::string>{"id", "score"}));
    EXPECT_EQ(&narrowed.column(0), &frame.column(0));
    EXPECT_EQ(&narrowed.column(1), &frame.column(2));
    EXPECT_THROW(narrowed.column(2), std::out_of_range);
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"score", "name", "id"}));
    EXPECT_EQ(frame.column_names(), (std::vector<std::string>{"id", "name", "score"}));

    const auto executed = narrowed.execute();
    EXPECT_EQ(executed.column_names(), narrowed.column_names());
    EXPECT_EQ(executed.column(0), narrowed.column(0));
    EXPECT_EQ(executed.column(1), narrowed.column(1));
    EXPECT_NE(&executed.column(1), &narrowed.column(1));
}

TEST_F(SelectTest, DroppedColumnsCannotBeSelectedAgainBeforeExecution) {
    const auto pending = frame.select({"id"});
    EXPECT_THROW(pending.select({"name"}), std::invalid_argument);
    const auto empty = pending.select({});
    EXPECT_TRUE(empty.column_names().empty());
    EXPECT_THROW(empty.column(0), std::out_of_range);
    EXPECT_THROW(empty.select({"id"}), std::invalid_argument);
    EXPECT_EQ(empty.execute().row_count(), frame.row_count());
}

class FilterTest : public SelectTest {
protected:
    DataFrame parse(const std::string& contents) {
        std::ofstream output(directory / "input.csv");
        output << contents;
        output.close();
        if (!output) throw std::runtime_error("Cannot write filter fixture");
        return read_csv((directory / "input.csv").string());
    }
};

TEST_F(FilterTest, QueuesFilterAndDeepCopiesOnlyAtExecution) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{1}});
    EXPECT_EQ(&pending.column(0), &frame.column(0));
    EXPECT_EQ(pending.row_count(), 2);
    const auto filtered = pending.execute();
    EXPECT_EQ(filtered.column_names(), frame.column_names());
    EXPECT_EQ(filtered.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(filtered.column(0)), (DataFrame::IntColumn{2}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(filtered.column(1)), (DataFrame::StringColumn{"Bob"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(filtered.column(2)), (DataFrame::FloatColumn{std::nullopt}));
    EXPECT_NE(&filtered.column(0), &frame.column(0));
    EXPECT_EQ(frame.row_count(), 2);
    EXPECT_EQ(pending.row_count(), 2);
    EXPECT_EQ(&filtered.execute().column(0), &filtered.column(0));
    EXPECT_EQ(pending.execute().column(0), filtered.column(0));
}

TEST_F(FilterTest, CopiesMatchingRowsAcrossEveryColumnInInputOrder) {
    const auto original = parse("id,name,score\n1,Alice,1.5\n2,Bob,\n3,Carol,3.5\n4,Dan,4.5\n");
    const auto pending = original.filter({"id", CompareOp::NotEqual, std::int64_t{3}});
    const auto filtered = pending.execute();
    EXPECT_EQ(filtered.row_count(), 3);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(filtered.column(0)), (DataFrame::IntColumn{1, 2, 4}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(filtered.column(1)),
              (DataFrame::StringColumn{"Alice", "Bob", "Dan"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(filtered.column(2)),
              (DataFrame::FloatColumn{1.5, std::nullopt, 4.5}));

    const auto chained = pending.filter({"score", CompareOp::Greater, 2.0})
                               .select({"name", "id"}).execute();
    EXPECT_EQ(chained.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::StringColumn>(chained.column(0)), (DataFrame::StringColumn{"Dan"}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(chained.column(1)), (DataFrame::IntColumn{4}));
    EXPECT_EQ(original.row_count(), 4);
    EXPECT_EQ(pending.row_count(), 4);
    EXPECT_EQ(filtered.row_count(), 3);
}

TEST_F(FilterTest, CombinesExpressionsWithoutDuplicatingRows) {
    const auto original = parse("id,team,points\n1,A,30\n2,A,\n3,B,30\n4,B,10\n5,B,\n");
    const FilterExpression high_score({"points", CompareOp::GreaterEqual, std::int64_t{25}});
    const FilterExpression team_a({"team", CompareOp::Equal, std::string{"A"}});
    const auto projected = original.select({"points", "team", "id"});

    EXPECT_EQ(projected.filter(high_score | team_a).execute().column(2),
              (DataFrame::Column{DataFrame::IntColumn{1, 2, 3}}));
    EXPECT_EQ(projected.filter(high_score & ~team_a).execute().column(2),
              (DataFrame::Column{DataFrame::IntColumn{3}}));
    EXPECT_EQ(projected.filter(~(high_score | team_a)).execute().column(2),
              (DataFrame::Column{DataFrame::IntColumn{4}}));

    // Validate both branches when the query is queued, even if one could short-circuit.
    EXPECT_THROW(projected.select({"points"}).filter(high_score | team_a), std::invalid_argument);
}

TEST_F(FilterTest, BooleanExpressionsCoverAllNullTruthValuePairs) {
    const auto input = parse(
        "id,left,right\n"
        "1,1,1\n2,1,0\n3,1,\n"
        "4,0,1\n5,0,0\n6,0,\n"
        "7,,1\n8,,0\n9,,\n");
    const FilterExpression left({"left", CompareOp::Equal, std::int64_t{1}});
    const FilterExpression right({"right", CompareOp::Equal, std::int64_t{1}});

    EXPECT_EQ(input.filter(left & right).execute().column(0),
              (DataFrame::Column{DataFrame::IntColumn{1}}));
    EXPECT_EQ(input.filter(left | right).execute().column(0),
              (DataFrame::Column{DataFrame::IntColumn{1, 2, 3, 4, 7}}));
}

TEST_F(FilterTest, RejectsIncompatibleTypesImmediately) {
    EXPECT_THROW(frame.filter({"id", CompareOp::Equal, std::string{"1"}}), std::invalid_argument);
    EXPECT_THROW(frame.filter({"score", CompareOp::Equal, std::string{"1.5"}}), std::invalid_argument);
    EXPECT_THROW(frame.filter({"name", CompareOp::Equal, std::int64_t{1}}), std::invalid_argument);
    EXPECT_THROW(frame.filter({"name", CompareOp::Equal, 1.5}), std::invalid_argument);
    EXPECT_THROW(frame.select({"name"}).filter({"name", CompareOp::Equal, 1.5}), std::invalid_argument);
    EXPECT_NO_THROW(frame.filter({"id", CompareOp::Equal, 1.0}));
    EXPECT_NO_THROW(frame.filter({"score", CompareOp::Greater, std::int64_t{1}}));
    EXPECT_EQ(frame.row_count(), 2);
}

TEST_F(FilterTest, ValidatesTypesAgainstTrackedColumnsAfterReordering) {
    const auto pending = frame.select({"score", "name", "id"}).select({"name", "score"});
    EXPECT_THROW(pending.filter({"id", CompareOp::Equal, std::int64_t{1}}), std::invalid_argument);
    EXPECT_THROW(pending.filter({"name", CompareOp::Equal, 1.5}), std::invalid_argument);
    EXPECT_THROW(pending.filter({"score", CompareOp::Equal, std::string{"1.5"}}), std::invalid_argument);

    const auto filtered = pending.filter({"score", CompareOp::Greater, std::int64_t{1}});
    EXPECT_EQ(filtered.column_names(), pending.column_names());
    EXPECT_EQ(&filtered.column(0), &frame.column(1));
    EXPECT_EQ(&filtered.column(1), &frame.column(2));
    const auto executed = filtered.execute();
    EXPECT_EQ(executed.column_names(), pending.column_names());
    EXPECT_EQ(std::get<DataFrame::StringColumn>(executed.column(0)), (DataFrame::StringColumn{"Alice"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(executed.column(1)), (DataFrame::FloatColumn{1.5}));
    EXPECT_EQ(executed.filter({"name", CompareOp::Equal, std::string{"Alice"}}).execute().row_count(), 1);
}

struct ComparisonCase {
    CompareOp op;
    DataFrame::IntColumn expected;
};

class FilterComparisonTest : public FilterTest,
                             public testing::WithParamInterface<ComparisonCase> {};

TEST_P(FilterComparisonTest, SupportsAllOperatorsForIntegersFloatsAndStrings) {
    const auto& [op, expected] = GetParam();
    for (const auto& predicate : {
             Predicate{"id", op, std::int64_t{2}}, Predicate{"id", op, 2.0},
             Predicate{"name", op, std::string{"Bob"}}}) {
        const auto filtered = frame.filter(predicate).execute();
        EXPECT_EQ(std::get<DataFrame::IntColumn>(filtered.column(0)), expected);
        EXPECT_EQ(filtered.row_count(), expected.size());
    }
    const auto floats = parse("id,value\n1,1.5\n2,2.0\n").filter({"value", op, std::int64_t{2}}).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(floats.column(0)), expected);
}

INSTANTIATE_TEST_SUITE_P(
    Operators, FilterComparisonTest,
    testing::Values(ComparisonCase{CompareOp::Equal, {2}},
                    ComparisonCase{CompareOp::NotEqual, {1}},
                    ComparisonCase{CompareOp::Less, {1}},
                    ComparisonCase{CompareOp::LessEqual, {1, 2}},
                    ComparisonCase{CompareOp::Greater, {}},
                    ComparisonCase{CompareOp::GreaterEqual, {2}}),
    ([](const testing::TestParamInfo<ComparisonCase>& info) {
        const char* names[] = {"Equal", "NotEqual", "Less", "LessEqual", "Greater", "GreaterEqual"};
        return std::string{names[info.index]};
    }));

TEST_F(FilterTest, NullsNeverMatchEvenNotEqual) {
    const auto filtered = frame.filter({"score", CompareOp::NotEqual, 0.0}).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(filtered.column(0)), (DataFrame::IntColumn{1}));
}

TEST_F(FilterTest, EmptyResultsPreserveColumnTypesAndStillValidateNewPredicates) {
    const auto filtered = frame.filter({"id", CompareOp::Greater, std::int64_t{10}}).execute();
    EXPECT_EQ(filtered.row_count(), 0);
    EXPECT_EQ(filtered.column_names(), frame.column_names());
    EXPECT_TRUE(std::get<DataFrame::IntColumn>(filtered.column(0)).empty());
    EXPECT_TRUE(std::get<DataFrame::StringColumn>(filtered.column(1)).empty());
    EXPECT_TRUE(std::get<DataFrame::FloatColumn>(filtered.column(2)).empty());
    EXPECT_THROW(filtered.filter({"id", CompareOp::Equal, std::string{"1"}}), std::invalid_argument);
    EXPECT_EQ(filtered.filter({"id", CompareOp::Equal, 1.0}).execute().row_count(), 0);
    const auto nulls = parse("value\n\n\n");
    EXPECT_THROW(nulls.filter({"value", CompareOp::Equal, 1.0}), std::invalid_argument);
    EXPECT_EQ(nulls.filter({"value", CompareOp::NotEqual, std::string{"x"}}).execute().row_count(), 0);
}

TEST_F(FilterTest, ComposesFiltersAndSelectionsInOrder) {
    const auto selected = frame.select({"name", "id"})
        .filter({"id", CompareOp::Greater, std::int64_t{1}}).select({"name"}).execute();
    EXPECT_EQ(selected.column_names(), (std::vector<std::string>{"name"}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(selected.column(0)), (DataFrame::StringColumn{"Bob"}));
    EXPECT_EQ(frame.filter({"id", CompareOp::GreaterEqual, std::int64_t{1}})
                   .filter({"name", CompareOp::Equal, std::string{"Alice"}})
                   .select({"id"}).execute().row_count(), 1);
    EXPECT_THROW(frame.select({"id"}).filter({"name", CompareOp::Equal, std::string{"Bob"}}),
                 std::invalid_argument);
    EXPECT_THROW(frame.select({"id"}).select({"id", "name"})
                     .filter({"name", CompareOp::Equal, std::string{"Bob"}}), std::invalid_argument);
    EXPECT_THROW(frame.filter({"missing", CompareOp::Equal, std::int64_t{1}}), std::invalid_argument);
}

TEST_F(FilterTest, BranchingKeepsIndependentQueryPlans) {
    const auto pending = frame.select({"id", "name"});
    const auto alice = pending.filter({"id", CompareOp::Equal, std::int64_t{1}});
    const auto bob = pending.filter({"id", CompareOp::Equal, std::int64_t{2}});
    EXPECT_EQ(std::get<DataFrame::IntColumn>(alice.execute().column(0)), (DataFrame::IntColumn{1}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(bob.execute().column(0)), (DataFrame::IntColumn{2}));
    EXPECT_EQ(pending.execute().row_count(), 2);
}

TEST_F(FilterTest, MixedNumericComparisonPreservesLargeIntegerPrecision) {
    const auto integers = parse("value\n9007199254740992\n9007199254740993\n");
    const auto greater = integers.filter({"value", CompareOp::Greater, 9007199254740992.0}).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(greater.column(0)), (DataFrame::IntColumn{9007199254740993}));
    const auto floats = parse("value\n9007199254740992.0\n");
    EXPECT_EQ(floats.filter({"value", CompareOp::Less, std::int64_t{9007199254740993}}).execute().row_count(), 1);
    EXPECT_EQ(floats.filter({"value", CompareOp::Equal, std::int64_t{9007199254740993}}).execute().row_count(), 0);
}

TEST_F(FilterTest, MixedNumericComparisonHandlesInt64BoundariesAndFractions) {
    constexpr double int64_lower_bound = static_cast<double>(std::numeric_limits<std::int64_t>::min());
    constexpr double int64_upper_bound_exclusive = -int64_lower_bound;
    constexpr double below_int64_range = int64_lower_bound * 2;
    const auto integers = parse("value\n-9223372036854775808\n9223372036854775807\n");
    EXPECT_EQ(integers.filter({"value", CompareOp::Less, int64_upper_bound_exclusive}).execute().row_count(), 2);
    EXPECT_EQ(integers.filter({"value", CompareOp::Equal, int64_lower_bound}).execute().row_count(), 1);
    EXPECT_EQ(integers.filter({"value", CompareOp::Greater, below_int64_range}).execute().row_count(), 2);
    const auto floats = parse("value\n-1.5\n1.5\n");
    EXPECT_EQ(floats.filter({"value", CompareOp::Less, std::int64_t{-1}}).execute().row_count(), 1);
    EXPECT_EQ(floats.filter({"value", CompareOp::Greater, std::int64_t{1}}).execute().row_count(), 1);
}

TEST_F(FilterTest, NumericPredicatesHandleInfinityAndNanWithoutInvalidConversions) {
    const auto infinity = std::numeric_limits<double>::infinity();
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(frame.filter({"id", CompareOp::Less, infinity}).execute().row_count(), 2);
    EXPECT_EQ(frame.filter({"id", CompareOp::Greater, -infinity}).execute().row_count(), 2);
    EXPECT_EQ(frame.filter({"id", CompareOp::Equal, nan}).execute().row_count(), 0);
    EXPECT_EQ(frame.filter({"id", CompareOp::NotEqual, nan}).execute().row_count(), 2);
    EXPECT_EQ(frame.filter({"score", CompareOp::Equal, nan}).execute().row_count(), 0);
    EXPECT_EQ(frame.filter({"score", CompareOp::NotEqual, nan}).execute().row_count(), 1);
}

TEST_F(FilterTest, RejectsInvalidOperatorAtFilterCall) {
    EXPECT_THROW(frame.filter({"id", static_cast<CompareOp>(999), std::int64_t{1}}), std::invalid_argument);
}

class LimitTest : public SelectTest {};

TEST_F(LimitTest, QueuesLimitAndOnlyCopiesDataAtExecution) {
    const auto pending = frame.limit(1);
    EXPECT_EQ(&pending.column(0), &frame.column(0));
    EXPECT_EQ(pending.row_count(), 2);
    EXPECT_EQ(pending.column_names(), frame.column_names());

    const auto limited = pending.execute();
    EXPECT_EQ(limited.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(limited.column(0)), (DataFrame::IntColumn{1}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(limited.column(1)), (DataFrame::StringColumn{"Alice"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(limited.column(2)), (DataFrame::FloatColumn{1.5}));
    EXPECT_NE(&limited.column(0), &frame.column(0));
    EXPECT_EQ(frame.row_count(), 2);
    EXPECT_EQ(pending.row_count(), 2);
    EXPECT_EQ(pending.execute().column(0), limited.column(0));
    EXPECT_EQ(&limited.execute().column(0), &limited.column(0));
}

TEST_F(LimitTest, ZeroLimitPreservesSchemaAndTypes) {
    const auto limited = frame.limit(0).execute();
    EXPECT_EQ(limited.row_count(), 0);
    EXPECT_EQ(limited.column_names(), frame.column_names());
    EXPECT_TRUE(std::get<DataFrame::IntColumn>(limited.column(0)).empty());
    EXPECT_TRUE(std::get<DataFrame::StringColumn>(limited.column(1)).empty());
    EXPECT_TRUE(std::get<DataFrame::FloatColumn>(limited.column(2)).empty());
}

TEST_F(LimitTest, CountsAtOrAboveRowCountPreserveAllValuesAndNulls) {
    for (const auto count : {std::size_t{2}, std::size_t{3}, std::numeric_limits<std::size_t>::max()}) {
        const auto limited = frame.limit(count).execute();
        EXPECT_EQ(limited.row_count(), frame.row_count());
        for (std::size_t column = 0; column < frame.column_names().size(); ++column) {
            EXPECT_EQ(limited.column(column), frame.column(column));
            EXPECT_NE(&limited.column(column), &frame.column(column));
        }
    }
}

TEST_F(LimitTest, HandlesEmptyDataframesAndSelectionsWithNoColumns) {
    EXPECT_EQ(DataFrame{}.limit(5).execute().row_count(), 0);
    const auto empty = frame.filter({"id", CompareOp::Greater, std::int64_t{10}}).limit(1).execute();
    EXPECT_EQ(empty.row_count(), 0);
    EXPECT_EQ(empty.column_names(), frame.column_names());

    const auto no_columns = frame.select({}).limit(1).execute();
    EXPECT_EQ(no_columns.row_count(), 1);
    EXPECT_TRUE(no_columns.column_names().empty());
    EXPECT_EQ(frame.limit(1).select({}).execute().row_count(), 1);
}

TEST_F(LimitTest, ExecutesLimitAndFilterInTheirQueuedOrder) {
    const Predicate second_row{"id", CompareOp::Greater, std::int64_t{1}};
    const auto limit_first = frame.limit(1).filter(second_row).execute();
    EXPECT_EQ(limit_first.row_count(), 0);
    const auto filter_first = frame.filter(second_row).limit(1).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(filter_first.column(0)), (DataFrame::IntColumn{2}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(filter_first.column(2)), (DataFrame::FloatColumn{std::nullopt}));
}

TEST_F(LimitTest, PreservesSelectionsAndIndependentPlans) {
    const auto pending = frame.select({"score", "name"});
    const auto one_row = pending.limit(1);
    const auto zero_rows = pending.limit(0);
    const auto limited = one_row.select({"name", "score"}).execute();
    EXPECT_EQ(limited.column_names(), (std::vector<std::string>{"name", "score"}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(limited.column(0)), (DataFrame::StringColumn{"Alice"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(limited.column(1)), (DataFrame::FloatColumn{1.5}));
    EXPECT_EQ(zero_rows.execute().row_count(), 0);
    EXPECT_EQ(pending.execute().row_count(), 2);
    EXPECT_EQ(pending.limit(1).limit(2).execute().row_count(), 1);
    EXPECT_EQ(pending.limit(2).limit(1).execute().row_count(), 1);
    EXPECT_EQ(pending.limit(0).limit(2).execute().row_count(), 0);
}

class CountTest : public FilterTest {};

TEST_F(CountTest, CountsNonNullValuesForEveryColumnType) {
    for (const auto& column : {"id", "name", "score"}) {
        const auto counted = frame.aggregate(column, AggregateFn::Count).execute();
        EXPECT_EQ(counted.column_names(), (std::vector<std::string>{std::string{"count_"} + column}));
        EXPECT_EQ(counted.row_count(), 1);
        const std::int64_t expected = std::string{column} == "score" ? 1 : 2;
        EXPECT_EQ(std::get<DataFrame::IntColumn>(counted.column(0)), (DataFrame::IntColumn{expected}));
    }
}

TEST_F(CountTest, QueuesAggregationAndLeavesOriginalUntouched) {
    const auto* original_column = &frame.column(0);
    const auto pending = frame.aggregate("id", AggregateFn::Count);
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"count_id"}));
    EXPECT_EQ(pending.row_count(), 2); // Backing rows are unchanged until execution.
    EXPECT_THROW(pending.column(0), std::logic_error);

    const auto first = pending.execute();
    const auto second = pending.execute();
    EXPECT_EQ(first.column(0), second.column(0));
    EXPECT_NE(&first.column(0), &second.column(0));
    EXPECT_EQ(&first.execute().column(0), &first.column(0));
    EXPECT_EQ(&frame.column(0), original_column);
    EXPECT_EQ(frame.column_names(), (std::vector<std::string>{"id", "name", "score"}));
    EXPECT_EQ(frame.row_count(), 2);
}

TEST_F(CountTest, SupportsCustomNamesIncludingExistingInputNames) {
    const auto named = frame.aggregate("score", AggregateFn::Count, "available_scores").execute();
    EXPECT_EQ(named.column_names(), (std::vector<std::string>{"available_scores"}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(named.column(0)), (DataFrame::IntColumn{1}));

    const auto reused_name = frame.aggregate("name", AggregateFn::Count, "name");
    EXPECT_NO_THROW(reused_name.filter({"name", CompareOp::Equal, std::int64_t{2}}));
    EXPECT_THROW(reused_name.filter({"name", CompareOp::Equal, std::string{"Alice"}}), std::invalid_argument);
    EXPECT_THROW(reused_name.column(0), std::logic_error);
    EXPECT_EQ(reused_name.filter({"name", CompareOp::Equal, 2.0}).execute().row_count(), 1);
    EXPECT_EQ(frame.aggregate("id", AggregateFn::Count, "").column_names(),
              (std::vector<std::string>{"count_id"}));
}

TEST_F(CountTest, EmptyAndAllNullColumnsProduceOneRowContainingZero) {
    const auto empty = frame.limit(0).aggregate("id", AggregateFn::Count).execute();
    EXPECT_EQ(empty.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(empty.column(0)), (DataFrame::IntColumn{0}));
    const auto nulls = parse("value\n\n\n").aggregate("value", AggregateFn::Count).execute();
    EXPECT_EQ(nulls.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(nulls.column(0)), (DataFrame::IntColumn{0}));
    const auto header_only = parse("value\n").aggregate("value", AggregateFn::Count).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(header_only.column(0)), (DataFrame::IntColumn{0}));
}

TEST_F(CountTest, RejectsUnavailableColumnsAndInvalidFunctionsImmediately) {
    EXPECT_THROW(frame.aggregate("missing", AggregateFn::Count), std::invalid_argument);
    EXPECT_THROW(frame.select({"id"}).aggregate("score", AggregateFn::Count), std::invalid_argument);
    EXPECT_THROW(frame.select({}).aggregate("id", AggregateFn::Count), std::invalid_argument);
    for (const auto function : {static_cast<AggregateFn>(999)}) {
        EXPECT_THROW(frame.aggregate("id", function), std::invalid_argument);
        EXPECT_THROW(frame.aggregate("id", function, "custom"), std::invalid_argument);
    }
}

TEST_F(CountTest, ComposesWithFiltersSelectionsAndLimitsInOrder) {
    const auto counted = frame.select({"score", "id"})
        .filter({"id", CompareOp::Equal, std::int64_t{2}})
        .limit(1).aggregate("score", AggregateFn::Count).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(counted.column(0)), (DataFrame::IntColumn{0}));

    const auto limited_count = frame.limit(1).aggregate("id", AggregateFn::Count).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(limited_count.column(0)), (DataFrame::IntColumn{1}));
    const auto count_then_limit = frame.aggregate("id", AggregateFn::Count).limit(0).execute();
    EXPECT_EQ(count_then_limit.row_count(), 0);
    EXPECT_TRUE(std::get<DataFrame::IntColumn>(count_then_limit.column(0)).empty());
}

TEST_F(CountTest, ValidatesAndExecutesQueriesAgainstPendingAggregateResult) {
    const auto pending = frame.aggregate("id", AggregateFn::Count, "total");
    EXPECT_THROW(pending.select({"id"}), std::invalid_argument);
    EXPECT_THROW(pending.filter({"total", CompareOp::Equal, std::string{"2"}}), std::invalid_argument);
    const auto selected = pending.select({"total"});
    EXPECT_THROW(selected.column(0), std::logic_error);
    EXPECT_EQ(selected.filter({"total", CompareOp::Greater, 1.0}).execute().row_count(), 1);
    EXPECT_EQ(selected.filter({"total", CompareOp::Greater, std::int64_t{2}}).execute().row_count(), 0);

    const auto counted_again = pending.aggregate("total", AggregateFn::Count).execute();
    EXPECT_EQ(counted_again.column_names(), (std::vector<std::string>{"count_total"}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(counted_again.column(0)), (DataFrame::IntColumn{1}));
    EXPECT_EQ(pending.execute().column_names(), (std::vector<std::string>{"total"}));
}

TEST_F(CountTest, BranchesAndArgumentCopiesStayIndependent) {
    std::string input = "id";
    std::string output = "total";
    const auto first = frame.aggregate(input, AggregateFn::Count, output);
    input = "score";
    output = "other";
    const auto second = frame.aggregate(input, AggregateFn::Count, output);
    EXPECT_EQ(first.execute().column_names(), (std::vector<std::string>{"total"}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(first.execute().column(0)), (DataFrame::IntColumn{2}));
    EXPECT_EQ(second.execute().column_names(), (std::vector<std::string>{"other"}));
    EXPECT_EQ(std::get<DataFrame::IntColumn>(second.execute().column(0)), (DataFrame::IntColumn{1}));
}

class MinMaxTest : public FilterTest,
                   public testing::WithParamInterface<AggregateFn> {};

TEST_P(MinMaxTest, FindsExtremesForEachTypeAndSkipsNulls) {
    const auto input = parse("id,name,score\n-3,Zoe,2.5\n4,Alice,-1.25\n0,Bob,\n-3,Zoe,2.5\n");
    const bool is_min = GetParam() == AggregateFn::Min;
    const std::string prefix = is_min ? "min_" : "max_";
    const auto integers = input.aggregate("id", GetParam()).execute();
    EXPECT_EQ(integers.column_names(), (std::vector<std::string>{prefix + "id"}));
    EXPECT_EQ(integers.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(integers.column(0)), (DataFrame::IntColumn{is_min ? -3 : 4}));
    const auto strings = input.aggregate("name", GetParam()).execute();
    EXPECT_EQ(strings.column_names(), (std::vector<std::string>{prefix + "name"}));
    EXPECT_EQ(std::get<DataFrame::StringColumn>(strings.column(0)),
              (DataFrame::StringColumn{is_min ? "Alice" : "Zoe"}));
    const auto floats = input.aggregate("score", GetParam()).execute();
    EXPECT_EQ(floats.column_names(), (std::vector<std::string>{prefix + "score"}));
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(floats.column(0)), (DataFrame::FloatColumn{is_min ? -1.25 : 2.5}));
}

TEST_P(MinMaxTest, EmptyResultsContainOneTypedNull) {
    const auto empty = frame.limit(0);
    const auto integers = empty.aggregate("id", GetParam()).execute();
    EXPECT_EQ(integers.row_count(), 1);
    EXPECT_EQ(std::get<DataFrame::IntColumn>(integers.column(0)), (DataFrame::IntColumn{std::nullopt}));
    const auto strings = empty.aggregate("name", GetParam()).execute();
    EXPECT_EQ(std::get<DataFrame::StringColumn>(strings.column(0)), (DataFrame::StringColumn{std::nullopt}));
    const auto floats = empty.aggregate("score", GetParam()).execute();
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(floats.column(0)), (DataFrame::FloatColumn{std::nullopt}));

    const auto null_float = frame.filter({"id", CompareOp::Equal, std::int64_t{2}})
        .aggregate("score", GetParam()).execute();
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(null_float.column(0)), (DataFrame::FloatColumn{std::nullopt}));
    const auto null_string = parse("value\n\n\n").aggregate("value", GetParam()).execute();
    EXPECT_EQ(std::get<DataFrame::StringColumn>(null_string.column(0)), (DataFrame::StringColumn{std::nullopt}));
}

TEST_P(MinMaxTest, CustomNamesAndPendingTypesSupportFurtherQueries) {
    const auto strings = frame.aggregate("name", GetParam(), "extreme");
    EXPECT_EQ(strings.column_names(), (std::vector<std::string>{"extreme"}));
    EXPECT_THROW(strings.column(0), std::logic_error);
    EXPECT_THROW(strings.filter({"extreme", CompareOp::Equal, 1.0}), std::invalid_argument);
    const auto expected_name = GetParam() == AggregateFn::Min ? "Alice" : "Bob";
    EXPECT_EQ(strings.select({"extreme"})
                  .filter({"extreme", CompareOp::Equal, std::string{expected_name}}).execute().row_count(), 1);
    const auto floats = frame.aggregate("score", GetParam(), "name");
    EXPECT_THROW(floats.filter({"name", CompareOp::Equal, std::string{"Alice"}}), std::invalid_argument);
    EXPECT_EQ(floats.filter({"name", CompareOp::Greater, std::int64_t{1}}).execute().row_count(), 1);
    EXPECT_THROW(strings.select({"name"}), std::invalid_argument);
}

TEST_P(MinMaxTest, PreservesQueryOrderAndSupportsRepeatedAggregation) {
    const auto limited = frame.limit(1).select({"id"}).aggregate("id", GetParam(), "value").execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(limited.column(0)), (DataFrame::IntColumn{1}));
    const auto filtered = frame.filter({"id", CompareOp::Equal, std::int64_t{2}})
        .aggregate("id", GetParam(), "value").limit(1).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(filtered.column(0)), (DataFrame::IntColumn{2}));
    const auto pending = frame.aggregate("score", GetParam(), "value");
    const auto repeated = pending.aggregate("value", GetParam(), "again").execute();
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(repeated.column(0)), (DataFrame::FloatColumn{1.5}));
    const auto null_count = frame.limit(0).aggregate("id", GetParam(), "value")
        .aggregate("value", AggregateFn::Count).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(null_count.column(0)), (DataFrame::IntColumn{0}));
}

TEST_P(MinMaxTest, PreservesInt64BoundaryValuesWithoutRounding) {
    const auto input = parse("value\n9223372036854775807\n-9223372036854775808\n9007199254740993\n");
    const auto result = input.aggregate("value", GetParam()).execute();
    const auto expected = GetParam() == AggregateFn::Min
        ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(result.column(0)), (DataFrame::IntColumn{expected}));
}

TEST_P(MinMaxTest, KeepsOriginalAndPendingPlansUnchanged) {
    const auto* original_column = &frame.column(0);
    const auto pending = frame.aggregate("id", GetParam(), "extreme");
    const auto first = pending.execute();
    const auto second = pending.execute();
    EXPECT_EQ(first.column(0), second.column(0));
    EXPECT_NE(&first.column(0), &second.column(0));
    EXPECT_EQ(&first.execute().column(0), &first.column(0));
    EXPECT_EQ(&frame.column(0), original_column);
    EXPECT_EQ(frame.row_count(), 2);
    EXPECT_THROW(pending.column(0), std::logic_error);
}

INSTANTIATE_TEST_SUITE_P(
    Extremes, MinMaxTest, testing::Values(AggregateFn::Min, AggregateFn::Max),
    [](const testing::TestParamInfo<AggregateFn>& info) {
        return info.param == AggregateFn::Min ? "Min" : "Max";
    });

class NumericAggregateTest : public FilterTest,
                             public testing::WithParamInterface<AggregateFn> {};

TEST_P(NumericAggregateTest, SkipsNullsAndUsesCorrectOutputTypes) {
    const auto input = parse("integer,float\n10,1.5\n,2.25\n-3,\n0,-0.75\n");
    const auto integers = input.aggregate("integer", GetParam()).execute();
    const auto floats = input.aggregate("float", GetParam()).execute();
    EXPECT_EQ(integers.row_count(), 1);
    EXPECT_EQ(floats.row_count(), 1);
    if (GetParam() == AggregateFn::Sum) {
        EXPECT_EQ(integers.column_names(), (std::vector<std::string>{"sum_integer"}));
        EXPECT_EQ(std::get<DataFrame::IntColumn>(integers.column(0)), (DataFrame::IntColumn{7}));
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(floats.column(0)), (DataFrame::FloatColumn{3.0}));
    } else {
        EXPECT_EQ(integers.column_names(), (std::vector<std::string>{"avg_integer"}));
        EXPECT_NEAR(std::get<DataFrame::FloatColumn>(integers.column(0))[0].value(), 7.0 / 3.0, 1e-12);
        EXPECT_NEAR(std::get<DataFrame::FloatColumn>(floats.column(0))[0].value(), 1.0, 1e-12);
    }
}

TEST_P(NumericAggregateTest, RejectsStringsImmediatelyIncludingPendingStringResults) {
    EXPECT_THROW(frame.aggregate("name", GetParam()), std::invalid_argument);
    EXPECT_THROW(frame.aggregate("name", GetParam(), "custom"), std::invalid_argument);
    EXPECT_THROW(frame.aggregate("name", AggregateFn::Min, "value")
                     .aggregate("value", GetParam()), std::invalid_argument);
    EXPECT_THROW(frame.select({"name"}).aggregate("id", GetParam()), std::invalid_argument);
    const auto count_then_numeric = frame.aggregate("name", AggregateFn::Count, "value")
        .aggregate("value", GetParam()).execute();
    EXPECT_EQ(count_then_numeric.row_count(), 1);
}

TEST_P(NumericAggregateTest, HandlesEmptyAndAllNullNumericInput) {
    const auto empty = frame.limit(0);
    const auto integers = empty.aggregate("id", GetParam()).execute();
    const auto floats = empty.aggregate("score", GetParam()).execute();
    const auto nulls = frame.filter({"id", CompareOp::Equal, std::int64_t{2}})
        .aggregate("score", GetParam()).execute();
    EXPECT_EQ(integers.row_count(), 1);
    EXPECT_EQ(nulls.row_count(), 1);
    if (GetParam() == AggregateFn::Sum) {
        EXPECT_EQ(std::get<DataFrame::IntColumn>(integers.column(0)), (DataFrame::IntColumn{0}));
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(floats.column(0)), (DataFrame::FloatColumn{0.0}));
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(nulls.column(0)), (DataFrame::FloatColumn{0.0}));
    } else {
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(integers.column(0)), (DataFrame::FloatColumn{std::nullopt}));
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(floats.column(0)), (DataFrame::FloatColumn{std::nullopt}));
        EXPECT_EQ(std::get<DataFrame::FloatColumn>(nulls.column(0)), (DataFrame::FloatColumn{std::nullopt}));
    }
}

TEST_P(NumericAggregateTest, CustomNamesAndChainingPreserveIndependentPlans) {
    const auto pending = frame.aggregate("id", GetParam(), "name");
    EXPECT_EQ(pending.column_names(), (std::vector<std::string>{"name"}));
    EXPECT_THROW(pending.column(0), std::logic_error);
    EXPECT_THROW(pending.filter({"name", CompareOp::Equal, std::string{"Alice"}}), std::invalid_argument);
    EXPECT_EQ(pending.select({"name"}).filter({"name", CompareOp::Greater, 1.0}).execute().row_count(), 1);
    EXPECT_EQ(pending.limit(0).execute().row_count(), 0);
    const auto first = pending.execute();
    const auto second = pending.execute();
    EXPECT_EQ(first.column(0), second.column(0));
    EXPECT_NE(&first.column(0), &second.column(0));
    EXPECT_EQ(&first.execute().column(0), &first.column(0));
    EXPECT_EQ(frame.row_count(), 2);
    EXPECT_EQ(frame.column_names(), (std::vector<std::string>{"id", "name", "score"}));

    const auto limited = frame.select({"score", "id"}).limit(1)
        .aggregate("id", GetParam(), "value").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(limited.column(0)), (DataFrame::FloatColumn{1.0}));
    const auto repeated = pending.aggregate("name", GetParam(), "again").execute();
    EXPECT_EQ(repeated.column(0), first.column(0));
}

INSTANTIATE_TEST_SUITE_P(
    NumericFunctions, NumericAggregateTest, testing::Values(AggregateFn::Sum, AggregateFn::Avg),
    [](const testing::TestParamInfo<AggregateFn>& info) {
        return info.param == AggregateFn::Sum ? "Sum" : "Avg";
    });

TEST_F(FilterTest, IntegerSumPreservesExactValuesAndChecksOverflow) {
    const auto exact = parse("value\n9007199254740993\n2\n").aggregate("value", AggregateFn::Sum).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(exact.column(0)), (DataFrame::IntColumn{9007199254740995}));
    const auto mixed = parse("value\n9223372036854775807\n-9223372036854775808\n2\n")
        .aggregate("value", AggregateFn::Sum).execute();
    EXPECT_EQ(std::get<DataFrame::IntColumn>(mixed.column(0)), (DataFrame::IntColumn{1}));
    const auto positive_overflow = parse("value\n9223372036854775807\n1\n").aggregate("value", AggregateFn::Sum);
    EXPECT_THROW(positive_overflow.execute(), std::overflow_error);
    const auto negative_overflow = parse("value\n-9223372036854775808\n-1\n").aggregate("value", AggregateFn::Sum);
    EXPECT_THROW(negative_overflow.execute(), std::overflow_error);
    EXPECT_EQ(frame.row_count(), 2);
}

TEST_F(FilterTest, FloatSumRejectsOverflow) {
    const auto positive = parse("value\n1e308\n1e308\n").aggregate("value", AggregateFn::Sum);
    EXPECT_THROW(positive.execute(), std::overflow_error);
    const auto negative = parse("value\n-1e308\n-1e308\n").aggregate("value", AggregateFn::Sum);
    EXPECT_THROW(negative.execute(), std::overflow_error);
}

TEST_F(FilterTest, AverageReturnsFractionsForIntegerInput) {
    const auto average = frame.aggregate("id", AggregateFn::Avg).execute();
    EXPECT_EQ(std::get<DataFrame::FloatColumn>(average.column(0)), (DataFrame::FloatColumn{1.5}));
    const auto nullable = parse("value\n\n-3\n\n2\n").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(nullable.column(0))[0].value(), -0.5);
}

TEST_F(FilterTest, IntegerAveragePreservesCancellationBeforeFloatingConversion) {
    const auto boundaries = parse("value\n9223372036854775807\n-9223372036854775808\n")
        .aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(boundaries.column(0))[0].value(), -0.5);
    const auto near_double_precision = parse("value\n9007199254740993\n-9007199254740992\n")
        .aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(near_double_precision.column(0))[0].value(), 0.5);
    const auto exact_zero = parse("value\n-9223372036854775808\n9223372036854775807\n1\n")
        .aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(exact_zero.column(0))[0].value(), 0.0);
    const auto positive_carries = parse("value\n5\n5\n5\n").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(positive_carries.column(0))[0].value(), 5.0);
    const auto negative_carries = parse("value\n-5\n-5\n-5\n").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(negative_carries.column(0))[0].value(), -5.0);
}

TEST_F(FilterTest, AverageAvoidsOverflowWhenTheMeanIsRepresentable) {
    const auto large_floats = parse("value\n1e308\n1e308\n").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(large_floats.column(0))[0].value(), 1e308);
    const auto opposite_signs = parse("value\n-1e308\n1e308\n").aggregate("value", AggregateFn::Avg).execute();
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(opposite_signs.column(0))[0].value(), 0.0);
    const auto large_integers = parse("value\n9223372036854775807\n9223372036854775807\n")
        .aggregate("value", AggregateFn::Avg).execute();
    const double expected = static_cast<double>(std::numeric_limits<std::int64_t>::max());
    EXPECT_DOUBLE_EQ(std::get<DataFrame::FloatColumn>(large_integers.column(0))[0].value(), expected);
}

class OptimizerTest : public FilterTest {};

TEST_F(OptimizerTest, FusesFiltersAndDropsSelectionBeforeAggregation) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{0}})
        .filter({"score", CompareOp::Greater, 0.0})
        .select({"score"}).aggregate("score", AggregateFn::Max);
    EXPECT_EQ(pending.explain(false),
              "SOURCE\nFILTER\nFILTER\nSELECT [score]\nAGGREGATE max_score -> max_score\n");
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nAGGREGATE max_score -> max_score\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::FloatColumn{1.5}}));
    EXPECT_EQ(pending.execute().explain(), "SOURCE\n");
}

TEST_F(OptimizerTest, MovesLimitsBeforeSelectionsAndCombinesRepeatedOperations) {
    const auto pending = frame.select({"name", "id"}).limit(2)
        .select({"id"}).limit(1).limit(3);
    EXPECT_EQ(pending.explain(), "SOURCE\nLIMIT 1\nSELECT [id]\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::IntColumn{1}}));
    const auto empty_columns = frame.select({"name"}).limit(2).select({}).limit(1);
    EXPECT_EQ(empty_columns.explain(), "SOURCE\nLIMIT 1\nSELECT []\n");
    EXPECT_EQ(empty_columns.execute().row_count(), 1);
    EXPECT_TRUE(empty_columns.execute().column_names().empty());
}

TEST_F(OptimizerTest, KeepsFiltersOnTheirOriginalSideOfLimitsAndAggregates) {
    const Predicate second{"id", CompareOp::Greater, std::int64_t{1}};
    const auto limit_first = frame.select({"id"}).limit(1).filter(second);
    EXPECT_EQ(limit_first.explain(), "SOURCE\nLIMIT 1\nFILTER\nSELECT [id]\n");
    EXPECT_EQ(limit_first.execute().row_count(), 0);
    EXPECT_EQ(frame.filter(second).limit(1).execute().row_count(), 1);

    const auto aggregated = frame.aggregate("id", AggregateFn::Sum, "id").filter(second);
    EXPECT_EQ(aggregated.explain(), "SOURCE\nAGGREGATE sum_id -> id\nFILTER\n");
    EXPECT_EQ(aggregated.execute().column(0), (DataFrame::Column{DataFrame::IntColumn{3}}));
    EXPECT_EQ(frame.limit(0).aggregate("id", AggregateFn::Count).execute().row_count(), 1);
    EXPECT_EQ(frame.aggregate("id", AggregateFn::Count).limit(0).execute().row_count(), 0);
}

TEST_F(OptimizerTest, BranchesKeepTheirOriginalPlansAfterOptimization) {
    const auto shared = frame.select({"name", "id"}).limit(2);
    const auto ids = shared.select({"id"}).limit(1);
    const auto names = shared.select({"name"}).limit(0);
    const auto original = shared.explain(false);
    EXPECT_EQ(ids.explain(), "SOURCE\nLIMIT 1\nSELECT [id]\n");
    EXPECT_EQ(names.explain(), "SOURCE\nLIMIT 0\nSELECT [name]\n");
    EXPECT_EQ(ids.execute().column(0), (DataFrame::Column{DataFrame::IntColumn{1}}));
    EXPECT_EQ(names.execute().row_count(), 0);
    EXPECT_EQ(shared.execute().row_count(), 2);
    EXPECT_EQ(shared.explain(false), original);
    EXPECT_THROW(ids.select({"name"}), std::invalid_argument);
    EXPECT_THROW(names.filter({"id", CompareOp::Equal, std::int64_t{1}}), std::invalid_argument);
}

TEST_F(OptimizerTest, DoesNotEliminateAggregateErrorsBeforeZeroLimit) {
    const auto pending = parse("id\n9223372036854775807\n1\n")
        .select({"id"}).aggregate("id", AggregateFn::Sum).limit(0);
    EXPECT_THROW(pending.execute(), std::overflow_error);
}

TEST_F(OptimizerTest, DefersSelectionUntilAfterFiltering) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{1}})
        .select({"name", "id"});
    EXPECT_EQ(pending.explain(false), "SOURCE\nFILTER\nSELECT [name, id]\n");
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nSELECT [name, id]\n");
    const auto result = pending.execute();
    EXPECT_EQ(result.column_names(), (std::vector<std::string>{"name", "id"}));
    EXPECT_EQ(result.column(0), (DataFrame::Column{DataFrame::StringColumn{"Bob"}}));
    EXPECT_EQ(result.column(1), (DataFrame::Column{DataFrame::IntColumn{2}}));
    EXPECT_EQ(pending.explain(false), "SOURCE\nFILTER\nSELECT [name, id]\n");
}

TEST_F(OptimizerTest, KeepsFilterBeforeSelectionThatDropsARequiredColumn) {
    const auto pending = frame.filter({"score", CompareOp::Greater, 0.0}).select({"name"});
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nSELECT [name]\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::StringColumn{"Alice"}}));
    const auto no_columns = frame.filter({"score", CompareOp::Greater, 0.0}).select({});
    EXPECT_EQ(no_columns.explain(), "SOURCE\nFILTER\nSELECT []\n");
    EXPECT_EQ(no_columns.execute().row_count(), 1);
}

TEST_F(OptimizerTest, TracksColumnsInEveryNestedExpressionBranch) {
    const auto input = parse("id,name,score\n1,Alice,1.5\n2,Bob,\n3,Carol,3.5\n4,Dan,-2.5\n");
    const FilterExpression second_or_later(Predicate{"id", CompareOp::Greater, std::int64_t{1}});
    const FilterExpression negative(Predicate{"score", CompareOp::Less, 0.0});
    const FilterExpression alice(Predicate{"name", CompareOp::Equal, std::string{"Alice"}});
    const auto pending = input.filter((second_or_later & ~negative) | alice).select({"id"});
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nSELECT [id]\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::IntColumn{1, 3}}));

    const auto retained = input.filter((second_or_later & ~negative) | alice)
        .select({"score", "name", "id"});
    EXPECT_EQ(retained.explain(), "SOURCE\nFILTER\nSELECT [score, name, id]\n");
    EXPECT_EQ(retained.execute().column(2), pending.execute().column(0));
}

TEST_F(OptimizerTest, PreservesRowOperationOrderAcrossSelections) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{0}})
        .select({"name", "id"}).limit(1)
        .filter({"id", CompareOp::Greater, std::int64_t{1}}).select({"name"});
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nLIMIT 1\nFILTER\nSELECT [name]\n");
    EXPECT_EQ(pending.execute().row_count(), 0);
    EXPECT_EQ(pending.execute().column_names(), (std::vector<std::string>{"name"}));
}

TEST_F(OptimizerTest, KeepsFinalColumnOrderWhileFusingFiltersAcrossSelections) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{0}})
        .select({"id", "name", "score"})
        .filter({"name", CompareOp::Equal, std::string{"Alice"}}).select({"name", "id"});
    EXPECT_EQ(pending.explain(), "SOURCE\nFILTER\nSELECT [name, id]\n");
    const auto result = pending.execute();
    EXPECT_EQ(result.column_names(), (std::vector<std::string>{"name", "id"}));
    EXPECT_EQ(result.column(0), (DataFrame::Column{DataFrame::StringColumn{"Alice"}}));
    EXPECT_EQ(result.column(1), (DataFrame::Column{DataFrame::IntColumn{1}}));
}

TEST_F(OptimizerTest, KeepsReusedAggregateNamesAndTypesBehindTheirProducer) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{0}})
        .aggregate("id", AggregateFn::Avg, "name")
        .filter({"name", CompareOp::Greater, 1.0}).select({"name"});
    EXPECT_EQ(pending.explain(),
              "SOURCE\nFILTER\nAGGREGATE avg_id -> name\nFILTER\nSELECT [name]\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::FloatColumn{1.5}}));
}

TEST_F(OptimizerTest, PipelineKeepsRowIndicesAcrossFiltersAndLimits) {
    const auto input = parse("id,name,score\n1,A,1.0\n2,B,\n3,C,3.0\n4,D,4.0\n5,E,5.0\n");
    const auto pending = input.select({"score", "id"})
        .filter({"id", CompareOp::GreaterEqual, std::int64_t{2}}).limit(3)
        .filter({"score", CompareOp::Greater, 0.0}).limit(1).select({"id", "score"});
    const auto result = pending.execute();
    EXPECT_EQ(result.column_names(), (std::vector<std::string>{"id", "score"}));
    EXPECT_EQ(result.column(0), (DataFrame::Column{DataFrame::IntColumn{3}}));
    EXPECT_EQ(result.column(1), (DataFrame::Column{DataFrame::FloatColumn{3.0}}));
    EXPECT_EQ(input.row_count(), 5);
    EXPECT_EQ(pending.execute().column(0), result.column(0));
}

TEST_F(OptimizerTest, DeferredProjectionKeepsEarlierFilterColumnsAvailable) {
    const auto pending = frame.filter({"score", CompareOp::Greater, 0.0})
        .select({"score", "id"}).limit(2)
        .filter({"id", CompareOp::Greater, std::int64_t{0}}).select({"id"});
    EXPECT_EQ(pending.explain(),
              "SOURCE\nFILTER\nLIMIT 2\nFILTER\nSELECT [id]\n");
    EXPECT_EQ(pending.execute().column(0), (DataFrame::Column{DataFrame::IntColumn{1}}));
}

TEST_F(OptimizerTest, PipelineLimitBeforeFilterRestrictsTheInputPrefix) {
    const auto input = parse("id,score\n1,1.0\n2,\n3,3.0\n4,4.0\n");
    const auto result = input.limit(3).filter({"id", CompareOp::GreaterEqual, std::int64_t{2}})
        .select({"score", "id"}).limit(1).filter({"score", CompareOp::Greater, 0.0}).execute();
    EXPECT_EQ(result.row_count(), 0);
    EXPECT_EQ(result.column_names(), (std::vector<std::string>{"score", "id"}));
    EXPECT_TRUE(std::get<DataFrame::FloatColumn>(result.column(0)).empty());
    EXPECT_TRUE(std::get<DataFrame::IntColumn>(result.column(1)).empty());
}

TEST_F(OptimizerTest, SelectionAndLimitsPreserveTypesAndStorageIsolation) {
    for (const auto count : {std::size_t{1}, frame.row_count(), std::numeric_limits<std::size_t>::max()}) {
        const auto result = frame.select({"score"}).limit(count).execute();
        EXPECT_EQ(result.row_count(), std::min(count, frame.row_count()));
        EXPECT_EQ(result.column_names(), (std::vector<std::string>{"score"}));
        EXPECT_EQ(result.column(0), frame.limit(count).select({"score"}).execute().column(0));
        EXPECT_NE(&result.column(0), &frame.column(2));
    }
}

TEST_F(OptimizerTest, RewritesMatchExecutingEveryOperationSeparately) {
    const auto input = parse("id,name,score\n1,Alice,1.5\n2,Bob,\n3,Carol,3.5\n4,Dan,-2.5\n");
    using Operation = std::function<DataFrame(const DataFrame&)>;
    const std::vector<Operation> operations{
        [](const auto& df) { return df.filter({"id", CompareOp::Greater, std::int64_t{1}}); },
        [](const auto& df) { return df.filter({"score", CompareOp::Greater, 0.0}); },
        [](const auto& df) {
            return df.filter(~FilterExpression(Predicate{"score", CompareOp::Less, 0.0})
                | FilterExpression(Predicate{"id", CompareOp::Equal, std::int64_t{2}}));
        },
        [](const auto& df) { return df.select({"name", "id"}); },
        [](const auto& df) { return df.select({"id", "name"}); },
        [](const auto& df) { return df.select({"score", "id"}); },
        [](const auto& df) { return df.select({"id"}); },
        [](const auto& df) { return df.select({}); },
        [](const auto& df) { return df.limit(0); },
        [](const auto& df) { return df.limit(1); },
        [](const auto& df) { return df.limit(3); },
        [](const auto& df) { return df.aggregate("id", AggregateFn::Count, "id"); },
        [](const auto& df) { return df.aggregate("id", AggregateFn::Sum, "id"); },
        [](const auto& df) { return df.aggregate("score", AggregateFn::Avg, "id"); },
        [](const auto& df) { return df.aggregate("id", AggregateFn::Avg, "name"); },
        [](const auto& df) { return df.filter({"name", CompareOp::Equal, std::string{"Alice"}}); },
    };
    // Catch only construction errors; execution errors must still fail the test.
    const auto append = [](const Operation& op, const DataFrame& df) -> std::optional<DataFrame> {
        try { return op(df); }
        catch (const std::invalid_argument&) { return std::nullopt; }
    };
    const auto check = [&](const auto& self, const DataFrame& pending,
                           const DataFrame& eager, int depth) -> void {
        if (depth == 0) return;
        for (std::size_t i = 0; i < operations.size(); ++i) {
            SCOPED_TRACE("operation=" + std::to_string(i) + "\n" + pending.explain(false));
            const auto next = append(operations[i], pending);
            const auto next_eager = append(operations[i], eager);
            ASSERT_EQ(next.has_value(), next_eager.has_value());
            if (!next) continue;
            const auto actual = next->execute();
            const auto expected = next_eager->execute();
            ASSERT_EQ(actual.column_names(), expected.column_names());
            ASSERT_EQ(actual.row_count(), expected.row_count());
            for (std::size_t column = 0; column < actual.column_names().size(); ++column) {
                ASSERT_EQ(actual.column(column), expected.column(column));
            }
            self(self, *next, expected, depth - 1);
        }
    };
    check(check, input, input, 4);
}

class SimdFilterTest : public FilterTest, public testing::WithParamInterface<CompareOp> {};

TEST_P(SimdFilterTest, NumericComparisonsMatchScalarWithNullsAndOddTails) {
    for (const auto count : {63, 64, 65, 127, 128, 129, 137}) {
        SCOPED_TRACE(count);
        std::ostringstream csv;
        csv << "id,integer,floating\n";
        for (int row = 0; row < count; ++row) {
            csv << row << ',';
            if (row % 11) csv << row % 5 - 2;
            csv << ',';
            if (row % 7) csv << static_cast<double>(row % 5) - 2.5;
            csv << '\n';
        }
        const auto input = parse(csv.str());
        for (const auto& predicate : {Predicate{"integer", GetParam(), std::int64_t{0}},
                                      Predicate{"floating", GetParam(), 0.5}}) {
            const FilterExpression expression(predicate);
            // Double NOT forces the existing scalar evaluator without changing null behavior.
            const auto scalar = input.filter(~~expression).select({"id"}).execute();
            EXPECT_EQ(input.filter(expression).select({"id"}).execute().column(0), scalar.column(0));
            const FilterExpression skip(Predicate{"id", CompareOp::NotEqual, std::int64_t{25}});
            const auto indexed = input.filter(~~skip).limit(130);
            EXPECT_EQ(indexed.filter(expression).select({"id"}).execute().column(0),
                      indexed.filter(~~expression).select({"id"}).execute().column(0));
        }
    }
}

TEST_P(SimdFilterTest, FloatNanAndInfinityPredicatesMatchScalar) {
    std::ostringstream csv;
    csv << "id,value\n";
    for (int row = 0; row < 137; ++row) {
        csv << row << ',';
        if (row % 9) csv << row << ".5";
        csv << '\n';
    }
    const auto input = parse(csv.str());
    for (const auto value : {std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity(), -0.0}) {
        const FilterExpression expression(Predicate{"value", GetParam(), value});
        EXPECT_EQ(input.filter(expression).select({"id"}).execute().column(0),
                  input.filter(~~expression).select({"id"}).execute().column(0));
    }
}

TEST_P(SimdFilterTest, ExactIntegerBoundariesAndMixedComparisonsMatchScalar) {
    const std::int64_t values[] = {std::numeric_limits<std::int64_t>::min(),
        std::numeric_limits<std::int64_t>::max(), 9007199254740992, 9007199254740993, -1, 0};
    std::ostringstream csv;
    csv << "id,value\n";
    for (int row = 0; row < 137; ++row) csv << row << ',' << values[row % 6] << '\n';
    const auto input = parse(csv.str());
    for (const auto value : values) {
        const FilterExpression expression(Predicate{"value", GetParam(), value});
        EXPECT_EQ(input.filter(expression).select({"id"}).execute().column(0),
                  input.filter(~~expression).select({"id"}).execute().column(0));
    }
    const FilterExpression mixed(Predicate{"value", GetParam(), 9007199254740992.0});
    EXPECT_EQ(input.filter(mixed).select({"id"}).execute().column(0),
              input.filter(~~mixed).select({"id"}).execute().column(0));
}

INSTANTIATE_TEST_SUITE_P(Operators, SimdFilterTest, testing::Values(
    CompareOp::Equal, CompareOp::NotEqual, CompareOp::Less, CompareOp::LessEqual,
    CompareOp::Greater, CompareOp::GreaterEqual));

TEST_F(FilterTest, BatchedAndOrExpressionsPreserveUnknownValues) {
    std::ostringstream csv;
    csv << "id,integer,floating\n";
    for (int row = 0; row < 137; ++row) {
        csv << row << ',';
        if (row % 11) csv << row % 5 - 2;
        csv << ',';
        if (row % 7) csv << static_cast<double>(row % 5) - 2.5;
        csv << '\n';
    }
    const auto input = parse(csv.str());
    const FilterExpression a(Predicate{"integer", CompareOp::GreaterEqual, std::int64_t{0}});
    const FilterExpression b(Predicate{"floating", CompareOp::Less, 0.5});
    const FilterExpression c(Predicate{"id", CompareOp::Equal, std::int64_t{11}});
    for (const auto& expression : {(a & b) | c, a | (b & c), (a | b) & (a | c)}) {
        EXPECT_EQ(input.filter(expression).select({"id"}).execute().column(0),
                  input.filter(~~expression).select({"id"}).execute().column(0));
    }
}

class ParallelDataFrameTest : public SelectTest {
protected:
    static constexpr std::size_t rows = 3 * 65536 + 17;
    void SetUp() override {
        SelectTest::SetUp();
        if (HasFatalFailure()) return;
        std::ofstream output(directory / "input.csv");
        output << "id,name,score\n";
        for (std::size_t row = 0; row < rows; ++row) {
            output << row << ',' << (row % 2 ? "odd" : "even") << ',';
            if (row % 7) output << row << ".5";
            output << '\n';
        }
        output.close();
        ASSERT_TRUE(output);
        frame = read_csv((directory / "input.csv").string());
    }
};

TEST_F(ParallelDataFrameTest, NestedFiltersPreserveOrderTypesAndNullsAcrossChunks) {
    const FilterExpression high(Predicate{"id", CompareOp::GreaterEqual, std::int64_t{50000}});
    const FilterExpression even(Predicate{"name", CompareOp::Equal, std::string{"even"}});
    const FilterExpression low_score(Predicate{"score", CompareOp::Less, 150000.0});
    const auto pending = frame.filter(high & (even | ~low_score)).select({"score", "id", "name"});
    const auto result = pending.execute();
    DataFrame::IntColumn ids;
    DataFrame::FloatColumn scores;
    DataFrame::StringColumn names;
    for (std::size_t row = 50000; row < rows; ++row) {
        if (row % 2 == 0 || (row % 7 != 0 && row >= 150000)) {
            ids.push_back(static_cast<std::int64_t>(row));
            scores.push_back(row % 7 ? std::optional<double>(row + 0.5) : std::nullopt);
            names.push_back(row % 2 ? "odd" : "even");
        }
    }
    EXPECT_EQ(result.row_count(), ids.size());
    EXPECT_EQ(result.column(0), DataFrame::Column{scores});
    EXPECT_EQ(result.column(1), DataFrame::Column{ids});
    EXPECT_EQ(result.column(2), DataFrame::Column{names});
    EXPECT_EQ(frame.row_count(), rows);
    EXPECT_EQ(pending.select({"id"}).execute().column(0), DataFrame::Column{ids});
}

TEST_F(ParallelDataFrameTest, LimitsUseOneGlobalPrefixAcrossChunkBoundaries) {
    const auto result = frame.filter({"id", CompareOp::GreaterEqual, std::int64_t{32761}})
        .limit(100000).filter({"name", CompareOp::Equal, std::string{"even"}})
        .limit(40000).select({"id"}).execute();
    DataFrame::IntColumn expected;
    for (std::int64_t id = 32762; expected.size() < 40000; id += 2) expected.push_back(id);
    EXPECT_EQ(result.column(0), DataFrame::Column{expected});
    const auto prefix = frame.limit(150000)
        .filter({"id", CompareOp::GreaterEqual, std::int64_t{149990}}).select({"id"}).execute();
    EXPECT_EQ(prefix.column(0), (DataFrame::Column{DataFrame::IntColumn{
        149990, 149991, 149992, 149993, 149994, 149995, 149996, 149997, 149998, 149999}}));
}

TEST_F(ParallelDataFrameTest, IndependentColumnsMaterializeWithoutChangingTheSource) {
    const auto result = frame.select({"name", "score", "id"}).execute();
    EXPECT_EQ(result.column(0), frame.column(1));
    EXPECT_EQ(result.column(1), frame.column(2));
    EXPECT_EQ(result.column(2), frame.column(0));
    EXPECT_NE(&result.column(0), &frame.column(1));
    EXPECT_EQ(result.row_count(), rows);
    const auto empty = frame.filter({"id", CompareOp::Less, std::int64_t{0}}).select({"score"}).execute();
    EXPECT_EQ(empty.row_count(), 0);
    EXPECT_TRUE(std::get<DataFrame::FloatColumn>(empty.column(0)).empty());
}

TEST_F(ParallelDataFrameTest, AggregatesConsumeTheOrderedParallelOutput) {
    const auto pending = frame.filter({"id", CompareOp::Greater, std::int64_t{0}});
    const auto mean = pending.aggregate("id", AggregateFn::Avg).execute();
    EXPECT_EQ(mean.column(0), (DataFrame::Column{DataFrame::FloatColumn{rows / 2.0}}));
    const auto count = pending.aggregate("score", AggregateFn::Count).execute();
    EXPECT_EQ(count.column(0), (DataFrame::Column{DataFrame::IntColumn{
        static_cast<std::int64_t>((rows - 1) - (rows - 1) / 7)}}));
}

TEST_F(ParallelDataFrameTest, BatchedFloatFilteringMatchesTheParallelScalarPath) {
    const FilterExpression expression(Predicate{"score", CompareOp::Greater, 100000.0});
    EXPECT_EQ(frame.filter(expression).select({"id"}).execute().column(0),
              frame.filter(~~expression).select({"id"}).execute().column(0));
}

TEST_F(ParallelDataFrameTest, ConcurrentExecutionsShareOnlyImmutableInputs) {
    const auto ids = frame.filter({"id", CompareOp::GreaterEqual, std::int64_t{100000}}).select({"id"});
    const auto odds = frame.filter({"name", CompareOp::Equal, std::string{"odd"}}).select({"score"});
    auto first = std::async(std::launch::async, [&] { return ids.execute(); });
    auto second = std::async(std::launch::async, [&] { return odds.execute(); });
    EXPECT_EQ(first.get().row_count(), rows - 100000);
    EXPECT_EQ(second.get().row_count(), rows / 2);
    EXPECT_EQ(frame.row_count(), rows);
}

} // namespace

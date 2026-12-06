#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>

enum class CompareOp {
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual
};

struct Predicate {
    std::string column;
    CompareOp op;
    std::variant<std::int64_t, double, std::string> value;
};

// Immutable expression tree; shared children keep copied query plans lightweight.
class FilterExpression {
public:
    explicit FilterExpression(Predicate predicate)
        : kind_(Kind::Comparison), predicate_(std::move(predicate)) {}
    FilterExpression operator&(const FilterExpression& other) const {
        return FilterExpression(Kind::And, *this, &other);
    }
    FilterExpression operator|(const FilterExpression& other) const {
        return FilterExpression(Kind::Or, *this, &other);
    }
    FilterExpression operator~() const {
        return FilterExpression(Kind::Not, *this, nullptr);
    }
private:
    friend class DataFrame;
    enum class Kind { Comparison, And, Or, Not };
    Kind kind() const { return kind_; }
    const Predicate& predicate() const { return predicate_; }
    const FilterExpression& left() const { return *left_; }
    const FilterExpression& right() const { return *right_; }
    FilterExpression(Kind kind, const FilterExpression& left, const FilterExpression* right)
        : kind_(kind), left_(std::make_shared<const FilterExpression>(left)),
          right_(right ? std::make_shared<const FilterExpression>(*right) : nullptr) {}
    Kind kind_;
    Predicate predicate_{};
    std::shared_ptr<const FilterExpression> left_, right_;
};

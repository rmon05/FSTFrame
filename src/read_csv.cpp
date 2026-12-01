#include "read_csv.h"

#include <fstream>
#include <charconv>
#include <cmath>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace {

bool is_decimal_float(std::string_view text) {
    std::size_t pos = 0;
    if (pos < text.size() && text[pos] == '-') ++pos;

    bool has_digit = false;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        has_digit = true;
        ++pos;
    }
    if (pos < text.size() && text[pos] == '.') {
        ++pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            has_digit = true;
            ++pos;
        }
    }
    if (!has_digit) return false;

    if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
        ++pos;
        if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) ++pos;
        const auto exponent_start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        if (pos == exponent_start) return false;
    }
    return pos == text.size();
}

template <typename T>
bool parse_number(std::string_view text, T& value) {
    // from_chars accepts a leading minus, but a leading plus needs handling.
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.empty() || text.front() == '-') return false;
    }
    if constexpr (requires(T& parsed) { std::from_chars(text.data(), text.data() + text.size(), parsed); }) {
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || end != text.data() + text.size()) return false;
    } else {
        if (!is_decimal_float(text)) return false;
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        input >> std::noskipws >> value;
        if (!input || input.peek() != std::char_traits<char>::eof()) return false;
    }
    if constexpr (std::is_floating_point_v<T>) return std::isfinite(value);
    return true;
}

DataFrame::Column infer_column(DataFrame::StringColumn strings) {
    bool is_float = false;
    DataFrame::IntColumn integers;
    DataFrame::FloatColumn floats;
    for (std::size_t index = 0; index < strings.size(); ++index) {
        const auto& cell = strings[index];
        if (!cell) {
            if (is_float) floats.emplace_back(std::nullopt);
            else if (!integers.empty()) integers.emplace_back(std::nullopt);
            continue;
        }
        if (!is_float) {
            std::int64_t integer{};
            if (parse_number(*cell, integer)) {
                if (integers.empty()) {
                    integers.reserve(strings.size());
                    integers.resize(index, std::nullopt);
                }
                integers.emplace_back(integer);
                continue;
            }
        }
        double floating{};
        if (!parse_number(*cell, floating)) return strings;
        if (!is_float) {
            floats.reserve(strings.size());
            if (integers.empty()) {
                floats.resize(index, std::nullopt);
            } else {
                for (std::size_t prior = 0; prior < integers.size(); ++prior) {
                    if (!strings[prior]) {
                        floats.emplace_back(std::nullopt);
                        continue;
                    }
                    double previous{};
                    if (!parse_number(*strings[prior], previous)) {
                        throw std::logic_error("Inferred numeric column contains a nonnumeric value");
                    }
                    floats.emplace_back(previous);
                }
            }
            is_float = true;
        }
        floats.emplace_back(floating);
    }
    if (is_float) return floats;
    if (integers.empty()) return strings;
    return integers;
}

// Read logical records, allowing line endings inside quoted fields.
bool read_record(std::istream& input, std::vector<std::string>& fields) {
    enum class State { Start, Unquoted, Quoted, AfterQuote };
    State state = State::Start;
    fields.clear();
    std::string field;
    bool consumed = false;

    for (;;) {
        const auto next = input.get();
        if (next == std::char_traits<char>::eof()) {
            if (input.bad() || !input.eof()) {
                throw std::runtime_error("Failed while reading CSV");
            }
            if (state == State::Quoted) {
                throw std::runtime_error("Unterminated quoted CSV field");
            }
            if (!consumed) return false;
            fields.push_back(std::move(field));
            return true;
        }

        consumed = true;
        const char ch = static_cast<char>(next);
        if (state == State::Quoted) {
            if (ch == '"') state = State::AfterQuote;
            else field += ch;
            continue;
        }
        if (state == State::AfterQuote && ch == '"') {
            field += '"';
            state = State::Quoted;
            continue;
        }
        if (ch == ',' || ch == '\n' || ch == '\r') {
            fields.push_back(std::move(field));
            field.clear();
            state = State::Start;
            if (ch == ',') continue;
            if (ch == '\r' && input.peek() == '\n') input.get();
            return true;
        }
        if (state == State::AfterQuote) {
            throw std::runtime_error("Unexpected character after closing CSV quote");
        }
        if (ch == '"') {
            if (state != State::Start) {
                throw std::runtime_error("Unexpected quote in unquoted CSV field");
            }
            state = State::Quoted;
        } else {
            field += ch;
            state = State::Unquoted;
        }
    }
}

} // namespace

DataFrame read_csv(const std::string& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open CSV file: " + file);

    // Remove a UTF-8 BOM before parsing so quoted headers work as well.
    char prefix[3];
    input.read(prefix, 3);
    if (input.bad()) throw std::runtime_error("Cannot read CSV file: " + file);
    const bool has_bom = input.gcount() == 3 &&
        std::string(prefix, 3) == "\xEF\xBB\xBF";
    input.clear();
    input.seekg(has_bom ? 3 : 0);
    if (!input) throw std::runtime_error("Cannot seek CSV file: " + file);

    auto data = std::make_shared<DataFrame::Storage>();
    if (!read_record(input, data->names)) {
        throw std::runtime_error("CSV file has no header: " + file);
    }
    std::unordered_set<std::string> names;
    for (const auto& name : data->names) {
        if (name.empty() || !names.insert(name).second) {
            throw std::runtime_error("CSV column names must be nonempty and unique");
        }
    }
    std::vector<DataFrame::StringColumn> columns(data->names.size());

    std::vector<std::string> fields;
    while (read_record(input, fields)) {
        if (fields.size() != columns.size()) {
            throw std::runtime_error("CSV record " + std::to_string(data->rows + 2) +
                                     " has an inconsistent number of fields");
        }
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (fields[i].empty()) columns[i].emplace_back(std::nullopt);
            else columns[i].emplace_back(std::move(fields[i]));
        }
        ++data->rows;
    }

    data->columns.reserve(columns.size());
    for (auto& column : columns) {
        data->columns.push_back(infer_column(std::move(column)));
    }

    DataFrame result;
    result.data_ = std::move(data);
    result.reset_selected_columns();
    return result;
}

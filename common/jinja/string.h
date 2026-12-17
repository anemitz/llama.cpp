#pragma once

#include <cstdint>
#include <functional>
#include <string_view>
#include <optional>
#include <string>
#include <vector>

#include "utils.h"

namespace jinja {

// allow differentiate between user input strings and template strings
// mark is a bitfield, 0 means template string, non-zero means input
// bit 0 (MARK_INPUT) is set on all input, other bits are defined by downstream code
// transformations should handle the mark as follows:
// - one-to-one (e.g., uppercase, lowercase): preserve the mark
// - one-to-many (e.g., strip): all resulting parts keep the mark of the input string
// - concatenation retains spans; flattening mixed spans retains every input mark
constexpr uint32_t MARK_INPUT = 1u;

// add MARK_INPUT to a non-zero mark
inline uint32_t mark_normalize(uint32_t mark) {
    return mark ? (mark | MARK_INPUT) : 0;
}

struct string_part {
    uint32_t mark = 0;
    render_string val;

    bool is_input() const { return mark != 0; }
    bool is_uppercase() const;
    bool is_lowercase() const;
};

struct string {
    std::vector<string_part, render_allocator<string_part>> parts;
    string() = default;
    string(const string &) = default;
    string(string &&) noexcept = default;
    string & operator=(string &&) = default;
    string & operator=(const string &) = default;
    string(const std::string & v, uint32_t mark = 0) : string(std::string_view(v), mark) {}
    explicit string(std::string_view v, uint32_t mark = 0) {
        render_budget::bytes(v.size());
        render_budget::bytes(sizeof(string_part));
        parts.push_back({mark_normalize(mark), render_string(v.data(), v.size())});
    }
    explicit string(render_string && v, uint32_t mark = 0) {
        render_budget::bytes(v.size());
        render_budget::bytes(sizeof(string_part));
        parts.push_back({mark_normalize(mark), std::move(v)});
    }
    explicit string(const char * v, uint32_t mark = 0) : string(std::string_view(v), mark) {}
    string(int v) {
        const auto text = std::to_string(v);
        parts.push_back({0, render_string(text.data(), text.size())});
    }
    string(double v) {
        const auto text = std::to_string(v);
        parts.push_back({0, render_string(text.data(), text.size())});
    }

    // set mark on all parts, overwrite the old mark, 0 means unmark
    void mark_input(uint32_t mark = MARK_INPUT);

    std::string str() const;
    size_t length() const;
    size_t characters() const;
    void each_character(bool reverse, const std::function<void(uint32_t, std::string_view)> & fn) const;
    string slice(int64_t start, int64_t stop, int64_t step) const;
    string byte_range(size_t begin, size_t end) const;
    bool empty() const;
    bool equals(const string & other) const;
    bool equals(std::string_view other) const;
    bool equals(const std::string & other) const { return equals(std::string_view(other)); }
    bool equals(const char * other) const { return equals(std::string_view(other)); }
    bool starts_with(const string & prefix) const;
    bool ends_with(const string & suffix) const;
    std::optional<char> byte_at(size_t index) const;
    void hash_update(hasher & hash) const;
    uint32_t common_mark() const;
    // bits set in any part, 0 if there is no part
    uint32_t combined_mark() const;
    bool is_uppercase() const;
    bool is_lowercase() const;

    // add the marks from every part of other
    void mark_input_based_on(const string & other);

    string & append(const string & other);
    string & append(string && other);

    // in-place transformations

    string uppercase();
    string lowercase();
    string capitalize();
    string titlecase();
    string strip(bool left, bool right, std::optional<const std::string_view> chars = std::nullopt) const;
};

} // namespace jinja

#pragma once

#include "string.h"
#include "utils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>

namespace jinja {

struct value_t;
using value = std::shared_ptr<value_t>;
using value_list = std::vector<value, render_allocator<value>>;
using object_entries = std::vector<std::pair<value, value>, render_allocator<std::pair<value, value>>>;

enum class value_kind {
    INTEGER,
    REAL,
    STRING,
    BOOLEAN,
    ARRAY,
    TUPLE,
    OBJECT,
    NONE,
    UNDEFINED,
    FUNCTION,
    KEYWORD
};
bool has_value_kind(const value_t * val, value_kind kind);

// Helper to check the type of a value
template<typename T>
struct extract_pointee {
    using type = T;
};
template<typename U>
struct extract_pointee<std::shared_ptr<U>> {
    using type = U;
};
template<typename T>
bool is_val(const value & ptr) {
    using PointeeType = typename extract_pointee<T>::type;
    return has_value_kind(ptr.get(), PointeeType::kind_id);
}
template<typename T>
bool is_val(const value_t * ptr) {
    using PointeeType = typename extract_pointee<T>::type;
    return has_value_kind(ptr, PointeeType::kind_id);
}
template<typename T, typename... Args>
std::shared_ptr<typename extract_pointee<T>::type> mk_val(Args&&... args) {
    using PointeeType = typename extract_pointee<T>::type;
    render_budget::work();
    return std::allocate_shared<PointeeType>(render_allocator<PointeeType>{}, std::forward<Args>(args)...);
}
template<typename T>
const typename extract_pointee<T>::type * cast_val(const value & ptr) {
    using PointeeType = typename extract_pointee<T>::type;
    return is_val<T>(ptr) ? static_cast<const PointeeType *>(ptr.get()) : nullptr;
}
template<typename T>
typename extract_pointee<T>::type * cast_val(value & ptr) {
    using PointeeType = typename extract_pointee<T>::type;
    return is_val<T>(ptr) ? static_cast<PointeeType *>(ptr.get()) : nullptr;
}
// End Helper


struct context; // forward declaration


// for converting from JSON to jinja values
// example input JSON:
// {
//   "messages": [
//     {"role": "user", "content": "Hello!"},
//     {"role": "assistant", "content": "Hi there!"}
//   ],
//   "bos_token": "<s>",
//   "eos_token": "</s>",
// }
//
// mark: bitfield set on all strings, 0 means not marked (see MARK_INPUT)
// to set a custom mark on a sub-value, use value_mark_input() after the conversion, e.g.:
//   value_mark_input(ctx.get_val("messages")->at(0)->at("content"), MARK_INPUT | MY_BIT);
// note: the mark is never read from the JSON itself, as the JSON may come from the user
//
// marking input can be useful for tracking data provenance
// and preventing template injection attacks
//
// Note: T_JSON can be common_json
template<typename T_JSON>
void global_from_json(context & ctx, const T_JSON & json_obj, uint32_t mark);

// convert a single JSON value, same rules as global_from_json()
template<typename T_JSON>
value value_from_json(const T_JSON & json_val, uint32_t mark);

// set mark on all strings inside val (recursive), overwrite the old mark
void value_mark_input(const value & val, uint32_t mark);

//
// base value type
//

struct func_args; // function argument values

using func_hptr = value(const func_args &);
using func_handler = std::function<func_hptr>;
using func_builtins = std::map<std::string, func_handler>;

enum value_compare_op { eq, ge, gt, lt, ne };
bool value_compare(const value & a, const value & b, value_compare_op op);

struct value_t {
    const value_kind kind;

    // only used if ctx.is_get_stats = true
    struct stats_t {
        bool used = false;
        // ops can be builtin calls or operators: "array_access", "object_access"
        std::set<std::string, std::less<std::string>, render_allocator<std::string>> ops;
        // utility to recursively mark value and its children as used
        static void mark_used(const value & val, bool deep = false, int depth = 0);
    } stats;

    explicit value_t(value_kind kind) : kind(kind) {}
    value_t(const value_t &) = default;
    virtual ~value_t() = default;

    // Note: only for debugging and error reporting purposes
    virtual std::string type() const { return ""; }

    virtual int64_t as_int() const { throw_type_error("is not an int value"); }
    virtual double as_float() const { throw_type_error("is not a float value"); }
    virtual string as_string() const { throw_type_error("is not a string value"); }
    virtual bool as_bool() const { throw_type_error("is not a bool value"); }
    virtual const value_list & as_array() const { throw_type_error("is not an array value"); }
    virtual const object_entries & as_ordered_object() const { throw_type_error("is not an object value"); }
    virtual value invoke(const func_args &) const { throw_type_error("is not a function value"); }
    virtual bool is_none() const { return false; }
    virtual bool is_undefined() const { return false; }
    virtual const func_builtins & get_builtins() const { throw_type_error("has no builtins"); }

    virtual value find(const value & key) {
        value missing;
        return at(key, missing);
    }
    virtual bool has_key(const value &) { throw_type_error("is not an object value"); }
    virtual void insert(const value & /* key */, const value & /* val */) { throw_type_error("is not an object value"); }
    virtual value & at(const value & /* key */, value & /* default_val */) { throw_type_error("is not an object value"); }
    virtual value & at(const value & /* key */) { throw_type_error("is not an object value"); }
    virtual value & at(const std::string & /* key */, value & /* default_val */) { throw_type_error("is not an object value"); }
    virtual value & at(const std::string & /* key */) { throw_type_error("is not an object value"); }
    virtual value & at(int64_t /* idx */, value & /* default_val */) { throw_type_error("is not an array value"); }
    virtual value & at(int64_t /* idx */) { throw_type_error("is not an array value"); }

    virtual bool is_numeric() const { return false; }
    virtual bool is_hashable() const { return false; }
    virtual bool is_immutable() const { return true; }
    virtual hasher unique_hash() const = 0;
    // TODO: C++20 <=> operator
    // NOTE: We are treating == as equivalent (for normal comparisons) and != as strict nonequal (for strict (is) comparisons)
    virtual bool operator==(const value_t & other) const { return equivalent(other); }
    virtual bool operator!=(const value_t & other) const { return nonequal(other); }

    // Note: only for debugging purposes
    virtual std::string as_repr() const { return as_string().str(); }

private:
    [[noreturn]] void throw_type_error(const char* expected) const {
        throw std::runtime_error(type() + " " + expected);
    }

protected:
    virtual bool equivalent(const value_t &) const = 0;
    virtual bool nonequal(const value_t & other) const { return !equivalent(other); }
};

inline bool has_value_kind(const value_t * val, value_kind kind) {
    return val && (val->kind == kind ||
                   (kind == value_kind::ARRAY && (val->kind == value_kind::TUPLE)));
}

//
// utils
//

const func_builtins & global_builtins();
// returns nullptr if input has no built-in named `name`
value find_builtin_func(context & ctx, const std::string & name, value & input);
// returns value_undefined(name) if not found and undef_on_missing is set, throws otherwise
value try_builtin_func(context & ctx, const std::string & name, value & input, bool undef_on_missing = false);
value apply_filter_by_name(context & ctx, std::string filter_id, value input, const func_args & args);

std::string value_to_json(const value & val, int indent = -1, const std::string_view item_sep = ", ", const std::string_view key_sep = ": ", bool sort_keys = false);

// Note: only used for debugging purposes
std::string value_to_string_repr(const value & val);
void check_assignment(const value & destination, const value & source);

struct not_implemented_exception : public std::runtime_error {
    not_implemented_exception(const std::string & msg) : std::runtime_error("NotImplemented: " + msg) {}
};

struct value_hasher {
    size_t operator()(const value & val) const {
        return val->unique_hash().digest();
    }
};

struct value_equivalence {
    bool operator()(const value & lhs, const value & rhs) const {
        recursion_scope depth;
        render_budget::work();
        return *lhs == *rhs;
    }
    bool operator()(const std::pair<value, value> & lhs, const std::pair<value, value> & rhs) const {
        return *(lhs.first) == *(rhs.first) && *(lhs.second) == *(rhs.second);
    }
};

struct value_equality {
    bool operator()(const value & lhs, const value & rhs) const {
        recursion_scope depth;
        render_budget::work();
        return !(*lhs != *rhs);
    }
};

//
// primitive value types
//

// double to int64, saturating and with nan as 0; a plain cast is undefined outside the int64 range
inline int64_t float_to_int(double v) {
    if (std::isnan(v)) {
        return 0;
    }
    if (v >= 9223372036854775808.0) {
        return INT64_MAX;
    }
    if (v <= -9223372036854775808.0) {
        return INT64_MIN;
    }
    return static_cast<int64_t>(v);
}

struct value_int_t : public value_t {
    static constexpr auto kind_id = value_kind::INTEGER;
    int64_t val_int;
    uint64_t wide = 0; // Exact positive JSON integers beyond INT64_MAX.
    double val_flt;
    value_int_t(int64_t v) : value_t(kind_id) {
        val_int = v;
        val_flt = static_cast<double>(v);
        if (float_to_int(val_flt) != v) {
            val_flt = v < 0 ? -INFINITY : INFINITY;
        }
    }
    struct wide_unsigned {};
    value_int_t(uint64_t v, wide_unsigned) : value_t(kind_id), val_int(INT64_MAX), wide(v), val_flt(static_cast<double>(v)) {}
    virtual std::string type() const override { return "Integer"; }
    virtual int64_t as_int() const override {
        if (wide) throw std::out_of_range("unsigned integer does not fit a signed index");
        return val_int;
    }
    virtual double as_float() const override { return val_flt; }
    virtual string as_string() const override { return string(wide ? std::to_string(wide) : std::to_string(val_int)); }
    virtual bool as_bool() const override {
        return val_int != 0;
    }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_numeric() const override { return true; }
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        return hasher(typeid(*this))
            .update(&wide, sizeof(wide))
            .update(&val_int, sizeof(val_int))
            .update(&val_flt, sizeof(val_flt));
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        if (other.kind == kind) {
            const auto & integer = static_cast<const value_int_t &>(other);
            return wide == integer.wide && val_int == integer.val_int;
        }
        return !wide && other.is_numeric() && val_int == other.as_int() && val_flt == other.as_float();
    }
    virtual bool nonequal(const value_t & other) const override {
        return kind != other.kind || !equivalent(other);
    }
};
using value_int = std::shared_ptr<value_int_t>;


struct value_float_t : public value_t {
    static constexpr auto kind_id = value_kind::REAL;
    int64_t val_int;
    double val_flt;
    value_float_t(double v) : value_t(kind_id) {
        val_flt = v;
        val_int = std::isfinite(v) ? float_to_int(v) : 0;
    }
    virtual std::string type() const override { return "Float"; }
    virtual double as_float() const override { return val_flt; }
    virtual int64_t as_int() const override { return val_int; }
    virtual string as_string() const override;
    virtual bool as_bool() const override {
        return val_flt != 0.0;
    }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_numeric() const override { return true; }
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        if (static_cast<double>(val_int) == val_flt) {
            return value_int_t(val_int).unique_hash();
        } else {
            return hasher(typeid(*this))
                .update(&val_int, sizeof(val_int))
                .update(&val_flt, sizeof(val_flt));
        }
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return other.is_numeric() && val_int == other.as_int() && val_flt == other.as_float();
    }
    virtual bool nonequal(const value_t & other) const override {
        return !(kind == other.kind && val_flt == other.as_float());
    }
};
using value_float = std::shared_ptr<value_float_t>;


struct value_string_t : public value_t {
    static constexpr auto kind_id = value_kind::STRING;
    string val_str;
    value_string_t() : value_t(kind_id) {}
    value_string_t(const char * v) : value_t(kind_id), val_str(v) {}
    value_string_t(const std::string & v) : value_t(kind_id), val_str(v) {}
    value_string_t(std::string_view v) : value_t(kind_id), val_str(v) {}
    value_string_t(const string & v) : value_t(kind_id), val_str(v) {}
    value_string_t(string && v) : value_t(kind_id), val_str(std::move(v)) {}
    virtual std::string type() const override { return "String"; }
    virtual string as_string() const override { return val_str; }
    virtual std::string as_repr() const override {
        std::ostringstream ss;
        for (const auto & part : val_str.parts) {
            if (part.is_input()) {
                ss << "INPUT(" << part.mark << "): " << std::string_view(part.val) << "\n";
            } else {
                ss << "TMPL:  " << std::string_view(part.val) << "\n";
            }
        }
        return ss.str();
    }
    virtual bool as_bool() const override {
        return !val_str.empty();
    }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        const auto type_hash = typeid(*this).hash_code();
        auto hash = hasher();
        hash.update(&type_hash, sizeof(type_hash));
        val_str.hash_update(hash);
        return hash;
    }
    void mark_input(uint32_t mark = MARK_INPUT) {
        val_str.mark_input(mark);
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return kind == other.kind && val_str.equals(static_cast<const value_string_t &>(other).val_str);
    }
};
using value_string = std::shared_ptr<value_string_t>;


struct value_bool_t : public value_t {
    static constexpr auto kind_id = value_kind::BOOLEAN;
    int64_t val_int;
    double val_flt;
    value_bool_t(bool v) : value_t(kind_id) {
        val_int = static_cast<int64_t>(v);
        val_flt = static_cast<double>(v);
    }
    virtual std::string type() const override { return "Boolean"; }
    virtual int64_t as_int() const override { return val_int; }
    virtual double as_float() const override { return val_flt; }
    virtual bool as_bool() const override { return val_int; }
    virtual string as_string() const override { return string(std::string_view(val_int ? "True" : "False")); }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_numeric() const override { return true; }
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        return value_int_t(val_int).unique_hash();
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return other.is_numeric() && val_int == other.as_int() && val_flt == other.as_float();
    }
    virtual bool nonequal(const value_t & other) const override {
        return kind != other.kind || !equivalent(other);
    }
};
using value_bool = std::shared_ptr<value_bool_t>;


struct value_array_t : public value_t {
    static constexpr auto kind_id = value_kind::ARRAY;
    value_list val_arr;

    value_array_t() : value_t(kind_id) {}
    value_array_t(value & v) : value_t(kind_id), val_arr(v->as_array()) {}
    value_array_t(value_list && arr) : value_t(kind_id), val_arr(std::move(arr)) {}
    template<class Alloc>
    value_array_t(const std::vector<value, Alloc> & arr) : value_t(kind_id), val_arr(arr.begin(), arr.end()) {}
    void reverse() {
        if (is_immutable()) {
            throw std::runtime_error("Attempting to modify immutable type");
        }
        std::reverse(val_arr.begin(), val_arr.end());
    }
    void push_back(const value & val) {
        if (is_immutable()) {
            throw std::runtime_error("Attempting to modify immutable type");
        }
        render_budget::bytes(sizeof(value));
        val_arr.push_back(val);
    }
    void push_back(value && val) {
        if (is_immutable()) {
            throw std::runtime_error("Attempting to modify immutable type");
        }
        render_budget::bytes(sizeof(value));
        val_arr.push_back(std::move(val));
    }
    value pop_at(int64_t index) {
        if (is_immutable()) {
            throw std::runtime_error("Attempting to modify immutable type");
        }
        if (index < 0) {
            index = static_cast<int64_t>(val_arr.size()) + index;
        }
        if (index < 0 || index >= static_cast<int64_t>(val_arr.size())) {
            throw std::runtime_error("Index " + std::to_string(index) + " out of bounds for array of size " + std::to_string(val_arr.size()));
        }
        value val = val_arr.at(static_cast<size_t>(index));
        val_arr.erase(val_arr.begin() + index);
        return val;
    }
    virtual std::string type() const override { return "Array"; }
    virtual bool is_immutable() const override { return false; }
    virtual const value_list & as_array() const override { return val_arr; }
    virtual string as_string() const override {
        const bool immutable = is_immutable();
        budget_stream ss;
        ss << (immutable ? "(" : "[");
        for (size_t i = 0; i < val_arr.size(); i++) {
            if (i > 0) ss << ", ";
            value val = val_arr.at(i);
            ss << value_to_string_repr(val);
        }
        if (immutable && val_arr.size() == 1) {
            ss << ",";
        }
        ss << (immutable ? ")" : "]");
        return string(ss.take());
    }
    virtual bool as_bool() const override {
        return !val_arr.empty();
    }
    virtual value & at(int64_t index, value & default_val) override {
        if (index < 0) {
            index += val_arr.size();
        }
        if (index < 0 || static_cast<size_t>(index) >= val_arr.size()) {
            return default_val;
        }
        return val_arr[index];
    }
    virtual value & at(int64_t index) override {
        if (index < 0) {
            index += val_arr.size();
        }
        if (index < 0 || static_cast<size_t>(index) >= val_arr.size()) {
            throw std::runtime_error("Index " + std::to_string(index) + " out of bounds for array of size " + std::to_string(val_arr.size()));
        }
        return val_arr[index];
    }
    virtual value & at(const value & index, value & default_val) override {
        if (!is_val<value_int>(index) && !is_val<value_bool>(index)) {
            return default_val;
        }
        return at(index->as_int(), default_val);
    }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_hashable() const override {
        recursion_scope depth;
        render_budget::work();
        render_budget::work(val_arr.size());
        if (std::all_of(val_arr.begin(), val_arr.end(), [&](auto & val) -> bool {
            return val->is_immutable() && val->is_hashable();
        })) {
            return true;
        }
        return false;
    }
    virtual hasher unique_hash() const override {
        recursion_scope depth;
        auto hash = hasher(typeid(*this));
        render_budget::work(val_arr.size());
        for (const auto & val : val_arr) {
            // must use digest to prevent problems from "concatenation" property of hasher
            // for ex. hash of [ "ab", "c" ] should be different from [ "a", "bc" ]
            const size_t val_hash = val->unique_hash().digest();
            hash.update(&val_hash, sizeof(size_t));
        }
        return hash;
    }
protected:
    explicit value_array_t(value_kind kind) : value_t(kind) {}

    virtual bool equivalent(const value_t & other) const override {
        return kind == other.kind && is_hashable() && other.is_hashable() && std::equal(val_arr.begin(), val_arr.end(), other.as_array().begin(), other.as_array().end(), value_equivalence());
    }
};
using value_array = std::shared_ptr<value_array_t>;


struct value_tuple_t : public value_array_t {
    static constexpr auto kind_id = value_kind::TUPLE;
    value_tuple_t(value & v) : value_array_t(kind_id) {
        val_arr = v->as_array();
    }
    value_tuple_t(value_list && arr) : value_array_t(kind_id) {
        val_arr = std::move(arr);
    }
    template<class Alloc>
    value_tuple_t(const std::vector<value, Alloc> & arr) : value_array_t(kind_id) {
        val_arr.assign(arr.begin(), arr.end());
    }
    value_tuple_t(const std::pair<value, value> & pair) : value_array_t(kind_id) {
        val_arr.reserve(2);
        val_arr.push_back(pair.first);
        val_arr.push_back(pair.second);
    }
    virtual std::string type() const override { return "Tuple"; }
    virtual bool is_immutable() const override { return true; }
};
using value_tuple = std::shared_ptr<value_tuple_t>;


struct value_object_t : public value_t {
    static constexpr auto kind_id = value_kind::OBJECT;
    static constexpr size_t index_threshold = 16;
    using key_index_map = std::unordered_map<value, size_t, value_hasher, value_equivalence,
                                             render_allocator<std::pair<const value, size_t>>>;
    object_entries val_obj;
    std::optional<key_index_map> key_index;
    bool has_builtins = true; // context and loop objects do not have builtins
    value_object_t() : value_t(kind_id) {}
    value_object_t(const value & v, bool by_value, value_compare_op op) : value_t(kind_id), val_obj(v->as_ordered_object()) {
        std::sort(val_obj.begin(), val_obj.end(), [&](const auto & a, const auto & b) {
            return by_value ? value_compare(a.second, b.second, op) : value_compare(a.first, b.first, op);
        });
        if (val_obj.size() > index_threshold) {
            ensure_index(val_obj.size());
        }
    }
    value_object_t(const std::map<value, value> & obj) : value_t(kind_id) {
        reserve(obj.size());
        for (const auto & pair : obj) {
            insert(pair.first, pair.second);
        }
    }
    template<class Alloc>
    value_object_t(const std::vector<std::pair<value, value>, Alloc> & obj) : value_t(kind_id) {
        reserve(obj.size());
        for (const auto & pair : obj) {
            insert(pair.first, pair.second);
        }
    }
    void ensure_index(size_t reserve_n) {
        if (key_index) {
            key_index->reserve(reserve_n);
            return;
        }
        key_index_map index;
        index.reserve(std::max(reserve_n, val_obj.size()));
        for (size_t i = 0; i < val_obj.size(); ++i) {
            index.emplace(val_obj[i].first, i);
        }
        key_index.emplace(std::move(index));
    }
    size_t find_index(const value & key) const {
        if (key_index) {
            const auto found = key_index->find(key);
            return found == key_index->end() ? val_obj.size() : found->second;
        }
        value_equivalence eq;
        for (size_t i = 0; i < val_obj.size(); ++i) {
            if (eq(val_obj[i].first, key)) {
                return i;
            }
        }
        return val_obj.size();
    }
    size_t find_string_index(std::string_view key) const {
        if (!key_index) {
            for (size_t i = 0; i < val_obj.size(); ++i) {
                if (is_val<value_string>(val_obj[i].first) &&
                    cast_val<value_string>(val_obj[i].first)->val_str.equals(key)) {
                    return i;
                }
            }
            return val_obj.size();
        }
        return find_index(mk_val<value_string>(key));
    }
    void reserve(size_t n) {
        val_obj.reserve(n);
        if (n > index_threshold) {
            ensure_index(n);
        }
    }
    void insert(std::string_view key, const value & val) {
        if (key_index || val_obj.size() == index_threshold) {
            insert(mk_val<value_string>(key), val);
            return;
        }
        // A small object can add a new string key after a single lookup.
        render_budget::work();
        const size_t idx = find_string_index(key);
        if (idx < val_obj.size()) {
            val_obj[idx].second = val;
        } else {
            render_budget::bytes(sizeof(object_entries::value_type));
            val_obj.emplace_back(mk_val<value_string>(key), val);
        }
    }
    virtual std::string type() const override { return "Object"; }
    virtual bool is_immutable() const override { return false; }
    virtual const object_entries & as_ordered_object() const override { return val_obj; }
    virtual string as_string() const override {
        budget_stream ss;
        ss << "{";
        for (size_t i = 0; i < val_obj.size(); i++) {
            if (i > 0) ss << ", ";
            auto & [key, val] = val_obj.at(i);
            ss << value_to_string_repr(key) << ": " << value_to_string_repr(val);
        }
        ss << "}";
        return string(ss.take());
    }
    virtual bool as_bool() const override {
        return !val_obj.empty();
    }
    virtual bool has_key(const value & key) override {
        if (!key->is_immutable() || !key->is_hashable()) {
            throw std::runtime_error("Object key of unhashable type: " + key->type());
        }
        return find_index(key) < val_obj.size();
    }
    virtual void insert(const value & key, const value & val) override {
        if (is_immutable()) {
            throw std::runtime_error("Attempting to modify immutable type");
        }
        if (!key->is_immutable() || !key->is_hashable()) {
            throw std::runtime_error("Object key of unhashable type: " + key->type());
        }
        render_budget::work();
        render_budget::bytes(sizeof(std::pair<value, value>));
        if (key_index) {
            render_budget::bytes(sizeof(key_index_map::value_type));
            const auto found = key_index->find(key);
            if (found != key_index->end()) {
                val_obj[found->second].second = val;
                return;
            }
            val_obj.emplace_back(key, val);
            try {
                key_index->emplace(val_obj.back().first, val_obj.size() - 1);
            } catch (...) {
                val_obj.pop_back();
                throw;
            }
            return;
        }
        const size_t idx = find_index(key);
        if (idx < val_obj.size()) {
            val_obj[idx].second = val;
            return;
        }
        if (val_obj.size() == index_threshold) {
            ensure_index(val_obj.size() + 1);
            insert(key, val);
            return;
        }
        val_obj.emplace_back(key, val);
    }
    virtual value & at(const value & key, value & default_val) override {
        if (!key->is_immutable() || !key->is_hashable()) {
            throw std::runtime_error("Object key of unhashable type: " + key->type());
        }
        const size_t idx = find_index(key);
        return idx < val_obj.size() ? val_obj[idx].second : default_val;
    }
    virtual value & at(const value & key) override {
        if (!key->is_immutable() || !key->is_hashable()) {
            throw std::runtime_error("Object key of unhashable type: " + key->type());
        }
        const size_t idx = find_index(key);
        if (idx >= val_obj.size()) {
            throw std::runtime_error("Key '" + key->as_string().str() + "' not found in value of type " + type());
        }
        return val_obj[idx].second;
    }
    virtual value & at(const std::string & key, value & default_val) override {
        const size_t idx = find_string_index(key);
        return idx < val_obj.size() ? val_obj[idx].second : default_val;
    }
    virtual value & at(const std::string & key) override {
        const size_t idx = find_string_index(key);
        if (idx >= val_obj.size()) {
            throw std::runtime_error("Key '" + key + "' not found in value of type " + type());
        }
        return val_obj[idx].second;
    }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_hashable() const override {
        recursion_scope depth;
        render_budget::work();
        render_budget::work(val_obj.size());
        if (std::all_of(val_obj.begin(), val_obj.end(), [&](auto & pair) -> bool {
            const auto & val = pair.second;
            return val->is_immutable() && val->is_hashable();
        })) {
            return true;
        }
        return false;
    }
    virtual hasher unique_hash() const override {
        recursion_scope depth;
        auto hash = hasher(typeid(*this));
        render_budget::work(val_obj.size());
        for (const auto & [key, val] : val_obj) {
            // must use digest to prevent problems from "concatenation" property of hasher
            // for ex. hash of key="ab", value="c" should be different from key="a", value="bc"
            const size_t key_hash = key->unique_hash().digest();
            const size_t val_hash = val->unique_hash().digest();
            hash.update(&key_hash, sizeof(key_hash));
            hash.update(&val_hash, sizeof(val_hash));
        }
        return hash;
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return kind == other.kind && is_hashable() && other.is_hashable() && std::equal(val_obj.begin(), val_obj.end(), other.as_ordered_object().begin(), other.as_ordered_object().end(), value_equivalence());
    }
};
using value_object = std::shared_ptr<value_object_t>;

//
// none and undefined types
//

struct value_none_t : public value_t {
    static constexpr auto kind_id = value_kind::NONE;
    value_none_t() : value_t(kind_id) {}
    virtual std::string type() const override { return "None"; }
    virtual bool is_none() const override { return true; }
    virtual bool as_bool() const override { return false; }
    virtual string as_string() const override { return string(type()); }
    virtual std::string as_repr() const override { return type(); }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        return hasher(typeid(*this));
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return kind == other.kind;
    }
};
using value_none = std::shared_ptr<value_none_t>;

struct value_undefined_t : public value_t {
    static constexpr auto kind_id = value_kind::UNDEFINED;
    render_string hint; // for debugging, to indicate where undefined came from
    value_undefined_t(std::string_view h = "") : value_t(kind_id), hint(h) {}
    virtual std::string type() const override { return hint.empty() ? "Undefined" : "Undefined (hint: '" + std::string(hint) + "')"; }
    virtual bool is_undefined() const override { return true; }
    virtual bool as_bool() const override { return false; }
    virtual std::string as_repr() const override { return type(); }
    virtual const func_builtins & get_builtins() const override;
    virtual hasher unique_hash() const override {
        return hasher(typeid(*this));
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        return is_undefined() == other.is_undefined();
    }
};
using value_undefined = std::shared_ptr<value_undefined_t>;

//
// function type
//

struct func_args {
public:
    std::string_view func_name; // borrowed from the callee during invoke
    context & ctx;
    func_args(context & ctx) : ctx(ctx) {}
    func_args(const func_args & other, std::string_view name, const value & bound_arg0)
        : func_name(name), ctx(other.ctx) {
        args.reserve(other.args.size() + (bound_arg0 ? 1 : 0));
        if (bound_arg0) {
            args.push_back(bound_arg0);
        }
        args.insert(args.end(), other.args.begin(), other.args.end());
    }
    value get_kwarg(const std::string & key, value default_val) const;
    value get_kwarg_or_pos(const std::string & key, size_t pos) const;
    value get_pos(size_t pos) const;
    value get_pos(size_t pos, value default_val) const;
    const value_list & get_args() const;
    size_t count() const { return args.size(); }
    void reserve(size_t n) { args.reserve(n); }
    void push_back(const value & val);
    void push_front(const value & val);
    void ensure_kwargs(std::initializer_list<const char *> names = {}) const;
    void ensure_count(size_t min, size_t max = 999) const {
        size_t n = args.size();
        if (n < min || n > max) {
            throw std::runtime_error("Function '" + std::string(func_name) + "' expected between " + std::to_string(min) + " and " + std::to_string(max) + " arguments, got " + std::to_string(n));
        }
    }
    template<typename T> void ensure_val(const value & ptr) const {
        if (!is_val<T>(ptr)) {
            throw std::runtime_error("Function '" + std::string(func_name) + "' expected value of type " + std::string(typeid(T).name()) + ", got " + ptr->type());
        }
    }
    void ensure_count(bool require0, bool require1, bool require2, bool require3) const {
        static auto bool_to_int = [](bool b) { return b ? 1 : 0; };
        size_t required = bool_to_int(require0) + bool_to_int(require1) + bool_to_int(require2) + bool_to_int(require3);
        ensure_count(required);
    }
    template<typename T0> void ensure_vals(bool required0 = true) const {
        ensure_count(required0, false, false, false);
        if (required0 && args.size() > 0) ensure_val<T0>(args[0]);
    }
    template<typename T0, typename T1> void ensure_vals(bool required0 = true, bool required1 = true) const {
        ensure_count(required0, required1, false, false);
        if (required0 && args.size() > 0) ensure_val<T0>(args[0]);
        if (required1 && args.size() > 1) ensure_val<T1>(args[1]);
    }
    template<typename T0, typename T1, typename T2> void ensure_vals(bool required0 = true, bool required1 = true, bool required2 = true) const {
        ensure_count(required0, required1, required2, false);
        if (required0 && args.size() > 0) ensure_val<T0>(args[0]);
        if (required1 && args.size() > 1) ensure_val<T1>(args[1]);
        if (required2 && args.size() > 2) ensure_val<T2>(args[2]);
    }
    template<typename T0, typename T1, typename T2, typename T3> void ensure_vals(bool required0 = true, bool required1 = true, bool required2 = true, bool required3 = true) const {
        ensure_count(required0, required1, required2, required3);
        if (required0 && args.size() > 0) ensure_val<T0>(args[0]);
        if (required1 && args.size() > 1) ensure_val<T1>(args[1]);
        if (required2 && args.size() > 2) ensure_val<T2>(args[2]);
        if (required3 && args.size() > 3) ensure_val<T3>(args[3]);
    }
private:
    value_list args;
};

struct value_func_t : public value_t {
    static constexpr auto kind_id = value_kind::FUNCTION;
    func_handler val_func;
    render_string name;
    value arg0; // bound "this" argument, if any
    value_func_t(const std::string & name, const func_handler & func) : value_t(kind_id), name(name) {
        val_func = func;
    }
    value_func_t(const std::string & name, const func_handler & func, const value & arg_this) : value_t(kind_id), name(name), arg0(arg_this) {
        val_func = func;
    }
    virtual value invoke(const func_args & args) const override {
        func_args new_args(args, name, arg0);
        return val_func(new_args);
    }
    virtual std::string type() const override { return "Function"; }
    virtual bool as_bool() const override { return true; } // like python, a function is truthy
    virtual std::string as_repr() const override { return type() + "<" + std::string(name) + ">(" + (arg0 ? arg0->as_repr() : "") + ")"; }
    virtual const func_builtins & get_builtins() const override;
    virtual bool is_hashable() const override { return false; }
    virtual hasher unique_hash() const override {
        // Note: this is unused for now, we don't support function as object keys
        // use function pointer as unique identifier
        const auto target = val_func.target<func_hptr>();
        return hasher(typeid(*this)).update(&target, sizeof(target));
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        // Note: this is unused for now, we don't support function as object keys
        // compare function pointers
        // (val_func == other.val_func does not work as std::function::operator== is only used for nullptr check)
        if (kind != other.kind) {
            return false;
        }
        const auto target_this  = this->val_func.target<func_hptr>();
        const auto target_other = static_cast<const value_func_t &>(other).val_func.target<func_hptr>();
        return target_this == target_other;
    }
};
using value_func = std::shared_ptr<value_func_t>;

// special value for kwarg
struct value_kwarg_t : public value_t {
    static constexpr auto kind_id = value_kind::KEYWORD;
    render_string key;
    value val;
    value_kwarg_t(const std::string & k, const value & v) : value_t(kind_id), key(k), val(v) {}
    virtual std::string type() const override { return "KwArg"; }
    virtual std::string as_repr() const override { return type(); }
    virtual bool is_hashable() const override { return true; }
    virtual hasher unique_hash() const override {
        const auto type_hash = typeid(*this).hash_code();
        auto hash = val->unique_hash();
        hash.update(&type_hash, sizeof(type_hash))
            .update(key.data(), key.size());
        return hash;
    }
protected:
    virtual bool equivalent(const value_t & other) const override {
        const value_kwarg_t & other_val = static_cast<const value_kwarg_t &>(other);
        return kind == other.kind && key == other_val.key && val == other_val.val;
    }
};
using value_kwarg = std::shared_ptr<value_kwarg_t>;


} // namespace jinja

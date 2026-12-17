#include "runtime.h"
#include "unicode.h"
#include "value.h"

#include <sstream>
#include <stdexcept>
#include <string>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <unordered_set>
#include <optional>
#include <algorithm>

#define FILENAME "jinja-value"

namespace jinja {

// func_args method implementations

value func_args::get_kwarg(const std::string & key, value default_val) const {
    for (const auto & arg : args) {
        if (is_val<value_kwarg>(arg)) {
            auto * kwarg = cast_val<value_kwarg>(arg);
            if (std::string_view(kwarg->key) == key) {
                return kwarg->val;
            }
        }
    }
    return default_val;
}

value func_args::get_kwarg_or_pos(const std::string & key, size_t pos) const {
    for (const auto & arg : args) {
        if (is_val<value_kwarg>(arg)) {
            auto * kwarg = cast_val<value_kwarg>(arg);
            if (std::string_view(kwarg->key) == key) {
                return kwarg->val;
            }
        }
    }
    if (pos < count() && !is_val<value_kwarg>(args[pos])) {
        return args[pos];
    }
    return mk_val<value_undefined>();
}

value func_args::get_pos(size_t pos) const {
    if (count() > pos) {
        return args[pos];
    }
    throw raised_exception("Function '" + std::string(func_name) + "' expected at least " + std::to_string(pos + 1) + " arguments, got " + std::to_string(count()));
}

value func_args::get_pos(size_t pos, value default_val) const {
    if (count() > pos) {
        return args[pos];
    }
    return default_val;
}

void func_args::push_back(const value & val) {
    args.push_back(val);
}

void func_args::push_front(const value & val) {
    args.insert(args.begin(), val);
}

const value_list & func_args::get_args() const {
    return args;
}

void func_args::ensure_kwargs(std::initializer_list<const char *> names) const {
    for (const auto & arg : args) {
        if (is_val<value_kwarg>(arg)) {
            auto * kwarg = cast_val<value_kwarg>(arg);
            if (std::find(names.begin(), names.end(), kwarg->key) == names.end()) {
                throw raised_exception("Function '" + std::string(func_name) + "' got an unexpected keyword argument '" + std::string(kwarg->key) + "'");
            }
        }
    }
}

/**
 * Function that mimics Python's array slicing.
 */
template<typename T>
static T slice(const T & array, int64_t start, int64_t stop, int64_t step = 1) {
    T result;
    const int64_t n = static_cast<int64_t>(array.size());
    auto bounds = slice_bounds(n, start, stop, step);
    for (int64_t i = bounds.first; step > 0 ? i < bounds.second : i > bounds.second;) {
        render_budget::work();
        render_budget::bytes(sizeof(typename T::value_type));
        result.push_back(array[static_cast<size_t>(i)]);
        if (step > 0 ? step >= bounds.second - i : step <= bounds.second - i) break;
        i += step;
    }
    return result;
}

template<typename T>
static value empty_value_fn(const func_args &) {
    if constexpr (std::is_same_v<T, value_int>) {
        return mk_val<T>(0);
    } else if constexpr (std::is_same_v<T, value_float>) {
        return mk_val<T>(0.0);
    } else if constexpr (std::is_same_v<T, value_bool>) {
        return mk_val<T>(false);
    } else {
        return mk_val<T>();
    }
}

template<typename T>
static value empty_value_no_args_fn(const func_args & args) {
    args.ensure_kwargs();
    args.ensure_count(1, 1);
    return empty_value_fn<T>(args);
}

template<typename T>
static value test_type_fn(const func_args & args) {
    args.ensure_count(1);
    bool is_type = is_val<T>(args.get_pos(0));
    JJ_DEBUG("test_type_fn: type=%s result=%d", typeid(T).name(), is_type ? 1 : 0);
    return mk_val<value_bool>(is_type);
}
template<typename T, typename U>
static value test_type_fn(const func_args & args) {
    args.ensure_count(1);
    bool is_type = is_val<T>(args.get_pos(0)) || is_val<U>(args.get_pos(0));
    JJ_DEBUG("test_type_fn: type=%s or %s result=%d", typeid(T).name(), typeid(U).name(), is_type ? 1 : 0);
    return mk_val<value_bool>(is_type);
}
template<typename T, typename U, typename V>
static value test_type_fn(const func_args & args) {
    args.ensure_count(1);
    bool is_type = is_val<T>(args.get_pos(0)) || is_val<U>(args.get_pos(0)) || is_val<V>(args.get_pos(0));
    JJ_DEBUG("test_type_fn: type=%s, %s or %s result=%d", typeid(T).name(), typeid(U).name(), typeid(V).name(), is_type ? 1 : 0);
    return mk_val<value_bool>(is_type);
}
template<typename T, typename U, typename V, typename W>
static value test_type_fn(const func_args & args) {
    args.ensure_count(1);
    bool is_type = is_val<T>(args.get_pos(0)) || is_val<U>(args.get_pos(0)) || is_val<V>(args.get_pos(0)) || is_val<W>(args.get_pos(0));
    JJ_DEBUG("test_type_fn: type=%s, %s, %s or %s result=%d", typeid(T).name(), typeid(U).name(), typeid(V).name(), typeid(W).name(), is_type ? 1 : 0);
    return mk_val<value_bool>(is_type);
}
template<value_compare_op op>
static value test_compare_fn(const func_args & args) {
    args.ensure_count(2, 2);
    return mk_val<value_bool>(value_compare(args.get_pos(0), args.get_pos(1), op));
}

static void append_codepoint_as_ascii_json_escape(render_string & out, uint32_t codepoint) {
    auto append_u16 = [&out](uint32_t value) {
        char buf[8];
        snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(value));
        out.append(buf);
    };

    if (codepoint <= 0xFFFF) {
        append_u16(codepoint);
        return;
    }

    codepoint -= 0x10000;
    append_u16(0xD800 + ((codepoint >> 10) & 0x3FF));
    append_u16(0xDC00 + (codepoint & 0x3FF));
}

static render_string json_ensure_ascii_preserving_format(std::string_view json_str) {
    render_string output;
    render_budget::bytes(json_str.size());
    output.reserve(json_str.size());

    bool in_string = false;
    bool escaped = false;

    for (size_t pos = 0; pos < json_str.size();) {
        const char ch = json_str[pos];
        if (!in_string) {
            output.push_back(ch);
            if (ch == '"') {
                in_string = true;
            }
            ++pos;
            continue;
        }

        if (escaped) {
            output.push_back(ch);
            escaped = false;
            ++pos;
            continue;
        }

        if (ch == '\\') {
            output.push_back(ch);
            escaped = true;
            ++pos;
            continue;
        }

        if (ch == '"') {
            output.push_back(ch);
            in_string = false;
            ++pos;
            continue;
        }

        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch < 0x80) {
            output.push_back(ch);
            ++pos;
            continue;
        }

        auto parsed = common_parse_utf8_codepoint(json_str, pos);
        if (parsed.status != utf8_parse_result::SUCCESS) {
            render_budget::bytes(6);
            output.append("\\ufffd");
            ++pos;
            continue;
        }

        render_budget::bytes(12);
        append_codepoint_as_ascii_json_escape(output, parsed.codepoint);
        pos += parsed.bytes_consumed;
    }

    return output;
}

static std::string float_repr(double val);
static render_string value_to_json_render(const value & val, int indent, std::string_view item_sep, std::string_view key_sep, bool sort_keys);

// unmarked text is structure and is skipped; text with any input part counts like any other string
static void add_input_text_mark(const string & text, uint32_t & mark, bool & has_string) {
    if (std::any_of(text.parts.begin(), text.parts.end(), [](const string_part & p) { return p.is_input(); })) {
        has_string = true;
        mark &= text.common_mark();
    }
}

// many-to-one: keep in mark only the bits common to every string inside val; numbers and other scalars carry no text
// with input_only, unmarked strings are structure and are skipped, as for object keys
static void common_string_mark(const value & val, uint32_t & mark, bool & has_string, bool input_only = false, int depth = 0) {
    if (is_val<value_string>(val)) {
        if (input_only) {
            add_input_text_mark(val->as_string(), mark, has_string);
        } else {
            has_string = true;
            mark &= val->as_string().common_mark();
        }
        return;
    }
    if ((is_val<value_array>(val) || is_val<value_object>(val)) && depth >= JINJA_RECURSIVE_LIMIT) {
        throw std::runtime_error("value is nested more than " + std::to_string(JINJA_RECURSIVE_LIMIT) + " levels deep");
    }
    if (is_val<value_array>(val)) {
        for (const auto & item : val->as_array()) {
            common_string_mark(item, mark, has_string, input_only, depth + 1);
        }
    } else if (is_val<value_object>(val)) {
        for (const auto & pair : val->as_ordered_object()) {
            if (is_val<value_string>(pair.first)) {
                add_input_text_mark(pair.first->as_string(), mark, has_string);
            }
            common_string_mark(pair.second, mark, has_string, input_only, depth + 1);
        }
    }
}

static value tojson(const func_args & args) {
    args.ensure_count(1, 5);
    value val_ascii      = args.get_kwarg_or_pos("ensure_ascii", 1);
    value val_indent     = args.get_kwarg_or_pos("indent",       2);
    value val_separators = args.get_kwarg_or_pos("separators",   3);
    value val_sort       = args.get_kwarg_or_pos("sort_keys",    4);
    int indent = -1;
    if (args.ctx.is_get_stats) {
        // mark as used (recursively) for stats
        auto val_input = args.get_pos(0);
        value_t::stats_t::mark_used(val_input, true);
    }
    if (is_val<value_int>(val_indent)) {
        const auto width = val_indent->as_int();
        if (width > INT32_MAX) throw budget_exceeded();
        indent = static_cast<int>(std::max<int64_t>(0, width));
    }
    const bool sort_keys = val_sort->as_bool(); // undefined == false
    const bool ensure_ascii = val_ascii->as_bool(); // undefined == false
    std::string item_sep = (indent < 0 ? ", " : ",");
    std::string key_sep = ": ";
    if (is_val<value_array>(val_separators)) {
        const auto & separators = val_separators->as_array();
        if (separators.size() > 0) item_sep = separators[0]->as_string().str();
        if (separators.size() > 1) key_sep = separators[1]->as_string().str();
    }
    render_string json_str = value_to_json_render(args.get_pos(0), indent, item_sep, key_sep, sort_keys);
    if (ensure_ascii) {
        json_str = json_ensure_ascii_preserving_format(json_str);
    }
    auto res = mk_val<value_string>(string(std::move(json_str)));
    uint32_t mark = ~0u;
    bool has_string = false;
    common_string_mark(args.get_pos(0), mark, has_string);
    // a separator of any type is written into the result, so input text nested in it counts too
    if (is_val<value_array>(val_separators)) {
        const auto & separators = val_separators->as_array();
        for (size_t i = 0; i < separators.size() && i < 2; ++i) {
            common_string_mark(separators[i], mark, has_string, true);
        }
    }
    if (has_string && mark != 0) {
        res->mark_input(mark);
    }
    return res;
}

static value & get_attribute(const value & val, const value & attr, value & default_val) {
    if (!attr->is_undefined()) {
        if (is_val<value_array>(val)) {
            value idx = attr;

            if (is_val<value_string>(attr)) {
                const std::string s = attr->as_string().str();
                if (!s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); })) {
                    try {
                        idx = mk_val<value_int>(std::stoll(s));
                    } catch (const budget_exceeded &) { throw; } catch (const std::bad_alloc &) { throw; } catch (...) {
                        idx = mk_val<value_undefined>();
                    }
                }
            }

            return val->at(idx, default_val);
        } else if (is_val<value_object>(val)) {
            return val->at(attr, default_val);
        }
    }
    return default_val;
}

template<bool is_reject, bool lookup_attr>
static value select_or_reject(const func_args & args) {
    // example: array | select("odd") -> test_is_odd(item)
    // example: array | selectattr("status", "equalto", "active") -> test_is_equalto(item.status, "active")
    constexpr size_t test_pos = lookup_attr ? 2 : 1;
    args.ensure_count(test_pos);
    args.ensure_val<value_array>(args.get_pos(0));
    value attr;
    if constexpr (lookup_attr) {
        attr = args.get_pos(1);
        args.ensure_val<value_string>(attr);
    }

    auto & builtins = global_builtins();
    auto test_it = builtins.end();
    if (args.count() > test_pos) {
        args.ensure_val<value_string>(args.get_pos(test_pos));
        std::string test_name = args.get_pos(test_pos)->as_string().str();
        test_it = builtins.find("test_is_" + test_name);
        if (test_it == builtins.end()) {
            throw raised_exception(std::string(args.func_name) + ": unknown test '" + test_name + "'");
        }
    }

    const auto & arr = args.get_pos(0)->as_array();
    auto out = mk_val<value_array>();
    value val_default = mk_val<value_undefined>();

    for (const auto & item : arr) {
        value val = item;
        if constexpr (lookup_attr) {
            val = get_attribute(item, attr, val_default);
        }
        bool is_selected;
        if (test_it == builtins.end()) {
            is_selected = val->as_bool();
        } else {
            func_args test_args(args.ctx);
            test_args.push_back(val);
            for (size_t i = test_pos + 1; i < args.count(); i++) {
                test_args.push_back(args.get_pos(i));
            }
            is_selected = test_it->second(test_args)->as_bool();
        }
        if constexpr (is_reject) is_selected = !is_selected;
        if (is_selected) out->push_back(item);
    }
    return out;
}

static value default_value(const func_args & args) {
    args.ensure_count(2, 3);
    value val_check = args.get_kwarg_or_pos("boolean", 2);
    bool check_bool = val_check->as_bool(); // undefined == false
    bool no_value = check_bool
        ? (!args.get_pos(0)->as_bool())
        : (args.get_pos(0)->is_undefined() || args.get_pos(0)->is_none());
    return no_value ? args.get_pos(1) : args.get_pos(0);
}

static value toobject(const func_args & args) {
    auto out = mk_val<value_object>();
    value iter = args.get_pos(0, mk_val<value_undefined>());
    bool iter_first = false;
    if (is_val<value_array>(iter)) {
        iter_first = true;
        for (const auto & it : iter->as_array()) {
            if (is_val<value_array>(it) && it->as_array().size() == 2) {
                auto tuple = it->as_array();
                auto key = tuple[0];
                auto val = tuple[1];
                JJ_DEBUG("namespace/dict: adding key '%s'", key->as_string().str().c_str());
                out->insert(key, val);
            } else {
                throw raised_exception("namespace/dict() iterable argument must consist of tuples, not " + it->type());
            }
        }
    } else if (is_val<value_object>(iter)) {
        iter_first = true;
        for (const auto & pair : iter->as_ordered_object()) {
            JJ_DEBUG("namespace/dict: adding key '%s'", pair.first->as_string().str().c_str());
            out->insert(pair.first, pair.second);
        }
    }
    for (const auto & arg : args.get_args()) {
        if (is_val<value_kwarg>(arg)) {
            auto kwarg = cast_val<value_kwarg>(arg);
            JJ_DEBUG("namespace/dict: adding key '%s'", kwarg->key.c_str());
            out->insert(kwarg->key, kwarg->val);
        } else if (!iter_first) {
            throw raised_exception("namespace/dict() arguments must be kwargs, dict and/or iterable of tuples, not " + arg->type());
        }
        iter_first = false;
    }
    return out;
}

const func_builtins & global_builtins() {
    static const func_builtins builtins = {
        {"raise_exception", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            std::string msg = args.get_pos(0)->as_string().str();
            throw raised_exception("Jinja Exception: " + msg);
        }},
        {"dict", toobject},
        {"namespace", [](const func_args & args) -> value {
            // unlike a dict, a namespace has no methods: ns.items is the attribute, as in jinja2
            value out = toobject(args);
            cast_val<value_object>(out)->has_builtins = false;
            return out;
        }},
        {"strftime_now", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            std::string format = args.get_pos(0)->as_string().str();
            // get current time
            // TODO: make sure this is the same behavior as Python's strftime
            char buf[100];
            std::tm local{};
#ifdef _WIN32
            const bool valid = localtime_s(&local, &args.ctx.current_time) == 0;
#else
            const bool valid = localtime_r(&args.ctx.current_time, &local) != nullptr;
#endif
            if (valid && std::strftime(buf, sizeof(buf), format.c_str(), &local)) {
                return mk_val<value_string>(std::string(buf));
            } else {
                throw raised_exception("strftime_now: failed to format time");
            }
        }},
        {"range", [](const func_args & args) -> value {
            args.ensure_count(1, 3);
            args.ensure_vals<value_int, value_int, value_int>(true, false, false);

            auto arg0 = args.get_pos(0);
            auto arg1 = args.get_pos(1, mk_val<value_undefined>());
            auto arg2 = args.get_pos(2, mk_val<value_undefined>());

            int64_t start, stop, step;
            if (args.count() == 1) {
                start = 0;
                stop = arg0->as_int();
                step = 1;
            } else if (args.count() == 2) {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = 1;
            } else {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = arg2->as_int();
            }

            auto out = mk_val<value_array>();
            if (step == 0) {
                throw raised_exception("range() step argument must not be zero");
            }
            if (step > 0) {
                for (int64_t i = start; i < stop; i += step) {
                    out->push_back(mk_val<value_int>(i));
                    if (i > INT64_MAX - step) break;
                }
            } else {
                for (int64_t i = start; i > stop; i += step) {
                    out->push_back(mk_val<value_int>(i));
                    if (i < INT64_MIN - step) break;
                }
            }
            return out;
        }},
        {"tojson", tojson},

        // tests
        {"test_is_boolean", test_type_fn<value_bool>},
        {"test_is_callable", test_type_fn<value_func>},
        {"test_is_odd", [](const func_args & args) -> value {
            args.ensure_vals<value_int>();
            int64_t val = args.get_pos(0)->as_int();
            return mk_val<value_bool>(val % 2 != 0);
        }},
        {"test_is_even", [](const func_args & args) -> value {
            args.ensure_vals<value_int>();
            int64_t val = args.get_pos(0)->as_int();
            return mk_val<value_bool>(val % 2 == 0);
        }},
        {"test_is_false", [](const func_args & args) -> value {
            args.ensure_count(1);
            bool val = is_val<value_bool>(args.get_pos(0)) && !args.get_pos(0)->as_bool();
            return mk_val<value_bool>(val);
        }},
        {"test_is_true", [](const func_args & args) -> value {
            args.ensure_count(1);
            bool val = is_val<value_bool>(args.get_pos(0)) && args.get_pos(0)->as_bool();
            return mk_val<value_bool>(val);
        }},
        {"test_is_divisibleby", [](const func_args & args) -> value {
            args.ensure_vals<value_int, value_int>();
            const int64_t a = args.get_pos(0)->as_int();
            const int64_t b = args.get_pos(1)->as_int();
            if (b == 0) {
                throw std::runtime_error("divisibleby: division by zero");
            }
            bool res = b == -1 || a % b == 0; // avoid INT64_MIN % -1 overflow
            return mk_val<value_bool>(res);
        }},
        {"test_is_string", test_type_fn<value_string>},
        {"test_is_integer", test_type_fn<value_int>},
        {"test_is_float", test_type_fn<value_float>},
        {"test_is_number", test_type_fn<value_int, value_float>},
        {"test_is_iterable", test_type_fn<value_object, value_array, value_string, value_undefined>},
        {"test_is_sequence", test_type_fn<value_object, value_array, value_string, value_undefined>},
        {"test_is_mapping", test_type_fn<value_object>},
        {"test_is_lower", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            return mk_val<value_bool>(cast_val<value_string>(args.get_pos(0))->val_str.is_lowercase());
        }},
        {"test_is_upper", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            return mk_val<value_bool>(cast_val<value_string>(args.get_pos(0))->val_str.is_uppercase());
        }},
        {"test_is_none", test_type_fn<value_none>},
        {"test_is_defined", [](const func_args & args) -> value {
            args.ensure_count(1);
            bool res = !args.get_pos(0)->is_undefined();
            JJ_DEBUG("test_is_defined: result=%d", res ? 1 : 0);
            return mk_val<value_bool>(res);
        }},
        {"test_is_undefined", test_type_fn<value_undefined>},
        {"test_is_eq", test_compare_fn<value_compare_op::eq>},
        {"test_is_equalto", test_compare_fn<value_compare_op::eq>},
        {"test_is_ge", test_compare_fn<value_compare_op::ge>},
        {"test_is_gt", test_compare_fn<value_compare_op::gt>},
        {"test_is_greaterthan", test_compare_fn<value_compare_op::gt>},
        {"test_is_lt", test_compare_fn<value_compare_op::lt>},
        {"test_is_lessthan", test_compare_fn<value_compare_op::lt>},
        {"test_is_ne", test_compare_fn<value_compare_op::ne>},
        {"test_is_in", [](const func_args & args) -> value {
            args.ensure_count(2);
            auto needle   = args.get_pos(0);
            auto haystack = args.get_pos(1);
            if (is_val<value_undefined>(haystack)) {
                return mk_val<value_bool>(false);
            }
            if (is_val<value_array>(haystack)) {
                for (const auto & item : haystack->as_array()) {
                    render_budget::work();
                    if (*needle == *item) {
                        return mk_val<value_bool>(true);
                    }
                }
                return mk_val<value_bool>(false);
            }
            if (is_val<value_string>(haystack)) {
                if (!is_val<value_string>(needle)) {
                    throw raised_exception("'in' test expects args[1] as string when args[0] is string, got args[1] as " + needle->type());
                }
                const auto & hs = cast_val<value_string>(haystack)->val_str;
                const auto & ns = cast_val<value_string>(needle)->val_str;
                render_budget::work(1 + hs.length() / 64);
                render_budget::work(1 + ns.length() / 64);
                if (hs.parts.size() <= 1 && ns.parts.size() <= 1) {
                    const std::string_view hv = hs.parts.empty() ? std::string_view() : std::string_view(hs.parts[0].val);
                    const std::string_view nv = ns.parts.empty() ? std::string_view() : std::string_view(ns.parts[0].val);
                    return mk_val<value_bool>(hv.find(nv) != std::string_view::npos);
                }
                return mk_val<value_bool>(hs.str().find(ns.str()) != std::string::npos);
            }
            if (is_val<value_object>(haystack)) {
                return mk_val<value_bool>(haystack->has_key(needle));
            }
            throw raised_exception("'in' test expects iterable as first argument, got " + haystack->type());
        }},
        {"test_is_test", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            auto & builtins = global_builtins();
            std::string test_name = cast_val<value_string>(args.get_pos(0))->val_str.str();
            auto it = builtins.find("test_is_" + test_name);
            bool res = it != builtins.end();
            return mk_val<value_bool>(res);
        }},
        {"test_is_sameas", [](const func_args & args) -> value {
            // Check if an object points to the same memory address as another object
            args.ensure_count(2);
            auto a = args.get_pos(0);
            auto b = args.get_pos(1);
            bool res = false;
            if (!is_val<value_undefined>(a) && !is_val<value_undefined>(b)) {
                if (is_val<value_none>(a) && is_val<value_none>(b)) {
                    res = true;
                } else if (is_val<value_bool>(a) && is_val<value_bool>(b)) {
                    if (a->as_bool() == b->as_bool()) {
                        res = true;
                    }
                } else if (is_val<value_int>(a) && is_val<value_int>(b)) {
                    const int64_t x = a->as_int();
                    // Allow comparison within small-int cache range
                    if (x >= -5 && x <= 256 && x == b->as_int()) {
                        res = true;
                    }
                } else if (a == b) {
                    res = true;
                }
            }
            return mk_val<value_bool>(res);
        }},
        {"test_is_escaped", [](const func_args & args) -> value {
            (void)args;
            throw not_implemented_exception("escaped test not implemented");
        }},
        {"test_is_filter", [](const func_args & args) -> value {
            (void)args;
            throw not_implemented_exception("filter test not implemented");
        }},
    };
    return builtins;
}

value find_builtin_func(context & ctx, const std::string & name, value & input) {
    JJ_DEBUG("Trying built-in function '%s' for type %s", name.c_str(), input->type().c_str());
    if (ctx.is_get_stats) {
        value_t::stats_t::mark_used(input);
        input->stats.ops.insert(name);
    }
    const auto & builtins = input->get_builtins();
    auto it = builtins.find(name);
    if (it != builtins.end()) {
        JJ_DEBUG("Binding built-in '%s'", name.c_str());
        return mk_val<value_func>(name, it->second, input);
    }
    return nullptr;
}

value try_builtin_func(context & ctx, const std::string & name, value & input, bool undef_on_missing) {
    value func = find_builtin_func(ctx, name, input);
    if (func) {
        return func;
    }
    if (undef_on_missing) {
        return mk_val<value_undefined>(name);
    }
    throw std::runtime_error("Unknown (built-in) filter '" + name + "' for type " + input->type());
}

value apply_filter_by_name(context & ctx, std::string filter_id, value input, const func_args & args) {
    if (filter_id == "count") {
        filter_id = "length";
    } else if (filter_id == "d") {
        filter_id = "default";
    } else if (filter_id == "e") {
        filter_id = "escape";
    } else if (filter_id == "trim") {
        filter_id = "strip";
    }

    // TODO: Refactor filters so this coercion can be done automatically
    if (!input->is_undefined() && !is_val<value_string>(input) && (
        filter_id == "capitalize" ||
        filter_id == "lower" ||
        filter_id == "replace" ||
        filter_id == "strip" ||
        filter_id == "title" ||
        filter_id == "upper" ||
        filter_id == "wordcount"
    )) {
        JJ_DEBUG("Coercing %s to String for '%s' filter", input->type().c_str(), filter_id.c_str());
        input = mk_val<value_string>(input->as_string());
    }

    if (ctx.is_get_stats) {
        value_t::stats_t::mark_used(input);
        input->stats.ops.insert(filter_id);
    }
    const auto & builtins = input->get_builtins();
    auto it = builtins.find(filter_id);
    if (it == builtins.end()) {
        throw std::runtime_error("Unknown (built-in) filter '" + filter_id + "' for type " + input->type());
    }
    func_args call_args(args, filter_id, input);
    return it->second(call_args);
}


const func_builtins & value_int_t::get_builtins() const {
    static const func_builtins builtins = {
        {"default", default_value},
        {"abs", [](const func_args & args) -> value {
            args.ensure_vals<value_int>();
            int64_t val = args.get_pos(0)->as_int();
            if (val == INT64_MIN) return mk_val<value_int>(uint64_t{1} << 63, value_int_t::wide_unsigned{});
            return mk_val<value_int>(val < 0 ? -val : val);
        }},
        {"int", [](const func_args & args) -> value {
            args.ensure_vals<value_int>();
            return mk_val<value_int>(args.get_pos(0)->as_int());
        }},
        {"float", [](const func_args & args) -> value {
            args.ensure_vals<value_int>();
            double val = static_cast<double>(args.get_pos(0)->as_int());
            return mk_val<value_float>(val);
        }},
        {"safe", tojson},
        {"string", tojson},
        {"tojson", tojson},
    };
    return builtins;
}


string value_float_t::as_string() const {
    return string(float_repr(val_flt));
}

const func_builtins & value_float_t::get_builtins() const {
    // Python's str() of a float, nan and inf stay as they are (tojson writes NaN and Infinity)
    static const func_handler tostring = [](const func_args & args) -> value {
        args.ensure_vals<value_float>();
        return mk_val<value_string>(args.get_pos(0)->as_string());
    };
    static const func_builtins builtins = {
        {"default", default_value},
        {"abs", [](const func_args & args) -> value {
            args.ensure_vals<value_float>();
            double val = args.get_pos(0)->as_float();
            return mk_val<value_float>(val < 0.0 ? -val : val);
        }},
        {"int", [](const func_args & args) -> value {
            args.ensure_vals<value_float>();
            int64_t val = float_to_int(args.get_pos(0)->as_float());
            return mk_val<value_int>(val);
        }},
        {"float", [](const func_args & args) -> value {
            args.ensure_vals<value_float>();
            return mk_val<value_float>(args.get_pos(0)->as_float());
        }},
        {"safe", tostring},
        {"string", tostring},
        {"tojson", tojson},
    };
    return builtins;
}

[[noreturn]] static value string_join_not_implemented(const func_args &) {
    throw not_implemented_exception("String join builtin not implemented");
}

static value string_strip_impl(const func_args & args, bool left, bool right) {
    args.ensure_kwargs({"chars"});
    args.ensure_count(1, 2);
    const auto name = args.func_name;
    value val_input = args.get_pos(0);
    if (!is_val<value_string>(val_input)) {
        throw raised_exception(std::string(name) + "() first argument must be a string");
    }
    const auto & source = cast_val<value_string>(val_input)->val_str;
    value val_chars = args.get_kwarg_or_pos("chars", 1);
    if (val_chars->is_undefined() || is_val<value_none>(val_chars)) {
        return mk_val<value_string>(source.strip(left, right));
    }
    if (!is_val<value_string>(val_chars)) {
        throw raised_exception(std::string(name) + "() argument must be None or str");
    }
    const auto & chars_str = cast_val<value_string>(val_chars)->val_str;
    if (chars_str.parts.size() <= 1) {
        const std::string_view cv = chars_str.parts.empty() ? std::string_view() : std::string_view(chars_str.parts[0].val);
        return mk_val<value_string>(source.strip(left, right, cv));
    }
    return mk_val<value_string>(source.strip(left, right, chars_str.str()));
}

static value string_split(const func_args & args, bool reverse) {
    args.ensure_count(1, 3);
    args.ensure_val<value_string>(args.get_pos(0));
    const auto & source = cast_val<value_string>(args.get_pos(0))->val_str;
    render_string flat_source;
    std::string_view text;
    if (source.parts.size() == 1) {
        text = std::string_view(source.parts[0].val);
    } else if (!source.parts.empty()) {
        flat_source.reserve(source.length());
        for (const auto & part : source.parts) {
            render_budget::work();
            render_budget::bytes(part.val.size());
            flat_source.append(part.val);
        }
        text = flat_source;
    }
    // Preserve the pinned engine's default separator when one is omitted.
    render_string flat_sep;
    std::string_view sep = " ";
    if (args.count() > 1) {
        value sep_val = args.get_pos(1);
        if (is_val<value_string>(sep_val)) {
            const auto & sep_str = cast_val<value_string>(sep_val)->val_str;
            if (sep_str.parts.size() == 1) {
                sep = std::string_view(sep_str.parts[0].val);
            } else {
                flat_sep.reserve(sep_str.length());
                for (const auto & part : sep_str.parts) {
                    render_budget::work();
                    render_budget::bytes(part.val.size());
                    flat_sep.append(part.val);
                }
                sep = flat_sep;
            }
        } else {
            const auto s = sep_val->as_string().str();
            flat_sep.assign(s.data(), s.size());
            sep = flat_sep;
        }
    }
    if (sep.empty()) throw raised_exception("empty separator");
    int64_t count = args.count() > 2 ? args.get_pos(2)->as_int() : -1;
    auto result = mk_val<value_array>();
    size_t first = 0, last = text.size();
    while (count != 0 && last - first >= sep.size()) {
        const auto at = reverse ? text.rfind(sep, last - sep.size()) : text.find(sep, first);
        if (at == std::string_view::npos) break;
        if (reverse) {
            result->push_back(mk_val<value_string>(source.byte_range(at + sep.size(), last)));
            last = at;
        } else {
            result->push_back(mk_val<value_string>(source.byte_range(first, at)));
            first = at + sep.size();
        }
        if (count > 0) --count;
    }
    result->push_back(mk_val<value_string>(source.byte_range(first, last)));
    if (reverse) result->reverse();
    return result;
}

const func_builtins & value_string_t::get_builtins() const {
    static const func_builtins builtins = {
        {"default", default_value},
        {"upper", [](const func_args & args) -> value {
            args.ensure_kwargs();
            args.ensure_count(1, 1);
            args.ensure_vals<value_string>();
            jinja::string str = args.get_pos(0)->as_string().uppercase();
            return mk_val<value_string>(std::move(str));
        }},
        {"lower", [](const func_args & args) -> value {
            args.ensure_kwargs();
            args.ensure_count(1, 1);
            args.ensure_vals<value_string>();
            jinja::string str = args.get_pos(0)->as_string().lowercase();
            return mk_val<value_string>(std::move(str));
        }},
        {"strip", [](const func_args & args) -> value {
            return string_strip_impl(args, true, true);
        }},
        {"rstrip", [](const func_args & args) -> value {
            return string_strip_impl(args, false, true);
        }},
        {"lstrip", [](const func_args & args) -> value {
            return string_strip_impl(args, true, false);
        }},
        {"title", [](const func_args & args) -> value {
            args.ensure_kwargs();
            args.ensure_count(1, 1);
            args.ensure_vals<value_string>();
            jinja::string str = args.get_pos(0)->as_string().titlecase();
            return mk_val<value_string>(std::move(str));
        }},
        {"capitalize", [](const func_args & args) -> value {
            args.ensure_kwargs();
            args.ensure_count(1, 1);
            args.ensure_vals<value_string>();
            jinja::string str = args.get_pos(0)->as_string().capitalize();
            return mk_val<value_string>(std::move(str));
        }},
        {"length", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            return mk_val<value_int>(cast_val<value_string>(args.get_pos(0))->val_str.characters());
        }},
        {"startswith", [](const func_args & args) -> value {
            args.ensure_vals<value_string, value_string>();
            const auto & str = cast_val<value_string>(args.get_pos(0))->val_str;
            const auto & prefix = cast_val<value_string>(args.get_pos(1))->val_str;
            return mk_val<value_bool>(str.starts_with(prefix));
        }},
        {"endswith", [](const func_args & args) -> value {
            args.ensure_vals<value_string, value_string>();
            const auto & str = cast_val<value_string>(args.get_pos(0))->val_str;
            const auto & suffix = cast_val<value_string>(args.get_pos(1))->val_str;
            return mk_val<value_bool>(str.ends_with(suffix));
        }},
        {"split", [](const func_args & args) -> value { return string_split(args, false); }},
        {"rsplit", [](const func_args & args) -> value { return string_split(args, true); }},
        {"replace", [](const func_args & args) -> value {
            args.ensure_vals<value_string, value_string, value_string, value_int>(true, true, true, false);
            const auto & source = cast_val<value_string>(args.get_pos(0))->val_str;
            const auto & old_str = cast_val<value_string>(args.get_pos(1))->val_str;
            const auto & replacement = cast_val<value_string>(args.get_pos(2))->val_str;
            int64_t count = args.count() > 3 ? args.get_pos(3)->as_int() : -1;
            if (count == 0) return args.get_pos(0);
            render_string flat_source;
            std::string_view text;
            if (source.parts.size() == 1) {
                text = std::string_view(source.parts[0].val);
            } else if (!source.parts.empty()) {
                flat_source.reserve(source.length());
                for (const auto & part : source.parts) {
                    render_budget::work();
                    render_budget::bytes(part.val.size());
                    flat_source.append(part.val);
                }
                text = flat_source;
            }
            render_string flat_old;
            std::string_view old;
            if (old_str.parts.size() == 1) {
                old = std::string_view(old_str.parts[0].val);
            } else if (!old_str.parts.empty()) {
                flat_old.reserve(old_str.length());
                for (const auto & part : old_str.parts) {
                    render_budget::work();
                    render_budget::bytes(part.val.size());
                    flat_old.append(part.val);
                }
                old = flat_old;
            }
            string result;
            if (old.empty()) {
                result.append(replacement);
                if (count > 0) --count;
                source.each_character(false, [&](uint32_t mark, std::string_view cp) {
                    result.append(string(cp, mark));
                    if (count != 0) result.append(replacement);
                    if (count > 0) --count;
                });
            } else {
                size_t pos = 0, next;
                while (count != 0 && (next = text.find(old, pos)) != std::string_view::npos) {
                    result.append(source.byte_range(pos, next));
                    result.append(replacement);
                    pos = next + old.size();
                    if (count > 0) --count;
                }
                if (pos == 0) {
                    render_budget::work(1 + text.size() / 64);
                    return args.get_pos(0);
                }
                result.append(source.byte_range(pos, text.size()));
            }
            return mk_val<value_string>(std::move(result));
        }},
        {"format", [](const func_args & args) -> value {
            value val_input = args.get_pos(0);
            if (!is_val<value_string>(val_input)) {
                throw raised_exception("format() first argument must be a string");
            }
            const jinja::string & fmt = val_input->as_string();
            const uint32_t fmt_mark = fmt.combined_mark();

            const std::string str = fmt.str();
            jinja::string result;
            std::string literal;
            auto flush_literal = [&]() {
                if (!literal.empty()) {
                    result.append(string(literal, fmt_mark));
                    literal.clear();
                }
            };

            size_t arg_idx = 1; // positional args follow the format string
            for (size_t i = 0; i < str.size(); ++i) {
                if (str[i] != '{') {
                    literal += str[i];
                    continue;
                }
                if (i + 1 >= str.size() || str[i + 1] != '}') {
                    throw not_implemented_exception("format() only supports simple '{}' placeholders");
                }
                ++i;
                flush_literal();
                const jinja::string arg_str = args.get_pos(arg_idx++)->as_string();
                result.append(arg_str);
            }
            flush_literal();
            return mk_val<value_string>(std::move(result));
        }},
        {"int", [](const func_args & args) -> value {
            value val_input   = args.get_pos(0);
            value val_default = args.get_kwarg_or_pos("default", 1);
            value val_base    = args.get_kwarg_or_pos("base",    2);
            const int base = val_base->is_undefined() ? 10 : val_base->as_int();
            if (base != 0 && (base < 2 || base > 36)) {
                // an out-of-range base makes std::stoi fail fast on the MSVC CRT instead of throwing
                throw raised_exception("int() base must be 0 or between 2 and 36");
            }
            if (is_val<value_string>(val_input) == false) {
                throw raised_exception("int() first argument must be a string");
            }
            // remove leading and trailing whitespace so the parsers must use the whole string
            std::string str = val_input->as_string().strip(true, true).str();
            // in base 0, python uses the 0x, 0o and 0b prefixes, and reads a leading 0 as decimal, not octal
            // a matching prefix is also allowed when the base is 16, 8 or 2
            std::string int_str = str;
            int parse_base = base == 0 ? 10 : base;
            size_t prefix_pos = !str.empty() && (str[0] == '+' || str[0] == '-') ? 1 : 0;
            if (prefix_pos + 2 < str.size() && str[prefix_pos] == '0') {
                const char c = str[prefix_pos + 1];
                int prefix_base = 0;
                if (c == 'x' || c == 'X') {
                    prefix_base = 16;
                } else if (c == 'o' || c == 'O') {
                    prefix_base = 8;
                } else if (c == 'b' || c == 'B') {
                    prefix_base = 2;
                }
                if (prefix_base != 0 && (base == 0 || base == prefix_base)) {
                    parse_base = prefix_base;
                    // stoll does not know the 0o prefix, drop "0o" or "0b" and keep the sign
                    // only if a digit or letter follows, else "0o-17" would turn into "-17"
                    if (prefix_base != 16 && std::isalnum(static_cast<unsigned char>(str[prefix_pos + 2]))) {
                        int_str.erase(prefix_pos, 2);
                    }
                }
            }
            try {
                size_t pos = 0;
                const int64_t res = std::stoll(int_str, &pos, parse_base);
                if (pos == int_str.size()) {
                    return mk_val<value_int>(res);
                }
            } catch (const std::logic_error &) {
                // try the float parse below
            }
            // like jinja2, fall back to int(float(str)), so "1e3"|int is 1000
            // std::stod accepts hex floats like "0x10", but python does not
            if (str.find_first_of("xX") == std::string::npos) {
                try {
                    size_t pos = 0;
                    const double res = std::stod(str, &pos);
                    // the range check is false for nan, and keeps the cast to int64_t safe
                    if (pos == str.size() && res >= -9223372036854775808.0 && res < 9223372036854775808.0) {
                        return mk_val<value_int>(float_to_int(res));
                    }
                } catch (const std::logic_error &) {
                    // fall through to the default
                }
            }
            return mk_val<value_int>(val_default->is_undefined() ? 0 : val_default->as_int());
        }},
        {"float", [](const func_args & args) -> value {
            args.ensure_vals<value_string>();
            value val_default = args.get_kwarg_or_pos("default", 1);
            std::string str = args.get_pos(0)->as_string().str();
            try {
                return mk_val<value_float>(std::stod(str));
            } catch (const budget_exceeded &) { throw; } catch (const std::bad_alloc &) { throw; } catch (...) {
                return mk_val<value_float>(val_default->is_undefined() ? 0.0 : val_default->as_float());
            }
        }},
        {"string", [](const func_args & args) -> value {
            // no-op
            args.ensure_vals<value_string>();
            return mk_val<value_string>(args.get_pos(0)->as_string());
        }},
        {"default", [](const func_args & args) -> value {
            value input = args.get_pos(0);
            if (!is_val<value_string>(input)) {
                throw raised_exception("default() first argument must be a string");
            }
            value default_val = mk_val<value_string>("");
            if (args.count() > 1 && !args.get_pos(1)->is_undefined()) {
                default_val = args.get_pos(1);
            }
            value boolean_val = args.get_kwarg_or_pos("boolean", 2); // undefined == false
            if (input->is_undefined() || (boolean_val->as_bool() && !input->as_bool())) {
                return default_val;
            } else {
                return input;
            }
        }},
        {"slice", [](const func_args & args) -> value {
            args.ensure_count(1, 4);
            args.ensure_vals<value_string, value_int, value_int, value_int>(true, true, false, false);

            auto arg0 = args.get_pos(1);
            auto arg1 = args.get_pos(2, mk_val<value_undefined>());
            auto arg2 = args.get_pos(3, mk_val<value_undefined>());

            int64_t start, stop, step;
            if (args.count() == 1) {
                start = 0;
                stop = arg0->as_int();
                step = 1;
            } else if (args.count() == 2) {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = 1;
            } else {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = arg2->as_int();
            }
            if (step == 0) {
                throw raised_exception("slice step cannot be zero");
            }
            auto input = args.get_pos(0);
            return mk_val<value_string>(cast_val<value_string>(input)->val_str.slice(start, stop, step));
        }},
        {"safe", [](const func_args & args) -> value {
            // no-op for now
            args.ensure_vals<value_string>();
            return args.get_pos(0);
        }},
        {"tojson", tojson},
        {"indent", [](const func_args &args) -> value {
            args.ensure_count(1, 4);
            value val_input  = args.get_pos(0);
            value val_width  = args.get_kwarg_or_pos("width", 1);
            const bool first = args.get_kwarg_or_pos("first", 2)->as_bool(); // undefined == false
            const bool blank = args.get_kwarg_or_pos("blank", 3)->as_bool(); // undefined == false
            if (!is_val<value_string>(val_input)) {
                throw raised_exception("indent() first argument must be a string");
            }
            std::string indent;
            if (is_val<value_int>(val_width)) {
                const auto width = std::max<int64_t>(0, val_width->as_int());
                render_budget::bytes(static_cast<size_t>(width));
                indent.assign(static_cast<size_t>(width), ' ');
            } else if (is_val<value_string>(val_width)) {
                indent = val_width->as_string().str();
            } else {
                indent = "    ";
            }
            std::string indented;
            std::string input = val_input->as_string().str();
            std::istringstream iss = std::istringstream(input);
            std::string line;
            bool is_first_line = true;
            while (std::getline(iss, line)) {
                if (!is_first_line) {
                    indented.push_back('\n');
                }
                if (is_first_line ? first : (!line.empty() || blank)) {
                    render_budget::bytes(indent.size());
                    indented += indent;
                }
                render_budget::bytes(line.size() + 1);
                indented += line;
                is_first_line = false;
            }
            if (!input.empty() && input.back() == '\n') {
                indented.push_back('\n');
                if (blank) {
                    render_budget::bytes(indent.size());
                    indented += indent;
                }
            }

            auto res = mk_val<value_string>(indented);
            res->val_str.mark_input_based_on(val_input->as_string());
            return res;
        }},
        {"join", string_join_not_implemented},
    };
    return builtins;
}


const func_builtins & value_bool_t::get_builtins() const {
    static const func_handler tostring = [](const func_args & args) -> value {
        args.ensure_vals<value_bool>();
        bool val = args.get_pos(0)->as_bool();
        return mk_val<value_string>(val ? "True" : "False");
    };
    static const func_builtins builtins = {
        {"default", default_value},
        {"int", [](const func_args & args) -> value {
            args.ensure_vals<value_bool>();
            bool val = args.get_pos(0)->as_bool();
            return mk_val<value_int>(val ? 1 : 0);
        }},
        {"float", [](const func_args & args) -> value {
            args.ensure_vals<value_bool>();
            bool val = args.get_pos(0)->as_bool();
            return mk_val<value_float>(val ? 1.0 : 0.0);
        }},
        {"safe", tostring},
        {"string", tostring},
        {"tojson", tojson},
    };
    return builtins;
}

static value array_sum(const func_args & args) {
    args.ensure_kwargs({"attribute", "start"});
    args.ensure_count(1, 3);
    args.ensure_vals<value_array>();
    value undef     = mk_val<value_undefined>();
    value attribute = args.get_kwarg_or_pos("attribute", 1);
    value start     = args.get_kwarg_or_pos("start",     2);
    // same as the + operator: compute in double, int result if all operands are int
    bool   is_float = is_val<value_float>(start);
    double sum      = start->is_undefined() ? 0.0 : start->as_float();
    for (const auto & item : args.get_pos(0)->as_array()) {
        value v = attribute->is_undefined() ? item : get_attribute(item, attribute, undef);
        if (v->is_undefined() && !attribute->is_undefined()) {
            throw raised_exception("sum: " + item->type() + " has no attribute '" + attribute->as_string().str() + "'");
        }
        if (!is_val<value_int>(v) && !is_val<value_float>(v)) {
            throw raised_exception("sum: unsupported operand type " + v->type());
        }
        is_float = is_float || is_val<value_float>(v);
        sum += v->as_float();
    }
    return is_float ? value(mk_val<value_float>(sum)) : value(mk_val<value_int>(float_to_int(sum)));
}

const func_builtins & value_array_t::get_builtins() const {
    static const func_builtins builtins = {
        {"default", default_value},
        {"list", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            const auto & arr = args.get_pos(0)->as_array();
            auto result = mk_val<value_array>();
            for (const auto& v : arr) {
                result->push_back(v);
            }
            return result;
        }},
        {"first", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            const auto & arr = args.get_pos(0)->as_array();
            if (arr.empty()) {
                return mk_val<value_undefined>();
            }
            return arr[0];
        }},
        {"last", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            const auto & arr = args.get_pos(0)->as_array();
            if (arr.empty()) {
                return mk_val<value_undefined>();
            }
            return arr[arr.size() - 1];
        }},
        {"length", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            const auto & arr = args.get_pos(0)->as_array();
            return mk_val<value_int>(static_cast<int64_t>(arr.size()));
        }},
        {"slice", [](const func_args & args) -> value {
            args.ensure_count(1, 4);
            args.ensure_vals<value_array, value_int, value_int, value_int>(true, true, false, false);

            auto val  = args.get_pos(0);
            auto arg0 = args.get_pos(1);
            auto arg1 = args.get_pos(2, mk_val<value_undefined>());
            auto arg2 = args.get_pos(3, mk_val<value_undefined>());

            int64_t start, stop, step;
            if (args.count() == 1) {
                start = 0;
                stop = arg0->as_int();
                step = 1;
            } else if (args.count() == 2) {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = 1;
            } else {
                start = arg0->as_int();
                stop = arg1->as_int();
                step = arg2->as_int();
            }
            if (step == 0) {
                throw raised_exception("slice step cannot be zero");
            }
            auto arr = slice(val->as_array(), start, stop, step);
            return is_val<value_tuple>(val) ? mk_val<value_tuple>(std::move(arr)) : mk_val<value_array>(std::move(arr));
        }},
        {"selectattr", select_or_reject<false, true>},
        {"select", select_or_reject<false, false>},
        {"rejectattr", select_or_reject<true, true>},
        {"reject", select_or_reject<true, false>},
        {"sum", array_sum},
        {"join", [](const func_args & args) -> value {
            args.ensure_kwargs({"d", "attribute"});
            args.ensure_count(1, 3);
            if (!is_val<value_array>(args.get_pos(0))) {
                throw raised_exception("join() first argument must be an array");
            }
            value val_delim = args.get_kwarg_or_pos("d",         1);
            value attribute = args.get_kwarg_or_pos("attribute", 2);
            value undef = mk_val<value_undefined>();
            const auto & arr = args.get_pos(0)->as_array();
            // join is a concatenation, like ~: every item and delimiter keeps the marks of its own parts
            const string delim = val_delim->is_undefined() ? string() : val_delim->as_string();
            auto res = mk_val<value_string>();
            for (size_t i = 0; i < arr.size(); ++i) {
                value val_arr = arr[i];
                if (!attribute->is_undefined()) {
                    val_arr = get_attribute(val_arr, attribute, undef);
                }
                if (!is_val<value_string>(val_arr) && !is_val<value_int>(val_arr) && !is_val<value_float>(val_arr)) {
                    throw raised_exception("join() can only join arrays of strings or numerics");
                }
                res->val_str.append(val_arr->as_string());
                if (i < arr.size() - 1) {
                    res->val_str.append(delim);
                }
            }
            return res;
        }},
        {"string", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            if (args.ctx.is_get_stats) {
                // mark as used (recursively) for stats
                auto val_input = args.get_pos(0);
                value_t::stats_t::mark_used(val_input, true);
            }
            return mk_val<value_string>(args.get_pos(0)->as_string());
        }},
        {"tojson", tojson},
        {"map", [](const func_args & args) -> value {
            args.ensure_count(2);
            value val = args.get_pos(0);
            if (!is_val<value_array>(val)) {
                throw raised_exception("map: first argument must be an array");
            }
            if (!is_val<value_kwarg>(args.get_args().at(1))) {
                value filter = args.get_pos(1);
                if (!is_val<value_string>(filter)) {
                    throw raised_exception("map: filter name must be a string");
                }
                auto out = mk_val<value_array>();
                func_args filter_args(args.ctx);
                const auto & all_args = args.get_args();
                for (size_t i = 2; i < all_args.size(); ++i) {
                    filter_args.push_back(all_args[i]);
                }
                const std::string filter_id = filter->as_string().str();
                render_budget::bytes(val->as_array().size(), sizeof(value));
                auto arr = val->as_array();
                for (const auto & item : arr) {
                    out->push_back(apply_filter_by_name(args.ctx, filter_id, item, filter_args));
                }
                return is_val<value_tuple>(val) ? mk_val<value_tuple>(out->as_array()) : out;
            }
            value attribute = args.get_kwarg_or_pos("attribute", 1);
            value default_val = args.get_kwarg("default", mk_val<value_undefined>());
            auto out = mk_val<value_array>();
            const auto & arr = val->as_array();
            for (const auto & item : arr) {
                value attr_val = get_attribute(item, attribute, default_val);
                out->push_back(attr_val);
            }
            return is_val<value_tuple>(val) ? mk_val<value_tuple>(out->as_array()) : out;
        }},
        {"append", [](const func_args & args) -> value {
            args.ensure_count(2);
            if (!is_val<value_array>(args.get_pos(0))) {
                throw raised_exception("append: first argument must be an array");
            }
            const value_array_t * arr = cast_val<value_array>(args.get_pos(0));
            // need to use const_cast here to modify the array
            value_array_t * arr_editable = const_cast<value_array_t *>(arr);
            check_assignment(args.get_pos(0), args.get_pos(1));
            arr_editable->push_back(args.get_pos(1));
            return args.get_pos(0);
        }},
        {"pop", [](const func_args & args) -> value {
            args.ensure_count(1, 2);
            args.ensure_vals<value_array, value_int>(true, false);
            int64_t index = args.count() == 2 ? args.get_pos(1)->as_int() : -1;
            const value_array_t * arr = cast_val<value_array>(args.get_pos(0));
            // need to use const_cast here to modify the array
            value_array_t * arr_editable = const_cast<value_array_t *>(arr);
            return arr_editable->pop_at(index);
        }},
        {"sort", [](const func_args & args) -> value {
            args.ensure_count(1, 4);
            if (!is_val<value_array>(args.get_pos(0))) {
                throw raised_exception("sort: first argument must be an array");
            }
            value val         = args.get_pos(0);
            value val_reverse = args.get_kwarg_or_pos("reverse",        1);
            value val_case    = args.get_kwarg_or_pos("case_sensitive", 2);
            value attribute   = args.get_kwarg_or_pos("attribute",      3);
            // FIXME: sorting is currently always case sensitive
            //const bool case_sensitive = val_case->as_bool(); // undefined == false
            const bool reverse = val_reverse->as_bool(); // undefined == false
            value undef = mk_val<value_undefined>();
            render_budget::bytes(val->as_array().size(), sizeof(value));
            value_list arr = val->as_array(); // copy
            render_budget::bytes(arr.size(), sizeof(value));
            if (arr.size() > 1) {
                value_list scratch(arr.size());
                auto cmp = [&](const value & a, const value & b) {
                    render_budget::work();
                    value val_a = a;
                    value val_b = b;
                    if (!attribute->is_undefined()) {
                        val_a = get_attribute(a, attribute, undef);
                        val_b = get_attribute(b, attribute, undef);
                    }
                    return value_compare(val_a, val_b, reverse ? value_compare_op::gt : value_compare_op::lt);
                };
                for (size_t width = 1; width < arr.size(); width *= 2) {
                    for (size_t left = 0; left < arr.size(); left += 2 * width) {
                        const size_t mid = std::min(left + width, arr.size());
                        const size_t right = std::min(left + 2 * width, arr.size());
                        size_t i = left, j = mid, k = left;
                        while (i < mid && j < right) {
                            if (cmp(arr[j], arr[i])) {
                                scratch[k++] = std::move(arr[j++]);
                            } else {
                                scratch[k++] = std::move(arr[i++]);
                            }
                        }
                        while (i < mid) scratch[k++] = std::move(arr[i++]);
                        while (j < right) scratch[k++] = std::move(arr[j++]);
                    }
                    arr.swap(scratch);
                }
            }
            return is_val<value_tuple>(val) ? mk_val<value_tuple>(std::move(arr)) : mk_val<value_array>(std::move(arr));
        }},
        {"reverse", [](const func_args & args) -> value {
            args.ensure_vals<value_array>();
            value val = args.get_pos(0);
            render_budget::bytes(val->as_array().size(), sizeof(value));
            value_list arr = val->as_array(); // copy
            std::reverse(arr.begin(), arr.end());
            return is_val<value_tuple>(val) ? mk_val<value_tuple>(std::move(arr)) : mk_val<value_array>(std::move(arr));
        }},
        {"min", [](const func_args & args) -> value {
            args.ensure_count(1, 4);
            args.ensure_vals<value_array>();
            value val_case    = args.get_kwarg_or_pos("case_sensitive", 1);
            value attribute   = args.get_kwarg_or_pos("attribute",      2);
            // FIXME: min is currently always case sensitive
            (void) val_case;
            value undef = mk_val<value_undefined>();
            const auto & arr = args.get_pos(0)->as_array();
            if (arr.empty()) {
                return undef;
            }
            value result = arr[0];
            for (const auto & item : arr) {
                value val_arr = item;
                value val_cmp = result;
                if (!attribute->is_undefined()) {
                    val_arr = get_attribute(val_arr, attribute, undef);
                    val_cmp = get_attribute(val_cmp, attribute, undef);
                }
                if (value_compare(val_arr, val_cmp, value_compare_op::lt)) {
                    result = item;
                }
            }
            return result;
        }},
        {"max", [](const func_args & args) -> value {
            args.ensure_count(1, 4);
            args.ensure_vals<value_array>();
            value val_case    = args.get_kwarg_or_pos("case_sensitive", 1);
            value attribute   = args.get_kwarg_or_pos("attribute",      2);
            // FIXME: max is currently always case sensitive
            (void) val_case;
            value undef = mk_val<value_undefined>();
            const auto & arr = args.get_pos(0)->as_array();
            if (arr.empty()) {
                return undef;
            }
            value result = arr[0];
            for (const auto & item : arr) {
                value val_arr = item;
                value val_cmp = result;
                if (!attribute->is_undefined()) {
                    val_arr = get_attribute(val_arr, attribute, undef);
                    val_cmp = get_attribute(val_cmp, attribute, undef);
                }
                if (value_compare(val_arr, val_cmp, value_compare_op::gt)) {
                    result = item;
                }
            }
            return result;
        }},
        {"unique", [](const func_args & args) -> value {
            args.ensure_count(1, 3);
            args.ensure_vals<value_array>();
            value val       = args.get_pos(0);
            value val_case  = args.get_kwarg_or_pos("case_sensitive", 1);
            value attribute = args.get_kwarg_or_pos("attribute",      2);
            // FIXME: unique is currently always case sensitive
            //const bool case_sensitive = val_case->as_bool(); // undefined == false
            value undef = mk_val<value_undefined>();
            value_list result;
            value_list seen;
            for (const auto & item : val->as_array()) {
                value key = item;
                if (!attribute->is_undefined()) {
                    key = get_attribute(item, attribute, undef);
                }
                bool dup = false;
                for (const auto & s : seen) {
                    if (value_compare(s, key, value_compare_op::eq)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    seen.push_back(key);
                    result.push_back(item);
                }
            }
            return mk_val<value_array>(std::move(result));
        }},
    };
    return builtins;
}

[[noreturn]] static value object_join_not_implemented(const func_args &) {
    throw not_implemented_exception("object join not implemented");
}

const func_builtins & value_object_t::get_builtins() const {
    if (!has_builtins) {
        static const func_builtins no_builtins = {};
        return no_builtins;
    }

    static const func_builtins builtins = {
        // {"default", default_value}, // cause issue with gpt-oss
        {"get", [](const func_args & args) -> value {
            args.ensure_count(2, 3);
            if (!is_val<value_object>(args.get_pos(0))) {
                throw raised_exception("get: first argument must be an object");
            }
            if (!is_val<value_string>(args.get_pos(1))) {
                throw raised_exception("get: second argument must be a string (key)");
            }
            value default_val = mk_val<value_none>();
            if (args.count() == 3) {
                default_val = args.get_pos(2);
            }
            const value obj = args.get_pos(0);
            const value key = args.get_pos(1);
            return obj->at(key, default_val);
        }},
        {"keys", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            const auto & obj = args.get_pos(0)->as_ordered_object();
            auto result = mk_val<value_array>();
            for (const auto & pair : obj) {
                result->push_back(pair.first);
            }
            return result;
        }},
        {"list", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            const auto & obj = args.get_pos(0)->as_ordered_object();
            auto result = mk_val<value_array>();
            for (const auto & pair : obj) {
                result->push_back(pair.first);
            }
            return result;
        }},
        {"values", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            const auto & obj = args.get_pos(0)->as_ordered_object();
            auto result = mk_val<value_array>();
            for (const auto & pair : obj) {
                result->push_back(pair.second);
            }
            return result;
        }},
        {"items", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            const auto & obj = args.get_pos(0)->as_ordered_object();
            auto result = mk_val<value_array>();
            for (const auto & pair : obj) {
                auto item = mk_val<value_tuple>(pair);
                result->push_back(std::move(item));
            }
            return result;
        }},
        {"tojson", tojson},
        {"string", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            if (args.ctx.is_get_stats) {
                // mark as used (recursively) for stats
                auto val_input = args.get_pos(0);
                value_t::stats_t::mark_used(val_input, true);
            }
            return mk_val<value_string>(args.get_pos(0)->as_string());
        }},
        {"length", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            const auto & obj = args.get_pos(0)->as_ordered_object();
            return mk_val<value_int>(static_cast<int64_t>(obj.size()));
        }},
        {"tojson", [](const func_args & args) -> value {
            args.ensure_vals<value_object>();
            // use global to_json
            return global_builtins().at("tojson")(args);
        }},
        {"dictsort", [](const func_args & args) -> value {
            value val_input   = args.get_pos(0);
            value val_case    = args.get_kwarg_or_pos("case_sensitive", 1);
            value val_by      = args.get_kwarg_or_pos("by",             2);
            value val_reverse = args.get_kwarg_or_pos("reverse",        3);
            // FIXME: sorting is currently always case sensitive
            //const bool case_sensitive = val_case->as_bool(); // undefined == false
            const bool reverse = val_reverse->as_bool(); // undefined == false
            const bool by_value = is_val<value_string>(val_by) && val_by->as_string().str() == "value" ? true : false;
            return mk_val<value_object>(val_input, by_value, reverse ? value_compare_op::gt : value_compare_op::lt);
        }},
        {"join", object_join_not_implemented},
    };
    return builtins;
}

const func_builtins & value_none_t::get_builtins() const {
    static const func_handler tostring = [](const func_args &) -> value {
        return mk_val<value_string>("None");
    };
    static const func_builtins builtins = {
        {"default", default_value},
        {"tojson", tojson},
        {"string", tostring},
        {"safe", tostring},
        {"items", empty_value_fn<value_array>},
        {"map", empty_value_fn<value_array>},
        {"reject", empty_value_fn<value_array>},
        {"rejectattr", empty_value_fn<value_array>},
        {"select", empty_value_fn<value_array>},
        {"selectattr", empty_value_fn<value_array>},
        {"unique", empty_value_fn<value_array>},
    };
    return builtins;
}


const func_builtins & value_undefined_t::get_builtins() const {
    static const func_builtins builtins = {
        {"default", default_value},
        {"capitalize", empty_value_no_args_fn<value_string>},
        {"first", empty_value_fn<value_undefined>},
        {"items", empty_value_fn<value_array>},
        {"join", [](const func_args & args) -> value {
            args.ensure_kwargs({"d", "attribute"});
            args.ensure_count(1, 3);
            return empty_value_fn<value_string>(args);
        }},
        {"last", empty_value_fn<value_undefined>},
        {"length", empty_value_fn<value_int>},
        {"list", empty_value_fn<value_array>},
        {"lower", empty_value_no_args_fn<value_string>},
        {"map", empty_value_fn<value_array>},
        {"max", empty_value_fn<value_undefined>},
        {"min", empty_value_fn<value_undefined>},
        {"reject", empty_value_fn<value_array>},
        {"rejectattr", empty_value_fn<value_array>},
        {"replace", empty_value_fn<value_string>},
        {"reverse", empty_value_fn<value_array>},
        {"safe", empty_value_fn<value_string>},
        {"select", empty_value_fn<value_array>},
        {"selectattr", empty_value_fn<value_array>},
        {"sort", empty_value_fn<value_array>},
        {"string", empty_value_fn<value_string>},
        {"strip", [](const func_args & args) -> value {
            args.ensure_kwargs({"chars"});
            args.ensure_count(1, 2);
            return empty_value_fn<value_string>(args);
        }},
        {"sum", empty_value_fn<value_int>},
        {"title", empty_value_no_args_fn<value_string>},
        {"truncate", empty_value_fn<value_string>},
        {"unique", empty_value_fn<value_array>},
        {"upper", empty_value_no_args_fn<value_string>},
        {"wordcount", empty_value_fn<value_int>},
    };
    return builtins;
}

const func_builtins & value_func_t::get_builtins() const {
    // no attributes, so func.foo and func['foo'] are undefined
    static const func_builtins no_builtins = {};
    return no_builtins;
}


//////////////////////////////////


// Jinja can mutate existing namespaces and lists. A stored reference must not
// close a strong ownership cycle, including through a bound method.
void check_assignment(const value & destination, const value & source) {
    // Shared subtrees can occur many times in a nested list. Visit each
    // container once, even when the caller has not set a work budget.
    using ptr = const value_t *;
    std::unordered_set<ptr, std::hash<ptr>, std::equal_to<ptr>, render_allocator<ptr>> seen;
    auto visit = [&](auto & self, const value & item) -> void {
        recursion_scope depth;
        render_budget::work();
        if (destination == item) throw std::invalid_argument("recursive container assignment");
        if (is_val<value_array>(item)) {
            if (!seen.insert(item.get()).second) return;
            for (const auto & child : item->as_array()) self(self, child);
        } else if (is_val<value_object>(item)) {
            if (!seen.insert(item.get()).second) return;
            for (const auto & kv : item->as_ordered_object()) {
                self(self, kv.first);
                self(self, kv.second);
            }
        } else if (const auto * fn = cast_val<value_func>(item)) {
            if (fn->arg0) self(self, fn->arg0);
        } else if (const auto * kw = cast_val<value_kwarg>(item)) {
            self(self, kw->val);
        }
    };
    visit(visit, source);
}

// compare operator for value_t
bool value_compare(const value & a, const value & b, value_compare_op op) {
    render_budget::work();
    auto cmp = [&]() {
        // compare numeric types
        if ((is_val<value_int>(a) || is_val<value_float>(a)) &&
            (is_val<value_int>(b) || is_val<value_float>(b))){
            try {
                if (op == value_compare_op::eq) {
                    return a->as_float() == b->as_float();
                } else if (op == value_compare_op::ge) {
                    return a->as_float() >= b->as_float();
                } else if (op == value_compare_op::gt) {
                    return a->as_float() > b->as_float();
                } else if (op == value_compare_op::lt) {
                    return a->as_float() < b->as_float();
                } else if (op == value_compare_op::ne) {
                    return a->as_float() != b->as_float();
                } else {
                    throw std::runtime_error("Unsupported comparison operator for numeric types");
                }
            } catch (const budget_exceeded &) { throw; } catch (const std::bad_alloc &) { throw; } catch (...) {}
        }
        // compare string and number
        // TODO: not sure if this is the right behavior
        if ((is_val<value_string>(b) && (is_val<value_int>(a) || is_val<value_float>(a))) ||
            (is_val<value_string>(a) && (is_val<value_int>(b) || is_val<value_float>(b))) ||
            (is_val<value_string>(a) && is_val<value_string>(b))) {
            try {
                if (op == value_compare_op::eq) {
                    return a->as_string().str() == b->as_string().str();
                } else if (op == value_compare_op::ge) {
                    return a->as_string().str() >= b->as_string().str();
                } else if (op == value_compare_op::gt) {
                    return a->as_string().str() > b->as_string().str();
                } else if (op == value_compare_op::lt) {
                    return a->as_string().str() < b->as_string().str();
                } else if (op == value_compare_op::ne) {
                    return a->as_string().str() != b->as_string().str();
                } else {
                    throw std::runtime_error("Unsupported comparison operator for string/number types");
                }
            } catch (const budget_exceeded &) { throw; } catch (const std::bad_alloc &) { throw; } catch (...) {}
        }
        // compare boolean simple
        if (is_val<value_bool>(a) && is_val<value_bool>(b)) {
            if (op == value_compare_op::eq) {
                return a->as_bool() == b->as_bool();
            } else if (op == value_compare_op::ne) {
                return a->as_bool() != b->as_bool();
            } else {
                throw std::runtime_error("Unsupported comparison operator for bool type");
            }
        }
        // any other pair: equality follows the == and != operators, ordering is not defined
        if (op == value_compare_op::eq) {
            return *a == *b;
        }
        if (op == value_compare_op::ne) {
            return !(*a == *b);
        }
        return false;
    };
    auto result = cmp();
    JJ_DEBUG("Comparing types: %s and %s result=%d", a->type().c_str(), b->type().c_str(), result);
    return result;
}

static void value_mark_input_impl(const value & val, uint32_t mark, int depth) {
    render_budget::work();
    if (is_val<value_string>(val)) {
        std::static_pointer_cast<value_string_t>(val)->mark_input(mark);
        return;
    }
    if ((is_val<value_array>(val) || is_val<value_object>(val)) && depth >= JINJA_RECURSIVE_LIMIT) {
        throw budget_exceeded();
    }
    if (is_val<value_array>(val)) {
        for (const auto & item : val->as_array()) {
            value_mark_input_impl(item, mark, depth + 1);
        }
    } else if (is_val<value_object>(val)) {
        for (const auto & kv : val->as_ordered_object()) {
            value_mark_input_impl(kv.first, mark, depth + 1);
            value_mark_input_impl(kv.second, mark, depth + 1);
        }
    }
}

void value_mark_input(const value & val, uint32_t mark) {
    value_mark_input_impl(val, mark, 0);
}

// a float as Python's repr() and str() write it: the shortest digits that read back as the same value
static std::string float_repr(double val) {
    if (!std::isfinite(val)) {
        return std::isnan(val) ? "nan" : val < 0 ? "-inf" : "inf";
    }
    const double mag = std::fabs(val);

    // at a power of 2 the gap to the value below is half the gap above, the nearest digits can miss while the next ones up read back
    int exp2 = 0;
    const bool is_pow2 = std::frexp(mag, &exp2) == 0.5;

    // a normal double has at most one decimal of up to DBL_DIG digits that reads back as it, the search can start at DBL_DIG digits
    // 17 digits always read back
    std::string digits;
    int exp10 = 0;
    for (int prec = mag < DBL_MIN ? 0 : DBL_DIG - 1; digits.empty(); prec++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%.*e", prec, mag);
        const char * e = std::strchr(buf, 'e');
        // only the digits, the decimal point depends on the locale
        std::string d(buf, e - buf);
        d.erase(std::remove_if(d.begin(), d.end(), [](char c) { return c < '0' || c > '9'; }), d.end());
        exp10 = std::atoi(e + 1);
        const auto reads_back = [&](const std::string & cand) {
            return std::strtod((cand + "e" + std::to_string(exp10 - prec)).c_str(), nullptr) == mag;
        };
        if (prec == 16 || reads_back(d)) {
            digits = d;
        } else if (is_pow2 && d.back() != '9') {
            // a last digit 9 is not bumped (it would carry): no power of 2, from 2^-1074 to 2^1023, needs it
            d.back()++;
            if (reads_back(d)) {
                digits = d;
            }
        }
    }
    while (digits.size() > 1 && digits.back() == '0') {
        digits.pop_back();
    }

    // fixed notation for 1e-4 <= |val| < 1e16, else d.ddde+XX
    const int n     = static_cast<int>(digits.size());
    const int point = exp10 + 1; // number of digits before the decimal point
    std::string out = std::signbit(val) ? "-" : "";
    if (point > -4 && point <= 16) {
        if (point <= 0) {
            out += "0." + std::string(-point, '0') + digits;
        } else if (point >= n) {
            out += digits + std::string(point - n, '0') + ".0";
        } else {
            out += digits.substr(0, point) + "." + digits.substr(point);
        }
    } else {
        char buf[16];
        snprintf(buf, sizeof(buf), "e%c%02d", exp10 < 0 ? '-' : '+', std::abs(exp10));
        out += digits.substr(0, 1) + (n > 1 ? "." + digits.substr(1) : "") + buf;
    }
    return out;
}

// a float as json.dumps writes it: nan and inf as NaN and Infinity, which are not valid JSON
static std::string float_json(double val) {
    if (std::isnan(val)) {
        return "NaN";
    }
    if (std::isinf(val)) {
        return val < 0 ? "-Infinity" : "Infinity";
    }
    return float_repr(val);
}

static void write_json_escaped(std::ostream & oss, std::string_view text) {
    for (char c : text) {
        switch (c) {
            case '"': oss << "\\\""; break;
            case '\\': oss << "\\\\"; break;
            case '\b': oss << "\\b"; break;
            case '\f': oss << "\\f"; break;
            case '\n': oss << "\\n"; break;
            case '\r': oss << "\\r"; break;
            case '\t': oss << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[7];
                    snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                    oss << buf;
                } else {
                    oss << c;
                }
        }
    }
}

// recursively convert value to JSON string
static void value_to_json_internal(std::ostream & oss, const value & val, int curr_lvl, int indent, const std::string_view item_sep, const std::string_view key_sep, bool sort_keys) {
    render_budget::work();
    auto indent_str = [indent, curr_lvl](int extra = 0) -> render_string {
        if (indent <= 0) return {};
        const auto rows = static_cast<size_t>(curr_lvl + extra), columns = static_cast<size_t>(indent);
        render_budget::bytes(rows, columns);
        return render_string(rows * columns, ' ');
    };
    auto newline = [indent]() -> const char * {
        return (indent >= 0) ? "\n" : "";
    };

    if (is_val<value_none>(val) || val->is_undefined()) {
        oss << "null";
    } else if (is_val<value_bool>(val)) {
        oss << (val->as_bool() ? "true" : "false");
    } else if (is_val<value_int>(val)) {
        const auto & int_val = *cast_val<value_int>(val);
        char buf[32];
        const int n = int_val.wide
            ? snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(int_val.wide))
            : snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(int_val.val_int));
        oss.write(buf, n > 0 ? n : 0);
    } else if (is_val<value_float>(val)) {
        oss << float_json(val->as_float());
    } else if (is_val<value_string>(val)) {
        oss << "\"";
        for (const auto & part : cast_val<value_string>(val)->val_str.parts) {
            write_json_escaped(oss, part.val);
        }
        oss << "\"";
    } else if ((is_val<value_array>(val) || is_val<value_object>(val)) && curr_lvl >= JINJA_RECURSIVE_LIMIT) {
        throw budget_exceeded();
    } else if (is_val<value_array>(val)) {
        const auto & arr = val->as_array();
        oss << "[";
        if (!arr.empty()) {
            oss << newline();
            for (size_t i = 0; i < arr.size(); ++i) {
                const auto pad = indent_str(1);
                oss.write(pad.data(), static_cast<std::streamsize>(pad.size()));
                value_to_json_internal(oss, arr[i], curr_lvl + 1, indent, item_sep, key_sep, sort_keys);
                if (i < arr.size() - 1) {
                    oss << item_sep;
                }
                oss << newline();
            }
            const auto pad = indent_str();
            oss.write(pad.data(), static_cast<std::streamsize>(pad.size()));
        }
        oss << "]";
    } else if (is_val<value_object>(val)) {
        const auto & obj = val->as_ordered_object(); // IMPORTANT: need to keep exact order
        std::vector<std::pair<render_string, value>, render_allocator<std::pair<render_string, value>>> items;
        render_budget::bytes(obj.size(), sizeof(decltype(items)::value_type) * 2);
        items.reserve(obj.size());
        for (const auto & pair : obj) {
            render_string key_text;
            if (is_val<value_float>(pair.first)) {
                const auto f = float_json(pair.first->as_float());
                key_text.assign(f.data(), f.size());
            } else if (is_val<value_string>(pair.first)) {
                const auto & s = cast_val<value_string>(pair.first)->val_str;
                key_text.reserve(s.length());
                for (const auto & part : s.parts) {
                    key_text.append(part.val.data(), part.val.size());
                }
            } else {
                const auto s = pair.first->as_string().str();
                key_text.assign(s.data(), s.size());
            }
            items.emplace_back(std::move(key_text), pair.second);
        }
        if (sort_keys) {
            // same order as python json.dumps(sort_keys=True): utf-8 byte order is code point order
            std::stable_sort(items.begin(), items.end(), [](const auto & a, const auto & b) { render_budget::work(); return a.first < b.first; });
        }
        oss << "{";
        if (!items.empty()) {
            oss << newline();
            size_t i = 0;
            for (const auto & [key, item] : items) {
                const auto pad = indent_str(1);
                oss.write(pad.data(), static_cast<std::streamsize>(pad.size()));
                oss << "\"";
                write_json_escaped(oss, key);
                oss << "\"";
                oss << key_sep;
                value_to_json_internal(oss, item, curr_lvl + 1, indent, item_sep, key_sep, sort_keys);
                if (i < items.size() - 1) {
                    oss << item_sep;
                }
                oss << newline();
                ++i;
            }
            const auto pad = indent_str();
            oss.write(pad.data(), static_cast<std::streamsize>(pad.size()));
        }
        oss << "}";
    } else {
        oss << "null";
    }
}

static render_string value_to_json_render(const value & val, int indent, std::string_view item_sep, std::string_view key_sep, bool sort_keys) {
    budget_stream oss;
    value_to_json_internal(oss, val, 0, indent, item_sep, key_sep, sort_keys);
    return oss.take();
}

std::string value_to_json(const value & val, int indent, const std::string_view item_sep, const std::string_view key_sep, bool sort_keys) {
    const render_string out = value_to_json_render(val, indent, item_sep, key_sep, sort_keys);
    JJ_DEBUG("value_to_json: result=%s", out.c_str());
    return std::string(out.data(), out.size());
}

std::string value_to_string_repr(const value & val) {
    recursion_scope depth;
    render_budget::work();
    if (is_val<value_string>(val)) {
        const std::string val_str = val->as_string().str();

        if (val_str.find('\'') != std::string::npos) {
            return value_to_json(val);
        } else {
            return "'" + val_str + "'";
        }
    } else {
        return val->as_repr();
    }
}

// stats utility
void value_t::stats_t::mark_used(const value & val, bool deep, int depth) {
    val->stats.used = true;
    if (deep && (is_val<value_array>(val) || is_val<value_object>(val)) && depth >= JINJA_RECURSIVE_LIMIT) {
        throw budget_exceeded();
    }
    if (deep) {
        if (is_val<value_array>(val)) {
            for (auto & item : val->as_array()) {
                mark_used(item, deep, depth + 1);
            }
        } else if (is_val<value_object>(val)) {
            for (auto & pair : val->as_ordered_object()) {
                mark_used(pair.first, deep, depth + 1);
                mark_used(pair.second, deep, depth + 1);
            }
        }
    }
}

} // namespace jinja

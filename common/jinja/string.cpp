#include "jinja/string.h"
#include "jinja/value.h"
#include "unicode.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace jinja {

//
// string_part
//

bool string_part::is_uppercase() const {
    for (char c : val) {
        if (std::islower(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool string_part::is_lowercase() const {
    for (char c : val) {
        if (std::isupper(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

//
// string
//

void string::mark_input(uint32_t mark) {
    for (auto & part : parts) {
        part.mark = mark_normalize(mark);
    }
}

std::string string::str() const {
    std::string result;
    const size_t size = length();
    render_budget::bytes(size);
    result.reserve(size);
    for (const auto & part : parts) {
        result.append(part.val.data(), part.val.size());
    }
    return result;
}

bool string::empty() const {
    for (const auto & part : parts) {
        if (!part.val.empty()) {
            return false;
        }
    }
    return true;
}

std::optional<char> string::byte_at(size_t index) const {
    for (const auto & part : parts) {
        if (index < part.val.size()) {
            return part.val[index];
        }
        index -= part.val.size();
    }
    return {};
}

bool string::equals(const string & other) const {
    size_t part = 0, offset = 0;
    for (const auto & left : parts) {
        std::string_view text(left.val);
        while (!text.empty()) {
            while (part < other.parts.size() && offset == other.parts[part].val.size()) {
                ++part;
                offset = 0;
            }
            if (part == other.parts.size()) {
                return false;
            }
            const auto & right = other.parts[part].val;
            const auto count = std::min(text.size(), right.size() - offset);
            render_budget::work(1 + count / 64);
            if (text.substr(0, count) != std::string_view(right).substr(offset, count)) {
                return false;
            }
            text.remove_prefix(count);
            offset += count;
        }
    }
    while (part < other.parts.size() && offset == other.parts[part].val.size()) {
        ++part;
        offset = 0;
    }
    return part == other.parts.size();
}

bool string::equals(std::string_view other) const {
    if (parts.size() == 1) {
        render_budget::work(1 + other.size() / 64);
        return std::string_view(parts[0].val) == other;
    }
    size_t offset = 0;
    for (const auto & p : parts) {
        const std::string_view text(p.val);
        render_budget::work(1 + text.size() / 64);
        if (text.size() > other.size() - offset) {
            return false;
        }
        if (text != other.substr(offset, text.size())) {
            return false;
        }
        offset += text.size();
    }
    return offset == other.size();
}

bool string::starts_with(const string & prefix) const {
    size_t part = 0, offset = 0;
    for (const auto & p : prefix.parts) {
        std::string_view need(p.val);
        while (!need.empty()) {
            while (part < parts.size() && offset == parts[part].val.size()) {
                ++part;
                offset = 0;
            }
            if (part == parts.size()) {
                return false;
            }
            const auto & have = parts[part].val;
            const auto count = std::min(need.size(), have.size() - offset);
            render_budget::work(1 + count / 64);
            if (need.substr(0, count) != std::string_view(have).substr(offset, count)) {
                return false;
            }
            need.remove_prefix(count);
            offset += count;
        }
    }
    return true;
}

bool string::ends_with(const string & suffix) const {
    const size_t self_len = length();
    const size_t suf_len = suffix.length();
    if (suf_len > self_len) {
        return false;
    }
    if (suf_len == 0) {
        return true;
    }
    size_t skip = self_len - suf_len;
    size_t part = 0, offset = 0;
    while (part < parts.size() && skip >= parts[part].val.size()) {
        skip -= parts[part].val.size();
        ++part;
    }
    offset = skip;
    for (const auto & s : suffix.parts) {
        std::string_view need(s.val);
        while (!need.empty()) {
            while (part < parts.size() && offset == parts[part].val.size()) {
                ++part;
                offset = 0;
            }
            if (part == parts.size()) {
                return false;
            }
            const auto & have = parts[part].val;
            const auto count = std::min(need.size(), have.size() - offset);
            render_budget::work(1 + count / 64);
            if (need.substr(0, count) != std::string_view(have).substr(offset, count)) {
                return false;
            }
            need.remove_prefix(count);
            offset += count;
        }
    }
    return true;
}

size_t string::length() const {
    size_t len = 0;
    for (const auto & part : parts) {
        len += part.val.length();
    }
    return len;
}

void string::each_character(bool reverse, const std::function<void(uint32_t, std::string_view)> & fn) const {
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto & part = parts[reverse ? parts.size() - 1 - i : i];
        const std::string_view text(part.val);
        render_budget::work(1 + text.size() / 16);
        if (reverse) {
            for (size_t end = text.size(); end;) {
                size_t begin = end - 1;
                while (begin && (static_cast<unsigned char>(text[begin]) & 0xc0) == 0x80) --begin;
                fn(part.mark, text.substr(begin, end - begin));
                end = begin;
            }
        } else {
            for (size_t at = 0; at < text.size();) {
                const auto cp = common_parse_utf8_codepoint(text, at);
                const size_t bytes = cp.status == utf8_parse_result::SUCCESS ? cp.bytes_consumed : 1;
                fn(part.mark, text.substr(at, bytes));
                at += bytes;
            }
        }
    }
}

size_t string::characters() const {
    size_t n = 0;
    each_character(false, [&](uint32_t, std::string_view) { ++n; });
    return n;
}

string string::slice(int64_t start, int64_t stop, int64_t step) const {
    const auto n = static_cast<int64_t>(characters());
    const auto bounds = slice_bounds(n, start, stop, step);
    string result;
    const bool reverse = step < 0;
    int64_t i = reverse ? n - 1 : 0, next = bounds.first;
    each_character(reverse, [&](uint32_t mark, std::string_view cp) {
        if (i == next && (reverse ? next > bounds.second : next < bounds.second)) {
            if (result.parts.empty() || result.parts.back().mark != mark) {
                render_budget::bytes(sizeof(string_part));
                result.parts.push_back({mark, {}});
            }
            render_budget::bytes(cp.size());
            result.parts.back().val.append(cp);
            const bool last = reverse ? step <= bounds.second - next : step >= bounds.second - next;
            next = last ? bounds.second : next + step;
        }
        i += reverse ? -1 : 1;
    });
    return result;
}

void string::hash_update(hasher & hash) const {
    for (const auto & part : parts) {
        render_budget::work(1 + part.val.size() / 64);
        hash.update(part.val.data(), part.val.length());
    }
}

string string::byte_range(size_t begin, size_t end) const {
    string result;
    size_t at = 0;
    for (const auto & part : parts) {
        render_budget::work();
        if (at >= end) break;
        const size_t stop = at + part.val.size();
        if (stop > begin) {
            const size_t from = std::max(at, begin), to = std::min(stop, end);
            if (from < to) {
                render_budget::bytes(sizeof(string_part));
                render_budget::bytes(to - from);
                result.parts.push_back({part.mark, part.val.substr(from - at, to - from)});
            }
        }
        at = stop;
    }
    return result;
}

uint32_t string::common_mark() const {
    uint32_t mark = parts.empty() ? 0 : UINT32_MAX;
    for (const auto & part : parts) mark &= part.mark;
    return mark;
}

uint32_t string::combined_mark() const {
    uint32_t mark = 0;
    for (const auto & part : parts) mark |= part.mark;
    return mark;
}

bool string::is_uppercase() const {
    for (const auto & part : parts) {
        if (!part.is_uppercase()) {
            return false;
        }
    }
    return true;
}

bool string::is_lowercase() const {
    for (const auto & part : parts) {
        if (!part.is_lowercase()) {
            return false;
        }
    }
    return true;
}

void string::mark_input_based_on(const string & other) {
    const uint32_t mark = other.combined_mark();
    for (auto & part : parts) {
        part.mark |= mark;
    }
}

string & string::append(const string & other) {
    if (this == &other) return append(string(other));
    render_budget::work(other.parts.size());
    render_budget::bytes(other.parts.size(), sizeof(string_part));
    for (const auto & part : other.parts) {
        if (part.val.empty() && part.mark == 0) {
            continue;
        }
        render_budget::bytes(part.val.size());
        if (!parts.empty() && parts.back().mark == part.mark &&
            part.val.size() <= 512 && parts.back().val.size() <= 512 - part.val.size()) {
            parts.back().val.append(part.val);
        } else {
            parts.push_back(part);
        }
    }
    return *this;
}

string & string::append(string && other) {
    if (this == &other) return append(string(other));
    render_budget::work(other.parts.size());
    render_budget::bytes(other.parts.size(), sizeof(string_part));
    if (parts.empty()) {
        parts = std::move(other.parts);
        return *this;
    }
    for (auto & part : other.parts) {
        if (part.val.empty() && part.mark == 0) {
            continue;
        }
        if (!parts.empty() && parts.back().mark == part.mark &&
            part.val.size() <= 512 && parts.back().val.size() <= 512 - part.val.size()) {
            render_budget::bytes(part.val.size());
            parts.back().val.append(part.val);
        } else {
            parts.push_back(std::move(part));
        }
    }
    other.parts.clear();
    return *this;
}

// in-place transformation

template<class Fn>
static string apply_transform(string & self, Fn fn) {
    for (auto & part : self.parts) {
        fn(part.val);
    }
    return self;
}

string string::uppercase() {
    return apply_transform(*this, [](render_string & s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    });
}
string string::lowercase() {
    return apply_transform(*this, [](render_string & s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    });
}
string string::capitalize() {
    return apply_transform(*this, [](render_string & s) {
        if (s.empty()) return;
        s[0] = ::toupper(static_cast<unsigned char>(s[0]));
        std::transform(s.begin() + 1, s.end(), s.begin() + 1, [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    });
}
string string::titlecase() {
    return apply_transform(*this, [](render_string & s) {
        bool capitalize_next = true;
        for (char &c : s) {
            if (isspace(static_cast<unsigned char>(c))) {
                capitalize_next = true;
            } else if (capitalize_next) {
                c = ::toupper(static_cast<unsigned char>(c));
                capitalize_next = false;
            } else {
                c = ::tolower(static_cast<unsigned char>(c));
            }
        }
    });
}
// mirrors Python str.isspace() (CPython Py_UNICODE_ISSPACE)
static bool is_unicode_whitespace(uint32_t cp) {
    return (cp >= 0x0009 && cp <= 0x000D) ||
           (cp >= 0x001C && cp <= 0x0020) ||
           cp == 0x0085 ||
           cp == 0x00A0 ||
           cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) ||
           cp == 0x2028 ||
           cp == 0x2029 ||
           cp == 0x202F ||
           cp == 0x205F ||
           cp == 0x3000;
}

using codepoint_list = std::vector<uint32_t, render_allocator<uint32_t>>;

static codepoint_list decode_utf8_cpts(std::string_view s) {
    codepoint_list cpts;
    size_t pos = 0;
    while (pos < s.size()) {
        auto parsed = common_parse_utf8_codepoint(s, pos);
        if (parsed.status == utf8_parse_result::SUCCESS) {
            render_budget::bytes(sizeof(uint32_t));
            cpts.push_back(parsed.codepoint);
            pos += parsed.bytes_consumed;
        } else {
            // skip invalid UTF-8 bytes so they never match non-strippable raw bytes in the input
            pos += 1;
        }
    }
    return cpts;
}

string string::strip(bool left, bool right, std::optional<const std::string_view> chars) const {
    if (parts.empty()) {
        return *this;
    }

    codepoint_list char_cpts;
    if (chars) {
        char_cpts = decode_utf8_cpts(*chars);
        std::sort(char_cpts.begin(), char_cpts.end());
    }

    auto match_cp = [&](uint32_t cp) -> bool {
        if (chars) {
            return std::binary_search(char_cpts.begin(), char_cpts.end(), cp);
        }
        return is_unicode_whitespace(cp);
    };

    render_string flattened;
    std::string_view full;
    if (parts.size() == 1) {
        full = std::string_view(parts[0].val);
    } else {
        flattened.reserve(length());
        for (const auto & part : parts) {
            render_budget::work();
            render_budget::bytes(part.val.size());
            flattened.append(part.val);
        }
        full = flattened;
    }
    size_t start = 0;
    size_t end = full.size();

    if (left) {
        while (start < end) {
            auto parsed = common_parse_utf8_codepoint(full, start);
            if (parsed.status != utf8_parse_result::SUCCESS || !match_cp(parsed.codepoint)) {
                break;
            }
            start += parsed.bytes_consumed;
        }
    }

    if (right) {
        size_t new_end = start;
        size_t pos = start;
        while (pos < end) {
            auto parsed = common_parse_utf8_codepoint(full, pos);
            if (parsed.status != utf8_parse_result::SUCCESS) {
                pos += 1;
                new_end = pos;
            } else {
                pos += parsed.bytes_consumed;
                if (!match_cp(parsed.codepoint)) {
                    new_end = pos;
                }
            }
        }
        end = new_end;
    }

    return byte_range(start, end);
}

} // namespace jinja

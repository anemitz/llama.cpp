#include "jinja/render.h"

#include <cstdio>

int main() {
    unsigned char bytes[4096];
    jinja::render_buffer buffer(bytes, sizeof(bytes));
    {
        jinja::render_budget scope(1, 1024, &buffer);
        jinja::render_budget::work();
        jinja::render_string text(128, 'x');
        const auto used = buffer.used();
        if (used < 128) return 1;
        {
            jinja::render_budget nested;
            text.reserve(256);
            if (buffer.used() <= used || jinja::render_budget::resource()) return 2;
        }
        try {
            jinja::render_budget::work();
            return 3;
        } catch (const jinja::budget_exceeded &) {}
        try {
            text.reserve(4096);
            return 4;
        } catch (const jinja::budget_exceeded &) {}
    }
    if (jinja::render_budget::resource()) return 5;
    buffer.reset();
    try {
        jinja::render_budget scope(SIZE_MAX, SIZE_MAX, &buffer);
        jinja::render_string text(8192, 'x');
        return 6;
    } catch (const std::bad_alloc &) {}
    return buffer.used() == 0 ? 0 : 7;
}

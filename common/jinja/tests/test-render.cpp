#include "jinja/parser.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

thread_local size_t * count_allocations = nullptr;

void require(bool ok, const char * message) {
    if (!ok) throw std::runtime_error(message);
}

template<class Error, class Fn>
void expect_failure(Fn fn) {
    try {
        fn();
    } catch (const Error &) {
        return;
    }
    throw std::runtime_error("missing expected failure");
}

using namespace jinja;

program compile(const std::string & source) {
    return parse_from_tokens(lexer().tokenize(source));
}

value_string evaluate(const program & prog, context & ctx) {
    runtime rt(ctx);
    return rt.gather_string_parts(rt.execute(prog));
}

void test_limits() {
    expect_failure<budget_exceeded>([] { lexer().tokenize("{{ x }}", 2); });
    auto normalized = parse_from_tokens(lexer().tokenize("a\r\nb\rc\r", 1));
    context ctx;
    require(evaluate(normalized, ctx)->val_str.equals("a\nb\nc"), "newline normalization");

    const auto time = compile("{{ strftime_now('%Y') }}");
    ctx.current_time = 1593561600; // July 2020 in every time zone.
    require(evaluate(time, ctx)->val_str.equals("2020"), "local time conversion");

    const auto array_scan = compile("{{ 1 in items }}");
    const auto string_scan = compile("{{ 'z' in text }}");
    ctx.set_val("items", mk_val<value_array>(std::vector<value>(2048, mk_val<value_int>(0))));
    ctx.set_val("text", mk_val<value_string>(std::string(65536, 'x')));
    for (const auto * scan : {&array_scan, &string_scan}) {
        require(evaluate(*scan, ctx)->val_str.equals("False"), "unexpected membership result");
        expect_failure<budget_exceeded>([&] {
            render_budget scope(200);
            evaluate(*scan, ctx);
        });
    }

    const auto many = compile("{{ range(10000) | length }}");
    const auto large = compile("{{ 'x' * 10000 }}");
    const auto ok = compile("{{ 2 + 3 }}");
    unsigned char bytes[65536];
    render_buffer buffer(bytes, sizeof(bytes));
    auto run = [&](const program & prog, size_t steps, size_t limit) {
        buffer.reset();
        render_budget scope(steps, limit, &buffer);
        context local;
        require(evaluate(prog, local)->val_str.equals("5"), "incorrect render after failure");
    };
    expect_failure<budget_exceeded>([&] { run(many, 100, SIZE_MAX); });
    run(ok, 100, sizeof(bytes));
    expect_failure<budget_exceeded>([&] { run(large, SIZE_MAX, 8192); });
    run(ok, 100, sizeof(bytes));
    expect_failure<std::bad_alloc>([&] { run(many, SIZE_MAX, SIZE_MAX); });
    require(!render_budget::resource(), "resource still in use after exception");
    run(ok, 100, sizeof(bytes));
}

void test_containers() {
    std::vector<std::pair<value, value>> entries;
    for (int i = 31; i >= 0; --i) {
        entries.emplace_back(mk_val<value_string>("k" + std::to_string(i)), mk_val<value_int>(i));
    }
    auto dict = mk_val<value_object>(entries);
    context ctx;
    ctx.set_val("obj", dict);
    const auto sorted = compile("{% set d = obj|dictsort %}{{ d.k0 }} {{ d.k31 }}");
    require(evaluate(sorted, ctx)->val_str.equals("0 31"), "indexed dictsort lookup");
    require(dict->as_ordered_object().front().second->as_int() == 31, "dictsort changed original");

    const auto missing = compile("{{ obj.0 is undefined }}");
    require(evaluate(missing, ctx)->val_str.equals("True"), "missing numeric property");

    const auto mutate = compile("{% set pair = [1,2] %}{% for a,b in [pair,pair] %}"
                                "{% set _ = pair.pop() %}{% endfor %}");
    try {
        evaluate(mutate, ctx);
        throw std::runtime_error("unpacked changed list");
    } catch (const std::exception & e) {
        require(std::string_view(e.what()).find("Too few items to unpack") != std::string_view::npos,
                "missing unpack error");
    }

    render_budget scope(1000);
    value tree = mk_val<value_array>();
    for (int i = 0; i < 40; ++i) {
        tree = mk_val<value_tuple>(std::vector<value>{tree, tree});
    }
    check_assignment(dict, tree);
}

struct tracking_resource : render_resource {
    size_t live = 0;
    size_t peak = 0;
    void * allocate(size_t bytes, size_t alignment) override {
        if (alignment > alignof(std::max_align_t)) throw std::bad_alloc();
        auto * p = ::operator new(bytes);
        live += bytes;
        peak = std::max(peak, live);
        return p;
    }
    void deallocate(void * p, size_t bytes, size_t) noexcept override {
        live -= bytes;
        ::operator delete(p);
    }
};

void test_call_storage() {
    const auto prog = compile("{% macro wrap() %}{{ caller() }}{% endmacro %}"
                              "{% for x in rows %}{% call wrap() %}{% endcall %}{% endfor %}");
    const auto replaced = compile("{% set ns = namespace(f=none) %}"
                                  "{% macro keep() %}{% set ns.f = caller %}{% endmacro %}"
                                  "{% for x in rows %}{% call keep() %}{% endcall %}{% endfor %}{{ ns.f() }}");
    auto peak = [&](const program & which, size_t n) {
        auto rows = mk_val<value_array>(std::vector<value>(n, mk_val<value_int>(1)));
        tracking_resource storage;
        {
            render_budget scope(SIZE_MAX, SIZE_MAX, &storage);
            context ctx;
            ctx.set_val("rows", rows);
            require(evaluate(which, ctx)->val_str.empty(), "unexpected call output");
        }
        require(storage.live == 0, "call leaked storage");
        return storage.peak;
    };
    // Only the loop's input vector should scale with the iteration count.
    for (const auto * which : {&prog, &replaced}) {
        const auto small = peak(*which, 4);
        require(peak(*which, 256) <= small * 2 + 256 * sizeof(value), "transient callers kept alive");
    }

    const auto kept = compile("{% set callbacks = [] %}"
                              "{% macro save() %}{% set _ = callbacks.append(caller) %}{% endmacro %}"
                              "{% for x in range(2048) %}{% call save() %}{{ x }}{% endcall %}{% endfor %}"
                              "{{ callbacks[0]() }} {{ callbacks[-1]() }}");
    render_budget limit(2048 * 900);
    context ctx;
    require(evaluate(kept, ctx)->val_str.equals("0 2047"), "lost retained callers");
}

void test_lifetimes() {
    for (const auto * source : {
            "{% set a = [] %}{% set _ = a.append(a) %}",
            "{% set a = [] %}{% set _ = a.append(a.append) %}",
            "{% set a = [] %}{% set b = namespace(x=a) %}{% set _ = a.append(b) %}",
            "{% set a = namespace() %}{% set a.x = [a] %}"}) {
        const auto prog = compile(source);
        std::weak_ptr<value_t> ref;
        {
            context ctx;
            try {
                evaluate(prog, ctx);
                throw std::runtime_error("cycle accepted");
            } catch (const std::exception & e) {
                require(std::string_view(e.what()).find("recursive container assignment") != std::string_view::npos,
                        "missing cycle error");
            }
            ref = ctx.get_val("a");
            require(!ref.expired(), "missing test value");
        }
        require(ref.expired(), "cycle retained a value");
    }

    const auto saved = compile("{% set ns = namespace(f=none) %}"
                               "{% macro keep() %}{% set ns.f = caller %}{% endmacro %}"
                               "{% call keep() %}ok{% endcall %}{{ ns.f() }}");
    std::weak_ptr<value_t> ref;
    {
        context ctx;
        require(evaluate(saved, ctx)->val_str.equals("ok"), "saved caller failed");
        ref = ctx.get_val("ns");
        require(!ref.expired(), "missing namespace");
    }
    require(ref.expired(), "saved caller retained namespace");

    const auto nested = compile("{% set ns = namespace(f=none) %}"
                                "{% macro wrap() %}{{ caller() }}{% endmacro %}"
                                "{% macro keep() %}{% set ns.f = caller %}{% endmacro %}"
                                "{% call wrap() %}{% call keep() %}ok{% endcall %}{% endcall %}{{ ns.f() }}");
    context ctx;
    require(evaluate(nested, ctx)->val_str.equals("ok"), "lost nested saved caller");
}

void test_marks() {
    for (int n : {511, 512, 513}) {
        const auto cap = compile("{{ ('a' * " + std::to_string(n) + ") | capitalize }}");
        context local;
        require(evaluate(cap, local)->val_str.equals("A" + std::string(n - 1, 'a')), "capitalize restarted");
    }
    for (const char * filter : {"title", "capitalize"}) {
        const auto transform = compile(std::string("{{ ('he' ~ tail) | ") + filter + " }}");
        context local;
        local.set_val("tail", mk_val<value_string>(jinja::string("LLO", 2)));
        auto text = evaluate(transform, local);
        require(text->val_str.equals("Hello") && text->val_str.parts.size() == 2 &&
                text->val_str.parts.back().mark == 3, "case changed at a mark boundary");
    }

    const auto prog = compile("{{ ((a ~ '-' ~ b) | replace('-', ':'))[::-1] }}");
    context ctx;
    ctx.set_val("a", mk_val<value_string>(jinja::string("\xc3\xa9", 2)));
    ctx.set_val("b", mk_val<value_string>(jinja::string("x", 4)));
    auto out = evaluate(prog, ctx);
    const auto & parts = out->val_str.parts;
    require(out->val_str.equals("x:\xc3\xa9") && parts.size() == 3 &&
            parts[0].mark == 5 && parts[1].mark == 0 && parts[2].mark == 3, "lost string marks");
}

void test_reuse() {
    const auto prog = compile("{{ message }}!");
    std::atomic<bool> passed(true);
    auto worker = [&](char ch) {
        const std::string input(128, ch);
        const auto expected = input + "!";
        unsigned char bytes[32768];
        render_buffer buffer(bytes, sizeof(bytes));
        auto run = [&]() {
            buffer.reset();
            render_budget scope(1000, sizeof(bytes), &buffer);
            context ctx;
            ctx.set_val("message", mk_val<value_string>(input));
            if (!evaluate(prog, ctx)->val_str.equals(expected)) passed = false;
        };
        run();
        const size_t used = buffer.used();
        size_t calls = 0;
        count_allocations = &calls;
        for (int i = 0; i < 1000; ++i) {
            run();
            if (buffer.used() != used) passed = false;
        }
        count_allocations = nullptr;
        if (calls != 0 || used == 0) passed = false;
    };
    std::thread other(worker, 'a');
    worker('b');
    other.join();
    require(passed, "unexpected output, heap allocation or buffer growth on reuse");
}

} // namespace

// Count ordinary C++ allocations on each worker only during warmed renders.
void * operator new(size_t size) {
    if (count_allocations) ++*count_allocations;
    if (auto * ptr = std::malloc(size ? size : 1)) return ptr;
    throw std::bad_alloc();
}
void * operator new[](size_t size) { return ::operator new(size); }
void operator delete(void * p) noexcept { std::free(p); }
void operator delete[](void * p) noexcept { std::free(p); }
void operator delete(void * p, size_t) noexcept { std::free(p); }
void operator delete[](void * p, size_t) noexcept { std::free(p); }

int main() try {
    test_limits();
    test_containers();
    test_call_storage();
    test_lifetimes();
    test_marks();
    test_reuse();
    return 0;
} catch (const std::exception & e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}

#include "jinja/parser.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct message {
    std::string role;
    std::string text;
};

void render(const jinja::program & program, const std::vector<message> & history, std::string & output) {
    using namespace jinja;
    context ctx;
    auto messages = mk_val<value_array>();
    for (const auto & row : history) {
        auto item = mk_val<value_object>();
        item->insert("role", mk_val<value_string>(row.role));
        item->insert("content", mk_val<value_string>(jinja::string(row.text, MARK_INPUT)));
        messages->push_back(item);
    }
    ctx.set_val("messages", messages);
    ctx.set_val("add_generation_prompt", mk_val<value_bool>(true));
    ctx.set_val("bos_token", mk_val<value_string>("<bos>"));
    ctx.set_val("eos_token", mk_val<value_string>("<eos>"));

    runtime rt(ctx);
    auto parts = rt.gather_string_parts(rt.execute(program));
    output.clear();
    for (const auto & part : parts->val_str.parts) {
        output.append(part.val.data(), part.val.size());
    }
}

void measure(const jinja::program & program, const std::vector<message> & history,
             const std::string & expected, jinja::render_buffer * buffer) {
    std::string output;
    auto run = [&]() {
        if (buffer) buffer->reset();
        jinja::render_budget budget(SIZE_MAX, SIZE_MAX, buffer);
        render(program, history, output);
        if (output != expected) throw std::runtime_error("render changed");
    };

    for (int i = 0; i < 20; ++i) run();
    std::vector<double> times;
    for (int batch = 0; batch < 9; ++batch) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 500; ++i) run();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        times.push_back(std::chrono::duration<double, std::micro>(elapsed).count() / 500);
    }
    std::sort(times.begin(), times.end());
    std::printf("%s: %.2f us/render, %zu output bytes, %zu buffer bytes used\n",
                buffer ? "buffer" : "heap", times[times.size() / 2], output.size(), buffer ? buffer->used() : 0);
}

} // namespace

int main(int argc, char ** argv) try {
    if (argc > 2) {
        std::fprintf(stderr, "usage: bench-jinja-render [template.jinja]\n");
        return 2;
    }
    std::string source = "{% for m in messages %}{{ m.role }}: {{ m.content | trim }}\n{% endfor %}";
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file) throw std::runtime_error("cannot read template");
        source.assign(std::istreambuf_iterator<char>(file), {});
    }
    const auto program = jinja::parse_from_tokens(jinja::lexer().tokenize(source));
    const std::vector<message> history = {
        {"system", "Answer each question in one sentence."},
        {"user", "Which planet is closest to the Sun?"},
        {"assistant", "Mercury is the closest planet to the Sun."},
    };
    std::string expected;
    render(program, history, expected);
    if (expected.empty()) throw std::runtime_error("empty prompt");
    std::vector<unsigned char> storage(1024 * 1024);
    jinja::render_buffer buffer(storage.data(), storage.size());
    measure(program, history, expected, nullptr);
    measure(program, history, expected, &buffer);
    return 0;
} catch (const std::exception & e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}

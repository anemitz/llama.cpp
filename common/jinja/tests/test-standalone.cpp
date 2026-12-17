#include "jinja/parser.h"

#include <cstdio>
#include <string>

int main() {
    const std::string source = "{% set d = {'b': 2, 'a': 1} | dictsort %}{{ d.a }}:{{ message }}!";
    auto program = jinja::parse_from_tokens(jinja::lexer().tokenize(source));

    for (const std::string message : {"first", "second"}) {
        jinja::context ctx(source);
        ctx.set_val("message", jinja::mk_val<jinja::value_string>(jinja::string(message, jinja::MARK_INPUT)));
        jinja::runtime runtime(ctx);
        const auto output = runtime.gather_string_parts(runtime.execute(program));
        const auto & parts = output->val_str.parts;
        if (parts.size() != 3 ||
            parts[0].val != "1:"    || parts[0].is_input() ||
            std::string_view(parts[1].val) != message || !parts[1].is_input() ||
            parts[2].val != "!"     || parts[2].is_input()) {
            std::fprintf(stderr, "Unexpected output or input marks for %s\n", message.c_str());
            return 1;
        }
    }
    return 0;
}

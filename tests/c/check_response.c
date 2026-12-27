/* cases: prose table fences bounds */
#undef NDEBUG
#include "response.h"
#include <assert.h>
#include <string.h>

static void prose(void) {
    mw_response out;
    mw_response_format(&out, "### Navigate\nUse **search** in **`less -i`**.\n- Press `n` for café.");
    assert(!strcmp(out.text, "Navigate\nUse search in less -i.\n• Press n for café."));
    assert(out.styles[0] == MW_HEADING && out.styles[strlen("Navigate\nUse ")] == MW_STRONG);
    assert(out.styles[strlen("Navigate\nUse search in less -i.\n• Press ")] == MW_INLINE);
    const char *literal = "Keep **unfinished and `unclosed";
    mw_response_format(&out, literal);
    assert(!strcmp(out.text, literal));
    mw_response_format(&out, "**`grep '**' file`**");
    assert(!strcmp(out.text, "grep '**' file"));
    const char *commands[] = {"./helper '**literal**'", "NAME=value tool '**literal**'", "helper '`x`'"};
    for (size_t i = 0; i < sizeof(commands) / sizeof(*commands); i++) {
        mw_response_format(&out, commands[i]);
        assert(!strcmp(out.text, commands[i]));
    }
}

static void table(void) {
    mw_response out;
    mw_response_format(&out, "| Key | Action |\n|---|---|\n| `/recursive` | Search |\n| `q` | Quit |");
    assert(!strpbrk(out.text, "|`") && !strstr(out.text, "---"));
    const char *first = strstr(out.text, "\n/recursive "), *second = strstr(out.text, "\nq ");
    assert(!strncmp(out.text, "Key ", 4) && first && second && first < second);
    const char *action = strstr(out.text, "Action"), *search = strstr(first, "Search"), *quit = strstr(second, "Quit");
    assert(action && search && quit && action < first && search < second);
    assert(action - out.text == search - (first + 1) && search - first == quit - second);
}

static void fences(void) {
    mw_response out;
    mw_response_format(&out, "Try this\n```sh\n  grep -F '**' file | less\n```\nOutput\n```text\n### `literal`\n```");
    assert(!strcmp(out.text, "Try this\n  grep -F '**' file | less\nOutput\n### `literal`"));
    mw_response_format(&out, "```\n```");
    assert(!strcmp(out.text, "```\n```"));
}

static void bounds(void) {
    mw_response out;
    char input[MW_AGENT_OUTPUT + 1] = "- ";
    memset(input + 2, 'x', MW_AGENT_OUTPUT - 2);
    mw_response_format(&out, input);
    assert(!memcmp(out.text, input, sizeof(input)));
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "prose") || !strcmp(mode, "all")) prose();
    if (!strcmp(mode, "table") || !strcmp(mode, "all")) table();
    if (!strcmp(mode, "fences") || !strcmp(mode, "all")) fences();
    if (!strcmp(mode, "bounds") || !strcmp(mode, "all")) bounds();
    return 0;
}

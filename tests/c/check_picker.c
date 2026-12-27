/* cases: providers ranked tokens bounds many */
#include "manwise.h"
#include "picker.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const mw_option options[] = {
    {"codex", "", "CLI default", 0},
    {"codex", "gpt-example", "Example Alpha", 0},
    {"codex", "codex-mini", "Code Mini", 0},
    {"claude", "", "CLI default", 1},
    {"claude", "claude-opus-2", "Opus Two", 1},
    {"claude", "claude-sonnet-3", "Sonnet Three", 1},
    {"custom", "fast-alpha", "Mini Alpha", 27},
    {"custom", "alpha", "Mini", 27},
    {"custom", "supermini", "PreAlpha", 27},
    {"other", "new.model_5", "Example Mini", 27}
};
enum { ROWS = sizeof(options) / sizeof(options[0]) };

static void expect(const char *query, const char *order) {
    int indices[ROWS + 1];
    for (int i = 0; i <= ROWS; i++) indices[i] = -1;
    int n = mw_filter_agents(options, ROWS, query, indices);
    assert(n == (int)strlen(order) && indices[n] == -1);
    for (int i = 0; i < n; i++) assert(indices[i] == order[i] - '0');
}

static void providers(void) {
    expect("", "0123456789");
    expect("  @\t ", "0123456789");
    expect("@CoDeX", "012");
    expect("  @ CLAUDE ", "345");
    expect("cla", "345");
    expect("default", "03");
    expect("other", "9");
    expect("custom", "678");
    expect("27", ""); /* Backend identifiers are opaque. */
}

static void ranked(void) {
    expect("mini", "72698");
    expect("ALPHA", "7168");
    expect("model", "9");
    expect("5", "9");
    expect("NEW.model_5", "9");
    expect("min", "26798");
    expect("nn", "5");
    expect("not-present", "");
}

static void tokens(void) {
    expect(" @ClAuDe  2\t TWO ", "4");
    expect("two claude 2", "4");
    expect("alpha mini", "768");
    expect("mini alpha", "768");
    expect("example mini", "9");
    expect("codex default", "0");
    expect("opus codex", "");
    expect("claude sonnet alpha", "");
}

static void bounds(void) {
    int index = -1;
    assert(!mw_filter_agents(NULL, 1, "", &index));
    assert(!mw_filter_agents(options, 0, "", &index));
    assert(!mw_filter_agents(options, -1, "", &index));
    assert(!mw_filter_agents(options, MW_PICKER_ROWS + 1, "", &index));
    assert(!mw_filter_agents(options, 1, NULL, &index));
    assert(!mw_filter_agents(options, 1, "", NULL));
    assert(index == -1);
    char text[258];
    memset(text, 'x', 257);
    text[257] = 0;
    mw_option row = {"test", text, "label", 1};
    assert(!mw_filter_agents(&row, 1, text, &index));
    assert(!mw_filter_agents(&row, 1, "x", &index));
    text[256] = 0;
    assert(mw_filter_agents(&row, 1, text, &index) == 1 && index == 0);
    memset(text, 0, sizeof(text));
    for (int i = 0; i < 33; i++) memcpy(text + 2 * i, "x ", 2);
    expect(text, "");
    expect(text + 2, "0129");
}

static void many(void) {
    /* 4,096 different provider names, each with a default and one model. */
    static mw_option rows[MW_PICKER_ROWS];
    static char providers[4096][24], models[4096][24];
    int indices[MW_PICKER_ROWS];
    for (int i = 0; i < 4096; i++) {
        snprintf(providers[i], sizeof(providers[i]), "provider-%04d", i);
        snprintf(models[i], sizeof(models[i]), "model-%04d", i);
        rows[2 * i] = (mw_option){providers[i], "", "CLI default", i};
        rows[2 * i + 1] = (mw_option){providers[i], models[i], "Rapid model", i};
    }
    assert(mw_filter_agents(rows, MW_PICKER_ROWS, "provider", indices) == MW_PICKER_ROWS);
    for (int i = 0; i < MW_PICKER_ROWS; i++) assert(indices[i] == i);
    assert(mw_filter_agents(rows, MW_PICKER_ROWS, "rapid provider", indices) == 4096);
    for (int i = 0; i < 4096; i++) assert(indices[i] == 2 * i + 1);
    int n = mw_filter_agents(rows, MW_PICKER_ROWS, "@PROVIDER-4095", indices);
    assert(n == 2 && indices[0] == 8190 && indices[1] == 8191);
    assert(mw_filter_agents(rows, MW_PICKER_ROWS, "4095 rapid", indices) == 1 && indices[0] == 8191);
    assert(!mw_filter_agents(rows, MW_PICKER_ROWS, "provider-4096", indices));
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "providers") || !strcmp(mode, "all")) providers();
    if (!strcmp(mode, "ranked") || !strcmp(mode, "all")) ranked();
    if (!strcmp(mode, "tokens") || !strcmp(mode, "all")) tokens();
    if (!strcmp(mode, "bounds") || !strcmp(mode, "all")) bounds();
    if (!strcmp(mode, "many") || !strcmp(mode, "all")) many();
    puts("global agent filtering passed");
    return 0;
}

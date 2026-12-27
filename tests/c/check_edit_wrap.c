/* cases: words unicode viewport bounds layout selection */
#include "edit_wrap.h"
#include "browser.h"
#include <assert.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>

static void words(void) {
    mw_edit_wrap w;
    mw_wrap_input(&w, "hello  there", 7, 9, 6, 0);
    assert(w.rows == 2 && w.start[1] == 7 && w.start[2] == 12);
    assert(w.cursor_row == 1 && !w.cursor_col);
    mw_wrap_input(&w, "a abcdefghij", 6, 8, 6, 0);
    assert(w.rows == 2 && w.start[1] == 8 && w.cursor_col == 6);
    mw_wrap_input(&w, "    ", 4, 4, 6, 0);
    assert(w.rows == 1 && w.cursor_col == 4 && !w.above && !w.below);
}

static void unicode(void) {
    mw_edit_wrap w;
    const char *text = "abc界e\u0301x";
    mw_wrap_input(&w, text, 6, 3, 6, 0);
    assert(w.rows == 3 && w.start[1] == 3 && w.start[2] == 9 && w.start[3] == 10);
    assert(w.cursor_row == 1 && w.cursor_col == 2);
    mw_wrap_input(&w, text, 3, 4, 6, 0);
    assert(w.rows == 2 && w.start[1] == 3 && w.cursor_row == 1 && !w.cursor_col);
    mw_wrap_input(&w, text, 9, 4, 6, 0);
    assert(w.cursor_row == 1 && w.cursor_col == 3);
}

/* The five rows occupy 5, 5, 5, 7 and 4 cells. The marks attach to e,
 * a breaking space and G at the right margin. Check the visible bytes
 * and caret column even between a base and each combining mark. */
static void layout(void) {
    const char *text = "open 界e\u0301\u0327  next \u0301ABCDEFG\u0301\u0327last";
    static const struct {
        size_t cursor, first, second, end;
        int row, col;
    } cases[] = {
        { 8,  5, 15, 22, 0, 2},
        { 9,  5, 15, 22, 0, 3},
        {11,  5, 15, 22, 0, 3},
        {13,  5, 15, 22, 0, 3},
        {14,  5, 15, 22, 0, 4},
        {15,  5, 15, 22, 1, 0},
        {20,  5, 15, 22, 1, 5},
        {22, 15, 22, 33, 1, 0},
        {29, 15, 22, 33, 1, 7},
        {31, 15, 22, 33, 1, 7},
        {33, 22, 33, 37, 1, 0}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        mw_edit_wrap w;
        mw_wrap_input(&w, text, cases[i].cursor, 7, 2, 5);
        assert(w.rows == 2 && w.above && w.below == (cases[i].end < strlen(text)));
        assert(w.start[0] == cases[i].first && w.start[1] == cases[i].second);
        assert(w.start[2] == cases[i].end);
        assert(w.cursor_row == cases[i].row && w.cursor_col == cases[i].col);
    }
}

static void viewport(void) {
    const char *text = "0123456789abcdefghij";
    mw_edit_wrap w;
    mw_wrap_input(&w, text, 9, 4, 2, 0);
    assert(w.above && w.below && w.start[0] == 4 && w.cursor_row == 1 && w.cursor_col == 1);
    mw_wrap_input(&w, text, 4, 4, 2, w.start[0]);
    assert(w.start[0] == 4 && !w.cursor_row && !w.cursor_col);
    mw_wrap_input(&w, text, 3, 4, 2, w.start[0]);
    assert(!w.above && w.below && !w.cursor_row && w.cursor_col == 3);
    mw_wrap_input(&w, text, 20, 4, 2, 0);
    assert(w.above && !w.below && w.start[0] == 12 && w.cursor_row == 1 && w.cursor_col == 4);
    mw_wrap_input(&w, text, 12, 5, 3, w.start[0]);
    assert(w.start[0] == 5 && !w.below && w.cursor_row == 1 && w.cursor_col == 2);
}

static void bounds(void) {
    mw_edit_wrap w;
    mw_wrap_input(&w, "", 0, 0, 0, 0);
    assert(w.rows == 1 && !w.start[0] && !w.start[1] && !w.cursor_col && !w.cursor_row);
    char text[MW_UI_INPUT + 1];
    memset(text, 'a', MW_UI_INPUT);
    text[MW_UI_INPUT] = 0;
    mw_wrap_input(&w, text, MW_UI_INPUT, 1, 99, 0);
    assert(w.rows == MW_EDIT_ROWS && w.cursor_row == MW_EDIT_ROWS - 1 && w.cursor_col == 1);
    assert(w.above && !w.below && w.start[w.rows] == MW_UI_INPUT);
    for (int i = 0; i < w.rows; i++) assert(w.start[i] + 1 == w.start[i + 1]);
    mw_wrap_input(&w, text, 99, 0, 0, MW_UI_INPUT);
    assert(w.rows == 1 && w.start[0] == 99 && w.above && w.below);
}

static void selection(void) {
    static const struct { const char *text, *hit, *expected; } cases[] = {
        {"Prove. Next", "v", "Prove"},
        {"Prove. Next", ".", "."},
        {"two   spaces", " spaces", "   "},
        {"one\ntwo", "two", "two"},
        {"one\ntwo", "\n", ""},
        {"café!", "é", "café"},
        {"界e\u0301?", "e", "界e\u0301"},
        {"--max-time 30", "x", "--max-time"},
        {"./file_name.txt", "_", "file_name"},
        {"", "", ""}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        const char *text = cases[i].text, *hit = strstr(text, cases[i].hit);
        assert(hit);
        size_t start, end;
        mw_word_range(text, (size_t)(hit - text), &start, &end);
        assert(start <= end && end <= strlen(text));
        assert(end - start == strlen(cases[i].expected));
        assert(!memcmp(text + start, cases[i].expected, end - start));
    }
    char text[MW_UI_INPUT + 1];
    memset(text, 'x', MW_UI_INPUT);
    text[MW_UI_INPUT] = 0;
    size_t start, end;
    mw_word_range(text, MW_UI_INPUT - 1, &start, &end);
    assert(!start && end == MW_UI_INPUT);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!setlocale(LC_CTYPE, "C.UTF-8")) assert(setlocale(LC_CTYPE, "en_US.UTF-8"));
    if (!strcmp(mode, "words") || !strcmp(mode, "all")) words();
    if (!strcmp(mode, "unicode") || !strcmp(mode, "all")) unicode();
    if (!strcmp(mode, "layout") || !strcmp(mode, "all")) layout();
    if (!strcmp(mode, "viewport") || !strcmp(mode, "all")) viewport();
    if (!strcmp(mode, "bounds") || !strcmp(mode, "all")) bounds();
    if (!strcmp(mode, "selection") || !strcmp(mode, "all")) selection();
    puts("editor wrapping passed");
    return 0;
}

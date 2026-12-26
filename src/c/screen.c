#include "browser.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* Only this file introduces terminal control sequences into a frame. All
 * external text, including filenames and typed input, passes through put(). */
typedef enum { PLAIN, MUTED, ACCENT, BRAND, TITLE, RULE, SELECTED, WARN, MARK,
               PAGE, FOLD, PAPER, GOLD } ink;
typedef struct {
    mw_browser *b;
    mw_buffer frame;
    int cursor, cursor_row, dx, dy, failed;
} screen;
static void raw(screen *s, const char *p, size_t bytes) {
    if (!mw_append(&s->frame, p, bytes)) s->failed = 1;
}
static void control(screen *s, const char *p) { raw(s, p, strlen(p)); }
static void position(screen *s, int row, int col) {
    char buf[40];
    snprintf(buf, sizeof(buf), "\033[%d;%dH", row + s->dy, col + s->dx);
    control(s, buf);
}
static void style(screen *s, ink color) {
    static const char *const palette[] = {
        "0", "0;38;5;246", "0;38;5;79", "0;1;38;5;79", "0;1",
        "0;38;5;240", "0;1;38;5;234;48;5;79", "0;38;5;215", "0;1;38;5;222",
        "0;38;5;79", "0;38;5;30", "0;38;5;121", "0;38;5;222"
    };
    static const char *const mono[] = {"0","0","1","1","1","0","7","1","7","1","0","1","1"};
    control(s, "\033["); control(s, s->b->color ? palette[color] : mono[color]); control(s, "m");
}
/* A compositor works in terminal cells. It never splits a UTF-8 character
 * at a pane edge, including when a query is longer than its input field. */
static size_t glyph(const char *text, size_t left, int *width) {
    unsigned char first = (unsigned char)*text;
    size_t bytes = first < 128 ? 1 : first < 224 ? 2 : first < 240 ? 3 : 4;
    *width = -1;
    if (bytes > left || (bytes > 1 && !mw_utf8(text, bytes))) return 1;
    uint32_t cp = mw_codepoint(text, bytes);
    if (cp >= 32 && cp != 127 && !mw_hidden(cp)) *width = bytes == 1 ? 1 : wcwidth((wchar_t)cp);
    return bytes;
}
static size_t fit(const char *text, size_t n, int room, int *width, int word) {
    size_t used = 0, space = 0;
    *width = 0;
    while (used < n) {
        int cells;
        size_t bytes = glyph(text + used, n - used, &cells);
        if (cells < 0) cells = 1;
        if (cells + *width > room) break;
        *width += cells; used += bytes;
        if (*width > room / 2 && text[used - 1] == ' ') space = used;
    }
    return used < n && word && space ? space : used;
}
static void put(screen *s, const char *text, size_t n) {
    for (size_t i = 0; i < n;) {
        int cells;
        size_t bytes = glyph(text + i, n - i, &cells);
        if (cells < 0) raw(s, "?", 1);
        else raw(s, text + i, bytes);
        i += bytes;
    }
}
static void field(screen *s, int row, int col, int room, ink color, const char *text) {
    if (!text || row < 1 || row > s->b->rows || col < 1) return;
    if (room > s->b->cols - col) room = s->b->cols - col;
    if (room <= 0) return;
    position(s, row, col); style(s, color);
    int width;
    size_t n = strlen(text), used = fit(text, n, room, &width, 0);
    if (used < n) {
        used = fit(text, n, room - 1, &width, 0);
        put(s, text, used); control(s, "…"); width++;
    } else put(s, text, n);
    if (color == SELECTED) while (width++ < room) raw(s, " ", 1);
}
static void rule(screen *s, int row) {
    position(s, row, 1); style(s, RULE);
    for (int i = 1; i < s->b->cols; i++) control(s, "─");
}
static void footer(screen *s, const char *hints) {
    mw_browser *b = s->b;
    field(s, b->rows, 2, b->cols - 21, TITLE, hints);
    field(s, b->rows, b->cols - 17, 17, MUTED, "F1 Help  ^Q Quit");
}
static void input_line(screen *s, const mw_edit *e, int row, const char *hint) {
    int room = s->b->cols - 9, width;
    const char *text = e->text;
    size_t start = 0, cursor = e->cursor;
    fit(text, cursor, MW_UI_INPUT * 2, &width, 0);
    while (width >= room && start < cursor) {
        int cells;
        start += glyph(text + start, cursor - start, &cells);
        width -= cells < 0 ? 1 : cells;
    }
    s->cursor = 6 + width;
    s->cursor_row = row;
    field(s, row, 4, 1, GOLD, s->b->view == FIND ? "/" : "›");
    field(s, row, 6, room + 1, *text ? TITLE : MUTED, *text ? text + start : hint);
}
static void index_label(mw_browser *b, char *buf, size_t bytes) {
    size_t n = mw_catalog_size(b->catalog);
    if (b->index.active) snprintf(buf, bytes, "Indexing...");
    else if (b->index_error) snprintf(buf, bytes, "%s", b->index_error);
    else if (n >= 1000) snprintf(buf, bytes, "%zu,%03zu indexed", n / 1000, n % 1000);
    else snprintf(buf, bytes, "%zu indexed", n);
}
static void prompt(screen *s, int top, int home) {
    mw_browser *b = s->b;
    int w = b->cols;
    for (int i = 0; i < 3; i++) {
        position(s, top + i, 2);
        style(s, i == 1 ? ACCENT : FOLD);
        if (i == 1) {
            control(s, "│");
            position(s, top + i, w - 1);
            control(s, "│");
        } else {
            control(s, i ? "╰" : "╭");
            for (int j = 0; j < w - 4; j++) control(s, "─");
            control(s, i ? "╯" : "╮");
        }
    }
    field(s, top, 4, 18, BRAND, b->check ? " Check a command " : " Manuals ");
    if (home) {
        field(s, top, w - 15, 13, MUTED, " tab switch ");
    } else {
        field(s, top, w - 13, 10, TITLE, " Manwise ");
        char buf[64];
        index_label(b, buf, sizeof(buf));
        field(s, top + 3, 3, w - 4, MUTED, b->check ? "Checking against local manuals" : buf);
    }
    input_line(s, &b->query, top + 1, b->check ? "Inspect a command without running it" :
               w >= 52 ? "Search manuals by name or purpose…" : "Search manuals…");
}
/* The mark uses terminal cells only. The page edges and the bookmark
 * remain legible without a special font or a color palette. */
static void masthead(screen *s, int row) {
    mw_browser *b = s->b;
    char label[64];
    index_label(b, label, sizeof(label));
    int x = (b->cols - 36) / 2 + 1;
    field(s, row,     x + 1, 7, PAPER, "▄▆███▆▄");
    field(s, row + 1, x + 1, 7, PAGE,  "███████");
    field(s, row + 2, x + 1, 7, PAGE,  "▀▀▀▀▀▀█");
    field(s, row,     x + 9, 7, PAGE,  "▄▆███▆▄");
    field(s, row + 1, x + 9, 7, FOLD,  "███████");
    field(s, row + 2, x + 9, 7, FOLD,  "█▀▀▀▀▀▀");
    field(s, row + 1, x + 13, 1, GOLD, "█");
    field(s, row + 2, x + 13, 1, GOLD, "▀");
    field(s, row + 1, x, 1, FOLD, "▐");
    field(s, row + 1, x + 16, 1, FOLD, "▌");
    field(s, row + 2, x, 1, FOLD, "▝");
    field(s, row + 2, x + 16, 1, FOLD, "▘");
    field(s, row, x + 20, 7, TITLE, "Manwise");
    field(s, row, x + 27, 3, GOLD, "(1)");
    field(s, row + 2, x + 20, 20, b->index_error ? WARN : MUTED, label);
}
static void home_screen(screen *s) {
    mw_browser *b = s->b;
    int w = b->cols, full = b->rows >= 14;
    int top = full ? 6 : 5;
    masthead(s, 1);
    prompt(s, top, 1);
    if (w >= 66 && b->rows >= 12) {
        int x = (w - 59) / 2 + 1;
        static const int offsets[] = {0, 20, 39};
        static const char *const keys[] = {"F2","F3","F4"};
        for (int i = 0; i < 3; i++) {
            int pos = x + offsets[i];
            field(s, top + 4, pos, 2, ACCENT, keys[i]);
            field(s, top + 4, pos + 3, 20, PLAIN, mw_examples[i]);
        }
    } else if (b->rows >= 12) {
        field(s, top + 4, 4, w - 6, MUTED, "F2 copy files     F3 printf(3)");
    }
    int row = b->rows - 1;
    if (*b->message) field(s, row, 2, w, WARN, b->message);
    else if (b->index_error && !b->check)
        field(s, row, 2, w, MUTED, mw_catalog_size(b->catalog) ?
              "Using the previous index. F5 retries." : "Try an exact name or F5 to reload.");
    else {
        const char *hints = w >= 60 ? "↓ browse    ^G pins    ^P commands    F1 help    ^Q quit" :
                                      "^P commands   F1 help   ^Q quit";
        if (b->check && w >= 60) hints = "Text only     ^P commands     F1 help     ^Q quit";
        int cells;
        fit(hints, strlen(hints), w, &cells, 0);
        field(s, row, (w - cells) / 2 + 1, cells, MUTED, hints);
    }
}
static void commands(screen *s) {
    static const char *const actions[] = {
        "", "New search", "Check a command", "Browse manuals",
        "Refresh index", "Keyboard shortcuts", "Quit"
    };
    mw_browser *b = s->b;
    field(s, 1, 3, 14, BRAND, "Commands");
    field(s, 1, b->cols - 11, 10, MUTED, "esc close");
    for (int i = NEW_SEARCH; i <= QUIT; i++) {
        char label[80];
        snprintf(label, sizeof(label), " %d    %s", i, actions[i]);
        field(s, 2 + i, 2, b->cols - 3, (int)b->action == i ? SELECTED : PLAIN, label);
    }
    field(s, 10, 3, b->cols, MUTED, "↑↓ Select    Enter Choose    1–6 Run");
}
static void header(screen *s) {
    mw_browser *b = s->b;
    int width = b->cols;
    if (b->view == BROWSE && !b->help) { prompt(s, 1, 0); return; }
    field(s, 1, 2, 10, BRAND, " Manwise ");
    if (b->help) {
        field(s, 1, 14, width, ACCENT, "Keyboard shortcuts");
        field(s, 3, 3, width, TITLE, "Find a manual, check an option, or read the source lines.");
    } else if (b->view == PINS) {
        field(s, 1, 14, width, ACCENT, "Pinned lines");
        field(s, 3, 3, width, TITLE, "Saved for this session");
    } else {
        char buf[384];
        const char *section = mw_ui_str(b->page, "section");
        if (!*section) section = b->section;
        snprintf(buf, sizeof(buf), "%s%s%s%s", b->topic, *section ? "(" : "", section, *section ? ")" : "");
        field(s, 1, 14, width - 30, ACCENT, buf);
        field(s, 1, width - 13, 12, MUTED, mw_ui_str(b->page, "source_trust"));
        if (b->view == LINKS) field(s, 3, 3, width, TITLE, "Related manuals");
        else if (b->view == FIND) input_line(s, &b->find, 3, "Find literal text in this manual");
        else if (b->view == READER) {
            snprintf(buf, sizeof(buf), "Line %d of %d", b->top, b->total);
            field(s, 3, 3, 24, TITLE, b->total ? buf : b->job ? "Opening manual…" : "Manual unavailable");
            if (b->matches) {
                snprintf(buf, sizeof(buf), "Match %d/%d%s   %s", b->occurrence + 1, b->matches, b->more ? "+" : "", b->phrase);
                field(s, 3, 28, width, MARK, buf);
            } else if (!b->trail_count && b->focus && b->count && b->focus == b->hits[b->selected].line && b->hits[b->selected].suggestion) {
                snprintf(buf, sizeof(buf), "Suggested spelling   %s", b->hits[b->selected].suggestion);
                field(s, 3, 28, width, WARN, buf);
            } else field(s, 3, 28, width, MUTED, mw_ui_str(b->page, "source"));
        } else field(s, 3, 3, width, TITLE, b->view == SOURCE ? "Manual source" : b->view == OUTLINE ? "Sections" : "Options and terms");
    }
    rule(s, 2); rule(s, 4);
}
static int heading(const char *text) {
    int upper = 0;
    for (; *text; text++) {
        if (*text >= 'a' && *text <= 'z') return 0;
        if (*text >= 'A' && *text <= 'Z') upper++;
    }
    return upper > 0;
}
static void page_body(screen *s, int row, int col, int preview) {
    mw_browser *b = s->b;
    int width = b->cols - col, bottom = b->rows - 2;
    if (!b->page) {
        const char *label = b->job || b->due > 0 ? "Reading manual…" : "No preview available";
        if (!*b->message) field(s, row, col, width, MUTED, label);
        return;
    }
    int line = mw_ui_num(b->page, "start_line");
    const char *text = mw_ui_str(b->page, "text");
    int gutter = preview ? 0 : b->total > 99999 ? 9 : b->total > 999 ? 7 : 5;
    b->page_line = b->page_wrap = b->prev_wrap = b->last_wrap = 0;
    for (; *text && row <= bottom; line++) {
        size_t len = strcspn(text, "\n");
        const char *p = text;
        text += len;
        if (*text) text++;
        if (line < b->top - 1 || (preview && line < b->top)) continue;
        if (!preview && width - gutter < 100) {
            size_t indent = strspn(p, " "), trim = indent > 4 ? indent - 4 : 0;
            if (trim > len) trim = len;
            p += trim; len -= trim;
        }
        if (preview) {
            while (len && *p == ' ') { p++; len--; }
            if (line == 1 && len && !b->focus) continue;
        }
        char logical[MW_LINE_BYTES + 1];
        if (len > MW_LINE_BYTES) len = MW_LINE_BYTES;
        memcpy(logical, p, len); logical[len] = 0;
        ink color = line == b->focus ? MARK : heading(logical) ? ACCENT : PLAIN;
        size_t at = 0;
        int wrap = 0;
        do {
            int cells;
            size_t bytes = fit(logical + at, len - at, width - gutter, &cells, 1);
            if (line == b->top - 1) b->prev_wrap = wrap;
            else if (line == b->top) b->last_wrap = wrap;
            if (line >= b->top && (line != b->top || wrap >= b->wrap)) {
                if (row > bottom) { b->page_line = line; b->page_wrap = wrap; return; }
                if (!preview && !wrap) {
                    char number[24];
                    snprintf(number, sizeof(number), "%*d", gutter - 2, line);
                    field(s, row, col, gutter - 1, line == b->focus ? MARK : MUTED, number);
                }
                position(s, row, col + gutter); style(s, color);
                put(s, logical + at, bytes);
                row++;
            }
            at += bytes; wrap++;
            if (!bytes) break;
        } while (at < len);
    }
    if (line <= b->total) b->page_line = line;
}
static void help(screen *s) {
    static const char *const keys[][2] = {
        {"Type", "Search names and descriptions, e.g. copy files"},
        {"F2   F3   F4", "Load an example into the search box"},
        {"printf(3)", "Limit a lookup to a section, or type 3 printf"},
        {"curl --max-tiem", "Look up a proposed flag and its closest spelling"},
        {"Tab", "Switch between manuals and command checking"},
        {"↑ ↓   Enter", "Select a result and open its manual"},
        {"Ctrl-P", "Open commands"},
        {"Ctrl-N / Ctrl-U", "New search / clear input"},
        {"Ctrl-O", "Ask for the typed name even if the index missed it"},
        {"← →   Ctrl-W", "Move the cursor / erase a word"},
        {"j k   PgUp PgDn", "Scroll the reader by row or page"},
        {"g G", "First or last manual line"},
        {"/   n N", "Find text, next match, previous match"},
        {"o   t", "Jump to a section or term. Tab switches lists"},
        {"r", "Follow a related manual. Esc returns to this line"},
        {"m   Ctrl-G", "Pin the top line / open pinned lines"},
        {"s", "Inspect the source, trust level and digests"},
        {"F5", "Reload the index or current manual"},
        {"Esc", "Go back or clear the query"},
        {"Ctrl-Q", "Quit and return to the shell"}
    };
    mw_browser *b = s->b;
    int count = (int)(sizeof(keys) / sizeof(*keys));
    int stride = b->cols < 73 ? 3 : 1;
    b->scroll_max = count * stride - (b->rows - 6);
    if (b->scroll_max < 0) b->scroll_max = 0;
    if (b->scroll > b->scroll_max) b->scroll = b->scroll_max;
    for (int i = 0; i < count; i++) {
        int row = 5 + stride * i - b->scroll;
        if (row >= 5 && row <= b->rows - 2) field(s, row, 3, 18, ACCENT, keys[i][0]);
        if (stride == 1) {
            if (row >= 5 && row <= b->rows - 2) field(s, row, 22, b->cols, PLAIN, keys[i][1]);
        } else {
            const char *p = keys[i][1];
            for (int j = 1; *p && j < stride; j++) {
                int cells;
                size_t n = fit(p, strlen(p), b->cols - 4, &cells, 1);
                if (row + j >= 5 && row + j <= b->rows - 2) {
                    position(s, row + j, 4); style(s, PLAIN); put(s, p, n);
                }
                p += n;
            }
        }
    }
    footer(s, b->scroll_max ? "↑↓ Scroll  Esc Back" : "Esc Back");
}
static void tips(screen *s) {
    int w = s->b->cols;
    field(s, 6, 3, w, TITLE, s->b->check ? "Inspect command options" : "Try a search");
    static const char *const examples[][2] = {
        {"copy files", "Find a command by its purpose"},
        {"printf(3)", "Choose a specific manual section"},
        {"curl --max-tiem", "Check a flag and see spelling suggestions"}
    };
    for (int i = 0; i < 3 && 8 + 2 * i < s->b->rows - 1; i++) {
        field(s, 8 + i * 2, 3, 17, ACCENT, examples[i][0]);
        field(s, 8 + i * 2, 22, w, MUTED, examples[i][1]);
    }
    if (s->b->rows >= 17) field(s, 15, 3, w, MUTED, "Exact names work even while the index is loading.");
}
static void results(screen *s) {
    mw_browser *b = s->b;
    int split = b->cols >= 76 && b->rows >= 12;
    int pane = split ? b->cols * 37 / 100 : b->cols;
    if (split && pane > 47) pane = 47;
    int height = b->rows - 7, stride = height > 4 || b->check ? 2 : 1, shown = height / stride;
    int first = b->selected >= shown ? b->selected - shown + 1 : 0;
    char buf[512];
    if (!b->count) {
        if (!*b->query.text) tips(s);
        else {
            const char *msg = b->check ? (b->command ? "No command could be checked" : "Checking command…") :
                b->index.active ? "Searching the local index…" : "No matching manuals";
            if (!*b->message) field(s, 6, 3, b->cols, TITLE, msg);
            field(s, 8, 3, b->cols, MUTED, b->check ? "Use a command with literal options. Nothing runs." :
                "Try the exact topic, a shorter word or another section.");
        }
    } else {
        snprintf(buf, sizeof(buf), "%s    %d / %d%s", b->check ? "Checks" : *b->query.text ? "Results" : "Browse", b->selected + 1,
                 b->count, b->count == MW_UI_HITS ? "+" : "");
        field(s, 5, 3, pane - 4, MUTED, buf);
        for (int i = first; i < first + shown && i < b->count; i++) {
            const mw_hit *h = &b->hits[i];
            const char *topic = h->match.topic, *section = h->match.section;
            int row = 6 + stride * (i - first);
            const char *marker = i == b->selected ? "›" : " ";
            if (b->check) snprintf(buf, sizeof(buf), "%s %s  %s", marker, h->match.description, mw_ui_str(h->option, "option"));
            else snprintf(buf, sizeof(buf), "%s %s%s%s%s", marker, topic, *section ? "(" : "", section, *section ? ")" : "");
            field(s, row, 2, pane - 3, i == b->selected ? SELECTED : TITLE, buf);
            if (stride == 1) continue;
            const char *desc = h->match.description;
            if (b->check) {
                const char *verdict = mw_ui_str(h->option, "status");
                if (!strcmp(verdict, "not_found")) verdict = "not found";
                else if (!strcmp(verdict, "not_checked")) verdict = "not checked";
                else if (!strcmp(verdict, "no_manual")) verdict = "no manual";
                snprintf(buf, sizeof(buf), "%s%s%s", verdict, h->suggestion ? " → " : "", h->suggestion ? h->suggestion : "");
                desc = buf;
            }
            field(s, row + 1, 4, pane - 5, h->suggestion ? WARN : MUTED, desc);
        }
        if (split) {
            for (int row = 5; row <= b->rows - 2; row++) field(s, row, pane, 1, RULE, "│");
            int left = pane + 2, room = b->cols - left;
            const mw_hit *h = &b->hits[b->selected];
            const char *section = b->page ? mw_ui_str(b->page, "section") : h->match.section;
            snprintf(buf, sizeof(buf), "%s%s%s%s   %s", h->match.topic, *section ? "(" : "", section,
                     *section ? ")" : "", mw_ui_str(b->page, "source_trust"));
            field(s, 5, left, room, ACCENT, buf);
            int row = 7;
            if (b->check && h->suggestion) {
                snprintf(buf, sizeof(buf), "Closest spelling   %s", h->suggestion);
                field(s, row++, left, room, WARN, buf);
            }
            page_body(s, row, left, 1);
        }
    }
    if (b->check) {
        const cJSON *c = b->command;
        int incomplete = cJSON_IsTrue(mw_get(c, "truncated")) || cJSON_GetArraySize(mw_get(c, "not_analysed"));
        field(s, b->rows - 1, 2, b->cols, incomplete ? WARN : MUTED,
              incomplete ? "Partial check. Some command text could not be analysed." :
                           "Manual evidence only. Commands are never executed.");
    } else if (b->index_error) {
        snprintf(buf, sizeof(buf), "%s. %s", b->index_error,
                 mw_catalog_size(b->catalog) ? "Showing the previous index. F5 retries." : "Try an exact name or F5 to reload.");
        field(s, b->rows - 1, 2, b->cols, WARN, buf);
    }
    else if (b->index.active) field(s, b->rows - 1, 2, b->cols, MUTED, "Indexing local manuals…  Exact names are ready now.");
    else rule(s, b->rows - 1);
    footer(s, b->cols >= 76 ? "↑↓ Select   Enter Open   Tab Switch   ^U Clear" : "↑↓ Select  Enter Open  Tab Switch");
}
static void menu_body(screen *s) {
    mw_browser *b = s->b;
    const cJSON *list = mw_ui_list(b);
    int count = cJSON_GetArraySize(list), taken = b->rows - 6;
    int first = b->choice < taken ? 0 : b->choice - taken + 1;
    if (!count && !b->job) field(s, 6, 3, b->cols, MUTED, "No entries found. Try / in the reader.");
    for (int i = first; i < first + taken && i < count; i++) {
        const cJSON *entry = cJSON_GetArrayItem(list, i);
        char buf[768];
        if (b->view == OUTLINE)
            snprintf(buf, sizeof(buf), " %6d   %s%s", mw_ui_num(entry, "line"), mw_ui_num(entry, "level") > 1 ? "  " : "", mw_ui_str(entry, "title"));
        else snprintf(buf, sizeof(buf), " %6d   %s    %s", mw_ui_num(entry, "line"), mw_ui_str(entry, "term"), mw_ui_str(entry, "summary"));
        field(s, 5 + i - first, 2, b->cols - 3, i == b->choice ? SELECTED : PLAIN, buf);
    }
    footer(s, "↑↓ Select   Enter Jump   Tab Switch   Esc Back");
}
static void link_list(screen *s) {
    mw_browser *b = s->b;
    int pins = b->view == PINS;
    int n = pins ? b->pin_count : b->links.count;
    int shown = b->rows - 6;
    if (shown <= 0 || n < 0 || n > (pins ? MW_UI_SAVED : MW_REFERENCE_LIMIT)) return;
    int first = b->choice >= shown && b->choice < n ? b->choice - shown + 1 : 0;
    if (!n && !b->job && !*b->message)
        field(s, 6, 3, b->cols, MUTED, pins ? "No pinned lines. Press m in a manual." :
              "No references in this excerpt or SEE ALSO.");
    for (int i = first; i >= 0 && i < n && i - first < shown; i++) {
        const mw_reference *ref = pins ? &b->pins[i].ref : &b->links.entries[i];
        char buf[512];
        snprintf(buf, sizeof(buf), " %s(%s)    %s %d    %s", ref->topic, ref->section,
                 pins ? "line" : "cited at line", ref->line, pins ? b->pins[i].note : "");
        field(s, 5 + i - first, 2, b->cols - 3, i == b->choice ? SELECTED : PLAIN, buf);
    }
    if (!pins && b->links.truncated) field(s, b->rows - 1, 2, b->cols, WARN, "Reference list truncated.");
    footer(s, pins ? "Enter Open  d Remove  Esc Back" : "Enter Follow  Esc Back");
}
static void provenance(screen *s) {
    const cJSON *page = s->b->page;
    static const char *const fields[][2] = {{"Host","os"},{"OS release","os_release"},{"Trust","source_trust"},
        {"Source","source"},{"Resolved","source_real"},{"Source SHA256","source_sha256"},{"Text SHA256","text_sha256"},{"Footer","footer"}};
    mw_browser *b = s->b;
    int width = b->cols - 3;
    /* Measure first so End and a resize can never scroll past the source. */
    for (int draw = 0; draw <= 1; draw++) {
        int row = 5 - (draw ? b->scroll : 0);
        for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
            const char *value = mw_ui_str(page, fields[i][1]);
            if (!*value) continue;
            if (draw && row >= 5 && row <= b->rows - 2) field(s, row, 3, width, ACCENT, fields[i][0]);
            row++;
            size_t left = strlen(value);
            while (left) {
                int cells;
                size_t bytes = fit(value, left, width, &cells, 0);
                if (!bytes) break;
                if (draw && row >= 5 && row <= b->rows - 2) {
                    position(s, row, 3); style(s, PLAIN); put(s, value, bytes);
                }
                row++; value += bytes; left -= bytes;
            }
        }
        if (!draw) {
            b->scroll_max = row >= b->rows ? row - b->rows + 1 : 0;
            if (b->scroll > b->scroll_max) b->scroll = b->scroll_max;
        }
    }
    footer(s, b->scroll_max ? "↑↓ Scroll  Esc Back" : "Esc Back");
}
int mw_browser_draw(mw_browser *b) {
    screen s = {.b = b, .frame = {.limit = 1048576}};
    int cols, rows;
    mw_tty_size(&cols, &rows);
    int home = b->view == BROWSE && !b->help && !b->listing && !*b->query.text;
    int width = b->action ? 50 : home ? 74 : MW_UI_COLS;
    int height = b->action ? 10 : home ? 14 : b->help ? 26 : b->view == BROWSE ? 32 : MW_UI_ROWS;
    b->cols = cols < width ? cols : width;
    b->rows = rows < height ? rows : height;
    s.dx = (cols - b->cols) / 2;
    s.dy = (rows - b->rows) / 2;
    control(&s, "\033[?25l\033[0m\033[H\033[J");
    if (b->cols < 40 || b->rows < 10) {
        field(&s, 1, 1, b->cols, TITLE, "Manwise · Resize to 40×10");
        field(&s, 2, 1, b->cols, MUTED, "Ctrl-Q Quit");
    } else if (b->action) commands(&s);
    else if (home) home_screen(&s);
    else {
        header(&s);
        if (b->help) help(&s);
        else if (b->view == BROWSE) results(&s);
        else if (b->view == SOURCE) provenance(&s);
        else if (b->view == LINKS || b->view == PINS) link_list(&s);
        else if (b->view == TERMS || b->view == OUTLINE) menu_body(&s);
        else {
            page_body(&s, 5, 2, 0);
            footer(&s, b->view == FIND ? "Enter Find   Esc Cancel" : b->cols >= 98 ?
                   "/ Find   o Outline   t Terms   r Related   m Pin   ^G Pins   s Source   Esc Back" :
                   b->cols >= 78 ? "/ Find  o Outline  t Terms  r Related  m Pin  Esc Back" :
                   "/ Find  r Links  m Pin  Esc Back");
        }
        if (!b->help && *b->message) {
            position(&s, b->rows - 1, 1); control(&s, "\033[0m\033[K");
            field(&s, b->rows - 1, 2, b->cols, WARN, b->message);
        }
        else if (!b->help && b->view != BROWSE && b->job)
            field(&s, b->rows - 1, 2, b->cols, MUTED, "Loading…");
        else if (b->view == READER && !b->help && b->trail_count) {
            const mw_return *p = &b->trail[b->trail_count - 1];
            char buf[256];
            snprintf(buf, sizeof(buf), "Esc returns to %s at line %d", p->topic, p->top);
            field(&s, b->rows - 1, 2, b->cols, ACCENT, buf);
        }
    }
    control(&s, "\033[0m");
    if (s.cursor) { position(&s, s.cursor_row, s.cursor); control(&s, "\033[?25h"); }
    int ok = !s.failed && mw_tty_write(s.frame.data, s.frame.size);
    mw_buffer_free(&s.frame);
    return ok;
}

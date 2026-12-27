#include "browser.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>

/* Only this file introduces terminal control sequences into a frame. All
 * external text, including filenames and typed input, passes through put(). */
typedef enum { PLAIN, MUTED, ACCENT, BRAND, TITLE, RULE, SELECTED, WARN, MARK,
               PAGE, FOLD, PAPER, GOLD, FLAG, STRING, ACTIVE, SUBTITLE, EMPHASIS } ink;
typedef struct {
    mw_browser *b;
    mw_buffer frame;
    int cursor, cursor_row, dx, dy, failed, box, join_rails;
    mw_edit_wrap input;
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
        "0;38;5;79", "0;38;5;30", "0;38;5;121", "0;38;5;222",
        "0;38;5;117", "0;38;5;186", "0;1;38;5;79;48;5;235",
        "0;38;5;252;48;5;235", "0;38;5;222;48;5;235"
    };
    static const char *const mono[] = {"0","0","1","1","1","0","7","1","7","1","0","1","1","0","0","7","7","7"};
    control(s, "\033["); control(s, s->b->color ? palette[color] : mono[color]); control(s, "m");
}
/* A compositor works in terminal cells. It never splits a UTF-8 character
 * at a pane edge, including when a query is longer than its input field. */
static size_t glyph(const char *text, size_t left, int *width) {
    unsigned char first = (unsigned char)*text;
    size_t bytes = first < 128 ? 1 : first < 224 ? 2 : first < 240 ? 3 : 4;
    if (first >= 32 && first < 127) { *width = 1; return 1; }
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
        size_t start = i;
        while (i < n && (unsigned char)text[i] >= 32 && (unsigned char)text[i] < 127) i++;
        if (i > start) raw(s, text + start, i - start);
        if (i == n) break;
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
    if (color == SELECTED || color == ACTIVE || color == SUBTITLE || color == EMPHASIS)
        while (width++ < room) raw(s, " ", 1);
}
static mw_target *target(screen *s, mw_control kind, int value, int row, int col, int width, int height) {
    mw_browser *b = s->b;
    if (row < 1 || row > b->rows || col < 1 || col >= b->cols || width < 1 || height < 1 ||
        b->target_count >= sizeof(b->targets) / sizeof(b->targets[0])) return NULL;
    if (width > b->cols - col) width = b->cols - col;
    if (height > b->rows - row + 1) height = b->rows - row + 1;
    mw_target *t = &b->targets[b->target_count++];
    *t = (mw_target){kind, s->dx + col, s->dy + row, width, height, value, -1};
    return t;
}
static void rule(screen *s, int row) {
    position(s, row, 1); style(s, RULE);
    for (int i = 1; i < s->b->cols; i++) control(s, "─");
}
/* One reserved column, independent of the text and selection. A short
 * document needs no track. Keep the last cell for the end of the page. */
static void indicator(screen *s, mw_control kind, int col, int row, int height, int offset, int maximum) {
    if (maximum <= 0 || height <= 0) return;
    mw_target *t = target(s, kind, maximum, row, col, 1, height);
    if (offset > maximum) offset = maximum;
    int thumb = (int)((long long)offset * (height - 1) / maximum);
    if (t) t->thumb = thumb;
    if (kind == UI_RESULTS_BAR && s->b->preview_only) return;
    for (int i = 0; i < height; i++)
        field(s, row + i, col, 1, i == thumb ? ACCENT : RULE, i == thumb ? "█" : "│");
}
/* Labels come only from the UI, never from manuals or AI agent replies.
 * Register complete visible hints only. Approvals stay keyboard-only. */
static void shortcuts(screen *s, int row, int col, int width, const char *hints) {
    static const struct { const char *name; int key; } keys[] = {
        {"↑", MW_KEY_UP}, {"Enter", 13}, {"Esc", 27}, {"Tab", 9}, {"F1", MW_KEY_F1}, {"^Q", 17},
        {"^P", 16}, {"^U", 21}, {"^G", 7}, {"^T", 20}, {"^R", 18}, {"^V", 22},
        {"^Y", 25}, {"^L", 12}, {"@", '@'}, {"/", '/'}, {"m", 'm'}, {"o", 'o'}, {"t", 't'},
        {"r", 'r'}, {"s", 's'}, {"d", 'd'}
    };
    field(s, row, col, width, PLAIN, hints);
    const char *p = hints;
    while (*p && width > 0) {
        const char *end = strstr(p, "  ");
        size_t n = end ? (size_t)(end - p) : strlen(p);
        int cells;
        if (fit(p, n, width, &cells, 0) < n) break;
        size_t name = strcspn(p, " ");
        if (!strncmp(p, "PgUp/Dn", 7)) {
            target(s, UI_KEY, MW_KEY_PGUP, row, col, 4, 1);
            target(s, UI_KEY, MW_KEY_PGDN, row, col + 4, cells - 4, 1);
        } else if (!strncmp(p, "←→", 6)) {
            target(s, UI_KEY, MW_KEY_LEFT, row, col, 1, 1);
            target(s, UI_KEY, MW_KEY_RIGHT, row, col + 1, cells - 1, 1);
        } else if (!strncmp(p, "↑↓", 6)) {
            target(s, UI_KEY, MW_KEY_UP, row, col, 1, 1);
            target(s, UI_KEY, MW_KEY_DOWN, row, col + 1, cells - 1, 1);
        } else for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
            if (strlen(keys[i].name) != name || memcmp(p, keys[i].name, name)) continue;
            if (keys[i].key == 13 && s->b->chat.stage == REVIEW_RUN) break;
            target(s, UI_KEY, keys[i].key, row, col, cells, 1);
            break;
        }
        if (!end) break;
        int gap = (int)strspn(end, " ");
        col += cells + gap; width -= cells + gap;
        p = end + gap;
    }
}
static void footer(screen *s, const char *hints) {
    mw_browser *b = s->b;
    shortcuts(s, b->rows, 2, b->cols - 21, hints);
    field(s, b->rows, b->cols - 17, 17, MUTED, "F1 Help  ^Q Quit");
    target(s, UI_KEY, MW_KEY_F1, b->rows, b->cols - 17, 7, 1);
    target(s, UI_KEY, 17, b->rows, b->cols - 8, 7, 1);
}
/* The compact footer and scroll tracks share the inset of the left rail at column 4. */
static int compact_right(const screen *s) { return s->b->cols - 3; }

/* Compact views grow with their content. Use the spare row above the
 * actions for the divider unless a message or detail already needs it. */
static void compact_footer(screen *s, int row, int divider, const char *hints) {
    int w = s->b->cols;
    if (divider) {
        position(s, row - 1, 4);
        style(s, RULE);
        control(s, s->join_rails ? "╰" : "─");
        for (int col = 5; col < compact_right(s); col++) control(s, "─");
        control(s, s->join_rails ? "╯" : "─");
    }
    if (hints) shortcuts(s, row, 4, w - 15, hints);
    field(s, row, w - 9, 7, MUTED, "^Q Quit");
    target(s, UI_KEY, 17, row, w - 9, 7, 1);
}
void mw_position_cursor(mw_edit *e, size_t start, int cells) {
    if (start > strlen(e->text)) return;
    int width;
    if (cells < 0) {
        /* A drag beyond the left edge reaches into the hidden prefix. */
        fit(e->text, start, MW_UI_INPUT * 2, &width, 0);
        cells += width;
        start = 0;
    }
    e->cursor = start + fit(e->text + start, strlen(e->text + start), cells, &width, 0);
}
/* A caret at a soft break belongs to the next row. Keep ordinary clicks
 * and arrow movement on the requested row, but let a drag include it. */
static int row_cursor(mw_edit *e, const mw_edit_wrap *lines, int row, int cells, int drag) {
    if (row < 0 || row >= MW_EDIT_ROWS || row >= lines->rows) return 0;
    size_t start = lines->start[row], end = lines->start[row + 1];
    if (start > end || end > strlen(e->text)) return 0;
    int used;
    e->cursor = start + fit(e->text + start, end - start, cells, &used, 0);
    int hit = e->cursor < end;
    if (!drag && e->cursor == end && e->text[end] && used)
        e->cursor = start + fit(e->text + start, end - start, used - 1, &used, 0);
    return hit;
}
int mw_edit_vertical(mw_edit *e, int width, int up) {
    mw_edit_wrap pair;
    mw_wrap_input(&pair, e->text, e->cursor, width, 2, up ? 0 : strlen(e->text));
    if (pair.rows < 2) return 0;
    row_cursor(e, &pair, pair.cursor_row + (up ? -1 : 1), pair.cursor_col, 0);
    e->selecting = 0;
    return 1;
}
/* SGR mouse reports have no click count. Decide on the press so the
 * first word highlights immediately and remains the anchor while dragging.
 * A third press selects a logical line, including every wrapped row. */
static int text_selection(mw_click *c, int key, int x, int y, const char *text,
                          size_t at, size_t *from, size_t *end) {
    if (key == MW_KEY_CLICK) {
        double now = mw_now();
        int repeat = text && c->released && c->text == text && c->offset == at &&
                     c->row == y && c->count < 3 && now <= c->until;
        *c = (mw_click){.text = text, .offset = at, .col = x, .row = y,
                        .count = repeat ? c->count + 1 : 1, .until = now + 450};
    }
    if (c->count < 2 || !text || text != c->text || c->offset > strlen(text)) return 0;
    *from = at < c->offset ? at : c->offset;
    *end = at > c->offset ? at : c->offset;
    if (c->count == 2) {
        size_t ignore;
        mw_word_range(text, *from, from, &ignore);
        mw_word_range(text, *end, &ignore, end);
    } else {
        while (*from && text[*from - 1] != '\n') (*from)--;
        *end += strcspn(text + *end, "\n");
    }
    return 1;
}
/* Keep the drag attached to the editor, even as the viewport moves.
 * Releasing at the same cell must not scroll a second time. */
void mw_edit_pointer(mw_browser *b, int key, int x, int y) {
    mw_edit *e = b->editor;
    mw_target t = b->drag;
    if (key == MW_KEY_RELEASE && x == b->drag_x && y == b->drag_y) return;
    b->drag_x = x;
    b->drag_y = y;
    int cells = x - t.col;
    const mw_edit_wrap *lines = &b->editor_lines;
    int hit = 0;
    if (!lines->rows) {
        mw_position_cursor(e, (size_t)t.value, cells);
        hit = e->cursor < b->editor_end;
    } else {
        int row = y - t.row;
        if (row < 0 && lines->above) mw_edit_vertical(e, t.width - 1, 1);
        else if (row >= lines->rows && lines->below) mw_edit_vertical(e, t.width - 1, 0);
        else {
            if (row < 0) { row = 0; cells = 0; }
            if (row >= lines->rows) { row = lines->rows - 1; cells = t.width; }
            hit = row_cursor(e, lines, row, cells, key != MW_KEY_CLICK && b->click.count < 2);
        }
    }
    const char *text = key == MW_KEY_CLICK && !hit ? NULL : e->text;
    size_t first, last;
    if (text_selection(&b->click, key, x, y, text, e->cursor, &first, &last)) {
        int reverse = e->cursor < b->click.offset;
        e->anchor = reverse ? last : first;
        e->cursor = reverse ? first : last;
    } else if (key == MW_KEY_CLICK) e->anchor = e->cursor;
    e->selecting = e->anchor != e->cursor;
}
static void edit_span(screen *s, const mw_edit *e, size_t start, size_t end) {
    size_t first = e->anchor < e->cursor ? e->anchor : e->cursor;
    size_t last = e->anchor > e->cursor ? e->anchor : e->cursor;
    if (!mw_selected(e) || first >= end || last <= start) {
        style(s, TITLE);
        put(s, e->text + start, end - start);
        return;
    }
    if (first < start) first = start;
    if (last > end) last = end;
    style(s, TITLE);
    put(s, e->text + start, first - start);
    style(s, SELECTED);
    put(s, e->text + first, last - first);
    style(s, TITLE);
    put(s, e->text + last, end - last);
}
static void wrapped_input(screen *s, mw_edit *e, int row, int review) {
    mw_edit_wrap *lines = &s->input;
    int room = s->b->cols - 9;
    if (!review) {
        s->b->editor = e;
        s->b->editor_lines = *lines;
        e->start = lines->start[0];
        target(s, UI_EDIT, 0, row, 6, room + 1, lines->rows);
        s->cursor = 6 + lines->cursor_col;
        s->cursor_row = row + lines->cursor_row;
    }
    field(s, row, 4, 1, GOLD, "›");
    for (int i = 0; i < lines->rows; i++) {
        size_t start = lines->start[i], end = lines->start[i + 1];
        position(s, row + i, 6);
        if (review) {
            style(s, TITLE);
            put(s, e->text + start, end - start);
            int cells;
            fit(e->text + start, end - start, room, &cells, 0);
            target(s, UI_DRAFT, (int)start + 1, row + i, 6, cells + 1, 1);
        } else {
            edit_span(s, e, start, end);
        }
    }
    if (lines->above) field(s, row, s->b->cols - 2, 1, ACCENT, "↑");
    if (lines->below) field(s, row + lines->rows - 1, s->b->cols - 2, 1, ACCENT, "↓");
}
static void input_line(screen *s, mw_edit *e, int row, const char *hint) {
    if (s->input.rows && *e->text) {
        wrapped_input(s, e, row, 0);
        return;
    }
    int room = s->b->cols - 9, width, tail;
    const char *text = e->text;
    size_t start = 0, cursor = e->cursor, n = strlen(text);
    /* Keep the same left edge during a click or drag. Move it only to
     * reveal the caret or fill space after a deletion or resize. */
    fit(text, cursor, MW_UI_INPUT * 2, &width, 0);
    fit(text + cursor, n - cursor, room + 1, &tail, 0);
    while (start < cursor) {
        int cells;
        size_t bytes = glyph(text + start, cursor - start, &cells);
        if (cells && width <= room && (start >= e->start || width + tail <= room)) break;
        start += bytes;
        width -= cells < 0 ? 1 : cells;
    }
    e->start = start;
    s->b->editor = e;
    target(s, UI_EDIT, (int)start, row, 6, room + 1, 1);
    s->cursor = 6 + width;
    s->cursor_row = row;
    field(s, row, 4, 1, GOLD, s->b->chat.stage == PICK ? "@" : s->b->view == FIND ? "/" : "›");
    if (!*text) {
        s->b->editor_end = 0;
        field(s, row, 6, room + 1, MUTED, hint);
        return;
    }
    size_t end = start + fit(text + start, n - start, room + 1, &width, 0);
    if (end < n) end = start + fit(text + start, n - start, room, &width, 0);
    s->b->editor_end = end;
    position(s, row, 6);
    edit_span(s, e, start, end);
    if (end < n) control(s, "…");
}
static void index_label(mw_browser *b, char *buf, size_t bytes) {
    size_t n = mw_catalog_size(b->catalog);
    if (b->starting) snprintf(buf, bytes, "Starting…");
    else if (b->index.active) snprintf(buf, bytes, "Indexing...");
    else if (b->index_error) snprintf(buf, bytes, "%s", b->index_error);
    else if (n >= 1000) snprintf(buf, bytes, "%zu,%03zu indexed", n / 1000, n % 1000);
    else snprintf(buf, bytes, "%zu indexed", n);
}
static int extra_rows(const screen *s) {
    return s->input.rows > 1 ? s->input.rows - 1 : 0;
}
static void frame(screen *s, int top) {
    mw_browser *b = s->b;
    int w = b->cols;
    mw_chat *c = &b->chat;
    if (!b->action && (c->stage == LOCAL || c->stage == QUESTION ||
        (c->stage == ANSWER && c->providers[c->selected].result == 1) ||
        (c->stage == REVIEW && !c->full && mw_has_question(c->question.text)))) {
        mw_edit *e = c->stage == LOCAL ? &b->query : &c->question;
        /* Retain room for the reference, an answer and the footer. */
        int limit = b->rows - top - (c->stage == ANSWER || c->stage == REVIEW ? 6 : 5);
        mw_wrap_input(&s->input, e->text, e->cursor, w - 9, limit, e->start);
    }
    int bottom = 2 + extra_rows(s);
    for (int i = 0; i <= bottom; i++) {
        position(s, top + i, 2);
        style(s, i && i < bottom ? ACCENT : FOLD);
        if (i && i < bottom) {
            control(s, "│");
            position(s, top + i, w - 1);
            control(s, "│");
        } else {
            control(s, i ? "╰" : "╭");
            for (int j = 0; j < w - 4; j++) control(s, "─");
            control(s, i ? "╯" : "╮");
        }
    }
}
static void prompt(screen *s, int top, int home) {
    mw_browser *b = s->b;
    int w = b->cols;
    if (!home) {
        char label[64];
        field(s, top, 3, 8, BRAND, "Manwise");
        field(s, top, 12, 1, RULE, "·");
        field(s, top, 15, 18, TITLE, b->check ? "Check a command" : "Manuals");
        target(s, UI_KEY, 14, top, 3, 7, 1);
        target(s, UI_KEY, 9, top, 15, b->check ? 15 : 7, 1);
        if (w >= 60) {
            index_label(b, label, sizeof(label));
            int n = (int)strlen(label);
            field(s, top, w - n - 2, n, MUTED, label);
            target(s, UI_KEY, MW_KEY_F5, top, w - n - 2, n, 1);
        }
        if (!b->preview_only) rule(s, top + 2);
    }
    if (home && b->check) field(s, top, 4, 18, BRAND, " Check a command ");
    else if (home && b->connected) {
        char label[96];
        snprintf(label, sizeof(label), " @%s%s%s%s%s ", b->connected == 1 ? "codex" : "claude",
                 *b->model ? "  " : "", b->model, b->effort ? " · " : "",
                 b->effort ? mw_effort_name(b->effort) : "");
        field(s, top, 4, w - 8, BRAND, label);
        target(s, UI_KEY, '@', top, 4, (int)strlen(label), 1);
    }
    input_line(s, &b->query, top + 1, b->check ? "Inspect a command without running it" :
               !home ? "Search manuals…" : w >= 52 ? "Ask a question or describe a task…" : "Ask a question…");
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
    int w = b->cols;
    int top = s->box;
    prompt(s, top, 1);
    int row = top + 4 + extra_rows(s);
    const char *hint = NULL;
    int end = row;
    if (b->paste_error) field(s, row, 4, w - 6, WARN, b->paste_error);
    else if (*b->message) field(s, row, 2, w, WARN, b->message);
    else if (b->starting && *b->query.text) hint = "F1 Help";
    else if (b->checking && !*b->query.text) hint = "Esc Back";
    else if (b->chatting) hint = !b->connected ? "Enter Choose an agent" :
        w >= 53 && mw_replies_count(b->replies) ? "Enter Send   ^V Preview   ^L Replies" : "Enter Send    ^V Preview";
    else if (b->suggested) {
        int left = (w - (int)strlen(b->suggested)) / 2 + 1;
        field(s, row, left, w, GOLD, b->suggested);
        hint = w >= 49 ? "^R review    Enter manual    @ ask" : "^R review   Enter manual";
        end += 2;
    } else if (*b->query.text && b->count) {
        const mw_match *m = &b->hits[b->selected].match;
        char label[256];
        snprintf(label, sizeof(label), "%s%s%s%s", m->topic, *m->section ? "(" : "", m->section, *m->section ? ")" : "");
        field(s, row, 4, w - 18, BRAND, label);
        snprintf(label, sizeof(label), "%d / %d%s", b->selected + 1, b->count, b->count == MW_UI_HITS ? "+" : "");
        field(s, row, w - 13, 11, MUTED, label);
        field(s, row + 1, 4, w - 6, PLAIN, m->description);
        hint = w >= 49 ? "↑↓ Select    Enter Open    ^P Menu" : "↑↓ Select   Enter Open";
        end += 3;
        target(s, UI_KEY, 13, row, 4, w - 6, 2);
    } else if (*b->query.text && !b->index_error) {
        field(s, row, 4, w - 6, MUTED, b->index.active ? "Searching…" : "No match. Press Enter to ask an AI agent.");
    } else if (b->index_error && !b->check)
        field(s, row, 2, w, MUTED, mw_catalog_size(b->catalog) ?
              "Using the previous index. F5 retries." : "Try an exact name or F5 to reload.");
    else if (!b->check && mw_replies_count(b->replies))
        hint = w >= 61 ? "/ search   @ agents   ^P commands   ^L Replies" : "/  @  ^P Menu  ^L Replies";
    else if (w < 51) hint = b->check ? "Tab search  @  ^P Menu" : "/ search  @  ^P Menu";
    else hint = b->check ? "Tab search   @ agents   ^P commands" : "/ search    @ agents    ^P commands";
    if (!hint) { hint = "F1 Help"; end += 2; }
    int divider = end <= b->rows && (end > row || !b->limited);
    compact_footer(s, end > b->rows ? b->rows : end, divider, hint);
}
static void commands(screen *s) {
    mw_browser *b = s->b;
    int w = b->cols, start = s->box + 4;
    int items[LAST_ACTION], count = 0, index = 0;
    for (int i = NEW_SEARCH; i < LAST_ACTION; i++) {
        if (!mw_action_match(b, (mw_action)i)) continue;
        if (i == (int)b->action) index = count;
        items[count++] = i;
    }
    char text[MW_UI_COLS + 16];
    snprintf(text, sizeof(text), " %d / %d ", count ? index + 1 : 0, count);
    int cells = (int)strlen(text);
    field(s, s->box, 4, 10, BRAND, " Commands ");
    field(s, s->box, w - cells - 2, cells, MUTED, text);
    input_line(s, &b->action_query, s->box + 1, "Filter commands…");
    if (!count) {
        field(s, start, 4, w - 6, MUTED, "No matching commands");
        compact_footer(s, start + 2, 1, "^U Clear   Esc Back");
        return;
    }
    int detail = b->rows - start >= 5 && w >= 50;
    int visible = b->rows - start - (detail ? 2 : 0);
    if (visible > count) visible = count;
    int first = index < visible ? 0 : index - visible + 1;
    int numbered = !*b->action_query.text;
    int track = compact_right(s);
    for (int j = 0; j < visible; j++) {
        int i = items[first + j], row = start + j;
        int active = first + j == index;
        const mw_action_info *item = &mw_actions[i];
        char prefix[4] = "";
        if (numbered) snprintf(prefix, sizeof(prefix), "%c  ", i <= 9 ? i + '0' : ' ');
        target(s, UI_COMMAND, i, row, 3, track - 3, 1);
        if (active) {
            int pad = track - 8 - (int)(strlen(prefix) + strlen(item->key));
            snprintf(text, sizeof(text), " ›  %s%-*s%s ", prefix, pad, item->name, item->key);
            field(s, row, 3, track - 3, ACTIVE, text);
        } else {
            if (numbered) field(s, row, 7, 3, MUTED, prefix);
            field(s, row, numbered ? 10 : 7, w - 19, PLAIN, item->name);
            int n = (int)strlen(item->key);
            field(s, row, track - 1 - n, n, MUTED, item->key);
        }
    }
    int end = start + visible;
    if (visible < count) indicator(s, UI_ACTION_BAR, track, start, visible, index, count - 1);
    if (detail) field(s, end + 1, 4, w - 6, MUTED, mw_actions[items[index]].detail);
    int row = end + (detail ? 2 : end < b->rows ? 1 : 0);
    compact_footer(s, row, !detail && row > end, w >= 50 ?
                   "↑↓ Select   Enter Choose   Esc Back" : "Enter Choose   Esc Back");
}
/* Reply targets map the cells in each visible row to the original text.
 * Keep the release separate from the press so a drag never copies the
 * whole command first. Include both endpoints and any combining marks. */
void mw_reply_pointer(mw_browser *b, int key, int x, int y) {
    mw_chat *c = &b->chat;
    if (c->stage != REPLIES && (c->stage != ANSWER || c->providers[c->selected].result != 1)) return;
    const char *body = c->display.text;
    mw_target t = b->drag;
    for (size_t i = 0; i < b->target_count; i++) {
        mw_target r = b->targets[i];
        if (r.kind != UI_REPLY) continue;
        t = r;
        if (r.row >= y) break;
    }
    int cells = y < t.row ? 0 : y > t.row ? t.width : x - t.col;
    if (cells < 0) cells = 0;
    if (cells >= t.width) cells = t.width - 1;
    size_t n = strlen(body);
    if ((size_t)t.value >= n) return;
    int width;
    size_t first = (size_t)t.value + fit(body + t.value, n - (size_t)t.value, cells, &width, 0);
    if (first >= n) return;
    /* A blank row marks a position between the surrounding line breaks. */
    size_t end = first;
    if (body[first] != '\n') {
        end += glyph(body + first, n - first, &width);
        end += fit(body + end, n - end, 0, &width, 0);
    }
    if (!text_selection(&b->click, key, x, y, body, first, &c->mark_start, &c->mark_end)) {
        if (key == MW_KEY_CLICK) {
            c->anchor = first;
            c->anchor_end = end;
            return;
        }
        c->mark_start = first < c->anchor ? first : c->anchor;
        c->mark_end = end > c->anchor_end ? end : c->anchor_end;
        /* Moving across a wide glyph can leave the byte offset unchanged. */
        if (key == MW_KEY_RELEASE && b->click.released) {
            c->mark_start = c->mark_end = 0;
            if (!mw_reply_kind(b)) return;
            c->mark_end = n;
        }
    }
    if (key != MW_KEY_RELEASE) return;
    if (c->mark_end <= n) mw_copy_text(c, body + c->mark_start, c->mark_end - c->mark_start);
}

static void reply_line(screen *s, size_t at, size_t n, int code) {
    static const ink syntax[] = {
        PLAIN, BRAND, FLAG, STRING, GOLD,
        [MW_HEADING] = BRAND, [MW_STRONG] = TITLE, [MW_INLINE] = GOLD,
        [MW_BULLET] = ACCENT, [MW_LITERAL] = FLAG, [MW_COLUMN] = PLAIN
    };
    mw_chat *c = &s->b->chat;
    const char *body = c->display.text;
    size_t start = at;
    ink last = PLAIN;
    for (size_t i = at; i < at + n; i++) {
        ink color = code && !s->b->color ? TITLE : syntax[c->display.styles[i]];
        if (i >= c->mark_start && i < c->mark_end) color = SELECTED;
        if (i == at || color != last) {
            if (i > start) put(s, body + start, i - start);
            if (!s->b->color && last == SELECTED) style(s, PLAIN);
            style(s, color);
            start = i;
            last = color;
        }
    }
    put(s, body + start, at + n - start);
    if (!s->b->color && last == SELECTED) style(s, PLAIN);
}
/* Continuations align with the words, not the bullet or shortcut key.
 * The indentation belongs to the screen and never enters the clipboard. */
static int hanging(const mw_response *d, size_t start, size_t n, int room) {
    if (!n) return 0;
    const unsigned char *style = d->styles + start;
    if (*style == MW_BULLET) return 2;
    const unsigned char *pad = memchr(style, MW_COLUMN, n);
    if (!pad) return 0;
    size_t i = (size_t)(pad - style);
    while (i < n && style[i] == MW_COLUMN) i++;
    int width;
    fit(d->text + start, i, room, &width, 0);
    return width <= room / 2 ? width : 0;
}
/* Use the same cell accounting for prompts, provider text and local
 * output. Only the exact text passed on stdin appears in the review body. */
static int chat_body(screen *s, const char *body, int top) {
    mw_chat *c = &s->b->chat;
    int answer = c->stage == REPLIES || (c->stage == ANSWER && c->providers[c->selected].result == 1);
    int kind = mw_reply_kind(s->b);
    int left = answer ? 9 : 4;
    int track = compact_right(s);
    int room = track - left - 1, height = s->b->rows - top - 1;
    c->page_size = height;
    int lines = 0;
    for (int draw = 0; draw <= 1; draw++) {
        int row = 0;
        const char *p = body;
        while (*p) {
            size_t n = strcspn(p, "\n");
            int indent = answer && !kind ? hanging(&c->display, (size_t)(p - body), n, room) : 0;
            int inset = 0;
            do {
                int width;
                size_t take = fit(p, n, room - inset, &width, 1);
                if (draw && row >= c->scroll && row - c->scroll < height) {
                    int y = top + row - c->scroll;
                    if (answer) {
                        const char *mark = row ? "│" : kind == REPLY_SCRIPT ? "λ" : kind ? "$" : "◆";
                        field(s, y, 4, 1, row ? RULE : kind == REPLY_COMMAND ? GOLD : ACCENT, mark);
                    }
                    position(s, y, left + inset);
                    if (answer) {
                        int used;
                        fit(p, take, room, &used, 0);
                        target(s, UI_REPLY, (int)(p - body), y, left + inset, take ? used : 1, 1);
                        reply_line(s, (size_t)(p - body), take, kind);
                    } else {
                        ink color = PLAIN;
                        if (c->stage == REVIEW && p == body) color = MUTED;
                        else if (c->stage == REVIEW && p > body && p[-1] == '\n' && *p == '@') color = BRAND;
                        style(s, color);
                        put(s, p, take);
                    }
                }
                row++; p += take; n -= take;
                inset = indent;
                if (!take) break;
            } while (n);
            if (*p == '\n') p++;
        }
        lines = row;
        c->maximum = row > height ? row - height : 0;
        if (c->scroll > c->maximum) c->scroll = c->maximum;
    }
    indicator(s, UI_SCROLL_BAR, track, top, height, c->scroll, c->maximum);
    s->join_rails = answer && c->maximum && height > 1;
    return top + (lines < height ? lines : height) + 1;
}
/* The cursor is a band, the check marks the current connection. They
 * stay independent while the user explores other models or effort levels. */
static void provider_row(screen *s, int row, const mw_option *o, int focus) {
    mw_chat *c = &s->b->chat;
    int track = compact_right(s), p = o->backend, count = c->models[p].count;
    int ready = *c->providers[p].path != 0;
    char name[32], status[32];
    snprintf(name, sizeof(name), "@%s", o->provider);
    if (!ready) snprintf(status, sizeof(status), "CLI not installed");
    else if (*c->filter.text)
        snprintf(status, sizeof(status), "%d match%s", c->matching[p], c->matching[p] == 1 ? "" : "es");
    else if (!count) snprintf(status, sizeof(status), "Default only");
    else snprintf(status, sizeof(status), "%d model%s", count, count == 1 ? "" : "s");
    int len = (int)strlen(status), right = track - len - 1;
    if (focus) field(s, row, 3, track - 3, ACTIVE, "");
    field(s, row, 4, 1, focus ? EMPHASIS : ACCENT, ready && mw_expanded(c, p) ? "▾" : "▸");
    field(s, row, 6, (int)strlen(name), focus ? ACTIVE : ready ? TITLE : MUTED, name);
    int left = 7 + (int)strlen(name);
    if (s->b->connected == p + 1) {
        field(s, row, left, 1, focus ? EMPHASIS : ACCENT, "✓");
        left += 2;
    }
    if (!focus && left < right - 1) {
        position(s, row, left);
        style(s, RULE);
        for (int i = left; i < right - 1; i++) control(s, "─");
    }
    field(s, row, right, len, focus ? SUBTITLE : MUTED, status);
}
static void model_row(screen *s, int row, int i, const mw_option *o) {
    mw_chat *c = &s->b->chat;
    int w = s->b->cols, focus = i == c->choice, index = c->visible[i];
    int last = i + 1 == c->choices || !c->options[c->visible[i + 1]].id;
    int current = s->b->connected == o->backend + 1 && !strcmp(o->id, s->b->model);
    int track = compact_right(s), right = track - 1;
    if (focus) field(s, row, 3, track - 3, ACTIVE, "");
    field(s, row, 4, 1, focus ? ACTIVE : RULE, last ? "╰" : "│");
    if (focus || current)
        field(s, row, 6, 1, focus ? EMPHASIS : ACCENT, current ? "✓" : "›");
    if (mw_levels(c, index) != 1) {
        const char *level = mw_effort_name(c->level[index]);
        char effort[32];
        if (focus) snprintf(effort, sizeof(effort), w >= 52 ? "Effort  %s" : "%s", level ? level : "default");
        else snprintf(effort, sizeof(effort), "%s", level ? level : "···");
        int len = !level && !focus ? 3 : (int)strlen(effort);
        field(s, row, right - len, len, focus ? EMPHASIS : level ? GOLD : RULE, effort);
        target(s, UI_EFFORT, i, row, right - len - 1, len + 2, 1);
        right -= len + 2;
    }
    field(s, row, 8, right - 8, focus ? ACTIVE : current ? BRAND : *o->id ? PLAIN : MUTED, o->label);
}
static void picker(screen *s) {
    mw_browser *b = s->b;
    mw_chat *c = &b->chat;
    int w = b->cols, h = b->rows, top = s->box, start = top + 4;
    field(s, top, 4, 17, BRAND, " Choose an agent ");
    input_line(s, &c->filter, top + 1, "Search models or providers…");
    field(s, top + 2, w - 25, 22, MUTED, " Uses CLI permissions ");
    /* Reserve the same number of rows while filtering or folding a group. */
    int visible = h - start - 1;
    if (visible > c->total + 2) visible = c->total + 2;
    c->page_size = visible;
    int first = c->choice - visible / 2;
    if (first > c->choices - visible) first = c->choices - visible;
    if (first < 0) first = 0;
    const mw_option *focus = c->choices ? &c->options[c->visible[c->choice]] : NULL;
    int header = focus && !focus->id;
    int opened = header && mw_expanded(c, focus->backend) && *c->providers[focus->backend].path;
    int can_adjust = focus && !header && mw_levels(c, c->visible[c->choice]) != 1;
    if (!focus) field(s, start, 4, w - 6, MUTED, "No matches");
    if (focus && c->choices > visible) {
        const mw_option *leading = &c->options[c->visible[first]];
        int clipped = leading->id && leading->backend == focus->backend;
        char label[48];
        int len;
        if (clipped)
            len = snprintf(label, sizeof(label), w >= 55 ? " @%s  %d / %d " : " @%s ",
                           focus->provider, c->choice + 1, c->choices);
        else len = snprintf(label, sizeof(label), " %d / %d ", c->choice + 1, c->choices);
        field(s, top, w - len - 3, len, MUTED, label);
        indicator(s, UI_MODEL_BAR, compact_right(s), start, visible, c->choice, c->choices - 1);
    }
    for (int i = first; i < first + visible && i < c->choices; i++) {
        const mw_option *o = &c->options[c->visible[i]];
        int row = start + i - first;
        target(s, UI_MODEL, i, row, 3, compact_right(s) - 3, 1);
        if (!o->id) provider_row(s, row, o, i == c->choice);
        else model_row(s, row, i, o);
    }
    int end = start + visible + 1;
    const char *action = header ? (opened ? "Collapse" : "Expand") :
                         c->submit == WAITING ? "Send" : c->submit == REVIEW ? "Preview" : "Choose";
    char hints[80];
    if (!c->choices) snprintf(hints, sizeof(hints), "^U Clear   Esc Back");
    else snprintf(hints, sizeof(hints), "%sEnter %s%s   Esc Back",
                  w < 53 || (can_adjust && w < 64) ? "" : "↑↓ Select   ",
                  action, can_adjust && w >= 52 ? "   Tab Effort" : "");
    compact_footer(s, end, !*c->note, hints);
    if (*c->note) field(s, end - 1, 4, w - 6, WARN, c->note);
    else if (focus && focus->id && *focus->id && strcasecmp(focus->id, focus->label)) {
        char id[80];
        int len = snprintf(id, sizeof(id), " %s ", focus->id);
        field(s, end - 1, 7, len < w - 10 ? len : w - 10, MUTED, id);
    }
}
static void working(screen *s) {
    static const char *const pulse[] = {"▂▄▆", "▄▆█", "▆█▆", "█▆▄", "▆▄▂", "▄▂▄"};
    uint64_t tick = s->b->chat.tick;
    unsigned long long seconds = tick / 8;
    char text[80], elapsed[40];
    if (seconds >= 3600)
        snprintf(elapsed, sizeof(elapsed), "%lluh %02llum %02llus", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else if (seconds >= 60)
        snprintf(elapsed, sizeof(elapsed), "%llum %02llus", seconds / 60, seconds % 60);
    else snprintf(elapsed, sizeof(elapsed), "%llus", seconds);
    snprintf(text, sizeof(text), "%s  Working  ·  %s", pulse[tick % 6], elapsed);
    field(s, s->box + 4, 4, s->b->cols - 6, BRAND, text);
}
/* Every hint has a matching hit box. Omit optional actions as a unit
 * when the terminal is narrow. Leave space for feedback beside Quit. */
static void chat_footer(screen *s, int row) {
    mw_chat *c = &s->b->chat;
    int w = s->b->cols;
    compact_footer(s, row, !*c->note, NULL);
    if (*c->note) field(s, row - 1, 4, w - 6, WARN, c->note);
    int answer = c->stage == ANSWER, reply = answer && !*c->question.text;
    int code = answer && mw_code_reply(c);
    int paged = answer && c->providers[c->selected].parts > 1;
    const char *hints[6];
    int n = 0;
    int history = mw_replies_count(s->b->replies) != 0;
    if (reply) hints[n++] = paged ? "^Y Copy part" : "^Y Copy";
    else hints[n++] = "Enter Send";
    if (history && (!code || !reply || w < 49)) hints[n++] = "^L Replies";
    if (reply && code) {
        hints[n++] = c->script ? "Esc Back" : "^T Check";
        int review = *c->command && mw_action_program(c->command);
        if (review && w >= 61) hints[n++] = "^R Review";
        if (history && w >= 49) hints[n++] = "^L Replies";
        if (review && w < 61) hints[n++] = "^R Review";
    } else {
        if (reply && paged) hints[n++] = "PgUp/Dn Scroll";
        if (reply) hints[n++] = "Esc Back";
        if (!reply && answer) hints[n++] = paged ? "^Y Copy part" : "^Y Copy";
        if (!reply && w >= (code ? 62 : 56)) hints[n++] = "^V Preview";
        hints[n++] = c->include ? "Tab Excerpt on" : "Tab Excerpt off";
    }
    int col = 4, stop = w - 11;
    int copied = c->copy_until > 0 && !mw_selected(&c->question);
    if (copied) {
        stop -= 17;
        field(s, row, stop + 2, 14, ACCENT, "Copy requested");
    }
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(hints[i]);
        if (col + len > stop) continue;
        shortcuts(s, row, col, len, hints[i]);
        col += len + 3;
    }
    int width = reply ? 6 : 8;
    if (!copied && col + width <= stop) {
        field(s, row, stop - width, width, MUTED, reply ? "↑ Edit" : "^P Agent");
        target(s, UI_KEY, reply ? MW_KEY_UP : 16, row, stop - width, width, 1);
    }
}
static void saved_reply(screen *s) {
    mw_browser *b = s->b;
    mw_chat *c = &b->chat;
    const mw_saved_reply *r = &b->saved;
    int w = b->cols, box = s->box, top = box + 4;
    size_t count = mw_replies_count(b->replies);
    char index[56], part[56];
    int size = snprintf(index, sizeof(index), " %zu / %zu ", r->number, count);
    int x = w - size - 6;
    field(s, box, 4, 9, BRAND, " Replies ");
    field(s, box, x, size, TITLE, index);
    field(s, box, x - 2, 2, r->number > 1 ? ACCENT : RULE, " ‹");
    field(s, box, x + size, 2, r->number < count ? ACCENT : RULE, "› ");
    target(s, UI_KEY, MW_KEY_LEFT, box, x - 2, 3, 1);
    target(s, UI_KEY, MW_KEY_RIGHT, box, x + size - 1, 3, 1);
    field(s, box + 1, 4, 1, GOLD, "›");
    field(s, box + 1, 6, w - 9, TITLE, r->question);
    const char *detail = r->reference;
    if (r->parts > 1) {
        snprintf(part, sizeof(part), "Part %zu/%zu", r->part, r->parts);
        detail = part;
    }
    int width;
    fit(detail, strlen(detail), MW_UI_COLS, &width, 0);
    if (width > w / 2) width = 0;
    field(s, top, 4, w - 8 - width, BRAND, r->label);
    if (width) field(s, top, w - width - 2, width, MUTED, detail);
    top += b->rows - top >= 5 ? 2 : 1;
    int end = chat_body(s, c->display.text, top);
    compact_footer(s, end, !*c->note, NULL);
    if (*c->note) field(s, end - 1, 4, w - 6, WARN, c->note);
    const char *copy = r->parts > 1 ? "^Y Copy part" : "^Y Copy";
    if (c->copy_until > 0) field(s, end, 4, 14, ACCENT, "Copy requested");
    else shortcuts(s, end, 4, 12, copy);
    if (w >= 51) shortcuts(s, end, 20, 10, "←→ Browse");
    if (w >= 69 && (c->maximum || r->parts > 1)) shortcuts(s, end, 33, 14, "PgUp/Dn Scroll");
    shortcuts(s, end, w - 19, 8, "Esc Back");
}
/* The first preview shows what will be shared, without repeating the
 * question or printing a local filesystem path. Ctrl-V reveals every byte
 * of the prompt in the scrollable view. */
static void summary_view(screen *s, const char *destination, int top, int draft) {
    mw_chat *c = &s->b->chat;
    int w = s->b->cols, h = s->b->rows;
    int turns = 0;
    for (int i = c->revising; i < 3; i++) if (*c->previous[i]) turns++;
    char history[32];
    if (turns) snprintf(history, sizeof(history), "%d prior exchange%s", turns, turns == 1 ? "" : "s");
    else snprintf(history, sizeof(history), "New conversation");
    c->page_size = c->maximum = c->scroll = 0;
    field(s, top, 4, 8, MUTED, "Agent");
    /* Keep effort visible even if the model name needs an ellipsis. */
    const char *effort = mw_effort_name(c->providers[c->selected].effort);
    if (effort && strlen(destination) > (size_t)(w - 15)) {
        int n = (int)strlen(effort);
        field(s, top, 14, w - 17 - n, BRAND, destination);
        field(s, top, w - 2 - n, n, BRAND, effort);
    } else field(s, top, 14, w - 16, BRAND, destination);
    field(s, top + 1, 4, 8, MUTED, "Excerpt");
    const char *manual = !c->include ? "Off" : draft ? "No match" : "On · match on send";
    field(s, top + 1, 14, w - 16, *c->reference ? ACCENT : PLAIN,
          *c->reference ? c->reference : manual);
    field(s, top + 2, 4, 8, MUTED, "History");
    field(s, top + 2, 14, w - 16, PLAIN, history);
    int detail = top + 4 < h;
    if (detail) {
        field(s, top + 3, 4, 8, MUTED, "Access");
        field(s, top + 3, 14, w - 16, PLAIN, w >= 50 ? "CLI permissions in this folder" : "CLI permissions");
    }
    int end = detail ? top + 5 : h;
    compact_footer(s, end, end > top + 3 + detail,
                   !draft ? "^V Instructions  Esc Back" : w >= 55 ?
                   "Enter Send    ^V Full prompt    Esc Edit" : "Enter Send  ^V  Esc Edit");
}
static void chat(screen *s) {
    mw_browser *b = s->b;
    mw_chat *c = &b->chat;
    mw_agent *a = &c->providers[c->selected];
    int w = b->cols;
    const char *hint = "Esc back";
    if (c->stage == REPLIES) { saved_reply(s); return; }
    if (c->stage == PICK) {
        picker(s);
        return;
    }
    char destination[96];
    mw_agent_label(c, destination, sizeof(destination));
    int box = s->box, top = box + 4 + extra_rows(s), end;
    if (c->stage == QUESTION || (c->stage == ANSWER && a->result == 1)) {
        char label[100];
        snprintf(label, sizeof(label), " %s ", destination);
        field(s, box, 4, w - 8, BRAND, label);
        target(s, UI_KEY, 16, box, 4, (int)strlen(label), 1);
        input_line(s, &c->question, box + 1, *c->previous[0] ? "Follow up…" : "Ask a question…");
        if (c->stage == ANSWER) {
            /* Keep both the question and its answer outside the editable
             * field, including while composing the next turn. */
            char part[64];
            const char *reference = c->reference;
            if (a->parts > 1) {
                snprintf(part, sizeof(part), "Part %zu/%zu", a->part, a->parts);
                reference = part;
            }
            int ref;
            fit(reference, strlen(reference), MW_UI_COLS, &ref, 0);
            if (ref > w / 2) ref = 0;
            field(s, top, 4, 3, MUTED, "You");
            field(s, top, 9, w - 13 - ref, MUTED, c->sent.text);
            if (ref) field(s, top, w - ref - 2, ref, ACCENT, reference);
            if (!*c->question.text) target(s, UI_DRAFT, 0, top, 4, w - 8 - ref, 1);
            top += b->rows - top >= 5 ? 2 : 1;
            end = chat_body(s, c->display.text, top);
            chat_footer(s, end);
            return;
        }
        int excerpt = c->include && (b->view == READER || b->search_only || b->listing);
        if (excerpt) field(s, top, 4, w - 6, MUTED, "Includes up to 12 lines from this manual");
        chat_footer(s, excerpt ? top + 2 : top + 1);
        return;
    } else {
        const char *title, *body, *summary;
        char expanded[MW_AGENT_INPUT + MW_AGENT_PATH + 128];
        int draft = c->stage == REVIEW && mw_has_question(c->question.text);
        if (c->stage == REVIEW) {
            title = draft ? "Review before sending" : "Agent preview";
            summary = draft ? c->question.text : "No question yet";
            snprintf(expanded, sizeof(expanded), "%s\n%s\n\n%s", a->path, destination, c->prompt);
            body = expanded;
            hint = !draft ? "^V Summary    Esc Back" : w >= 49 ? "Enter Send   ^V Summary   Esc Edit" : "Enter Send  ^V  Esc Edit";
        } else if (c->stage == WAITING || c->stage == LOOKUP) {
            char label[100];
            snprintf(label, sizeof(label), " %s ", destination);
            field(s, box, 4, w - 8, BRAND, label);
            field(s, box + 1, 4, 1, GOLD, "›");
            field(s, box + 1, 6, w - 9, MUTED, c->stage == LOOKUP ? "Reading manuals…" : "Waiting for reply…");
            working(s);
            if (*c->reference && w >= 56) {
                int width = w >= 65 ? 26 : w - 39;
                field(s, top, w - width - 3, width, MUTED, c->reference);
            }
            compact_footer(s, top + 2, 1, "Esc Cancel");
            return;
        } else if (c->stage == ANSWER) {
            title = "Agent failed";
            summary = c->question.text;
            body = a->answer;
            hint = "Enter Edit    Esc Back";
        } else if (c->stage == REVIEW_RUN) {
            title = "Review local command";
            summary = c->command;
            body = c->prompt;
            hint = c->copy_until > 0 ? (w >= 52 ? "Enter Run   Copy requested   Esc Back" : "Copy requested  Esc Back") :
                   w >= 47 ? "Enter Run    ^Y Copy    Esc Back" : "Enter Run  ^Y  Esc Back";
        } else if (c->stage == RUNNING) {
            title = "Running locally…"; summary = c->command; body = ""; hint = "Esc Cancel";
        } else {
            title = c->local.result == 1 ? "Local result" : "Local action failed";
            summary = c->command;
            body = *c->local.answer ? c->local.answer : "Done. No output.";
        }
        char label[100];
        snprintf(label, sizeof(label), " %s ", title);
        field(s, box, 4, w - 8, BRAND, label);
        if (draft && !c->full) wrapped_input(s, &c->question, box + 1, 1);
        else {
            field(s, box + 1, 4, 1, GOLD, "›");
            field(s, box + 1, 6, w - 9, TITLE, summary);
            if (c->stage == ANSWER || c->stage == REVIEW)
                target(s, UI_DRAFT, 1, box + 1, 6, w - 8, 1);
        }
        if (c->stage == REVIEW && !c->full) {
            summary_view(s, destination, top, draft);
            return;
        }
        end = chat_body(s, body, top);
    }
    if (*c->note) field(s, end - 1, 4, w - 6, WARN, c->note);
    compact_footer(s, end, !*c->note, hint);
}
static void header(screen *s) {
    mw_browser *b = s->b;
    int width = b->cols;
    if (b->view == BROWSE && !b->help) { prompt(s, 1, 0); return; }
    field(s, 1, 2, 10, BRAND, " Manwise ");
    field(s, 1, 12, 1, RULE, "·");
    target(s, UI_KEY, 14, 1, 3, 7, 1);
    if (b->help) {
        field(s, 1, 14, width, ACCENT, "Keyboard shortcuts");
        field(s, 3, 3, width, TITLE, width >= 60 ?
              "Find a manual, check an option, or read the source lines." : "Find a manual or check an option.");
    } else if (b->view == PINS) {
        field(s, 1, 14, width, ACCENT, "Pinned lines");
        field(s, 3, 3, width, TITLE, "Saved for this session");
    } else {
        char buf[384];
        const char *section = mw_ui_str(b->page, "section");
        if (!*section) section = b->section;
        snprintf(buf, sizeof(buf), "%s%s%s%s", b->topic, *section ? "(" : "", section, *section ? ")" : "");
        field(s, 1, 15, width - 30, TITLE, buf);
        field(s, 1, width - 13, 12, MUTED, mw_ui_str(b->page, "source_trust"));
        if (b->view == LINKS) field(s, 3, 3, width, TITLE, "Related manuals");
        else if (b->view == FIND)
            input_line(s, &b->find, 3, width >= 41 ? "Find literal text in this manual" : "Find in this manual");
        else if (b->view == READER) {
            snprintf(buf, sizeof(buf), "Line %d of %d", b->top, b->total);
            field(s, 3, 3, 24, TITLE, b->total ? buf : b->job ? "Opening manual…" : "Manual unavailable");
            if (b->matches) {
                snprintf(buf, sizeof(buf), "Match %d/%d%s   %s", b->occurrence + 1, b->matches, b->more ? "+" : "", b->phrase);
                field(s, 3, 28, width, MARK, buf);
            } else if (!b->trail_count && b->focus && b->count && b->focus == b->hits[b->selected].line && b->hits[b->selected].suggestion) {
                snprintf(buf, sizeof(buf), "Suggested spelling   %s", b->hits[b->selected].suggestion);
                field(s, 3, 28, width, WARN, buf);
            } else {
                const char *path = mw_ui_str(b->page, "source"), *file = strrchr(path, '/');
                if (file && strlen(path) > (size_t)(width - 30)) path = file + 1;
                field(s, 3, 28, width, MUTED, path);
                target(s, UI_KEY, 's', 3, 28, (int)strlen(path), 1);
            }
        } else field(s, 3, 3, width, TITLE, b->view == SOURCE ? "Manual source" : b->view == OUTLINE ? "Sections" : "Options and terms");
    }
    rule(s, 4);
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
    int width = b->cols - col - 2, bottom = b->rows - 2;
    int first = row, height = bottom - row + 1;
    if (!b->page) {
        const char *label = b->job || b->due > 0 ? "Reading manual…" : "No preview available";
        if (!*b->message) field(s, row, col, width, MUTED, label);
        return;
    }
    int line = mw_ui_num(b->page, "start_line");
    const char *text = mw_ui_str(b->page, "text");
    int gutter = preview ? 0 : b->total > 99999 ? 9 : b->total > 999 ? 7 : 5;
    if (height < 1) return;
    /* A drag to the end must fit the last screenful of wrapped rows.
     * Count those rows with exactly the same wrapping used for drawing. */
    int align = b->align_bottom && !b->job && mw_ui_num(b->page, "end_line") == b->total;
    int top = align ? b->total + 1 : b->top;
    /* Keep the last viewport of visual row positions. Page Up reverses
     * Page Down even when one logical line fills several screen rows. */
    struct { int line, wrap; } history[MW_UI_ROWS];
    int before = 0;
    /* Never jump over rows outside the loaded excerpt when paging up. */
    b->back_line = line;
    b->back_wrap = b->page_line = b->page_wrap = b->prev_wrap = b->last_wrap = 0;
    for (; *text && row <= bottom; line++) {
        size_t len = strcspn(text, "\n");
        const char *p = text;
        text += len;
        if (*text) text++;
        if (line < top - height) continue;
        if (!preview && width - gutter < 100) {
            size_t indent = strspn(p, " "), trim = indent > 4 ? indent - 4 : 0;
            if (trim > len) trim = len;
            p += trim; len -= trim;
        }
        if (preview) {
            /* Retain hanging indents on wide previews. Drop the repeated
             * running title at the edges of a formatted page header. */
            size_t indent = strspn(p, " ");
            size_t trim = width < 94 || indent <= 5 ? indent : 5;
            if (trim > len) trim = len;
            p += trim; len -= trim;
            if (line == 1) {
                size_t n = strcspn(p, " \n");
                if (n && len > 2 * n + 4 && p[n - 1] == ')' && p[n] == ' ' &&
                    !memcmp(p, p + len - n, n)) {
                    p += n; len -= 2 * n;
                    while (len && *p == ' ') { p++; len--; }
                    while (len && p[len - 1] == ' ') len--;
                }
            }
        }
        char logical[MW_LINE_BYTES + 1];
        if (len > MW_LINE_BYTES) len = MW_LINE_BYTES;
        memcpy(logical, p, len); logical[len] = 0;
        ink color = line == b->focus ? MARK : heading(logical) ? BRAND : PLAIN;
        size_t at = 0;
        int wrap = 0;
        do {
            int cells;
            size_t bytes = fit(logical + at, len - at, width - gutter, &cells, 1);
            if (line == top - 1) b->prev_wrap = wrap;
            else if (line == top) b->last_wrap = wrap;
            if (line < top || (line == top && wrap < b->wrap)) {
                history[before % height].line = line;
                history[before % height].wrap = wrap;
                before++;
            } else {
                if (row > bottom) { b->page_line = line; b->page_wrap = wrap; break; }
                if (!preview && !wrap) {
                    char number[24];
                    snprintf(number, sizeof(number), "%*d", gutter - 2, line);
                    field(s, row, col, gutter - 1, line == b->focus ? MARK : MUTED, number);
                }
                if (preview) target(s, UI_PASSAGE, line, row, col, width, 1);
                position(s, row, col + gutter); style(s, color);
                put(s, logical + at, bytes);
                row++;
            }
            at += bytes; wrap++;
            if (!bytes) break;
        } while (at < len);
    }
    if (!b->page_line && line <= b->total) b->page_line = line;
    if (before >= height) {
        b->back_line = history[before % height].line;
        b->back_wrap = history[before % height].wrap;
    }
    if (align) {
        b->top = b->back_line;
        b->wrap = b->back_wrap;
        return;
    }
    int offset = b->top - 1 + b->wrap;
    int below = b->page_line ? b->total - b->page_line + 1 : 0;
    if (b->view != FIND) indicator(s, UI_PAGE_BAR, b->cols - 1, first, height, offset, offset + below);
}
static void reader_footer(screen *s) {
    int w = s->b->cols;
    if (s->b->view == FIND) footer(s, w >= 44 ? "Enter Find   Esc Cancel" : "Enter  Esc Cancel");
    else if (w >= 101) footer(s, "/ Find  @ Ask  o Outline  t Terms  r Related  m Pin  ^G Pins  s Source  Esc Back");
    else if (w >= 75) footer(s, "/ Find  o Outline  t Terms  r Related  m Pin  Esc Back");
    else if (w >= 53) footer(s, "/ Find  r Links  m Pin  Esc Back");
    else footer(s, "/ Find  Esc Back");
}
static void help(screen *s) {
    static const char *const keys[][2] = {
        {"Type", "Chat or describe a task, e.g. show hidden files by size"},
        {"/   @", "Search manuals / choose a connected AI agent"},
        {"Enter / Ctrl-V", "Send a question / preview it first"},
        {"Ctrl-R", "Review a suggested local command before running"},
        {"Ctrl-L", "Browse AI agent replies with Left and Right"},
        {"Ctrl-Y / Ctrl-T", "Copy a reply / check a command's flags"},
        {"Click / drag", "Copy a command / copy selected text"},
        {"Double-click", "Select a word, then drag by whole words"},
        {"Triple-click", "Select the entire draft or a reply line"},
        {"F2   F3   F4", "Load an example into the search box"},
        {"printf(3)", "Limit a lookup to a section, or type 3 printf"},
        {"curl --max-tiem", "Look up a proposed flag and its closest spelling"},
        {"Tab", "Switch between manuals and command checking"},
        {"Wheel / trackpad", "Scroll the list or preview under the pointer"},
        {"PgUp PgDn", "Page through the preview without leaving search"},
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
    int stride = b->cols < 79 ? 3 : 1;
    b->scroll_max = count * stride - (b->rows - 6);
    if (b->scroll_max < 0) b->scroll_max = 0;
    if (b->scroll > b->scroll_max) b->scroll = b->scroll_max;
    for (int i = 0; i < count; i++) {
        int row = 5 + stride * i - b->scroll;
        if (row >= 5 && row <= b->rows - 2) field(s, row, 3, 18, ACCENT, keys[i][0]);
        if (stride == 1) {
            if (row >= 5 && row <= b->rows - 2) field(s, row, 22, b->cols - 24, PLAIN, keys[i][1]);
        } else {
            const char *p = keys[i][1];
            for (int j = 1; *p && j < stride; j++) {
                int cells;
                size_t n = fit(p, strlen(p), b->cols - 6, &cells, 1);
                if (row + j >= 5 && row + j <= b->rows - 2) {
                    position(s, row + j, 4); style(s, PLAIN); put(s, p, n);
                }
                p += n;
            }
        }
    }
    indicator(s, UI_SCROLL_BAR, b->cols - 1, 5, b->rows - 6, b->scroll, b->scroll_max);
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
/* Keep the title and description on one hit target. Separate the manual
 * section so a long title can never push the section out of view. */
static void result_row(screen *s, int i, int row, int pane, int stride) {
    mw_browser *b = s->b;
    const mw_hit *hit = &b->hits[i];
    int focus = i == b->selected;
    char text[512], suffix[24];
    const char *name = hit->match.topic, *description = hit->match.description;
    const char *section = hit->match.section;
    int right = pane - 1;
    target(s, UI_RESULT, i, row, 2, pane - 3, stride);
    if (b->preview_only) return;
    if (focus) {
        field(s, row, 2, 2, ACTIVE, b->color ? "▌ " : "› ");
        if (stride == 2) field(s, row + 1, 2, 2, ACTIVE, b->color ? "▌ " : "  ");
    }
    if (b->check) {
        snprintf(text, sizeof(text), "%s  %s", description, mw_ui_str(hit->option, "option"));
        name = text;
    } else if (*section) {
        int len = snprintf(suffix, sizeof(suffix), " (%s)", section);
        if (len <= pane - 12) {
            right -= len;
            field(s, row, right, len, focus ? EMPHASIS : MUTED, suffix);
        }
    }
    field(s, row, 4, right - 4, focus ? ACTIVE : TITLE, name);
    if (stride == 1) return;
    if (b->check) {
        const char *verdict = mw_ui_str(hit->option, "status");
        if (!strcmp(verdict, "not_found")) verdict = "not found";
        else if (!strcmp(verdict, "not_checked")) verdict = "not checked";
        else if (!strcmp(verdict, "no_manual")) verdict = "no manual";
        snprintf(text, sizeof(text), "%s%s%s", verdict, hit->suggestion ? " → " : "",
                 hit->suggestion ? hit->suggestion : "");
        description = text;
    }
    ink color = hit->suggestion ? (focus ? EMPHASIS : WARN) : focus ? SUBTITLE : MUTED;
    field(s, row + 1, 4, pane - 5, color, description);
}
static void results(screen *s) {
    mw_browser *b = s->b;
    int split = b->cols >= 76 && b->rows >= 12;
    int pane = split ? b->cols / 3 : b->cols - 1;
    if (split && pane > 42) pane = 42;
    int height = b->rows - 7, stride = height > 4 || b->check ? 2 : 1, shown = height / stride;
    int first = b->selected - shown / 2;
    if (first + shown > b->count) first = b->count - shown;
    if (first < 0) first = 0;
    char buf[512];
    if (!b->count) {
        if (!*b->query.text) tips(s);
        else {
            const char *msg = b->check ? (b->command ? "No command could be checked" : "Checking command…") :
                b->index.active ? "Searching the local index…" : "No matching manuals";
            if (!*b->message) field(s, 6, 3, b->cols, TITLE, msg);
            field(s, 8, 3, b->cols, MUTED, b->check ? "Use a command with literal options. Nothing runs." :
                b->search_only ? "Try a shorter topic or @ to ask an AI agent." :
                "Try a shorter topic or press Enter to choose an AI agent.");
        }
    } else {
        if (!b->preview_only) {
            int n = snprintf(buf, sizeof(buf), "%d / %d%s", b->selected + 1, b->count,
                             b->count == MW_UI_HITS ? "+" : "");
            field(s, 5, 4, pane - n - 7, BRAND, b->check ? "Checks" : *b->query.text ? "Results" : "Browse");
            field(s, 5, pane - n - 2, n, MUTED, buf);
        }
        if (b->count > shown) indicator(s, UI_RESULTS_BAR, pane, 6, height, b->selected, b->count - 1);
        else if (split && !b->preview_only) {
            for (int y = 6; y < 6 + height; y++) field(s, y, pane, 1, RULE, "│");
        }
        for (int i = first; i < first + shown && i < b->count; i++)
            result_row(s, i, 6 + stride * (i - first), pane, stride);
        if (split) {
            b->split_col = s->dx + pane;
            int left = pane + 3, room = b->cols - left;
            const mw_hit *h = &b->hits[b->selected];
            const char *section = b->page ? mw_ui_str(b->page, "section") : h->match.section;
            snprintf(buf, sizeof(buf), "%s%s%s%s   %s", h->match.topic, *section ? "(" : "", section,
                     *section ? ")" : "", mw_ui_str(b->page, "source_trust"));
            char progress[48] = "";
            if (b->page) snprintf(progress, sizeof(progress), "Line %d / %d", b->top, b->total);
            int length = (int)strlen(progress);
            field(s, 5, left, room - length - 3, TITLE, buf);
            field(s, 5, b->cols - length - 2, length, MUTED, progress);
            int row = 6;
            if (b->check && h->suggestion) {
                snprintf(buf, sizeof(buf), "Closest spelling   %s", h->suggestion);
                field(s, row++, left, room - 2, WARN, buf);
            }
            page_body(s, row, left, 1);
        }
    }
    if (b->check) {
        const cJSON *c = b->command;
        int incomplete = cJSON_IsTrue(mw_get(c, "truncated")) || cJSON_GetArraySize(mw_get(c, "not_analysed"));
        field(s, b->rows - 1, 2, b->cols, incomplete ? WARN : MUTED,
              incomplete ? "Partial check. Some command text could not be analysed." :
                           "Manual evidence only. Checking does not run the command.");
    } else if (b->index_error) {
        snprintf(buf, sizeof(buf), "%s. %s", b->index_error,
                 mw_catalog_size(b->catalog) ? "Showing the previous index. F5 retries." : "Try an exact name or F5 to reload.");
        field(s, b->rows - 1, 2, b->cols, WARN, buf);
    }
    else if (b->index.active) field(s, b->rows - 1, 2, b->cols, MUTED, "Indexing local manuals…  Exact names are ready now.");
    else rule(s, b->rows - 1);
    if (b->checking) {
        footer(s, b->cols >= 80 ? "Esc Back   ↑↓ Select   PgUp/Dn Scroll   Enter Open" :
                  b->cols >= 54 ? "Esc Back   ↑↓ Select   Enter Open" : "Esc Back");
        return;
    }
    footer(s, split ? b->cols >= 94 ?
           "↑↓ Select   PgUp/Dn Scroll   Enter Open   @ Ask   Tab Switch   ^U Clear" :
           "↑↓ Select  PgUp/Dn Scroll  Enter Open  @ Ask" :
           b->cols >= 56 ? "↑↓ Select  Enter Open  Tab Switch" : "↑↓ Move  Enter Open");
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
        target(s, UI_CHOICE, i, 5 + i - first, 2, b->cols - 4, 1);
        field(s, 5 + i - first, 2, b->cols - 4, i == b->choice ? SELECTED : PLAIN, buf);
    }
    indicator(s, UI_MENU_BAR, b->cols - 1, 5, taken, first, count - taken);
    footer(s, b->cols >= 67 ? "↑↓ Select   Enter Jump   Tab Switch   Esc Back" :
              b->cols >= 53 ? "Enter Jump  Tab Switch  Esc Back" : "Enter  Tab  Esc");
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
        target(s, UI_CHOICE, i, 5 + i - first, 2, b->cols - 4, 1);
        field(s, 5 + i - first, 2, b->cols - 4, i == b->choice ? SELECTED : PLAIN, buf);
    }
    indicator(s, UI_MENU_BAR, b->cols - 1, 5, shown, first, n - shown);
    if (!pins && b->links.truncated) field(s, b->rows - 1, 2, b->cols, WARN, "Reference list truncated.");
    if (pins) footer(s, b->cols >= 51 ? "Enter Open  d Remove  Esc Back" : "Enter  d  Esc Back");
    else footer(s, b->cols >= 43 ? "Enter Follow  Esc Back" : "Enter  Esc Back");
}
static void provenance(screen *s) {
    const cJSON *page = s->b->page;
    static const char *const fields[][2] = {{"Host","os"},{"OS release","os_release"},{"Trust","source_trust"},
        {"Source","source"},{"Resolved","source_real"},{"Source SHA256","source_sha256"},{"Text SHA256","text_sha256"},{"Footer","footer"}};
    mw_browser *b = s->b;
    int width = b->cols - 5;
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
    indicator(s, UI_SCROLL_BAR, b->cols - 1, 5, b->rows - 6, b->scroll, b->scroll_max);
    footer(s, b->scroll_max ? "↑↓ Scroll  Esc Back" : "Esc Back");
}
int mw_browser_draw(mw_browser *b) {
    screen s = {.b = b, .frame = {.limit = 1048576}};
    int cols, rows;
    mw_tty_size(&cols, &rows);
    int home = !b->help && (b->starting || mw_compact(b));
    int compact = home || b->action || b->chat.stage;
    int width = compact ? 74 : MW_UI_COLS;
    /* Anchor the prompt to the terminal, never to the number of results,
     * models or reply lines. Every compact view grows below the same box. */
    s.dy = compact && rows > 16 ? (rows - 16) / 2 : 0;
    int room = rows - s.dy;
    int height = compact ? 32 : MW_UI_ROWS;
    b->cols = cols < width ? cols : width;
    b->rows = room < height ? room : height;
    s.dx = (cols - b->cols) / 2;
    if (!compact) s.dy = (rows - b->rows) / 2;
    s.box = b->rows >= 16 ? 6 : b->rows >= 13 ? 5 : 3;
    /* Erase individual rows in place. A display erase can push the entire
     * old frame into scrollback. During preview scrolling leave the list
     * and the input frame intact, even on a very wide terminal. */
    control(&s, "\033[?2026h\033[?25l\033[0m");
    int resized = b->terminal_width && (cols != b->terminal_width || rows != b->terminal_height);
    /* Leave the prompt and its pointer targets untouched between ticks. */
    int pulse = b->chat.pulse_only;
    b->chat.pulse_only = 0;
    if (pulse && b->chat.stage == WAITING && !resized && cols >= 40 && rows >= 10) {
        working(&s);
        goto finish;
    }
    b->target_count = 0;
    b->editor = NULL;
    b->editor_lines.rows = 0;
    if (resized || s.dy != b->offset || b->height != b->rows || b->view != BROWSE || b->help ||
        b->chat.stage || b->action || !b->split_col || !b->count) b->preview_only = 0;
    if (b->preview_only) {
        for (int i = 5; i <= b->rows - 2; i++) {
            position(&s, i, b->split_col - s.dx + 1);
            control(&s, "\033[K");
        }
    } else {
        /* The terminal may reflow the entire previous viewport on resize. */
        int erase = resized && rows <= 512 ? rows : b->height;
        for (int i = 1; i <= erase; i++) {
            int y = resized && rows <= 512 ? i : b->offset + i;
            if (y > rows) break;
            position(&s, y - s.dy, 1 - s.dx);
            control(&s, "\033[2K");
        }
    }
    b->terminal_width = cols; b->terminal_height = rows;
    b->offset = s.dy; b->height = b->rows; b->split_col = 0;
    if (b->cols < 40 || b->rows < 10) {
        field(&s, 1, 1, b->cols, TITLE, "Manwise · Resize to 40×10");
        field(&s, 2, 1, b->cols, MUTED, "Ctrl-Q Quit");
    } else if (compact) {
        if (s.box >= 5) masthead(&s, 1);
        else field(&s, 1, (b->cols - 10) / 2 + 1, 10, BRAND, "Manwise(1)");
        frame(&s, s.box);
        if (b->chat.stage) chat(&s);
        else if (b->action) commands(&s);
        else home_screen(&s);
    } else {
        header(&s);
        if (b->help) help(&s);
        else if (b->view == BROWSE) results(&s);
        else if (b->view == SOURCE) provenance(&s);
        else if (b->view == LINKS || b->view == PINS) link_list(&s);
        else if (b->view == TERMS || b->view == OUTLINE) menu_body(&s);
        else {
            page_body(&s, 5, 2, 0);
            reader_footer(&s);
        }
        if (!b->help && (b->paste_error || *b->message)) {
            position(&s, b->rows - 1, 1); control(&s, "\033[0m\033[K");
            field(&s, b->rows - 1, 2, b->cols, WARN, b->paste_error ? b->paste_error : b->message);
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
    /* A slash query can open directly into results without visiting home.
     * Keep the notice on the separator in every view, away from user text. */
    if (b->limited && b->cols >= 40 && b->rows >= 10) {
        int notice = compact ? s.box + 3 + extra_rows(&s) : b->view == BROWSE && !b->help ? 3 : 4;
        field(&s, notice, 3, b->cols - 4, WARN, " Reduced sandbox · manwise doctor ");
    }
    if (mw_selected(b->editor) && compact) {
        int bottom = s.box + 2 + extra_rows(&s);
        if (b->chat.copy_until > 0) {
            field(&s, bottom, 4, 31, ACCENT, " Copy requested                ");
            shortcuts(&s, bottom, 22, 12, "Esc Deselect");
        } else {
            field(&s, bottom, 4, 25, FOLD, "                         ");
            shortcuts(&s, bottom, 5, 23, "^Y Copy    Esc Deselect");
        }
    }
    if (b->align_bottom && !b->job) {
        /* The pass above measured the last viewport. Send only its final
         * layout, including the corrected line number and click targets. */
        b->align_bottom = 0;
        mw_buffer_free(&s.frame);
        return mw_browser_draw(b);
    }
finish:
    control(&s, "\033[0m");
    if (s.cursor && !mw_selected(b->editor) && b->chat.mark_start == b->chat.mark_end) {
        position(&s, s.cursor_row, s.cursor);
        control(&s, "\033[?25h");
    }
    control(&s, "\033[?2026l");
    int ok = !s.failed && mw_tty_write(s.frame.data, s.frame.size);
    mw_buffer_free(&s.frame);
    return ok;
}

#include "manwise.h"
#include "response.h"
#include <string.h>
#include <wchar.h>

/* A small display-only subset of Markdown. The original answer stays
 * intact for follow-ups. Shell commands never pass through this parser. */
typedef struct {
    mw_response *view;
    size_t used;
    int full;
} writer;

static void emit(writer *w, const char *p, size_t n, unsigned char style) {
    if (n > MW_AGENT_OUTPUT - w->used) { w->full = 1; return; }
    memcpy(w->view->text + w->used, p, n);
    memset(w->view->styles + w->used, style, n);
    w->used += n;
}

static const char *line_end(const char *p) { return p + strcspn(p, "\n"); }
static const char *next_line(const char *end) { return *end ? end + 1 : end; }

/* Consume only matched pairs on a single line. Inline code is literal,
 * including any asterisks inside it. Strong text may contain inline code. */
static void spans(writer *w, const char *p, const char *end, unsigned char base, int bold) {
    const char *start = p;
    while (p < end) {
        if (*p == '\\' && end - p > 1) { p += 2; continue; }
        int code = *p == '`';
        size_t n = code ? 1 : 2;
        if (!code && (!bold || *p != '*' || end - p < 2 || p[1] != '*')) { p++; continue; }
        const char *q = p + n;
        while (q < end && !(*q == *p && (code || (end - q >= 2 && q[1] == '*')))) {
            if (!code && *q == '`') {
                const char *close = memchr(q + 1, '`', (size_t)(end - q - 1));
                if (close) q = close;
            }
            q++;
        }
        if (q == end || q == p + n || (!code && (p[n] == ' ' || q[-1] == ' '))) {
            p += n;
            continue;
        }
        emit(w, start, (size_t)(p - start), base);
        if (code) emit(w, p + n, (size_t)(q - (p + n)), MW_INLINE);
        else spans(w, p + n, q, base == MW_HEADING ? base : MW_STRONG, 0);
        start = p = q + n;
    }
    emit(w, start, (size_t)(end - start), base);
}

static int shell_tag(const char *tag, size_t n) {
    static const char *const tags[] = {"sh", "shell", "bash", "zsh", "ksh", "fish"};
    for (size_t i = 0; i < sizeof(tags) / sizeof(*tags); i++)
        if (strlen(tags[i]) == n && !memcmp(tag, tags[i], n)) return 1;
    return 0;
}

static const char *fence(writer *w, const char *p, const char *end) {
    const char *body = next_line(end);
    const char *close = body;
    while (*close) {
        if (!strncmp(close, "```", 3)) {
            const char *tail = close + 3 + strspn(close + 3, " ");
            if (!*tail || *tail == '\n') {
                size_t n = (size_t)(close - body);
                if (n && !*tail) n--;
                size_t at = w->used;
                emit(w, body, n, MW_LITERAL);
                if (!w->full && shell_tag(p + 3, (size_t)(end - p - 3))) {
                    w->view->text[w->used] = 0;
                    mw_command_style(w->view->text + at, w->view->styles + at, n);
                }
                return next_line(tail);
            }
        }
        close = next_line(line_end(close));
    }
    emit(w, p, (size_t)(close - p), MW_LITERAL);
    return close;
}

/* Recognize two-column reference tables only when a delimiter row
 * confirms them. Leave pipelines, wide keys and other tables alone. */
typedef struct { const char *a, *b, *c, *d; } cells;
static int columns(const char *p, const char *end, cells *row) {
    if (end - p < 5 || *p != '|' || end[-1] != '|') return 0;
    const char *bar = memchr(p + 1, '|', (size_t)(end - p - 2));
    if (!bar || memchr(bar + 1, '|', (size_t)(end - bar - 2))) return 0;
    row->a = p + 1 + strspn(p + 1, " ");
    row->b = bar;
    row->c = bar + 1 + strspn(bar + 1, " ");
    row->d = end - 1;
    while (row->b > row->a && row->b[-1] == ' ') row->b--;
    while (row->d > row->c && row->d[-1] == ' ') row->d--;
    return row->a < row->b && row->c < row->d;
}
static int divider(const char *p, const char *end) {
    if (*p == ':') p++;
    if (p < end && end[-1] == ':') end--;
    return end - p >= 3 && p + strspn(p, "-") == end;
}
static int cell_width(const char *p, size_t n) {
    int width = 0;
    while (n) {
        size_t bytes = 1;
        while (bytes < n && ((unsigned char)p[bytes] & 192) == 128) bytes++;
        int size = wcwidth((wchar_t)mw_codepoint(p, bytes));
        width += size < 0 ? 1 : size;
        p += bytes;
        n -= bytes;
    }
    return width;
}
static const char *table(writer *w, const char *p, const char *end) {
    cells row;
    const char *rule = next_line(end), *bottom = line_end(rule);
    if (!columns(p, end, &row) || !columns(rule, bottom, &row) ||
        !divider(row.a, row.b) || !divider(row.c, row.d)) return NULL;
    const char *after = next_line(bottom);
    if (!columns(after, line_end(after), &row)) return NULL;
    int widest = 0;
    for (int draw = 0; draw < 2; draw++) {
        const char *line = p;
        while (*line) {
            end = line_end(line);
            if (!columns(line, end, &row)) break;
            size_t at = w->used;
            spans(w, row.a, row.b, line == p ? MW_HEADING : MW_INLINE, 1);
            int width = cell_width(w->view->text + at, w->used - at);
            if (!draw) {
                w->used = at;
                if (width > 20) return NULL;
                if (width > widest) widest = width;
            } else {
                for (int i = width; i < widest + 3; i++) emit(w, " ", 1, MW_COLUMN);
                spans(w, row.c, row.d, line == p ? MW_HEADING : MW_CMD_TEXT, 1);
                if (*end) emit(w, "\n", 1, MW_CMD_TEXT);
            }
            line = line == p ? after : next_line(end);
        }
        if (draw) return line;
    }
    return NULL;
}

/* A tool without a manual can still be a command. Keep quoted arguments,
 * paths and environment assignments literal without enabling any actions. */
static int shell_line(const char *text) {
    if (strchr(text, '\n')) return 0;
    const char *p = text + strspn(text, " ");
    size_t word = strcspn(p, " ");
    if (!word || strchr("`*#|-", *p)) return 0;
    const char *arg = p + word + strspn(p + word, " ");
    return memchr(p, '=', word) || memchr(p, '/', word) || *arg == '\'' || *arg == '"';
}

void mw_response_format(mw_response *out, const char *text) {
    if (shell_line(text)) {
        size_t n = strlen(text);
        memcpy(out->text, text, n + 1);
        mw_command_style(text, out->styles, n);
        return;
    }
    writer w = {.view = out};
    const char *p = text;
    while (*p && !w.full) {
        const char *end = line_end(p);
        if (!strncmp(p, "```", 3)) {
            p = fence(&w, p, end);
            continue;
        }
        if (*p == '|') {
            const char *next = table(&w, p, end);
            if (next) { p = next; continue; }
        }
        size_t hashes = strspn(p, "#");
        unsigned char base = MW_CMD_TEXT;
        if (hashes && hashes <= 6 && p[hashes] == ' ' && p + hashes + 1 < end) {
            p += hashes + 1;
            base = MW_HEADING;
        } else if ((*p == '-' || *p == '*') && p[1] == ' ' && p + 2 < end) {
            emit(&w, "• ", sizeof("• ") - 1, MW_BULLET);
            p += 2;
        }
        spans(&w, p, end, base, 1);
        if (*end) emit(&w, "\n", 1, MW_CMD_TEXT);
        p = next_line(end);
    }
    if (w.full || (!w.used && *text)) {
        /* Decoration must never truncate a reply. */
        w.used = strlen(text);
        memcpy(out->text, text, w.used);
        memset(out->styles, MW_CMD_TEXT, w.used);
    }
    out->text[w.used] = 0;
}

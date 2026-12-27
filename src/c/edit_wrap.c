#include "edit_wrap.h"
#include "browser.h"
#include <string.h>
#include <wchar.h>

/* Measure in terminal cells, keeping zero-width marks with their base.
 * Prefer a space in the latter half of the row to splitting a word. */
static size_t row_end(const char *text, size_t start, size_t n, int width,
                      size_t cursor, int *column) {
    size_t at = start, space = start;
    int used = 0;
    while (at < n) {
        size_t end = at + 1;
        while (end < n && ((unsigned char)text[end] & 192U) == 128U) end++;
        int cells = end == at + 1 ? 1 : wcwidth((wchar_t)mw_codepoint(text + at, end - at));
        if (cells < 0) cells = 1;
        if (cells && used && used + cells > width) return space > start ? space : at;
        used += cells;
        if (end <= cursor) *column = used;
        if ((text[at] == ' ' && used > width / 2) || (!cells && space > start && space == at))
            space = end;
        at = end;
    }
    return n;
}

void mw_wrap_input(mw_edit_wrap *out, const char *text, size_t cursor,
                   int width, int max_rows, size_t first) {
    *out = (mw_edit_wrap){0};
    size_t n = strnlen(text, MW_UI_INPUT);
    if (cursor > n) cursor = n;
    if (width < 1) width = 1;
    if (max_rows < 1) max_rows = 1;
    if (max_rows > MW_EDIT_ROWS) max_rows = MW_EDIT_ROWS;

    /* Retain only a window of row boundaries, even for a long paste. Stop
     * once it contains the caret and would scroll past the requested top. */
    size_t at = 0;
    do {
        if (out->rows == max_rows) {
            if (cursor < at && (cursor < out->start[1] || first < out->start[1])) break;
            memmove(out->start, out->start + 1, (size_t)max_rows * sizeof(size_t));
            out->rows--;
            if (out->cursor_row) out->cursor_row--;
        }
        int column = 0;
        size_t end = row_end(text, at, n, width, cursor, &column);
        if (cursor >= at && (cursor < end || end == n)) {
            out->cursor_row = out->rows;
            out->cursor_col = column;
        }
        out->start[++out->rows] = end;
        at = end;
    } while (at < n);
    out->above = out->start[0] > 0;
    out->below = at < n;
}

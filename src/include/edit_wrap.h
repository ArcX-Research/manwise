#ifndef MANWISE_EDIT_WRAP_H
#define MANWISE_EDIT_WRAP_H

#include <stddef.h>

#define MW_EDIT_ROWS 6
typedef struct {
    size_t start[MW_EDIT_ROWS + 1];
    int rows, cursor_row, cursor_col, above, below;
} mw_edit_wrap;

/* Visible rows of a validated, single-line editor string. Each row spans
 * [start[i], start[i+1]) bytes. Pass the previous start[0] as first. */
void mw_wrap_input(mw_edit_wrap *out, const char *text, size_t cursor,
                   int width, int max_rows, size_t first);

#endif

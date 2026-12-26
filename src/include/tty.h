#ifndef MANWISE_TTY_H
#define MANWISE_TTY_H

#include <stddef.h>

enum {
    MW_KEY_UP = 256, MW_KEY_DOWN, MW_KEY_LEFT, MW_KEY_RIGHT,
    MW_KEY_HOME, MW_KEY_END, MW_KEY_DELETE, MW_KEY_PGUP, MW_KEY_PGDN,
    MW_KEY_F1, MW_KEY_F2, MW_KEY_F3, MW_KEY_F4, MW_KEY_F5, MW_KEY_RESIZE, MW_KEY_QUIT,
    MW_KEY_PASTE_START, MW_KEY_PASTE_END, MW_KEY_PASTE_CANCEL,
    MW_KEY_NUL, /* Byte zero is distinct from a timeout. */
    MW_KEY_WHEEL_UP, MW_KEY_WHEEL_DOWN,
    MW_KEY_CLICK, MW_KEY_DRAG, MW_KEY_RELEASE,
    MW_KEY_SHIFT_LEFT, MW_KEY_SHIFT_RIGHT, MW_KEY_SHIFT_HOME, MW_KEY_SHIFT_END
};

int mw_tty_open(void);
void mw_tty_close(void);
void mw_tty_size(int *cols, int *rows);
/* One-based terminal coordinates of the last mouse report. */
void mw_tty_pointer(int *col, int *row);
double mw_tty_suspended_ms(void);
/* A byte, a key above, or 0 on timeout or activity on an extra descriptor. */
int mw_tty_key(int timeout_ms, const int *extra, size_t count);
int mw_tty_write(const char *frame, size_t length);

#endif

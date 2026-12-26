#include "manwise.h"
#include "tty.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* Only the foreground UI owns the terminal. Signal handlers (including
 * those inherited briefly by children) never touch a descriptor. */
static pid_t owner;
static struct termios original;
static int output_flags, active;
static double suspended_ms;
static volatile sig_atomic_t resized, stopping, suspending;
static const int watched[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGWINCH, SIGTSTP, SIGCONT, SIGCHLD};
static struct sigaction previous[sizeof(watched) / sizeof(watched[0])];
static size_t installed;
static struct {
    unsigned char bytes[4096];
    size_t start, end;
    double deadline;
    int paste, col, row;
    struct {
        int active, field, digits, invalid;
        int value[3];
    } sgr;
} input;

static void note_signal(int sig) {
    if (sig == SIGWINCH || sig == SIGCONT) resized = 1;
    else if (sig == SIGTSTP) suspending = 1;
    else stopping = 1;
}

static int output(const char *text, size_t length, int cleanup) {
    double deadline = mw_now() + (cleanup ? 100 : 2000);
    while (length) {
        if (!cleanup && stopping) return 0;
        ssize_t n = write(STDOUT_FILENO, text, length);
        if (n > 0) { text += (size_t)n; length -= (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (!n || (errno != EAGAIN && errno != EWOULDBLOCK)) return 0;
        struct pollfd fd = {STDOUT_FILENO, POLLOUT, 0};
        double left = deadline - mw_now();
        if (left <= 0) return 0;
        int ready = poll(&fd, 1, (int)left + 1);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0 || !(fd.revents & POLLOUT)) return 0;
    }
    return 1;
}

int mw_tty_write(const char *frame, size_t length) {
    return active && output(frame, length, 0);
}

static int set_mode(const struct termios *mode) {
    int result;
    do result = tcsetattr(STDIN_FILENO, TCSANOW, mode); while (result && errno == EINTR);
    return !result;
}

static int enter(void) {
    static const char begin[] = "\033[?1049h\033[?2004h\033[?1002h\033[?1006h\033[?25l\033[2J\033[H";
    pid_t group = tcgetpgrp(STDIN_FILENO);
    if (group > 0 && group != getpgrp()) return 0;
    struct termios raw = original;
    cfmakeraw(&raw);
    raw.c_iflag &= ~(tcflag_t)(IXON | IXOFF);
    raw.c_cc[VMIN] = 1; raw.c_cc[VTIME] = 0;
    if (fcntl(STDOUT_FILENO, F_SETFL, output_flags | O_NONBLOCK)) return 0;
    if (!set_mode(&raw)) {
        fcntl(STDOUT_FILENO, F_SETFL, output_flags);
        return 0;
    }
    active = 1;
    return mw_tty_write(begin, sizeof(begin) - 1);
}

static void leave(void) {
    static const char end[] = "\033[?2026l\033[0m\033[?1002l\033[?1006l\033[?2004l\033[?25h\033[?1049l";
    if (!active) return;
    active = 0;
    output(end, sizeof(end) - 1, 1);
    set_mode(&original);
    /* Clear unread typeahead after restoring canonical mode. On macOS
     * that transition itself marks pending input for reprocessing. */
    tcflush(STDIN_FILENO, TCIFLUSH);
    fcntl(STDOUT_FILENO, F_SETFL, output_flags);
}

void mw_tty_close(void) {
    if (owner != getpid()) return;
    leave();
    while (installed) {
        installed--;
        sigaction(watched[installed], &previous[installed], NULL);
    }
    owner = 0;
}

int mw_tty_open(void) {
    static int registered;
    const char *term = getenv("TERM");
    if (owner || !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) ||
        (term && !strcmp(term, "dumb")) || tcgetattr(STDIN_FILENO, &original)) return 0;
    output_flags = fcntl(STDOUT_FILENO, F_GETFL);
    if (output_flags < 0 || (!registered && atexit(mw_tty_close))) return 0;
    registered = 1;
    owner = getpid();
    suspended_ms = 0;
    stopping = suspending = resized = 0;
    memset(&input, 0, sizeof(input));
    struct sigaction action = {0};
    sigemptyset(&action.sa_mask);
    for (; installed < sizeof(watched) / sizeof(watched[0]); installed++) {
        action.sa_handler = watched[installed] == SIGCHLD ? SIG_DFL : note_signal;
        if (sigaction(watched[installed], &action, &previous[installed])) {
            mw_tty_close();
            return 0;
        }
    }
    if (enter()) return 1;
    mw_tty_close();
    return 0;
}

void mw_tty_size(int *cols, int *rows) {
    struct winsize size = {0};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
    *cols = size.ws_col ? size.ws_col : 80;
    *rows = size.ws_row ? size.ws_row : 24;
}
void mw_tty_pointer(int *col, int *row) {
    *col = input.col;
    *row = input.row;
}
double mw_tty_suspended_ms(void) { return suspended_ms; }

static int suspend_ui(void) {
    suspending = 0;
    leave();
    /* A background continuation cannot take over the shell's terminal. */
    double start = mw_now();
    do {
        if (stopping || raise(SIGSTOP)) return MW_KEY_QUIT;
        pid_t group = tcgetpgrp(STDIN_FILENO);
        if (group <= 0 || group == getpgrp()) break;
    } while (!stopping);
    suspended_ms += mw_now() - start;
    resized = 0;
    return !stopping && enter() ? MW_KEY_RESIZE : MW_KEY_QUIT;
}

static int special(const unsigned char *seq, size_t n) {
    if (n == 5 && !memcmp(seq, "[200~", 5)) {
        input.paste = 1;
        return MW_KEY_PASTE_START;
    }
    if (seq[1] == '[') {
        if (seq[2] >= 'A' && seq[2] <= 'E') return MW_KEY_F1 + seq[2] - 'A';
        return 0;
    }
    int shift = n == 5 && seq[0] == '[' && seq[2] == ';' && seq[3] == '2';
    int shift_cursor = shift && seq[1] == '1';
    switch (seq[n - 1]) {
        case 'A': return MW_KEY_UP;
        case 'B': return MW_KEY_DOWN;
        case 'C': return shift_cursor ? MW_KEY_SHIFT_RIGHT : MW_KEY_RIGHT;
        case 'D': return shift_cursor ? MW_KEY_SHIFT_LEFT : MW_KEY_LEFT;
        case 'H': return shift_cursor ? MW_KEY_SHIFT_HOME : MW_KEY_HOME;
        case 'F': return shift_cursor ? MW_KEY_SHIFT_END : MW_KEY_END;
        case 'P': return MW_KEY_F1;
        case 'Q': return MW_KEY_F2;
        case 'R': return MW_KEY_F3;
        case 'S': return MW_KEY_F4;
        case '~': break;
        default: return 0;
    }
    unsigned number = 0;
    for (size_t i = 1; i < n - 1 && seq[i] != ';'; i++) {
        if (seq[i] < '0' || seq[i] > '9' || number > 99) return 0;
        number = number * 10U + (unsigned)(seq[i] - '0');
    }
    switch (number) {
        case 1: case 7: return shift ? MW_KEY_SHIFT_HOME : MW_KEY_HOME;
        case 3: return MW_KEY_DELETE;
        case 4: case 8: return shift ? MW_KEY_SHIFT_END : MW_KEY_END;
        case 5: return MW_KEY_PGUP;
        case 6: return MW_KEY_PGDN;
        case 11: return MW_KEY_F1;
        case 12: return MW_KEY_F2;
        case 13: return MW_KEY_F3;
        case 14: return MW_KEY_F4;
        case 15: return MW_KEY_F5;
        default: return 0;
    }
}

static int pointer_event(int button, int col, int row, int release) {
    if (button < 0 || col < 1 || row < 1) return 0;
    input.col = col;
    input.row = row;
    int plain = button & ~(4 | 8 | 16); /* Shift, Meta and Ctrl */
    /* End a drag even if a modifier was pressed after the initial click. */
    if (release) return plain == 0 ? MW_KEY_RELEASE : 0;
    if (button == 0) return MW_KEY_CLICK;
    if (button == 32) return MW_KEY_DRAG;
    switch (plain) {
        case 64: return MW_KEY_WHEEL_UP;
        case 65: return MW_KEY_WHEEL_DOWN;
        default: return 0;
    }
}

/* SGR mouse reports may span reads. Even a rejected report is consumed
 * through its final byte so a long coordinate cannot become typed text. */
static int sgr_mouse(void) {
    size_t before = input.start;
    while (input.start < input.end) {
        unsigned char c = input.bytes[input.start];
        if (c < 32 || c > 126) { input.sgr.active = 0; return 0; }
        input.start++;
        if (c >= 64) {
            input.sgr.active = 0;
            if (input.sgr.invalid || input.sgr.field != 2 || !input.sgr.digits ||
                (c != 'M' && c != 'm')) return 0;
            return pointer_event(input.sgr.value[0], input.sgr.value[1], input.sgr.value[2], c == 'm');
        }
        if (input.sgr.invalid) continue;
        if (c == ';' && input.sgr.digits && input.sgr.field < 2) {
            input.sgr.field++;
            input.sgr.digits = 0;
        } else if (c >= '0' && c <= '9' && input.sgr.digits < 5) {
            int *value = &input.sgr.value[input.sgr.field];
            *value = *value * 10 + (c - '0');
            input.sgr.digits++;
            if (*value > 65535) input.sgr.invalid = 1;
        } else input.sgr.invalid = 1;
    }
    /* Yield to the UI between chunks of an overlong parameter. */
    if (input.sgr.invalid && input.start != before) return 0;
    if (input.deadline == 0) input.deadline = mw_now() + 500;
    if (mw_now() < input.deadline) return -1;
    input.sgr.active = 0;
    return 0;
}

/* Leave an incomplete prefix in the buffer when a lookup wakes the poll.
 * Wait briefly for an escape sequence to distinguish it from Escape alone.
 * A paste has only one delimiter, even if it contains control characters. */
static int decode(void) {
    if (input.sgr.active) return sgr_mouse();
    const unsigned char *p = input.bytes + input.start;
    size_t n = input.end - input.start;
    if (*p != 27) {
        input.start++;
        if (!input.paste) {
            if (*p == 3 || *p == 17) return MW_KEY_QUIT;
            if (*p == 26) return suspend_ui();
        }
        return *p ? *p : MW_KEY_NUL;
    }
    if (input.paste) {
        static const char end[] = "\033[201~";
        size_t length = sizeof(end) - 1;
        if (memcmp(p, end, n < length ? n : length)) { input.start++; return 27; }
        if (n < length) return -1;
        input.start += length;
        input.paste = 0;
        return MW_KEY_PASTE_END;
    }
    if (n > 1 && p[1] != '[' && p[1] != 'O') { input.start++; return 27; }
    if (n >= 3 && p[1] == '[' && p[2] == '<') {
        input.start += 3;
        memset(&input.sgr, 0, sizeof(input.sgr));
        input.sgr.active = 1;
        return sgr_mouse();
    }
    /* Terminals without SGR send three raw X10 bytes after CSI M. */
    if (n >= 3 && p[1] == '[' && p[2] == 'M') {
        if (n >= 6) {
            input.start += 6;
            /* The old encoding uses button 3 for every button release. */
            int button = p[3] - 32;
            int release = (button & ~(4 | 8 | 16)) == 3;
            return pointer_event(release ? 0 : button, p[4] - 32, p[5] - 32, release);
        }
        if (input.deadline == 0) input.deadline = mw_now() + 500;
        if (mw_now() < input.deadline) return -1;
        input.start = input.end;
        return 0;
    }
    for (size_t i = 2; i < n && i < 32; i++) {
        if (p[i] < 32 || p[i] > 126) { input.start += i; return 0; }
        if (p[i] >= 64 && !(i == 2 && p[i] == '[')) {
            input.start += i + 1;
            return special(p + 1, i);
        }
    }
    if (n >= 32) { input.start += 32; return 0; }
    if (input.deadline == 0) input.deadline = mw_now() + (n == 1 ? 70 : 500);
    if (mw_now() < input.deadline) return -1;
    input.start = input.end;
    return n == 1 ? 27 : 0;
}

int mw_tty_key(int timeout_ms, const int *extra, size_t count) {
    if (count > 2 * MW_FETCHES + 2 || (count && !extra)) return MW_KEY_QUIT;
    struct pollfd fds[1 + 2 * MW_FETCHES + 2] = {{STDIN_FILENO, POLLIN, 0}};
    for (size_t i = 0; i < count; i++) fds[i + 1] = (struct pollfd){extra[i], POLLIN, 0};
    double until = mw_now() + timeout_ms;
    for (;;) {
        if (!active || stopping) return MW_KEY_QUIT;
        if (suspending) return suspend_ui();
        if (resized) { resized = 0; return MW_KEY_RESIZE; }
        if (input.start < input.end || input.sgr.active) {
            int key = decode();
            if (key >= 0) { input.deadline = 0; return key; }
        }
        if (input.start) {
            input.end -= input.start;
            memmove(input.bytes, input.bytes + input.start, input.end);
            input.start = 0;
        }
        /* Recover from a missing paste terminator after two idle seconds.
         * Drop any partial delimiter rather than replaying it as a key. */
        if (input.paste) {
            if (input.deadline == 0) input.deadline = mw_now() + 2000;
            if (mw_now() >= input.deadline) {
                input.end = 0;
                input.deadline = 0;
                input.paste = 0;
                return MW_KEY_PASTE_CANCEL;
            }
        }
        double deadline = input.deadline > 0 && input.deadline < until ? input.deadline : until;
        double left = deadline - mw_now();
        int wait = left < 1 ? left > 0 : (int)left;
        int ready = poll(fds, (nfds_t)(1 + count), wait);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) return MW_KEY_QUIT;
        if (!(fds[0].revents & POLLIN)) {
            if (!ready && input.deadline > 0 && mw_now() >= input.deadline) continue;
            return 0;
        }
        ssize_t n = read(STDIN_FILENO, input.bytes + input.end, sizeof(input.bytes) - input.end);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n <= 0) return MW_KEY_QUIT;
        input.deadline = 0;
        input.end += (size_t)n;
    }
}

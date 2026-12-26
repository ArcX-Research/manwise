/* libFuzzer target: the checks on names and paths: mw_topic, mw_section,
 * mw_source_plain and mw_source_section.
 *
 * Topics and sections must be exactly what the tool schema's patterns allow.
 * A path must pass the text filter and the last two names must be free of
 * shell punctuation. Whether a path lies under a manual root is a separate
 * decision. A section read from a path must be valid and terminated or empty. */
#include "manwise.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Always on: defining NDEBUG must not turn the checks off. */
#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int letter_or_digit(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
/* The schema's topic: ^([A-Za-z0-9_][A-Za-z0-9_.+:-]*|\[)$, 1 to 128 characters. */
static int topic(const unsigned char *s, size_t n) {
    if (n < 1 || n > 128) return 0;
    if (n == 1 && s[0] == '[') return 1;
    if (!letter_or_digit(s[0]) && s[0] != '_') return 0;
    for (size_t i = 1; i < n; i++)
        if (!letter_or_digit(s[i]) && s[i] != '_' && s[i] != '.' && s[i] != '+' && s[i] != ':' && s[i] != '-') return 0;
    return 1;
}
/* The schema's section: ^([0-9nl][A-Za-z0-9]*|[po]|tcl)$, 1 to 16 characters. */
static int section(const unsigned char *s, size_t n) {
    if ((n == 1 && (s[0] == 'p' || s[0] == 'o')) || (n == 3 && !memcmp(s, "tcl", 3))) return 1;
    if (n < 1 || n > 16 || !((s[0] >= '0' && s[0] <= '9') || s[0] == 'n' || s[0] == 'l')) return 0;
    for (size_t i = 1; i < n; i++) if (!letter_or_digit(s[i])) return 0;
    return 1;
}

/* A path cut at its slashes: where the file name starts, and the directory that holds it. */
typedef struct { size_t slashes, file, directory, directory_size; } parts;
static parts split(const unsigned char *s, size_t n) {
    parts p = {0};
    size_t last = 0, before = 0;
    for (size_t i = 0; i < n; i++)
        if (s[i] == '/') { before = last; last = i; p.slashes++; }
    if (p.slashes) {
        p.file = last + 1;
        p.directory = p.slashes > 1 ? before + 1 : 0;
        p.directory_size = last - p.directory;
    }
    return p;
}
/* Whether the directory is man<section>; its section is then at *where. */
static int manual_directory(const unsigned char *s, parts p, size_t *where, size_t *length) {
    if (!p.slashes || p.directory_size < 4 || memcmp(s + p.directory, "man", 3)) return 0;
    *where = p.directory + 3; *length = p.directory_size - 3;
    unsigned char first = s[*where];
    if ((first == 'n' || first == 'l') && *length > 1) return 0;
    return section(s + *where, *length);
}
/* The section a manual file belongs to, as text.c describes it: the suffix of
 * its name once a compression suffix is set aside, as long as that agrees
 * with the man<section> directory holding the file; otherwise the directory's. */
static size_t file_section(const unsigned char *s, size_t n, char out[17]) {
    static const char *const packed[] = {".gz", ".bz2", ".xz", ".Z", ".zst", ".lz", ".lzma"};
    size_t where = 0, length = 0, taken = 0;
    for (size_t i = 0; i < sizeof(packed) / sizeof(packed[0]); i++) {
        size_t k = strlen(packed[i]);
        if (n > k && !memcmp(s + n - k, packed[i], k)) { n -= k; break; }
    }
    parts p = split(s, n);
    int held = manual_directory(s, p, &where, &length);
    size_t dot = n;
    while (dot > p.file && s[dot - 1] != '.') dot--;
    if (dot > p.file + 1 && section(s + dot, n - dot) && (held ? s[dot] == s[where] : strchr("123456789nl", s[dot]) != NULL)) { where = dot; taken = n - dot; }
    else if (held) taken = length;
    if (taken) memcpy(out, s + where, taken);
    out[taken] = '\0';
    return taken;
}
/* The length of the well-formed UTF-8 sequence at s, or 0: Unicode Table 3-7. */
static int tail(unsigned char c) { return c >= 0x80 && c <= 0xbf; }
static size_t sequence(const unsigned char *s, size_t n) {
    unsigned char lead = s[0];
    if (lead < 0x80) return 1;
    if (lead < 0xc2 || lead > 0xf4) return 0;
    if (lead <= 0xdf) return n >= 2 && tail(s[1]) ? 2 : 0;
    if (lead <= 0xef) {
        if (n < 3 || !tail(s[2])) return 0;
        if (lead == 0xe0) return s[1] >= 0xa0 && s[1] <= 0xbf ? 3 : 0;
        if (lead == 0xed) return s[1] >= 0x80 && s[1] <= 0x9f ? 3 : 0;
        return tail(s[1]) ? 3 : 0;
    }
    if (n < 4 || !tail(s[2]) || !tail(s[3])) return 0;
    if (lead == 0xf0) return s[1] >= 0x90 && s[1] <= 0xbf ? 4 : 0;
    if (lead == 0xf4) return s[1] >= 0x80 && s[1] <= 0x8f ? 4 : 0;
    return tail(s[1]) ? 4 : 0;
}
static unsigned long decode(const unsigned char *s, size_t k) {
    unsigned long c = k == 1 ? s[0] : s[0] & (0x7fUL >> k);
    for (size_t i = 1; i < k; i++) c = c << 6 | (s[i] & 0x3fUL);
    return c;
}
/* Characters beyond ASCII that the manual text filter removes or rewrites,
 * taken from the Unicode 18.0.0 character database and not from
 * mw_char_class: C1 controls, every Default_Ignorable_Code_Point, the
 * interlinear annotation controls, the line and paragraph separators, every
 * space but U+1680 and U+3000, the blank braille pattern, private use and
 * every Noncharacter_Code_Point. */
static int rewritten(unsigned long c) {
    static const unsigned long ranges[][2] = {
        {0x0080, 0x00a0}, {0x00ad, 0x00ad}, {0x034f, 0x034f}, {0x061c, 0x061c}, {0x115f, 0x1160},
        {0x17b4, 0x17b5}, {0x180b, 0x180f}, {0x2000, 0x200f}, {0x2028, 0x202f}, {0x205f, 0x206f}, {0x2800, 0x2800},
        {0x3164, 0x3164}, {0xe000, 0xf8ff}, {0xfdd0, 0xfdef}, {0xfe00, 0xfe0f}, {0xfeff, 0xfeff}, {0xffa0, 0xffa0},
        {0xfff0, 0xfffb}, {0xfffe, 0xffff}, {0x1bca0, 0x1bca3}, {0x1d173, 0x1d17a}, {0x1fffe, 0x1ffff},
        {0x2fffe, 0x2ffff}, {0x3fffe, 0x3ffff}, {0x4fffe, 0x4ffff}, {0x5fffe, 0x5ffff}, {0x6fffe, 0x6ffff},
        {0x7fffe, 0x7ffff}, {0x8fffe, 0x8ffff}, {0x9fffe, 0x9ffff}, {0xafffe, 0xaffff}, {0xbfffe, 0xbffff},
        {0xcfffe, 0xcffff}, {0xdfffe, 0xe0fff}, {0xefffe, 0x10ffff}
    };
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
        if (c >= ranges[i][0] && c <= ranges[i][1]) return 1;
    return 0;
}
/* Absolute path, 1 to 4096 bytes. Punctuation that a shell may interpret
 * is allowed in prefixes, but not in the final two components. The one
 * exception is the file "[", the installed name of test(1): "[.1" and so on.
 * The reader is shown the path, so beyond ASCII it holds only well-formed
 * characters that the manual text filter would keep as they are. */
static int plain(const unsigned char *s, size_t n) {
    static const char shell[] = "$`\"'\\;&|<>()*?[]{}!~#";
    parts p = split(s, n);
    if (n < 1 || n > 4096 || s[0] != '/') return 0;
    for (size_t i = 0; i < n;) {
        size_t k = sequence(s + i, n - i);
        int alias = s[i] == '[' && i == p.file && i + 1 < n && s[i + 1] == '.';
        if (!k || (k > 1 && rewritten(decode(s + i, k)))) return 0;
        if (k == 1 && (s[i] < 0x20 || s[i] == 0x7f)) return 0;
        if (k == 1 && i >= p.directory && !alias && memchr(shell, s[i], sizeof(shell) - 1)) return 0;
        i += k;
    }
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    /* As a name: the bytes up to the first zero byte, in a buffer of exactly that size. */
    size_t length = 0;
    while (length < size && data[length]) length++;
    char *name = malloc(length + 1);
    CHECK(name);
    if (length) memcpy(name, data, length);
    name[length] = '\0';
    CHECK(mw_topic(name) == topic(data, length));
    CHECK(mw_section(name) == section(data, length));
    CHECK(!mw_topic(NULL) && !mw_section(NULL));
    free(name);

    /* As a path: all the bytes, with their length. libFuzzer hands over a
     * buffer of exactly size bytes, so reading past the end is caught. */
    const char *path = (const char *)data;
    int accepted = mw_source_plain(path, size);
    CHECK(accepted == plain(data, size));

    char *found = malloc(17);
    CHECK(found);
    memset(found, 'x', 17);
    int has = mw_source_section(path, size, found);
    size_t n = 0;
    while (n < 17 && found[n]) n++;
    CHECK(n < 17);                           /* Terminated. */
    CHECK(has == (n != 0));                  /* Empty exactly when there is none. */
    CHECK(!n || (section((const unsigned char *)found, n) && mw_section(found)));
    /* Exactly the section the rule gives. Callers pass text, and the function
     * reads a suffix as text, so a path holding a zero byte is held only to
     * the checks around this one. */
    char expected[17];
    if (!size || !memchr(data, 0, size)) CHECK(file_section(data, size, expected) == n && !strcmp(expected, found));
    /* A man<section> directory always gives a section, and that section starts
     * as the directory's does: a file suffix that disagrees is not taken. */
    size_t where, directory;
    if (manual_directory(data, split(data, size), &where, &directory)) CHECK(has && found[0] == (char)data[where]);
    /* An absolute manual path has a root when its file name is nonempty. */
    parts p = split(data, size);
    if (accepted) {
        size_t root = 0;
        if (p.slashes >= 2 && p.file < size && manual_directory(data, p, &where, &directory)) {
            root = p.directory > 1 ? p.directory - 1 : 1;
            CHECK(has);
        }
        CHECK(mw_source_root(path, size) == root);
    }
    free(found);
    return 0;
}

/* libFuzzer target: the checks on names and paths: mw_topic, mw_section,
 * mw_source_plain and mw_source_section.
 *
 * Topics and sections must be exactly what the tool schema's patterns allow.
 * A manual file's path must be accepted exactly when it is ROOT/man<section>/
 * <file> spelled without control or shell characters, and the section read
 * from a path must always be a terminated, valid section or empty. */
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
/* The schema's section: ^[1-9nl][A-Za-z0-9]*$, 1 to 16 characters. */
static int section(const unsigned char *s, size_t n) {
    if (n < 1 || n > 16 || !((s[0] >= '1' && s[0] <= '9') || s[0] == 'n' || s[0] == 'l')) return 0;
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
    if (dot > p.file + 1 && section(s + dot, n - dot) && (!held || s[dot] == s[where])) { where = dot; taken = n - dot; }
    else if (held) taken = length;
    if (taken) memcpy(out, s + where, taken);
    out[taken] = '\0';
    return taken;
}
/* A path the viewers may be given: absolute, 1 to 4096 bytes, shaped
 * ROOT/man<section>/<file>, and free of control and shell characters. The one
 * exception is the file "[", the installed name of test(1): "[.1" and so on. */
static int plain(const unsigned char *s, size_t n) {
    static const char shell[] = "$`\"'\\;&|<>()*?[]{}!~#";
    parts p = split(s, n);
    size_t where, length;
    if (n < 1 || n > 4096 || s[0] != '/' || p.slashes < 2 || p.file == n || !manual_directory(s, p, &where, &length)) return 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '[' && i == p.file && i + 1 < n && s[i + 1] == '.') continue;
        if (s[i] < 0x20 || s[i] == 0x7f || memchr(shell, s[i], sizeof(shell) - 1)) return 0;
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
    /* A path that may be formatted names a manual in a section. */
    if (accepted) CHECK(has);
    free(found);
    return 0;
}

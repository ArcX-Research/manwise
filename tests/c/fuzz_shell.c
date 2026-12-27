/* libFuzzer target: the command-line splitter, mw_shell_parse in shell.c.
 *
 * Any bytes may be given as a command line. The result must keep to shell.h:
 * the limits hold, every span lies inside the input and in order, each word is
 * terminated UTF-8 that the result owns, the flags mean what they say, input
 * that cannot be text is refused as a whole, and the same input always gives
 * the same result. */
#include "manwise.h"
#include "shell.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Always on: defining NDEBUG must not turn the checks off. */
#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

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
static int well_formed(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        size_t k = sequence(s + i, n - i);
        if (!k) return 0;
        i += k;
    }
    return 1;
}

static void mix(uint64_t *sum, const void *data, size_t n) {
    for (size_t i = 0; i < n; i++) *sum = (*sum ^ ((const unsigned char *)data)[i]) * 1099511628211ULL;
}
static void mix_number(uint64_t *sum, size_t value) { mix(sum, &value, sizeof(value)); }
static void mix_text(uint64_t *sum, const char *text) { mix(sum, text, strlen(text) + 1); }

/* Checks one result against the input it was made from, which the parser no
 * longer has, and returns a sum of everything the result says. */
static uint64_t examine(const mw_shell *r, const unsigned char *input, size_t size) {
    static const char *const joins[] = {"", "|", "|&", "&&", "||", ";", "&", "\n"};
    const unsigned all = MW_WORD_QUOTED | MW_WORD_DYNAMIC | MW_WORD_GLOB | MW_WORD_ASSIGNMENT | MW_WORD_CLIPPED;
    size_t commands = mw_shell_commands(r), notes = mw_shell_notes(r), words = 0, stored = 0;
    const char *error = mw_shell_error(r);
    uint64_t sum = 14695981039346656037ULL;
    CHECK(commands <= MW_SHELL_COMMANDS && notes <= MW_SHELL_NOTES);
    CHECK(!mw_shell_command_at(r, commands) && !mw_shell_note_at(r, notes));
    /* A refusal reports nothing else. */
    if (error) { CHECK(*error && !commands && !notes && !mw_shell_truncated(r)); mix_text(&sum, error); }
    for (size_t i = 0; i < commands; i++) {
        const mw_shell_command *c = mw_shell_command_at(r, i);
        int joined = 0;
        CHECK(c && c->words && c->count && c->assignments <= c->count && c->depth <= MW_SHELL_DEPTH && c->joined);
        for (size_t j = 0; j < sizeof(joins) / sizeof(joins[0]); j++) joined |= !strcmp(c->joined, joins[j]);
        CHECK(joined);
        CHECK(c->offset <= size && c->length <= size - c->offset);
        /* In order of offset, so no command is reported twice. */
        if (i) CHECK(c->offset > mw_shell_command_at(r, i - 1)->offset);
        size_t end = c->offset + c->length, last = c->offset;
        mix_number(&sum, c->count); mix_number(&sum, c->assignments); mix_number(&sum, c->offset); mix_number(&sum, c->length);
        mix_number(&sum, c->depth); mix_text(&sum, c->joined);
        for (size_t j = 0; j < c->count; j++) {
            const mw_shell_word *w = &c->words[j];
            size_t length = 0;
            CHECK(w->text);
            while (length <= MW_SHELL_WORD && w->text[length]) length++;
            CHECK(length <= MW_SHELL_WORD);
            CHECK(well_formed((const unsigned char *)w->text, length) && mw_utf8(w->text, length));
            CHECK(!(w->flags & ~all) && w->literal <= length);
            /* Words lie inside their command, one after another. */
            CHECK(w->length && w->offset >= last && w->offset <= end && w->length <= end - w->offset);
            last = w->offset + w->length; stored += length;
            CHECK(((w->flags & MW_WORD_ASSIGNMENT) != 0) == (j < c->assignments));
            /* All of a word is certain unless its value depends on run time. */
            if (!(w->flags & (MW_WORD_DYNAMIC | MW_WORD_GLOB))) CHECK(w->literal == length);
            /* A word with nothing special about it is its bytes in the input. */
            if (!w->flags && !memchr(input + w->offset, '\\', w->length))
                CHECK(w->length == length && !memcmp(w->text, input + w->offset, length));
            /* A word that was not clipped has no more text than the input gave it. */
            if (!(w->flags & MW_WORD_CLIPPED)) CHECK(length <= w->length);
            mix_text(&sum, w->text); mix_number(&sum, w->literal); mix_number(&sum, w->offset); mix_number(&sum, w->length);
            mix_number(&sum, w->flags);
        }
        words += c->count;
    }
    CHECK(words <= MW_SHELL_WORDS && stored <= size * (MW_SHELL_DEPTH + 1));
    for (size_t i = 0; i < notes; i++) {
        const mw_shell_note *n = mw_shell_note_at(r, i);
        CHECK(n && n->offset <= size && n->length <= size - n->offset && n->reason && *n->reason);
        mix_number(&sum, n->offset); mix_number(&sum, n->length); mix_text(&sum, n->reason);
    }
    mix_number(&sum, mw_shell_truncated(r) != 0);
    return sum;
}

/* Parses an exact copy and frees it at once: a read past the end, or a result
 * that still points into its input, is then caught by the address sanitizer. */
static mw_shell *parse(const uint8_t *data, size_t size) {
    char *copy = malloc(size ? size : 1);
    CHECK(copy);
    if (size) memcpy(copy, data, size);
    mw_shell *r = mw_shell_parse(copy, size);
    free(copy);
    CHECK(r); /* There is always a result. */
    return r;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    mw_shell *first = parse(data, size), *second = parse(data, size);
    uint64_t sum = examine(first, data, size);
    CHECK(examine(second, data, size) == sum); /* The same input gives the same result. */

    /* What cannot be a command line is refused as a whole. */
    if (size > MW_SHELL_INPUT || (size && memchr(data, 0, size)) || !well_formed(data, size)) CHECK(mw_shell_error(first));
    if (!size) CHECK(!mw_shell_error(first) && !mw_shell_commands(first) && !mw_shell_notes(first));

    mw_shell_free(first); mw_shell_free(second);
    return 0;
}

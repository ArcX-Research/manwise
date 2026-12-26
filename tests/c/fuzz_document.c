/* libFuzzer target: the manual text filter, mw_document in document.c.
 *
 * The input is what a manual viewer might print. It is fed whole to one
 * document and in pieces of varying size to another. Every stored line is read
 * back and must be clean text whose record and styles agree with it; paging,
 * searching and seeking must return that same text; and the pieces the input
 * arrived in must not change anything. */
#include "manwise.h"
#include <fcntl.h>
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
static unsigned long decode(const unsigned char *s, size_t k) {
    unsigned long c = k == 1 ? s[0] : s[0] & (0x7fUL >> k);
    for (size_t i = 1; i < k; i++) c = c << 6 | (s[i] & 0x3fUL);
    return c;
}
/* Characters stored text may never hold, taken from the Unicode 18.0.0
 * character database and not from mw_char_class: controls (Cc), every
 * Default_Ignorable_Code_Point, the interlinear annotation controls, the line
 * and paragraph separators, every space but U+0020, U+1680 and U+3000, the
 * blank braille pattern, private use (Co) and every Noncharacter_Code_Point. */
static int forbidden(unsigned long c) {
    static const unsigned long ranges[][2] = {
        {0x0000, 0x001f}, {0x007f, 0x00a0}, {0x00ad, 0x00ad}, {0x034f, 0x034f}, {0x061c, 0x061c}, {0x115f, 0x1160},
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

/* Choices that depend on the input but not on the fuzzer's own state. */
static uint32_t pick(uint32_t *state) { *state = *state * 1664525U + 1013904223U; return *state >> 8; }
/* How many of the low descriptors are open: a document holds three of them. */
static int open_descriptors(void) {
    int count = 0;
    for (int fd = 0; fd < 128; fd++) if (fcntl(fd, F_GETFD) != -1) count++;
    return count;
}

/* All of a finished document: line i is at text + records[i].offset, and every
 * line is followed by one newline here, whether or not its text was stored
 * with one. */
typedef struct {
    size_t lines, bytes;
    mw_line *records;
    char *text;
    unsigned char *style;
    int styled;
} copy;

static void check_line(const mw_line *record, const char *text, const unsigned char *style, const mw_line *previous) {
    size_t n = record->length, indent = 0;
    unsigned flags = 0;
    int all = 1, any = 0;
    CHECK(n <= MW_LINE_BYTES && strlen(text) == n);
    for (size_t i = 0; i < n;) {
        size_t k = sequence((const unsigned char *)text + i, n - i);
        CHECK(k); /* Well-formed UTF-8. */
        unsigned long c = decode((const unsigned char *)text + i, k);
        CHECK(mw_codepoint(text + i, k) == c);
        CHECK(!forbidden(c) && mw_char_class((uint32_t)c) == MW_CHAR_KEEP);
        /* One character has one style. */
        CHECK(style[i] <= (MW_STYLE_BOLD | MW_STYLE_UNDER));
        for (size_t j = 1; j < k; j++) CHECK(style[i + j] == style[i]);
        if (c != ' ') {
            if (style[i]) any = 1;
            if (!(style[i] & MW_STYLE_BOLD)) all = 0;
        }
        i += k;
    }
    CHECK(mw_utf8(text, n));
    while (indent < n && text[indent] == ' ') indent++;
    CHECK(record->indent == indent);
    if (indent == n) flags = MW_LINE_BLANK;
    else {
        if (style[indent] & MW_STYLE_BOLD) flags |= MW_LINE_BOLD_START;
        if (style[indent] & MW_STYLE_UNDER) flags |= MW_LINE_UNDER_START;
        if (all) flags |= MW_LINE_BOLD_ALL;
        if (any) flags |= MW_LINE_STYLED;
    }
    CHECK((record->flags & ~MW_LINE_SPLIT) == flags);
    /* The leading styled run starts at the first visible character and ends
     * after a styled one, between characters. */
    if (indent == n || !style[indent]) CHECK(record->styled == 0);
    else {
        size_t end = record->styled;
        CHECK(end > indent && end <= n && style[end - 1] && text[end - 1] != ' ');
        CHECK(end == n || !tail((unsigned char)text[end]));
    }
    /* A line is split only when the next character did not fit: a character
     * takes up to four bytes and a tab up to eight spaces. */
    if (record->flags & MW_LINE_SPLIT) CHECK(previous && previous->length > MW_LINE_BYTES - 8);
}

static void read_all(mw_document *d, copy *c, int check) {
    char *text = malloc(MW_LINE_BYTES + 1);
    unsigned char *style = malloc(MW_LINE_BYTES + 1);
    mw_line record;
    CHECK(text && style);
    memset(c, 0, sizeof(*c));
    c->lines = mw_document_lines(d);
    c->records = calloc(c->lines + 1, sizeof(*c->records));
    CHECK(c->records && mw_document_seek(d, 1));
    for (size_t i = 0; i < c->lines; i++) {
        CHECK(mw_document_next(d, &record, text, style));
        /* Lines follow one another: each starts after the newline of the one before. */
        CHECK(record.offset == c->bytes);
        c->text = realloc(c->text, c->bytes + record.length + 1);
        c->style = realloc(c->style, c->bytes + record.length + 1);
        CHECK(c->text && c->style);
        memcpy(c->text + c->bytes, text, record.length); c->text[c->bytes + record.length] = '\n';
        memcpy(c->style + c->bytes, style, record.length); c->style[c->bytes + record.length] = 0;
        if (check) check_line(&record, text, style, i ? &c->records[i - 1] : NULL);
        if (record.flags & MW_LINE_STYLED) c->styled = 1;
        c->records[i] = record;
        c->bytes += (size_t)record.length + 1;
    }
    CHECK(!mw_document_next(d, &record, text, style));
    CHECK(mw_document_styled(d) == c->styled);
    free(text); free(style);
}
static void release(copy *c) { free(c->records); free(c->text); free(c->style); }

static size_t number(const cJSON *object, const char *key) {
    const cJSON *v = mw_get(object, key);
    CHECK(cJSON_IsNumber(v) && v->valuedouble >= 0);
    return (size_t)v->valuedouble;
}
/* Reads the whole text again through mw_document_excerpt, count lines at a
 * time. Returns how many bytes are stored: the last line may have no newline. */
static size_t page_through(mw_document *d, const copy *c, size_t count) {
    size_t start = 1, at = 0;
    for (;;) {
        cJSON *r = mw_document_excerpt(d, start, count);
        CHECK(r);
        const char *text = mw_string(mw_get(r, "text"));
        const cJSON *next = mw_get(r, "next_start_line");
        CHECK(text && next && number(r, "start_line") == start && number(r, "total_lines") == c->lines);
        size_t n = strlen(text), following = cJSON_IsNull(next) ? c->lines + 1 : number(r, "next_start_line");
        CHECK(number(r, "end_line") + 1 == following);
        CHECK(n <= c->bytes - at && (!n || !memcmp(text, c->text + at, n)));
        at += n;
        cJSON_Delete(r);
        if (following > c->lines) break;
        /* A page holds whole lines, at least one and no more than were asked for. */
        CHECK(following > start && following - start <= count && at == c->records[following - 1].offset);
        start = following;
    }
    CHECK(at == c->bytes || (at + 1 == c->bytes && c->lines && c->records[c->lines - 1].length));
    return at;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const char *input = (const char *)data;
    uint32_t state = 2166136261U;
    copy whole, pieces;
    mw_line record;
    if (size > MW_INPUT) return 0;
    for (size_t i = 0; i < size; i++) state = (state ^ data[i]) * 16777619U;
    int descriptors = open_descriptors();

    mw_document *d = mw_document_create();
    CHECK(d && !*mw_document_digest(d));
    CHECK(mw_document_feed(d, input, size) && mw_document_finish(d));
    CHECK(mw_document_finish(d) && !mw_document_feed(d, "x", 1)); /* Finishing is final. */
    read_all(d, &whole, 1);

    /* The stored text is what the pages return, and its digest says so. */
    size_t stored = page_through(d, &whole, 1 + pick(&state) % 9);
    CHECK(page_through(d, &whole, 200) == stored);
    CHECK(!mw_document_next(d, &record, NULL, NULL)); /* Another read ends a sequential pass. */
    mw_sha256 hash; char hex[65];
    mw_sha256_init(&hash); mw_sha256_update(&hash, stored ? whole.text : "", stored); mw_sha256_final(&hash, hex);
    CHECK(!strcmp(hex, mw_document_digest(d)));

    /* The in-memory filter that the tests use as a model gives the same text. */
    char *clean = mw_clean(input, size);
    CHECK(clean && strlen(clean) == stored && (!stored || !memcmp(clean, whole.text, stored)));

    /* Searching the document and searching that text give the same answer. The
     * query is a character or two of the text itself, so that it can match. */
    char query[16] = "e";
    if (whole.lines) {
        const mw_line *line = &whole.records[pick(&state) % whole.lines];
        size_t at = line->length ? pick(&state) % line->length : 0, n = 0;
        while (at && tail((unsigned char)whole.text[line->offset + at])) at--;
        for (unsigned k = 1 + pick(&state) % 2; k && at + n < line->length; k--)
            n += sequence((const unsigned char *)whole.text + line->offset + at + n, line->length - at - n);
        if (n) { memcpy(query, whole.text + line->offset + at, n); query[n] = '\0'; }
    }
    size_t from = 1 + pick(&state) % (whole.lines + 2), count = 1 + pick(&state) % 20, context = pick(&state) % 4;
    cJSON *model = mw_find(clean, query, from, count, context);
    cJSON *found = mw_document_find(d, query, from, count, context, mw_now() + 600000.0);
    CHECK(model && found && cJSON_Compare(model, found, 1));
    cJSON_Delete(model); cJSON_Delete(found); free(clean);

    /* Seeking to any line gives that line and then the next. */
    char *text = malloc(MW_LINE_BYTES + 1);
    unsigned char *style = malloc(MW_LINE_BYTES + 1);
    CHECK(text && style && !mw_document_seek(d, 0));
    CHECK(mw_document_seek(d, whole.lines + 1) && !mw_document_next(d, &record, text, style));
    if (whole.lines) {
        size_t line = pick(&state) % whole.lines;
        CHECK(mw_document_seek(d, line + 1));
        for (size_t i = line; i < whole.lines && i < line + 2; i++) {
            const mw_line *expected = &whole.records[i];
            CHECK(mw_document_next(d, &record, text, style));
            CHECK(record.offset == expected->offset && record.length == expected->length && record.indent == expected->indent &&
                  record.styled == expected->styled && record.flags == expected->flags);
            CHECK(!memcmp(text, whole.text + expected->offset, expected->length) && !text[expected->length]);
            CHECK(!memcmp(style, whole.style + expected->offset, expected->length));
        }
    }
    free(text); free(style);

    /* The same bytes in pieces: one byte at a time, or in runs of mixed length. */
    mw_document *p = mw_document_create();
    CHECK(p);
    unsigned widest = pick(&state) % 3 ? 1 + pick(&state) % 64 : 1;
    for (size_t i = 0; i < size;) {
        size_t n = pick(&state) % (widest + 1);
        if (!n && pick(&state) % 4) n = 1; /* An empty piece now and then. */
        if (n > size - i) n = size - i;
        CHECK(mw_document_feed(p, input + i, n));
        i += n;
    }
    CHECK(mw_document_finish(p));
    read_all(p, &pieces, 0);
    CHECK(pieces.lines == whole.lines && pieces.bytes == whole.bytes);
    for (size_t i = 0; i < whole.lines; i++) {
        const mw_line *a = &whole.records[i], *b = &pieces.records[i];
        CHECK(a->offset == b->offset && a->length == b->length && a->indent == b->indent && a->styled == b->styled && a->flags == b->flags);
    }
    if (whole.bytes) CHECK(!memcmp(pieces.text, whole.text, whole.bytes) && !memcmp(pieces.style, whole.style, whole.bytes));
    CHECK(!strcmp(mw_document_digest(p), mw_document_digest(d)));
    CHECK(mw_document_hidden(p) == mw_document_hidden(d) && mw_document_replaced(p) == mw_document_replaced(d));

    release(&whole); release(&pieces);
    mw_document_free(d); mw_document_free(p);
    CHECK(open_descriptors() == descriptors); /* Every temporary file was closed. */
    return 0;
}

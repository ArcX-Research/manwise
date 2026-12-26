/* libFuzzer target: the manual structure index, structure.c.
 *
 * The input is words an AI agent might ask about, one per line, then a zero
 * byte, then what a manual viewer might print. Without a zero byte it is all
 * manual text and a fixed list of words is asked. Whatever the text, the
 * structure built from it must stay inside its declared limits and point only
 * at lines, headings, terms and names that exist; building it again must give
 * the same counts; and reading the words against it must name only records
 * the structure holds. */
#include "structure.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Always on: defining NDEBUG must not turn the checks off. */
#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define WORDS 8U
#define WORD_BYTES 200U /* Longer than the longest word that is interpreted. */
/* The most memory a structure may hold, as structure.h states it, and its fixed part. */
#define BOUND (MW_STRUCTURE_HEADINGS * 20U + MW_STRUCTURE_TERMS * 40U + MW_STRUCTURE_NAMES * 24U + MW_STRUCTURE_TEXT + 1U + 256U)

static size_t text_length(const char *text, size_t most) {
    size_t n = strlen(text);
    CHECK(n <= most && mw_utf8(text, n));
    return n;
}

/* What must hold for the structure of any document at all. */
static void verify(const mw_structure *s, const mw_structure_info *info, size_t lines) {
    mw_heading h; mw_term t; mw_name n;
    size_t previous = 0;
    CHECK(info->lines == lines && info->headings <= MW_STRUCTURE_HEADINGS && info->terms <= MW_STRUCTURE_TERMS);
    CHECK(info->names <= MW_STRUCTURE_NAMES && info->bytes <= BOUND && info->options <= info->names && info->others <= info->terms);
    CHECK(info->name == MW_STRUCTURE_NONE || info->name < info->headings);
    CHECK(info->synopsis == MW_STRUCTURE_NONE || info->synopsis < info->headings);
    for (size_t i = 0; i < info->headings; i++) {
        CHECK(mw_structure_heading(s, i, &h) && h.line > previous && h.line <= h.end_line && h.end_line <= lines);
        CHECK((h.level == 1 && h.parent == MW_STRUCTURE_NONE) || (h.level == 2 && (h.parent == MW_STRUCTURE_NONE || h.parent < i)));
        text_length(h.title, MW_STRUCTURE_TERM);
        CHECK(mw_structure_heading_at(s, h.line) == i);
        previous = h.line;
    }
    CHECK(!mw_structure_heading(s, info->headings, &h));
    previous = 0;
    for (size_t i = 0; i < info->terms; i++) {
        CHECK(mw_structure_term(s, i, &t) && t.term_line > previous && t.line >= 1 && t.line <= t.term_line);
        CHECK(t.term_line <= t.end_line && t.end_line <= lines && t.summary_line <= lines);
        CHECK((t.heading == MW_STRUCTURE_NONE || t.heading < info->headings) && (t.parent == MW_STRUCTURE_NONE || t.parent < i));
        CHECK(t.first_name <= info->names && t.names <= info->names - t.first_name);
        text_length(t.text, MW_STRUCTURE_TERM);
        CHECK(mw_structure_term_from(s, t.line) <= i); /* Which also says that one was found. */
        previous = t.term_line;
    }
    CHECK(!mw_structure_term(s, info->terms, &t));
    for (size_t i = 0; i < info->names; i++) {
        CHECK(mw_structure_name(s, i, &n));
        CHECK(text_length(n.name, MW_STRUCTURE_NAME) >= 1);
        text_length(n.argument, 96);
        CHECK(n.kind <= MW_ARGUMENT_OPTIONAL && n.attach <= MW_ATTACH_DIRECT && (n.level == MW_FOUND_LISTED || n.level == MW_FOUND_DEFINED));
        CHECK((n.term == MW_STRUCTURE_NONE || n.term < info->terms) && n.line >= 1 && n.line <= lines);
        CHECK(n.level == MW_FOUND_LISTED || n.term != MW_STRUCTURE_NONE);
    }
    CHECK(!mw_structure_name(s, info->names, &n));
    CHECK(mw_structure_term_from(s, lines + 1) == MW_STRUCTURE_NONE);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static const char *const usual[WORDS] = {"-a", "--help", "-xzf", "--", "-", "install", "--max-time=5", "+x"};
    static char typed[WORDS][WORD_BYTES + 1];
    static mw_word read[WORDS];
    const char *words[WORDS];
    const char *input = (const char *)data, *close[MW_SUGGESTIONS], *error = NULL;
    const char *divider = memchr(data, 0, size);
    size_t count = WORDS;
    if (size > MW_INPUT) return 0;
    for (size_t i = 0; i < WORDS; i++) words[i] = usual[i];
    if (divider) {
        /* One word a line; what does not fit a word or the list is left out. */
        size_t asked = (size_t)(divider - input), at = 0;
        count = 0;
        while (at <= asked && count < WORDS) {
            const char *end = memchr(input + at, '\n', asked - at);
            size_t n = end ? (size_t)(end - (input + at)) : asked - at;
            if (n <= WORD_BYTES) { memcpy(typed[count], input + at, n); typed[count][n] = '\0'; words[count] = typed[count]; count++; }
            at += n + 1;
        }
        size -= asked + 1; input = divider + 1;
    }

    mw_document *d = mw_document_create();
    CHECK(d && mw_document_feed(d, input, size) && mw_document_finish(d));
    size_t lines = mw_document_lines(d);
    mw_structure *s = mw_structure_build(d, HUGE_VAL, &error);
    CHECK(s);
    mw_structure_info info, again;
    mw_structure_describe(s, &info);
    verify(s, &info, lines);

    /* A deadline that has passed is the only reason not to answer, and only when the text has to be read. */
    CHECK(!count || mw_structure_interpret(s, d, words, count, read, HUGE_VAL, &error));
    for (size_t j = 0; j < count; j++) {
        CHECK(read[j].count <= MW_WORD_PARTS && read[j].kind <= MW_WORD_OPERAND && read[j].next <= MW_NEXT_OPTIONAL);
        for (size_t k = 0; k < read[j].count; k++) {
            const mw_word_part *part = &read[j].parts[k];
            CHECK(memchr(part->name, 0, sizeof(part->name)) && memchr(part->candidate, 0, sizeof(part->candidate)));
            CHECK(part->count <= MW_WORD_HITS && part->count <= part->total);
            CHECK(part->found <= MW_FOUND_DEFINED && (part->found == MW_FOUND_ABSENT) == !part->total);
            CHECK(part->argument <= MW_ARGUMENT_OPTIONAL && part->attach <= MW_ATTACH_DIRECT);
            CHECK(!part->has_value || part->value_offset <= strlen(words[j]));
            for (size_t hit = 0; hit < part->count; hit++)
                CHECK(part->found == MW_FOUND_MENTIONED ? part->hits[hit] >= 1 && part->hits[hit] <= lines :
                      part->by_heading ? part->hits[hit] < info.headings : part->hits[hit] < info.names);
        }
        size_t suggested = mw_structure_suggest(s, words[j], close);
        CHECK(suggested <= MW_SUGGESTIONS);
        for (size_t k = 0; k < suggested; k++) text_length(close[k], MW_STRUCTURE_NAME);
    }
    const char *one = count ? words[0] : "-a";
    static mw_word late;
    int answered = mw_structure_interpret(s, d, &one, 1, &late, 0, &error);
    CHECK(answered || !strcmp(error, "timeout"));

    /* The same text gives the same structure, also after the document was read for the words. */
    mw_structure *t = mw_structure_build(d, HUGE_VAL, &error);
    CHECK(t);
    mw_structure_describe(t, &again);
    CHECK(again.lines == info.lines && again.headings == info.headings && again.terms == info.terms && again.names == info.names);
    CHECK(again.options == info.options && again.others == info.others && again.name == info.name && again.synopsis == info.synopsis);
    CHECK(again.bytes == info.bytes && again.truncated == info.truncated && again.styled == info.styled);
    mw_structure_free(t); mw_structure_free(s); mw_document_free(d);
    return 0;
}

/* cases: outline terms */
#include "structure.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B "\1" /* Bold from here. */
#define U "\2" /* Underlined from here. */
#define P "\3" /* Plain from here. */

/* A page as a viewer prints it: the bytes 1, 2 and 3 switch the style. */
static mw_document *document_of(const char *page) {
    mw_document *d = mw_document_create(); assert(d);
    int style = 3;
    for (const char *p = page; *p; p++) {
        char out[3]; size_t n = 0;
        if (*p >= 1 && *p <= 3) { style = *p; continue; }
        if (*p != '\n' && *p != ' ' && style != 3) { out[n++] = style == 1 ? *p : '_'; out[n++] = '\b'; }
        out[n++] = *p;
        assert(mw_document_feed(d, out, n));
    }
    assert(mw_document_finish(d));
    return d;
}

static const char *const found_names[] = {"absent", "mentioned", "listed", "defined"};
static const char *const kind_names[] = {"unstated", "none", "required", "optional"};
static const char *const attach_names[] = {"-", "space", "equals", "direct"};

static size_t number(const char *field) { return (size_t)strtoul(field, NULL, 10); }
static const mw_structure *shown; /* What a failed expectation prints, to say what was found instead. */
static void fail(const char *label, const char *statement, const char *why) {
    mw_structure_info info; mw_heading h; mw_term t; mw_name n;
    fprintf(stderr, "%s: %s: %s\n", label, statement, why);
    mw_structure_describe(shown, &info);
    for (size_t i = 0; mw_structure_heading(shown, i, &h); i++) fprintf(stderr, "  h|%u|%zu|%zu|%s\n", h.level, h.line, h.end_line, h.title);
    for (size_t i = 0; mw_structure_term(shown, i, &t); i++) fprintf(stderr, "  t|%zu|%zu|%zu|%s|%s%s%s%s\n", t.term_line, t.line, t.end_line, t.text,
        t.flags & MW_TERM_OPTION ? "o" : "", t.flags & MW_TERM_NESTED ? "n" : "", t.flags & MW_TERM_STACKED ? "s" : "", t.flags & MW_TERM_INLINE ? "i" : "");
    for (size_t i = 0; mw_structure_name(shown, i, &n); i++) fprintf(stderr, "  n|%s|%s|%s|%s|%s (line %zu)\n", n.name, found_names[n.level], kind_names[n.kind], attach_names[n.attach], n.argument, n.line);
    fprintf(stderr, "  c|%zu|%zu|%zu|%zu\n", info.headings, info.terms, info.options, info.others);
    exit(1);
}
/* One expectation: fields separated by '|'.
 *   h|level|line|end|title          a heading and the lines it owns
 *   t|line|first|end|text|flags     a term, its block and its flags (o option, n nested, s stacked, i inline)
 *   n|name|level|kind|attach|arg    a name record; "-" for no attachment
 *   x|name                          the index does not hold this name
 *   c|headings|terms|options|others counts; "-" skips one */
static void expect(const char *label, const mw_structure *s, char *statement) {
    char *fields[8] = {0}; size_t count = 0;
    char copy[512]; snprintf(copy, sizeof(copy), "%s", statement);
    for (char *p = statement; count < 8; p++) {
        fields[count++] = p;
        p = strchr(p, '|'); if (!p) break;
        *p = '\0';
    }
    mw_structure_info info; mw_structure_describe(s, &info);
    if (!strcmp(fields[0], "h") && count == 5) {
        for (size_t i = 0; i < info.headings; i++) {
            mw_heading h; assert(mw_structure_heading(s, i, &h));
            if (h.line == number(fields[2]) && h.level == number(fields[1]) && h.end_line == number(fields[3]) && !strcmp(h.title, fields[4])) return;
        }
        fail(label, copy, "no such heading");
    } else if (!strcmp(fields[0], "t") && count == 6) {
        for (size_t i = 0; i < info.terms; i++) {
            mw_term t; assert(mw_structure_term(s, i, &t));
            if (t.term_line != number(fields[1])) continue;
            char flags[8]; size_t n = 0;
            if (t.flags & MW_TERM_OPTION) flags[n++] = 'o';
            if (t.flags & MW_TERM_NESTED) flags[n++] = 'n';
            if (t.flags & MW_TERM_STACKED) flags[n++] = 's';
            if (t.flags & MW_TERM_INLINE) flags[n++] = 'i';
            flags[n] = '\0';
            if (t.line != number(fields[2]) || t.end_line != number(fields[3])) fail(label, copy, "the block differs");
            if (strcmp(t.text, fields[4])) fail(label, copy, t.text);
            if (strcmp(flags, fields[5])) fail(label, copy, flags);
            return;
        }
        fail(label, copy, "no term on that line");
    } else if (!strcmp(fields[0], "n") && count == 6) {
        for (size_t i = 0; i < info.names; i++) {
            mw_name name; assert(mw_structure_name(s, i, &name));
            if (!strcmp(name.name, fields[1]) && !strcmp(found_names[name.level], fields[2]) && !strcmp(kind_names[name.kind], fields[3]) &&
                !strcmp(attach_names[name.attach], fields[4]) && !strcmp(name.argument, fields[5])) return;
        }
        fail(label, copy, "no such name");
    } else if (!strcmp(fields[0], "x") && count == 2) {
        for (size_t i = 0; i < info.names; i++) {
            mw_name name; assert(mw_structure_name(s, i, &name));
            if (!strcmp(name.name, fields[1])) fail(label, copy, "the name is indexed");
        }
    } else if (!strcmp(fields[0], "c") && count == 5) {
        size_t have[4] = {info.headings, info.terms, info.options, info.others};
        for (size_t i = 0; i < 4; i++)
            if (strcmp(fields[i + 1], "-") && have[i] != number(fields[i + 1])) fail(label, copy, "a count differs");
    } else fail(label, copy, "unknown expectation");
}
/* Build the structure of a page and check each line of the expectations. */
static void check(const char *label, const char *page, const char *expectations) {
    mw_document *d = document_of(page);
    const char *error = NULL;
    mw_structure *s = mw_structure_build(d, INFINITY, &error);
    if (!s) { fprintf(stderr, "%s: %s\n", label, error); exit(1); }
    shown = s;
    char *copy = malloc(strlen(expectations) + 1); assert(copy);
    strcpy(copy, expectations);
    for (char *line = copy; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = '\0';
        if (*line) expect(label, s, line);
        line = end ? end + 1 : NULL;
    }
    free(copy); mw_structure_free(s); mw_document_free(d);
}

static void outline(void) {
    check("mdoc headings",
        "LS(1)                       General Commands Manual                      LS(1)\n\n"
        B "NAME" P "\n     " B "ls" P " - list directory contents\n\n"
        B "SYNOPSIS" P "\n     " B "ls" P " [" B "-al" P "] [" U "file" P " " U "..." P "]\n\n"
        B "DESCRIPTION" P "\n     For each operand, " B "ls" P " displays its name.\n\n"
        "   " B "The Long Format" P "\n     If the " B "-l" P " option is given, more is shown.\n\n"
        B "SEE ALSO" P "\n     chmod(1)\n\n"
        "macOS 15.5                       August 31, 2020                      macOS 15.5\n",
        "h|1|3|4|NAME\nh|1|6|7|SYNOPSIS\nh|1|9|13|DESCRIPTION\nh|2|12|13|The Long Format\nh|1|15|16|SEE ALSO\nc|5|0|0|0");
    check("unstyled headings",
        "DEMO(7)                     Miscellaneous                     DEMO(7)\n\n"
        "NAME\n       demo - a page without any style\n\n"
        "DESCRIPTION\n       Text of the description that is long enough to be a paragraph and\n       wraps.\n\n"
        "   A Subsection\n       More text.\n\n"
        "1.0                         2026-01-01                         DEMO(7)\n",
        "h|1|3|4|NAME\nh|1|6|11|DESCRIPTION\nh|2|10|11|A Subsection\nc|3|0|0|0");
    check("no headings", "     only text\n     more text\n", "c|0|0|0|0");
    check("empty", "", "c|0|0|0|0");
    puts("outline checks passed");
}

static void terms(void) {
    check("mdoc tag list",
        "LS(1)                       General Commands Manual                      LS(1)\n\n"
        B "NAME" P "\n     " B "ls" P " - list directory contents\n\n"
        B "SYNOPSIS" P "\n     " B "ls" P " [" B "-al" P "] [" B "--color" P "=" U "when" P "] [" B "-D" P " " U "format" P "] [" U "file" P " " U "..." P "]\n\n"
        B "DESCRIPTION" P "\n     The following options are available:\n\n"
        "     " B "-a" P "      Include directory entries whose names begin with a dot.\n\n"
        "     " B "--color" P "=" U "when" P "\n"
        "             Output colored escape sequences based on " U "when" P ", which may be set to\n"
        "             either " B "always" P ", " B "auto" P ", or " B "never" P ".\n\n"
        "     " B "-D" P " " U "format" P "\n"
        "             When printing in the long (" B "-l" P ") format, use " U "format" P ".\n\n"
        "     " B "-l" P "      (The lowercase letter \"ell\".) List files in the long format.\n\n"
        B "SEE ALSO" P "\n     chmod(1)\n\n"
        "macOS 15.5                       August 31, 2020                      macOS 15.5\n",
        "h|1|9|21|DESCRIPTION\nt|12|12|12|-a|oi\nt|14|14|16|--color=when|o\nt|18|18|19|-D format|o\nt|21|21|21|-l|oi\n"
        "n|-a|defined|none|-|\nn|--color|defined|required|equals|when\nn|-D|defined|required|space|format\n"
        "n|-a|listed|none|-|\nn|-l|listed|none|-|\nn|--color|listed|required|equals|when\nn|-D|listed|required|space|format\n"
        "x|-al\nc|4|4|4|0");
    check("man tagged paragraphs",
        "CURL(1)                          curl Manual                          CURL(1)\n\n"
        B "NAME" P "\n       curl - transfer a URL\n\n"
        B "OPTIONS" P "\n"
        "       -m, --max-time <seconds>\n"
        "              Set the maximum time in seconds that the transfer may take.\n\n"
        "              See also --connect-timeout.\n\n"
        "       --no-buffer\n"
        "              Disable buffering of the output stream.\n\n"
        "       -o, --output <file>\n"
        "              Write output to <file> instead of stdout.\n\n"
        B "FILES" P "\n       ~/.curlrc\n\n"
        "curl 8.7.1                       2026-01-01                       CURL(1)\n",
        "t|7|7|10|-m, --max-time <seconds>|o\nt|12|12|13|--no-buffer|o\nt|15|15|16|-o, --output <file>|o\n"
        "n|-m|defined|required|space|<seconds>\nn|--max-time|defined|required|space|<seconds>\n"
        "n|--no-buffer|defined|none|-|\nn|-o|defined|required|space|<file>\nx|--connect-timeout\nc|3|3|5|0");
    puts("term checks passed");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "outline") || !strcmp(mode, "all")) outline();
    if (!strcmp(mode, "terms") || !strcmp(mode, "all")) terms();
    return 0;
}

/* cases: rules limits fuzz1 fuzz2 fuzz3 fuzz4 fuzz5 fuzz6 */
#include "structure.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B "\1" /* Bold from here. */
#define U "\2" /* Underlined from here. */
#define P "\3" /* Plain from here. */
/* Every page starts with a header line and ends with a footer line, so the
 * body of a page begins on line 3. */
#define HEAD "DEMO(1)                    General Commands Manual                   DEMO(1)\n\n"
#define FOOT "\ndemo 1.0                         2026-01-01                         DEMO(1)\n"
#define I5 "     "
#define I7 "       "
#define D7 "              " /* Where man(7) puts the description of a tagged paragraph. */

/* Feed bytes as a viewer prints them: the bytes 1, 2 and 3 switch the style. */
static mw_document *document_from(const char *page, size_t size) {
    mw_document *d = mw_document_create(); assert(d);
    int style = 3;
    for (size_t i = 0; i < size; i++) {
        char out[3], c = page[i]; size_t n = 0;
        if (c >= 1 && c <= 3) { style = c; continue; }
        if (c != '\n' && c != ' ' && style != 3) { out[n++] = style == 1 ? c : '_'; out[n++] = '\b'; }
        out[n++] = c;
        assert(mw_document_feed(d, out, n));
    }
    assert(mw_document_finish(d));
    return d;
}
static mw_document *document_of(const char *page) { return document_from(page, strlen(page)); }

static const char *const found_names[] = {"absent", "mentioned", "listed", "defined"};
static const char *const kind_names[] = {"unstated", "none", "required", "optional"};
static const char *const attach_names[] = {"-", "space", "equals", "direct"};
static const char *const word_names[] = {"option", "cluster", "end", "operand"};
static const char *const next_names[] = {"nothing", "argument", "optional"};

static size_t number(const char *field) { return (size_t)strtoul(field, NULL, 10); }
static const mw_structure *shown; /* What a failed expectation prints, to say what was found instead. */
static mw_document *shown_document;
static void term_flags(unsigned flags, char out[8]) {
    size_t n = 0;
    if (flags & MW_TERM_OPTION) out[n++] = 'o';
    if (flags & MW_TERM_NESTED) out[n++] = 'n';
    if (flags & MW_TERM_STACKED) out[n++] = 's';
    if (flags & MW_TERM_INLINE) out[n++] = 'i';
    if (flags & MW_TERM_BARE) out[n++] = 'b';
    out[n] = '\0';
}
static void fail(const char *label, const char *statement, const char *why) {
    mw_structure_info info; mw_heading h; mw_term t; mw_name n; char flags[8];
    fprintf(stderr, "%s: %s: %s\n", label, statement, why);
    mw_structure_describe(shown, &info);
    for (size_t i = 0; mw_structure_heading(shown, i, &h); i++) fprintf(stderr, "  h|%u|%zu|%zu|%s\n", h.level, h.line, h.end_line, h.title);
    for (size_t i = 0; mw_structure_term(shown, i, &t); i++) {
        term_flags(t.flags, flags);
        fprintf(stderr, "  t|%zu|%zu|%zu|%s|%s\n", t.term_line, t.line, t.end_line, t.text, flags);
    }
    for (size_t i = 0; mw_structure_name(shown, i, &n); i++)
        fprintf(stderr, "  n|%s|%s|%s|%s|%s (line %zu)\n", n.name, found_names[n.level], kind_names[n.kind], attach_names[n.attach], n.argument, n.line);
    fprintf(stderr, "  c|%zu|%zu|%zu|%zu\n", info.headings, info.terms, info.options, info.others);
    exit(1);
}
static void interpret_one(const char *label, const char *statement, const char *text, mw_word *word) {
    const char *error = NULL, *words[1] = {text};
    if (!mw_structure_interpret(shown, shown_document, words, 1, word, INFINITY, &error)) fail(label, statement, error);
}
/* One expectation: fields separated by '|'.
 *   h|level|line|end|title          a heading and the lines it owns
 *   t|line|first|end|text|flags     a term, its block and its flags (o option, n nested, s stacked, i inline, b bare)
 *   n|name|level|kind|attach|arg    a name record; "-" for no attachment
 *   x|name                          the index does not hold this name
 *   c|headings|terms|options|others counts; "-" skips one
 *   w|word|kind|next|parts          how a command-line word is read
 *   p|word|part|name|found|kind|attach|value|candidate   one part of it; "-" for no value or candidate,
 *                                   "suffix:mt" for text that runs on from the name and is not its argument
 *   l|word|part|total|line|example  where the part's first hit is, and whether it is under EXAMPLES
 *   s|name|a,b,c                    the names suggested for it, in order */
static void expect(const char *label, const mw_structure *s, char *statement) {
    char *fields[10] = {0}; size_t count = 0;
    char copy[512]; snprintf(copy, sizeof(copy), "%s", statement);
    for (char *p = statement; count < 10; p++) {
        fields[count++] = p;
        p = strchr(p, '|'); if (!p) break;
        *p = '\0';
    }
    mw_structure_info info; mw_structure_describe(s, &info);
    mw_word word;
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
            char flags[8]; term_flags(t.flags, flags);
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
    } else if (!strcmp(fields[0], "w") && count == 5) {
        char found[96];
        interpret_one(label, copy, fields[1], &word);
        snprintf(found, sizeof(found), "read as %s|%s|%zu", word_names[word.kind], next_names[word.next], word.count);
        if (strcmp(word_names[word.kind], fields[2]) || strcmp(next_names[word.next], fields[3]) || word.count != number(fields[4])) fail(label, copy, found);
    } else if (!strcmp(fields[0], "p") && count == 9) {
        char found[512];
        interpret_one(label, copy, fields[1], &word);
        if (number(fields[2]) >= word.count) fail(label, copy, "no such part");
        const mw_word_part *part = &word.parts[number(fields[2])];
        char value[MW_STRUCTURE_NAME + 16];
        snprintf(value, sizeof(value), "%s%s", part->suffix ? "suffix:" : "", part->has_value ? fields[1] + part->value_offset : "-");
        assert(part->has_value || !part->suffix);
        snprintf(found, sizeof(found), "found %s|%s|%s|%s|%s|%s", part->name, found_names[part->found], kind_names[part->argument],
                 attach_names[part->attach], value, *part->candidate ? part->candidate : "-");
        if (strcmp(part->name, fields[3]) || strcmp(found_names[part->found], fields[4]) || strcmp(kind_names[part->argument], fields[5]) ||
            strcmp(attach_names[part->attach], fields[6]) || strcmp(value, fields[7]) || strcmp(*part->candidate ? part->candidate : "-", fields[8]))
            fail(label, copy, found);
    } else if (!strcmp(fields[0], "l") && count == 6) {
        char found[96];
        interpret_one(label, copy, fields[1], &word);
        if (number(fields[2]) >= word.count) fail(label, copy, "no such part");
        const mw_word_part *part = &word.parts[number(fields[2])];
        size_t line = 0;
        if (part->count && part->found == MW_FOUND_MENTIONED) line = part->hits[0];
        else if (part->count && part->by_heading) { mw_heading h; assert(mw_structure_heading(s, part->hits[0], &h)); line = h.line; }
        else if (part->count) { mw_name name; assert(mw_structure_name(s, part->hits[0], &name)); line = name.line; }
        snprintf(found, sizeof(found), "found %zu|%zu|%d", part->total, line, part->count ? part->example[0] : 0);
        if (part->total != number(fields[3]) || line != number(fields[4]) || (part->count ? part->example[0] : 0) != number(fields[5])) fail(label, copy, found);
    } else if (!strcmp(fields[0], "s") && count == 3) {
        const char *close[MW_SUGGESTIONS]; char found[3 * MW_STRUCTURE_NAME + 16] = "";
        size_t n = mw_structure_suggest(s, fields[1], close);
        assert(n <= MW_SUGGESTIONS);
        for (size_t i = 0; i < n; i++) { if (i) strcat(found, ","); strcat(found, close[i]); }
        if (strcmp(found, fields[2])) fail(label, copy, *found ? found : "no suggestion");
    } else fail(label, copy, "unknown expectation");
}
/* Build the structure of a page and check each line of the expectations. */
static void check(const char *label, const char *page, const char *expectations) {
    mw_document *d = document_of(page);
    const char *error = NULL;
    mw_structure *s = mw_structure_build(d, INFINITY, &error);
    if (!s) { fprintf(stderr, "%s: %s\n", label, error); exit(1); }
    shown = s; shown_document = d;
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
    /* Level 1 need not be upper case; level 2 follows a blank line or a
     * level-1 heading; a bold line at the body indent is no third level. */
    check("mixed case and subsections",
        HEAD B "Sed Addresses" P "\n" I7 "text one\n\n"
        "   " B "Sub Part" P "\n" I7 "text two\n\n"
        I7 B "not a heading" P "\n" I7 "text three\n\n"
        B "OPTIONS" P "\n   " B "Directly Under" P "\n" I7 "text four\n" FOOT,
        "h|1|3|10|Sed Addresses\nh|2|6|10|Sub Part\nh|1|12|14|OPTIONS\nh|2|13|14|Directly Under\nc|4|0|0|0");
    /* Without styles a subsection is at column 3 over deeper text and does not start with a dash. */
    check("unstyled subsections",
        "DEMO(7)                     Miscellaneous                     DEMO(7)\n\n"
        "DESCRIPTION\n" I7 "Text.\n\n"
        "   Good Subsection\n" I7 "Text below it.\n\n"
        "   -x  starts with a dash, so it is a term\n" I7 "Text below.\n\n"
        "   A line at the same indent as the next one\n   is a paragraph.\n\n"
        "1.0                         2026-01-01                         DEMO(7)\n",
        "h|1|3|13|DESCRIPTION\nh|2|6|13|Good Subsection\nt|9|9|10|-x|oi\nc|2|1|1|0");
    /* npm pages hang every part under NAME as a subsection; an option can be defined by a heading. */
    check("subsections only",
        "NPM-INSTALL(1)                                                  NPM-INSTALL(1)\n\n"
        B "NAME" P "\n" I7 B "npm-install" P " - Install a package\n\n"
        "   " B "Synopsis" P "\n         npm install [<package-spec> ...]\n\n"
        "   " B "save-exact" P "\n" I7 "o   Default: false\n" I7 "o   Type: Boolean\n\n"
        I7 "Dependencies saved to package.json will be configured with an exact version.\n" FOOT,
        "h|1|3|13|NAME\nh|2|6|7|Synopsis\nh|2|9|13|save-exact\nc|3|0|0|0\n"
        "w|--save-exact|option|nothing|1\np|--save-exact|0|--save-exact|defined|unstated|-|-|-\nl|--save-exact|0|1|9|0");
    /* gh pages leave two or three blank lines between blocks; a section ends at its last text line. */
    check("runs of blank lines",
        HEAD B "NAME" P "\n" I7 "gh - GitHub CLI\n\n\n"
        B "OPTIONS" P "\n" I7 B "--help" P "\n" D7 "Show help for command\n\n\n\n"
        B "SEE ALSO" P "\n" I7 "gh-api(1)\n" FOOT,
        "h|1|3|4|NAME\nh|1|7|9|OPTIONS\nh|1|13|14|SEE ALSO\nt|8|8|9|--help|o\nc|3|1|1|0");
    check("bold header and footer",
        B "DEMO(1)                    Manual                   DEMO(1)" P "\n\n"
        B "NAME" P "\n" I7 "demo - a page\n\n"
        B "demo 1.0                         2026-01-01                         DEMO(1)" P "\n",
        "h|1|3|4|NAME\nc|1|0|0|0");
    /* A footer whose left part is empty starts far from the margin. It
     * belongs to no section and to no entry, with or without blank lines
     * after it; any other deep last line is text. */
    check("footer without a left part",
        HEAD B "OPTIONS" P "\n"
        I7 B "--alpha" P " " U "value" P "\n"
        D7 "The first option.\n\n"
        "                                   2026-01-01                           DEMO(1)\n",
        "h|1|3|5|OPTIONS\nt|4|4|5|--alpha value|o\nc|1|1|1|0");
    check("footer that is only the page name",
        HEAD "OPTIONS\n"
        I7 "--alpha\n"
        D7 "The first option.\n\n"
        "                                                                        DEMO(1)\n\n\n",
        "h|1|3|5|OPTIONS\nt|4|4|5|--alpha|o\nc|1|1|1|0");
    check("deep last line that is no footer",
        HEAD "OPTIONS\n"
        I7 "--alpha\n"
        D7 "The first option, as in:\n\n"
        "                         a deeply indented example (of sorts)\n",
        "h|1|3|7|OPTIONS\nt|4|4|7|--alpha|o\nc|1|1|1|0");
    {   /* A line longer than any heading is text. */
        char page[1024]; size_t n = 0;
        n += (size_t)snprintf(page + n, sizeof(page) - n, "X(1)       Manual       X(1)\n\n" B);
        memset(page + n, 'A', 600); n += 600;
        snprintf(page + n, sizeof(page) - n, P "\n" I7 "text\n\n" B "NAME" P "\n" I7 "x - y\n" FOOT);
        check("over-long line", page, "h|1|6|7|NAME\nc|1|0|0|0");
    }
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
    check("fixed values in equivalent spellings",
        HEAD "OPTIONS\n"
        I7 "-n, --numeric-sort, --sort=numeric\n"
        D7 "Sort numerically.\n\n"
        I7 "--sort=random, --random-sort, -R\n"
        D7 "Shuffle the lines.\n\n"
        I7 "-r     Reverse.\n\n"
        I7 "-u     Read unique lines.\n",
        "n|-n|defined|none|-|\nn|--numeric-sort|defined|none|-|\nn|--sort|defined|required|equals|numeric\n"
        "n|-R|defined|none|-|\nw|-nru|cluster|nothing|3");
    /* The name that shows the argument may come first. A long alias then shows its own. */
    check("an alias after the argument",
        HEAD "OPTIONS\n"
        "       --rsh=COMMAND, -e\n"
        "              Choose the remote shell.\n\n"
        "       --verbose, -v\n"
        "              Say more.\n\n"
        "       --compress-level=NUM, --zl=NUM\n"
        "              Set the level.\n\n"
        "       --sparse=WHEN, --no-sparse\n"
        "              Handle sparse files.\n",
        "n|--rsh|defined|required|equals|COMMAND\nn|-e|defined|required|space|COMMAND\n"
        "n|--verbose|defined|none|-|\nn|-v|defined|none|-|\n"
        "n|--compress-level|defined|required|equals|NUM\nn|--zl|defined|required|equals|NUM\n"
        "n|--sparse|defined|required|equals|WHEN\nn|--no-sparse|defined|none|-|");
    /* A line that continues a paragraph or a description is no term, whatever it starts with;
     * two spaces after a full stop are sentence spacing, not the gap after a term. */
    check("paragraph lines",
        HEAD "OPTIONS\n"
        I7 "Options start with one or two dashes. Many options have a negated form called\n"
        I7 "--no-option. That is, you use it to switch the option off again. Some options like\n"
        I7 "--parallel, -#, --progress-bar and more are global.\n\n"
        I7 "-a, --append\n"
        D7 "Append to the target file instead of overwriting it. This is a\n"
        D7 "-b is not defined here although the line starts with it, and\n"
        D7 "-g  has a gap but continues the paragraph above.\n\n"
        I7 "-l format output.  See environ(7) for more about these variables and how they\n"
        D7 "change the output.\n" FOOT,
        "t|8|8|11|-a, --append|o\nx|--no-option\nx|--parallel\nx|-#\nx|-b\nx|-g\nx|-l\nc|1|1|2|0");
    /* tar lists its modes right under a paragraph: a short tag, a gap, and text at one column. */
    check("compact list under a paragraph",
        HEAD "DESCRIPTION\n"
        I5 "The first option to tar is a mode indicator from the following list.\n"
        I5 "-c      Create a new archive containing the specified items.\n"
        I5 "-r      Like -c, but new entries are appended to the archive.  Note that this only\n"
        I5 "        works on uncompressed archives stored in regular files.\n"
        I5 "-t      List archive contents to stdout.\n\n"
        I5 "In -c, -r, or -u mode, each specified file or directory is added to the archive in\n"
        I5 "the order specified on the command line.\n" FOOT,
        "t|5|5|5|-c|oi\nt|6|6|7|-r|oi\nt|8|8|8|-t|oi\nx|-u\nc|1|3|3|0");
    check("list announced by a colon",
        HEAD "DESCRIPTION\n"
        I7 "The options are as follows:\n"
        I7 "-v  Print more.\n"
        I7 "-q  Print less.\n\n"
        I7 "Text after the list.\n" FOOT,
        "t|5|5|5|-v|oi\nt|6|6|6|-q|oi\nc|1|2|2|0");
    /* Terms stacked over one description share its block, also across a blank line; the block
     * ends at the last line before the next sibling, and the next term starts its own. */
    check("stacks and block ends",
        HEAD "OPTIONS\n"
        I7 "-p principal\n\n"
        I7 "--principal=principal\n"
        D7 "The principal to destroy the tickets of.\n\n"
        I7 "-q\n"
        D7 "Be quiet.\n\n"
        D7 "A second paragraph about -q.\n\n"
        I7 "--version\n"
        I7 "--help\n"
        D7 "Print the version or the help text.\n\n"
        I7 "Text after the list.\n" FOOT,
        "t|4|4|7|-p principal|os\nt|6|4|7|--principal=principal|os\nt|9|9|12|-q|o\nt|14|14|16|--version|os\nt|15|14|16|--help|os\n"
        "n|-p|defined|required|space|principal\nn|--principal|defined|required|equals|principal\nc|1|5|5|0");
    /* Without styles a bare word over deeper text is not taken for a term on its own. */
    check("nested terms",
        HEAD "OPTIONS\n"
        I7 "--color[=when]\n"
        D7 "Use colors. The value of when is one of:\n\n"
        D7 "always\n"
        D7 "       Always use colors.\n\n"
        D7 "never  Never use colors.\n\n"
        D7 "-x     A nested option.\n\n"
        I7 "--next\n"
        D7 "The next sibling.\n" FOOT,
        "t|4|4|12|--color[=when]|o\nt|12|12|12|-x|oni\nt|14|14|15|--next|o\nn|--color|defined|optional|equals|[=when]\n"
        "n|-x|defined|none|-|\nx|always\nx|never\nc|1|3|3|0");
    /* One space ends a term where the description column says so, and only there. */
    check("one-space gap",
        HEAD "OPTIONS\n"
        I7 "-c string If the -c option is present, then commands are read from string. If there\n"
        I7 "          are arguments after the string, they are assigned.\n"
        I7 "-i        If the -i option is present, the shell is interactive.\n\n"
        I7 "--help Display a usage message on standard output and exit successfully. This is\n"
        D7 "all that it does.\n"
        I7 "--json <data>\n"
        D7 "Send the data as JSON.\n"
        I7 "-A nm, --after-context=nm\n"
        D7 "Print nm lines of trailing context.\n"
        I7 "-in file-or-uri\n"
        I7 "    The input file to read from.\n"
        I7 "-vf filtergraph (output)\n"
        I7 "    Create the filtergraph and use it to filter the stream.\n" FOOT,
        "t|4|4|5|-c string|oi\nn|-c|defined|required|space|string\nt|6|6|6|-i|oi\nt|8|8|9|--help|oi\n"
        "t|10|10|11|--json <data>|o\nn|--json|defined|required|space|<data>\n"
        "t|12|12|13|-A nm, --after-context=nm|o\nn|-A|defined|required|space|nm\nn|--after-context|defined|required|equals|nm\n"
        "t|14|14|15|-in file-or-uri|o\nn|-in|defined|required|space|file-or-uri\n"
        "t|16|16|17|-vf filtergraph (output)|o\nn|-vf|defined|required|space|filtergraph\nc|1|7|8|0");
    /* Not handled: without styles an mdoc page gives no sign of where such a term ends. */
    check("one-space gap on an unstyled mdoc page",
        HEAD "DESCRIPTION\n"
        I5 "Some text to set the body indent of the page at five.\n\n"
        I5 "-c string If the -c option is present, then commands are read from string. If\n"
        I5 "          there are arguments after the string, they are assigned.\n" FOOT,
        "x|-c\nc|1|0|0|0");
    /* Styles end a term that prose follows on the same line, where a list
     * around it says it is a term; a paragraph that starts with a styled
     * option is not one (gh-pr-create). */
    check("style ends a term",
        HEAD B "OPTIONS" P "\n"
        I7 B "-o" P " " U "flags" P " numerically specify the flags that are passed to open(2) for the file\n"
        I7 B "-w" P " instructs authopen to open the file for writing and to write stdin to it\n\n"
        I7 "Some paragraph text that follows the list of options.\n\n"
        I7 B "--head" P " supports <user>:<branch> syntax to select a head repo owned by <user>. Using\n"
        I7 "this flag forces the head branch to be pushed.\n" FOOT,
        "t|4|4|4|-o flags|oi\nn|-o|defined|required|space|flags\nt|5|5|5|-w|oi\nx|--head\nc|1|2|2|0");
    /* A fully styled term over plain text at its own indent owns that paragraph. */
    check("term flush with its description",
        HEAD B "OPTIONS" P "\n"
        I7 B "--verbose" P "\n"
        I7 "Print more about what is done. This paragraph is the description\n"
        I7 "and ends at the blank line.\n\n"
        I7 B "--quiet" P "\n"
        I7 "Print less.\n\n"
        I7 "This is another paragraph and not part of an entry.\n" FOOT,
        "t|4|4|6|--verbose|o\nt|8|8|9|--quiet|o\nc|1|2|2|0");
    /* npm puts options in bullets and ends the term with a colon; a dash can be a bullet itself. */
    check("bullets",
        HEAD "OPTIONS\n"
        I7 "o   -D, --save-dev: Package will appear in your devDependencies.\n\n"
        I7 "o   -E, --save-exact: Saved dependencies will be configured with an exact version\n"
        I7 "    rather than using npm's default semver range operator.\n\n"
        I7 "-   a dash bullet is not an option\n"
        I7 "-   another one\n\n"
        I7 "o   plain bullet text\n" FOOT,
        "t|4|4|4|-D, --save-dev|oi\nt|6|6|7|-E, --save-exact|oi\nx|-\nc|1|2|4|0");
    check("lines that only look like options",
        HEAD "OPTIONS\n"
        I7 "---1----2----4----7\n"
        D7 "A graph line of git-log, not an option.\n\n"
        I7 "-map 0:v:0 -c:v libx264 -crf 45 -f null -   \\\n"
        D7 "The line above ends in a backslash.\n\n"
        I7 "-rw-r--r--  1 root  wheel  512 Jan  1 00:00 file\n"
        D7 "A long listing line.\n\n"
        I7 "-x is used when a sentence goes on for many plain words\n"
        D7 "Text below.\n\n"
        I7 "+vi-git-hook(){\n"
        D7 "A shell function in an example.\n" FOOT,
        "x|---1----2----4----7\nx|-map\nx|-rw-r--r--\nx|-x\nx|+vi-git-hook\nx|+vi-git-hook(){\nc|1|0|0|0");
    /* A term runs on to the next line after a comma, or when its line is full. */
    check("terms over several lines",
        HEAD "OPTIONS\n"
        I7 "-fa=one, -fb=two,\n"
        I7 "-fc=three\n"
        D7 "Turn on a sanitizer.\n\n"
        I7 "--a-very-long-option-name-that-fills <value>, --another-long-alias-for-it-that-goes-on\n"
        I7 "<value>\n"
        D7 "A term too long for its line.\n" FOOT,
        "t|4|4|6|-fa=one, -fb=two, -fc=three|o\nn|-fa|defined|required|equals|one\nn|-fc|defined|required|equals|three\n"
        "t|8|8|10|--a-very-long-option-name-that-fills <value>, --another-long-alias-for-it-that-goes-on <value>|o\n"
        "n|--another-long-alias-for-it-that-goes-on|defined|required|space|<value>\nc|1|2|5|0");
    /* Subcommands, variables, operands and format directives are terms by their first word;
     * the options such a term shows are listed, and a cluster is listed letter by letter. */
    check("terms that are not options",
        HEAD B "COMMANDS" P "\n"
        I7 B "install" P " " U "package" P "\n"
        D7 "Install a package.\n\n"
        I7 B "remove" P ", " B "rm" P " " U "package" P "\n"
        D7 "Remove a package.\n\n"
        I7 B "get" P " [" B "-afpR" P "] " U "remote-path" P "\n"
        D7 "Retrieve the remote path.\n\n"
        B "ENVIRONMENT" P "\n"
        I7 B "PROMPT_COMMAND" P "\n"
        D7 "If set, the value is executed before each prompt.\n\n"
        I7 B "bs" P "=" U "n" P "   Set both input and output block size to n bytes.\n"
        I7 B "if" P "=" U "file" P "\n"
        D7 "Read input from file.\n\n"
        I7 B "%s" P "     The file size in bytes.\n"
        I7 B "%n" P "     The file name.\n" FOOT,
        "t|4|4|5|install package|\nn|install|defined|unstated|-|\nt|7|7|8|remove, rm package|\nn|remove|defined|unstated|-|\nn|rm|defined|unstated|-|\n"
        "t|10|10|11|get [-afpR] remote-path|\nn|get|defined|unstated|-|\nn|-a|listed|none|-|\nn|-R|listed|none|-|\nx|-afpR\n"
        "t|14|14|15|PROMPT_COMMAND|\nt|17|17|17|bs=n|i\nn|bs|defined|required|equals|n\nt|18|18|19|if=file|\nn|if|defined|required|equals|file\n"
        "t|21|21|21|%s|i\nn|%s|defined|unstated|-|\nc|2|8|0|8");
    /* mdoc prints a blank line between the entries of a list. Styled tags
     * with one description column are terms even so. Not handled: the same
     * list without styles, which two paragraphs can look like. */
    check("styled tags a blank line apart",
        HEAD B "ENVIRONMENT" P "\n"
        I5 B "COLUMNS" P "        The width of the terminal.\n\n"
        I5 B "LISTIT_FORMAT" P "  The date format.\n" FOOT,
        "t|4|4|4|COLUMNS|i\nt|6|6|6|LISTIT_FORMAT|i\nc|1|2|0|2");
    check("plain tags a blank line apart",
        HEAD "ENVIRONMENT\n"
        I5 "COLUMNS        The width of the terminal.\n\n"
        I5 "LISTIT_FORMAT  The date format.\n" FOOT,
        "x|COLUMNS\nx|LISTIT_FORMAT\nc|1|0|0|0");
    check("paragraphs that look like terms",
        HEAD "DESCRIPTION\n"
        I7 "This paragraph ends a sentence here.  Then it goes on with two spaces after the\n"
        I7 "full stop, as typists do.\n\n"
        I7 "Note:  this line has a gap after a label and is not a term either.\n\n"
        I7 "1.     A numbered item with a gap.\n"
        I7 "o      A bullet item with a gap.\n\n"
        I7 "ended.  Optional trailing characters follow, and the next line is a continuation\n"
        D7 "at a deeper column that looks like a description.\n\n"
        I7 "word   A gap form line without any sibling or continuation at its column\n"
        I7 "stays a paragraph.\n\n"
        I7 "} else {\n"
        I7 "    return 0;\n" FOOT,
        "c|1|0|0|0");
    /* An operator between its operands defines the operator; a keyword defines the negation
     * printed after it, but not the name that another program gives it. */
    check("options that do not come first",
        HEAD B "DESCRIPTION" P "\n"
        I5 U "file1" P " " B "-nt" P " " U "file2" P "\n"
        I5 "        True if file1 exists and is newer than file2.\n\n"
        I5 B "parenb" P " (" B "-parenb" P ")\n"
        I5 "        Enable (disable) parity generation.\n\n"
        I5 B "psymodel" P " (" B "--psyc-mode" P ")\n"
        I5 "        Set the psychoacoustic model.\n" FOOT,
        "t|4|4|5|file1 -nt file2|o\nn|-nt|defined|required|space|file2\nt|7|7|8|parenb (-parenb)|\nn|parenb|defined|unstated|-|\nn|-parenb|defined|none|-|\n"
        "t|10|10|11|psymodel (--psyc-mode)|\nn|psymodel|defined|unstated|-|\nn|--psyc-mode|listed|none|-|\nc|1|3|2|2");
    /* NAME and EXAMPLES define nothing; a synopsis defines only what it describes on the line. */
    check("sections that hold no definitions",
        HEAD B "NAME" P "\n"
        I7 B "-x" P " - an odd name\n\n"
        B "SYNOPSIS" P "\n"
        I7 B "demo" P " [" B "-ab" P "] [" B "-o" P " " U "file" P "]\n\n"
        I7 B "-r" P "    reads the file (an option described in the synopsis)\n\n"
        B "EXAMPLES" P "\n"
        I7 B "-z" P "\n"
        D7 "Not a definition.\n\n"
        B "OPTIONS" P "\n"
        I7 B "-a" P "     All.\n" FOOT,
        "x|-x\nx|-z\nn|-r|defined|none|-|\nn|-a|listed|none|-|\nn|-b|listed|none|-|\nn|-o|listed|required|space|file\nn|-a|defined|none|-|\nx|-ab\nc|4|2|2|0");
    /* bash defines -- and - among its options; they are terms there and nowhere else. */
    check("lone dashes among options",
        HEAD "OPTIONS\n"
        I7 "-a        Mark variables for export.\n"
        I7 "-b        Report the status of jobs at once.\n"
        I7 "--        Signal the end of options.\n"
        I7 "-         Signal the end of options, and turn off -x and -v.\n"
        I7 "-z        The last one.\n" FOOT,
        "t|6|6|6|--|oi\nt|7|7|7|-|oi\nn|--|defined|none|-|\nn|-|defined|none|-|\n"
        "w|--|end|nothing|1\np|--|0|--|defined|none|-|-|-\nw|-|operand|nothing|1\np|-|0|-|defined|none|-|-|-\nc|1|5|5|0");
    /* sips lists -o and --out and says nothing about them: listed, not defined. */
    check("terms nothing is said about",
        HEAD "OPTIONS\n"
        I7 "-r    Repair any profile problems.\n\n"
        I7 "-o file-or-directory\n"
        I7 "--out file-or-directory\n\n"
        I7 "Text after.\n" FOOT,
        "t|6|6|7|-o file-or-directory|osb\nt|7|6|7|--out file-or-directory|osb\nn|-o|listed|required|space|file-or-directory\n"
        "n|--out|listed|required|space|file-or-directory\nn|-r|defined|none|-|\nc|1|3|1|0");
    check("a page without headings", I5 "-a    All.\n" I5 "-b    Both.\n", "t|1|1|1|-a|oi\nt|2|2|2|-b|oi\nc|0|2|2|0");
    /* gcc(1) stacks eighty switches on one description, more than the lines
     * held in view: they are taken on trust and share it. A list as long that
     * nothing is said about ends up listed. */
    char page[8192]; size_t n = 0;
    n += (size_t)snprintf(page + n, sizeof(page) - n, HEAD "OPTIONS\n" I7 "-a\n" D7 "d\n");
    for (int i = 0; i < 20; i++) n += (size_t)snprintf(page + n, sizeof(page) - n, D7 "Line %d of a long description.\n", i);
    n += (size_t)snprintf(page + n, sizeof(page) - n, "\n");
    for (int i = 0; i < 40; i++) n += (size_t)snprintf(page + n, sizeof(page) - n, I7 "-m%02d\n", i);
    n += (size_t)snprintf(page + n, sizeof(page) - n, D7 "These switches share this.\n\n");
    for (int i = 0; i < 40; i++) n += (size_t)snprintf(page + n, sizeof(page) - n, I7 "-z%02d\n", i);
    n += (size_t)snprintf(page + n, sizeof(page) - n, "\n" I7 "Text at the indent of the terms ends the list.\n" FOOT);
    assert(n < sizeof(page));
    check("a stack longer than the lines in view", page,
        "t|27|27|67|-m00|os\nt|45|27|67|-m18|os\nt|66|27|67|-m39|os\nn|-m00|defined|none|-|\nn|-m39|defined|none|-|\n"
        "t|69|69|108|-z00|osb\nt|108|69|108|-z39|osb\nn|-z00|listed|none|-|\nn|-z39|listed|none|-|\nc|1|81|41|0");
    {
        mw_document *d = document_of(page);
        mw_structure *st = mw_structure_build(d, INFINITY, NULL); assert(st);
        mw_term first, last, bare;
        /* Each term of the stack knows where the shared description starts. */
        assert(mw_structure_term(st, 1, &first) && mw_structure_term(st, 40, &last) && mw_structure_term(st, 41, &bare));
        assert(!strcmp(first.text, "-m00") && first.summary_line == 67 && first.summary_column == 14);
        assert(!strcmp(last.text, "-m39") && last.summary_line == 67 && !strcmp(bare.text, "-z00") && !bare.summary_line);
        mw_structure_free(st); mw_document_free(d);
    }
    puts("term checks passed");
}

#define T(term) I7 term "\n" D7 "d\n"
static void names(void) {
    /* Every way a term names its options and shows their arguments, without styles. */
    check("alternatives and arguments",
        HEAD "OPTIONS\n"
        T("-o file, --output=file") T("--[no-]verify") T("[-+]O [shopt_option]") T("-0 ... -9") T("-<number>") T("-NUM")
        T("--raw-output / -r:") T("-w|--warnings") T("-R/--reason") T("-a | -b") T("-c or --create") T("-e --expr outfile")
        T("-fstandalone-debug -fno-standalone-debug") T("-L<start>,<end>:<file>") T("-sources device[,opt1=val1[,opt2=val2]...]")
        T("-Wa,<args>") T("-y (global)") T("-S[<key-id>], --gpg-sign[=<key-id>], --no-gpg-sign") T("-h, -?, -help, --help [arg]")
        T("--colour=[when]") T("-name pattern") T("-v:") T("-,") T("-T#, --threads=#") T("-Idir") T("-include-field -<field_spec>") FOOT,
        "n|-o|defined|required|space|file\nn|--output|defined|required|equals|file\nn|--verify|defined|none|-|\nn|--no-verify|defined|none|-|\n"
        "n|-O|defined|optional|space|[shopt_option]\nn|+O|defined|optional|space|[shopt_option]\n"
        "n|-0|defined|none|-|\nn|-5|defined|none|-|\nn|-9|defined|none|-|\nn|-<number>|defined|none|-|\nn|-NUM|defined|none|-|\n"
        "n|--raw-output|defined|none|-|\nn|-r|defined|none|-|\nn|-w|defined|none|-|\nn|--warnings|defined|none|-|\nn|-R|defined|none|-|\nn|--reason|defined|none|-|\n"
        "n|-a|defined|none|-|\nn|-b|defined|none|-|\nn|-c|defined|none|-|\nn|--create|defined|none|-|\n"
        "n|-e|defined|required|space|outfile\nn|--expr|defined|required|space|outfile\n"
        "n|-fstandalone-debug|defined|none|-|\nn|-fno-standalone-debug|defined|none|-|\n"
        "n|-L|defined|required|direct|<start>,<end>:<file>\nn|-sources|defined|required|space|device[,opt1=val1[,opt2=val2]...]\n"
        "n|-Wa|defined|required|direct|<args>\nn|-y|defined|none|-|\n"
        "n|-S|defined|optional|direct|[<key-id>]\nn|--gpg-sign|defined|optional|equals|[=<key-id>]\nn|--no-gpg-sign|defined|none|-|\n"
        "n|-h|defined|optional|space|[arg]\nn|-?|defined|optional|space|[arg]\nn|-help|defined|optional|space|[arg]\nn|--help|defined|optional|space|[arg]\n"
        "n|--colour|defined|optional|equals|[when]\nn|-name|defined|required|space|pattern\nn|-v|defined|none|-|\nn|-,|defined|none|-|\n"
        "n|-T|defined|required|direct|#\nn|--threads|defined|required|equals|#\nn|-Idir|defined|none|-|\nx|-I\n"
        /* A dash before a placeholder that is no number is part of the argument as printed. */
        "n|-include-field|defined|required|space|-<field_spec>\nx|-<field_spec>\n"
        "w|-7|option|nothing|1\np|-7|0|-7|defined|none|-|-|-");
    /* Styles split a name from a placeholder printed straight after it; a
     * placeholder alone after the dash stands for a number. */
    check("styled names",
        HEAD B "OPTIONS" P "\n"
        I7 B "-I" U "dir" P "\n" D7 "d\n"
        I7 B "-L" P "dir\n" D7 "d\n"
        I7 B "-newer" P " " U "file" P "\n" D7 "d\n"
        I7 B "-newer" U "XY" P " " U "file" P "\n" D7 "d\n"
        I7 B "-" U "n" P "\n" D7 "d\n"
        I7 B "--sort" P "=" U "key" P ", " B "-k" P " " U "key" P "\n" D7 "d\n"
        I7 B "-num" P "\n" D7 "d\n" FOOT,
        "n|-I|defined|required|direct|dir\nn|-L|defined|required|direct|dir\nn|-newer|defined|required|space|file\nn|-newer|defined|required|space|XY file\n"
        "n|-n|defined|none|-|\nn|--sort|defined|required|equals|key\nn|-k|defined|required|space|key\nn|-num|defined|none|-|\n"
        "w|-5|option|nothing|1\np|-5|0|-n|defined|none|-|5|-\np|-I/usr/include|0|-I|defined|required|direct|/usr/include|-\np|-Lbuild|0|-L|defined|required|direct|build|-\n"
        /* -newerXY file: what runs on from the name is not the argument, which the next word brings. */
        "w|-newermt|option|argument|1\np|-newermt|0|-newer|defined|required|space|suffix:mt|-\nw|-newer|option|argument|1\np|-newer|0|-newer|defined|required|space|-|-");
    /* Names printed plain with styled placeholders, as less(1) has them: the
     * styles split them, and a term goes on after "or" even where the
     * description column happens to fall there. */
    check("plain names with styled placeholders",
        HEAD B "OPTIONS" P "\n"
        I7 "-D" B "x" U "color" P " or --color=" B "x" U "color" P "\n" D7 "d\n"
        I7 "-x" U "n" P ",... or --tabs=" U "n" P ",...\n" D7 "d\n"
        I7 "-z" U "n" P " or --window=" U "n" P " or -" U "n" P "\n" D7 "d\n" FOOT,
        "t|8|8|9|-zn or --window=n or -n|o\n"
        "n|-D|defined|required|direct|xcolor\nn|--color|defined|required|equals|xcolor\nx|-Dxcolor\n"
        "n|-x|defined|required|direct|n,...\nn|--tabs|defined|required|equals|n,...\n"
        "n|-z|defined|required|direct|n\nn|--window|defined|required|equals|n\nn|-n|defined|none|-|\n"
        "w|-z5|option|nothing|1\np|-z5|0|-z|defined|required|direct|5|-\np|-7|0|-n|defined|none|-|7|-");
    /* As groff prints them through man-db: "or" set apart by wide gaps joins
     * two alternatives, a note in words is no argument, letters that a file
     * mode could hold are still a name, and a full stop ends no name. */
    check("man-db term lines",
        HEAD B "OPTIONS" P "\n"
        I7 "-b  or  --backup\n" "          Make backup files.\n\n"
        I7 B "-B" P " " U "pref" P "  or  " B "--prefix" P "=" U "pref" P "\n" "          Use the simple method.\n\n"
        I7 "-Wabi (C, Objective-C, C++ and Objective-C++ only)\n" "           Warn about code affected by changes.\n\n"
        I7 "-Wformat=n (C and C++ only)\n" "           Check calls.\n\n"
        T("--has-a=xxx") T("--color (yes|no)") T("-fno-anchors.") FOOT,
        "t|4|4|5|-b  or  --backup|o\nn|-b|defined|none|-|\nn|--backup|defined|none|-|\n"
        "n|-B|defined|required|space|pref\nn|--prefix|defined|required|equals|pref\n"
        "n|-Wabi|defined|none|-|\nn|-Wformat|defined|required|equals|n\nn|--has-a|defined|required|equals|xxx\n"
        "x|--color (yes\nn|-fno-anchors|defined|none|-|\nx|-fno-anchors.\nc|1|7|9|0");
    /* A part joined to the name and then one word: the word is the argument.
     * A note in parentheses is never one, and a sentence after the name is left alone. */
    check("name suffixes and notes",
        HEAD "OPTIONS\n"
        T("-c[:stream] codec (input/output,per-stream)") T("-hflip[:stream] (input,per-stream)") T("-q<interval> (ignored)")
        T("-t[:stream] [count]") T("-ss position (input/output)") T("-n[1,2] (no-op) If set this assumes more") FOOT,
        "n|-c|defined|required|space|[:stream] codec\nn|-hflip|defined|optional|direct|[:stream]\nn|-q|defined|required|direct|<interval>\n"
        "n|-t|defined|optional|space|[:stream] [count]\nn|-ss|defined|required|space|position\n"
        "n|-n|defined|optional|direct|[1,2] (no-op) If set this assumes more\n"
        "w|-c:v|option|argument|1\np|-c:v|0|-c|defined|required|space|suffix::v|-\nw|-c|option|argument|1\np|-c|0|-c|defined|required|space|-|-\n"
        "w|-hflip:v|option|nothing|1\np|-hflip:v|0|-hflip|defined|optional|direct|:v|-\nw|-hflip|option|nothing|1\n"
        "w|-t:a|option|optional|1\np|-t:a|0|-t|defined|optional|space|suffix::a|-\nw|-n2|option|nothing|1\np|-n2|0|-n|defined|optional|direct|2|-");
    /* Without styles -GN is indexed as printed; a word that starts the same way falls back to it. */
    check("attached placeholder without styles",
        HEAD "OPTIONS\n" T("-GN") T("-v") FOOT,
        "n|-GN|defined|none|-|\nw|-G5|option|nothing|1\np|-G5|0|-GN|defined|required|direct|5|-\np|-GN|0|-GN|defined|none|-|-|-");
    puts("name checks passed");
}

static void synopsis(void) {
    /* A cluster is listed letter by letter; an argument shown only by the synopsis is filled in. */
    check("clusters and arguments",
        HEAD B "SYNOPSIS" P "\n"
        I5 B "ls" P " [" B "-@ABC," P "] [" B "--color" P "=" U "when" P "] [" B "-D" P " " U "format" P "] [" B "-d" P " " U "date" P "] [" U "file" P " " U "..." P "]\n\n"
        B "DESCRIPTION" P "\n"
        I5 B "-A" P "      Include all entries.\n"
        I5 B "-d" P "      Use the date. The argument is shown only in the synopsis.\n" FOOT,
        "n|-@|listed|none|-|\nn|-A|listed|none|-|\nn|-B|listed|none|-|\nn|-C|listed|none|-|\nn|-,|listed|none|-|\n"
        "n|--color|listed|required|equals|when\nn|-D|listed|required|space|format\nn|-d|listed|required|space|date\n"
        "n|-A|defined|none|-|\nn|-d|defined|required|space|date\nx|-@ABC,\nc|2|2|2|0\n"
        "w|-d|option|argument|1\nw|-AB|cluster|nothing|2\np|-AB|1|-B|listed|none|-|-|-");
    /* A choice in brackets, a group with one placeholder, an option outside any bracket, and
     * bracketed words that are no clusters: one is defined whole, one reads as a word. */
    check("groups and whole words",
        HEAD B "SYNOPSIS" P "\n"
        I7 B "demo" P " [" B "--[no-]status" P "] (" B "-c" P " | " B "-C" P " | " B "--squash" P ") <commit> [" B "-pqr" P "]\n"
        I7 "     [" B "-x" P " | " B "-y" P "] " B "-o" P " " U "file" P " [" B "-lv" P "] [" B "-help" P "]\n\n"
        B "OPTIONS" P "\n"
        I7 B "-pqr" P "\n"
        D7 "One option with a three-letter name.\n"
        I7 B "-l" P "     Long.\n"
        I7 B "-v" P "     Verbose.\n" FOOT,
        "n|--status|listed|none|-|\nn|--no-status|listed|none|-|\nn|-c|listed|required|space|<commit>\nn|-C|listed|required|space|<commit>\n"
        "n|--squash|listed|required|space|<commit>\nn|-pqr|listed|none|-|\nx|-q\nn|-x|listed|none|-|\nn|-y|listed|none|-|\nn|-o|listed|unstated|-|\n"
        "n|-l|listed|none|-|\nn|-v|listed|none|-|\nn|-help|listed|none|-|\nx|-h\nn|-pqr|defined|none|-|\nc|2|3|3|0");
    puts("synopsis checks passed");
}

static void words(void) {
    mw_word word;
    char longest[MW_STRUCTURE_NAME + 2];
    check("command-line words",
        HEAD "SYNOPSIS\n"
        I7 "demo [-vxz] [-f file] [--color[=when]] [operand ...]\n\n"
        "DESCRIPTION\n"
        I7 "Text that mentions --frob and mid-day and -delete but not as words. Use --no-\n"
        I7 "append to stop appending, as -q does.\n\n"
        "OPTIONS\n"
        I7 "-x     Extract.\n"
        I7 "-z     Compress.\n"
        T("-f file, --file=file") T("-n num") T("-I<dir>") T("-<number>") T("--max-time <seconds>") T("--verbose") T("--verify")
        I7 "--color[=when]\n" D7 "Use colors.\n\n"
        "OPERANDS\n"
        I7 "bs=n     Set the block size.\n"
        I7 "if=file  Read from file.\n\n"
        "CONFIGURATION\n"
        "   save-exact\n"
        I7 "Save exact versions.\n\n"
        "EXAMPLES\n"
        I7 "demo -q -x archive\n" FOOT,
        /* --name=value, and an argument the next word must bring. */
        "w|--max-time=5|option|nothing|1\np|--max-time=5|0|--max-time|defined|required|space|5|-\nw|--max-time|option|argument|1\n"
        /* A cluster, whose last letter takes the next word or the rest of this one. */
        "w|-xzf|cluster|argument|3\np|-xzf|0|-x|defined|none|-|-|-\np|-xzf|2|-f|defined|required|space|-|-\n"
        "w|-xzfarchive|cluster|nothing|3\np|-xzfarchive|2|-f|defined|required|space|archive|-\n"
        "w|-n5|option|nothing|1\np|-n5|0|-n|defined|required|space|5|-\n"
        "w|-I/usr/include|option|nothing|1\np|-I/usr/include|0|-I|defined|required|direct|/usr/include|-\n"
        "w|-9|option|nothing|1\np|-9|0|-<number>|defined|none|-|9|-\n"
        /* An unknown long option: the one name it abbreviates, or none when two fit. */
        "w|--verb|option|nothing|1\np|--verb|0|--verb|absent|unstated|-|-|--verbose\np|--ver|0|--ver|absent|unstated|-|-|-\n"
        /* No + options here, so +x is an operand; -- ends the options and - is an operand. */
        "w|+x|operand|nothing|1\np|+x|0|+x|absent|unstated|-|-|-\nw|--|end|nothing|1\nw|-|operand|nothing|1\n"
        "w|--color|option|nothing|1\np|--color|0|--color|defined|optional|equals|-|-\np|--color=auto|0|--color|defined|optional|equals|auto|-\n"
        /* Mentions stand as words of their own; one under EXAMPLES says so; a name broken after a hyphen is joined. */
        "p|-q|0|-q|mentioned|unstated|-|-|-\nl|-q|0|2|8|0\nl|--frob|0|1|7|0\np|-d|0|-d|absent|unstated|-|-|-\n"
        "p|--no-append|0|--no-append|mentioned|unstated|-|-|-\nl|--no-append|0|1|7|0\n"
        "w|bs=4k|operand|nothing|1\np|bs=4k|0|bs|defined|required|equals|4k|-\np|if|0|if|defined|required|equals|-|-\n"
        "p|--save-exact|0|--save-exact|defined|unstated|-|-|-\nl|--save-exact|0|1|35|0\n"
        /* No word follows a single dash in this manual, so an unknown letter is named with the known ones. */
        "w|-xq|cluster|nothing|2\np|-xq|1|-q|mentioned|unstated|-|-|-\np|-v|0|-v|listed|none|-|-|-\nl|-v|0|1|4|0\n"
        "s|--colour|--color\ns|-color|--color\ns|--no-verbose|--verbose\ns|-X|-x\ns|--max-tme|--max-time\ns|--zzzzzz|");
    check("one-dash words and plus options",
        HEAD "OPTIONS\n" T("-name pattern") T("-print")
        I7 "-x     Stay on one file system.\n"
        I7 "-L     Follow links.\n"
        T("[-+]O [shopt_option]") FOOT,
        "w|-name|option|argument|1\np|-name|0|-name|defined|required|space|-|-\nw|-xL|cluster|nothing|2\n"
        /* Here -xq could be a word of its own: it is not taken apart. */
        "w|-xq|option|nothing|1\np|-xq|0|-xq|absent|unstated|-|-|-\n"
        "w|+O|option|optional|1\np|+O|0|+O|defined|optional|space|-|-\nw|+x|option|nothing|1\np|+x|0|+x|absent|unstated|-|-|-");
    /* Words that cannot be names get no parts. */
    mw_document *d = document_of(HEAD "OPTIONS\n" T("-a") FOOT);
    mw_structure *s = mw_structure_build(d, INFINITY, NULL); assert(s);
    memset(longest, 'a', sizeof(longest) - 1); longest[0] = '-'; longest[sizeof(longest) - 1] = '\0';
    const char *bad[] = {"", longest, "-\xff", "-a\tb", "\x7f"}, *close[MW_SUGGESTIONS];
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert(mw_structure_interpret(s, d, &bad[i], 1, &word, INFINITY, NULL) && !word.count && word.kind == MW_WORD_OPERAND);
        assert(i == 2 || i == 3 || i == 4 || !mw_structure_suggest(s, bad[i], close));
    }
    mw_structure_free(s); mw_document_free(d);
    puts("word checks passed");
}

/* What must hold for the structure of any document at all. */
#define BOUND (MW_STRUCTURE_HEADINGS * 20U + MW_STRUCTURE_TERMS * 40U + MW_STRUCTURE_NAMES * 24U + MW_STRUCTURE_TEXT + 1U + 256U)
static void verify(const mw_structure *s, mw_document *d) {
    mw_structure_info info; mw_heading h; mw_term t; mw_name n;
    size_t lines = mw_document_lines(d), previous = 0;
    mw_structure_describe(s, &info);
    assert(info.lines == lines && info.headings <= MW_STRUCTURE_HEADINGS && info.terms <= MW_STRUCTURE_TERMS && info.names <= MW_STRUCTURE_NAMES);
    assert(info.bytes <= BOUND && info.options <= info.names && info.others <= info.terms);
    assert(info.name == MW_STRUCTURE_NONE || info.name < info.headings);
    assert(info.synopsis == MW_STRUCTURE_NONE || info.synopsis < info.headings);
    for (size_t i = 0; i < info.headings; i++) {
        assert(mw_structure_heading(s, i, &h) && h.line > previous && h.line <= h.end_line && h.end_line <= lines);
        assert((h.level == 1 && h.parent == MW_STRUCTURE_NONE) || (h.level == 2 && (h.parent == MW_STRUCTURE_NONE || h.parent < i)));
        assert(strlen(h.title) <= MW_STRUCTURE_TERM && mw_utf8(h.title, strlen(h.title)));
        assert(mw_structure_heading_at(s, h.line) == i);
        previous = h.line;
    }
    assert(!mw_structure_heading(s, info.headings, &h));
    previous = 0;
    for (size_t i = 0; i < info.terms; i++) {
        assert(mw_structure_term(s, i, &t) && t.term_line > previous && t.line >= 1 && t.line <= t.term_line && t.term_line <= t.end_line && t.end_line <= lines);
        assert(t.summary_line <= lines && (t.heading == MW_STRUCTURE_NONE || t.heading < info.headings) && (t.parent == MW_STRUCTURE_NONE || t.parent < i));
        assert(t.first_name <= info.names && t.names <= info.names - t.first_name);
        assert(strlen(t.text) <= MW_STRUCTURE_TERM && mw_utf8(t.text, strlen(t.text)));
        assert(mw_structure_term_from(s, t.term_line) == i);
        previous = t.term_line;
    }
    assert(!mw_structure_term(s, info.terms, &t) && mw_structure_term_from(s, lines + 1) == MW_STRUCTURE_NONE);
    for (size_t i = 0; i < info.names; i++) {
        assert(mw_structure_name(s, i, &n));
        size_t length = strlen(n.name), argument = strlen(n.argument);
        assert(length >= 1 && length <= MW_STRUCTURE_NAME && mw_utf8(n.name, length) && argument <= 96 && mw_utf8(n.argument, argument));
        assert(n.kind <= MW_ARGUMENT_OPTIONAL && n.attach <= MW_ATTACH_DIRECT && (n.level == MW_FOUND_LISTED || n.level == MW_FOUND_DEFINED));
        assert((n.term == MW_STRUCTURE_NONE || n.term < info.terms) && n.line >= 1 && n.line <= lines);
        assert(n.level == MW_FOUND_LISTED || n.term != MW_STRUCTURE_NONE);
    }
    assert(!mw_structure_name(s, info.names, &n));
}
/* A document of count entries written from a pattern, in which "%zu" stands for
 * the entry's number and "%0120zu" for that number padded to 120 digits. */
static mw_document *lined(size_t count, const char *first, const char *pattern) {
    mw_document *d = mw_document_create(); assert(d);
    char line[1024];
    assert(mw_document_feed(d, first, strlen(first)));
    for (size_t i = 0; i < count; i++) {
        size_t used = 0;
        for (const char *p = pattern; *p;) {
            int n;
            if (!strncmp(p, "%zu", 3)) { n = snprintf(line + used, sizeof(line) - used, "%zu", i); p += 3; }
            else if (!strncmp(p, "%0120zu", 7)) { n = snprintf(line + used, sizeof(line) - used, "%0120zu", i); p += 7; }
            else { n = snprintf(line + used, sizeof(line) - used, "%c", *p); p++; }
            assert(n > 0 && (size_t)n < sizeof(line) - used);
            used += (size_t)n;
        }
        assert(used && mw_document_feed(d, line, used));
    }
    assert(mw_document_finish(d));
    return d;
}
static mw_structure *limited(mw_document *d, int truncated, mw_structure_info *info) {
    const char *error = NULL;
    mw_structure *s = mw_structure_build(d, INFINITY, &error);
    assert(s);
    verify(s, d);
    mw_structure_describe(s, info);
    assert(info->truncated == truncated);
    return s;
}
static void limits(void) {
    mw_structure_info info; mw_structure *s; mw_document *d; mw_name name;
    const char *error = NULL;
    /* More headings, terms, names and text than are kept: each stops at its limit and says so. */
    d = lined(MW_STRUCTURE_HEADINGS + 76, "", "H%zu\n     text\n\n");
    s = limited(d, 1, &info); assert(info.headings == MW_STRUCTURE_HEADINGS);
    mw_structure_free(s); mw_document_free(d);
    d = lined(MW_STRUCTURE_TERMS + 808, "OPTIONS\n", "       --opt%zu\n              d\n");
    s = limited(d, 1, &info); assert(info.terms == MW_STRUCTURE_TERMS && info.names == MW_STRUCTURE_TERMS && info.options == MW_STRUCTURE_TERMS);
    mw_structure_free(s); mw_document_free(d);
    d = lined(3000, "OPTIONS\n", "       -a%zu, -b%zu, -c%zu, -d%zu, -e%zu, -f%zu, -g%zu, -h%zu\n              d\n");
    s = limited(d, 1, &info); assert(info.names == MW_STRUCTURE_NAMES && info.terms == MW_STRUCTURE_NAMES / 8);
    mw_structure_free(s); mw_document_free(d);
    d = lined(2000, "OPTIONS\n", "       --%0120zu <an-argument-that-is-as-long-as-the-longest-argument-kept-and-then-some-more-of-it-to-be-cut-off-at-the-limit>\n              d\n");
    s = limited(d, 1, &info); assert(info.terms < 2000 && info.terms > 400 && info.bytes <= BOUND && info.bytes > MW_STRUCTURE_TEXT);
    assert(mw_structure_name(s, 0, &name) && strlen(name.name) == 122 && strlen(name.argument) == 96);
    mw_structure_free(s); mw_document_free(d);
    /* An ordinary page costs a few kilobytes. */
    d = lined(40, "OPTIONS\n", "       -a%zu, --long-%zu <value>\n              Description.\n");
    s = limited(d, 0, &info); assert(info.terms == 40 && info.names == 80 && info.bytes < 8192);
    mw_structure_free(s); mw_document_free(d);
    /* A name longer than the limit is not indexed, and the rest of a line that was split is no term. */
    {
        char page[8192]; size_t n = 0;
        n += (size_t)snprintf(page + n, sizeof(page) - n, "OPTIONS\n       --");
        memset(page + n, 'a', 200); n += 200;
        n += (size_t)snprintf(page + n, sizeof(page) - n, "\n              d\n       -x ");
        memset(page + n, 'y', 3000); n += 3000;
        n += (size_t)snprintf(page + n, sizeof(page) - n, "\n              d\n       -k\n              d\n");
        d = document_from(page, n);
        s = limited(d, 0, &info); assert(info.terms == 1 && info.names == 1 && mw_structure_name(s, 0, &name) && !strcmp(name.name, "-k"));
        mw_structure_free(s); mw_document_free(d);
    }
    /* Terms nested deeper than the blocks followed, then back to the margin. */
    d = mw_document_create(); assert(d);
    for (size_t i = 0; i < 400; i++) {
        char line[512]; size_t indent = 2 + (i < 200 ? i : 400 - i) * 2;
        memset(line, ' ', indent);
        int n = snprintf(line + indent, sizeof(line) - indent, "-n%zu  text\n", i);
        assert(mw_document_feed(d, line, indent + (size_t)n));
    }
    assert(mw_document_finish(d));
    s = limited(d, 0, &info); assert(info.terms == 400);
    mw_structure_free(s); mw_document_free(d);
    /* Every line a term, far more than are kept: the cost stays bounded and the deadline is honoured. */
    d = lined(60000, "OPTIONS\n", "       -o%zu  text %zu\n");
    s = limited(d, 1, &info); assert(info.terms == MW_STRUCTURE_TERMS && info.lines == 60001);
    mw_structure_free(s);
    assert(!mw_structure_build(d, 0, &error) && !strcmp(error, "timeout"));
    mw_document_free(d);
    /* The deadline also holds where nothing but blank lines is read, and for the search of the text. */
    d = lined(50000, "OPTIONS\n", "\n");
    assert(!mw_structure_build(d, 0, &error) && !strcmp(error, "timeout"));
    s = limited(d, 0, &info); assert(info.lines == 50001 && !info.terms);
    {
        mw_word word; const char *asked = "--nowhere";
        assert(!mw_structure_interpret(s, d, &asked, 1, &word, 0, &error) && !strcmp(error, "timeout"));
        assert(mw_structure_interpret(s, d, &asked, 1, &word, INFINITY, &error) && word.count == 1 && word.parts[0].found == MW_FOUND_ABSENT);
    }
    mw_structure_free(s); mw_document_free(d);
    /* A page shorter than the interval between two looks at the clock is always built. */
    d = lined(100, "OPTIONS\n", "       -o%zu  text\n");
    s = mw_structure_build(d, 0, &error); assert(s);
    mw_structure_free(s); mw_document_free(d);
    assert(!mw_structure_build(NULL, INFINITY, &error) && !strcmp(error, "storage_error"));
    mw_structure_free(NULL);
    puts("limit checks passed");
}

static uint64_t draw(uint64_t *state) {
    *state ^= *state << 13; *state ^= *state >> 7; *state ^= *state << 17;
    return *state;
}
/* Generated documents: pieces of pages in any order and at any indent, mixed
 * with random bytes. Nothing but the seed decides them. */
static void fuzz(uint64_t seed, size_t documents) {
    static const char *const pieces[] = {
        "DEMO(1)                 General Commands Manual                DEMO(1)\n", "\n", "\n\n\n", B "NAME" P "\n", B "SYNOPSIS" P "\n",
        "OPTIONS\n", B "EXAMPLES" P "\n", "   " B "A Subsection" P "\n", "   save-exact\n", "DESCRIPTION\n",
        B "demo" P " [" B "-abc" P "] [" B "-o" P " " U "file" P "] [" B "--[no-]color" P "[=" U "when" P "]] (" B "-x" P " | " B "-y" P ") <arg>\n",
        "demo [-xzv] [-f file] [--color[=when]] [operand ...]\n", B "-a" P "      Include entries.\n", "-m, --max-time <seconds>\n",
        "Set the maximum time in seconds that the transfer may take.\n", "-o file, --output=file\n", "--[no-]verify\n", "[-+]O [shopt_option]\n",
        "-0 ... -9\n", "-<number>\n", B "-I" U "dir" P "\n", B "-L" P "dir\n", "-S[<key-id>], --gpg-sign[=<key-id>], --no-gpg-sign\n",
        "o   -D, --save-dev: Package will appear in your devDependencies.\n", "-   a dash bullet\n", "--        Signal the end of options.\n",
        "-c string If the -c option is present, then commands are read from string.\n", B "-o" P " " U "flags" P " numerically specify the flags\n",
        "-fa=one, -fb=two,\n", "get [-afpR] remote-path\n", B "install" P " " U "package" P "\n", "bs=n     Set the block size.\n",
        U "file1" P " " B "-nt" P " " U "file2" P "\n", B "parenb" P " (" B "-parenb" P ")\n", "Note:  a label.\n", "This ends here.  Then it goes on.\n",
        "-map 0:v:0 -c:v libx264 -   \\\n", "---1----2----4----7\n", "-rw-r--r--  1 root  wheel  512 Jan  1 00:00 file\n", "Use --no-\n", "append to stop.\n",
        "-T#, --threads=#\n", "-h, -?, -help, --help [arg]\n", "\xc3\xa9t\xc3\xa9 \xe2\x80\x94 -\xc3\xa9, --\xc3\xa9t\xc3\xa9=\xe6\x97\xa5\xe6\x9c\xac\n",
        "demo 1.0                         2026-01-01                         DEMO(1)\n", "-x,", "[", "--", "  ", "=", "<", "|", ":\n"};
    /* Whole entries as the two layouts print them. */
    static const char *const blocks[] = {
        B "OPTIONS" P "\n" I7 B "-a" P ", " B "--all" P "\n" D7 "Include everything.\n\n",
        I7 "-m, --max-time <seconds>\n" D7 "Set the maximum time in seconds.\n\n" D7 "See also --connect-timeout.\n\n",
        I7 B "-p" P " " U "principal" P "\n\n" I7 B "--principal" P "=" U "principal" P "\n" D7 "The principal to use.\n\n",
        I5 B "-a" P "      Include directory entries whose names begin with a dot.\n\n" I5 B "-D" P " " U "format" P "\n" I5 "        Use the format.\n\n",
        I5 "The following options are available:\n" I5 "-c      Create a new archive.\n" I5 "-r      Like -c, but append.\n",
        I7 "--color[=when]\n" D7 "Use colors:\n\n" D7 "always\n" D7 "       Always.\n\n" D7 "-x     A nested option.\n\n",
        I7 B "install" P " " U "package" P "\n" D7 "Install a package.\n\n" I7 B "get" P " [" B "-afpR" P "] " U "path" P "\n" D7 "Retrieve it.\n\n",
        B "SYNOPSIS" P "\n" I7 B "demo" P " [" B "-abc" P "] [" B "-o" P " " U "file" P "] [" B "--color" P "[=" U "when" P "]]\n\n",
        "SYNOPSIS\n" I5 "demo [-vxz] [-f file] (-c | -C) <commit>\n\n" "DESCRIPTION\n" I5 "Text about --frob and -q.\n\n",
        I7 "-o file-or-directory\n" I7 "--out file-or-directory\n\n", I7 B "--verbose" P "\n" I7 "Print more about what is done.\n\n",
        I7 "-fa=one, -fb=two,\n" I7 "-fc=three\n" D7 "Turn on a sanitizer.\n\n", B "EXAMPLES" P "\n" I7 "demo -q -x archive\n\n",
        I7 "bs=n     Set the block size.\n" I7 "if=file  Read from file.\n\n", I7 "-a        Mark.\n" I7 "--        End of options.\n" I7 "-         The same.\n"};
    static const char *const asked[] = {"-a", "--color", "-xzf", "--max-time=5", "-9", "+x", "--", "-", "install", "bs=4k", "--no-append",
        "-I/usr/include", "--verb", "-\xc3\xa9", "--no-color", "-abc", "save-exact", "--save-exact", "-G5", "-nt", "-n5"};
    const size_t kinds = sizeof(pieces) / sizeof(pieces[0]), questions = sizeof(asked) / sizeof(asked[0]), entries = sizeof(blocks) / sizeof(blocks[0]);
    static char page[16384];
    uint64_t state = seed;
    size_t terms = 0, names = 0;
    for (size_t i = 0; i < documents; i++) {
        size_t size = 0, count = draw(&state) % 48;
        if (i % 512 == 511) count = 600; /* Now and then a long one. */
        for (size_t k = 0; k < count && size < sizeof(page) - 4096; k++) {
            uint64_t pick = draw(&state);
            unsigned choice = (unsigned)(pick % 100);
            if (choice < 40) {
                const char *block = blocks[(pick >> 24) % entries];
                memcpy(page + size, block, strlen(block)); size += strlen(block);
            } else if (choice < 75) {
                /* A piece of a page, most often at one of the usual indents. */
                static const size_t indents[] = {0, 0, 3, 5, 5, 7, 7, 7, 13, 14, 14, 22};
                size_t indent = (pick >> 8) % 16 < 12 ? indents[(pick >> 8) % 16] : (pick >> 16) % 40;
                const char *piece = pieces[(pick >> 24) % kinds];
                if (piece[0] != '\n' && (pick >> 40) % 8) { memset(page + size, ' ', indent); size += indent; }
                memcpy(page + size, piece, strlen(piece)); size += strlen(piece);
            } else if (choice < 86) {
                size_t n = 1 + (pick >> 8) % 60;
                for (size_t j = 0; j < n; j++) page[size++] = (char)(draw(&state) >> 24);
            } else if (choice < 95) {
                /* A piece with some of its bytes changed. */
                const char *piece = pieces[(pick >> 24) % kinds];
                size_t n = strlen(piece);
                memcpy(page + size, piece, n);
                for (size_t j = 0; j < 3 && n; j++) page[size + draw(&state) % n] = (char)(draw(&state) >> 24);
                size += n;
            } else {
                size_t n = (pick >> 8) % 3000;
                memset(page + size, (pick >> 32) % 4 ? '-' : 'x', n); size += n;
                if ((pick >> 36) % 2) page[size++] = '\n';
            }
        }
        mw_document *d = document_from(page, size);
        const char *error = NULL;
        mw_structure *s = mw_structure_build(d, INFINITY, &error);
        assert(s);
        verify(s, d);
        mw_structure_info info; mw_structure_describe(s, &info);
        terms += info.terms; names += info.names;
        /* Words read against whatever was indexed, some of them made of random bytes. */
        mw_word read[4]; const char *words_[4], *close[MW_SUGGESTIONS];
        char random_word[24]; size_t length = draw(&state) % (sizeof(random_word) - 1);
        for (size_t j = 0; j < length; j++) random_word[j] = (char)(draw(&state) >> 24);
        random_word[length] = '\0';
        for (size_t j = 0; j < 3; j++) words_[j] = asked[draw(&state) % questions];
        words_[3] = random_word;
        assert(mw_structure_interpret(s, d, words_, 4, read, INFINITY, &error));
        for (size_t j = 0; j < 4; j++) {
            assert(read[j].count <= MW_WORD_PARTS && read[j].kind <= MW_WORD_OPERAND && read[j].next <= MW_NEXT_OPTIONAL);
            for (size_t k = 0; k < read[j].count; k++) {
                const mw_word_part *part = &read[j].parts[k];
                assert(strlen(part->name) <= MW_STRUCTURE_NAME && part->count <= MW_WORD_HITS && part->count <= part->total);
                assert(part->found <= MW_FOUND_DEFINED && (part->found == MW_FOUND_ABSENT) == !part->total);
                assert(!part->has_value || part->value_offset <= strlen(words_[j]));
                for (size_t hit = 0; hit < part->count; hit++)
                    assert(part->found == MW_FOUND_MENTIONED ? part->hits[hit] >= 1 && part->hits[hit] <= info.lines :
                           part->by_heading ? part->hits[hit] < info.headings : part->hits[hit] < info.names);
            }
            size_t suggested = mw_structure_suggest(s, words_[j], close);
            assert(suggested <= MW_SUGGESTIONS);
            for (size_t k = 0; k < suggested; k++) assert(strlen(close[k]) <= MW_STRUCTURE_NAME);
        }
        mw_structure_free(s); mw_document_free(d);
    }
    printf("%zu generated documents passed (%zu terms, %zu names)\n", documents, terms, names);
    assert(terms > documents / 4 && names > documents / 4); /* The generator does reach the analysis. */
}

int main(int argc, char **argv) {
    static const uint64_t seeds[] = {0x9e3779b97f4a7c15ULL, 0xbf58476d1ce4e5b9ULL, 0x94d049bb133111ebULL,
                                     0x2545f4914f6cdd1dULL, 0xd6e8feb86659fd93ULL, 0xa0761d6478bd642fULL};
    const char *mode = argc > 1 ? argv[1] : "all";
    int all = !strcmp(mode, "all");
    /* Headings, terms, the names they give, the names a synopsis lists and
     * command-line words: one case, as a target takes eight at most. */
    if (all || !strcmp(mode, "rules")) { outline(); terms(); names(); synopsis(); words(); }
    if (all || !strcmp(mode, "limits")) limits();
    /* 20,484 documents in six parts: each document costs three temporary
     * files, and a part must stay inside a case's time limit on a busy host. */
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); i++) {
        char part[16];
        snprintf(part, sizeof(part), "fuzz%zu", i + 1);
        if (all || !strcmp(mode, part)) fuzz(seeds[i], 3414);
    }
    return 0;
}

/* cases: formats lists hostile ranking paging limits installed fuzz */
#include "search.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Index lines marked macOS were printed by `man -k` on macOS 26.5 and those
 * marked man-db by man-db 2.12.0 on Ubuntu 24.04. The mandoc shapes follow
 * its documented output and were not captured from a running system. */

static mw_search *fed(const char *query, const char *section, const char *const *lines) {
    mw_search *s = mw_search_create(query, section);
    for (size_t i = 0; lines && lines[i]; i++) mw_search_line(s, lines[i], strlen(lines[i]));
    return s;
}
static double number(const mw_search *s, const char *key) {
    cJSON *data = mw_search_result(s, 1, 1);
    double value = mw_get(data, key)->valuedouble;
    cJSON_Delete(data); return value;
}
/* A page of results as "topic(section) topic(section)". */
static const char *page(const mw_search *s, size_t start, size_t limit) {
    static char text[16384];
    cJSON *data = mw_search_result(s, start, limit);
    size_t used = 0;
    *text = '\0';
    for (const cJSON *r = mw_get(data, "results")->child; r; r = r->next) {
        int n = snprintf(text + used, sizeof(text) - used, "%s%s(%s)", used ? " " : "", mw_string(mw_get(r, "topic")), mw_string(mw_get(r, "section")));
        assert(n > 0 && (size_t)n < sizeof(text) - used); used += (size_t)n;
    }
    cJSON_Delete(data); return text;
}
static void expect(const mw_search *s, const char *wanted) {
    const char *got = page(s, 1, MW_SEARCH_LIMIT);
    if (strcmp(got, wanted)) { fprintf(stderr, "wanted: %s\n   got: %s\n", wanted, got); abort(); }
}
/* One result as "topic(section) description [word:in word:in]". */
static const char *detail(const mw_search *s, size_t position) {
    static char text[1024];
    cJSON *data = mw_search_result(s, position, 1);
    const cJSON *r = mw_get(data, "results")->child;
    size_t used = 0;
    *text = '\0';
    if (r) {
        const char *description = mw_string(mw_get(r, "description"));
        used = (size_t)snprintf(text, sizeof(text), "%s(%s) %s [", mw_string(mw_get(r, "topic")), mw_string(mw_get(r, "section")), description ? description : "-");
        for (const cJSON *first = mw_get(r, "matched")->child, *m = first; m && used < sizeof(text); m = m->next)
            used += (size_t)snprintf(text + used, sizeof(text) - used, "%s%s:%s", m == first ? "" : " ", mw_string(mw_get(m, "word")), mw_string(mw_get(m, "in")));
        if (used < sizeof(text)) snprintf(text + used, sizeof(text) - used, "]");
    }
    cJSON_Delete(data); return text;
}
static void expect_detail(const mw_search *s, size_t position, const char *wanted) {
    const char *got = detail(s, position);
    if (strcmp(got, wanted)) { fprintf(stderr, "wanted: %s\n   got: %s\n", wanted, got); abort(); }
}

static void formats(void) {
    const char *const macos[] = {
        "printf(1)                - formatted output",
        "printf(3), fprintf(3), sprintf(3), snprintf(3), asprintf(3), dprintf(3), vprintf(3), vfprintf(3), vsprintf(3), vsnprintf(3), vasprintf(3), vdprintf(3) - formatted output conversion",
        "asprintf_l(3), dprintf_l(3), fprintf_l(3), printf_l(3), snprintf_l(3), sprintf_l(3) - formatted output conversion",
        "ber_alloc_t(3), ber_flush(3), ber_flush2(3), ber_printf(3), ber_put_int(3) - OpenLDAP LBER simplified Basic Encoding Rules library routines for encoding",
        "fmtcheck(3)              - sanitizes user-supplied printf(3)-style format string",
        "format(ntcl)             - Format a string in the style of sprintf",
        "xprintf(5)               - extensible printf",
        "printf(1)                - formatted output", /* Listed again from a second manual directory. */
        NULL};
    mw_search *s = fed("printf", NULL, macos);
    /* The exact names; then where the word is or begins a word, by section
     * and by how it matched; then where it lies inside a word, shorter names first. */
    expect(s, "printf(1) printf(3) xprintf(5) printf_l(3) ber_printf(3) fmtcheck(3) "
        "dprintf(3) fprintf(3) sprintf(3) vprintf(3) asprintf(3) snprintf(3) vdprintf(3) vfprintf(3) vsprintf(3) "
        "dprintf_l(3) fprintf_l(3) sprintf_l(3) vasprintf(3) vsnprintf(3) asprintf_l(3) snprintf_l(3) format(ntcl)");
    expect_detail(s, 1, "printf(1) formatted output [printf:name]");
    expect_detail(s, 3, "xprintf(5) extensible printf [printf:description]");
    expect_detail(s, 23, "format(ntcl) Format a string in the style of sprintf [printf:description]");
    assert(number(s, "total_results") == 23 && number(s, "dropped_entries") == 0 && number(s, "truncated_entries") == 0);
    mw_search_free(s);

    const char *const man_db[] = {
        "PA_FLAG_LONG_DOUBLE (3const) - define custom behavior for printf-like functions",
        "asprintf (3)         - print to allocated string",
        "printf (3)           - formatted output conversion",
        "printf.h (3head)     - define custom behavior for printf-like functions",
        "register_printf_modifier (3) - define custom behavior for printf-like functions",
        "printf_arginfo_size_function (3type) - define custom behavior for printf-like functions",
        /* man-db names the page an alias refers to, and cuts what is wider than the line. */
        "sprintf (3) [printf] - formatted output conversion",
        "gnutls_certificate_set_ocsp_status_request_fun... (3) - printf of a long name",
        "aarch64-linux-gnu-objcopy (1) - copy and translate object files, and a description that the line width of printf c...",
        NULL};
    s = fed("printf", NULL, man_db);
    expect(s, "printf(3) aarch64-linux-gnu-objcopy(1) register_printf_modifier(3) printf.h(3head) "
        "printf_arginfo_size_function(3type) PA_FLAG_LONG_DOUBLE(3const) sprintf(3) asprintf(3)");
    expect_detail(s, 7, "sprintf(3) formatted output conversion [printf:name]");
    assert(number(s, "dropped_entries") == 1); /* The name man-db shortened cannot be read. */
    mw_search_free(s);

    const char *const mandoc[] = {
        "fprintf, printf, snprintf, sprintf(3) - formatted output conversion",
        "printf(1) - formatted output",
        "wprintf, fwprintf(3, 3p) - formatted wide character output",
        "apm(4/amd64) - advanced power management for printf",
        NULL};
    s = fed("printf", NULL, mandoc);
    expect(s, "printf(1) printf(3) apm(4) fprintf(3) sprintf(3) wprintf(3) fwprintf(3) snprintf(3) wprintf(3p) fwprintf(3p)");
    mw_search_free(s);

    /* A description may hold the separator, parentheses and nothing at all. */
    const char *const descriptions[] = {
        "gslp(1)                  - Format and print text using ghostscript gsbj - Format and print text for BubbleJet printer",
        "Archive::Zip::Tree(3pm)  - (DEPRECATED) methods for adding/extracting trees using Archive::Zip",
        "gsempty(1)               -",
        "gsbare(1)",
        NULL};
    s = fed("gs zip", NULL, descriptions);
    expect(s, "gslp(1) gsbare(1) gsempty(1) Archive::Zip::Tree(3pm)");
    expect_detail(s, 1, "gslp(1) Format and print text using ghostscript gsbj - Format and print text for BubbleJet printer [gs:name]");
    expect_detail(s, 2, "gsbare(1) - [gs:name]");
    expect_detail(s, 3, "gsempty(1) - [gs:name]");
    expect_detail(s, 4, "Archive::Zip::Tree(3pm) (DEPRECATED) methods for adding/extracting trees using Archive::Zip [zip:name]");
    mw_search_free(s);
    puts("macOS, man-db and mandoc index line checks passed");
}
static void lists(void) {
    /* The macOS line for the shell built-ins, shortened: about 100 names in the original. */
    const char *const builtins[] = {
        "builtin(1), !(1), %(1), .(1), :(1), @(1), [(1), {(1), }(1), alias(1), alloc(1), bg(1), bind(1), bindkey(1), break(1), "
        "printenv(1), printf(1), pushd(1), pwd(1), read(1), ls-F(1), which(1), while(1) - shell built-in commands",
        NULL};
    mw_search *s = fed("shell", NULL, builtins);
    expect(s, "[(1) bg(1) pwd(1) bind(1) ls-F(1) read(1) alias(1) alloc(1) break(1) pushd(1) which(1) while(1) printf(1) bindkey(1) builtin(1) printenv(1)");
    assert(number(s, "dropped_entries") == 7); /* ! % . : @ { } are not names read_manual takes. */
    mw_search_free(s);
    s = fed("printf", NULL, builtins);
    expect(s, "printf(1)"); /* The other names on the line do not match the word. */
    assert(number(s, "dropped_entries") == 7);
    mw_search_free(s);

    const char *const suffixes[] = {
        "SSL_read(3ssl), SSL_read_ex(3ssl), SSL_peek(3ssl) - read bytes from a TLS/SSL connection",
        "read(2), pread(2), readv(2) - read input",
        "read(ntcl)               - Read from a channel",
        "Tcl_Read(3tcl), Tcl_ReadChars(3tcl) - buffered I/O facilities using channels",
        "IO::Handle(3pm)          - supply object methods for I/O handles, such as read",
        "creatbyproc.d(1m)        - snoop creat()s by process name, read with DTrace",
        "addch(3x), waddch(3x), echochar(3x) - add a character (with attributes) to a curses window, then read",
        "glReadPixels(3G)         - read a block of pixels from the frame buffer",
        "read(1p), read(3p), read(0p), read(p), read(o), read(l) - sections other systems use",
        NULL};
    s = fed("read", NULL, suffixes);
    /* Exact names by section. Then section by section: names that start with the word,
     * hold it as a word or begin a word with it, and descriptions. */
    expect(s, "read(1p) read(2) read(3p) read(l) read(ntcl) creatbyproc.d(1m) readv(2) pread(2) SSL_read(3ssl) SSL_read_ex(3ssl) "
        "addch(3x) waddch(3x) echochar(3x) SSL_peek(3ssl) glReadPixels(3G) Tcl_Read(3tcl) Tcl_ReadChars(3tcl) IO::Handle(3pm)");
    assert(number(s, "dropped_entries") == 3); /* Sections 0p, p and o are not ones read_manual takes. */
    mw_search_free(s);
    s = fed("read", "3ssl", suffixes);
    expect(s, "SSL_read(3ssl) SSL_read_ex(3ssl) SSL_peek(3ssl)");
    mw_search_free(s);
    s = fed("read", "3", suffixes);
    expect(s, ""); /* A section is exact: 3 does not take 3ssl, on any system. */
    mw_search_free(s);

    /* A name without a section takes the sections of the next name that has them. */
    const char *const backwards[] = {
        "one, two(3), three, four (5), five(1, 8) - numbered names",
        "six(7), seven - a last name without a section",
        NULL};
    s = fed("numbered last", NULL, backwards);
    expect(s, "five(1) five(8) four(5) three(5) six(7) one(3) two(3)");
    assert(number(s, "dropped_entries") == 1);
    mw_search_free(s);
    puts("name list, section suffix and section filter checks passed");
}
static void feed(mw_search *s, const char *text) {
    mw_document *d = mw_document_create(); assert(d);
    assert(mw_document_feed(d, text, strlen(text)) && mw_document_finish(d));
    assert(!mw_search_document(s, d, mw_now() + 10000));
    mw_document_free(d);
}
static void hostile(void) {
    /* Malformed lines from the macOS index. */
    const char *const malformed[] = {
        "@TSET@(1), reset(1) - terminal initialization",
        "arkitd(8), Other_name_for_same_program()(8), Yet another name for the same program.(8) - This line parsed for whatis database",
        "GetFileInfo(1), /usr/bin/GetFileInfo(1) - get attributes of files and directories (DEPRECATED)",
        "curl_maprintf(3), curl_msprintf curl_mvaprintf(3), curl_mvfprintf(3) - formatted output conversion",
        "CC_SHA(3cc), CC_SHA1_Init CC_SHA1_Update CC_SHA1_Final CC_SHA1(3cc) - CC_SHA224_Init CC_SHA224_Update",
        "cupsaccept/cupsreject(8) - accept/reject jobs sent to a destination",
        "-(8), .rhosts(5), ::xml::parser(n), Socket\"(3pm), shazam custom-catalog create(1), nZ=0(1) - a program",
        "builtin(1), !(1) - a program", NULL};
    mw_search *s = fed("whatis attributes init terminal", NULL, malformed);
    expect(s, "reset(1) GetFileInfo(1) arkitd(8) CC_SHA(3cc)");
    assert(number(s, "dropped_entries") == 14); /* Counted whether or not the line matched a word. */
    mw_search_free(s);

    const char *const shapes[] = {
        "", "   ", ")", "(", "()", ")(", "((((", "))))", ",,,,", " - ", " - x", "x - ", "(1) - x", "x(1", "x1) - x", "x() - x", "x( ) - x",
        "x(1)(1) - x", "x((1) - x", "x(1)) - x", "x(1,) - x", "x(,1) - x", "x(1,,8) - x", "x[1] - x", "[x](1) - x", "x(1) [ - x", "x(1) ] - x",
        "x(1) [y - x", "x [y] (1) - x", ", x(1), - x", "x(1),, y(1) - x", "x(/1) - x", "x(1/) - x", "x - (1) - x", "- x(1) - x", "x(1)-x",
        "x(1) -x", "x(1)- x", "x(1) - - - x", "nothing appropriate", "x: nothing appropriate.", NULL};
    s = fed("x", NULL, shapes);
    expect(s, "x(1) x(8) y(1)"); /* Only what has the shape name(section) survives. */
    expect_detail(s, 1, "x(1) - - x [x:name]");
    assert(number(s, "dropped_entries") == 35);
    mw_search_free(s);

    /* Control characters, bytes that are not UTF-8 and embedded NULs never reach a result. */
    s = fed("x", NULL, NULL);
    const char control[] = "x(1) - a\033[31mb", invalid[] = "x(1) - caf\xe9", cut[] = "x(1) - caf\xc3", nul[] = "x(1)\0 - x", tab[] = "x(1)\t- x";
    mw_search_line(s, control, sizeof(control) - 1); mw_search_line(s, invalid, sizeof(invalid) - 1);
    mw_search_line(s, cut, sizeof(cut) - 1); mw_search_line(s, nul, sizeof(nul) - 1); mw_search_line(s, tab, sizeof(tab) - 1);
    assert(number(s, "total_results") == 0 && number(s, "dropped_entries") == 5);
    mw_search_free(s);

    /* Lengths at their limits: a name of 128 bytes and a section of 16 are read_manual's longest. */
    char line[MW_SEARCH_LINE + 64], name[160], wanted[400];
    s = fed("x", NULL, NULL);
    memset(name, 'x', sizeof(name));
    snprintf(line, sizeof(line), "%.128s(1abcdefghijklmno) - x", name); mw_search_line(s, line, strlen(line));
    snprintf(line, sizeof(line), "%.129s(1) - x", name); mw_search_line(s, line, strlen(line));
    snprintf(line, sizeof(line), "x(1abcdefghijklmnop) - x"); mw_search_line(s, line, strlen(line));
    snprintf(wanted, sizeof(wanted), "%.128s(1abcdefghijklmno)", name);
    expect(s, wanted);
    assert(number(s, "dropped_entries") == 2);
    mw_search_free(s);

    /* A long description is cut between characters and marked; quotes stay text. */
    s = fed("x", NULL, NULL);
    size_t used = (size_t)snprintf(line, sizeof(line), "x(1) - \"q\" \\ -"); /* Seven bytes, so a character straddles the cut. */
    while (used < 7 + MW_SEARCH_TEXT + 8) used += (size_t)snprintf(line + used, sizeof(line) - used, "\xc3\xa9");
    snprintf(line + used, sizeof(line) - used, " and the rest of a description");
    mw_search_line(s, line, strlen(line));
    cJSON *data = mw_search_result(s, 1, 1);
    const char *text = mw_string(mw_get(mw_get(data, "results")->child, "description"));
    assert(strlen(text) == MW_SEARCH_TEXT - 1 + 3 && mw_utf8(text, strlen(text)) && !strncmp(text, "\"q\" \\ -\xc3\xa9", 9));
    assert(!strcmp(text + strlen(text) - 5, "\xc3\xa9..."));
    char *printed = cJSON_PrintUnformatted(data); assert(printed && strstr(printed, "\\\"q\\\" \\\\ -"));
    free(printed); cJSON_Delete(data); mw_search_free(s);

    /* The longest line is parsed whole. A longer one is read as far as the
     * limit, and dropped when its description starts beyond it or too near it
     * for the part that is kept. */
    s = fed("x", NULL, NULL);
    memset(line, ' ', sizeof(line)); memcpy(line, "x(1) -", 6); line[MW_SEARCH_LINE - 1] = 'x';
    mw_search_line(s, line, MW_SEARCH_LINE);
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 0);
    line[MW_SEARCH_LINE - 1] = ' '; line[MW_SEARCH_LINE] = 'x';
    memcpy(line, "y(1) -", 6); mw_search_line(s, line, MW_SEARCH_LINE + 1);
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 1);
    memset(line, ' ', sizeof(line)); memcpy(line, "z(1)", 4);
    memcpy(line + MW_SEARCH_LINE - 100, " - ", 3); memset(line + MW_SEARCH_LINE - 97, 'x', 97 + 64);
    mw_search_line(s, line, sizeof(line));
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 2);
    memset(line, ' ', sizeof(line)); mw_search_line(s, line, sizeof(line)); /* Not a blank line: more may follow the spaces. */
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 3);
    mw_search_free(s);

    /* A page whose NAME section never ends: the macOS index line of
     * pcre2demo(3) has 19394 bytes. What is read holds its names and more
     * description than is kept, so nothing of it is lost, whether the line
     * comes whole or in the pieces of a stored document. */
    static char runaway[2 * MW_SEARCH_LINE + 2];
    char kept[MW_SEARCH_TEXT + 4];
    used = (size_t)snprintf(runaway, sizeof(runaway), "pcre2demo(3), //(3)      - A demonstration C program for PCRE2 - // /****");
    memset(runaway + used, '*', sizeof(runaway) - used - 2); memcpy(runaway + sizeof(runaway) - 2, "\n", 2);
    memcpy(kept, strstr(runaway, "A demonstration"), MW_SEARCH_TEXT); memcpy(kept + MW_SEARCH_TEXT, "...", 4);
    snprintf(wanted, sizeof(wanted), "pcre2demo(3) %s [demonstration:description pcre2demo:name]", kept);
    s = fed("demonstration pcre2demo", NULL, NULL);
    mw_search_line(s, runaway, sizeof(runaway) - 2);
    expect_detail(s, 1, wanted);
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 1); /* // is not a name. */
    mw_search_free(s);
    s = fed("demonstration pcre2demo", NULL, NULL);
    feed(s, runaway);
    expect_detail(s, 1, wanted);
    assert(number(s, "total_results") == 1 && number(s, "dropped_entries") == 1);
    mw_search_free(s);
    /* The limit may fall inside a character. */
    used = (size_t)snprintf(runaway, sizeof(runaway), "u(1) - ");
    while (used < sizeof(runaway) - 4) used += (size_t)snprintf(runaway + used, sizeof(runaway) - used, "\xc3\xa9");
    assert(((unsigned char)runaway[MW_SEARCH_LINE] & 0xc0U) == 0x80U);
    s = fed("u", NULL, NULL);
    mw_search_line(s, runaway, used);
    data = mw_search_result(s, 1, 1);
    text = mw_string(mw_get(mw_get(data, "results")->child, "description"));
    assert(text && strlen(text) == MW_SEARCH_TEXT + 3 && mw_utf8(text, strlen(text)) && number(s, "dropped_entries") == 0);
    cJSON_Delete(data); mw_search_free(s);

    /* A line of too many names is cut short. */
    s = fed("x", NULL, NULL);
    for (used = 0; used < MW_SEARCH_LINE - 16;) used += (size_t)snprintf(line + used, sizeof(line) - used, "x%zu(1),", used);
    snprintf(line + used, sizeof(line) - used, " - x"); mw_search_line(s, line, strlen(line));
    assert(number(s, "total_results") == MW_SEARCH_KEEP && number(s, "truncated_entries") == MW_SEARCH_NAMES - MW_SEARCH_KEEP);
    assert(number(s, "dropped_entries") == 1);
    mw_search_free(s);
    s = fed("x", NULL, NULL);
    for (used = (size_t)snprintf(line, sizeof(line), "x(1"); used < MW_SEARCH_LINE - 16;) used += (size_t)snprintf(line + used, sizeof(line) - used, ",%zu", used % 9 + 1);
    snprintf(line + used, sizeof(line) - used, ") - x"); mw_search_line(s, line, strlen(line));
    assert(number(s, "total_results") == 9 && number(s, "dropped_entries") == 1);
    mw_search_free(s);

    /* A stored document splits long lines into pieces; they are joined again,
     * and one whose names run past the limit does not disturb its neighbours. */
    static char text_lines[3 * MW_SEARCH_LINE];
    used = (size_t)snprintf(text_lines, sizeof(text_lines), "first(1) - x\n");
    for (size_t i = 0; i < 400; i++) used += (size_t)snprintf(text_lines + used, sizeof(text_lines) - used, "name%zu(3), ", i);
    used += (size_t)snprintf(text_lines + used, sizeof(text_lines) - used, "tail(3) - x and more than two pieces\n\nbetween(1) - x\n");
    for (size_t i = 0; i < MW_SEARCH_LINE / 8; i++) used += (size_t)snprintf(text_lines + used, sizeof(text_lines) - used, "long%zu(3), ", i);
    used += (size_t)snprintf(text_lines + used, sizeof(text_lines) - used, "end(3) - x\nlast(8) - x");
    assert(used < sizeof(text_lines));
    s = fed("x", NULL, NULL);
    feed(s, text_lines);
    assert(number(s, "total_results") == 404 && number(s, "dropped_entries") == 1);
    assert(!strcmp(page(s, 1, 4), "first(1) between(1) last(8) tail(3)"));
    feed(s, ""); feed(s, "\n\n"); /* An index that printed nothing. */
    assert(number(s, "total_results") == 404 && number(s, "dropped_entries") == 1);
    /* Reading stops at the deadline: at once when it has passed, and for a
     * long index before all of it is parsed. */
    mw_document *d = mw_document_create(); assert(d);
    for (size_t i = 0; i < 3000; i++) { used = (size_t)snprintf(text_lines, sizeof(text_lines), "late%zu(1) - x\n", i); assert(mw_document_feed(d, text_lines, used)); }
    assert(mw_document_finish(d));
    const char *error = mw_search_document(s, d, mw_now() - 1);
    assert(error && !strcmp(error, "timeout") && number(s, "total_results") == 404);
    mw_document_free(d); mw_search_free(s);
    puts("malformed, hostile and over-long index line checks passed");
}
static void ranking(void) {
    /* One word: a manual of that name, whatever its section; then where the
     * word is or begins a word, section by section and by how it matched
     * within one; then where it lies inside a longer word. */
    const char *const tiers[] = {
        "recopy(1)                - in a name, inside a longer word",
        "pbcopy(8)                - provide copying and pasting",
        "scp(1)                   - OpenSSH secure file copy",
        "asr(8)                   - Apple Software Restore; copy volumes",
        "transfer::copy(n)        - Data transfer foundation",
        "git-copy(1)              - a name that holds the word",
        "copyfile(3)              - copy a file",
        "copy-tool(1)             - starts with the word",
        "copy(9)                  - kernel copy functions",
        "Copy(3pm)                - the same name in other letters",
        NULL};
    mw_search *s = fed("copy", NULL, tiers);
    expect(s, "copy(9) Copy(3pm) copy-tool(1) git-copy(1) scp(1) asr(8) pbcopy(8) copyfile(3) transfer::copy(n) recopy(1)");
    expect_detail(s, 7, "pbcopy(8) provide copying and pasting [copy:description]"); /* The start of "copying" counts for more than the end of the name. */
    mw_search_free(s);
    s = fed("COPY", NULL, tiers); /* Letter case is ignored. */
    expect(s, "copy(9) Copy(3pm) copy-tool(1) git-copy(1) scp(1) asr(8) pbcopy(8) copyfile(3) transfer::copy(n) recopy(1)");
    mw_search_free(s);

    /* A word that begins a longer word is found at a word, just below the
     * whole word; further inside a word it comes last. Commands come before
     * the library, however well a library name matches. */
    const char *const starts[] = {
        "gzip(1)                  - compression/decompression tool using Lempel-Ziv coding (LZ77)",
        "zlib(3)                  - compression/decompression library",
        "compress(1)              - compress and expand data",
        "uncompress(1)            - expand data",
        "zip(1)                   - package and compress (archive) files",
        "compress_file(3)         - a library function whose name starts with the word",
        "xz-compressor(1)         - a name in which the word begins a longer one",
        NULL};
    s = fed("compress", NULL, starts);
    expect(s, "compress(1) xz-compressor(1) zip(1) gzip(1) compress_file(3) zlib(3) uncompress(1)");
    expect_detail(s, 2, "xz-compressor(1) a name in which the word begins a longer one [compress:name]");
    expect_detail(s, 4, "gzip(1) compression/decompression tool using Lempel-Ziv coding (LZ77) [compress:description]");
    mw_search_free(s);
    s = fed("compress", "3", starts); /* A section brings the library pages. */
    expect(s, "compress_file(3) zlib(3)");
    mw_search_free(s);

    /* Sections: commands, administration, games, formats, overviews, calls,
     * functions, devices, kernel; a subsection after its section; other
     * languages and local sections last. Then names, whatever their case. */
    const char *const sections[] = {
        "t(n) - x", "t(l) - x", "t(3pm) - x", "t(3tcl) - x", "t(9) - x", "t(4) - x", "t(3x) - x", "t(3) - x", "t(2) - x", "t(7) - x",
        "t(5) - x", "t(6) - x", "t(8) - x", "t(1ssl) - x", "t(1) - x", "t(1m) - x", "t(ntcl) - x", "t(3perl) - x", "t(3tk) - x", "t(3G) - x", NULL};
    s = fed("x", NULL, sections);
    expect(s, "t(1) t(1m) t(1ssl) t(8) t(6) t(5) t(7) t(2) t(3) t(3G) t(3x) t(4) t(9) t(3perl) t(3pm) t(3tcl) t(3tk) t(l) t(n) t(ntcl)");
    mw_search_free(s);
    const char *const names[] = {"b(1), B(1), a(1), A(1), a-b(1), a.b(1), a_b(1), ab(1), a1(1), [(1), _a(1), Z(1) - x", NULL};
    s = fed("x", NULL, names);
    expect(s, "[(1) A(1) a(1) B(1) b(1) Z(1) _a(1) a1(1) ab(1) a-b(1) a.b(1) a_b(1)"); /* Shorter first, then by letter. */
    mw_search_free(s);

    /* Several words: a manual that matches more of them comes first, however
     * well another matches one. The whole query can also be the name. */
    const char *const words[] = {
        "git(1)                   - the stupid content tracker",
        "commit(8)                - a manual named like the second word",
        "git-commit(1)            - Record changes to the repository",
        "git-commit-tree(1)       - Create a new commit object",
        "commit-git(1)            - the same words the other way round",
        "git-bisect(1)            - Use binary search to find the commit that introduced a bug",
        "git-cherry(1)            - Find commits yet to be applied to upstream",
        "gitk(1)                  - The Git repository browser",
        "legit(1)                 - commits to something",
        "svn(1)                   - records a commit, like git",
        NULL};
    s = fed("git commit", NULL, words);
    expect(s, "git-commit(1) commit-git(1) git-commit-tree(1) git-bisect(1) git-cherry(1) svn(1) legit(1) git(1) commit(8) gitk(1)");
    expect_detail(s, 1, "git-commit(1) Record changes to the repository [git:name commit:name]");
    expect_detail(s, 4, "git-bisect(1) Use binary search to find the commit that introduced a bug [git:name commit:description]");
    expect_detail(s, 8, "git(1) the stupid content tracker [git:name]");
    mw_search_free(s);
    s = fed("commit git", NULL, words); /* In the other order the words name the other manual. */
    expect(s, "commit-git(1) git-commit(1) git-commit-tree(1) git-bisect(1) git-cherry(1) svn(1) legit(1) git(1) commit(8) gitk(1)");
    mw_search_free(s);
    const char *const joined[] = {"pthread_create(3) - create a new thread", "pthread(3) - POSIX threads, with create",
        "rsyncd.conf(5) - configuration", "Net::DNS(3pm) - Perl interface", "net-dns-tool(1) - a tool", NULL};
    s = fed("pthread create", NULL, joined); expect(s, "pthread_create(3) pthread(3)"); mw_search_free(s);
    s = fed("rsyncd conf", NULL, joined); expect(s, "rsyncd.conf(5)"); mw_search_free(s);
    s = fed("net dns", NULL, joined); expect(s, "Net::DNS(3pm) net-dns-tool(1)"); mw_search_free(s);

    /* A manual listed twice is one result, with the description that matched
     * best; the result does not depend on the order the index printed. */
    const char *const twice[] = {
        "cp(1)                    - copy files",
        "cp(1)                    - duplicate things",
        "cp(1)                    - copy files and directories",
        "ditto(1)                 - copy directory hierarchies",
        "ditto(1)                 - copy directory hierarchies",
        "cp(1), ditto(8)          - copy",
        NULL};
    const char *reversed[6];
    for (size_t i = 0; i < 6; i++) reversed[i] = twice[5 - i];
    reversed[5] = twice[0]; reversed[0] = twice[5];
    const char *const *orders[] = {twice, reversed};
    for (size_t i = 0; i < 2; i++) {
        const char *const first[] = {orders[i][0], orders[i][1], orders[i][2], orders[i][3], orders[i][4], orders[i][5], NULL};
        s = fed("copy files", NULL, first);
        expect(s, "cp(1) ditto(1) ditto(8)");
        expect_detail(s, 1, "cp(1) copy files [copy:description files:description]");
        mw_search_free(s);
    }
    /* Repeated and surplus words: each word once, at most four, the rest ignored. */
    s = fed("copy Copy  files a b c d", NULL, twice);
    cJSON *data = mw_search_result(s, 1, 1);
    char *text = cJSON_PrintUnformatted(mw_get(data, "words"));
    assert(text && !strcmp(text, "[\"copy\",\"files\",\"a\",\"b\"]"));
    free(text); cJSON_Delete(data); mw_search_free(s);
    puts("match, section, name and word-count ranking checks passed");
}
static void paging(void) {
    char line[64];
    mw_search *s = fed("x", NULL, NULL);
    for (size_t i = 0; i < 120; i++) { snprintf(line, sizeof(line), "p%03zu(1) - x", i); mw_search_line(s, line, strlen(line)); }
    assert(number(s, "total_results") == 120);
    size_t start = 1, seen = 0, pages = 0;
    while (start) {
        cJSON *data = mw_search_result(s, start, 50);
        const cJSON *next = mw_get(data, "next_start");
        assert(mw_get(data, "start")->valuedouble == (double)start);
        for (const cJSON *r = mw_get(data, "results")->child; r; r = r->next, seen++) {
            snprintf(line, sizeof(line), "p%03zu", seen);
            assert(!strcmp(mw_string(mw_get(r, "topic")), line));
        }
        assert(cJSON_IsNull(next) || next->valuedouble == (double)seen + 1);
        start = cJSON_IsNull(next) ? 0 : (size_t)next->valuedouble;
        cJSON_Delete(data); pages++;
    }
    assert(seen == 120 && pages == 3);
    assert(!strcmp(page(s, 120, 20), "p119(1)") && !*page(s, 121, 20) && !*page(s, 100000, 20) && !*page(s, SIZE_MAX, 20));
    assert(!strcmp(page(s, 0, 2), "p000(1) p001(1)") && !strcmp(page(s, 3, 1), "p002(1)") && !*page(s, 1, 0));
    cJSON *data = mw_search_result(s, 1, 1000); /* A reply never holds more than the largest page. */
    assert(cJSON_GetArraySize(mw_get(data, "results")) == (int)MW_SEARCH_LIMIT && mw_get(data, "next_start")->valuedouble == MW_SEARCH_LIMIT + 1);
    cJSON_Delete(data);
    data = mw_search_result(s, 121, 20);
    assert(cJSON_IsNull(mw_get(data, "next_start")) && mw_get(data, "total_results")->valuedouble == 120);
    cJSON_Delete(data); mw_search_free(s);

    /* The largest reply: every name, description and word as long as it can
     * be, with characters that double when printed as JSON. */
    char query[MW_SEARCH_QUERY + 1], big[1024], name[129];
    memset(query, '"', sizeof(query)); query[31] = query[63] = query[95] = ' '; query[sizeof(query) - 1] = '\0';
    s = fed(query, NULL, NULL);
    memset(name, 'n', sizeof(name)); name[128] = '\0';
    for (size_t i = 0; i < 60; i++) {
        size_t used = (size_t)snprintf(big, sizeof(big), "%.125s%03zu(1abcdefghijklmno) - ", name, i);
        memset(big + used, '"', 400); big[used + 400] = '\0';
        mw_search_line(s, big, strlen(big));
    }
    data = mw_search_result(s, 1, MW_SEARCH_LIMIT);
    char *text = cJSON_PrintUnformatted(data);
    assert(text && cJSON_GetArraySize(mw_get(data, "results")) == (int)MW_SEARCH_LIMIT);
    assert(strlen(text) > 40000 && strlen(text) + 4096 <= MW_RESULT);
    free(text); cJSON_Delete(data); mw_search_free(s);
    puts("paging and reply size checks passed");
}
static uint32_t random_word(uint32_t *state) { *state = *state * 1664525U + 1013904223U; return *state; }
static void limits(void) {
    /* More manuals than are kept, arriving best first, worst first and mixed:
     * the same best ones stay, in the same order. */
    enum { TOTAL = 3000 };
    static char reference[16384];
    static uint16_t sequence[TOTAL];
    char line[64];
    uint32_t state = 7;
    for (int order = 0; order < 3; order++) {
        mw_search *s = fed("x", NULL, NULL);
        for (size_t i = 0; i < TOTAL; i++) sequence[i] = (uint16_t)(order == 1 ? TOTAL - 1 - i : i);
        for (size_t i = TOTAL - 1; order == 2 && i > 0; i--) {
            size_t j = random_word(&state) % (i + 1);
            uint16_t swap = sequence[i]; sequence[i] = sequence[j]; sequence[j] = swap;
        }
        for (size_t i = 0; i < TOTAL; i++) {
            snprintf(line, sizeof(line), "m%04u(1) - x", (unsigned)sequence[i]);
            mw_search_line(s, line, strlen(line));
        }
        assert(number(s, "total_results") == MW_SEARCH_KEEP && number(s, "truncated_entries") == TOTAL - MW_SEARCH_KEEP);
        assert(!strncmp(page(s, 1, 3), "m0000(1) m0001(1) m0002(1)", 26) && !strcmp(page(s, MW_SEARCH_KEEP, 5), "m0511(1)"));
        size_t used = 0;
        for (size_t start = 1; start <= MW_SEARCH_KEEP; start += MW_SEARCH_LIMIT) {
            const char *text = page(s, start, MW_SEARCH_LIMIT);
            if (!order) { memcpy(reference + used, text, strlen(text) + 1); } else assert(!strcmp(reference + used, text));
            used += strlen(text) + 1;
        }
        /* A better manual still gets in when the list is full, and a manual
         * already kept is not counted as dropped when it is listed again. */
        mw_search_line(s, "x(1) - the word as a name", 25);
        mw_search_line(s, "m0000(1) - x", 12);
        assert(!strncmp(page(s, 1, 2), "x(1) m0000(1)", 13) && !strcmp(page(s, MW_SEARCH_KEEP, 5), "m0510(1)"));
        assert(number(s, "total_results") == MW_SEARCH_KEEP && number(s, "truncated_entries") == TOTAL - MW_SEARCH_KEEP + 1);
        mw_search_free(s);
    }
    /* Words beyond the fourth, or beyond the bytes a query may have, are ignored. */
    char query[400];
    memset(query, 'w', sizeof(query)); query[100] = query[150] = ' '; query[sizeof(query) - 1] = '\0';
    mw_search *s = fed(query, NULL, NULL);
    assert(mw_search_words(s) == 1 && strlen(mw_search_word(s, 0)) == 100 && !*mw_search_word(s, 1));
    mw_search_free(s);
    s = fed("", NULL, NULL); assert(mw_search_words(s) == 0);
    mw_search_line(s, "x(1) - x", 8); assert(number(s, "total_results") == 0);
    mw_search_free(s);
    s = fed("caf\xe9 x", NULL, NULL); assert(mw_search_words(s) == 0); mw_search_free(s); /* Not text: no words. */
    s = fed("a\tb\x01 c", "a section name that is far too long", NULL);
    assert(mw_search_words(s) == 2 && !strcmp(mw_search_word(s, 0), "a?b?"));
    mw_search_free(s);
    puts("candidate limit and query limit checks passed");
}
static void installed(void) {
    /* What a viewer resolves a name to: files, whose directory and suffix give the section. */
    const char *const index[] = {
        "openrsync(1)             - synchronise local and remote files",
        "rsync(5)                 - rsync wire protocol",
        "rsyncd.conf(5)           - configuration format for the rsync daemon",
        NULL};
    const char *sources =
        "/usr/share/man/man1/openrsync.1\n"
        "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk/usr/share/man/man1/openrsync.1\n"
        "/usr/share/man/man5/rsync.5\n"
        "/usr/share/man/man5/rsync.5\n";
    mw_search *s = fed("rsync", NULL, index);
    expect(s, "rsync(5) rsyncd.conf(5) openrsync(1)");
    mw_search_installed(s, "rsync", sources);
    /* rsync(1) is installed although no index line names it; rsync(5) keeps its description. */
    expect(s, "rsync(1) rsync(5) rsyncd.conf(5) openrsync(1)");
    expect_detail(s, 1, "rsync(1) - [rsync:name]");
    expect_detail(s, 2, "rsync(5) rsync wire protocol [rsync:name]");
    mw_search_free(s);
    /* The other order gives the same list. */
    s = fed("rsync", NULL, NULL);
    mw_search_installed(s, "rsync", sources);
    for (size_t i = 0; index[i]; i++) mw_search_line(s, index[i], strlen(index[i]));
    expect(s, "rsync(1) rsync(5) rsyncd.conf(5) openrsync(1)");
    expect_detail(s, 2, "rsync(5) rsync wire protocol [rsync:name]");
    mw_search_free(s);

    s = fed("printf", "3", NULL);
    mw_search_installed(s, "printf", "/usr/share/man/man1/printf.1.gz\n/usr/share/man/man3/printf.3.gz\n/usr/share/man/man3/printf.3ssl.gz");
    expect(s, "printf(3)");
    mw_search_free(s);
    s = fed("printf", "3ssl", NULL);
    mw_search_installed(s, "printf", "/usr/share/man/man1/printf.1.gz\n/usr/share/man/man3/printf.3.gz\n/usr/share/man/man3/printf.3ssl.gz");
    expect(s, "printf(3ssl)");
    mw_search_free(s);
    /* Paths without a section, names read_manual would refuse and empty output add nothing. */
    s = fed("printf ../x", NULL, NULL);
    mw_search_installed(s, "printf", "");
    mw_search_installed(s, "printf", "\n\n/tmp/printf\n/usr/share/man/cat1/printf.0\n/usr/share/man/man0p/printf.0p\n");
    mw_search_installed(s, "../x", "/usr/share/man/man1/x.1\n");
    mw_search_installed(s, "", "/usr/share/man/man1/x.1\n");
    assert(number(s, "total_results") == 0 && number(s, "dropped_entries") == 0);
    mw_search_installed(s, "printf", "/opt/man/mann/printf.n\n/opt/man/man1/printf.1\n");
    expect(s, "printf(1) printf(n)");
    mw_search_free(s);
    /* A resolved name counts for the other query words it matches as well. */
    s = fed("git gi", NULL, NULL);
    mw_search_installed(s, "git", "/usr/share/man/man1/git.1\n");
    expect_detail(s, 1, "git(1) - [git:name gi:name]");
    mw_search_free(s);
    puts("installed manual and index merge checks passed");
}
static void fuzz(void) {
    /* Lines built from the characters that give index lines their shape. */
    static const char alphabet[] = "aab1 3,,(()) --[]/._:+x\xc3\xa9\x01\xff\"\\";
    uint32_t state = 0x5ea4c4U;
    /* What follows the start of a line that is longer than is read. */
    static const char filler[] = "ab (3),x - \xc3\xa9";
    static char wide[MW_SEARCH_LINE + 256];
    char line[512];
    for (size_t round = 0; round < 40; round++) {
        mw_search *s = fed(round % 2 ? "a b" : "x a1 b3 ab", round % 5 ? NULL : "3", NULL);
        for (size_t i = 0; i < 1500; i++) {
            size_t n = random_word(&state) % sizeof(line);
            for (size_t j = 0; j < n; j++) line[j] = alphabet[(random_word(&state) >> 16) % (sizeof(alphabet) - 1)];
            mw_search_line(s, line, n);
            if (i % 97 == 0) { line[n ? n - 1 : 0] = '\0'; mw_search_installed(s, "a", line); }
            if (i % 150 == 0) {
                /* The same start, then text up to and past the limit, which may fall inside a character. */
                size_t head = n % 48, extra = 1 + random_word(&state) % 255;
                memcpy(wide, line, head);
                for (size_t j = head; j < sizeof(wide); j++) wide[j] = filler[(j - head) % (sizeof(filler) - 1)];
                mw_search_line(s, wide, MW_SEARCH_LINE + extra);
            }
        }
        cJSON *data = mw_search_result(s, 1, MW_SEARCH_LIMIT);
        char *text = cJSON_PrintUnformatted(data);
        assert(text && mw_utf8(text, strlen(text)) && strlen(text) + 4096 <= MW_RESULT);
        double total = mw_get(data, "total_results")->valuedouble, matched = MW_SEARCH_WORDS;
        assert(total <= MW_SEARCH_KEEP);
        for (const cJSON *r = mw_get(data, "results")->child; r; r = r->next) {
            const char *section = mw_string(mw_get(r, "section"));
            int count = cJSON_GetArraySize(mw_get(r, "matched"));
            assert(mw_topic(mw_string(mw_get(r, "topic"))) && mw_section(section) && (round % 5 || !strcmp(section, "3")));
            assert(count >= 1 && count <= matched); matched = count; /* Never more words than the result before. */
        }
        free(text); cJSON_Delete(data); mw_search_free(s);
    }
    puts("60000 deterministic index lines and 400 longer than is read passed");
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "formats") || !strcmp(mode, "all")) formats();
    if (!strcmp(mode, "lists") || !strcmp(mode, "all")) lists();
    if (!strcmp(mode, "hostile") || !strcmp(mode, "all")) hostile();
    if (!strcmp(mode, "ranking") || !strcmp(mode, "all")) ranking();
    if (!strcmp(mode, "paging") || !strcmp(mode, "all")) paging();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    if (!strcmp(mode, "installed") || !strcmp(mode, "all")) installed();
    if (!strcmp(mode, "fuzz") || !strcmp(mode, "all")) fuzz();
    return 0;
}

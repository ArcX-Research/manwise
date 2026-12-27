/* cases: parser text documents styles hidden digests boundaries fuzz */
#undef NDEBUG /* These checks are assertions: they must never be compiled out. */
#include "manwise.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void parser(void) {
    const char *bad[] = {"", "{", "[}", "{}{}", "{\"x\":1,\"x\":2}", "{\"x\":01}",
        "{\"x\":1.}", "{\"x\":1e}", "{\"x\":1e999}", "{\"x\":NaN}",
        "{\"x\":\"\\u0000\"}", "{\"x\":\"\\ud800\"}", "{\"x\":\"\\z\"}",
        "{\"x\":\"\xc0\xaf\"}", "{\"x\":\"\xed\xa0\x80\"}", "{\"x\":-}", "[1,]",
        /* Outside a string, no byte order mark or other non-ASCII character. */
        "\xef\xbb\xbf{}", "{}\xef\xbb\xbf", "[\xc2\xa0" "1]", NULL};
    for (size_t i = 0; bad[i]; i++) assert(!mw_parse(bad[i], strlen(bad[i])));
    const char *good[] = {"{}", "[]", "{\"n\":-12.5e+1}", "{\"x\":\"\\\\u0000\"}",
        "{\"x\":\"café 😀\"}", "{\"x\":\"\\ud83d\\ude00\"}", "[true,false,null]", "{\"x\":\"\xef\xbb\xbf\"}", NULL};
    for (size_t i = 0; good[i]; i++) { cJSON *v = mw_parse(good[i], strlen(good[i])); assert(v); cJSON_Delete(v); }
    char deep[100]; memset(deep, '[', 40); memset(deep + 40, ']', 40); assert(!mw_parse(deep, 80));
    char nul[] = {'{', '}', 0, 'x'}; assert(!mw_parse(nul, sizeof(nul)));
    puts("strict JSON and UTF-8 checks passed");
}
static void text_cases(void) {
    const char *raw = "A\bA _\bB \033[31mred\033[0m\tword\n\033]8;;https://example.test\aLink\033]8;;\a\n café 😀";
    char *clean = mw_clean(raw, strlen(raw)); assert(clean);
    assert(!strchr(clean, '\b') && !strchr(clean, 27));
    assert(strstr(clean, "A B red") && strstr(clean, "Link") && strstr(clean, "café 😀")); free(clean);
    const char *page = "NAME\n  a test\nOPTIONS\n  --flag  use it\n  --other\nEND\n";
    cJSON *r = mw_excerpt(page, 3, 2);
    assert(!strcmp(mw_string(mw_get(r, "text")), "OPTIONS\n  --flag  use it\n"));
    assert(mw_get(r, "next_start_line")->valueint == 5); cJSON_Delete(r);
    r = mw_find(page, "--FLAG", 1, 5, 1);
    const cJSON *matches = mw_get(r, "matches"); assert(cJSON_GetArraySize(matches) == 1);
    assert(mw_get(matches->child, "line")->valueint == 4); cJSON_Delete(r);
    r = mw_find(page, "never", 1, 5, 1); assert(cJSON_GetArraySize(mw_get(r, "matches")) == 0); cJSON_Delete(r);
    assert(mw_topic("git-commit") && mw_topic("SSL_read") && mw_topic("std::thing"));
    assert(mw_topic("_exit") && mw_topic("__assert_rtn") && mw_topic("["));
    assert(!mw_topic("[ab]") && !mw_topic(":bad") && !mw_topic("_a/b"));
    assert(!mw_topic("--help") && !mw_topic("../ls") && !mw_topic("a;id") && !mw_topic("$(id)"));
    assert(mw_section("3ssl") && mw_section("n") && !mw_section("-P") && !mw_section("1:2"));
    puts("formatting, lookup and pagination checks passed");
}
static void check_pages(const char *clean) {
    size_t start = 1, bytes = 0, pages = 0;
    do {
        cJSON *r = mw_excerpt(clean, start, 200);
        bytes += strlen(mw_string(mw_get(r, "text"))); pages++;
        const cJSON *next = mw_get(r, "next_start_line"); size_t previous = start;
        start = cJSON_IsNull(next) ? 0 : (size_t)next->valuedouble;
        assert(!start || start > previous); cJSON_Delete(r);
    } while (start);
    assert(bytes == strlen(clean) && pages > 1);
}
static void check_document(const char *raw, size_t size, size_t chunk) {
    char *clean = mw_clean(raw, size); assert(clean);
    mw_document *d = mw_document_create(); assert(d);
    for (size_t i = 0; i < size;) {
        size_t n = size - i < chunk ? size - i : chunk;
        assert(mw_document_feed(d, raw + i, n)); i += n;
    }
    assert(mw_document_finish(d));
    size_t start = 1, offset = 0;
    do {
        cJSON *r = mw_document_excerpt(d, start, 200); assert(r);
        const char *text = mw_string(mw_get(r, "text")); size_t n = strlen(text);
        assert(n <= strlen(clean) - offset && !memcmp(text, clean + offset, n)); offset += n;
        const cJSON *next = mw_get(r, "next_start_line");
        size_t previous = start;
        start = cJSON_IsNull(next) ? 0 : (size_t)next->valuedouble;
        assert(!start || start > previous); cJSON_Delete(r);
    } while (start);
    assert(offset == strlen(clean));
    cJSON *a = mw_find(clean, "x", 1, 20, 3);
    cJSON *b = mw_document_find(d, "x", 1, 20, 3, mw_now() + 5000); assert(b);
    assert(cJSON_Compare(a, b, 1)); cJSON_Delete(a); cJSON_Delete(b);
    mw_document_free(d); free(clean);
}
static void documents(void) {
    const char *raw = "A\bA _\bB \033[31mred\033[0m\tword\n\033]8;;link\aLink\033]8;;\033\\\n café 😀\bX\r\f\xc0\xaf\xe2\x80\xaaX\xf0\x80\x80\x80\xc2";
    for (size_t n = 1; n <= 32; n++) check_document(raw, strlen(raw), n);
    check_document("", 0, 1);
    char wrapped[8200]; memset(wrapped, 'x', sizeof(wrapped));
    wrapped[2048] = '\b'; wrapped[4097] = '\t'; wrapped[8199] = '\n';
    check_document(wrapped, sizeof(wrapped), 7);
    puts("streaming normalization and indexed pagination checks passed");
}
static mw_document *document_from(const char *raw, size_t size) {
    mw_document *d = mw_document_create(); assert(d);
    assert(mw_document_feed(d, raw, size) && mw_document_finish(d));
    return d;
}
static void document_parts(void) {
    char page[2 * (MW_LINE_BYTES + 1)], raw[sizeof(page)];
    size_t parts;
    /* The final record starts one byte before the boundary and fills
     * every remaining byte except the terminator. */
    memset(raw, 'a', sizeof(raw));
    raw[MW_LINE_BYTES - 1] = raw[sizeof(raw) - 2] = '\n';
    mw_document *d = document_from(raw, sizeof(raw));
    assert(!mw_document_reply_part(d, 0, page, sizeof(page), &parts));
    assert(!mw_document_reply_part(d, 1, page, sizeof(page) - 1, &parts));
    assert(mw_document_reply_part(d, 2, page, sizeof(page), &parts) && parts == 2 && !strcmp(page, "a"));
    assert(mw_document_reply_part(d, 1, page, sizeof(page), &parts) && parts == 2);
    assert(!memcmp(page, raw, sizeof(page) - 1) && !page[sizeof(page) - 1]);
    assert(!mw_document_reply_part(d, 3, page, sizeof(page), &parts));
    mw_document_free(d);

    /* A continuation can span parts. Synthetic breaks disappear, real
     * blank lines survive and trailing whitespace is trimmed. */
    memset(raw, 'x', sizeof(raw));
    const char tail[] = "😀\n\nend\n";
    d = mw_document_create();
    assert(d && mw_document_feed(d, raw, 2 * MW_LINE_BYTES));
    assert(mw_document_feed(d, tail, sizeof(tail) - 1) && mw_document_finish(d));
    assert(mw_document_reply_part(d, 3, page, sizeof(page), &parts) && parts == 3 && !strcmp(page, "😀\n\nend"));
    for (size_t part = 1; part <= 2; part++) {
        assert(mw_document_reply_part(d, part, page, sizeof(page), &parts));
        assert(strlen(page) == MW_LINE_BYTES && !memcmp(page, raw, MW_LINE_BYTES));
    }
    mw_document_free(d);
}
static void styles(void) {
    /* A bold heading, an option term with an underlined argument, plain text,
     * a blank line and an underlined start, as a viewer prints them. */
    const char *raw =
        "N\bNA\bAM\bME\bE\n"
        "     -\b-o\bo _\bf_\bi_\bl_\be, -\b--\b-o\bou\but\bt  Write to file.\n"
        "     plain -\b-x\bx text\n"
        "\n"
        "   _\bA_\br_\bg next\n"
        "+\bo bullet\n"
        "\tcaf\xc3\xa9\b\xc3\xa9 \xc3\xa9\n";
    mw_document *d = document_from(raw, strlen(raw));
    mw_line line; char text[MW_LINE_BYTES + 1];
    assert(mw_document_styled(d) && mw_document_lines(d) == 7);
    assert(mw_document_seek(d, 1));
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "NAME"));
    assert(line.indent == 0 && line.length == 4 && line.styled == 4 && line.offset == 0);
    assert(line.flags == (MW_LINE_BOLD_START | MW_LINE_BOLD_ALL | MW_LINE_STYLED));
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "     -o file, --out  Write to file."));
    assert(line.indent == 5 && line.offset == 5 && line.flags == (MW_LINE_BOLD_START | MW_LINE_STYLED));
    assert(line.styled == strlen("     -o file, --out")); /* The term ends before the description. */
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "     plain -x text"));
    assert(line.flags == MW_LINE_STYLED && line.styled == 0);
    assert(mw_document_next(d, &line, text, NULL) && !*text && line.flags == MW_LINE_BLANK && line.length == 0);
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "   Arg next"));
    assert(line.flags == (MW_LINE_UNDER_START | MW_LINE_STYLED) && line.indent == 3 && line.styled == 6);
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "o bullet") && line.flags == 0);
    assert(mw_document_next(d, &line, text, NULL) && !strcmp(text, "        caf\xc3\xa9 \xc3\xa9"));
    assert(line.indent == 8 && line.flags == MW_LINE_STYLED && line.styled == 0);
    assert(!mw_document_next(d, &line, text, NULL));
    /* Seeking, skipping text and reading past the end. */
    assert(mw_document_seek(d, 6) && mw_document_next(d, &line, NULL, NULL) && line.length == 8);
    assert(mw_document_next(d, NULL, text, NULL) && !strcmp(text, "        caf\xc3\xa9 \xc3\xa9"));
    assert(mw_document_seek(d, 8) && !mw_document_next(d, &line, text, NULL));
    assert(!mw_document_seek(d, 0));
    cJSON *r = mw_document_excerpt(d, 2, 1); assert(r); cJSON_Delete(r);
    assert(!mw_document_next(d, &line, text, NULL)); /* Other reads end a sequential pass. */
    assert(mw_document_seek(d, 3) && mw_document_next(d, &line, text, NULL) && !strcmp(text, "     plain -x text"));
    /* Each byte keeps the style it was printed with, whichever lines were skipped. */
    unsigned char style[MW_LINE_BYTES + 1];
    assert(mw_document_seek(d, 2) && mw_document_next(d, &line, text, style));
    const char *expected = "     BB UUUU  BBBBB"; /* -o file, --out */
    for (size_t i = 0; i < line.length; i++)
        assert(style[i] == (i < strlen(expected) && expected[i] == 'B' ? MW_STYLE_BOLD : i < strlen(expected) && expected[i] == 'U' ? MW_STYLE_UNDER : 0));
    assert(mw_document_seek(d, 7) && mw_document_next(d, NULL, NULL, style));
    assert(!style[8] && !style[10] && style[11] == MW_STYLE_BOLD && style[12] == MW_STYLE_BOLD && !style[13] && !style[14]);
    assert(mw_document_seek(d, 1) && mw_document_next(d, NULL, NULL, NULL) && mw_document_next(d, &line, NULL, style) && style[5] == MW_STYLE_BOLD);
    mw_document_free(d);
    /* A styled word after plain text does not extend the leading run, and both styles can apply. */
    const char *mixed = "  -\b-a\ba then b\bbo\bol\bld\bd\n  _\bB\bB_\bo\bot\bth\bh\n";
    d = document_from(mixed, strlen(mixed));
    assert(mw_document_seek(d, 1) && mw_document_next(d, &line, text, style) && !strcmp(text, "  -a then bold"));
    assert(line.styled == 4 && style[2] == MW_STYLE_BOLD && !style[5] && style[10] == MW_STYLE_BOLD);
    assert(mw_document_next(d, &line, text, style) && !strcmp(text, "  Both"));
    assert(style[2] == (MW_STYLE_BOLD | MW_STYLE_UNDER) && style[3] == style[2] && style[4] == MW_STYLE_BOLD && line.styled == 6);
    mw_document_free(d);
    /* A plain page reports no style, and over-long lines are marked as split. */
    char wide[5000]; memset(wide, 'y', sizeof(wide)); wide[sizeof(wide) - 1] = '\n';
    d = document_from(wide, sizeof(wide));
    assert(!mw_document_styled(d) && mw_document_lines(d) == 3 && mw_document_seek(d, 1));
    assert(mw_document_next(d, &line, text, NULL) && line.length == MW_LINE_BYTES && !(line.flags & MW_LINE_SPLIT));
    assert(mw_document_next(d, &line, text, NULL) && line.length == MW_LINE_BYTES && (line.flags & MW_LINE_SPLIT));
    assert(mw_document_next(d, &line, text, NULL) && line.length == 903 && (line.flags & MW_LINE_SPLIT) && line.offset == 2 * MW_LINE_BYTES + 2);
    mw_document_free(d);
    puts("line style, indentation and sequential reading checks passed");
}
/* "_\b_" is a bold underscore and an underlined one alike; its neighbours decide. */
static void underscores(void) {
    const char *raw =
        "_\b__\bi_\bn_\bi_\bt plain\n"                 /* underlined _init */
        "_\bf_\bi_\bl_\be_\b__\bn_\ba_\bm_\be\n"      /* underlined file_name */
        "S\bSS\bSL\bL_\b_r\bre\bea\bad\bd\n"          /* bold SSL_read */
        "_\b_e\bex\bxi\bit\bt _\b_ x\n"               /* bold _exit, then a lone one */
        "_\b__\b__\bi_\bn_\bi_\bt_\b__\b_\n";          /* underlined __init__ */
    const unsigned expected[][9] = {
        {2, 2, 2, 2, 2, 0, 0, 0, 0}, {2, 2, 2, 2, 2, 2, 2, 2, 2}, {1, 1, 1, 1, 1, 1, 1, 1, 9},
        {1, 1, 1, 1, 1, 0, 1, 0, 0}, {2, 2, 2, 2, 2, 2, 2, 2, 9}};
    mw_document *d = document_from(raw, strlen(raw));
    char text[MW_LINE_BYTES + 1]; unsigned char style[MW_LINE_BYTES + 1];
    assert(mw_document_lines(d) == 5 && mw_document_seek(d, 1));
    for (size_t line = 0; line < 5; line++) {
        assert(mw_document_next(d, NULL, text, style));
        for (size_t i = 0; i < 9 && expected[line][i] != 9; i++) {
            if (style[i] != expected[line][i]) fprintf(stderr, "line %zu \"%s\" byte %zu: style %u, expected %u\n", line + 1, text, i, style[i], expected[line][i]);
            assert(style[i] == expected[line][i]);
        }
    }
    assert(!strcmp(text, "__init__"));
    mw_document_free(d);
}
static void phrases(void) {
    mw_phrase p;
    char long_query[258], text[4097];
    assert(!mw_phrase_set(&p, "") && !mw_phrase_in(&p, "anything", 8));
    assert(mw_phrase_set(&p, "AaB") && mw_phrase_in(&p, "xaaab", 5) && mw_phrase_in(&p, "AAB", 3) && !mw_phrase_in(&p, "aa b", 4));
    assert(mw_phrase_in(&p, "aaaaab", 6) && !mw_phrase_in(&p, "aab", 2) && !mw_phrase_in(&p, "", 0));
    assert(mw_phrase_set(&p, "abcabd") && mw_phrase_in(&p, "abcabcabd", 9) && !mw_phrase_in(&p, "abcabcabc", 9));
    assert(mw_phrase_set(&p, "--no-x") && mw_phrase_in(&p, "  --NO-X  off", 13));
    memset(long_query, 'x', 256); long_query[256] = '\0';
    memset(text, 'x', sizeof(text));
    assert(mw_phrase_set(&p, long_query) && mw_phrase_in(&p, text, 256) && !mw_phrase_in(&p, text, 255));
    long_query[255] = 'y';
    assert(mw_phrase_set(&p, long_query) && !mw_phrase_in(&p, text, sizeof(text)));
    text[4096] = 'y'; assert(mw_phrase_in(&p, text, sizeof(text)));
    memset(long_query, 'x', 257); long_query[257] = '\0';
    assert(!mw_phrase_set(&p, long_query));
    /* Every line of a large page nearly matches: the search still ends at once. */
    size_t lines = 4000, size = lines * 2049;
    char *page = malloc(size + 1); assert(page);
    for (size_t i = 0; i < lines; i++) { memset(page + i * 2049, 'x', 2048); page[i * 2049 + 2048] = '\n'; }
    page[size] = '\0';
    memset(long_query, 'x', 255); long_query[255] = 'y'; long_query[256] = '\0';
    mw_document *d = document_from(page, size);
    double begun = mw_now();
    cJSON *found = mw_document_find(d, long_query, 1, 20, 0, mw_now() + 60000);
    assert(found && !cJSON_GetArraySize(cJSON_GetObjectItem(found, "matches")) && mw_now() - begun < 2000);
    cJSON_Delete(found); mw_document_free(d); free(page);
}
static void hidden(void) {
    const uint32_t removed[] = {0x80, 0x9f, 0xad, 0x34f, 0x61c, 0x115f, 0x1160, 0x17b4, 0x180e, 0x200b, 0x200d,
        0x200e, 0x200f, 0x202a, 0x202e, 0x2060, 0x2064, 0x2066, 0x2069, 0x206f, 0x3164, 0xfe00, 0xfe0f, 0xfeff,
        0xffa0, 0xfff9, 0xfffb, 0x1bca0, 0x1d173, 0xe0000, 0xe0001, 0xe0041, 0xe007f, 0xe0100, 0xe01ef, 0xe0fff};
    const uint32_t kept[] = {0x20, 0x7e, 0xa0, 0xe9, 0x2010, 0x2014, 0x2018, 0x201d, 0x2022, 0x2192, 0x2500,
        0x3000, 0xfffd, 0xfffc, 0x1f600, 0xe1000, 0x10ffff};
    for (size_t i = 0; i < sizeof(removed) / sizeof(removed[0]); i++) assert(mw_hidden(removed[i]));
    for (size_t i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) assert(!mw_hidden(kept[i]));
    assert(mw_codepoint("A", 1) == 0x41 && mw_codepoint("\xc3\xa9", 2) == 0xe9);
    assert(mw_codepoint("\xe2\x80\x8b", 3) == 0x200b && mw_codepoint("\xf3\xa0\x81\x81", 4) == 0xe0041);
    /* "ignore" spelled in tag characters, a zero-width joiner and a right-to-left override. */
    const char *raw = "safe\xf3\xa0\x81\xa9\xf3\xa0\x81\xa7\xf3\xa0\x81\xae\xf3\xa0\x81\xaf\xf3\xa0\x81\xb2\xf3\xa0\x81\xa5"
                      " te\xe2\x80\x8dxt \xe2\x80\xae" "end caf\xc3\xa9\n";
    mw_document *d = document_from(raw, strlen(raw));
    char text[MW_LINE_BYTES + 1];
    assert(mw_document_hidden(d) == 8 && mw_document_seek(d, 1));
    assert(mw_document_next(d, NULL, text, NULL) && !strcmp(text, "safe text end caf\xc3\xa9"));
    mw_document_free(d);
    char *clean = mw_clean(raw, strlen(raw)); assert(clean && !strcmp(clean, "safe text end caf\xc3\xa9\n")); free(clean);
    const uint32_t spaces[] = {0xa0, 0x2000, 0x2003, 0x200a, 0x2028, 0x2029, 0x202f, 0x205f, 0x2800};
    const uint32_t private[] = {0xe000, 0xf8ff, 0xfdd0, 0xfdef, 0xfffe, 0xffff, 0x1fffe, 0xf0000, 0xffffd, 0x100000, 0x10ffff};
    const uint32_t plain[] = {0x20, 0x41, 0xe9, 0x1680, 0x2010, 0x2192, 0x27ff, 0x2801, 0x3000, 0xd7ff, 0xf900, 0xfdcf, 0xfdf0, 0xfffd, 0x1f600, 0xe1000, 0xefffd};
    for (size_t i = 0; i < sizeof(spaces) / sizeof(spaces[0]); i++) assert(mw_char_class(spaces[i]) == MW_CHAR_SPACE);
    for (size_t i = 0; i < sizeof(private) / sizeof(private[0]); i++) assert(mw_char_class(private[i]) == MW_CHAR_PRIVATE);
    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) assert(mw_char_class(plain[i]) == MW_CHAR_KEEP);
    for (size_t i = 0; i < sizeof(removed) / sizeof(removed[0]); i++) assert(mw_char_class(removed[i]) == MW_CHAR_HIDDEN);
    /* A no-break space, a private-use character, a line separator, a blank
     * braille pattern and a noncharacter; then an underlined no-break space. */
    raw = "git\xc2\xa0" "commit \xef\xa3\xbf" "one\xe2\x80\xa8two\xe2\xa0\x80\xf4\x8f\xbf\xbf _\b\xc2\xa0x\n";
    d = document_from(raw, strlen(raw));
    unsigned char style[MW_LINE_BYTES + 1];
    assert(mw_document_hidden(d) == 0 && mw_document_replaced(d) == 2 && mw_document_seek(d, 1));
    assert(mw_document_next(d, NULL, text, style) && !strcmp(text, "git commit \xef\xbf\xbd" "one two \xef\xbf\xbd  x"));
    assert(style[3] == 0 && style[strlen(text) - 2] == MW_STYLE_UNDER);
    cJSON *phrase = mw_document_find(d, "git commit", 1, 20, 0, mw_now() + 5000);
    assert(phrase && cJSON_GetArraySize(cJSON_GetObjectItem(phrase, "matches")) == 1);
    cJSON_Delete(phrase); mw_document_free(d);
    clean = mw_clean(raw, strlen(raw)); assert(clean && !strcmp(clean, "git commit \xef\xbf\xbd" "one two \xef\xbf\xbd  x\n")); free(clean);
    char section[17];
    const char *path = "/usr/share/man/man3/SSL_read.3ssl.gz";
    assert(mw_source_section(path, strlen(path), section) && !strcmp(section, "3ssl"));
    path = "/usr/share/man/man1/printf.1"; assert(mw_source_section(path, strlen(path), section) && !strcmp(section, "1"));
    path = "/opt/man/mann/format.ntcl.bz2"; assert(mw_source_section(path, strlen(path), section) && !strcmp(section, "ntcl"));
    path = "/opt/man/man8/odd.name.zst"; assert(mw_source_section(path, strlen(path), section) && !strcmp(section, "8"));
    path = "/opt/man/man1/git-commit.1.xz extra"; assert(mw_source_section(path, strlen(path) - 6, section) && !strcmp(section, "1"));
    path = "/usr/share/man/cat1/ls.0"; assert(!mw_source_section(path, strlen(path), section) && !*section);
    path = "/build/fake-man"; assert(!mw_source_section(path, strlen(path), section));
    path = "plain"; assert(!mw_source_section(path, strlen(path), section));
    path = ""; assert(!mw_source_section(path, 0, section));
    puts("hidden character and source section checks passed");
}
static void digest_of(const char *data, size_t size, size_t repeat, const char *expected) {
    mw_sha256 hash; char hex[65];
    mw_sha256_init(&hash);
    for (size_t i = 0; i < repeat; i++) mw_sha256_update(&hash, data, size);
    mw_sha256_final(&hash, hex); assert(!strcmp(hex, expected));
}
static void digests(void) {
    /* FIPS 180-4 examples, and every padding boundary against a second route. */
    digest_of("", 0, 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    digest_of("abc", 3, 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    digest_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, 1,
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    digest_of("a", 1, 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    char block[200]; memset(block, 'q', sizeof(block));
    /* Fixed independent answers at both sides of padding and block boundaries. */
    digest_of(block, 55, 1, "85528b5baff5639cb8e7daca79d085ac29ac0978e873ed7527158616b2b6c379");
    digest_of(block, 56, 1, "f8ce2f8d6990c639668fe404262f35ed72d8bb145ad6bae786af7284447386df");
    digest_of(block, 63, 1, "9b49777003a4143d8c3f4d3002eb631c6bda8b030a3ccc87f8a21d5f61c89e87");
    digest_of(block, 64, 1, "ee8e658590c9a5e119400a774415a01db104de1ee6e2c29ec69aa73ef46544d2");
    digest_of(block, 65, 1, "2b6c3f7f12b1b12fc5409626dc4e5302d8d37082cbeddea7755eac43aba039c8");
    digest_of(block, 119, 1, "c8bc8a6e9626586bb888ad131d44ed2bd37fc608e902904ade3c566c4208e6ca");
    digest_of(block, 120, 1, "77a2d49d72a11e41678c51f8f0cb67f5cb570f30370c3aeffe266a0d1ee43209");
    for (size_t n = 0; n <= sizeof(block); n++) {
        mw_sha256 whole, pieces; char a[65], b[65];
        mw_sha256_init(&whole); mw_sha256_update(&whole, block, n); mw_sha256_final(&whole, a);
        mw_sha256_init(&pieces);
        for (size_t i = 0; i < n; i++) mw_sha256_update(&pieces, block + i, 1);
        mw_sha256_final(&pieces, b); assert(!strcmp(a, b));
    }
    /* A document's digest covers exactly the text it stores. */
    const char *raw = "N\bNAME\n  two\twords\n\033[1mlast\033[0m";
    char *clean = mw_clean(raw, strlen(raw)); assert(clean);
    mw_document *d = document_from(raw, strlen(raw));
    mw_sha256 hash; char hex[65];
    mw_sha256_init(&hash); mw_sha256_update(&hash, clean, strlen(clean)); mw_sha256_final(&hash, hex);
    assert(!strcmp(hex, mw_document_digest(d)));
    mw_document_free(d); free(clean);
    puts("SHA-256 and text digest checks passed");
}
static void boundaries(void) {
    mw_buffer b = {.limit = 1024};
    char input[1025]; memset(input, 'a', sizeof(input));
    assert(mw_append(&b, input, 1024)); assert(!mw_append(&b, input, 1));
    assert(b.size == 1024 && b.data[1024] == 0); mw_buffer_free(&b);
    size_t former_limit = 2097152;
    char *large = mw_alloc(former_limit + 1); memset(large, 'x', former_limit);
    char *clean = mw_clean(large, former_limit); assert(clean); assert(mw_utf8(clean, strlen(clean)));
    check_pages(clean); free(clean);
    /* The terminal wraps code visually. Only manuals need a stored break. */
    clean = mw_clean(large, 2049); assert(clean && clean[2048] == '\n'); free(clean);
    clean = mw_clean_reply(large, 2049); assert(clean && strlen(clean) == 2049);
    assert(!memcmp(clean, large, 2049)); free(clean);
    /* Expanded tabs and replacement characters must also permit pagination. */
    memset(large, '\t', 32768); clean = mw_clean(large, 32768); assert(clean);
    check_pages(clean); free(clean);
    memset(large, 255, 32768); clean = mw_clean(large, 32768); assert(clean);
    check_pages(clean);
    free(clean); free(large);
    puts("buffer and page boundary checks passed");
}
static uint32_t random_word(uint32_t *state) { *state = *state * 1664525U + 1013904223U; return *state; }
static void fuzz(void) {
    uint32_t state = 0x426f756eU;
    char data[4096];
    for (size_t i = 0; i < 10000; i++) {
        size_t n = random_word(&state) % sizeof(data);
        for (size_t j = 0; j < n; j++) data[j] = (char)(random_word(&state) >> 24);
        cJSON *json = mw_parse(data, n); cJSON_Delete(json);
        char *clean = mw_clean(data, n); assert(clean);
        assert(mw_utf8(clean, strlen(clean)) && !strchr(clean, '\b') && !strchr(clean, 27));
        free(clean);
        if (i < 128) check_document(data, n, i % 17 + 1);
    }
    puts("10000 deterministic byte-input cases passed");
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "parser") || !strcmp(mode, "all")) parser();
    if (!strcmp(mode, "text") || !strcmp(mode, "all")) { text_cases(); phrases(); }
    if (!strcmp(mode, "documents") || !strcmp(mode, "all")) { documents(); document_parts(); }
    if (!strcmp(mode, "styles") || !strcmp(mode, "all")) { styles(); underscores(); }
    if (!strcmp(mode, "hidden") || !strcmp(mode, "all")) hidden();
    if (!strcmp(mode, "digests") || !strcmp(mode, "all")) digests();
    if (!strcmp(mode, "boundaries") || !strcmp(mode, "all")) boundaries();
    if (!strcmp(mode, "fuzz") || !strcmp(mode, "all")) fuzz();
    return 0;
}

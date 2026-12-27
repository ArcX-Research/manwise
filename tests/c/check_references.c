/* cases: prose append malformed limits */
#include "manwise.h"
#include "references.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static void expect(const mw_references *list, int index, const char *topic, const char *section, int line) {
    assert(index >= 0 && index < list->count);
    const mw_reference *r = &list->entries[index];
    assert(!strcmp(r->topic, topic) && !strcmp(r->section, section) && r->line == line);
}

static void prose(void) {
    mw_references list = {0};
    mw_references_add(&list, "SEE ALSO\n  see printf(3), fprintf(3), and open(2).\n"
                      "\n  ssl(3ssl); [(1), git-add(1), _exit(2)\n"
                      "  (Net::DNS(3pm)) [rsyncd.conf(5)] <g++(1)> \"glBegin(3G)\"",
                      8, NULL, NULL);
    assert(list.count == 11 && !list.truncated);
    expect(&list, 0, "printf", "3", 9);
    expect(&list, 1, "fprintf", "3", 9);
    expect(&list, 2, "open", "2", 9);
    expect(&list, 3, "ssl", "3ssl", 11);
    expect(&list, 4, "[", "1", 11);
    expect(&list, 5, "git-add", "1", 11);
    expect(&list, 6, "_exit", "2", 11);
    expect(&list, 7, "Net::DNS", "3pm", 12);
    expect(&list, 8, "rsyncd.conf", "5", 12);
    expect(&list, 9, "g++", "1", 12);
    expect(&list, 10, "glBegin", "3G", 12);
    puts("manual names, punctuation, aliases, subsections and source lines passed");
}

static void append(void) {
    mw_references list = {0};
    char text[] = "PRINTF(1)     Print     PRINTF(1)\nsee printf(3), fprintf(3),printf(3).";
    mw_references_add(&list, text, 1, "printf", "1");
    memset(text, 0, sizeof(text));
    mw_references_add(&list, "fprintf(3)\nprintf(1) printf(3p)\n\nopen(2)\nPRINTF(1)", 42, "printf", "1");
    assert(list.count == 4 && !list.truncated);
    expect(&list, 0, "printf", "3", 2);
    expect(&list, 1, "fprintf", "3", 2);
    expect(&list, 2, "printf", "3p", 43);
    expect(&list, 3, "open", "2", 45);
    puts("self references and repeated topic/section pairs across excerpts passed");
}

static void malformed(void) {
    mw_references list = {0};
    mw_references_add(&list, "/usr/bin/cp(1) ../ls(1) x/curl(1) ./[(1) -help(1) --more(1) "
                      "bad@name(1) $foo(1) a=b(1) /tmp/[ls(1)] bad(1)/file bad(2).txt bad(1)x "
                      "bad() x(1/3) x(-1) x( 3) x(3 ) x(3,5) x(ab) x(1\n2) "
                      "bad(12345678901234567) () (( )) x(1\ngood(8)\n",
                      1, "", "");
    assert(list.count == 1 && !list.truncated);
    expect(&list, 0, "good", "8", 3);
    char token[160];
    memset(token, 'n', 129);
    strcpy(token + 129, "(1234567890123456)");
    mw_references_add(&list, token, 4, NULL, NULL);
    assert(list.count == 1);
    mw_references_add(&list, token + 1, 5, NULL, NULL);
    assert(list.count == 2 && strlen(list.entries[1].topic) == 128 &&
           !strcmp(list.entries[1].section, "1234567890123456"));
    puts("invalid paths, partial tokens and topic and section lengths passed");
}

static void limits(void) {
    mw_references list = {0};
    char line[40];
    for (int i = 0; i < MW_REFERENCE_LIMIT; i++) {
        snprintf(line, sizeof(line), "manual%d(1)", i);
        mw_references_add(&list, line, i + 1, NULL, NULL);
    }
    mw_references_add(&list, "manual0(1) self(1)", 200, "self", "1");
    assert(list.count == MW_REFERENCE_LIMIT && !list.truncated);
    mw_references_add(&list, "extra(1)", 201, NULL, NULL);
    assert(list.count == MW_REFERENCE_LIMIT && list.truncated);
    expect(&list, 0, "manual0", "1", 1);
    expect(&list, 127, "manual127", "1", 128);

    list = (mw_references){0};
    char text[MW_EXCERPT + 20];
    memset(text, ' ', sizeof(text));
    memcpy(text, "ok(1)", 5);
    strcpy(text + MW_EXCERPT - 6, "cut(1)more late(2)");
    mw_references_add(&list, text, 20, NULL, NULL);
    assert(list.count == 1 && list.truncated);
    expect(&list, 0, "ok", "1", 20);
    list = (mw_references){0};
    mw_references_add(&list, "last(2)\npast(3)", INT_MAX, NULL, NULL);
    assert(list.count == 1 && list.truncated);
    expect(&list, 0, "last", "2", INT_MAX);
    puts("bounded references, excerpt size and line number overflow passed");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "prose") || !strcmp(mode, "all")) prose();
    if (!strcmp(mode, "append") || !strcmp(mode, "all")) append();
    if (!strcmp(mode, "malformed") || !strcmp(mode, "all")) malformed();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    return 0;
}

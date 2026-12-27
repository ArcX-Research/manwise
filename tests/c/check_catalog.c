/* cases: index ranking fuzzy limits tasks commands grounding */
#include "browser.h"
#include "catalog.h"
#include "search.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static mw_catalog *build(const char *text) {
    mw_document *doc = mw_document_create();
    mw_catalog *c = mw_catalog_create();
    assert(mw_document_feed(doc, text, strlen(text)) && mw_document_finish(doc));
    assert(!mw_catalog_build(c, doc, mw_now() + 5000));
    mw_document_free(doc);
    return c;
}

static void first(mw_catalog *c, const char *query, const char *topic, const char *section) {
    mw_match m;
    assert(mw_catalog_search(c, query, "", &m, 1) == 1);
    assert(!strcmp(m.topic, topic) && !strcmp(m.section, section));
}
static void check_index(void) {
    mw_catalog *c = build(
        "printf(3), fprintf(3) - formatted output conversion\n"
        "printf, fprintf (3, 3p) - formatted output conversion\n"
        "printf (1) [builtin] - formatted output\n"
        "printf(1)\n"
        "printf(1) - print a line\n"
        "[(1) - evaluate expressions\n"
        "bad /path(1), ../oops(2), -option(1), truncated...(3), malformed(--), missing\n"
        "net(4/amd64) - network\n");
    mw_match rows[10];
    assert(mw_catalog_size(c) == 7);
    assert(mw_catalog_search(c, "", "", rows, 10) == 7);
    assert(!strcmp(rows[0].topic, "["));
    assert(!strcmp(rows[1].description, "formatted output"));
    mw_match borrowed = rows[1];
    assert(mw_catalog_search(c, "printf", "3", rows, 10) == 2);
    assert(!strcmp(rows[0].topic, "printf") && !strcmp(rows[0].section, "3"));
    assert(!strcmp(rows[1].topic, "fprintf") && !strcmp(rows[1].section, "3"));
    assert(mw_catalog_search(c, "   ", "3p", rows, 10) == 2);
    assert(!strcmp(rows[0].section, "3p") && !strcmp(rows[1].section, "3p"));
    assert(mw_catalog_search(c, "", "4", rows, 10) == 1 && !strcmp(rows[0].topic, "net"));
    assert(!strcmp(borrowed.topic, "printf") && !strcmp(borrowed.section, "1"));
    mw_catalog_free(c);
    puts("validated aliases, deduplication, catalogue browsing and exact sections passed");
}
static void ranking(void) {
    mw_catalog *c = build(
        "git-commit-tree(1) - create a new commit\n"
        "commit-git(1) - alternative\n"
        "git(1) - the content tracker\n"
        "git-commit(1) - record changes\n"
        "Net::DNS(3pm) - Perl DNS interface\n"
        "scp(1) - secure file copy\n"
        "cp(1) - copy files\n"
        "copyfile(3) - copy a file\n"
        "curl(1) - transfer a URL\n"
        "client(1) - a URL transfer\n"
        "rebase-base(1) - utility\n"
        "other(1) - base utility\n"
        "printf(3) - formatted output conversion\n"
        "printf(1) - formatted output\n"
        "printf_l(3) - localized formatted output conversion\n");
    first(c, "Git  CoM", "git-commit", "1");
    first(c, " git commit  ", "git-commit", "1");
    first(c, "commit git", "commit-git", "1");
    first(c, "net dns", "Net::DNS", "3pm");
    first(c, "copy", "cp", "1");
    first(c, "secure copy", "scp", "1");
    /* An interior match in curl or transfer must not hide the later
     * URL or the standalone article in the description. */
    first(c, "URL", "curl", "1");
    first(c, "transfer a URL", "curl", "1");
    first(c, "base", "rebase-base", "1");
    first(c, "git changes", "git-commit", "1");
    first(c, "printf", "printf", "1");
    mw_match rows[5];
    assert(!mw_catalog_search(c, "commit absent", "", rows, 5));
    assert(mw_catalog_search(c, "printf", "", rows, 2) == 2);
    assert(!strcmp(rows[1].topic, "printf") && !strcmp(rows[1].section, "3"));
    assert(mw_catalog_search(c, "git commit", "", rows, 5) == 3);
    assert(!strcmp(rows[1].topic, "git-commit-tree"));
    mw_catalog_free(c);
    puts("ranked names, prefixes, joined names and description words passed");
}
static void fuzzy(void) {
    mw_catalog *c = build(
        "curly(1) - other command\n"
        "curl(1) - transfer a URL\n"
        "curl_easy_init(3) - start a session\n"
        "printf(1) - formatted output\n"
        "git(1) - content tracker\n");
    first(c, "CRUL", "curl", "1");
    first(c, "clrl", "curl", "1");
    first(c, "cuurl", "curl", "1");
    first(c, "gti", "git", "1");
    first(c, "print", "printf", "1");
    first(c, "prntf", "printf", "1");
    first(c, "ptf", "printf", "1");
    first(c, "crl", "curl", "1");
    mw_catalog_free(c);
    puts("single edits, transpositions and subsequences passed");
}
static void tasks(void) {
    mw_catalog *c = build(
        "copy(9) - copy files\ncopyfile(3) - copy a file\n"
        "cpio(1) - copy files to and from archives\ncp(1) - copy files\n"
        "curl(1) - transfer a URL\n"
        "find(1) - walk a file hierarchy\nfind(n) - search for classes\n"
        "locate(1) - find filenames quickly\n"
        "grep(1), egrep(1) - file pattern searcher\n"
        "du(1) - display disk usage statistics\ndf(1) - display free disk space\n"
        "compress(1) - compress and expand data\nzless(1) - view compressed files\n"
        "ls(1) - list directory contents\n"
        "test(1), [(1) - condition evaluation utility\n"
        "which(1) - locate a program\ngit-commit(1) - record changes\n");
    static const char *const cases[][2] = {
        {"How do I copy files?", "cp"}, {"transfer a URL", "curl"},
        {"find files by name", "find"}, {"search for text in files", "grep"},
        {"What command can I use to show disk usage?", "du"}, {"show disk space", "df"},
        {"compress a file", "compress"}, {"list directory contents", "ls"},
        {"show hidden files by size", "ls"}, {"how big is this folder?", "du"},
        {"how can I list the contents of a directory?", "ls"},
        {"test", "test"}, {"find", "find"}, {"which", "which"}, {"[", "["}, {"git commit", "git-commit"}
    };
    mw_match rows[20];
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        assert(mw_catalog_tools(c, cases[i][0], rows, 1) == 1);
        assert(!strcmp(rows[0].topic, cases[i][1]) && !strcmp(rows[0].section, "1"));
    }
    assert(mw_catalog_tools(c, "copy files", rows, 20) == 2);
    assert(!strcmp(rows[0].description, "copy files") && !strcmp(rows[1].topic, "cpio"));
    assert(mw_catalog_tools(c, "compress a file", rows, 20) == 1);
    assert(mw_catalog_tools(c, "find files by name", rows, 20) == 2 && !strcmp(rows[1].topic, "locate"));
    assert(!mw_catalog_tools(c, "copy unavailableformat files", rows, 20));
    assert(!mw_catalog_tools(c, "how do I?", rows, 20));
    assert(!mw_catalog_tools(c, "test\xff", rows, 1));
    assert(!mw_catalog_tools(c, "test", NULL, 1));
    first(c, "copy", "copy", "9");
    mw_catalog_free(c);

    c = build("clone(1p) - copy files\nadmin(8) - copy files\nplay(6x) - copy files\n"
              "hidden(3p) - copy files\nconfig(5) - copy files\n");
    assert(mw_catalog_tools(c, "", rows, SIZE_MAX) == 3);
    assert(mw_catalog_tools(c, "how do I copy files?", rows, 20) == 3);
    assert(!strcmp(rows[0].topic, "clone") && !strcmp(rows[1].topic, "admin") && !strcmp(rows[2].topic, "play"));
    assert(!mw_catalog_tools(c, "transfer a URL", rows, 20));
    assert(!mw_catalog_tools(c, "show hidden files by size", rows, 20));
    mw_catalog_free(c);
    puts("question wording, local command sections and task ranking passed");
}
static void commands(void) {
    static const char *const cases[][2] = {
        {"where am I?", "pwd"}, {"list files", "ls"}, {"list files in detail", "ls -l"},
        {"list hidden files", "ls -la"}, {"list hidden files with sizes", "ls -lah"},
        {"list recent files", "ls -lt"}, {"list hidden files by date", "ls -lat"},
        {"list files by size", "ls -lhS"}, {"list all files by size in bytes", "ls -laS"},
        {"how do I show hidden files by size?", "ls -lahS"},
        {"show disk space", "df -h ."}, {"how big is this folder?", "du -sh ."},
        {"what time is it?", "date"}, {"what time is it in UTC?", "date -u"},
        {"show system information", "uname -srm"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        const char *suggestion = mw_task_command(cases[i][0]), *literal = mw_task_command(cases[i][1]);
        assert(suggestion && literal && !strcmp(suggestion, cases[i][1]) && !strcmp(literal, cases[i][1]));
    }
    static const char *const rejected[] = {
        "", "ls -l /tmp", "ls -L", "ls -lahs", "date -U", "ls | wc", "'pwd'", "pwd\n",
        "show disk space and list files", "list files in /tmp", "show hidden files; date",
        "list files -a", "list \"files\"", "ls $(pwd)", "test", "find", "search files"
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) assert(!mw_task_command(rejected[i]));
    assert(!mw_task_command(NULL));
    puts("fixed suggestions and ambiguous or extra command text passed");
}
static void limits(void) {
    mw_catalog *c = build("");
    mw_match row;
    assert(!mw_catalog_size(c) && !mw_catalog_search(c, "", "", &row, 1));
    mw_document *doc = mw_document_create();
    static const char line[] = "item(1) - sample\n";
    assert(!strcmp(mw_catalog_build(c, doc, mw_now() + 5000), "storage_error"));
    assert(mw_document_feed(doc, line, sizeof(line) - 1) && mw_document_finish(doc));
    assert(!strcmp(mw_catalog_build(c, doc, mw_now() - 1), "timeout"));
    assert(!mw_catalog_size(c));
    assert(!mw_catalog_build(c, doc, mw_now() + 5000));
    assert(!mw_catalog_search(c, "item", "", NULL, 0));
    assert(!mw_catalog_search(c, "item item item item item item item item item", "", &row, 1));
    assert(!mw_catalog_search(c, "item\xff", "", &row, 1));
    char long_query[300];
    memset(long_query, ' ', sizeof(long_query)); long_query[sizeof(long_query) - 1] = '\0';
    assert(!mw_catalog_search(c, long_query, "", &row, 1));
    assert(!mw_catalog_tools(c, long_query, &row, 1));
    assert(!mw_catalog_tools(c, "item item item item item item item item item", &row, 1));
    assert(!mw_task_command(long_query));
    assert(mw_catalog_search(c, "item", "", &row, SIZE_MAX) == 1);
    mw_document_free(doc); mw_catalog_free(c);

    /* One line fans out into many aliases. Bound storage before deduplication. */
    char aliases[MW_SEARCH_NAMES * 3 + 16];
    size_t used = 0;
    for (size_t i = 1; i < MW_SEARCH_NAMES; i++) { memcpy(aliases + used, "x, ", 3); used += 3; }
    memcpy(aliases + used, "x(1) - page\n", 12); used += 12;
    doc = mw_document_create(); c = mw_catalog_create();
    for (size_t i = 0; i < 65; i++) assert(mw_document_feed(doc, aliases, used));
    assert(mw_document_finish(doc));
    assert(!strcmp(mw_catalog_build(c, doc, mw_now() + 5000), "catalog_too_large"));
    assert(!mw_catalog_size(c));
    mw_document_free(doc); mw_catalog_free(c);
    puts("empty, unfinished, expired and oversized input checks passed");
}
static void grounding(void) {
    static mw_browser b;
    b.job = READ; /* Inspect the index reference without starting a viewer. */
    b.chat.include = 1;
    b.catalog = build("write(1) - send a message to another user\n"
                      "sed(1) - stream editor\n"
                      "awk(1) - pattern scanning and processing language\n"
                      "grep(1) - search for patterns\n"
                      "just(1) - command runner\n"
                      "script(1) - make a typescript\n");
    const char *const cases[][2] = {
        {"write a program to manipulate the contents of text files using just commands", "sed"},
        {"Please write a shell script to edit file contents", "sed"},
        {"write a shell function to edit file contents", "sed"},
        {"write a script to replace text in a file using awk", "awk"},
        {"write a program that is powerful enough to manipulate content in files with awk", "awk"},
        {"write a script to search for text in files", "grep"},
        {"write a program to modify filenames", ""},
        {"write a script to count files", ""},
        {"explain write", "write"},
        {"write", "write"}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(*cases); i++) {
        snprintf(b.chat.question.text, sizeof(b.chat.question.text), "%s", cases[i][0]);
        assert(!mw_ground(&b));
        assert(!strcmp(b.chat.topic, cases[i][1]));
    }
    mw_catalog_free(b.catalog);
    b.catalog = build("write(1) - send a message to another user\n");
    snprintf(b.chat.question.text, sizeof(b.chat.question.text), "%s", cases[0][0]);
    assert(!mw_ground(&b) && !*b.chat.topic);
    mw_catalog_free(b.catalog);
    puts("program requests, named tools and unavailable editor checks passed");
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    if (!strcmp(mode, "index") || !strcmp(mode, "all")) check_index();
    if (!strcmp(mode, "ranking") || !strcmp(mode, "all")) ranking();
    if (!strcmp(mode, "fuzzy") || !strcmp(mode, "all")) fuzzy();
    if (!strcmp(mode, "tasks") || !strcmp(mode, "all")) tasks();
    if (!strcmp(mode, "commands") || !strcmp(mode, "all")) commands();
    if (!strcmp(mode, "grounding") || !strcmp(mode, "all")) grounding();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    return 0;
}

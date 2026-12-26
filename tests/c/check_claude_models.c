/* cases: picker snapshots efforts files limits */
#include "manwise.h"
#include "models.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char home[1024], config[1050];
static mw_models out;

static void snapshot(const char *name, int fetched, const char *entries) {
    FILE *f = fopen(name, "w");
    assert(f && fprintf(f, "{\"version\":2,\"fetchedAt\":%d,\"catalog\":{\"surface\":\"cc\","
                           "\"config\":{\"models\":[%s]}}}", fetched, entries) > 0);
    assert(!fclose(f) && !chmod(name, 0600));
}

static void picker(void) {
    snapshot("main.json", 100,
             "{\"section\":\"overflow\",\"id\":\"claude-other-1\"},"
             "{\"section\":\"main\",\"id\":\"claude-first-2\",\"name\":\"First 2\"},"
             "{\"section\":\"main\",\"id\":\"claude-first-1\"},"
             "{\"section\":\"main\",\"id\":\"claude-bad-1 --help\"},"
             "{\"section\":\"main\",\"id\":\"claude-next-1\",\"name\":\"bad\\u001b\"},"
             "{\"section\":\"main\",\"id\":\"--help\"},"
             "{\"section\":\"hidden\",\"id\":\"claude-hidden-1\"},null");
    mw_claude_models(&out);
    assert(out.count == 2 && !strcmp(out.items[0].id, "claude-first-2"));
    assert(!strcmp(out.items[0].label, "First 2"));
    assert(!strcmp(out.items[1].id, "claude-next-1") && !strcmp(out.items[1].label, out.items[1].id));
    assert(!unlink("main.json"));
    puts("Claude picker order, families and safe labels passed");
}

static void snapshots(void) {
    snapshot("older.json", 100, "{\"section\":\"main\",\"id\":\"claude-other-1\"}");
    snapshot("reduced.json", 101, "{\"section\":\"main\",\"id\":\"claude-new-1\"}");
    snapshot("full.json", 101, "{\"section\":\"main\",\"id\":\"claude-new-1\",\"name\":\"New 1\"}");
    snapshot("invalid.json", 102, "false");
    assert(!setenv("CLAUDE_CONFIG_DIR", config, 1) && !unsetenv("HOME"));
    mw_claude_models(&out);
    assert(out.count == 1 && !strcmp(out.items[0].label, "New 1"));
    assert(!unlink("full.json"));
    mw_claude_models(&out);
    assert(out.count == 1 && !strcmp(out.items[0].label, "claude-new-1"));
    assert(!unlink("older.json") && !unlink("reduced.json") && !unlink("invalid.json"));
    assert(!unsetenv("CLAUDE_CONFIG_DIR") && !setenv("HOME", home, 1));
    puts("Claude newest valid snapshot, named tie and reduced catalog passed");
}

static void efforts(void) {
    snapshot("effort.json", 100,
        "{\"section\":\"main\",\"id\":\"claude-opus-5-6\",\"thinking\":{\"type\":\"effort\","
        "\"effort_options\":[{\"id\":\"medium\"},{\"id\":\"xhigh\"},{\"id\":\"medium\"},"
        "{\"id\":\"ultra\"},{\"id\":\"persistent\"},{\"id\":\"none\"},{\"id\":\"max --flag\"},"
        "{\"id\":false},{\"effort\":\"low\"},\"high\"]}},"
        "{\"section\":\"main\",\"id\":\"claude-sonnet-5-6\",\"thinking\":{\"type\":\"off\"}},"
        "{\"section\":\"main\",\"id\":\"claude-other-42\"},"
        "{\"section\":\"main\",\"id\":\"claude-haiku-5-5\",\"thinking\":{\"type\":\"effort\"}}");
    mw_claude_models(&out);
    assert(out.count == 4 && out.items[0].efforts == (1U | (1U << 2) | (1U << 4)));
    for (int i = 1; i < out.count; i++) assert(out.items[i].efforts == 1U);
    assert(!unlink("effort.json"));
    snapshot("reduced.json", 101,
        "{\"section\":\"main\",\"id\":\"claude-opus-4-6\"},"
        "{\"section\":\"main\",\"id\":\"claude-sonnet-5-6\"},"
        "{\"section\":\"main\",\"id\":\"claude-haiku-5-5\"},"
        "{\"section\":\"main\",\"id\":\"claude-fable-5-2\"},"
        "{\"section\":\"main\",\"id\":\"claude-other-5-6\"}");
    mw_claude_models(&out);
    assert(out.count == 5 && out.items[0].efforts == (63U & ~(1U << 4)));
    for (int i = 1; i < 4; i++) assert(out.items[i].efforts == 63U);
    assert(out.items[4].efforts == 1U && !unlink("reduced.json"));
    puts("Claude effort metadata, CLI choices and reduced catalog passed");
}

static void files(void) {
    out.count = 1;
    snapshot("catalog.data", 500, "{\"section\":\"main\",\"id\":\"claude-safe-1\"}");
    assert(!symlink("catalog.data", "symlink.json") && !mkfifo("fifo.json", 0600));
    snapshot("unsafe.json", 501, "{\"section\":\"main\",\"id\":\"claude-test-1\"}");
    assert(!chmod("unsafe.json", 0666));
    mw_claude_models(&out);
    assert(!out.count);
    assert(!chmod("unsafe.json", 0600) && !setenv("CLAUDE_CONFIG_DIR", "../..", 1));
    mw_claude_models(&out);
    assert(!out.count && !unsetenv("CLAUDE_CONFIG_DIR"));
    assert(!unlink("catalog.data") && !unlink("symlink.json") && !unlink("fifo.json") && !unlink("unsafe.json"));
    puts("Claude cache skips links, pipes, writable files and relative overrides");
}

static void limits(void) {
    FILE *f = fopen("large.json", "w");
    assert(f);
    fputs("{\"version\":2,\"fetchedAt\":42,\"catalog\":{\"surface\":\"cc\",\"config\":{\"models\":[", f);
    for (int i = MW_MODEL_MAX + 5; i > 0; i--) {
        fprintf(f, "{\"section\":\"main\",\"id\":\"claude-family%d-2\"},", i);
        if (i % 3 == 0)
            fprintf(f, "{\"section\":\"main\",\"id\":\"claude-family%d-1\"},", i);
    }
    assert(fputs("{\"section\":\"main\",\"id\":\"claude-last-1\"}]}}}", f) >= 0);
    assert(!fclose(f) && !chmod("large.json", 0600));
    mw_claude_models(&out);
    assert(out.count == MW_MODEL_MAX);
    for (int i = 0; i < out.count; i++) {
        char expected[64];
        snprintf(expected, sizeof(expected), "claude-family%d-2", MW_MODEL_MAX + 5 - i);
        assert(!strcmp(out.items[i].id, expected));
    }
    assert(!unlink("large.json"));
    puts("Claude model limits, deduplication and original family order passed");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    const char *tmp = getenv("TMPDIR");
    int n = snprintf(home, sizeof(home), "%s/manwise-claude-XXXXXX", tmp && *tmp == '/' ? tmp : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(home) && mkdtemp(home));
    snprintf(config, sizeof(config), "%s/.claude", home);
    assert(!setenv("HOME", home, 1) && !unsetenv("CLAUDE_CONFIG_DIR"));
    assert(!mkdir(config, 0700) && !chdir(config) && !mkdir("cache", 0700));
    assert(!mkdir("cache/model-catalog", 0700) && !chdir("cache/model-catalog"));
    if (!strcmp(mode, "picker") || !strcmp(mode, "all")) picker();
    if (!strcmp(mode, "snapshots") || !strcmp(mode, "all")) snapshots();
    if (!strcmp(mode, "efforts") || !strcmp(mode, "all")) efforts();
    if (!strcmp(mode, "files") || !strcmp(mode, "all")) files();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    assert(!chdir(config) && !rmdir("cache/model-catalog") && !rmdir("cache"));
    assert(!chdir("/") && !rmdir(config) && !rmdir(home));
    return 0;
}

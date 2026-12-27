/* cases: ids ranked efforts limits malformed trust */
#include "manwise.h"
#include "models.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/manwise-models.XXXXXX";
static char home[128], path[160];
static mw_models m;

static void ids(void) {
    char long_id[66];
    memset(long_id, 'x', 65);
    long_id[65] = 0;
    assert(!mw_model_id(long_id) && mw_model_id(long_id + 1));
    assert(mw_model_id("v1.0-fast_x") && mw_model_id("2Z"));
    assert(!mw_model_id(NULL) && !mw_model_id("") && !mw_model_id("-m") && !mw_model_id(".a"));
    assert(!mw_model_id("_x") && !mw_model_id("a b") && !mw_model_id("a/b") && !mw_model_id("a\n"));
    assert(!mw_model_id("xé") && !mw_model_id("a=b"));
}

static void write_cache(const char *json) {
    FILE *f = fopen(path, "w");
    assert(f && fputs(json, f) >= 0 && !fclose(f));
    assert(!chmod(path, 0600));
}

static void ranked(void) {
    write_cache("{\"models\":["
        "{\"slug\":\"last\",\"visibility\":\"list\"},"
        "{\"slug\":\"x\",\"display_name\":\"Old\",\"visibility\":\"list\",\"priority\":9},"
        "{\"slug\":\"hidden\",\"visibility\":\"hide\"},"
        "{\"slug\":\"unknown\"},"
        "{\"slug\":\"-flag\",\"visibility\":\"list\"},"
        "{\"slug\":\"bad/path\",\"visibility\":\"list\"},"
        "{\"slug\":\"y\",\"display_name\":\"Bad\\u001b[2J\",\"visibility\":\"list\",\"priority\":6},"
        "{\"slug\":\"z\",\"display_name\":\"Bad\\nLabel\",\"visibility\":\"list\",\"priority\":6},"
        "{\"slug\":\"x\",\"display_name\":\"Model X\",\"visibility\":\"list\",\"priority\":1},"
        "{\"slug\":\"x\",\"visibility\":\"list\",\"priority\":3}]}");
    mw_codex_models(&m);
    assert(m.count == 4);
    assert(!strcmp(m.items[0].id, "x") && !strcmp(m.items[0].label, "Model X"));
    assert(!strcmp(m.items[1].label, "y") && !strcmp(m.items[2].label, "z"));
    assert(!strcmp(m.items[3].id, "last"));
    assert(!setenv("CODEX_HOME", root, 1));
    mw_codex_models(&m);
    assert(m.count == 0); /* A missing override must not fall back to another profile. */
    assert(!unsetenv("CODEX_HOME"));
    mw_codex_models(&m);
    assert(m.count == 4);
    assert(!unlink(path));
}

static void efforts(void) {
    static const char *const names[] = {
        NULL, "low", "medium", "high", "xhigh", "max", "ultra", "persistent", "minimal", "none"
    };
    assert(!mw_effort_name(-1) && !mw_effort_name(0) && !mw_effort_name(MW_EFFORT_MAX + 1));
    for (int i = 1; i <= MW_EFFORT_MAX; i++) assert(!strcmp(mw_effort_name(i), names[i]));
    write_cache("{\"models\":["
        "{\"slug\":\"alpha\",\"visibility\":\"list\",\"priority\":9,"
        "\"supported_reasoning_levels\":[{\"effort\":\"max\"}]},"
        "{\"slug\":\"beta\",\"visibility\":\"list\",\"default_reasoning_level\":\"high\"},"
        "{\"slug\":\"alpha\",\"visibility\":\"list\",\"priority\":0,"
        "\"supported_reasoning_levels\":[{\"effort\":\"high\"},{\"effort\":\"ultra\"},"
        "{\"effort\":\"high\"},{\"effort\":\"none\"},{\"effort\":\"minimal\"},"
        "{\"effort\":\"--flag\"},{\"effort\":\"HIGH\"},{\"effort\":\"low\\n\"},"
        "{\"effort\":true},null,\"low\",{\"id\":\"low\"}]},"
        "{\"slug\":\"gamma\",\"visibility\":\"list\",\"supported_reasoning_levels\":{\"effort\":\"max\"}}]}");
    mw_codex_models(&m);
    assert(m.count == 3 && !strcmp(m.items[0].id, "alpha"));
    assert(m.items[0].efforts == (1U | (1U << 3) | (1U << 6) | (1U << 8) | (1U << 9)));
    assert(m.items[1].efforts == 1U && m.items[2].efforts == 1U);
    assert(!unlink(path));
}

static void limits(void) {
    FILE *f = fopen(path, "w");
    assert(f);
    fputs("{\"extra\":\"", f);
    for (int i = 0; i < 650000; i++) fputc('x', f);
    fputs("\",\"models\":[", f);
    /* More entries than fit, in reverse priority order. A duplicate at
     * the very end should still replace the earlier, lower-ranked item. */
    for (int i = MW_MODEL_MAX + 7; i > 0; i--)
        fprintf(f, "{\"slug\":\"item%d\",\"priority\":%d,\"visibility\":\"list\"},", i, i);
    fprintf(f, "{\"slug\":\"item%d\",\"priority\":0,\"visibility\":\"list\",\"display_name\":\"First\"},",
            MW_MODEL_MAX + 7);
    fprintf(f, "{\"slug\":\"item%d\",\"priority\":0,\"visibility\":\"list\",\"display_name\":\"Tie\"}",
            MW_MODEL_MAX + 7);
    assert(fputs("]}", f) >= 0 && !fclose(f) && !chmod(path, 0600));
    mw_codex_models(&m);
    assert(m.count == MW_MODEL_MAX);
    assert(!strcmp(m.items[0].label, "First"));
    for (int i = 0; i < m.count; i++) {
        char expected[32];
        snprintf(expected, sizeof(expected), "item%d", i ? i : MW_MODEL_MAX + 7);
        assert(!strcmp(m.items[i].id, expected));
    }
    assert(!truncate(path, 3 * 1024 * 1024));
    mw_codex_models(&m);
    assert(!m.count && !unlink(path));
}

static void malformed(void) {
    const char *cases[] = {
        "", "{", "{\"models\":{}}", "{\"models\":[false,null,{},7]}",
        "{\"models\":[{\"slug\":\"x\\u0000bad\",\"visibility\":\"list\"}]}",
        "{\"models\":[{\"slug\":\"x\\uZZZZbad\",\"visibility\":\"list\"}]}",
        "{\"models\":[{\"slug\":\"x\",\"visibility\":\"list\"}]} trailing"
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        write_cache(cases[i]);
        mw_codex_models(&m);
        assert(!m.count);
    }
    assert(!unlink(path));
}

static void trust(void) {
    write_cache("{\"models\":[{\"slug\":\"x\",\"visibility\":\"list\"}]}");
    assert(!chmod(home, 0777));
    mw_codex_models(&m);
    assert(!m.count && !chmod(home, 0700));
    assert(!chmod(path, 0666));
    mw_codex_models(&m);
    assert(!m.count);
    assert(!chmod(path, 0600));
    char target[160];
    snprintf(target, sizeof(target), "%s/other", root);
    assert(!rename(path, target) && !symlink(target, path));
    mw_codex_models(&m);
    assert(!m.count);
    assert(!unlink(path) && !unlink(target) && !mkfifo(path, 0600));
    mw_codex_models(&m);
    assert(!m.count && !unlink(path));
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    assert(mkdtemp(root));
    snprintf(home, sizeof(home), "%s/.codex", root);
    snprintf(path, sizeof(path), "%s/models_cache.json", home);
    assert(!mkdir(home, 0700) && !setenv("HOME", root, 1) && !setenv("CODEX_HOME", home, 1));
    if (!strcmp(mode, "ids") || !strcmp(mode, "all")) ids();
    if (!strcmp(mode, "ranked") || !strcmp(mode, "all")) ranked();
    if (!strcmp(mode, "efforts") || !strcmp(mode, "all")) efforts();
    if (!strcmp(mode, "limits") || !strcmp(mode, "all")) limits();
    if (!strcmp(mode, "malformed") || !strcmp(mode, "all")) malformed();
    if (!strcmp(mode, "trust") || !strcmp(mode, "all")) trust();
    assert(!rmdir(home) && !rmdir(root));
    puts("local model discovery passed");
    return 0;
}

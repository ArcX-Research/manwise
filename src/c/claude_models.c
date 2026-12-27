#include "manwise.h"
#include "models.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static DIR *catalog_dir(void) {
    const char *root = getenv("CLAUDE_CONFIG_DIR");
    int custom = root && *root;
    if (!custom) root = getenv("HOME");
    if (!root || *root != '/') return NULL;
    int fd = mw_model_directory(AT_FDCWD, root);
    static const char *const path[] = {".claude", "cache", "model-catalog"};
    for (int i = custom; fd >= 0 && i < 3; i++) {
        int child = mw_model_directory(fd, path[i]);
        close(fd);
        fd = child;
    }
    if (fd < 0) return NULL;
    DIR *dir = fdopendir(fd);
    if (!dir) close(fd);
    return dir;
}

typedef struct { const char *id, *label; size_t prefix; int order; const cJSON *thinking; } candidate;

/* Only reduced snapshots omit thinking metadata. Limit their fallback to
 * known IDs per https://code.claude.com/docs/en/model-config#adjust-effort-level.
 * The local --effort option accepts low through max, not workflow modes. */
static unsigned claude_efforts(const candidate *row) {
    if (row->thinking) {
        const char *type = mw_string(mw_get(row->thinking, "type"));
        if (!type || strcmp(type, "effort")) return 1U;
        return mw_model_efforts(mw_get(row->thinking, "effort_options"), "id", 5);
    }
    static const char *const known[] = {
        "claude-opus-4-7", "claude-opus-4-8", "claude-opus-5", "claude-opus-5-5", "claude-opus-5-6",
        "claude-sonnet-5", "claude-sonnet-5-5", "claude-sonnet-5-6", "claude-haiku-5-5",
        "claude-fable-5", "claude-fable-5-1", "claude-fable-5-2"
    };
    unsigned all = (1U << 6) - 1;
    if (!strcmp(row->id, "claude-opus-4-6") || !strcmp(row->id, "claude-sonnet-4-6"))
        return all & ~(1U << 4);
    for (size_t i = 0; i < sizeof(known) / sizeof(*known); i++)
        if (!strcmp(row->id, known[i])) return all;
    return 1U;
}

static int by_order(const void *left, const void *right) {
    const candidate *a = left, *b = right;
    return a->order - b->order;
}

static int by_family(const void *left, const void *right) {
    const candidate *a = left, *b = right;
    if (a->prefix != b->prefix) return a->prefix < b->prefix ? -1 : 1;
    int diff = strncmp(a->id, b->id, a->prefix);
    return diff ? diff : by_order(a, b);
}

/* Keep the first main entry in each family, then restore the CLI's
 * ordering before applying the limit. Overflow entries stay hidden. */
static int collect(candidate *rows, const cJSON *models) {
    int n = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, models) {
        if (!cJSON_IsObject(entry)) continue;
        const char *section = mw_string(mw_get(entry, "section"));
        const char *id = mw_string(mw_get(entry, "id"));
        if (!section || strcmp(section, "main") || !mw_model_id(id) || strncmp(id, "claude-", 7)) continue;
        const char *dash = strchr(id + 7, '-');
        if (!dash || dash == id + 7 || !dash[1]) continue;
        rows[n] = (candidate){id, mw_string(mw_get(entry, "name")), (size_t)(dash + 1 - id), n,
                              mw_get(entry, "thinking")};
        n++;
    }
    qsort(rows, (size_t)n, sizeof(*rows), by_family);
    int unique = 0;
    for (int i = 0; i < n; i++) {
        const candidate *p = &rows[i];
        if (unique && rows[unique - 1].prefix == p->prefix && !strncmp(rows[unique - 1].id, p->id, p->prefix)) continue;
        rows[unique++] = *p;
    }
    qsort(rows, (size_t)unique, sizeof(*rows), by_order);
    return unique < MW_MODEL_MAX ? unique : MW_MODEL_MAX;
}

/* A full and a reduced catalog can describe the same fetch. Prefer the
 * one with names on a tie. Never merge unrelated snapshots or read state. */
static void consider(mw_models *out, const cJSON *root, double *latest, int *named) {
    const cJSON *version = mw_get(root, "version"), *when = mw_get(root, "fetchedAt");
    if (!cJSON_IsNumber(version) || version->valuedouble != 2 || !cJSON_IsNumber(when) ||
        when->valuedouble <= 0 || when->valuedouble > 9007199254740991.0 || when->valuedouble < *latest) return;
    const cJSON *catalog = mw_get(root, "catalog");
    const char *surface = mw_string(mw_get(catalog, "surface"));
    const cJSON *models = mw_get(mw_get(catalog, "config"), "models");
    if (!surface || strcmp(surface, "cc") || !cJSON_IsArray(models)) return;
    int capacity = cJSON_GetArraySize(models);
    if (capacity <= 0) return;
    candidate *rows = calloc((size_t)capacity, sizeof(*rows));
    if (!rows) return;
    int count = collect(rows, models);
    int names = 0;
    for (int i = 0; i < count; i++) {
        mw_model item;
        mw_model_set(&item, rows[i].id, rows[i].label);
        if (strcmp(item.id, item.label)) names++;
    }
    if (count && (when->valuedouble > *latest || names > *named)) {
        *latest = when->valuedouble;
        *named = names;
        out->count = count;
        for (int i = 0; i < count; i++) {
            mw_model_set(&out->items[i], rows[i].id, rows[i].label);
            out->items[i].efforts = claude_efforts(&rows[i]);
        }
    }
    free(rows);
}

void mw_claude_models(mw_models *out) {
    memset(out, 0, sizeof(*out));
    DIR *dir = catalog_dir();
    if (!dir) return;
    double latest = 0;
    int named = 0, files = 0;
    for (int i = 0; i < 128 && files < 8; i++) {
        const struct dirent *entry = readdir(dir);
        if (!entry) break;
        const char *name = entry->d_name;
        size_t len = strlen(name);
        if (*name == '.' || len <= 5 || strcmp(name + len - 5, ".json")) continue;
        files++;
        cJSON *root = mw_model_cache(dirfd(dir), name);
        if (root) consider(out, root, &latest, &named);
        cJSON_Delete(root);
    }
    closedir(dir);
}

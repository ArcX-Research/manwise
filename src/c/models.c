#include "manwise.h"
#include "models.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MODEL_CACHE_BYTES (2 * 1024 * 1024)

static const char *const efforts[MW_EFFORT_MAX + 1] = {
    NULL, "low", "medium", "high", "xhigh", "max", "ultra", "persistent", "minimal", "none"
};

const char *mw_effort_name(int level) {
    return level > 0 && level <= MW_EFFORT_MAX ? efforts[level] : NULL;
}

/* Only the known literal token may ever leave the picker. A model's
 * default or its detailed descriptions are not supported-level lists. */
unsigned mw_model_efforts(const cJSON *levels, const char *key, int highest) {
    unsigned mask = 1U;
    if (!cJSON_IsArray(levels) || highest > MW_EFFORT_MAX) return mask;
    const cJSON *item;
    cJSON_ArrayForEach(item, levels) {
        if (!cJSON_IsObject(item)) continue;
        const char *name = mw_string(mw_get(item, key));
        if (!name) continue;
        for (int level = 1; level <= highest; level++)
            if (!strcmp(name, efforts[level])) mask |= 1U << level;
    }
    return mask;
}

int mw_model_id(const char *id) {
    if (!id || !*id) return 0;
    for (size_t i = 0; id[i]; i++) {
        char c = id[i];
        if (i >= 64) return 0;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
        if (!i || (c != '.' && c != '-' && c != '_')) return 0;
    }
    return 1;
}

void mw_model_set(mw_model *model, const char *id, const char *label) {
    if (!mw_model_id(id)) return;
    size_t n = label ? strnlen(label, sizeof(model->label)) : 0;
    if (!n || n == sizeof(model->label) || label[0] == ' ' || label[n - 1] == ' ') label = id;
    for (const char *p = label; *p; p++) {
        if ((unsigned char)*p < 32 || (unsigned char)*p > 126) { label = id; break; }
    }
    snprintf(model->id, sizeof(model->id), "%s", id);
    snprintf(model->label, sizeof(model->label), "%s", label);
    model->efforts = 1U;
}

/* Model metadata can exceed the RPC parser's 64 KiB limit. Bound the size
 * of the JSON tree separately and reject strings that cJSON could truncate
 * at a decoded NUL, including malformed Unicode escapes. */
static int cache_text(const char *data, size_t size) {
    int quoted = 0;
    size_t delimiters = 0;
    if (!mw_utf8(data, size)) return 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c < 32 && (quoted || (c != '\t' && c != '\n' && c != '\r'))) return 0;
        if (c == '"') quoted = !quoted;
        else if (quoted && c == '\\') {
            if (++i == size || !data[i]) return 0;
            if (data[i] != 'u') continue;
            if (size - i <= 4 || !memcmp(data + i + 1, "0000", 4)) return 0;
            for (int j = 0; j < 4; j++) {
                char digit = data[++i];
                if (!digit || !strchr("0123456789abcdefABCDEF", digit)) return 0;
            }
        } else if (!quoted && (c == ',' || c == '[' || c == '{') && ++delimiters > 32768) return 0;
    }
    return !quoted;
}

int mw_model_directory(int parent, const char *name) {
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) {
        close(fd);
        return -1;
    }
    return fd;
}

cJSON *mw_model_cache(int dirfd, const char *name) {
    if (!name || strchr(name, '/')) return NULL;
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) || st.st_size <= 0 || st.st_size > MODEL_CACHE_BYTES) {
        close(fd);
        return NULL;
    }
    size_t size = (size_t)st.st_size, at = 0;
    char *data = malloc(size + 1);
    while (data && at <= size) {
        ssize_t n = read(fd, data + at, size + 1 - at);
        if (n < 0 && errno == EINTR) continue;
        if (!n) break;
        if (n < 0) { at = 0; break; }
        at += (size_t)n;
    }
    close(fd);
    cJSON *json = NULL;
    if (data && at == size && cache_text(data, size)) {
        data[size] = 0;
        json = cJSON_ParseWithLengthOpts(data, size + 1, NULL, 1);
    }
    free(data);
    return json;
}

typedef struct { const char *id, *label; int priority, order; const cJSON *levels; } candidate;

static int by_priority(const void *left, const void *right) {
    const candidate *a = left, *b = right;
    if (a->priority != b->priority) return a->priority < b->priority ? -1 : 1;
    return a->order - b->order;
}

static int by_id(const void *left, const void *right) {
    const candidate *a = left, *b = right;
    int diff = strcmp(a->id, b->id);
    return diff ? diff : by_priority(a, b);
}

/* Group duplicates before limiting the list. The first row in each group
 * has the best priority, with the original cache order breaking ties. */
static void collect(mw_models *out, const cJSON *models) {
    int capacity = cJSON_GetArraySize(models);
    if (capacity <= 0) return;
    candidate *rows = calloc((size_t)capacity, sizeof(*rows));
    if (!rows) return;
    int n = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, models) {
        if (!cJSON_IsObject(entry)) continue;
        const char *id = mw_string(mw_get(entry, "slug"));
        const char *visibility = mw_string(mw_get(entry, "visibility"));
        if (!visibility || strcmp(visibility, "list") || !mw_model_id(id)) continue;
        const cJSON *value = mw_get(entry, "priority");
        int priority = cJSON_IsNumber(value) && value->valuedouble == value->valueint ? value->valueint : INT_MAX;
        rows[n] = (candidate){id, mw_string(mw_get(entry, "display_name")), priority, n,
                              mw_get(entry, "supported_reasoning_levels")};
        n++;
    }
    qsort(rows, (size_t)n, sizeof(*rows), by_id);
    int unique = 0;
    for (int i = 0; i < n; i++)
        if (!unique || strcmp(rows[unique - 1].id, rows[i].id)) rows[unique++] = rows[i];
    qsort(rows, (size_t)unique, sizeof(*rows), by_priority);
    out->count = unique < MW_MODEL_MAX ? unique : MW_MODEL_MAX;
    for (int i = 0; i < out->count; i++) {
        mw_model_set(&out->items[i], rows[i].id, rows[i].label);
        out->items[i].efforts = mw_model_efforts(rows[i].levels, "effort", MW_EFFORT_MAX);
    }
    free(rows);
}

void mw_codex_models(mw_models *out) {
    memset(out, 0, sizeof(*out));
    const char *home = getenv("CODEX_HOME");
    int custom = home && *home;
    if (!custom) home = getenv("HOME");
    if (!home || *home != '/') return;
    int dir = mw_model_directory(AT_FDCWD, home);
    if (dir >= 0 && !custom) {
        int child = mw_model_directory(dir, ".codex");
        close(dir);
        dir = child;
    }
    if (dir < 0) return;
    cJSON *root = mw_model_cache(dir, "models_cache.json");
    close(dir);
    const cJSON *models = mw_get(root, "models");
    if (cJSON_IsArray(models)) collect(out, models);
    cJSON_Delete(root);
}

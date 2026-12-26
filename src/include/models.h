#ifndef MANWISE_MODELS_H
#define MANWISE_MODELS_H

#define MW_MODEL_MAX 4095
#define MW_EFFORT_MAX 9

/* Bit zero always permits the CLI default, which sends no effort flag. */
typedef struct { char id[65], label[81]; unsigned efforts; } mw_model;
typedef struct { int count; mw_model items[MW_MODEL_MAX]; } mw_models;

void mw_codex_models(mw_models *out);
void mw_claude_models(mw_models *out);
int mw_model_id(const char *id);
const char *mw_effort_name(int level);

/* Shared readers for local CLI caches. The caller owns the parsed JSON. */
int mw_model_directory(int parent, const char *name);
struct cJSON *mw_model_cache(int dirfd, const char *name);
unsigned mw_model_efforts(const struct cJSON *levels, const char *key, int highest);
void mw_model_set(mw_model *model, const char *id, const char *label);

#endif

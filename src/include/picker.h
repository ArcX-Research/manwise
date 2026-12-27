#ifndef MANWISE_PICKER_H
#define MANWISE_PICKER_H

#define MW_PICKER_ROWS 8192

typedef struct { const char *provider, *id, *label; int backend; } mw_option;

/* Fill up to count indices, preserving input order among equal matches.
 * Put each CLI default (empty ID) before its models. The backend is opaque.
 * Queries accept up to 32 words. Fields and queries are at most 256 bytes. */
int mw_filter_agents(const mw_option *options, int count, const char *query, int *indices);

#endif

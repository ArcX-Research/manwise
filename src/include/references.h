#ifndef MANWISE_REFERENCES_H
#define MANWISE_REFERENCES_H

#define MW_REFERENCE_LIMIT 128

typedef struct { char topic[129], section[17]; int line; } mw_reference;
typedef struct { mw_reference entries[MW_REFERENCE_LIMIT]; int count, truncated; } mw_references;

/* Append distinct references from one formatted excerpt (MW_EXCERPT bytes).
 * Start with a zeroed list and give the one-based line of the excerpt. */
void mw_references_add(mw_references *list, const char *text, int first_line,
                       const char *self_topic, const char *self_section);

#endif

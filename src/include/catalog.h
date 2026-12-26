#ifndef MANWISE_CATALOG_H
#define MANWISE_CATALOG_H

#include "manwise.h"

typedef struct mw_catalog mw_catalog;
typedef struct { const char *topic, *section, *description; } mw_match;

mw_catalog *mw_catalog_create(void);
void mw_catalog_free(mw_catalog *catalog);
/* Build once from a finished index document. No document references survive.
 * An error leaves the catalogue empty. */
const char *mw_catalog_build(mw_catalog *catalog, mw_document *doc, double deadline);
size_t mw_catalog_size(const mw_catalog *catalog);
/* Empty query browses the catalogue. Empty section selects all sections.
 * Returns the count written. The strings can be borrowed until free. */
size_t mw_catalog_search(const mw_catalog *catalog, const char *query, const char *section, mw_match *out, size_t capacity);
/* Rank local command manuals (sections 1, 8 and 6) for a task or name.
 * The same borrowing rules apply. Empty input browses those sections. */
size_t mw_catalog_tools(const mw_catalog *catalog, const char *query, mw_match *out, size_t capacity);
/* Fixed command text for a recognized single task, or NULL. No query
 * bytes are copied into the suggestion. */
const char *mw_task_command(const char *query);

#endif

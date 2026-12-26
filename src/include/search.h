#ifndef MANWISE_SEARCH_H
#define MANWISE_SEARCH_H

#include "manwise.h"

/* Finds and ranks the manuals an index lists for a query; see search.c. */
#define MW_SEARCH_WORDS 4U    /* Query words that are looked up; later words are ignored. */
#define MW_SEARCH_QUERY 128U  /* Bytes of query words kept: what the tool's query argument allows. */
#define MW_SEARCH_LIMIT 50U   /* Most results in one reply. */
/* Distinct manuals kept while ranking, best first. Ten replies of the largest
 * size is further than a reader pages, and a search then holds 203 KiB:
 * 3.2 MiB if every one of the MW_CALLS calls in flight is a search. */
#define MW_SEARCH_KEEP 512U
/* Bytes of one index line that are read, and the most names taken from it.
 * The longest list seen in a real index gives OpenSSL's ASN.1 functions 441
 * names in 12.2 KiB (macOS, with Homebrew's manuals); both limits are more
 * than twice that. A longer line is read as far as the limit. */
#define MW_SEARCH_LINE 32768U
#define MW_SEARCH_NAMES 1024U
#define MW_SEARCH_TEXT 240U   /* Description bytes kept; a longer one ends in "...". */

typedef struct mw_search mw_search;

mw_search *mw_search_create(const char *query, const char *section);
void mw_search_free(mw_search *search);
size_t mw_search_words(const mw_search *search);
const char *mw_search_word(const mw_search *search, size_t index);
/* One line of index output, such as "cp(1), copy(1) - copy files". */
void mw_search_line(mw_search *search, const char *line, size_t length);
/* Every line of a finished index lookup. Returns NULL, or an error code. */
const char *mw_search_document(mw_search *search, mw_document *results, double deadline);
/* Visit validated names before ranking. Strings live for one callback. Return
 * an error code to stop or NULL to continue. */
typedef const char *(*mw_index_visit)(void *context, const char *topic, const char *section, const char *text);
const char *mw_index_read(mw_document *results, double deadline, mw_index_visit visit, void *context);
unsigned char mw_section_order(const char *section);
/* The files the viewer resolved a topic to, one path per line. */
void mw_search_installed(mw_search *search, const char *topic, const char *sources);
cJSON *mw_search_result(const mw_search *search, size_t start, size_t limit);

#endif

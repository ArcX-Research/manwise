#ifndef MANWISE_SEARCH_H
#define MANWISE_SEARCH_H

#include "manwise.h"

/* Finds and ranks the manuals an index lists for a query; see search.c. */
#define MW_SEARCH_WORDS 4U    /* Query words that are looked up; later words are ignored. */
#define MW_SEARCH_QUERY 128U  /* Bytes of query words kept: what the tool's query argument allows. */
#define MW_SEARCH_LIMIT 50U   /* Most results in one reply. */
/* Distinct manuals kept while ranking, best first. Ten replies of the largest
 * size is further than a reader pages, and a search then holds about 210 KiB:
 * 3.3 MiB if every one of the MW_CALLS calls in flight is a search. */
#define MW_SEARCH_KEEP 512U
#define MW_SEARCH_LINE 16384U /* Longest index line parsed. The longest seen in a real index has about 1300 bytes. */
#define MW_SEARCH_NAMES 512U  /* Most names taken from one line. The longest real line has about 100. */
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
/* The files the viewer resolved a topic to, one path per line. */
void mw_search_installed(mw_search *search, const char *topic, const char *sources);
cJSON *mw_search_result(const mw_search *search, size_t start, size_t limit);

#endif

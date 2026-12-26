#include "picker.h"
#include <stdint.h>
#include <string.h>

enum { BYTES = 256, WORDS = 32, STRIDE = WORDS + 1, BUCKETS = STRIDE * STRIDE };

static int fold(char *dest, const char *text) {
    if (!text) return 0;
    for (int i = 0; i <= BYTES; i++) {
        char c = text[i];
        dest[i] = c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
        if (!c) return 1;
    }
    return 0;
}

static int alphanumeric(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

/* An exact field costs nothing. Any single interior match costs more
 * than all possible word prefixes, regardless of the order of tokens. */
static int cost(const char *field, const char *word) {
    const char *at = strstr(field, word);
    if (!at) return BUCKETS;
    if (at == field) return strcmp(field, word) ? 1 : 0;
    do {
        if (!alphanumeric(at[-1])) return 1;
        at = strstr(at + 1, word);
    } while (at);
    return STRIDE;
}

static int score(const mw_option *option, const char *const *words, int n) {
    char provider[BYTES + 1], id[BYTES + 1], label[BYTES + 1];
    if (!fold(provider, option->provider)) return BUCKETS;
    if (n == 1 && !strcmp(provider, words[0])) return 0;
    if (!fold(id, option->id) || !fold(label, option->label)) return BUCKETS;
    int total = 0;
    for (int i = 0; i < n; i++) {
        int best = cost(provider, words[i]);
        if (best) {
            int other = cost(id, words[i]);
            if (other < best) best = other;
        }
        if (best) {
            int other = cost(label, words[i]);
            if (other < best) best = other;
        }
        if (best == BUCKETS) return BUCKETS;
        total += best;
    }
    return total;
}

int mw_filter_agents(const mw_option *options, int count, const char *query, int *indices) {
    if (!options || !indices || count <= 0 || count > MW_PICKER_ROWS) return 0;
    char text[BYTES + 1];
    if (!fold(text, query)) return 0;
    const char *words[WORDS];
    int n = 0;
    char *p = text + strspn(text, " \t");
    if (*p == '@') p++;
    for (;;) {
        p += strspn(p, " \t");
        if (!*p) break;
        if (n == WORDS) return 0;
        words[n++] = p;
        p += strcspn(p, " \t");
        if (*p) *p++ = 0;
    }
    if (!n) {
        for (int i = 0; i < count; i++) indices[i] = i;
        return count;
    }
    /* Stable counting sort, including broad queries matching every row.
     * Each option is scored once, with no allocation or pairwise sorting. */
    uint16_t scores[MW_PICKER_ROWS];
    int next[BUCKETS] = {0};
    for (int i = 0; i < count; i++) {
        scores[i] = (uint16_t)score(&options[i], words, n);
        if (scores[i] < BUCKETS) next[scores[i]]++;
    }
    int matches = 0;
    for (int i = 0; i < BUCKETS; i++) {
        int size = next[i];
        next[i] = matches;
        matches += size;
    }
    for (int i = 0; i < count; i++)
        if (scores[i] < BUCKETS) indices[next[scores[i]]++] = i;
    return matches;
}

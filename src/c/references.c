#include "manwise.h"
#include "references.h"
#include <limits.h>
#include <string.h>

/* Headers and footers often print the current topic in capitals. Other
 * topics retain their exact spelling, including case, for the resolver. */
static int same_topic(const char *a, const char *b) {
    while (*a && *b) {
        int x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return 0;
    }
    return *a == *b;
}
static int add(mw_references *list, const mw_reference *item) {
    for (int i = 0; i < list->count; i++) {
        const mw_reference *old = &list->entries[i];
        if (!strcmp(old->topic, item->topic) && !strcmp(old->section, item->section)) return 1;
    }
    if (list->count == MW_REFERENCE_LIMIT) { list->truncated = 1; return 0; }
    list->entries[list->count++] = *item;
    return 1;
}

/* Collect the whole token before '(', including any path or option prefix.
 * The same validators as a manual request then reject those prefixes. */
static int parse(const char *text, size_t length, size_t open, mw_reference *item) {
    size_t first = open, close = open + 1;
    while (close < length && text[close] != ')') {
        if (close - open >= sizeof(item->section)) return 0;
        close++;
    }
    if (close == length || close == open + 1) return 0;
    size_t after = close + 1;
    if (after < length && !strchr(" \t\r\n,;:!?)]}>\"'`.", text[after])) return 0;
    if (after + 1 < length && text[after] == '.' && !strchr(" \t\r\n.)]}\"'`", text[after + 1])) return 0;
    if (first && text[first - 1] == '[') first--; /* [(1) is the alias of test(1). */
    while (first && !strchr(" \t\r\n,;([{<\"'`", text[first - 1])) {
        first--;
        if (open - first >= sizeof(item->topic)) return 0;
    }
    if (open == first) return 0;
    /* A bracket can surround a reference but must not hide a path prefix. */
    size_t before = first;
    while (before && strchr("([{<\"'`", text[before - 1])) before--;
    if (before && !strchr(" \t\r\n,;", text[before - 1])) return 0;
    memcpy(item->topic, text + first, open - first);
    memcpy(item->section, text + open + 1, close - open - 1);
    return mw_topic(item->topic) && mw_section(item->section);
}

void mw_references_add(mw_references *list, const char *text, int first_line,
                       const char *self_topic, const char *self_section) {
    if (!list || !text || first_line < 1 || list->count < 0 || list->count > MW_REFERENCE_LIMIT) return;
    size_t length = strnlen(text, MW_EXCERPT + 1);
    if (length > MW_EXCERPT) {
        /* Never pass a clipped token to the parser. */
        length = MW_EXCERPT;
        while (length && !strchr(" \t\r\n", text[length - 1])) length--;
        list->truncated = 1;
    }
    int line = first_line;
    for (size_t i = 0; i < length; i++) {
        if (text[i] == '\n') {
            if (line == INT_MAX) { if (i + 1 < length) list->truncated = 1; return; }
            line++;
        } else if (text[i] == '(') {
            mw_reference item = {.line = line};
            if (!parse(text, length, i, &item)) continue;
            if (self_topic && same_topic(item.topic, self_topic) &&
                (!self_section || !*self_section || !strcmp(item.section, self_section))) continue;
            if (!add(list, &item)) return;
        }
    }
}

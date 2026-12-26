/* libFuzzer target: the strict JSON parser, mw_parse and mw_utf8 in json.c.
 *
 * A second reader, written here from RFC 8259 and Manwise's limits, decides
 * what the parser must accept. mw_parse has to agree with it both ways. A tree
 * it returns has to hold exactly what the text said, with every number's
 * spelling on the right node, and has to survive printing and parsing again. */
#include "manwise.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Always on: defining NDEBUG must not turn the checks off. */
#define CHECK(condition) \
    do { \
        if (!(condition)) { fprintf(stderr, "%s:%d: invariant failed: %s\n", __FILE__, __LINE__, #condition); abort(); } \
    } while (0)

#define MAX_DEPTH 32U        /* Arrays and objects open at once. */
#define MAX_NODES 2048U      /* Values in one text. */
#define MAX_NUMBER_BYTES 64U /* One number's spelling. */
#define MAX_ID 9007199254740991LL

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct { unsigned char *data; size_t size, capacity; } bytes;
static void put(bytes *b, const void *data, size_t n) {
    if (n > b->capacity - b->size) {
        size_t capacity = b->capacity ? b->capacity : 256;
        while (n > capacity - b->size) capacity *= 2;
        b->data = realloc(b->data, capacity); CHECK(b->data);
        b->capacity = capacity;
    }
    if (n) memcpy(b->data + b->size, data, n);
    b->size += n;
}
static void put_byte(bytes *b, int c) { unsigned char byte = (unsigned char)c; put(b, &byte, 1); }

/* The length of the well-formed UTF-8 sequence at s, or 0: Unicode Table 3-7. */
static int tail(unsigned char c) { return c >= 0x80 && c <= 0xbf; }
static size_t sequence(const unsigned char *s, size_t n) {
    unsigned char lead = s[0];
    if (lead < 0x80) return 1;
    if (lead < 0xc2 || lead > 0xf4) return 0;
    if (lead <= 0xdf) return n >= 2 && tail(s[1]) ? 2 : 0;
    if (lead <= 0xef) {
        if (n < 3 || !tail(s[2])) return 0;
        if (lead == 0xe0) return s[1] >= 0xa0 && s[1] <= 0xbf ? 3 : 0;
        if (lead == 0xed) return s[1] >= 0x80 && s[1] <= 0x9f ? 3 : 0;
        return tail(s[1]) ? 3 : 0;
    }
    if (n < 4 || !tail(s[2]) || !tail(s[3])) return 0;
    if (lead == 0xf0) return s[1] >= 0x90 && s[1] <= 0xbf ? 4 : 0;
    if (lead == 0xf4) return s[1] >= 0x80 && s[1] <= 0x8f ? 4 : 0;
    return tail(s[1]) ? 4 : 0;
}
static int well_formed(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        size_t k = sequence(s + i, n - i);
        if (!k) return 0;
        i += k;
    }
    return 1;
}

/* The second reader. It writes what it reads as a flat list of events: one
 * letter per value, with keys, strings and number spellings spelled out and
 * ended by a zero byte. No decoded string can hold a zero byte, because
 * \u0000 is refused. */
typedef struct { const unsigned char *s; size_t n, i, nodes; bytes events; } reader;
static int value(reader *r, unsigned depth);

static void blank(reader *r) {
    while (r->i < r->n && (r->s[r->i] == ' ' || r->s[r->i] == '\t' || r->s[r->i] == '\n' || r->s[r->i] == '\r')) r->i++;
}
static int hex4(reader *r, unsigned long *unit) {
    unsigned long v = 0;
    if (r->n - r->i < 4) return 0;
    for (int k = 0; k < 4; k++) {
        unsigned char c = r->s[r->i++];
        if (c >= '0' && c <= '9') v = v * 16 + (unsigned long)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16 + (unsigned long)(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') v = v * 16 + (unsigned long)(c - 'A') + 10;
        else return 0;
    }
    *unit = v; return 1;
}
static void encode(bytes *b, unsigned long c) {
    if (c < 0x80) put_byte(b, (int)c);
    else if (c < 0x800) { put_byte(b, (int)(0xc0 | c >> 6)); put_byte(b, (int)(0x80 | (c & 0x3f))); }
    else if (c < 0x10000) { put_byte(b, (int)(0xe0 | c >> 12)); put_byte(b, (int)(0x80 | (c >> 6 & 0x3f))); put_byte(b, (int)(0x80 | (c & 0x3f))); }
    else {
        put_byte(b, (int)(0xf0 | c >> 18)); put_byte(b, (int)(0x80 | (c >> 12 & 0x3f)));
        put_byte(b, (int)(0x80 | (c >> 6 & 0x3f))); put_byte(b, (int)(0x80 | (c & 0x3f)));
    }
}
/* The rest of a string whose opening quote was read; its decoded bytes go to out. */
static int string(reader *r, bytes *out) {
    while (r->i < r->n) {
        unsigned char c = r->s[r->i++];
        unsigned long unit, low;
        if (c == '"') return 1;
        if (c < 0x20) return 0;
        if (c != '\\') { put_byte(out, c); continue; }
        if (r->i == r->n) return 0;
        c = r->s[r->i++];
        if (c == '"' || c == '\\' || c == '/') put_byte(out, c);
        else if (c == 'b') put_byte(out, '\b');
        else if (c == 'f') put_byte(out, '\f');
        else if (c == 'n') put_byte(out, '\n');
        else if (c == 'r') put_byte(out, '\r');
        else if (c == 't') put_byte(out, '\t');
        else if (c != 'u' || !hex4(r, &unit) || !unit || (unit >= 0xdc00 && unit <= 0xdfff)) return 0;
        else if (unit < 0xd800 || unit > 0xdbff) encode(out, unit);
        else {
            /* The first half of a pair: the second must follow at once. */
            if (r->n - r->i < 2 || r->s[r->i] != '\\' || r->s[r->i + 1] != 'u') return 0;
            r->i += 2;
            if (!hex4(r, &low) || low < 0xdc00 || low > 0xdfff) return 0;
            encode(out, 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00));
        }
    }
    return 0;
}
static int digits(reader *r) {
    size_t from = r->i;
    while (r->i < r->n && r->s[r->i] >= '0' && r->s[r->i] <= '9') r->i++;
    return r->i > from;
}
/* The length of the number at s, or 0 when s does not start with one. */
static size_t number_length(const unsigned char *s, size_t n) {
    reader r = {.s = s, .n = n};
    if (r.i < n && s[r.i] == '-') r.i++;
    if (r.i == n) return 0;
    if (s[r.i] == '0') r.i++;
    else if (!digits(&r)) return 0;
    if (r.i < n && s[r.i] == '.') { r.i++; if (!digits(&r)) return 0; }
    if (r.i < n && (s[r.i] == 'e' || s[r.i] == 'E')) {
        r.i++;
        if (r.i < n && (s[r.i] == '+' || s[r.i] == '-')) r.i++;
        if (!digits(&r)) return 0;
    }
    return r.i;
}
static int number(reader *r) {
    char spelling[MAX_NUMBER_BYTES + 1];
    size_t size = number_length(r->s + r->i, r->n - r->i);
    if (!size || size > MAX_NUMBER_BYTES) return 0;
    memcpy(spelling, r->s + r->i, size); spelling[size] = '\0';
    if (!isfinite(strtod(spelling, NULL))) return 0;
    r->i += size;
    put_byte(&r->events, '#'); put(&r->events, spelling, size + 1);
    return 1;
}
static int literal(reader *r, const char *word, int event) {
    size_t n = strlen(word);
    if (r->n - r->i < n || memcmp(r->s + r->i, word, n)) return 0;
    r->i += n; put_byte(&r->events, event); return 1;
}
static int array(reader *r, unsigned depth) {
    put_byte(&r->events, '[');
    blank(r);
    if (r->i < r->n && r->s[r->i] == ']') { r->i++; put_byte(&r->events, ']'); return 1; }
    for (;;) {
        blank(r);
        if (!value(r, depth)) return 0;
        blank(r);
        if (r->i == r->n) return 0;
        if (r->s[r->i] == ']') { r->i++; put_byte(&r->events, ']'); return 1; }
        if (r->s[r->i++] != ',') return 0;
    }
}
static int members(reader *r, unsigned depth, bytes *keys) {
    for (;;) {
        bytes key = {0};
        blank(r);
        if (r->i == r->n || r->s[r->i++] != '"') return 0;
        int ok = string(r, &key);
        put_byte(&key, 0);
        /* keys holds the names this object has used so far, each ended by a zero byte. */
        for (size_t at = 0; ok && at < keys->size; at += strlen((char *)keys->data + at) + 1)
            if (!strcmp((char *)keys->data + at, (char *)key.data)) ok = 0;
        if (ok) { put(keys, key.data, key.size); put_byte(&r->events, 'k'); put(&r->events, key.data, key.size); }
        free(key.data);
        if (!ok) return 0;
        blank(r);
        if (r->i == r->n || r->s[r->i++] != ':') return 0;
        blank(r);
        if (!value(r, depth)) return 0;
        blank(r);
        if (r->i == r->n) return 0;
        if (r->s[r->i] == '}') { r->i++; return 1; }
        if (r->s[r->i++] != ',') return 0;
    }
}
static int object(reader *r, unsigned depth) {
    bytes keys = {0};
    int ok = 1;
    put_byte(&r->events, '{');
    blank(r);
    if (r->i < r->n && r->s[r->i] == '}') r->i++;
    else ok = members(r, depth, &keys);
    free(keys.data);
    put_byte(&r->events, '}');
    return ok;
}
static int value(reader *r, unsigned depth) {
    if (++r->nodes > MAX_NODES || r->i == r->n) return 0;
    unsigned char c = r->s[r->i];
    if (c == '"') {
        bytes text = {0};
        r->i++;
        int ok = string(r, &text);
        put_byte(&r->events, 's'); put(&r->events, text.data, text.size); put_byte(&r->events, 0);
        free(text.data);
        return ok;
    }
    if (c == '[' || c == '{') {
        if (depth == MAX_DEPTH) return 0;
        r->i++;
        return c == '[' ? array(r, depth + 1) : object(r, depth + 1);
    }
    if (c == '-' || (c >= '0' && c <= '9')) return number(r);
    return literal(r, "true", 't') || literal(r, "false", 'f') || literal(r, "null", 'n');
}
/* Whether s is one JSON text that Manwise takes; events then says what it holds. */
static int strict(const unsigned char *s, size_t n, bytes *events) {
    reader r = {.s = s, .n = n};
    int ok = n >= 1 && n <= MW_INPUT && well_formed(s, n);
    if (ok) {
        blank(&r);
        ok = value(&r, 0);
        blank(&r);
        ok = ok && r.i == n;
    }
    *events = r.events;
    return ok;
}

/* The value of a decimal integer, when the spelling is one and long long holds it. */
static int integer(const char *s, long long *out) {
    int negative = *s == '-';
    unsigned long long limit = negative ? (unsigned long long)LLONG_MAX + 1 : (unsigned long long)LLONG_MAX, v = 0;
    if (negative) s++;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        unsigned long long digit = (unsigned long long)(*s - '0');
        if (v > (limit - digit) / 10) return 0;
        v = v * 10 + digit;
    }
    *out = !negative ? (long long)v : v == limit ? LLONG_MIN : -(long long)v;
    return 1;
}
/* Checks one node of a tree mw_parse returned and lists it as the reader would. */
static void tree(const cJSON *v, bytes *events, unsigned depth, size_t *nodes) {
    int type = v->type & 0xff, id = 0;
    long long whole = 0, taken = 0;
    CHECK(++*nodes <= MAX_NODES);
    if (type == cJSON_NULL || type == cJSON_True || type == cJSON_False) {
        CHECK(!v->child && !v->valuestring);
        put_byte(events, type == cJSON_NULL ? 'n' : type == cJSON_True ? 't' : 'f');
    } else if (type == cJSON_Number) {
        CHECK(v->valuestring && !v->child);
        size_t n = strlen(v->valuestring);
        double d = strtod(v->valuestring, NULL);
        CHECK(n && n <= MAX_NUMBER_BYTES && number_length((const unsigned char *)v->valuestring, n) == n);
        CHECK(isfinite(v->valuedouble) && v->valuedouble == d);
        CHECK(v->valueint == (d >= INT_MAX ? INT_MAX : d <= (double)INT_MIN ? INT_MIN : (int)d));
        /* mw_integer reads the spelling, so it is exact where the double is not. */
        int exact = integer(v->valuestring, &whole);
        CHECK(mw_integer(v, LLONG_MIN, LLONG_MAX, &taken) == exact && (!exact || taken == whole));
        CHECK(mw_integer(v, -5, 5, &taken) == (exact && whole >= -5 && whole <= 5));
        id = exact && whole >= -MAX_ID && whole <= MAX_ID;
        put_byte(events, '#'); put(events, v->valuestring, n + 1);
    } else if (type == cJSON_String) {
        CHECK(v->valuestring && !v->child);
        size_t n = strlen(v->valuestring);
        CHECK(well_formed((const unsigned char *)v->valuestring, n) && mw_string(v) == v->valuestring);
        id = n <= 256;
        put_byte(events, 's'); put(events, v->valuestring, n + 1);
    } else {
        CHECK((type == cJSON_Array || type == cJSON_Object) && !v->valuestring && depth < MAX_DEPTH);
        put_byte(events, type == cJSON_Array ? '[' : '{');
        for (const cJSON *c = v->child; c; c = c->next) {
            CHECK(c->next ? c->next->prev == c : v->child->prev == c);
            if (type == cJSON_Array) CHECK(!c->string);
            else {
                CHECK(c->string && well_formed((const unsigned char *)c->string, strlen(c->string)));
                CHECK(mw_get(v, c->string) == c); /* No earlier member has this name. */
                put_byte(events, 'k'); put(events, c->string, strlen(c->string) + 1);
            }
            tree(c, events, depth + 1, nodes);
        }
        put_byte(events, type == cJSON_Array ? ']' : '}');
    }
    if (type != cJSON_String) CHECK(!mw_string(v));
    CHECK(mw_valid_id(v) == id && mw_same_id(v, v) == id);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    bytes expected = {0}, found = {0};
    size_t nodes = 0;
    for (size_t skip = 0; skip <= size && skip < 4; skip++)
        CHECK(mw_utf8((const char *)data + skip, size - skip) == well_formed(data + skip, size - skip));

    int valid = strict(data, size, &expected);
    cJSON *root = mw_parse((const char *)data, size);
    if (root) CHECK(valid);   /* Otherwise it took a text that is not strict JSON. */
    else CHECK(!valid);       /* Otherwise it refused strict JSON within its limits. */
    if (root) {
        CHECK(!root->string && !root->next && !root->prev);
        tree(root, &found, 0, &nodes);
        CHECK(found.size == expected.size && !memcmp(found.data, expected.data, found.size));

        /* What was read can be written and read again as the same value. */
        char *printed = cJSON_PrintUnformatted(root);
        CHECK(printed);
        if (strlen(printed) <= MW_INPUT) {
            cJSON *again = mw_parse(printed, strlen(printed));
            CHECK(again && cJSON_Compare(root, again, 1));
            cJSON_Delete(again);
        }
        free(printed);
        cJSON_Delete(root);
    }
    free(expected.data); free(found.data);
    return 0;
}

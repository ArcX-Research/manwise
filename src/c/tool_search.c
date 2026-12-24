#include "manwise.h"
#include <stdio.h>
#include <string.h>

static void schema(cJSON *props, cJSON *required) {
    mw_schema_section(props);
    mw_schema_string(props, "query", "Literal search text, starting with a letter or digit.", 128, "^[A-Za-z0-9][A-Za-z0-9 _+.\\-]*$");
    mw_push(required, cJSON_CreateString("query"));
    mw_schema_integer(props, "start_line", "First result line to return (one-based).", 1, (double)MW_MAX_LINE, 1);
    mw_schema_integer(props, "limit", "Maximum lines to return.", 1, 200, 80);
}
static int letter_or_digit(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
static void begin(mw_server *s, mw_call *c, const cJSON *args) {
    static const char *const allowed[] = {"query", "section", "start_line", "limit", NULL};
    mw_request *r = &c->request;
    if (!mw_arguments(s, c, args, allowed)) return;
    const char *query = mw_string(mw_get(args, "query"));
    int valid = query && letter_or_digit((unsigned char)*query) && strlen(query) <= 128;
    for (const char *p = query; valid && *p; p++) if (!letter_or_digit((unsigned char)*p) && !strchr(" _+.-", *p)) valid = 0;
    if (!valid) {
        mw_call_error(s, c, "invalid_arguments", "query must be 1 to 128 letters, digits, spaces or _ + . - and start with a letter or digit. It is matched as written, not as a pattern.");
        return;
    }
    snprintf(r->query, sizeof(r->query), "%s", query);
    if (!mw_arg_section(s, c, args, r->section) ||
        !mw_arg_size(s, c, args, "start_line", 1, 1, MW_MAX_LINE, &r->start) ||
        !mw_arg_size(s, c, args, "limit", 80, 1, 200, &r->count)) return;
    mw_want_search(c, r->query, r->section);
}
static void step(mw_server *s, mw_call *c, const mw_supply *supply) {
    const mw_request *r = &c->request;
    cJSON *data;
    if (supply->code && strcmp(supply->code, "no_matches")) { mw_call_error(s, c, supply->code, supply->message); return; }
    if (supply->code) {
        data = mw_excerpt("", r->start, r->count);
        mw_str(data, "status", "no_matches"); mw_str(data, "note", supply->message);
    } else {
        data = mw_document_excerpt(supply->results, r->start, r->count);
        if (!data) { mw_call_error(s, c, "storage_error", "Cannot read the temporary search results."); return; }
        mw_str(data, "status", mw_document_lines(supply->results) ? "ok" : "no_matches");
    }
    mw_describe(data, r, NULL, 0);
    mw_call_result(s, c, data);
}
const mw_tool mw_search_tool = {
    "search_manuals", "Search manuals",
    "Search installed manual names and descriptions using a literal keyword or phrase. Uses the local man -k index; missing or stale indexes may omit pages. Returns bounded, paginated text with formatted line numbers.",
    schema, begin, step, NULL
};

#include "manwise.h"
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

/* The tool registry, and the schema and argument helpers tools share. */
static const mw_tool *const registry[] = {&mw_search_tool, &mw_read_tool, &mw_find_tool, &mw_outline_tool, &mw_lookup_tool, &mw_check_tool};
#define TOOLS (sizeof(registry) / sizeof(registry[0]))

const mw_tool *mw_tool_named(const char *name) {
    for (size_t i = 0; i < TOOLS; i++) if (!strcmp(registry[i]->name, name)) return registry[i];
    return NULL;
}
static cJSON *property(const char *type, const char *description) {
    cJSON *p = cJSON_CreateObject(); mw_str(p, "type", type); mw_str(p, "description", description); return p;
}
void mw_schema_string(cJSON *props, const char *key, const char *description, int max, const char *pattern) {
    cJSON *p = property("string", description);
    mw_num(p, "minLength", 1); mw_num(p, "maxLength", max);
    if (pattern) mw_str(p, "pattern", pattern);
    mw_add(props, key, p);
}
void mw_schema_integer(cJSON *props, const char *key, const char *description, double min, double max, double fallback) {
    cJSON *p = property("integer", description);
    mw_num(p, "minimum", min); mw_num(p, "maximum", max); mw_num(p, "default", fallback); mw_add(props, key, p);
}
void mw_schema_boolean(cJSON *props, const char *key, const char *description) {
    mw_add(props, key, property("boolean", description));
}
void mw_schema_topic(cJSON *props, cJSON *required) {
    mw_schema_string(props, "topic", "Manual name, including underscore-prefixed APIs, namespaced topics or the [ command; not a command line or file path.", 128, "^([A-Za-z0-9_][A-Za-z0-9_.+:-]*|\\[)$");
    mw_push(required, cJSON_CreateString("topic"));
}
void mw_schema_section(cJSON *props) {
    mw_schema_string(props, "section", "Optional manual section, e.g. 1, 3, 3ssl or n.", 16, "^([0-9nl][A-Za-z0-9]*|[po]|tcl)$");
}
/* The required fields in a row describe what survives output truncation.
 * Leave additional properties open to future evidence fields. */
static cJSON *rows(cJSON *items) {
    cJSON *array = cJSON_CreateObject();
    mw_str(array, "type", "array");
    mw_add(array, "items", items);
    return array;
}
static cJSON *string_list(void) { return rows(cJSON_Parse("{\"type\":\"string\"}")); }
static cJSON *row_schema(const char *required, cJSON *props) {
    cJSON *row = cJSON_CreateObject();
    mw_str(row, "type", "object");
    mw_add(row, "required", cJSON_Parse(required));
    mw_add(row, "properties", props);
    return rows(row);
}
static void source_fields(cJSON *props) {
    mw_add(props, "topic", property("string", "Requested manual."));
    mw_add(props, "section", property("string", "Resolved manual section, when known."));
    mw_add(props, "source", property("string", "Path reported by the viewer."));
    mw_add(props, "source_sha256", cJSON_Parse("{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{64}$\"}"));
    mw_add(props, "source_modified", property("integer", "Primary file modification time in Unix seconds."));
    mw_add(props, "source_trust", cJSON_Parse("{\"enum\":[\"system\",\"user\",\"shared\"]}"));
    mw_add(props, "text_sha256", cJSON_Parse("{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{64}$\"}"));
}
static cJSON *command_rows(void) {
    cJSON *row = cJSON_CreateObject(), *parent = cJSON_CreateObject();
    source_fields(row);
    source_fields(parent);
    /* A command without a manual still returns its program and a reason. */
    mw_add(row, "status", cJSON_Parse("{\"enum\":[\"checked\",\"no_manual\",\"not_analysed\"]}"));
    mw_add(row, "program", property("string", "Program word after splitting the proposed command."));
    mw_add(row, "text", property("string", "Original command fragment, when retained."));
    mw_add(row, "reason", property("string", "Why the command could not be checked."));
    mw_add(row, "notes", string_list());
    mw_add(row, "options_after_operand", string_list());
    mw_add(row, "parent_manuals", row_schema("[\"topic\",\"source_sha256\",\"source_trust\"]", parent));
    cJSON *option = cJSON_Parse("{"
        "\"option\":{\"type\":\"string\"},\"word\":{\"type\":\"string\"},"
        "\"status\":{\"enum\":[\"documented\",\"listed\",\"mentioned\",\"abbreviation\",\"not_found\",\"not_checked\"]},"
        "\"argument\":{\"enum\":[\"none\",\"required\",\"optional\"]},"
        "\"topic\":{\"type\":\"string\"},\"section\":{\"type\":\"string\"},"
        "\"term\":{\"type\":\"string\"},\"line\":{\"type\":\"integer\"},"
        "\"reason\":{\"type\":\"string\"},\"candidate\":{\"type\":\"string\"},"
        "\"examples_only\":{\"type\":\"boolean\"},\"value_not_checked\":{\"type\":\"boolean\"}}");
    mw_add(option, "closest", string_list());
    mw_add(row, "options", row_schema("[\"option\",\"status\"]", option));
    return row_schema("[\"program\",\"status\",\"options\",\"notes\",\"options_after_operand\"]", row);
}
static cJSON *lookup_rows(void) {
    cJSON *result = cJSON_CreateObject();
    mw_add(result, "option", property("string", "Option resolved from the original word."));
    mw_add(result, "found", cJSON_Parse("{\"enum\":[\"defined\",\"listed\",\"mentioned\",\"absent\"]}"));
    mw_add(result, "suggestions", string_list());
    mw_add(result, "definitions", row_schema("[\"line\",\"end_line\"]", cJSON_Parse("{"
        "\"line\":{\"type\":\"integer\"},\"end_line\":{\"type\":\"integer\"},"
        "\"text\":{\"type\":\"string\"},\"term\":{\"type\":\"string\"},"
        "\"argument\":{\"enum\":[\"unstated\",\"none\",\"required\",\"optional\"]}}")));
    /* Cluster parts carry the same evidence as an individual option. */
    mw_add(result, "parts", row_schema("[\"option\",\"found\"]", cJSON_Duplicate(result, 1)));
    mw_add(result, "name", property("string", "Word requested by the caller."));
    mw_add(result, "kind", cJSON_Parse("{\"enum\":[\"option\",\"cluster\",\"end_of_options\",\"word\"]}"));
    return row_schema("[\"name\",\"found\",\"kind\"]", result);
}
/* MCP expects an object schema even when the result has more than one shape.
 * Keep common page metadata discoverable, and require each tool's payload
 * only for successes. Error results never need a page. */
static cJSON *output_schema(const mw_tool *tool) {
    cJSON *schema = cJSON_CreateObject(), *shapes = cJSON_CreateArray();
    cJSON *ok = cJSON_CreateObject(), *props = cJSON_CreateObject(), *required = cJSON_CreateArray();
    mw_str(schema, "type", "object");
    mw_add(schema, "oneOf", shapes);
    mw_push(shapes, cJSON_Parse("{\"required\":[\"status\",\"code\",\"message\"],\"properties\":{"
                              "\"status\":{\"const\":\"error\"},\"code\":{\"type\":\"string\"},\"message\":{\"type\":\"string\"}}}"));
    mw_push(shapes, ok);
    mw_add(ok, "properties", props); mw_add(ok, "required", required);
    mw_add(props, "status", cJSON_Parse("{\"const\":\"ok\"}"));
    mw_push(required, cJSON_CreateString("status"));
    mw_add(props, "os", property("string", "Server operating system."));
    mw_add(props, "os_release", property("string", "Server kernel release."));
    if (tool != &mw_search_tool && tool != &mw_check_tool) {
        source_fields(props);
        mw_add(props, "source_real", property("string", "Resolved primary path, if different."));
        mw_add(props, "source_includes", row_schema("[\"source\",\"sha256\"]", cJSON_Parse(
            "{\"source\":{\"type\":\"string\"},\"sha256\":{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{64}$\"}}")));
        mw_push(required, cJSON_CreateString("source_sha256"));
        mw_push(required, cJSON_CreateString("source_modified"));
        mw_push(required, cJSON_CreateString("text_sha256"));
        mw_push(required, cJSON_CreateString("cache_hit"));
        mw_add(props, "footer", property("string", "Last short nonblank line, which may contain version information."));
        mw_add(props, "cache_hit", property("boolean", "Whether an existing formatted page was used."));
        mw_add(props, "next_start_line", cJSON_Parse("{\"type\":[\"integer\",\"null\"]}"));
        mw_push(required, cJSON_CreateString("topic"));
        mw_push(required, cJSON_CreateString("source"));
        mw_push(required, cJSON_CreateString("source_trust"));
    }
    const char *key;
    cJSON *payload;
    if (tool == &mw_read_tool) {
        key = "text"; payload = property("string", "Requested excerpt.");
        mw_add(props, "start_line", property("integer", "First line of the excerpt."));
        mw_add(props, "end_line", property("integer", "Last line of the excerpt."));
    } else if (tool == &mw_lookup_tool) {
        mw_add(props, "results", lookup_rows());
        cJSON *term = cJSON_Parse("{\"line\":{\"type\":\"integer\"},\"term\":{\"type\":\"string\"},"
                                  "\"summary\":{\"type\":\"string\"},\"heading\":{\"type\":[\"string\",\"null\"]}}");
        mw_add(term, "names", string_list());
        mw_add(props, "terms", row_schema("[\"term\",\"names\",\"line\",\"summary\"]", term));
        mw_add(ok, "oneOf", cJSON_Parse("[{\"required\":[\"results\"]},{\"required\":[\"terms\"]}]"));
        key = "index_truncated"; payload = property("boolean", "The page exceeded the index limits.");
    } else if (tool == &mw_search_tool) {
        key = "results";
        cJSON *match = cJSON_Parse("{\"topic\":{\"type\":\"string\"},\"section\":{\"type\":\"string\"},"
                                   "\"description\":{\"type\":\"string\"}}");
        mw_add(match, "matched", row_schema("[\"word\",\"in\"]", cJSON_Parse(
            "{\"word\":{\"type\":\"string\"},\"in\":{\"enum\":[\"name\",\"description\"]}}")));
        payload = row_schema("[\"topic\",\"section\",\"matched\"]", match);
        mw_add(props, "index", cJSON_Parse("{\"enum\":[\"ok\",\"empty\",\"unavailable\"]}"));
        mw_add(props, "next_start", cJSON_Parse("{\"type\":[\"integer\",\"null\"]}"));
    } else if (tool == &mw_find_tool) {
        key = "matches";
        payload = row_schema("[\"line\",\"text\",\"start_line\",\"end_line\"]", cJSON_Parse(
            "{\"line\":{\"type\":\"integer\"},\"text\":{\"type\":\"string\"},"
            "\"start_line\":{\"type\":\"integer\"},\"end_line\":{\"type\":\"integer\"}}"));
    } else if (tool == &mw_outline_tool) {
        key = "headings";
        payload = row_schema("[\"title\",\"line\",\"end_line\",\"level\"]", cJSON_Parse(
            "{\"title\":{\"type\":\"string\"},\"line\":{\"type\":\"integer\"},"
            "\"level\":{\"type\":\"integer\"},\"end_line\":{\"type\":\"integer\"}}"));
        mw_add(props, "synopsis", string_list());
    } else {
        key = "commands"; payload = command_rows();
        mw_add(props, "summary", cJSON_Parse("{\"type\":\"object\",\"additionalProperties\":{\"type\":\"integer\",\"minimum\":0},"
            "\"required\":[\"documented\",\"listed\",\"mentioned\",\"abbreviation\",\"not_found\",\"not_checked\"]}"));
        mw_add(props, "not_analysed", row_schema("[\"offset\",\"length\",\"reason\"]", cJSON_Parse(
            "{\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"},\"reason\":{\"type\":\"string\"}}")));
        mw_add(props, "omitted", string_list());
        mw_add(props, "truncated", property("boolean", "The input or reply reached a limit."));
        mw_push(required, cJSON_CreateString("summary"));
        mw_push(required, cJSON_CreateString("not_analysed"));
        mw_push(required, cJSON_CreateString("truncated"));
        mw_push(required, cJSON_CreateString("omitted"));
    }
    mw_push(required, cJSON_CreateString(key)); mw_add(props, key, payload);
    return schema;
}
cJSON *mw_tools(void) {
    cJSON *result = cJSON_CreateObject(), *tools = cJSON_CreateArray(); mw_add(result, "tools", tools);
    for (size_t i = 0; i < TOOLS; i++) {
        cJSON *tool = cJSON_CreateObject(), *schema = cJSON_CreateObject(), *props = cJSON_CreateObject();
        cJSON *required = cJSON_CreateArray(), *hints = cJSON_CreateObject();
        mw_str(tool, "name", registry[i]->name); mw_str(tool, "title", registry[i]->title);
        mw_str(tool, "description", registry[i]->description);
        mw_str(schema, "type", "object"); mw_add(schema, "properties", props);
        mw_add(schema, "required", required); mw_add(schema, "additionalProperties", cJSON_CreateFalse());
        registry[i]->schema(props, required);
        mw_add(tool, "inputSchema", schema);
        mw_add(tool, "outputSchema", output_schema(registry[i]));
        mw_add(hints, "readOnlyHint", cJSON_CreateTrue());
        mw_add(hints, "destructiveHint", cJSON_CreateFalse());
        mw_add(hints, "idempotentHint", cJSON_CreateTrue());
        mw_add(hints, "openWorldHint", cJSON_CreateFalse());
        mw_add(tool, "annotations", hints); mw_push(tools, tool);
    }
    return result;
}

static int invalid(mw_server *s, mw_call *c, const char *subject, const char *problem) {
    char message[256];
    snprintf(message, sizeof(message), "%s %s", subject, problem);
    mw_call_error(s, c, "invalid_arguments", message);
    return 0;
}
int mw_arguments(mw_server *s, mw_call *c, const cJSON *args, const char *const *allowed) {
    if (!args) return 1; /* Required arguments are reported by name. */
    if (!cJSON_IsObject(args)) return invalid(s, c, "arguments", "must be a JSON object.");
    for (const cJSON *v = args->child; v; v = v->next) {
        size_t i = 0;
        while (allowed[i] && strcmp(allowed[i], v->string)) i++;
        if (allowed[i]) continue;
        char name[64] = "Unknown argument \""; size_t n = strlen(name);
        for (const char *p = v->string; *p && n < sizeof(name) - 3; p++)
            name[n++] = (unsigned char)*p < 32 || (unsigned char)*p > 126 || *p == '"' ? '?' : *p;
        name[n++] = '"'; name[n++] = '.'; name[n] = '\0';
        return invalid(s, c, name, "Check the tool schema. Manwise reads manual topics and never runs a proposed command.");
    }
    return 1;
}
int mw_arg_topic(mw_server *s, mw_call *c, const cJSON *args, char topic[129]) {
    const char *value = mw_string(mw_get(args, "topic"));
    if (!mw_topic(value)) return invalid(s, c, "topic", "must be a manual name such as curl, git-commit or printf: letters, digits and _ . + : - only, not a path or command line.");
    snprintf(topic, 129, "%s", value); return 1;
}
int mw_arg_section(mw_server *s, mw_call *c, const cJSON *args, char section[17]) {
    const cJSON *value = mw_get(args, "section");
    *section = '\0';
    if (!value) return 1;
    if (!mw_section(mw_string(value))) return invalid(s, c, "section", "must be a manual section such as 1, 3, 3ssl or n.");
    snprintf(section, 17, "%s", value->valuestring); return 1;
}
int mw_arg_size(mw_server *s, mw_call *c, const cJSON *args, const char *key, size_t fallback, size_t min, size_t max, size_t *out) {
    const cJSON *value = mw_get(args, key);
    long long number;
    *out = fallback;
    if (!value) return 1;
    if (!mw_integer(value, (long long)min, (long long)max, &number)) {
        char message[160];
        snprintf(message, sizeof(message), "%s must be a whole number from %llu to %llu.", key, (unsigned long long)min, (unsigned long long)max);
        mw_call_error(s, c, "invalid_arguments", message);
        return 0;
    }
    *out = (size_t)number; return 1;
}
int mw_arg_flag(mw_server *s, mw_call *c, const cJSON *args, const char *key, int *out) {
    const cJSON *value = mw_get(args, key);
    *out = 0;
    if (!value) return 1;
    if (!cJSON_IsBool(value)) return invalid(s, c, key, "must be true or false.");
    *out = cJSON_IsTrue(value); return 1;
}
/* An optional array of 1 to max strings, each 1 to bytes bytes of text on one
 * line. The strings stay owned by the arguments; *count is 0 when it is absent. */
int mw_arg_strings(mw_server *s, mw_call *c, const cJSON *args, const char *key, size_t max, size_t bytes, const char **out, size_t *count) {
    const cJSON *value = mw_get(args, key);
    char problem[160];
    *count = 0;
    if (!value) return 1;
    snprintf(problem, sizeof(problem), "must be an array of 1 to %llu strings, each 1 to %llu bytes of UTF-8 text without control characters.",
             (unsigned long long)max, (unsigned long long)bytes);
    for (const cJSON *v = cJSON_IsArray(value) ? value->child : NULL; v; v = v->next) {
        const unsigned char *text = (const unsigned char *)mw_string(v);
        size_t n = text ? strlen((const char *)text) : 0;
        int valid = n && n <= bytes && *count < max && mw_utf8((const char *)text, n);
        for (size_t i = 0; valid && i < n; i++)
            if (text[i] < 32 || text[i] == 127 || (text[i] == 0xc2 && text[i + 1] < 0xa0)) valid = 0;
        if (!valid) return invalid(s, c, key, problem);
        out[(*count)++] = (const char *)text;
    }
    return *count ? 1 : invalid(s, c, key, problem);
}

/* Where a result came from, so the reader can judge whether it applies. */
void mw_describe(cJSON *data, const mw_request *r, const mw_page *page, int cached) {
    struct utsname os;
    char section[17] = "";
    if (!uname(&os)) { mw_str(data, "os", os.sysname); mw_str(data, "os_release", os.release); }
    if (*r->topic) mw_str(data, "topic", r->topic);
    if (page && !mw_source_section(page->source.path, strlen(page->source.path), section))
        snprintf(section, sizeof(section), "%s", r->section);
    if (!page) snprintf(section, sizeof(section), "%s", r->section);
    if (*section) mw_str(data, "section", section);
    if (*r->query) mw_str(data, "query", r->query);
    if (!page) return;
    mw_str(data, "source", page->source.path);
    mw_num(data, "source_modified", (double)page->source.modified);
    const char *footer = mw_document_footer(page->document);
    if (*footer) mw_str(data, "footer", footer);
    /* Where links led, when that is another path than the viewer named. */
    if (strcmp(page->source.real, page->source.path)) mw_str(data, "source_real", page->source.real);
    mw_str(data, "source_sha256", page->source.sha256);
    mw_str(data, "source_trust", mw_trust_name(page->source.trust));
    if (page->source.include_count) {
        cJSON *includes = cJSON_CreateArray();
        for (size_t i = 0; i < page->source.include_count; i++) {
            cJSON *one = cJSON_CreateObject();
            mw_str(one, "source", page->source.includes[i].path); mw_str(one, "sha256", page->source.includes[i].sha256);
            mw_push(includes, one);
        }
        mw_add(data, "source_includes", includes);
    }
    /* Other installed sections with the same name, e.g. printf(3) beside printf(1). */
    cJSON *others = cJSON_CreateArray();
    for (const char *p = page->sources ? page->sources : ""; *p && cJSON_GetArraySize(others) < 16;) {
        const char *end = strchr(p, '\n');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        char other[17]; int listed = 0;
        if (mw_source_section(p, length, other) && strcmp(other, section)) {
            for (const cJSON *v = others->child; v; v = v->next) if (!strcmp(v->valuestring, other)) listed = 1;
            if (!listed) mw_push(others, cJSON_CreateString(other));
        }
        if (!end) break;
        p = end + 1;
    }
    /* A lookup limited to one section did not look in the others: null, not an empty list. */
    if (*page->section) { cJSON_Delete(others); others = cJSON_CreateNull(); }
    mw_add(data, "other_sections", others);
    mw_str(data, "text_sha256", mw_document_digest(page->document));
    mw_num(data, "hidden_characters_removed", (double)mw_document_hidden(page->document));
    mw_num(data, "unknown_characters_replaced", (double)mw_document_replaced(page->document));
    mw_add(data, "cache_hit", cJSON_CreateBool(cached));
    mw_num(data, "cache_age_ms", cached ? mw_now() - page->created : 0);
}

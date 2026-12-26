#include "manwise.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Hooks can carry transcripts, command output and credentials. Extract only
 * the proposed line, and return only simple option and manual identifiers. */
static cJSON *payload(void) {
    char input[MW_INPUT + 1];
    size_t used = 0;
    double deadline = mw_now() + 1000;
    while (used < sizeof(input)) {
        struct pollfd fd = {STDIN_FILENO, POLLIN, 0};
        double left = deadline - mw_now();
        if (left <= 0 || poll(&fd, 1, (int)left) <= 0) break;
        ssize_t n = read(STDIN_FILENO, input + used, sizeof(input) - used);
        if (!n) return mw_parse(input, used);
        if (n < 0) { if (errno == EINTR) continue; break; }
        used += (size_t)n;
    }
    return NULL;
}
static int equals(const cJSON *data, const char *key, const char *text) {
    const char *v = mw_string(mw_get(data, key));
    return v && !strcmp(v, text);
}
static int failed(const char *client, const cJSON *data) {
    const cJSON *response = mw_get(data, "tool_response");
    if (!strcmp(client, "gemini")) {
        const char *error = mw_string(mw_get(response, "error"));
        return equals(data, "hook_event_name", "AfterTool") && equals(data, "tool_name", "run_shell_command")
            && error && *error;
    }
    if (!equals(data, "tool_name", "Bash") || cJSON_IsTrue(mw_get(data, "is_interrupt"))) return 0;
    if (!strcmp(client, "claude-code")) return equals(data, "hook_event_name", "PostToolUseFailure");
    /* Codex responses are tool-specific. Do not infer failure from free text. */
    long long code;
    return !strcmp(client, "codex") && equals(data, "hook_event_name", "PostToolUse")
        && (cJSON_IsFalse(mw_get(response, "success")) || mw_integer(mw_get(response, "exit_code"), 1, 255, &code));
}
static int label(const char *text) {
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+._-";
    return text && (*text == '-' || *text == '+') && text[1] && strlen(text) <= 80 && !text[strspn(text, letters)];
}
static void feedback(const cJSON *data, const char *event) {
    mw_buffer note = {.limit = 1400};
    const cJSON *commands = mw_get(data, "commands");
    for (const cJSON *c = commands ? commands->child : NULL; c; c = c->next) {
        const cJSON *options = mw_get(c, "options");
        for (const cJSON *v = options ? options->child : NULL; v; v = v->next) {
            if (!equals(v, "status", "not_found")) continue;
            const char *topic = mw_string(mw_get(v, "topic")), *section = mw_string(mw_get(v, "section"));
            const char *option = mw_string(mw_get(v, "option"));
            if (!mw_topic(topic) || !mw_section(section) || !label(option)) continue;
            char line[320];
            int n = snprintf(line, sizeof(line), "Manwise found no entry for %s in %s(%s).", option, topic, section);
            if (n <= 0 || (size_t)n >= sizeof(line) || !mw_append(&note, line, (size_t)n)) break;
            const cJSON *closest = mw_get(v, "closest");
            for (const cJSON *a = closest ? closest->child : NULL; a; a = a->next) {
                const char *name = mw_string(a);
                if (!label(name)) continue;
                n = snprintf(line, sizeof(line), " Similar spelling: %s.", name);
                if (n > 0 && (size_t)n < sizeof(line)) mw_append(&note, line, (size_t)n);
            }
            mw_append(&note, " ", 1);
        }
    }
    if (note.size) {
        const char suffix[] = "Absence from this host's manual does not prove the program rejects an option.";
        note.limit += sizeof(suffix);
        mw_append(&note, suffix, sizeof(suffix) - 1);
        cJSON *out = cJSON_CreateObject(), *fields = cJSON_CreateObject();
        mw_add(out, "hookSpecificOutput", fields);
        mw_str(fields, "hookEventName", event); mw_str(fields, "additionalContext", note.data);
        char *text = cJSON_PrintUnformatted(out);
        if (text) puts(text);
        free(text); cJSON_Delete(out);
    }
    mw_buffer_free(&note);
}
int mw_hook(mw_server *s, const char *client) {
    if (strcmp(client, "claude-code") && strcmp(client, "gemini") && strcmp(client, "codex")) {
        fputs("manwise: unsupported hook client\n", stderr); return 0;
    }
    cJSON *data = payload();
    if (!cJSON_IsObject(data)) fputs("manwise: expected one bounded hook object on stdin\n", stderr);
    const char *command = mw_string(mw_get(mw_get(data, "tool_input"), "command"));
    if (command && *command && strlen(command) <= 4096 && failed(client, data)) {
        cJSON *args = cJSON_CreateObject(), *reply = NULL;
        mw_str(args, "command", command);
        char *text = cJSON_PrintUnformatted(args);
        if (s->timeout_ms > 1000) s->timeout_ms = 1000;
        if (text && !mw_call_once(s, "check_command", text, &reply))
            feedback(reply, mw_string(mw_get(data, "hook_event_name")));
        cJSON_Delete(reply); free(text); cJSON_Delete(args);
    }
    cJSON_Delete(data);
    return 0;
}

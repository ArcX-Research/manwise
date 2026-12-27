#include "sandbox.h"
#include "audit.h"
#include "browser.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static mw_server server;
static void cleanup(void) {
    mw_audit_close(&server);
    mw_engine_free(&server); mw_buffer_free(&server.output); free(server.manpath);
}
static const char help[] =
    "manwise - Search and read installed system manuals\n\n"
    "Usage: manwise browse [OPTIONS] [--] [QUERY...]\n"
    "       manwise [serve] [OPTIONS]\n"
    "       manwise call TOOL ['{JSON arguments}'] [OPTIONS]\n"
    "       manwise client-config [--ssh HOST] [OPTIONS]\n"
    "       manwise hook --client NAME [OPTIONS]\n"
    "       manwise doctor [OPTIONS]\n"
    "       manwise audit-verify FILE\n"
    "       manwise --help | --version\n\n"
    "browse         Describe a task, use / for manuals or @ to ask an AI agent.\n"
    "               Try manwise browse 'show hidden files by size'. Ctrl-Q quits.\n"
    "serve          Run the MCP server over stdio. With no arguments, manwise\n"
    "               opens browse if stdin and stdout are terminals, else serve.\n"
    "call           Run one tool and print its result as JSON, for scripts and\n"
    "               hooks. Exits 0, or 1 when the tool reports an error.\n"
    "client-config  Print connection JSON using this executable's absolute path.\n"
    "--ssh HOST     Generate stdio settings for a trusted SSH alias or user@host.\n"
    "hook           Read a failed shell tool event from stdin. Use --client\n"
    "               claude-code, codex or gemini for advisory feedback.\n"
    "doctor         Print what the server finds on this host, as JSON: the viewer,\n"
    "               the formatter and the sandbox their processes run in.\n"
    "audit-verify   Check an audit log's chain of records and print the outcome as\n"
    "               JSON. Exits 0 when it is intact, 1 when it is damaged.\n"
    "--manpath DIR  Search only these installed manual directories; repeat to add.\n"
    "--timeout-ms N Set the deadline of a whole tool call (100-10000; default 5000).\n"
    "--source-trust LEVEL\n"
    "               Serve only manual files that are at least this trusted:\n"
    "               system (only root), user (root, you, or a group that may\n"
    "               write there) or any (default).\n"
    "--sandbox MODE Confine the processes that find, load and format manuals.\n"
    "               auto (default) tries the strongest supported level. require\n"
    "               needs full loading and formatting, and at least write\n"
    "               restrictions on the resolver. off disables confinement.\n"
    "--audit-log FILE\n"
    "               Append a record of every tool call, and of the manual file it\n"
    "               served, to this file (absolute path). A call that cannot be\n"
    "               recorded is refused.\n"
    "Manual sources are limited to 8 MiB each and 32 MiB assembled.\n\n"
    "Tools: search_manuals, read_manual, find_in_manual, outline_manual, lookup_options, check_command.\n"
    "Requires macOS or Linux with /usr/bin/man. MCP tools never run proposed commands.\n";

static char *executable_path(const char *arg) {
    if (strchr(arg, '/')) return realpath(arg, NULL);
    const char *path = getenv("PATH");
    if (!path) return NULL;
    char *copy = mw_copy(path), *save = NULL, *result = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        size_t n = strlen(dir) + strlen(arg) + 2;
        char *candidate = mw_alloc(n);
        snprintf(candidate, n, "%s/%s", dir, arg);
        if (!access(candidate, X_OK)) result = realpath(candidate, NULL);
        free(candidate); if (result) break;
    }
    free(copy); return result;
}
/* One object, one member a subject, so that more of the host can be described. */
static int doctor(void) {
    cJSON *report = cJSON_CreateObject();
    mw_str(report, "version", MW_VERSION);
    mw_str(report, "viewer", MW_MAN);
    mw_str(report, "formatter", MW_FORMATTER);
    mw_add(report, "sandbox", mw_sandbox_describe());
    char *text = cJSON_Print(report); if (!text) mw_fatal("out of memory");
    int printed = puts(text) != EOF && !fflush(stdout);
    free(text); cJSON_Delete(report);
    return printed ? 0 : 2;
}
int main(int argc, char **argv) {
    /* The JSON library reports a failed allocation as an empty answer, which
     * reads as bad input. Running out of memory ends the program instead. */
    cJSON_InitHooks(&(cJSON_Hooks){mw_alloc, free});
    server.timeout_ms = 5000; server.trust = MW_TRUST_SHARED;
    if (atexit(cleanup)) return 2;
    int config = argc > 1 && !strcmp(argv[1], "client-config"), call = argc > 1 && !strcmp(argv[1], "call");
    int report = argc > 1 && !strcmp(argv[1], "doctor"), sandbox = MW_SANDBOX_AUTO;
    int explicit_browse = argc > 1 && !strcmp(argv[1], "browse");
    int browse = explicit_browse || (argc == 1 && isatty(0) && isatty(1));
    char query[MW_UI_INPUT + 1] = "";
    size_t used = 0;
    int literal = 0, options_end = argc;
    int hook = argc > 1 && !strcmp(argv[1], "hook");
    if (hook && (argc < 4 || strcmp(argv[2], "--client"))) { fputs(help, stderr); return 2; }
    int remote = config && argc >= 4 && !strcmp(argv[2], "--ssh");
    const char *host = remote ? argv[3] : NULL;
    if (remote) {
        const char *login = strchr(host, '@');
        const char *valid = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789@_.-";
        if (!*host || *host == '-' || strlen(host) > 255 || host[strspn(host, valid)] ||
            (login && (login == host || !login[1] || login[1] == '-' || strchr(login + 1, '@'))))
            mw_fatal("--ssh needs a host alias or user@host");
    }
    int begin = hook || remote ? 4 : argc > 1 && (config || call || report || explicit_browse || !strcmp(argv[1], "serve")) ? 2 : 1;
    const char *positional[2] = {NULL, "{}"}; size_t positionals = 0;
    const char *audit = NULL;
    if (argc == 2 && !strcmp(argv[1], "--help")) { fputs(help, stdout); return 0; }
    if (argc == 2 && !strcmp(argv[1], "--version")) { puts("manwise " MW_VERSION); return 0; }
    if (argc > 1 && !strcmp(argv[1], "audit-verify")) {
        if (argc == 3) return mw_audit_verify(argv[2]);
        fputs(help, stderr); return 2;
    }
    mw_buffer path = {.limit = 8192};
    for (int i = begin; i < argc; i++) {
        if (browse && !literal && !used && !strcmp(argv[i], "--")) { options_end = i; literal = 1; continue; }
        if (browse && (literal || (explicit_browse && argv[i][0] != '-'))) {
            if (!literal) options_end = i;
            literal = 1; /* Everything after the first word is query text, even a host option. */
            size_t n = strlen(argv[i]), space = used ? 1U : 0U;
            if (n + space > MW_UI_INPUT - used || !mw_ui_plain(argv[i], n)) {
                mw_buffer_free(&path);
                mw_fatal("browse expects a single line of up to 4096 UTF-8 bytes");
            }
            if (space) query[used++] = ' ';
            memcpy(query + used, argv[i], n + 1); used += n;
        } else if (!strcmp(argv[i], "--manpath") && i + 1 < argc) {
            const char *dir = argv[++i]; struct stat st;
            char *resolved = *dir == '/' ? (host ? mw_copy(dir) : realpath(dir, NULL)) : NULL;
            if (!resolved || strchr(resolved, ':') || (!host && (stat(resolved, &st) || !S_ISDIR(st.st_mode)))) {
                free(resolved); mw_buffer_free(&path); mw_fatal("--manpath needs an absolute directory without ':'");
            }
            if ((path.size && !mw_append(&path, ":", 1)) || !mw_append(&path, resolved, strlen(resolved))) {
                free(resolved); mw_buffer_free(&path); mw_fatal("manual directory list is too long");
            }
            free(resolved);
        } else if (!strcmp(argv[i], "--timeout-ms") && i + 1 < argc) {
            char *end = NULL; const char *value = argv[++i]; errno = 0;
            unsigned long n = strtoul(value, &end, 10);
            if (errno || !*value || value[strspn(value, "0123456789")] || *end || n < 100 || n > 10000) { mw_buffer_free(&path); mw_fatal("timeout must be 100-10000 milliseconds"); }
            server.timeout_ms = (unsigned)n;
        } else if (!strcmp(argv[i], "--source-trust") && i + 1 < argc) {
            const char *level = argv[++i];
            if (!strcmp(level, "system")) server.trust = MW_TRUST_SYSTEM;
            else if (!strcmp(level, "user")) server.trust = MW_TRUST_USER;
            else if (!strcmp(level, "any")) server.trust = MW_TRUST_SHARED;
            else { mw_buffer_free(&path); mw_fatal("--source-trust must be system, user or any"); }
        } else if (!strcmp(argv[i], "--sandbox") && i + 1 < argc) {
            if (!mw_sandbox_mode(argv[++i], &sandbox)) { mw_buffer_free(&path); mw_fatal("--sandbox must be auto, require or off"); }
        } else if (!strcmp(argv[i], "--audit-log") && i + 1 < argc) {
            /* A host starts the server from a directory of its choosing; the log must not move with it. */
            audit = argv[++i];
            if (*audit != '/') { mw_buffer_free(&path); mw_fatal("--audit-log needs an absolute file path"); }
        } else if (call && positionals < 2 && *argv[i] != '-') positional[positionals++] = argv[i];
        else { mw_buffer_free(&path); fputs(help, stderr); return 2; }
    }
    server.manpath = path.data;
    if (call && !positionals) { fputs(help, stderr); return 2; }
    if (config) {
        char *binary = host ? mw_copy("ssh") : executable_path(argv[0]); if (!binary) mw_fatal("cannot resolve executable path");
        cJSON *root = cJSON_CreateObject(), *servers = cJSON_CreateObject(), *entry = cJSON_CreateObject(), *args = cJSON_CreateArray();
        mw_str(entry, "command", binary); free(binary);
        if (host) {
            const char *const ssh[] = {"-T", "-oBatchMode=yes", "--", host, "manwise", NULL};
            for (size_t i = 0; ssh[i]; i++) mw_push(args, cJSON_CreateString(ssh[i]));
        }
        mw_push(args, cJSON_CreateString("serve"));
        for (int i = begin; i < argc; i++) {
            /* ssh joins remote words into shell text. Restrict every word,
             * including remote paths, to this literal alphabet. */
            const char *safe = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_+.-";
            if (host && argv[i][strspn(argv[i], safe)]) {
                cJSON_Delete(root); cJSON_Delete(servers); cJSON_Delete(entry); cJSON_Delete(args);
                mw_fatal("use simple remote paths without spaces or shell syntax");
            }
            mw_push(args, cJSON_CreateString(argv[i]));
        }
        mw_add(entry, "args", args); mw_add(servers, "manwise", entry); mw_add(root, "mcpServers", servers);
        char *text = cJSON_Print(root); if (!text) mw_fatal("out of memory");
        puts(text); free(text); cJSON_Delete(root); return 0;
    }
    /* doctor still describes a host whose viewer is missing. */
    if (!report && (access(MW_MAN, X_OK) || access(MW_FORMATTER, X_OK))) mw_fatal("install the system man command and its formatter before starting manwise");
    int interactive = browse && sandbox == MW_SANDBOX_AUTO;
    if (!interactive) {
        mw_sandbox_select(&server, sandbox);
        if (report) return doctor();
        if (!mw_sandbox_accept()) return 2;
    }
    if (audit && !browse) mw_audit_start(&server, audit);
    mw_agent_host options = {options_end - begin, argv + begin};
    int status = browse ? mw_browse(&server, query, interactive, audit, options) : hook ? mw_hook(&server, argv[3]) :
                 call ? mw_call_once(&server, positional[0], positional[1], NULL) : mw_serve(&server);
    mw_audit_stop(&server);
    return status;
}

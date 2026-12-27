#include "manwise.h"
#include "agent.h"
#include "models.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

/* Whole-string selection, with no argument ever taken from the input.
 * These actions are only for the terminal's confirmation screen. */
typedef struct { const char *name; char *argv[4]; } local_action;
static const local_action actions[] = {
    {"pwd",       {"/bin/pwd", NULL}},
    {"ls",        {"/bin/ls", NULL}},
    {"ls -l",     {"/bin/ls", "-l", NULL}},
    {"ls -la",    {"/bin/ls", "-la", NULL}},
    {"ls -lah",   {"/bin/ls", "-lah", NULL}},
    {"ls -lt",    {"/bin/ls", "-lt", NULL}},
    {"ls -lat",   {"/bin/ls", "-lat", NULL}},
    {"ls -lhS",   {"/bin/ls", "-lhS", NULL}},
    {"ls -laS",   {"/bin/ls", "-laS", NULL}},
    {"ls -lahS",  {"/bin/ls", "-lahS", NULL}},
    {"df -h .",   {"/bin/df", "-h", ".", NULL}},
    {"du -sh .",  {"/usr/bin/du", "-sh", ".", NULL}},
    {"date",      {"/bin/date", NULL}},
    {"date -u",   {"/bin/date", "-u", NULL}},
    {"uname -srm",{"/usr/bin/uname", "-srm", NULL}}
};
const char *mw_action_command(int index) {
    return index >= 0 && (size_t)index < sizeof(actions) / sizeof(actions[0]) ? actions[index].name : NULL;
}
static const local_action *lookup(const char *command) {
    if (!command) return NULL;
    for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
        if (strcmp(command, actions[i].name)) continue;
        const char *program = actions[i].argv[0];
        struct stat st;
        if (!stat(program, &st) && S_ISREG(st.st_mode) && !access(program, X_OK)) return &actions[i];
        return NULL;
    }
    return NULL;
}
const char *mw_action_program(const char *command) {
    const local_action *action = lookup(command);
    return action ? action->argv[0] : NULL;
}

/* Keep one process record per provider and one for local actions, alive
 * for cleanup even on a fatal exit. */
typedef struct mw_agent_job {
    pid_t owner;
    const local_action *local;
    mw_process process;
    int input;
    char prompt[MW_AGENT_INPUT + 1];
    size_t size, sent;
} job;
static job jobs[3];

static int executable(mw_agent *a, const struct stat *here, const char *dir, size_t size, const char *tail) {
    if (!size || size >= MW_AGENT_PATH || *dir != '/') return 0;
    char path[MW_AGENT_PATH];
    int n = snprintf(path, sizeof(path), "%.*s%s", (int)size, dir, tail);
    struct stat st;
    if (n <= 0 || (size_t)n >= sizeof(path) || stat(path, &st) || !S_ISDIR(st.st_mode) ||
        (st.st_dev == here->st_dev && st.st_ino == here->st_ino)) return 0;
    const char *name = a->provider ? "claude" : "codex";
    int added = snprintf(path + n, sizeof(path) - (size_t)n, "/%s", name);
    if (added < 0 || (size_t)added >= sizeof(path) - (size_t)n ||
        stat(path, &st) || !S_ISREG(st.st_mode) || access(path, X_OK)) return 0;
    memcpy(a->path, path, strlen(path) + 1);
    return 1;
}

int mw_agent_detect(mw_agent *a, int provider) {
    if (!a || a->job) return 0;
    a->path[0] = 0;
    struct stat here;
    if ((provider != 0 && provider != 1) || stat(".", &here)) return 0;
    a->provider = provider;
    const char *path = getenv("PATH");
    while (path && *path) {
        size_t n = strcspn(path, ":");
        if (executable(a, &here, path, n, "")) return 1;
        path += n;
        if (*path) path++;
    }
    const char *home = getenv("HOME");
    if (home && executable(a, &here, home, strlen(home), "/.local/bin")) return 1;
    static const char *const dirs[] = {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        if (executable(a, &here, dirs[i], strlen(dirs[i]), "")) return 1;
    return 0;
}

/* Use the running image, never a program named by a prompt or found by
 * looking up "manwise" in the provider's PATH. */
static char *image_path(void) {
    char path[MW_AGENT_PATH];
#ifdef __APPLE__
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size)) return NULL;
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
    if (n <= 0 || (size_t)n >= sizeof(path)) return NULL;
    path[n] = 0;
#endif
    return realpath(path, NULL);
}

/* JSON string literals and arrays of strings also work in a TOML inline
 * table. Reject DEL (not a literal TOML character) and bound the complete
 * argument. Only the startup parser supplies host options. */
static char *registration(int claude, mw_agent_host host) {
    char *binary = image_path();
    if (!binary) return NULL;
    size_t room = MW_INPUT / 2;
    for (int i = -1; i < host.count; i++) {
        const char *arg = i < 0 ? binary : host.args[i];
        size_t n = strnlen(arg, room);
        if (n >= room || !mw_utf8(arg, n) || strchr(arg, 127)) {
            free(binary);
            return NULL;
        }
        room -= n + 1;
    }
    cJSON *command = cJSON_CreateString(binary), *args = cJSON_CreateArray();
    free(binary);
    mw_push(args, cJSON_CreateString("serve"));
    for (int i = 0; i < host.count; i++) mw_push(args, cJSON_CreateString(host.args[i]));
    char *program = cJSON_PrintUnformatted(command), *options = cJSON_PrintUnformatted(args);
    cJSON_Delete(command);
    cJSON_Delete(args);
    if (!program || !options) mw_fatal("out of memory");
    char *value = mw_alloc(MW_INPUT);
    int n = claude ?
        snprintf(value, MW_INPUT, "{\"mcpServers\":{\"manwise_local\":{\"command\":%s,\"args\":%s}}}", program, options) :
        snprintf(value, MW_INPUT, "mcp_servers.manwise_local={command=%s,args=%s}", program, options);
    free(program);
    free(options);
    if (n < 0 || (size_t)n >= MW_INPUT) { free(value); return NULL; }
    return value;
}

static void release(job *j) {
    if (j->input >= 0) close(j->input);
    mw_process_free(&j->process);
    memset(j, 0, sizeof(*j));
}
static void cleanup(void) {
    for (size_t i = 0; i < sizeof(jobs) / sizeof(jobs[0]); i++)
        if (jobs[i].owner == getpid()) release(&jobs[i]);
}
void mw_agent_cancel(mw_agent *a) {
    if (!a) return;
    mw_document_free(a->reply);
    a->reply = NULL;
    a->part = a->parts = 0;
    if (a->job && a->job->owner == getpid()) {
        release(a->job);
        a->job = NULL;
        a->result = 0;
    }
}

static int failed(mw_agent *a, const char *reason) {
    mw_agent_cancel(a);
    snprintf(a->answer, sizeof(a->answer), "%s", reason);
    a->result = -1;
    return 0;
}

/* Keep all endpoints away from stdio even if the caller closed stderr. */
static int channel(int ends[2], int parent) {
    if (pipe(ends)) return 0;
    for (int i = 0; i < 2; i++) {
        if (ends[i] < 3) {
            int copy = fcntl(ends[i], F_DUPFD_CLOEXEC, 3);
            if (copy < 0) goto fail;
            close(ends[i]); ends[i] = copy;
        } else if (fcntl(ends[i], F_SETFD, FD_CLOEXEC)) goto fail;
    }
    if (!fcntl(ends[parent], F_SETFL, O_NONBLOCK)) return 1;
fail:
    close(ends[0]); close(ends[1]);
    return 0;
}

static _Noreturn void run(mw_agent *a, int input, int output, char *config) {
    mw_forked();
    struct sigaction action = {0};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigset_t mask;
    sigemptyset(&mask);
    if (sigaction(SIGTERM, &action, NULL) || sigaction(SIGINT, &action, NULL) ||
        sigaction(SIGPIPE, &action, NULL) || sigprocmask(SIG_SETMASK, &mask, NULL)) _exit(126);
    struct rlimit core = {0, 0};
    const local_action *local = a->job->local;
    if (setsid() < 0 || setrlimit(RLIMIT_CORE, &core)) _exit(126);
    int silent = open("/dev/null", O_RDWR);
    /* Fill stderr first in case open() reused a vacant standard fd. */
    if (silent < 0) _exit(126);
    int err = dup2(silent, STDERR_FILENO);
    if (err < 0) _exit(126);
    int in = dup2(input < 0 ? err : input, STDIN_FILENO);
    int out = dup2(output, STDOUT_FILENO);
    if (in < 0 || out < 0 || !mw_descriptors_close(-1)) _exit(126);
    if (local) {
        char *const env[] = {"LC_ALL=C", "PATH=/usr/bin:/bin", NULL};
        execve(local->argv[0], local->argv, env);
        _exit(127);
    }
    char cwd[MW_AGENT_PATH];
    if (!getcwd(cwd, sizeof(cwd)) || setenv("PWD", cwd, 1) || setenv("TERM", "dumb", 1)) _exit(126);
    const char *level = mw_effort_name(a->effort);
    char setting[64], effort[24];
    if (level) {
        snprintf(setting, sizeof(setting), "model_reasoning_effort=\"%s\"", level);
        snprintf(effort, sizeof(effort), "%s", level);
    }
    /* Inherit the CLI's own settings, project permissions and tools.
     * The question goes to stdin, never into a shell or an option. */
    char *codex[] = {
        a->path, "exec", "--ephemeral", "--skip-git-repo-check", "--color", "never",
        "-c", config, NULL, NULL, NULL, NULL, NULL, NULL
    };
    char *claude[] = {
        a->path, "-p", "--no-session-persistence", "--input-format", "text", "--output-format", "text",
        "--mcp-config", config, "--allowedTools", "mcp__manwise_local__*",
        NULL, NULL, NULL, NULL, NULL
    };
    char **argv = a->provider ? claude : codex;
    int n = 0;
    while (argv[n]) n++;
    if (*a->model) { argv[n++] = "--model"; argv[n++] = a->model; }
    if (level) {
        argv[n++] = a->provider ? "--effort" : "-c";
        argv[n++] = a->provider ? effort : setting;
    }
    if (!a->provider) argv[n++] = "-";
    argv[n] = NULL;
    execv(a->path, argv);
    _exit(127);
}

static int launch(mw_agent *a, const char *prompt, const local_action *local, char *config) {
    static int registered;
    const char *unavailable = local ? "Could not start the command." : "Could not start the AI agent.";
    int slot = local ? 2 : a->provider;
    if (jobs[slot].owner) return failed(a, unavailable);
    size_t n = prompt ? strnlen(prompt, MW_AGENT_INPUT + 1) : 0;
    if (!local && (!n || n > MW_AGENT_INPUT || !mw_utf8(prompt, n))) return failed(a, "Invalid or oversized question.");
    if (!registered && atexit(cleanup)) return failed(a, unavailable);
    registered = 1;
    job *j = &jobs[slot];
    j->owner = getpid();
    j->local = local;
    j->input = j->process.out_fd = j->process.err_fd = -1;
    j->process.out.limit = MW_AGENT_OUTPUT;
    if (local) j->process.deadline = mw_now() + 5000;
    a->job = j;
    a->result = 0;
    a->answer[0] = 0;

    int in[2] = {-1, -1}, out[2];
    if (!local) {
        j->size = n;
        memcpy(j->prompt, prompt, n);
        j->process.interactive_agent = 1;
        if (!channel(in, 1)) return failed(a, unavailable);
        j->input = in[1];
    }
    if (!channel(out, 0)) {
        if (in[0] >= 0) close(in[0]);
        return failed(a, unavailable);
    }
    pid_t pid = fork();
    if (!pid) run(a, in[0], out[1], config);
    if (in[0] >= 0) close(in[0]);
    close(out[1]);
    j->process.out_fd = out[0];
    if (pid < 0) return failed(a, unavailable);
    j->process.pid = pid;
    return 1;
}
int mw_agent_start(mw_agent *a, const char *prompt, mw_agent_host host) {
    if (!a || a->job) return 0;
    mw_agent_cancel(a);
    if (a->effort && (!*a->model || !mw_effort_name(a->effort) || (a->provider && a->effort > 5)))
        return failed(a, "Invalid effort level.");
    if (*a->model && !mw_model_id(a->model)) return failed(a, "Invalid model name.");
    if (a->path[0] != '/' || (a->provider != 0 && a->provider != 1))
        return failed(a, "Could not start the AI agent.");
    char *config = registration(a->provider, host);
    if (!config) return failed(a, "Could not connect the AI agent to this Manwise installation.");
    int started = launch(a, prompt, NULL, config);
    free(config);
    return started;
}
int mw_action_start(mw_agent *a, const char *command) {
    if (!a || a->job) return 0;
    const local_action *action = lookup(command);
    if (!action) return failed(a, "Command unavailable.");
    return launch(a, NULL, action, NULL);
}

/* The terminal treats SIGPIPE as a disconnect. An agent closing stdin
 * early must end only this question. No other thread writes during send. */
static int send_question(job *j) {
    if (j->input < 0) return 1;
    struct sigaction ignore = {0}, old;
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, &old)) return 0;
    ssize_t n = write(j->input, j->prompt + j->sent, j->size - j->sent);
    int error = errno;
    if (sigaction(SIGPIPE, &old, NULL)) return 0;
    if (n < 0) return error == EAGAIN || error == EWOULDBLOCK || error == EINTR;
    if (!n) return 0;
    j->sent += (size_t)n;
    if (j->sent == j->size) { close(j->input); j->input = -1; }
    return 1;
}

int mw_agent_part(mw_agent *a, size_t part) {
    if (!mw_document_reply_part(a->reply, part, a->answer, sizeof(a->answer), &a->parts)) return 0;
    a->part = part;
    return 1;
}

static int receive(mw_agent *a, mw_process *p, int local) {
    if (!p->document) {
        char *clean = mw_clean_reply(p->out.data, p->out.size);
        size_t n = clean ? strlen(clean) : 0;
        while (n && (clean[n - 1] == '\n' || clean[n - 1] == ' ')) n--;
        if (!clean || (!n && !local)) {
            free(clean);
            return failed(a, local ? "Command output exceeded the limit." : "The AI agent did not return an answer.");
        }
        if (n <= MW_AGENT_OUTPUT) {
            memcpy(a->answer, clean, n);
            a->answer[n] = 0;
        } else if (local) {
            free(clean);
            return failed(a, "Command output exceeded the limit.");
        } else {
            /* Tabs can expand a short raw response beyond the display window. */
            p->document = mw_document_create();
            if (!p->document || !mw_document_feed(p->document, clean, n) || !mw_document_finish(p->document)) {
                free(clean);
                return failed(a, "Could not store the AI agent reply.");
            }
        }
        free(clean);
    }
    mw_document *reply = p->document;
    p->document = NULL;
    mw_agent_cancel(a);
    a->reply = reply;
    if (reply && !mw_agent_part(a, 1)) return failed(a, "Could not read the AI agent reply.");
    if (reply && a->parts == 1) {
        /* Normalization can bring a long raw reply back into one window. */
        mw_agent_cancel(a);
        if (!*a->answer) return failed(a, "The AI agent did not return an answer.");
    }
    a->result = 1;
    return 1;
}

int mw_agent_poll(mw_agent *a) {
    if (!a) return -1;
    if (!a->job) return a->result;
    job *j = a->job;
    mw_process *p = &j->process;
    const char *error = j->local ? "The command failed." : "The AI agent did not return an answer.";
    if (send_question(j)) {
        if (!mw_process_poll(p)) return 0;
        if (p->error) {
            if (!j->local) error = "Could not store the AI agent reply.";
            else error = !strcmp(p->error, "timeout") ? "The command timed out." : "Command output exceeded the limit.";
        } else if (j->input < 0 && WIFEXITED(p->status) && !WEXITSTATUS(p->status))
            return receive(a, p, j->local != NULL) ? 1 : -1;
    }
    failed(a, error);
    return -1;
}

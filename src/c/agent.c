#include "manwise.h"
#include "agent.h"
#include "models.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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
    int input, directory;
    char cwd[64], prompt[MW_AGENT_INPUT + 1];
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

/* A CLI needs a named working directory for getcwd(). Remove incidental
 * files relative to the original directory fd, never following symlinks. */
static void clean_directory(int fd, int depth, int *budget) {
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return; }
    struct dirent *item;
    while (*budget && (item = readdir(dir))) {
        const char *name = item->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        (*budget)--;
        if (unlinkat(fd, name, 0) == 0 || !depth) continue;
        int child = openat(fd, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (child < 0) continue;
        clean_directory(child, depth - 1, budget);
        unlinkat(fd, name, AT_REMOVEDIR);
    }
    closedir(dir);
}

static void release(job *j) {
    if (j->input >= 0) close(j->input);
    mw_process_free(&j->process);
    if (j->directory >= 0) {
        int budget = 256;
        clean_directory(j->directory, 8, &budget);
    }
    if (*j->cwd) rmdir(j->cwd);
    memset(j, 0, sizeof(*j));
}
static void cleanup(void) {
    for (size_t i = 0; i < sizeof(jobs) / sizeof(jobs[0]); i++)
        if (jobs[i].owner == getpid()) release(&jobs[i]);
}
void mw_agent_cancel(mw_agent *a) {
    if (a && a->job && a->job->owner == getpid()) {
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

static _Noreturn void run(mw_agent *a, int input, int output) {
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
    if (setsid() < 0 || (!local && fchdir(a->job->directory)) || setrlimit(RLIMIT_CORE, &core)) _exit(126);
    int silent = open("/dev/null", O_RDWR);
    /* Fill stderr first in case open() reused a vacant standard fd. */
    if (silent < 0 || dup2(silent, 2) < 0) _exit(126);
    if (input < 0) input = 2;
    if (dup2(input, 0) < 0 || dup2(output, 1) < 0 ||
        !mw_descriptors_close(-1)) _exit(126);
    if (local) {
        char *const env[] = {"LC_ALL=C", "PATH=/usr/bin:/bin", NULL};
        execve(local->argv[0], local->argv, env);
        _exit(127);
    }
    if (setenv("PWD", a->job->cwd, 1) || unsetenv("OLDPWD") || setenv("TERM", "dumb", 1)) _exit(126);
    const char *level = mw_effort_name(a->effort);
    char setting[64], effort[24];
    if (level) {
        snprintf(setting, sizeof(setting), "model_reasoning_effort=\"%s\"", level);
        snprintf(effort, sizeof(effort), "%s", level);
    }
    char *codex[] = {
        a->path, "-a", "never", "exec", "--ignore-user-config", "--ephemeral", "--skip-git-repo-check",
        "--sandbox", "read-only", "--color", "never", "--disable", "shell_tool", "--disable", "unified_exec",
        "--disable", "apps", "--disable", "hooks", "--disable", "multi_agent",
        "-c", "web_search=\"disabled\"", "-c", "project_doc_max_bytes=0",
        NULL, NULL, NULL, NULL, NULL, NULL
    };
    char *claude[] = {
        a->path, "-p", "--safe-mode", "--restricted", "--tools", "", "--strict-mcp-config",
        "--disable-slash-commands", "--permission-mode", "dontAsk", "--permission-prompts", "none",
        "--no-session-persistence", "--input-format", "text", "--output-format", "text", "--no-chrome",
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

static int launch(mw_agent *a, const char *prompt, const local_action *local) {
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
    j->directory = j->input = j->process.out_fd = j->process.err_fd = -1;
    j->process.out.limit = MW_AGENT_OUTPUT;
    j->process.deadline = mw_now() + (local ? 5000 : MW_AGENT_TIMEOUT_MS);
    a->job = j;
    a->result = 0;
    a->answer[0] = 0;

    int in[2] = {-1, -1}, out[2];
    if (!local) {
        j->size = n;
        memcpy(j->prompt, prompt, n);
        char cwd[] = "/tmp/manwise-agent.XXXXXX";
        if (!mkdtemp(cwd)) return failed(a, unavailable);
        memcpy(j->cwd, cwd, sizeof(cwd));
        j->directory = open(cwd, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (j->directory < 0 || !channel(in, 1)) return failed(a, unavailable);
        j->input = in[1];
    }
    if (!channel(out, 0)) {
        if (in[0] >= 0) close(in[0]);
        return failed(a, unavailable);
    }
    pid_t pid = fork();
    if (!pid) run(a, in[0], out[1]);
    if (in[0] >= 0) close(in[0]);
    close(out[1]);
    j->process.out_fd = out[0];
    if (pid < 0) return failed(a, unavailable);
    j->process.pid = pid;
    return 1;
}
int mw_agent_start(mw_agent *a, const char *prompt) {
    if (!a || a->job) return 0;
    if (a->effort && (!*a->model || !mw_effort_name(a->effort) || (a->provider && a->effort > 5)))
        return failed(a, "Invalid effort level.");
    if (*a->model && !mw_model_id(a->model)) return failed(a, "Invalid model name.");
    if (a->path[0] != '/' || (a->provider != 0 && a->provider != 1))
        return failed(a, "Could not start the AI agent.");
    return launch(a, prompt, NULL);
}
int mw_action_start(mw_agent *a, const char *command) {
    if (!a || a->job) return 0;
    const local_action *action = lookup(command);
    if (!action) return failed(a, "Command unavailable.");
    return launch(a, NULL, action);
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

int mw_agent_poll(mw_agent *a) {
    if (!a) return -1;
    if (!a->job) return a->result;
    job *j = a->job;
    mw_process *p = &j->process;
    const char *error = j->local ? "The command failed." : "The AI agent did not return an answer.";
    const char *timeout = j->local ? "The command timed out." : "The AI agent timed out.";
    const char *overflow = j->local ? "Command output exceeded the limit." : "The AI agent response exceeded the output limit.";
    if (mw_now() >= p->deadline) error = timeout;
    else if (send_question(j)) {
        if (!mw_process_poll(p)) return 0;
        if (p->error) error = !strcmp(p->error, "timeout") ? timeout : overflow;
        else if (j->input < 0 && WIFEXITED(p->status) && !WEXITSTATUS(p->status)) {
            char *clean = mw_clean_reply(p->out.data, p->out.size);
            size_t n = clean ? strlen(clean) : 0;
            while (n && (clean[n - 1] == '\n' || clean[n - 1] == ' ')) n--;
            if (clean && (n || j->local) && n <= MW_AGENT_OUTPUT) {
                memcpy(a->answer, clean, n); a->answer[n] = 0;
                free(clean);
                mw_agent_cancel(a);
                a->result = 1;
                return 1;
            }
            if (n) error = overflow;
            free(clean);
        }
    }
    failed(a, error);
    return -1;
}

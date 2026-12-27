#ifdef __linux__
#define _GNU_SOURCE
#include <sys/syscall.h>
#endif
#include "sandbox.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void close_fd(int *fd) { if (*fd >= 0) { close(*fd); *fd = -1; } }
/* Closes every descriptor above the standard three but KEEP, in a child that
 * runs this program's own code and so cannot leave that to close-on-exec.
 * Returns 0 when the open descriptors cannot be listed. */
int mw_descriptors_close(int keep) {
#ifdef __NR_close_range
    /* A decompressor forked inside Landlock cannot enumerate its new
     * /proc/self/fd. On kernels with close_range, close without listing. */
    if (keep < 0 && !syscall(__NR_close_range, 3U, ~0U, 0U)) return 1;
#endif
    /* Closing changes the list while it is read, so read it until a pass finds nothing left. */
    for (unsigned pass = 0; pass < 64; pass++) {
        DIR *directory = opendir("/dev/fd");
        if (!directory) directory = opendir("/proc/self/fd");
        if (!directory) return 0;
        int closed = 0, ok = 1;
        struct dirent *entry;
        for (;;) {
            errno = 0;
            entry = readdir(directory);
            if (!entry) { if (errno) ok = 0; break; }
            char *end = NULL;
            long fd = strtol(entry->d_name, &end, 10);
            if (!*entry->d_name || *end || fd < 3 || fd > 2147483647 || fd == keep || fd == dirfd(directory)) continue;
            if (!close((int)fd)) closed = 1;
        }
        closedir(directory);
        if (!ok) return 0;
        if (!closed) return 1;
    }
    return 0;
}
/* Enters a directory that holds nothing and that nothing can be put into: one
 * made here and removed again once this process stands in it. A page can ask
 * its formatter for other files by relative name; from here it finds none. */
static int vacant_directory(void) {
    const char *base = getenv("TMPDIR");
    char path[MW_PATH + 32];
    if (!base || *base != '/' || strlen(base) > MW_PATH) base = "/tmp";
    snprintf(path, sizeof(path), "%s/manwise.XXXXXX", base);
    if (!mkdtemp(path)) return 0;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int entered = fd >= 0 && !fchdir(fd), removed = !rmdir(path);
    /* A removed directory lists nothing, not even itself. Checking that ties
     * the directory entered to the one removed, whatever the name led to. */
    DIR *listing = fd >= 0 ? fdopendir(fd) : NULL;
    int vacant = listing && !readdir(listing);
    if (listing) closedir(listing);
    else if (fd >= 0) close(fd);
    return entered && removed && vacant;
}
static int protect_descriptors(void) {
    /* Enumerate actual descriptors in the single-threaded parent. CLOEXEC avoids
     * an OPEN_MAX-sized close loop (often a million syscalls per launch). */
    DIR *directory = opendir("/dev/fd");
    if (!directory) directory = opendir("/proc/self/fd");
    if (!directory) return 0;
    int ok = 1;
    struct dirent *entry;
    for (;;) {
        errno = 0;
        entry = readdir(directory);
        if (!entry) { if (errno) ok = 0; break; }
        char *end = NULL;
        long fd = strtol(entry->d_name, &end, 10);
        if (!*entry->d_name || *end || fd < 3 || fd > 2147483647) continue;
        int flags = fcntl((int)fd, F_GETFD);
        if (flags < 0 || fcntl((int)fd, F_SETFD, flags | FD_CLOEXEC)) { ok = 0; break; }
    }
    closedir(directory);
    return ok;
}
/* Runs argv[0] in its own session and process group, in the given directory,
 * with a fixed environment, only the standard descriptors and the sandbox
 * chosen for what the child is for. */
int mw_spawn(mw_process *p, char *const *argv, const char *directory, double deadline, const mw_child *child) {
    int out[2], err[2];
    memset(p, 0, sizeof(*p)); p->out_fd = -1; p->err_fd = -1;
    p->out.limit = MW_SOURCE; p->err.limit = 16384;
    if (pipe(out)) return 0;
    if (pipe(err)) { close(out[0]); close(out[1]); return 0; }
    if (!protect_descriptors()) { close(out[0]); close(out[1]); close(err[0]); close(err[1]); return 0; }
    pid_t pid = fork();
    if (!pid) {
        struct sigaction action = {0};
        action.sa_handler = SIG_DFL; sigemptyset(&action.sa_mask);
        sigaction(SIGTERM, &action, NULL); sigaction(SIGINT, &action, NULL); sigaction(SIGPIPE, &action, NULL);
        sigset_t mask; sigemptyset(&mask); sigprocmask(SIG_SETMASK, &mask, NULL);
        /* A new session has no controlling terminal: a viewer that can open
         * the user's terminal could type commands into it, whatever else is
         * denied. The session's process group is the one stopped below. */
        if (setsid() < 0 || chdir(directory)) _exit(126);
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd < 0 || dup2(nullfd, 0) < 0 || dup2(out[1], 1) < 0 || dup2(err[1], 2) < 0) _exit(126);
        if (nullfd > 2) close(nullfd);
        /* A formatter reads the manual's text as standard input, and stands where no file is. */
        if (child && child->role == MW_ROLE_FORMATTER && (dup2(child->text, 0) < 0 || !vacant_directory())) _exit(126);
        struct rlimit core = {0, 0}, cpu = {5, 5};
        if (setrlimit(RLIMIT_CORE, &core) || setrlimit(RLIMIT_CPU, &cpu)) _exit(126);
        char *const env[] = {
            "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "LANG=C", "LC_ALL=C", "TERM=dumb",
            "MANPAGER=/bin/cat", "PAGER=/bin/cat", "MANWIDTH=" MW_WIDTH, "COLUMNS=" MW_WIDTH,
            /* man-db keeps bold and underline in piped output only when
             * MAN_KEEP_FORMATTING is set, and prints them as overstrikes
             * when GROFF_NO_SGR is. */
            "GROFF_NO_SGR=1", "MAN_KEEP_FORMATTING=1",
            /* man-db reads MANOPT; other viewers ignore it. Unbroken words
             * keep options and phrases findable. */
            "MANOPT=--no-hyphenation --no-justification", NULL
        };
        if (child && child->role == MW_ROLE_LOADER) {
            /* A loader has no program of its own: it runs child->work in this
             * one. The server's other descriptors are its client, its cached
             * pages and other lookups: a process that reads files it does not
             * trust keeps none of them, and does not start without knowing so. */
            mw_forked();
            if (!mw_descriptors_close(child->text)) _exit(126);
        }
        /* A root inspection may block on the filesystem, so it runs in this
         * child, under the same deadline and limits as the viewer. */
        if (child && child->roots && !mw_trusted_roots(child->roots)) _exit(MW_ROOTS_EXIT);
        if (!mw_sandbox_enter(child) || !child) _exit(MW_SANDBOX_EXIT);
        if (child->role == MW_ROLE_LOADER) _exit(child->work(child->state));
        execve(argv[0], argv, env);
        _exit(127);
    }
    close(out[1]); close(err[1]);
    if (pid < 0) { close(out[0]); close(err[0]); return 0; }
    /* Until the child has made its session, stopping it reaches the child alone, which is all there is. */
    p->pid = pid; p->out_fd = out[0]; p->err_fd = err[0]; p->deadline = deadline;
    if (fcntl(out[0], F_SETFL, O_NONBLOCK) || fcntl(err[0], F_SETFL, O_NONBLOCK)) {
        mw_process_stop(p); return 0;
    }
    return 1;
}
static void stop_group(mw_process *p) {
    /* An AI agent may have started a Manwise server. Let its SIGTERM
     * handler reap viewers in other sessions before killing the group.
     * The unreaped leader keeps this process group ID reserved. */
    if (p->interactive_agent && !kill(-p->pid, SIGTERM)) {
        struct timespec delay = {0, 75000000};
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
    }
    kill(-p->pid, SIGKILL);
}
void mw_process_stop(mw_process *p) {
    if (p->pid > 0) {
        siginfo_t info; memset(&info, 0, sizeof(info));
        stop_group(p);
        /* The direct child has not been reaped, so its PID cannot be reused. */
        kill(p->pid, SIGKILL);
        /* A member that was inside fork() when the group was killed can leave
         * a child the signal missed (seen on macOS). Until the leader is
         * reaped its group id cannot be reused, so wait for it to die and
         * kill the group once more. */
        while (waitid(P_PID, (id_t)p->pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
        kill(-p->pid, SIGKILL);
        while (waitpid(p->pid, &p->status, 0) < 0 && errno == EINTR) {}
        p->pid = 0;
    }
    close_fd(&p->out_fd); close_fd(&p->err_fd);
}
static int drain(int *fd, mw_buffer *b, mw_process *output) {
    if (*fd < 0) return 1;
    char chunk[8192];
    for (unsigned i = 0; i < 8; i++) {
        ssize_t n = read(*fd, chunk, sizeof(chunk));
        if (n > 0) {
            /* A full display window must never terminate an AI agent.
             * Spill the prefix once, then stream directly to the document. */
            if (output && output->interactive_agent && !output->document && (size_t)n > b->limit - b->size) {
                output->document = mw_document_create();
                if (!output->document || !mw_document_feed(output->document, b->data, b->size)) return 0;
                mw_buffer_free(b);
            }
            if (output && output->document) {
                if (!mw_document_feed(output->document, chunk, (size_t)n)) return 0;
            } else if (!mw_append(b, chunk, (size_t)n)) return 0;
        }
        else if (!n) { close_fd(fd); break; }
        else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (output && output->agent_exited) close_fd(fd);
            break;
        }
        else if (errno != EINTR) return 0;
    }
    return 1;
}
static int exited(pid_t pid) {
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    return waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid;
}
int mw_process_poll(mw_process *p) {
    if (!p->pid) return 1;
    /* A leftover helper can inherit stdout. Once the CLI exits, stop
     * its group and drain all queued bytes without waiting for that helper. */
    if (p->interactive_agent && !p->agent_exited && exited(p->pid)) {
        stop_group(p);
        p->agent_exited = 1;
    }
    if (!drain(&p->out_fd, &p->out, p)) p->error = p->document || p->interactive_agent ? "storage_error" : "output_limit";
    if (!drain(&p->err_fd, &p->err, NULL)) p->error = "output_limit";
    /* A viewer that has finished is accepted even when this process was too
     * busy to notice before the deadline.
     * Keep the leader unreaped until both pipes close and its group is stopped. */
    if (!p->error && p->out_fd < 0 && p->err_fd < 0 && (p->agent_exited || exited(p->pid))) {
        if (!p->agent_exited) stop_group(p);
        while (waitpid(p->pid, &p->status, 0) < 0 && errno == EINTR) {}
        p->pid = 0;
        if (p->document && !mw_document_finish(p->document)) p->error = "storage_error";
        return 1;
    }
    if (!p->error && !p->interactive_agent && mw_now() >= p->deadline) p->error = "timeout";
    if (p->error) { mw_process_stop(p); return 1; }
    return 0;
}
void mw_process_free(mw_process *p) {
    mw_process_stop(p); mw_buffer_free(&p->out); mw_buffer_free(&p->err);
    mw_document_free(p->document); p->document = NULL;
}

#ifdef __linux__
#define _GNU_SOURCE /* O_PATH */
#endif
#include "manwise.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <Availability.h>
#include <sys/mount.h>
#endif

/* Manual files are read here and nowhere else, in a process the server can
 * stop; the viewer is asked only which file a topic names. Whoever can change
 * a directory, link or file on the way to a manual decides what is read under
 * its name. So every name is opened once, relative to the directory before
 * it, and what was opened is what is judged, hashed and passed on. The
 * formatter is given the text, never a name it could open again. */

#define NAME_BYTES 255U /* The longest single name. */
#define LINKS 32U       /* Links followed on the way to one file. */
#define TIME_LIMIT 999999999999999LL /* The largest time a report states: any whole number below it is written as one. */
#define REFUSAL "Tell the user; do not work around it."

/* The length of ROOT in ROOT/man<section>/<file>, or 0 for another shape. */
size_t mw_source_root(const char *path, size_t length) {
    size_t file = length;
    while (file && path[file - 1] != '/') file--;
    if (file < 2 || file == length) return 0;
    size_t end = file - 1, start = end;
    while (start && path[start - 1] != '/') start--;
    if (!start || !mw_section_directory(path + start, end - start)) return 0;
    return start > 1 ? start - 1 : 1;
}
/* A path that may be read and shown to the reader: absolute, at most MW_PATH
 * bytes, without control characters, and beyond ASCII only well-formed
 * characters that the manual text filter would keep as they are. No path
 * reaches a command line any more, so the punctuation a shell interprets is
 * refused only in the last two names, man<section>/<file>, which the viewers'
 * own scripts handle. The file "[" is the installed name of test(1). */
int mw_source_plain(const char *path, size_t length) {
    size_t tail = length, slashes = 0;
    if (!length || length > MW_PATH || *path != '/') return 0;
    while (tail && slashes < 2) if (path[--tail] == '/') slashes++;
    for (size_t i = 1; i < length; i++) { /* The first character is already known to be '/'. */
        unsigned char c = (unsigned char)path[i];
        if (c < 32 || c == 127) return 0;
        if (c < 128) {
            int alias = c == '[' && path[i - 1] == '/' && i + 1 < length && path[i + 1] == '.' && !memchr(path + i, '/', length - i);
            if (i >= tail && !alias && strchr("$`\"'\\;&|<>()*?[]{}!~#", c)) return 0;
            continue;
        }
        size_t n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
        if (n > length - i || !mw_utf8(path + i, n) || mw_char_class(mw_codepoint(path + i, n)) != MW_CHAR_KEEP) return 0;
        i += n - 1;
    }
    return 1;
}
const char *mw_trust_name(int trust) {
    return trust == MW_TRUST_SYSTEM ? "system" : trust == MW_TRUST_USER ? "user" : "shared";
}
/* How far one directory, link or file on the way to a manual can be trusted,
 * from who may change it. What another user owns, or everyone may write, is
 * shared. What the user running the server owns is the user's. What a group
 * other than root's may write is the user's at best, so that "system" means
 * only root can change it. A sticky directory lets its users change only
 * their own entries, and every entry is judged in its turn, so its write
 * permissions do not count; a link's permissions mean nothing. Access control
 * lists are not read: what a list grants beyond the mode is not seen. */
int mw_trust_of(mode_t mode, uid_t owner, gid_t group, uid_t self) {
    int writable = !S_ISLNK(mode) && !(S_ISDIR(mode) && (mode & S_ISVTX));
    if ((owner != 0 && owner != self) || (writable && (mode & S_IWOTH))) return MW_TRUST_SHARED;
    if (owner != 0 || (writable && (mode & S_IWGRP) && group != 0)) return MW_TRUST_USER;
    return MW_TRUST_SYSTEM;
}
/* A macOS volume can ignore ownership: every file on it then seems to belong
 * to whoever asks, so nothing on it says who could have changed it. */
static int ownerless(int fd) {
#ifdef MNT_IGNORE_OWNERSHIP
    struct statfs volume;
    return fstatfs(fd, &volume) || (volume.f_flags & MNT_IGNORE_OWNERSHIP);
#else
    (void)fd; return 0;
#endif
}
static void judge(int *trust, const struct stat *st, int fd) {
    int found = ownerless(fd) ? MW_TRUST_SHARED : mw_trust_of(st->st_mode, st->st_uid, st->st_gid, geteuid());
    if (found > *trust) *trust = found;
}

/* A directory is opened only to look names up in it, not to list it. */
#if defined(O_PATH)
#define SEARCH (O_PATH | O_DIRECTORY | O_CLOEXEC)
#elif defined(O_SEARCH)
#define SEARCH (O_SEARCH | O_DIRECTORY | O_CLOEXEC)
#else
#define SEARCH (O_RDONLY | O_DIRECTORY | O_CLOEXEC)
#endif
#define READ (O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC)
#if !defined(O_PATH) && defined(O_SYMLINK) && defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 130000
#define LINK (O_SYMLINK | O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC) /* Opens a link itself; freadlink reads it. */
#endif

enum { REACHED, ABSENT, REFUSED, FAILED };
typedef struct { dev_t device; ino_t inode; } identity;
typedef struct {
    int fd;                 /* The regular file, open for reading. */
    int trust;              /* Of the least trusted object on the way, the file included. */
    struct stat st;
    char real[MW_PATH + 1]; /* The names that led to the file, with no link among them. */
} reached;

static int missing(void) { return errno == ENOENT || errno == ENOTDIR || errno == ENAMETOOLONG ? ABSENT : FAILED; }
static int root_open(reached *r, identity *seen) {
    struct stat st;
    int fd = open("/", SEARCH);
    if (fd < 0 || fstat(fd, &st)) { if (fd >= 0) close(fd); return -1; }
    judge(&r->trust, &st, fd);
    seen->device = st.st_dev; seen->inode = st.st_ino;
    memcpy(r->real, "/", 2);
    return fd;
}
/* The target of the link NAME in DIRECTORY. Where the system can open a link,
 * its owner in ST and its target come from that one object, so the link that
 * is judged is the link that is followed. Elsewhere the link is looked at
 * again after it was read, and must not have changed. */
static ssize_t link_read(int directory, const char *name, int *fd, struct stat *st, char *target, size_t capacity) {
#if defined(O_PATH)
    (void)directory; (void)name; (void)st;
    return readlinkat(*fd, "", target, capacity);
#elif defined(LINK)
    *fd = openat(directory, name, LINK);
    if (*fd < 0 || fstat(*fd, st) || !S_ISLNK(st->st_mode)) return -1;
    return freadlink(*fd, target, capacity);
#else
    struct stat after;
    ssize_t size = readlinkat(directory, name, target, capacity);
    (void)fd;
    if (size < 0 || fstatat(directory, name, &after, AT_SYMLINK_NOFOLLOW) || !S_ISLNK(after.st_mode) ||
        after.st_dev != st->st_dev || after.st_ino != st->st_ino || after.st_ctime != st->st_ctime) return -1;
    return size;
#endif
}
/* Follows PATH from the root, one name at a time. Each name is opened
 * relative to the directory before it and never through a link: a link is
 * read and followed here, a relative target from the link's directory and an
 * absolute one from the root again. So no name is looked up twice, and
 * replacing a directory or a link while this runs cannot lead it anywhere it
 * did not judge. A pipe or a device is never opened: opening one can block,
 * or do something. Returns REACHED with the file open, ABSENT when a name
 * does not exist, FAILED when the system would not show one, and REFUSED for
 * anything else. */
static int inspect_path(const char *path, reached *r, int metadata) {
    char rest[2 * MW_PATH + 2], joined[2 * MW_PATH + 2], target[MW_PATH + 1], name[NAME_BYTES + 1];
    identity seen[MW_PATH / 2 + 1]; /* Of the directory each name in r->real stands for; the root first. */
    size_t used = 1, depth = 0, length = strlen(path);
    unsigned links = 0;
    int outcome = REFUSED;
    r->fd = -1; r->trust = MW_TRUST_SYSTEM; *r->real = '\0';
    if (*path != '/' || length > MW_PATH) return REFUSED;
    memcpy(rest, path, length + 1);
    int directory = root_open(r, seen);
    if (directory < 0) return FAILED;
    for (char *at = rest;;) {
        struct stat st;
        int fd = -1;
        while (*at == '/') at++;
        if (!*at) {
            if (metadata && !fstat(directory, &r->st)) outcome = REACHED;
            break;
        }
        size_t n = strcspn(at, "/");
        int last = !at[n]; /* Neither a name nor a slash follows. */
        if (n > NAME_BYTES) { outcome = ABSENT; break; }
        memcpy(name, at, n); name[n] = '\0'; at += n;
        if (!strcmp(name, ".")) continue;
        if (!strcmp(name, "..")) {
            /* The physical parent. It must be the directory this walk came
             * through: one that was moved since leads elsewhere, and the
             * path reported would not be the path followed. */
            fd = openat(directory, "..", SEARCH | O_NOFOLLOW);
            if (fd < 0) { outcome = missing(); break; }
            if (fstat(fd, &st)) { outcome = FAILED; close(fd); break; }
            if (depth) {
                depth--;
                while (r->real[used - 1] != '/') used--;
                if (used > 1) used--;
                r->real[used] = '\0';
            }
            if (seen[depth].device != st.st_dev || seen[depth].inode != st.st_ino) { close(fd); break; }
            judge(&r->trust, &st, fd); close(directory); directory = fd;
            continue;
        }
#if defined(O_PATH)
        /* A descriptor that only names the object: nothing is opened yet, whatever it is. */
        fd = openat(directory, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) { outcome = missing(); break; }
        if (fstat(fd, &st)) { outcome = FAILED; close(fd); break; }
#else
        if (fstatat(directory, name, &st, AT_SYMLINK_NOFOLLOW)) { outcome = missing(); break; }
#endif
        if (S_ISLNK(st.st_mode)) {
            ssize_t size = link_read(directory, name, &fd, &st, target, sizeof(target));
            size_t left = strlen(at);
            if (size > 0) judge(&r->trust, &st, fd >= 0 ? fd : directory);
            if (fd >= 0) close(fd);
            if (size <= 0 || (size_t)size >= sizeof(target) || ++links > LINKS || (size_t)size + left >= sizeof(joined)) break;
            memcpy(joined, target, (size_t)size); memcpy(joined + size, at, left + 1);
            memcpy(rest, joined, (size_t)size + left + 1); at = rest;
            if (*target == '/') {
                close(directory); used = 1; depth = 0;
                if ((directory = root_open(r, seen)) < 0) return FAILED;
            }
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
#if !defined(O_PATH)
            fd = openat(directory, name, SEARCH | O_NOFOLLOW);
            if (fd < 0) { outcome = errno == ELOOP ? REFUSED : missing(); break; }
            if (fstat(fd, &st) || !S_ISDIR(st.st_mode)) { close(fd); break; }
#endif
            if (used + (used > 1) + n > MW_PATH) { close(fd); break; }
            if (used > 1) r->real[used++] = '/';
            memcpy(r->real + used, name, n + 1); used += n;
            judge(&r->trust, &st, fd);
            depth++; seen[depth].device = st.st_dev; seen[depth].inode = st.st_ino;
            close(directory); directory = fd;
            continue;
        }
        if (!last) outcome = ABSENT; /* As the system says of a name that follows a file. */
        else if (metadata && S_ISREG(st.st_mode)) {
            judge(&r->trust, &st, directory);
            r->st = st; outcome = REACHED;
        } else if (S_ISREG(st.st_mode)) {
            /* The type was looked at before opening; what is opened now must still be that file. */
            struct stat now;
            int file = openat(directory, name, READ);
            if (file < 0) outcome = errno == ELOOP ? REFUSED : missing();
            else if (fstat(file, &now) || !S_ISREG(now.st_mode) || now.st_dev != st.st_dev || now.st_ino != st.st_ino ||
                used + (used > 1) + n > MW_PATH) close(file);
            else {
                int flags = fcntl(file, F_GETFL);
                if (flags >= 0) fcntl(file, F_SETFL, flags & ~O_NONBLOCK);
                if (used > 1) r->real[used++] = '/';
                memcpy(r->real + used, name, n + 1);
                judge(&r->trust, &now, file);
                r->fd = file; r->st = now; outcome = REACHED;
            }
        }
        if (fd >= 0) close(fd);
        break;
    }
    close(directory);
    return outcome;
}

static int walk(const char *path, reached *r) { return inspect_path(path, r, 0); }

/* The resolver may follow aliases before reporting a path, and the index
 * may contain descriptions without a path at all. Restrict both to roots
 * whose section directories pass the same checks as their parents. For
 * index descriptions require that the pages and index files also qualify.
 * A rejection leaves exact resolution available where the loader can
 * still check individual files. Never invoke the viewer with an empty -M,
 * which would add the default directories back on some systems. */
static int trusted_tree(const char *path, int trust, int index, const char *alias, unsigned depth, unsigned *budget) {
    reached r;
    if (inspect_path(path, &r, 1) != REACHED || r.trust > trust) return 0;
    if (!S_ISDIR(r.st.st_mode)) return depth != 0;
    /* A sticky parent is fine while walking to a directory the user owns.
     * As a manual directory itself it would still allow new entries. */
    if (mw_trust_of((mode_t)(r.st.st_mode & ~(mode_t)S_ISVTX), r.st.st_uid, r.st.st_gid, geteuid()) > trust) return 0;
    if (depth && !index && !alias) return 1;
    if (depth >= 4) return 0;
    DIR *dir = opendir(path);
    if (!dir) return 0;
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { if (errno) ok = 0; break; }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (!*budget) { ok = 0; break; }
        (*budget)--;
        if (!depth && strncmp(name, "man", 3) && strncmp(name, "cat", 3) &&
            (!index || (strncmp(name, "whatis", 6) && strncmp(name, "index.", 6)))) continue;
        if (depth && alias && (strncmp(name, alias, strlen(alias)) || name[strlen(alias)] != '.')) continue;
        struct stat st;
        if (fstatat(dirfd(dir), name, &st, AT_SYMLINK_NOFOLLOW) ||
            mw_trust_of(st.st_mode, st.st_uid, st.st_gid, geteuid()) > trust) { ok = 0; break; }
        if (S_ISREG(st.st_mode)) continue;
        /* Packagers sometimes leave aliases for optional pages next to
         * them. A missing sibling contributes no text. Check this without
         * following a link into a directory with different permissions. */
        if (index && depth && S_ISLNK(st.st_mode)) {
            char target[NAME_BYTES + 1];
            ssize_t length = readlinkat(dirfd(dir), name, target, sizeof(target));
            if (length > 0 && (size_t)length < sizeof(target) && !memchr(target, '/', (size_t)length)) {
                target[length] = 0;
                if (fstatat(dirfd(dir), target, &st, AT_SYMLINK_NOFOLLOW) && errno == ENOENT) continue;
            }
        }
        char child[MW_PATH + 1];
        int n = snprintf(child, sizeof(child), "%s/%s", path, name);
        if (n < 0 || (size_t)n >= sizeof(child) || !trusted_tree(child, trust, index, alias, depth + 1, budget)) { ok = 0; break; }
    }
    closedir(dir);
    return ok;
}
int mw_trusted_roots(mw_roots *roots) {
    size_t used = 0;
    unsigned budget = 400000;
    for (const char *p = roots->path ? roots->path : ""; *p; p += *p == ':') {
        size_t n = strcspn(p, ":");
        if (n > 1 && n <= MW_PATH && *p == '/') {
            char path[MW_PATH + 1];
            memcpy(path, p, n); path[n] = 0;
            if (!strpbrk(path, "\n\r") && trusted_tree(path, roots->trust, roots->index, NULL, 0, &budget)) {
                /* Some viewers replace a first-line .so stub with its target.
                 * Never let the target's trust conceal an untrusted alias. */
                if (roots->alias && !trusted_tree(path, roots->trust, 0, roots->alias, 0, &budget)) return 0;
                if (used + (used != 0) + n > MW_SOURCE) return 0;
                if (used) roots->filtered[used++] = ':';
                memcpy(roots->filtered + used, path, n); used += n;
            }
        }
        p += n;
    }
    roots->filtered[used] = 0;
    return used != 0;
}

/* Why a manual was not loaded. The loader reports the number; the server
 * holds the words, so that no sentence comes from the process that read the
 * files. A text that starts in lower case follows the file it is about. */
enum {
    LOAD_NONE, LOAD_SUBSECTION, LOAD_GONE, LOAD_NAME, LOAD_FILE, LOAD_OUTSIDE, LOAD_INCLUDE, LOAD_LARGE,
    LOAD_UNREADABLE, LOAD_PACKED, LOAD_PROGRAM, LOAD_STORAGE, LOAD_TRUST, LOAD_FAILURES
};
static const struct { const char *code, *text; } failures[LOAD_FAILURES] = {
    [LOAD_NONE] = {"backend_error", "None of the files that man -w named for this topic is a regular file."},
    [LOAD_SUBSECTION] = {"not_found", "No installed manual matched the requested subsection."},
    [LOAD_GONE] = {"not_found", "was not there when it was read."},
    [LOAD_NAME] = {"unsafe_source", "was not read: its path has control characters, characters a reader would not see as "
        "written, or shell punctuation in its last two names. " REFUSAL},
    [LOAD_FILE] = {"unsafe_source", "was not read: it is not a regular file, or its path has too many links or changed "
        "while it was followed. " REFUSAL},
    [LOAD_OUTSIDE] = {"unsafe_source", "was not read: it is outside the man<section> directories, and either its text is "
        "not a manual's or a user other than root and the one running this server could have put it there. " REFUSAL},
    [LOAD_INCLUDE] = {"unsafe_source", "The manual for this topic was not formatted: it includes a file by a name that is "
        "not a plain relative one such as man3/printf.3, or from outside the man<section> directories beside it. " REFUSAL},
    [LOAD_LARGE] = {"source_too_large", "The manual for this topic was not formatted: one of its files is larger than 8 MiB, "
        "or it and the files it includes come to more than 64 files, 8 levels of inclusion, 32 MiB, or paths too long to list."},
    [LOAD_UNREADABLE] = {"backend_error", "could not be read: permission was denied or reading failed."},
    [LOAD_PACKED] = {"backend_error", "could not be decompressed."},
    [LOAD_PROGRAM] = {"backend_error", "cannot be decompressed here: this host has no program for that format in /usr/bin or /bin."},
    [LOAD_TRUST] = {"untrusted_source", "The manual for this topic was not read: a source is less trusted than this "
        "server permits (see --source-trust). " REFUSAL},
    [LOAD_STORAGE] = {"storage_error", "Temporary manual storage failed; no partial page was cached."},
};

/* Compressed files are known by how they begin, never by their names, and
 * are decompressed by the system's own programs. Apple's gzip also reads
 * bzip2, xz and lzip, for which macOS ships no program of their own. An LZMA
 * file has no signature: it begins with its settings, which are these three
 * bytes for the usual ones, and no manual's text has a zero byte there. */
#ifdef __APPLE__
#define ALSO "/usr/bin/gzip"
#else
#define ALSO NULL
#endif
typedef struct { const char *name; unsigned char magic[6]; size_t size; const char *programs[3]; } packing;
static const packing packings[] = {
    {"gzip", {0x1f, 0x8b}, 2, {"/usr/bin/gzip", "/bin/gzip", NULL}},
    {"compress", {0x1f, 0x9d}, 2, {"/usr/bin/gzip", "/bin/gzip", NULL}},
    {"bzip2", {'B', 'Z', 'h'}, 3, {"/usr/bin/bzip2", "/bin/bzip2", ALSO}},
    {"xz", {0xfd, '7', 'z', 'X', 'Z', 0}, 6, {"/usr/bin/xz", "/bin/xz", ALSO}},
    {"zstd", {0x28, 0xb5, 0x2f, 0xfd}, 4, {"/usr/bin/zstd", "/bin/zstd", NULL}},
    {"lzip", {'L', 'Z', 'I', 'P'}, 4, {"/usr/bin/lzip", "/bin/lzip", ALSO}},
    {"lzma", {0x5d, 0, 0}, 3, {"/usr/bin/xz", "/bin/xz", "/usr/bin/lzma"}},
};
#define PACKINGS (sizeof(packings) / sizeof(packings[0]))

/* Runs the program for FORMAT over the stored bytes: a fixed path, fixed
 * arguments and environment, no shell, and in this process's group, so that
 * the lookup's deadline stops it too. PLAIN's limit bounds what it may write.
 * Returns 0, or why it failed. */
static int unpack(const packing *format, const mw_buffer *stored, mw_buffer *plain) {
    const char *program = NULL;
    int in[2], out[2], result = -1, status = 0;
    size_t sent = 0;
    for (size_t i = 0; i < 3 && format->programs[i] && !program; i++)
        if (!access(format->programs[i], X_OK)) program = format->programs[i];
    if (!program) return LOAD_PROGRAM;
    if (pipe(in)) return LOAD_PACKED;
    if (pipe(out)) { close(in[0]); close(in[1]); return LOAD_PACKED; }
    /* The program may stop reading before everything was written to it. */
    struct sigaction ignored = {0}, before;
    ignored.sa_handler = SIG_IGN; sigemptyset(&ignored.sa_mask);
    sigaction(SIGPIPE, &ignored, &before);
    pid_t pid = fork();
    if (!pid) {
        struct sigaction usual = {0};
        usual.sa_handler = SIG_DFL; sigemptyset(&usual.sa_mask); sigaction(SIGPIPE, &usual, NULL);
        int silent = open("/dev/null", O_WRONLY);
        if (silent < 0 || dup2(in[0], 0) < 0 || dup2(out[1], 1) < 0 || dup2(silent, 2) < 0 || !mw_descriptors_close(-1)) _exit(126);
        char *const argv[] = {(char *)program, "-dc", NULL};
        char *const env[] = {"PATH=/usr/bin:/bin", "LANG=C", "LC_ALL=C", NULL};
        execve(program, argv, env);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    if (pid < 0 || fcntl(in[1], F_SETFL, O_NONBLOCK)) result = LOAD_PACKED;
    while (result < 0) {
        struct pollfd fds[2] = {{out[0], POLLIN, 0}, {in[1], POLLOUT, 0}};
        char chunk[65536];
        if (poll(fds, 2, -1) < 0) { if (errno != EINTR) result = LOAD_PACKED; continue; }
        if (fds[1].revents) {
            ssize_t n = sent < stored->size ? write(in[1], stored->data + sent, stored->size - sent) : 0;
            if (n > 0) sent += (size_t)n;
            if (sent == stored->size || (n < 0 && errno != EAGAIN && errno != EINTR)) { close(in[1]); in[1] = -1; }
        }
        if (fds[0].revents) {
            ssize_t n = read(out[0], chunk, sizeof(chunk));
            if (n > 0) { if (!mw_append(plain, chunk, (size_t)n)) result = LOAD_LARGE; }
            else if (!n) result = 0;
            else if (errno != EINTR && errno != EAGAIN) result = LOAD_PACKED;
        }
    }
    if (in[1] >= 0) close(in[1]);
    close(out[0]);
    if (pid > 0) {
        if (result) kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        if (!result && !(WIFEXITED(status) && !WEXITSTATUS(status))) result = LOAD_PACKED;
    }
    sigaction(SIGPIPE, &before, NULL);
    return result;
}

/* One manual being put together: its own file, then the files it includes. */
typedef struct {
    int out;                    /* Where the text goes. */
    int allowed;                /* Least trusted input allowed before reading any bytes. */
    int trust, failure, format; /* The least trusted file so far; why loading stopped, or -1. */
    char name[NAME_BYTES + 1];  /* The include a failure is about. */
    uint64_t stored, text, written;
    size_t files, listed;       /* Includes read, and the bytes of their paths. */
    char last;                  /* The last byte written. */
    mw_source *source;
    char buffer[65536]; size_t pending;
} assembly;

static int stop(assembly *a, int failure, const char *include) {
    if (a->failure < 0) { a->failure = failure; snprintf(a->name, sizeof(a->name), "%s", include ? include : ""); }
    return -1;
}
static int flush(assembly *a) {
    for (size_t sent = 0; sent < a->pending;) {
        ssize_t n = write(a->out, a->buffer + sent, a->pending - sent);
        if (n < 0 && errno != EINTR) return stop(a, LOAD_STORAGE, NULL);
        if (n > 0) sent += (size_t)n;
    }
    a->pending = 0;
    return 0;
}
static int put(assembly *a, const char *data, size_t size) {
    if (size > MW_SOURCE_TEXT - a->written) return stop(a, LOAD_LARGE, NULL);
    a->written += size;
    if (size) a->last = data[size - 1];
    while (size) {
        size_t n = sizeof(a->buffer) - a->pending < size ? sizeof(a->buffer) - a->pending : size;
        memcpy(a->buffer + a->pending, data, n); a->pending += n; data += n; size -= n;
        if (a->pending == sizeof(a->buffer) && flush(a) < 0) return -1;
    }
    return 0;
}
static int blank(char c) { return c == ' ' || c == '\t'; }
/* Whether text has a line only a manual source has: the request that sets
 * its title, .TH in man(7) and .Dd in mdoc(7). */
static int manual_text(const char *text, size_t size) {
    for (const char *line = text, *end = text + size; line < end;) {
        const char *newline = memchr(line, '\n', (size_t)(end - line)), *stop_at = newline ? newline : end, *p = line;
        if (p < stop_at && (*p == '.' || *p == '\'')) {
            for (p++; p < stop_at && blank(*p); p++) {}
            if (stop_at - p >= 2 && (!memcmp(p, "TH", 2) || !memcmp(p, "Dd", 2)) && (p + 2 == stop_at || blank(p[2]))) return 1;
        }
        line = newline ? newline + 1 : end;
    }
    return 0;
}
/* A line that prints nothing: blank, an empty request or a comment. */
static int silent(const char *line, const char *stop_at) {
    const char *p = line;
    if (p < stop_at && (*p == '.' || *p == '\'')) {
        for (p++; p < stop_at && blank(*p); p++) {}
        if (stop_at - p >= 2 && *p == '\\' && (p[1] == '"' || p[1] == '#')) return 1;
    }
    while (p < stop_at && (blank(*p) || *p == '\r')) p++;
    return p == stop_at;
}
/* The name in an include request, or NULL for any other line: a control
 * character, blanks, "so", blanks and a first word. man-db's own include
 * step also takes ".sox" for an include of x, and would then read an absolute
 * name itself, so where it formats the page that spelling is an include here
 * too; mandoc reads it as a request named sox.
 *
 * Nothing else that makes a formatter read a file is looked for: .mso, .nx,
 * .cf, .trf and .psbb, and includes built from strings or inside conditionals,
 * are left to the formatter. It stands in a directory that holds nothing, so
 * a relative name finds no file; mandoc refuses the rest. groff still honours
 * an absolute name in those requests, and only confining the formatter
 * process can take that away. */
#ifdef __APPLE__
#define ATTACHED 0
#else
#define ATTACHED 1
#endif
static const char *include_name(const char *line, const char *stop_at, size_t *length) {
    const char *p = line;
    if (stop_at > line && stop_at[-1] == '\r') stop_at--;
    if (p == stop_at || (*p != '.' && *p != '\'')) return NULL;
    for (p++; p < stop_at && blank(*p); p++) {}
    if (stop_at - p < 2 || p[0] != 's' || p[1] != 'o') return NULL;
    const char *name = p + 2, *end;
    while (name < stop_at && blank(*name)) name++;
    if (name == stop_at || (name == p + 2 && !(ATTACHED && *line == '.' && p == line + 1))) return NULL;
    for (end = name; end < stop_at && !blank(*end); end++) {}
    *length = (size_t)(end - name);
    return name;
}
/* An include may name FILE or DIRECTORY/FILE, relative and in plain
 * characters: groff would read an absolute name, and ".." leads anywhere. */
static int include_plain(const char *name, size_t length) {
    char path[NAME_BYTES + 2] = "/";
    const char *slash = memchr(name, '/', length);
    size_t first = slash ? (size_t)(slash - name) : length, second = slash ? length - first - 1 : 1;
    if (!length || length > NAME_BYTES || !first || !second || (slash && memchr(slash + 1, '/', second))) return 0;
    if ((first <= 2 && !strncmp(name, "..", first)) || (slash && second <= 2 && !strncmp(slash + 1, "..", second))) return 0;
    memcpy(path + 1, name, length);
    return mw_source_plain(path, length + 1);
}

static int emit(assembly *a, const char *named, unsigned depth, const char *include);
/* Replaces one include request by the file it names. From a file in
 * ROOT/man<section>, a name is looked for as ROOT/man<section>/FILE and
 * nowhere else: under the root of the page that asks, so that another manual
 * directory cannot answer for it, and in a section directory, so that a page
 * cannot pull in a file that is no manual. A file outside the manual
 * directories may include only from its own directory. A compressed file
 * stands in for a name that does not exist. */
static int include(assembly *a, const char *from, const char *name, unsigned depth) {
    static const char *const packed[] = {"", ".gz", ".bz2", ".xz", ".zst", ".Z", ".lzma", ".lz"};
    char path[MW_PATH + 1];
    size_t whole = strlen(from), root = mw_source_root(from, whole), directory = whole, length = strlen(name);
    const char *slash = strchr(name, '/');
    if (!include_plain(name, length)) return stop(a, LOAD_INCLUDE, NULL);
    if (depth >= MW_INCLUDE_DEPTH || a->files >= MW_INCLUDES) return stop(a, LOAD_LARGE, NULL);
    while (from[directory - 1] != '/') directory--;
    if (slash) {
        if (!root || !mw_section_directory(name, (size_t)(slash - name))) return stop(a, LOAD_INCLUDE, NULL);
        directory = root > 1 ? root + 1 : 1;
    }
    for (size_t i = 0; i < sizeof(packed) / sizeof(packed[0]); i++) {
        int size = snprintf(path, sizeof(path), "%.*s%s%s", (int)directory, from, name, packed[i]);
        if (size < 0 || (size_t)size >= sizeof(path)) return stop(a, LOAD_INCLUDE, NULL);
        int outcome = emit(a, path, depth + 1, name);
        if (outcome != ABSENT) return outcome;
    }
    return stop(a, LOAD_GONE, name);
}
/* Walks to the file a named path leads to, reads it once, and checks it:
 * the bytes that are hashed are the bytes whose text is used. */
static int take(assembly *a, const char *named, const char *include_as, mw_buffer *text) {
    reached r;
    mw_buffer stored = {.limit = MW_SOURCE_FILE};
    mw_sha256 hash;
    char digest[65];
    const packing *format = NULL;
    size_t length = strlen(named);
    if (!mw_source_plain(named, length)) return stop(a, LOAD_NAME, include_as);
    int outcome = walk(named, &r), unread = 0;
    if (outcome == ABSENT) return ABSENT;
    if (outcome != REACHED) return stop(a, outcome == FAILED ? LOAD_UNREADABLE : LOAD_FILE, include_as);
    if (r.trust > a->allowed) { close(r.fd); return stop(a, LOAD_TRUST, NULL); }
    /* The file may grow after its size was read, so the limit holds while reading too. */
    if ((uint64_t)r.st.st_size > MW_SOURCE_FILE) unread = 1;
    while (!unread) {
        char chunk[65536];
        ssize_t n = read(r.fd, chunk, sizeof(chunk));
        if (n > 0) { if (!mw_append(&stored, chunk, (size_t)n)) unread = 1; }
        else if (!n) break;
        else if (errno != EINTR) unread = -1;
    }
    close(r.fd);
    a->stored += stored.size;
    if (unread || a->stored > MW_SOURCE_TEXT) {
        mw_buffer_free(&stored);
        return stop(a, unread < 0 ? LOAD_UNREADABLE : LOAD_LARGE, include_as);
    }
    if (!mw_source_plain(r.real, strlen(r.real))) { mw_buffer_free(&stored); return stop(a, LOAD_NAME, include_as); }
    mw_sha256_init(&hash); mw_sha256_update(&hash, stored.data ? stored.data : "", stored.size); mw_sha256_final(&hash, digest);
    uint64_t bytes = stored.size;
    for (size_t i = 0; stored.data && i < PACKINGS && !format; i++)
        if (stored.size >= packings[i].size && !memcmp(stored.data, packings[i].magic, packings[i].size)) format = &packings[i];
    if (format) {
        text->limit = (size_t)(MW_SOURCE_TEXT - a->text);
        int failed = unpack(format, &stored, text);
        mw_buffer_free(&stored);
        if (failed) { a->format = (int)(format - packings); return stop(a, failed, include_as); }
    } else *text = stored;
    a->text += text->size;
    if (a->text > MW_SOURCE_TEXT) return stop(a, LOAD_LARGE, include_as);
    /* A link may lead out of the manual directories, as Homebrew's own page
     * does, and man-db names the file such a link leads to and not the link.
     * A file that is in no man<section> directory is read only when nobody
     * but root and this user could have led there, and when it is a manual
     * by what it says: its name and suffix prove nothing. Files that are in
     * a manual directory are not held to that, because many of them only
     * include another page or set their title through a macro. */
    if (!mw_source_root(r.real, strlen(r.real)) &&
        (r.trust == MW_TRUST_SHARED || !manual_text(text->data ? text->data : "", text->size))) return stop(a, LOAD_OUTSIDE, include_as);
    if (r.trust > a->trust) a->trust = r.trust;
    mw_source *s = a->source;
    if (!include_as) {
        s->real = mw_copy(r.real); memcpy(s->sha256, digest, sizeof(digest));
        int64_t modified = (int64_t)r.st.st_mtime; /* Whatever its owner set it to. */
        s->bytes = bytes; s->modified = modified > TIME_LIMIT ? TIME_LIMIT : modified < -TIME_LIMIT ? -TIME_LIMIT : modified;
        return 0;
    }
    a->files++;
    for (size_t i = 0; i < s->include_count; i++)
        if (!strcmp(s->includes[i].path, named) && !strcmp(s->includes[i].sha256, digest)) return 0;
    /* The list is part of every result, which has a size limit of its own. */
    if ((a->listed += length) > MW_INCLUDE_PATHS) return stop(a, LOAD_LARGE, include_as);
    if (!s->includes) s->includes = mw_alloc(MW_INCLUDES * sizeof(*s->includes));
    s->includes[s->include_count].path = mw_copy(named);
    memcpy(s->includes[s->include_count++].sha256, digest, sizeof(digest));
    return 0;
}
/* Writes the text of one file, with the text of each file it includes in
 * place of the request. Comments and blank lines before a first include are
 * left out while nothing has been written, so that the included page's first
 * line leads the text: man-db reads there which preprocessors a page needs. */
static int emit(assembly *a, const char *named, unsigned depth, const char *include_as) {
    mw_buffer text = {0};
    int outcome = take(a, named, include_as, &text), quiet = 1;
    const char *from = text.data ? text.data : "", *end = from + text.size;
    for (const char *line = from; !outcome && line < end;) {
        const char *newline = memchr(line, '\n', (size_t)(end - line)), *stop_at = newline ? newline : end;
        const char *next = newline ? newline + 1 : end;
        char word[NAME_BYTES + 1];
        size_t n = 0;
        const char *name = include_name(line, stop_at, &n);
        if (!name) { if (quiet && !silent(line, stop_at)) quiet = 0; line = next; continue; }
        if (!(quiet && !a->written) && put(a, from, (size_t)(line - from)) < 0) { outcome = -1; break; }
        from = line = next;
        if (n > NAME_BYTES || memchr(name, '\0', n)) { outcome = stop(a, LOAD_INCLUDE, NULL); break; }
        memcpy(word, name, n); word[n] = '\0';
        uint64_t before = a->written;
        outcome = include(a, named, word, depth);
        /* The text after an include starts on a line of its own. */
        if (!outcome && a->written > before && a->last != '\n') outcome = put(a, "\n", 1);
    }
    if (!outcome) outcome = put(a, from, (size_t)(end - from));
    mw_buffer_free(&text);
    return outcome;
}

static char *report_text(const assembly *a, const char *usable, size_t chosen, const mw_source *source) {
    cJSON *report = cJSON_CreateObject();
    mw_str(report, "usable", usable);
    if (a->failure >= 0) {
        mw_num(report, "failure", a->failure);
        if (*a->name) mw_str(report, "name", a->name);
        if (a->format >= 0) mw_num(report, "format", a->format);
    } else {
        cJSON *includes = cJSON_CreateArray();
        mw_num(report, "chosen", (double)chosen); mw_str(report, "real", source->real); mw_str(report, "sha256", source->sha256);
        mw_num(report, "bytes", (double)source->bytes); mw_num(report, "modified", (double)source->modified);
        mw_num(report, "trust", a->trust); mw_add(report, "includes", includes);
        for (size_t i = 0; i < source->include_count; i++) {
            cJSON *one = cJSON_CreateObject();
            mw_str(one, "source", source->includes[i].path); mw_str(one, "sha256", source->includes[i].sha256);
            mw_push(includes, one);
        }
    }
    char *text = cJSON_PrintUnformatted(report);
    if (!text) mw_fatal("out of memory");
    cJSON_Delete(report);
    return text;
}
/* Candidates are one path per line. */
static int candidate(const char **at, const char **line, size_t *length) {
    while (**at == '\n') (*at)++;
    if (!**at) return 0;
    *line = *at; *length = strcspn(*at, "\n"); *at += *length;
    return 1;
}
/* Chooses the manual among the viewer's candidates, loads it, and reports
 * what was read. The first candidate that is a regular file is the one a
 * viewer formats; with a subsection, the first whose section is exactly that.
 * A candidate that is not a regular file is left out, so that a stray entry
 * in another section does not hide the manual. */
char *mw_source_load(const mw_load *load) {
    const char *at = load->candidates, *line, *chosen = NULL;
    size_t length, count = 0, lines = 0, index = 0;
    char path[MW_PATH + 1], section[17];
    mw_source source = {0};
    assembly *a = mw_alloc(sizeof(*a));
    a->out = load->text; a->allowed = load->trust; a->failure = a->format = -1; a->source = &source;
    while (candidate(&at, &line, &length)) lines++;
    char *usable = mw_alloc(lines + 1);
    for (at = load->candidates; candidate(&at, &line, &length); count++) {
        struct stat st;
        usable[count] = '0';
        if (*line != '/' || length > MW_PATH) continue;
        memcpy(path, line, length); path[length] = '\0';
        if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
        if (!chosen && (!load->subsection || !*load->subsection ||
            (mw_source_section(line, length, section) && !strcmp(section, load->subsection)))) {
            chosen = line; index = count; /* take() checks this path and its includes. */
        } else if (load->trust < MW_TRUST_SHARED) {
            /* Search and other_sections use these names, too. Do not list
             * alternatives on the strength of the selected file's trust. */
            reached other;
            if (!mw_source_plain(path, length) || walk(path, &other) != REACHED) continue;
            close(other.fd);
            if (other.trust > load->trust || !mw_source_plain(other.real, strlen(other.real))) continue;
        }
        usable[count] = '1';
    }
    if (!strchr(usable, '1')) stop(a, LOAD_NONE, NULL);
    else if (!chosen) stop(a, LOAD_SUBSECTION, NULL);
    else {
        length = strcspn(chosen, "\n");
        memcpy(path, chosen, length); path[length] = '\0';
        if (emit(a, path, 0, NULL) == ABSENT) stop(a, LOAD_GONE, NULL);
        else if (a->failure < 0) flush(a);
    }
    char *text = report_text(a, usable, index, &source);
    /* The server reads no more than this. The bounds on what is listed keep a report well below it. */
    if (strlen(text) > MW_INPUT) {
        free(text); a->failure = LOAD_LARGE; a->format = -1; *a->name = '\0';
        text = report_text(a, usable, index, &source);
    }
    mw_source_free(&source); free(usable); free(a);
    return text;
}
int mw_source_work(void *load) {
    char *report = mw_source_load(load);
    size_t size = strlen(report), sent = 0;
    while (sent < size) {
        ssize_t n = write(1, report + sent, size - sent);
        if (n < 0 && errno != EINTR) break;
        if (n > 0) sent += (size_t)n;
    }
    free(report);
    return sent == size ? 0 : 1;
}

static int digest_text(const char *text) {
    return text && strlen(text) == 64 && strspn(text, "0123456789abcdef") == 64;
}
/* The loader read files this process does not trust, so its report is taken
 * as input like any other: every member is checked, and the words of an
 * error come from the table above. */
const char *mw_source_report(const char *report, size_t size, const char *candidates, mw_source *source, char **usable,
    char *message, size_t capacity) {
    static const char *const members[] = {"usable", "failure", "name", "format", "chosen", "real", "sha256", "bytes",
        "modified", "trust", "includes", NULL};
    static const char *const entry[] = {"source", "sha256", NULL};
    const char *at = candidates, *line, *chosen_line = NULL, *code = "backend_error";
    size_t length, lines = 0, chosen_length = 0, kept = 0;
    long long failure = 0, format = -1, chosen = 0, bytes = 0, modified = 0, trust = 0;
    cJSON *root = mw_parse(report, size);
    const char *flags = mw_string(mw_get(root, "usable")), *name = mw_string(mw_get(root, "name"));
    const char *real = mw_string(mw_get(root, "real")), *digest = mw_string(mw_get(root, "sha256"));
    const cJSON *includes = mw_get(root, "includes");
    memset(source, 0, sizeof(*source)); *usable = NULL;
    snprintf(message, capacity, "The manual file for this topic could not be read: its loader gave no report that can be used.");
    while (candidate(&at, &line, &length)) lines++;
    int ok = cJSON_IsObject(root) && mw_keys(root, members) && flags && strlen(flags) == lines && strspn(flags, "01") == lines;
    if (ok && mw_get(root, "failure")) {
        if (mw_integer(mw_get(root, "failure"), 0, LOAD_FAILURES - 1, &failure) && (!mw_get(root, "name") || (name && include_plain(name, strlen(name)))) &&
            (!mw_get(root, "format") || mw_integer(mw_get(root, "format"), 0, (long long)PACKINGS - 1, &format))) {
            const char *text = failures[failure].text;
            code = failures[failure].code;
            if (*text >= 'A' && *text <= 'Z') snprintf(message, capacity, "%s", text);
            else snprintf(message, capacity, "%s%s%s%s%s %s", name ? "The file this manual includes as " : "The manual file for this topic",
                name ? name : "", format >= 0 ? " is compressed with " : "", format >= 0 ? packings[format].name : "",
                format >= 0 ? " and" : "", text);
        }
        cJSON_Delete(root);
        return code;
    }
    ok = ok && mw_integer(mw_get(root, "chosen"), 0, (long long)lines - 1, &chosen) && flags[chosen] == '1' &&
        real && mw_source_plain(real, strlen(real)) && digest_text(digest) &&
        mw_integer(mw_get(root, "bytes"), 0, MW_SOURCE_FILE, &bytes) &&
        mw_integer(mw_get(root, "modified"), -TIME_LIMIT, TIME_LIMIT, &modified) &&
        mw_integer(mw_get(root, "trust"), MW_TRUST_SYSTEM, MW_TRUST_SHARED, &trust) &&
        cJSON_IsArray(includes) && cJSON_GetArraySize(includes) <= (int)MW_INCLUDES;
    for (const cJSON *one = ok ? includes->child : NULL; one && ok; one = one->next) {
        const char *path = mw_string(mw_get(one, "source"));
        ok = cJSON_IsObject(one) && mw_keys(one, entry) && path && mw_source_plain(path, strlen(path)) && digest_text(mw_string(mw_get(one, "sha256")));
    }
    if (!ok) { cJSON_Delete(root); return code; }
    char *list = mw_alloc(strlen(candidates) + 2);
    at = candidates;
    for (size_t i = 0; candidate(&at, &line, &length); i++) {
        if ((long long)i == chosen) { chosen_line = line; chosen_length = length; }
        if (flags[i] != '1') continue;
        if (kept) list[kept++] = '\n';
        memcpy(list + kept, line, length); kept += length;
    }
    if (!chosen_line || !mw_source_plain(chosen_line, chosen_length)) {
        free(list); cJSON_Delete(root); return code;
    }
    size_t prefix = mw_source_root(chosen_line, chosen_length);
    source->path = mw_alloc(chosen_length + 1); memcpy(source->path, chosen_line, chosen_length);
    source->root = mw_alloc(prefix + 1); memcpy(source->root, chosen_line, prefix);
    source->real = mw_copy(real); memcpy(source->sha256, digest, 65);
    source->bytes = (uint64_t)bytes; source->modified = (int64_t)modified; source->trust = (int)trust;
    if (includes->child) source->includes = mw_alloc(MW_INCLUDES * sizeof(*source->includes));
    for (const cJSON *one = includes->child; one; one = one->next) {
        source->includes[source->include_count].path = mw_copy(mw_string(mw_get(one, "source")));
        memcpy(source->includes[source->include_count++].sha256, mw_string(mw_get(one, "sha256")), 65);
    }
    *usable = list;
    cJSON_Delete(root);
    return NULL;
}
void mw_source_free(mw_source *source) {
    for (size_t i = 0; i < source->include_count; i++) free(source->includes[i].path);
    free(source->includes); free(source->path); free(source->root); free(source->real); memset(source, 0, sizeof(*source));
}

/* O_PATH is a GNU name in the C library's headers. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "sandbox.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__) && defined(__has_include)
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#if defined(__NR_landlock_create_ruleset) && defined(__NR_landlock_add_rule) && defined(__NR_landlock_restrict_self)
#define MW_LANDLOCK 1
#endif
#endif
#endif

/* Viewer processes run inside the operating system's sandbox.
 *
 * full    No network, no file writes, and file contents only where manuals
 *         and the system's own files live.
 * writes  No network and no file writes; any file can still be read.
 * none    Nothing is denied.
 *
 * macOS (Seatbelt): every socket and every file write is denied. The
 * formatter at full reads its standard input only. The loader gets the manual
 * roots, individual resolved links, and decompression programs. The viewer that searches and resolves is a shell
 * script that reads much of the system, so writes is the most it gets, with
 * the few writes the script itself needs. Where the viewer still works
 * without them, system services, signals to other processes and, for the
 * formatter, starting any program are denied as well.
 *
 * Linux (Landlock): what a level denies grows with the kernel. Every kernel
 * with Landlock denies creating, writing, removing and renaming files, except
 * writing to /dev/null. Truncation is denied from ABI 3, TCP from ABI 4,
 * ioctl on devices from ABI 5, signals and abstract sockets that leave the
 * sandbox from ABI 6, and later rights where the build's headers name them.
 * Landlock cannot deny changes to file modes, owners or times. At full, the
 * formatter sees only the programs and system files needed to format stdin.
 * A loader can read manual roots and resolved candidates, including links.
 * A resolver may need broader access on systems that install pages by link.
 *
 * Before the first viewer runs, each level is tried, strongest first, on a
 * page the server writes for the purpose. A level counts when it could be
 * applied, refused what it should refuse, and the viewer still worked. Every
 * later child applies exactly what was chosen for it, or does not run.
 *
 * What a child gets depends on its role alone (MW_ROLE_*): each role has a
 * strongest level on each system, rules of its own, and a self-test. A child
 * whose role has no rules does not run. */

#define TOPIC "manwise-selftest"
#define MARK "manwisesandboxselftest" /* One word, so no formatter breaks or styles it. */
#define SELECTION_MS (3 * MW_SANDBOX_ATTEMPT_MS) /* All self-test runs together. */
#define TEXT 256
/* A viewer writes its page to a pipe, which no file size limit touches. To a
 * file it writes at most a few bytes of here-document (the macOS script) or,
 * unsandboxed and where it owns one, an index cache of a few megabytes. 64 MiB
 * is never in the way and stops a runaway write from filling the disk with
 * one file. */
#define FILE_BYTES ((rlim_t)64 << 20)
/* man-db's longest pipeline holds two descriptors a stage, under twenty in
 * all; the macOS script and mandoc hold fewer. */
#define OPEN_FILES ((rlim_t)64)

static struct {
    int chosen, mode, timed_out;
    double suspended_ms;
    int level[MW_ROLES], further[MW_ROLES]; /* further: what a system denies beyond the level (macOS). */
    char reason[MW_ROLES][TEXT];  /* Why a level is not full. */
    char detail[MW_ROLES][TEXT];  /* What the viewer said when the level above failed. */
    char without[MW_ROLES][TEXT]; /* Why the further denials are not in use. */
    int abi;                   /* Landlock ABI of the running kernel. */
    char *manual;              /* The host's own manual path, colon-separated. */
    const char *deny_write, *deny_read; /* During a self-test: what a child must be refused. */
    char directory[MW_PATH + 1];        /* The self-test directory, while it exists. */
} box;

static const char *level_name(int level) {
    return level == MW_SANDBOX_FULL ? "full" : level == MW_SANDBOX_WRITES ? "writes" : "none";
}
int mw_sandbox_mode(const char *name, int *mode) {
    static const char *const names[] = {"auto", "require", "off"};
    for (int i = 0; i < 3; i++) if (!strcmp(name, names[i])) { *mode = i; return 1; }
    return 0;
}
/* One printable line of what a child wrote, for a message an operator reads:
 * the reason it gave for not running the viewer, or else its first line. */
static void first_line(const char *text, char *line, size_t size) {
    const char *own = !strncmp(text, "sandbox: ", 9) ? text : strstr(text, "\nsandbox: ");
    size_t n = 0;
    if (own) text = own + (*own == '\n') + 9;
    for (; *text && *text != '\n' && n + 1 < size; text++) line[n++] = (unsigned char)*text < 32 || (unsigned char)*text > 126 ? '?' : *text;
    line[n] = '\0';
}
/* In a child: say why on the pipe the server reads. The caller then exits. */
static int refuse(const char *what, const char *why) {
    char line[384];
    int n = snprintf(line, sizeof(line), "sandbox: %s%s%s\n", what, why ? ": " : "", why ? why : "");
    size_t size = n < 0 ? 0 : (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    ssize_t written = write(2, line, size);
    (void)written;
    return 0;
}
/* Lowers a limit and never raises one: an inherited limit may be smaller. */
static void lower(struct rlimit *limit, rlim_t most) {
    if (limit->rlim_cur > most) limit->rlim_cur = most;
    if (limit->rlim_max > most) limit->rlim_max = most;
}
/* Whether PATH is in one of the colon-separated directories. */
static int beneath(const char *directories, const char *path) {
    size_t length = strlen(path);
    for (const char *p = directories ? directories : ""; *p; p += *p == ':') {
        size_t n = strcspn(p, ":");
        if (n && n <= length && !memcmp(path, p, n) && (n == 1 || n == length || path[n] == '/')) return 1;
        p += n;
    }
    return 0;
}

#if defined(__APPLE__)
#define MECHANISM "seatbelt"
#define FURTHER 1
/* The strongest level each role has here, and why that is not full. */
static const int strongest[MW_ROLES] = {[MW_ROLE_RESOLVER] = MW_SANDBOX_WRITES, [MW_ROLE_FORMATTER] = MW_SANDBOX_FULL, [MW_ROLE_LOADER] = MW_SANDBOX_FULL};
static const char *const limited[MW_ROLES] = {
    [MW_ROLE_RESOLVER] = "the viewer that finds manuals is a shell script that reads much of the system, so its reads are not limited"
};
/* The SDK declares these in <sandbox.h>, which has this project's header name
 * and so cannot be included here. Apple has marked them deprecated since
 * macOS 10.8 and still offers a plain program no other way to confine a child
 * it starts; the selection below is what notices if they ever stop working. */
int sandbox_init(const char *profile, uint64_t flags, char **errorbuf);
void sandbox_free_error(char *errorbuf);

#define BASE "(version 1)(allow default)(deny network*)(deny file-write*)"
/* /usr/bin/man is a shell script. It redirects to /dev/null; its shell keeps
 * here-documents in files named sh-thd-<number> in /private/tmp, after
 * checking that it may write to that directory; and a search has makewhatis
 * write to /dev/fd/1, its standard output. On macOS 26.5 each entry is needed
 * for `man -w` or `man -k` to work, and no other file can be made or changed. */
#define SCRIPT_WRITES \
    "(allow file-write-data (literal \"/dev/null\") (literal \"/dev/fd/1\") (literal \"/private/tmp\"))" \
    "(allow file-write-create file-write-unlink (regex #\"^/private/tmp/sh-thd-[0-9]+$\"))"
/* Metadata and directory traversal are still allowed. */
#define READS "(deny file-read-data (subpath \"/\"))(allow file-read-data (literal \"/\")"
/* (allow default) leaves a process free to ask a system service to act for it
 * outside the sandbox, to start a job, to open a driver, to signal the user's
 * other processes and to read their arguments and environment (the kernel
 * hands those out when either of two rules allows it). No viewer needs any
 * of that, and the formatter is one program that starts no other. These are
 * tried first; where a system's viewer does not work with them, the profile
 * above is used without them. */
#define SERVICES "(deny mach-lookup)(deny job-creation)(deny iokit-open)(deny signal)" \
    "(deny process-info-pidinfo)(deny sysctl-read (sysctl-name-regex #\"^kern\\.proc\"))"
/* The script's programs signal and inspect each other. One of them,
 * xcode-select, says where Xcode keeps manuals, from a cache in this user's
 * temporary directory, which it locates through one service when writes are
 * denied. Without that service it works the answer out again on every run
 * (0.4 s on macOS 26.5, by running xcodebuild) and turns to /tmp, which every
 * user can write to, for its cache. The base profile of Apple's own
 * sandboxed programs (system.sb) allows this lookup. */
#define TOGETHER "(allow signal process-info-pidinfo (target same-sandbox))" \
    "(allow mach-lookup (global-name \"com.apple.bsd.dirhelper\"))"
#define ALONE "(allow signal process-info-pidinfo (target self))(deny process-fork)(deny process-exec*)(allow process-exec"
static const char *const further_alone[] = {
    "system services", "signals to other processes", "other processes' arguments and environment", "starting any program", NULL
};
static const char *const further_together[] = {
    "system services, except the one that locates this user's cache directory", "signals to processes outside the sandbox",
    "the arguments and environment of processes outside the sandbox", NULL
};

typedef struct { char *text; size_t used, size; int bad; } profile;
static void add(profile *p, const char *text) {
    size_t n = strlen(text);
    if (p->bad || n >= p->size - p->used) { p->bad = 1; return; }
    memcpy(p->text + p->used, text, n + 1); p->used += n;
}
/* Quote profile strings even for names that came from the host itself. */
static void add_path(profile *p, const char *filter, const char *path, size_t length) {
    if (!length || length > MW_PATH || *path != '/' || (length == 1 && *filter == 's')) { p->bad = 1; return; }
    add(p, " ("); add(p, filter); add(p, " \"");
    for (size_t i = 0; i < length; i++) {
        char c[2] = {path[i], 0};
        if ((unsigned char)*c < 32 || *c == 127) { p->bad = 1; return; }
        if (*c == '"' || *c == '\\') add(p, "\\");
        add(p, c);
    }
    add(p, "\")");
}
/* What each role's profile adds to BASE. The resolver: the script's writes. */
static void resolver_rules(profile *p, int further) {
    add(p, SCRIPT_WRITES);
    if (further) { add(p, SERVICES); add(p, TOGETHER); }
}
/* Formatting from stdin needs no manual directory, even for a page
 * containing computed includes. */
static void formatter_rules(profile *p, int level, int further) {
    char resolved[PATH_MAX];
    if (level == MW_SANDBOX_FULL) { add(p, READS); add(p, ")"); }
    if (further) {
        add(p, SERVICES); add(p, ALONE);
        add_path(p, "literal", MW_FORMATTER, strlen(MW_FORMATTER));
        if (realpath(MW_FORMATTER, resolved) && strcmp(resolved, MW_FORMATTER)) add_path(p, "literal", resolved, strlen(resolved));
        add(p, ")");
    }
}
static void loader_rules(profile *p, int level, int further, const mw_child *child) {
    const char *roots = child->manpath ? child->manpath : box.manual;
    add(p, "(allow file-write-data (literal \"/dev/null\"))");
    if (level == MW_SANDBOX_FULL) {
        add(p, READS);
        add(p, " (literal \"/dev/fd\") (literal \"/dev/null\")");
        for (const char *at = roots ? roots : ""; *at; at += *at == ':') {
            size_t n = strcspn(at, ":");
            char path[MW_PATH + 1], real[PATH_MAX];
            if (n > MW_PATH) { p->bad = 1; return; }
            memcpy(path, at, n); path[n] = 0;
            if (realpath(path, real)) add_path(p, "subpath", real, strlen(real));
            at += n;
        }
        /* A page installed by link may live outside the manual tree. Name
         * only that file. Its contents and path are still checked by walk. */
        for (const char *at = child->candidates; at && *at; at += *at == '\n') {
            size_t n = strcspn(at, "\n");
            char path[MW_PATH + 1], real[PATH_MAX];
            if (n <= MW_PATH) {
                memcpy(path, at, n); path[n] = 0;
                if (realpath(path, real) && !beneath(roots, real)) add_path(p, "literal", real, strlen(real));
            }
            at += n;
        }
        add(p, ")");
    }
    if (further) {
        add(p, SERVICES); add(p, TOGETHER);
        add(p, "(deny process-exec*)(allow process-exec (literal \"/usr/bin/gzip\") (literal \"/usr/bin/bzip2\")"
            " (literal \"/usr/bin/xz\") (literal \"/usr/bin/zstd\") (literal \"/usr/bin/lzip\") (literal \"/usr/bin/lzma\"))");
    }
}
static int confine(int level, int further, const mw_child *child) {
    char text[2 * MW_INPUT], why[TEXT];
    profile p = {text, 0, sizeof(text), 0};
    char *message = NULL;
    add(&p, BASE);
    switch (child->role) {
    case MW_ROLE_RESOLVER: resolver_rules(&p, further); break;
    case MW_ROLE_FORMATTER: formatter_rules(&p, level, further); break;
    case MW_ROLE_LOADER: loader_rules(&p, level, further, child); break;
    default: return refuse("no sandbox is defined for this role", NULL);
    }
    if (p.bad) return refuse("a path cannot be named in a sandbox profile", NULL);
/* Declared above without the SDK's deprecation mark. Were the SDK's own
 * header ever included instead, its warning must not stop a -Werror build. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    int failed = sandbox_init(text, 0, &message);
#pragma GCC diagnostic pop
    if (!failed) return 1;
    int inside = errno == EPERM;
    snprintf(why, sizeof(why), "%s%s", message ? message : strerror(errno),
        inside ? "; a process that is already in a sandbox cannot enter another" : "");
    if (message) sandbox_free_error(message);
    return refuse("sandbox_init", why);
}
static const char *mechanism(void) { return NULL; }
static void gaps(cJSON *list) { mw_push(list, cJSON_CreateString("learning that a file exists, and its size and dates")); }
/* What --sandbox require needs of a role beyond its level. */
static const char *shortfall(int role) {
    static char why[TEXT + 96];
    if (box.further[role]) return NULL;
    snprintf(why, sizeof(why), "system services, signals and other processes' environment could not also be denied (%s)", box.without[role]);
    return why;
}
static const char *const *further_denials(int role) { return role == MW_ROLE_FORMATTER ? further_alone : further_together; }

#elif defined(MW_LANDLOCK)
#define MECHANISM "landlock"
#define FURTHER 0
/* The strongest level each role has here; none is limited below full. */
static const int strongest[MW_ROLES] = {[MW_ROLE_RESOLVER] = MW_SANDBOX_FULL, [MW_ROLE_FORMATTER] = MW_SANDBOX_FULL, [MW_ROLE_LOADER] = MW_SANDBOX_FULL};
static const char *const limited[MW_ROLES] = {NULL};
/* Each right is used only where the headers this was built with name it, and
 * then only where the running kernel knows it. */
#ifdef LANDLOCK_ACCESS_FS_REFER
#define FS_REFER LANDLOCK_ACCESS_FS_REFER
#else
#define FS_REFER 0ULL
#endif
#ifdef LANDLOCK_ACCESS_FS_TRUNCATE
#define FS_TRUNCATE LANDLOCK_ACCESS_FS_TRUNCATE
#else
#define FS_TRUNCATE 0ULL
#endif
#ifdef LANDLOCK_ACCESS_FS_IOCTL_DEV
#define FS_IOCTL_DEV LANDLOCK_ACCESS_FS_IOCTL_DEV
#else
#define FS_IOCTL_DEV 0ULL
#endif
#ifdef LANDLOCK_ACCESS_FS_RESOLVE_UNIX
#define FS_RESOLVE_UNIX LANDLOCK_ACCESS_FS_RESOLVE_UNIX
#else
#define FS_RESOLVE_UNIX 0ULL
#endif
#ifdef LANDLOCK_ACCESS_NET_BIND_TCP
#define NET_TCP (LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP)
#else
#define NET_TCP 0ULL
#endif
#if defined(LANDLOCK_ACCESS_NET_BIND_UDP) && defined(LANDLOCK_ACCESS_NET_CONNECT_SEND_UDP)
#define NET_UDP (LANDLOCK_ACCESS_NET_BIND_UDP | LANDLOCK_ACCESS_NET_CONNECT_SEND_UDP)
#else
#define NET_UDP 0ULL
#endif
#if defined(LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET) && defined(LANDLOCK_SCOPE_SIGNAL)
#define SCOPES (LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET | LANDLOCK_SCOPE_SIGNAL)
#else
#define SCOPES 0ULL
#endif
#define FS_CHANGES (LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE | \
    LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK | \
    LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM | \
    FS_REFER | FS_TRUNCATE | FS_IOCTL_DEV | FS_RESOLVE_UNIX)
#define FS_LOOK (LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)
#define FS_READS (FS_LOOK | LANDLOCK_ACCESS_FS_EXECUTE)
/* The rights a rule on a file may carry; the kernel refuses the others there. */
#define FS_FILE (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE | FS_TRUNCATE | FS_IOCTL_DEV)

/* What man-db and groff open and run of the system itself, found by tracing
 * them on Ubuntu 24.04. /etc is not here as a whole: a page could otherwise
 * include any file in it. A path that does not exist on a host is skipped. */
static const char *const system_trees[] = {
    "/usr", "/lib", "/lib64", "/bin", /* Programs, libraries and macro packages; one tree where /usr is merged. */
    "/var/cache/man",                 /* man-db's index of installed manuals. */
    "/etc/groff",                     /* Site macros, which groff reads through a link in /usr. */
    NULL
};
static const char *const system_files[] = {
    "/etc/ld.so.cache", "/etc/ld.so.preload",  /* The dynamic loader. */
    "/etc/manpath.config", "/etc/man_db.conf", /* man-db, by distribution. */
    "/etc/localtime",
    NULL
};
/* Started by root, man-db becomes the user that owns its cache, and looks that user up. */
static const char *const root_files[] = {"/etc/nsswitch.conf", "/etc/passwd", NULL};

/* A manual directory can hold links to pages that are kept elsewhere, as Nix,
 * Homebrew and stow install them. A resolver whose reads are limited cannot
 * read where such a link leads, and reports that manual as not installed. So
 * the links are looked at before the resolver's reads are limited: 1, and one
 * of them in EXAMPLE, when a link in DIRECTORIES leads outside them and the
 * system's trees; 0 when none does; -1 when there is more to look at than
 * LINK_ENTRIES or than LINK_MS allows. */
#define LINK_ENTRIES 400000U /* A full distribution installs some 100000 manual files. */
#define LINK_MS 1000.0
#define LINK_TREES 96U
static int outside_trees(const char *path, char *const *trees, size_t count) {
    char *real = realpath(path, NULL);
    if (!real) return 0; /* A broken link has no readable destination. */
    int inside = 0;
    for (size_t i = 0; i < count && !inside; i++) inside = beneath(trees[i], real);
    free(real);
    return !inside;
}
static int links_leave(const char *directories, char *example, size_t size) {
    char *trees[LINK_TREES], path[MW_PATH + 1], link[2 * MW_PATH + 2], target[MW_PATH + 1];
    size_t count = 0, manuals, seen = 0;
    double until = mw_now() + LINK_MS;
    int leaves = 0;
    for (size_t i = 0; system_trees[i]; i++) if ((trees[count] = realpath(system_trees[i], NULL))) count++;
    manuals = count;
    for (const char *p = directories ? directories : ""; *p; p += *p == ':') {
        if (count == LINK_TREES || mw_now() >= until) { leaves = -1; break; }
        size_t n = strcspn(p, ":");
        if (n > 1 && n <= MW_PATH && *p == '/') {
            memcpy(path, p, n); path[n] = '\0';
            if ((trees[count] = realpath(path, NULL))) count++;
        }
        p += n;
    }
    for (size_t t = manuals; t < count && !leaves; t++) {
        DIR *top = opendir(trees[t]);
        struct dirent *section, *page;
        while (top && !leaves && (section = readdir(top))) {
            if (++seen > LINK_ENTRIES || mw_now() >= until) { leaves = -1; break; }
            int n = snprintf(path, sizeof(path), "%s/%s", trees[t], section->d_name);
            if (strncmp(section->d_name, "man", 3) || n < 0 || (size_t)n >= sizeof(path)) continue;
            /* Package managers can link the whole section directory. Its
             * regular pages would be invisible to a page-link-only scan. */
            if ((section->d_type == DT_LNK || section->d_type == DT_UNKNOWN) &&
                mw_section_directory(section->d_name, strlen(section->d_name)) &&
                outside_trees(path, trees, count)) {
                first_line(path, example, size);
                leaves = 1;
                break;
            }
            DIR *pages = opendir(path);
            while (pages && !leaves && (page = readdir(pages))) {
                if (++seen > LINK_ENTRIES || (!(seen & 1023U) && mw_now() > until)) { leaves = -1; break; }
                if (page->d_type != DT_LNK && page->d_type != DT_UNKNOWN) continue;
                ssize_t length = readlinkat(dirfd(pages), page->d_name, target, sizeof(target) - 1);
                if (length <= 0) continue; /* Not a link. */
                target[length] = '\0';
                if (!strchr(target, '/')) continue; /* Another name for a page in the same directory. */
                n = snprintf(link, sizeof(link), "%s/%s", path, page->d_name);
                if (n >= 0 && (size_t)n < sizeof(link) && outside_trees(link, trees, count)) {
                    leaves = 1;
                    first_line(link, example, size);
                }
            }
            if (pages) closedir(pages);
        }
        if (top) closedir(top);
    }
    for (size_t i = 0; i < count; i++) free(trees[i]);
    return leaves;
}

typedef struct { uint64_t fs, net, scoped; } rules;
/* The documented best-effort pattern: handle what this kernel's ABI knows. */
static rules handled(int abi, int level) {
    rules r = {FS_CHANGES, NET_TCP | NET_UDP, SCOPES};
    if (abi < 2) r.fs &= ~FS_REFER; /* Before it, moving a file to another directory is always denied. */
    if (abi < 3) r.fs &= ~FS_TRUNCATE;
    if (abi < 4) r.net = 0;
    if (abi < 5) r.fs &= ~FS_IOCTL_DEV;
    if (abi < 6) r.scoped = 0;
    if (abi < 9) r.fs &= ~FS_RESOLVE_UNIX;
    if (abi < 10) r.net &= ~NET_UDP;
    if (level == MW_SANDBOX_FULL) r.fs |= FS_READS;
    return r;
}
/* Allows RIGHTS beneath PATH. A path that is not there needs no rule, and one
 * that must be a directory and is not gets none. */
static int allow(int ruleset, const char *path, uint64_t rights, uint64_t fs, int directory) {
    struct landlock_path_beneath_attr rule;
    struct stat st;
    int fd = open(path, O_PATH | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT || errno == ENOTDIR || errno == EACCES || errno == ELOOP ? 1 : refuse(path, strerror(errno));
    if (fstat(fd, &st)) { close(fd); return refuse(path, strerror(errno)); }
    rights &= S_ISDIR(st.st_mode) ? fs : fs & FS_FILE;
    memset(&rule, 0, sizeof(rule));
    rule.allowed_access = rights; rule.parent_fd = fd;
    int ok = !rights || (directory > 0 && !S_ISDIR(st.st_mode)) || (directory < 0 && !S_ISREG(st.st_mode)) ||
        !syscall(__NR_landlock_add_rule, (long)ruleset, (long)LANDLOCK_RULE_PATH_BENEATH, &rule, 0UL);
    if (!ok) refuse(path, strerror(errno));
    close(fd);
    return ok;
}
static int allow_each(int ruleset, const char *const *paths, uint64_t rights, uint64_t fs, int directory) {
    for (size_t i = 0; paths[i]; i++) if (!allow(ruleset, paths[i], rights, fs, directory)) return 0;
    return 1;
}
/* The formatter has no manual roots. A page which asks groff for an
 * additional file cannot cause it to read a second manual or a home file. */
static int allow_reads(int ruleset, const mw_child *child, uint64_t fs) {
    static const char *const runtime[] = {"/usr/lib", "/lib", "/usr/lib64", "/lib64", "/usr/libexec", NULL};
    static const char *const tools[] = {"/usr/bin", "/bin", "/usr/share/groff", "/etc/groff", NULL};
    static const char *const unpack[] = {"/usr/bin/gzip", "/bin/gzip", "/usr/bin/bzip2", "/bin/bzip2", "/usr/bin/xz",
        "/bin/xz", "/usr/bin/zstd", "/bin/zstd", "/usr/bin/lzip", "/bin/lzip", "/usr/bin/lzma", NULL};
    char entry[MW_PATH + 1];
    if (!allow_each(ruleset, runtime, FS_READS, fs, 1) ||
        !allow_each(ruleset, system_files, LANDLOCK_ACCESS_FS_READ_FILE, fs, 0)) return 0;
    if (child->role == MW_ROLE_FORMATTER)
        return allow_each(ruleset, tools, FS_READS, fs, 1) && allow(ruleset, MW_FORMATTER, FS_READS, fs, 0);
    if (child->role == MW_ROLE_RESOLVER) {
        if (!allow_each(ruleset, system_trees, FS_READS, fs, 1) || !allow(ruleset, MW_MAN, FS_READS, fs, 0) ||
            (!geteuid() && !allow_each(ruleset, root_files, LANDLOCK_ACCESS_FS_READ_FILE, fs, 0))) return 0;
    } else {
        if (!allow_each(ruleset, unpack, FS_READS, fs, 0)) return 0;
        for (const char *p = child->candidates; p && *p; p += *p == '\n') {
            size_t n = strcspn(p, "\n");
            if (n && n <= MW_PATH && *p == '/') {
                memcpy(entry, p, n); entry[n] = 0;
                if (!allow(ruleset, entry, LANDLOCK_ACCESS_FS_READ_FILE, fs, -1)) return 0;
            }
            p += n;
        }
    }
    for (const char *p = child->manpath ? child->manpath : box.manual ? box.manual : ""; *p; p += *p == ':') {
        size_t n = strcspn(p, ":");
        if (n > 1 && n <= MW_PATH && *p == '/') {
            memcpy(entry, p, n); entry[n] = 0;
            if (!allow(ruleset, entry, FS_LOOK, fs, 1)) return 0;
        }
        p += n;
    }
    return 1;
}
static int confine(int level, int further, const mw_child *child) {
    rules r = handled(box.abi, level);
    struct landlock_ruleset_attr attr;
    (void)further;
    memset(&attr, 0, sizeof(attr));
    attr.handled_access_fs = r.fs;
#ifdef LANDLOCK_ACCESS_NET_BIND_TCP
    attr.handled_access_net = r.net; /* No rule allows a port, so every one is denied. */
#endif
#ifdef LANDLOCK_SCOPE_SIGNAL
    attr.scoped = r.scoped;
#endif

    /* Building the rules takes two descriptors at a time, and a server near
     * its limit has none to spare. Those above the standard three are all
     * close-on-exec, of no use to the viewer, so they go now. */
#ifdef __NR_close_range
    if (child->role != MW_ROLE_LOADER) syscall(__NR_close_range, 3U, ~0U, 0U);
#endif
    /* The kernel asks for this first: a set-user-ID viewer must not gain
     * privileges inside a sandbox that this process chose. No seccomp filter
     * is installed: man-db turns off its own, finer filters for the programs
     * that parse a page when one is already active. */
    if (prctl(PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL)) return refuse("no_new_privs", strerror(errno));
    long made = syscall(__NR_landlock_create_ruleset, &attr, sizeof(attr), 0UL);
    if (made < 0) return refuse("landlock_create_ruleset", strerror(errno));
    int ruleset = (int)made;
    int ok = allow(ruleset, "/dev/null", LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE | FS_TRUNCATE, r.fs, 0) &&
        (level != MW_SANDBOX_FULL || allow_reads(ruleset, child, r.fs));
    if (ok && syscall(__NR_landlock_restrict_self, (long)ruleset, 0UL)) ok = refuse("landlock_restrict_self", strerror(errno));
    close(ruleset);
    return ok;
}
static const char *mechanism(void) {
    static char why[96];
    long abi = syscall(__NR_landlock_create_ruleset, NULL, (size_t)0, (unsigned long)LANDLOCK_CREATE_RULESET_VERSION);
    if (abi >= 1) { box.abi = abi > 1000 ? 1000 : (int)abi; return NULL; }
    if (errno == ENOSYS) return "this kernel was built without Landlock";
    if (errno == EOPNOTSUPP) return "Landlock is turned off on this system";
    snprintf(why, sizeof(why), "Landlock cannot be used here (%s)", strerror(errno));
    return why;
}
/* What a level's name could suggest and this kernel, or this build, leaves open. */
static void gaps(cJSON *list) {
    rules r = handled(box.abi, MW_SANDBOX_WRITES);
    if (!(r.fs & FS_TRUNCATE)) mw_push(list, cJSON_CreateString("truncating files"));
    if (!r.net) mw_push(list, cJSON_CreateString("all networking"));
    else if (!(r.net & NET_UDP)) mw_push(list, cJSON_CreateString("UDP and other sockets that are not TCP"));
    else mw_push(list, cJSON_CreateString("sockets that are neither TCP nor UDP"));
    if (!(r.fs & FS_RESOLVE_UNIX)) mw_push(list, cJSON_CreateString("connecting to UNIX sockets by path"));
    if (!r.scoped) mw_push(list, cJSON_CreateString("signals to other processes, and abstract UNIX sockets"));
    if (!(r.fs & FS_IOCTL_DEV)) mw_push(list, cJSON_CreateString("ioctl on devices"));
    mw_push(list, cJSON_CreateString("changing file modes, owners and times"));
}
/* What --sandbox require needs of a role beyond its level: that the level
 * means what it says about truncation and TCP, which older kernels and
 * headers cannot do. */
static const char *shortfall(int role) {
    (void)role;
#if defined(LANDLOCK_ACCESS_FS_TRUNCATE) && defined(LANDLOCK_ACCESS_NET_BIND_TCP)
    rules r = handled(box.abi, MW_SANDBOX_WRITES);
    if (!(r.fs & FS_TRUNCATE) || !r.net) return "this kernel's Landlock is older than ABI 4 (Linux 6.7), so it cannot deny file truncation and TCP";
    return NULL;
#else
    return "this build's kernel headers are older than Linux 6.7, so it cannot deny file truncation and TCP";
#endif
}
static const char *const *further_denials(int role) { (void)role; return NULL; }

#else
#define MECHANISM "none"
#define FURTHER 0
static const int strongest[MW_ROLES] = {[MW_ROLE_RESOLVER] = MW_SANDBOX_FULL, [MW_ROLE_FORMATTER] = MW_SANDBOX_FULL, [MW_ROLE_LOADER] = MW_SANDBOX_FULL};
static const char *const limited[MW_ROLES] = {NULL};
static int confine(int level, int further, const mw_child *child) {
    (void)level; (void)further; (void)child;
    return refuse("this build has no sandbox", NULL);
}
static const char *mechanism(void) {
#ifdef __linux__
    return "this build has no sandbox: its kernel headers lack <linux/landlock.h>";
#else
    return "this build has no sandbox for this system";
#endif
}
static void gaps(cJSON *list) { (void)list; }
static const char *shortfall(int role) { (void)role; return NULL; }
static const char *const *further_denials(int role) { (void)role; return NULL; }
#endif

/* During a self-test a level counts only if the system really refuses what
 * the level denies: a call that reports success and enforces nothing must
 * not pass for a sandbox. */
static int enforced(int level) {
    int fd;
    if (box.deny_write && (fd = open(box.deny_write, O_WRONLY | O_CREAT | O_CLOEXEC, 0600)) >= 0) {
        close(fd); return refuse("a file could still be created", NULL);
    }
    if (level == MW_SANDBOX_FULL && box.deny_read && (fd = open(box.deny_read, O_RDONLY | O_CLOEXEC)) >= 0) {
        close(fd); return refuse("a file outside the manual directories could still be read", NULL);
    }
    return 1;
}
int mw_sandbox_enter(const mw_child *child) {
    /* A level is chosen before any viewer runs; without one, none may run. */
    if (!child || !box.chosen) return refuse("no level was chosen before a viewer was started", NULL);
    if (child->role < 0 || child->role >= MW_ROLES) return refuse("no sandbox is defined for this role", NULL);
    int role = child->role, level = box.level[role];
    struct rlimit limit;
    if (getrlimit(RLIMIT_FSIZE, &limit)) return refuse("getrlimit", strerror(errno));
    lower(&limit, FILE_BYTES);
    if (setrlimit(RLIMIT_FSIZE, &limit)) return refuse("setrlimit", strerror(errno));
    if (level != MW_SANDBOX_NONE && (!confine(level, box.further[role], child) || !enforced(level))) return 0;
    /* Last: applying a level opens descriptors of its own. */
    if (getrlimit(RLIMIT_NOFILE, &limit)) return refuse("getrlimit", strerror(errno));
    lower(&limit, OPEN_FILES);
    if (setrlimit(RLIMIT_NOFILE, &limit)) return refuse("setrlimit", strerror(errno));
    return 1;
}
const char *mw_sandbox_refused(const char *detail) {
    char line[200];
    first_line(detail ? detail : "", line, sizeof(line));
    fprintf(stderr, "manwise: sandbox: a viewer was not run: %s\n", *line ? line : "its level could not be applied");
    return "The manual viewer was not run, because the sandbox it must run in could not be applied. "
        "Tell the user; `manwise doctor` describes the sandbox on this host. Do not work around it.";
}

static int discard(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st; (void)type; (void)ftw;
    remove(path); return 0;
}
static void cleanup(void) {
    if (*box.directory) nftw(box.directory, discard, 8, FTW_DEPTH | FTW_PHYS);
    *box.directory = '\0';
}
/* Makes NAME in the self-test directory: a directory, or a file with TEXT.
 * Only this user can change either. Root's are readable by all, because
 * man-db started by root reads pages as another user. */
static int put(const char *name, const char *text, char path[MW_PATH + 1]) {
    mode_t others = geteuid() ? 0 : 0055;
    int n = snprintf(path, MW_PATH + 1, "%s%s%s", box.directory, *name ? "/" : "", name);
    if (n < 0 || n > (int)MW_PATH) return 0;
    if (!text) return (!*name || !mkdir(path, 0700)) && !chmod(path, (mode_t)(0700 | others));
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    size_t size = strlen(text);
    int ok = fd >= 0 && write(fd, text, size) == (ssize_t)size && !fchmod(fd, (mode_t)(0600 | (others & 0044)));
    return (fd < 0 || !close(fd)) && ok;
}
/* A directory of this process's own (mkdtemp makes it 0700) under a temporary
 * directory: one manual page and, beside the manual directory, a file that no
 * formatter at level full may read. */
static int prepare(const char *base, mw_source *page, char canary[MW_PATH + 1]) {
    static int registered;
    char path[MW_PATH + 1];
    int n = snprintf(path, sizeof(path), "%s/manwise-XXXXXX", base);
    if (*base != '/' || n < 0 || (size_t)n >= sizeof(path) || (!registered && atexit(cleanup))) return 0;
    registered = 1;
    if (!mkdtemp(path)) return 0;
    /* The sandbox judges paths after links are followed (/tmp is one on macOS). */
    char *real = realpath(path, NULL);
    if (real && strlen(real) <= MW_PATH) memcpy(box.directory, real, strlen(real) + 1);
    free(real);
    if (!*box.directory) { rmdir(path); return 0; }
    if (!(put("", NULL, path) && put("canary", "not a manual\n", canary) && put("man", NULL, path) && put("man/man1", NULL, path) &&
        put("man/man1/" TOPIC ".1", ".TH MANWISE-SELFTEST 1\n.SH NAME\n" TOPIC " \\- " MARK "\n", path))) return 0;
    page->path = mw_copy(path);
    path[mw_source_root(path, strlen(path))] = 0;
    page->root = mw_copy(path);
    return 1;
}
/* A signal that ends the server must not leave a self-test viewer or its
 * directory behind, so the selection notes the signal, cleans up, and only
 * then lets it take effect. */
static volatile sig_atomic_t interrupted;
static int (*idle_callback)(void *, double *);
static void *idle_state;
static void note_signal(int signum) { interrupted = signum; }
static void watch(int signum, struct sigaction *before) {
    struct sigaction action;
    memset(&action, 0, sizeof(action)); action.sa_handler = note_signal; sigemptyset(&action.sa_mask);
    memset(before, 0, sizeof(*before)); before->sa_handler = SIG_DFL; sigemptyset(&before->sa_mask);
    /* A signal the server was started to ignore stays ignored. */
    if (!sigaction(signum, NULL, before) && before->sa_handler != SIG_IGN) sigaction(signum, &action, NULL);
}
static void wait_for(mw_process *p) {
    while (!mw_process_poll(p)) {
        struct pollfd fds[2] = {{p->out_fd, POLLIN, 0}, {p->err_fd, POLLIN, 0}};
        if (!interrupted && idle_callback && !idle_callback(idle_state, &box.suspended_ms)) interrupted = -1;
        if (interrupted) { mw_process_stop(p); p->error = "interrupted"; return; }
        poll(fds, 2, 10);
    }
}
static int has_line(const char *text, const char *line) {
    size_t n = strlen(line);
    for (const char *p = text; p && *p;) {
        if (!strncmp(p, line, n) && (p[n] == '\n' || !p[n])) return 1;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}
/* Says in WHY how a viewer run ended when it did not end well, and in SAID
 * what the viewer wrote about it. Returns 0 then. */
static int ended_well(const mw_process *p, char why[TEXT], char said[TEXT]) {
    const char *err = p->err.data ? p->err.data : "";
    *said = '\0';
    if (p->error) {
        box.timed_out = !strcmp(p->error, "timeout");
        snprintf(why, TEXT, "the viewer stopped with %s", p->error);
    }
    else if (WIFEXITED(p->status) && WEXITSTATUS(p->status) == MW_SANDBOX_EXIT) {
        char line[160]; first_line(err, line, sizeof(line));
        snprintf(why, TEXT, "the sandbox could not be applied (%s)", line);
    } else {
        if (WIFSIGNALED(p->status)) snprintf(why, TEXT, "the viewer was stopped by signal %d", WTERMSIG(p->status));
        else if (!WIFEXITED(p->status) || WEXITSTATUS(p->status) == 127) snprintf(why, TEXT, "the viewer could not be run");
        else if (WEXITSTATUS(p->status)) snprintf(why, TEXT, "the viewer failed with exit status %d", WEXITSTATUS(p->status));
        else return 1;
        first_line(err, said, TEXT);
    }
    return 0;
}
/* The directories the host's own viewer searches, which a viewer at level
 * full must be able to read: man-db prints them for `man -w`. One bounded
 * run, at the level under trial for the viewer that resolves topics. */
static int manual_path(double until, char why[TEXT], char said[TEXT]) {
    until += box.suspended_ms;
#ifdef __APPLE__
    char *argv[] = {"/usr/bin/manpath", NULL};
#else
    char *argv[] = {MW_MAN, "-w", NULL};
#endif
    mw_child child = {.role = MW_ROLE_RESOLVER};
    mw_process p;
    double now = mw_now();
    free(box.manual); box.manual = NULL;
    snprintf(why, TEXT, "the viewer could not be asked where the host's manuals are"); *said = '\0';
    if (interrupted || until - now < 50 || !mw_spawn(&p, argv, "/", now + MW_SANDBOX_ATTEMPT_MS < until ? now + MW_SANDBOX_ATTEMPT_MS : until, &child)) return 0;
    wait_for(&p);
    if (ended_well(&p, why, said)) {
        if (p.out.data && *p.out.data == '/') { p.out.data[strcspn(p.out.data, "\n")] = '\0'; box.manual = mw_copy(p.out.data); }
        else snprintf(why, TEXT, "the viewer did not say where the host's manuals are");
    }
    mw_process_free(&p);
    return box.manual != NULL;
}
const char *mw_manual_path(void) { return box.manual; }
/* Runs the viewer once with what is under trial, the way the engine will:
 * resolving the self-test topic with -M, or formatting the self-test page. */
static int attempt(mw_server *s, int role, const mw_source *page, const char *canary, double budget_end, char why[TEXT], char said[TEXT]) {
    char probe[MW_PATH + 8], *manpath = s->manpath;
    int ok = 0;
    /* Ctrl-Z pauses the session's selection budget. A viewer already
     * running keeps its original deadline, even across a suspension. */
    double until = budget_end + box.suspended_ms;
    double now = mw_now();
    mw_fetch f;
    memset(&f, 0, sizeof(f)); f.process.out_fd = f.process.err_fd = -1;
    f.want.kind = MW_WANT_PAGE; snprintf(f.want.topic, sizeof(f.want.topic), "%s", TOPIC);
    f.deadline = now + MW_SANDBOX_ATTEMPT_MS < until ? now + MW_SANDBOX_ATTEMPT_MS : until;
    snprintf(probe, sizeof(probe), "%s/probe", box.directory);
    *said = '\0';
    if (interrupted) { snprintf(why, TEXT, "the self-test was interrupted"); return 0; }
    if (until - now < 50) { snprintf(why, TEXT, "the self-test ran out of time"); return 0; }
    s->manpath = page->root;
    if (role != MW_ROLE_RESOLVER) {
        f.sources = page->path;
        f.text = tmpfile();
        if (!f.text || (role == MW_ROLE_FORMATTER && (fputs(".TH SELFTEST 1\n.SH NAME\n" MARK "\n", f.text) < 0 || fflush(f.text)))) {
            if (f.text) fclose(f.text);
            s->manpath = manpath;
            snprintf(why, TEXT, "cannot prepare an input file for the self-test"); return 0;
        }
    }
    /* A manual directory that holds the self-test directory makes its files readable by design. */
    box.deny_write = probe; box.deny_read = beneath(s->manpath, canary) || beneath(box.manual, canary) ? NULL : canary;
    int trust = s->trust; s->trust = MW_TRUST_SHARED; /* The self-test page belongs to this process. */
    int started = mw_fetch_start(s, &f, role == MW_ROLE_FORMATTER ? 2 : role == MW_ROLE_LOADER ? 3 : 1);
    s->trust = trust; s->manpath = manpath; box.deny_write = box.deny_read = NULL;
    if (!started) snprintf(why, TEXT, "the viewer could not be started");
    else {
        mw_process *p = &f.process;
        wait_for(p);
        if (!ended_well(p, why, said)) ok = 0;
        else if (role == MW_ROLE_RESOLVER) {
            ok = has_line(p->out.data, page->path);
            if (!ok) snprintf(why, TEXT, "the viewer did not find the self-test page");
        } else if (role == MW_ROLE_LOADER) {
            char text[256] = {0};
            ok = pread(fileno(f.text), text, sizeof(text) - 1, 0) > 0 && strstr(text, MARK);
            if (!ok) snprintf(why, TEXT, "the loader could not read the self-test page");
        } else {
            cJSON *shown = mw_document_excerpt(p->document, 1, 40);
            const char *text = mw_string(mw_get(shown, "text"));
            ok = text && strstr(text, MARK);
            if (!ok) snprintf(why, TEXT, "the viewer did not print the self-test page");
            cJSON_Delete(shown);
        }
    }
    if (f.text) fclose(f.text);
    mw_process_free(&f.process);
    /* Without --manpath, a viewer at level full reads the host's manual directories, so they must be known. */
    if (ok && role == MW_ROLE_RESOLVER && !s->manpath) ok = manual_path(budget_end, why, said);
    return ok;
}
/* Joins the parts of a message for an operator, cut to what fits. */
static void explain(char into[TEXT], const char *before, const char *level, const char *why) {
    const char *const parts[] = {before, level, *level ? " " : "", why};
    size_t used = 0;
    for (size_t i = 0; i < sizeof(parts) / sizeof(*parts); i++) {
        size_t n = strlen(parts[i]);
        if (n > TEXT - 1 - used) n = TEXT - 1 - used;
        memcpy(into + used, parts[i], n); used += n;
    }
    into[used] = '\0';
}
static void choose(mw_server *s, int role, int best, const mw_source *page, const char *canary, double until) {
    char why[TEXT], said[TEXT];
    for (int level = best; level > MW_SANDBOX_NONE; level--)
        for (int further = FURTHER; further >= 0; further--) {
            box.level[role] = level; box.further[role] = further;
            box.timed_out = 0;
            int passed = attempt(s, role, page, canary, until, why, said);
            /* One transient startup timeout should not demote a working
             * profile. Retry the strongest trial within the original budget. */
            if (!passed && idle_callback && box.timed_out && level == best && further == FURTHER &&
                until + box.suspended_ms - mw_now() > MW_SANDBOX_ATTEMPT_MS + 200)
                passed = attempt(s, role, page, canary, until, why, said);
            if (passed) {
                if (further) *box.without[role] = '\0';
                return;
            }
            /* Kept: why the level above the one in use failed, and why the further denials are not in use. */
            if (further) explain(box.without[role], "with them at level ", level_name(level), why);
            else { explain(box.reason[role], "at level ", level_name(level), why); snprintf(box.detail[role], TEXT, "%s", said); }
        }
    box.level[role] = MW_SANDBOX_NONE; box.further[role] = 0;
}
#ifdef MW_LANDLOCK
/* Even opening a directory can block. Run the discovery scan in a child
 * before choosing the loader's permanent level. It must see link targets
 * outside the roots, but has no reason to write files or start a program. */
static int scan_links(void *state) {
    const char *directories = *(const char **)state;
    char example[120];
    int result = links_leave(directories, example, sizeof(example));
    if (result <= 0) return result == 0 ? 0 : 2;
    size_t n = strlen(example);
    return n && write(STDOUT_FILENO, example, n) == (ssize_t)n ? 1 : 2;
}
static int check_links(const char *directories, char *example, size_t size, double until) {
    until += box.suspended_ms;
    double now = mw_now();
    if (interrupted || until <= now) return -1;
    mw_child child = {.role = MW_ROLE_LOADER, .text = -1, .work = scan_links, .state = &directories};
    mw_process process;
    int previous = box.level[MW_ROLE_LOADER];
    box.level[MW_ROLE_LOADER] = MW_SANDBOX_WRITES;
    int started = mw_spawn(&process, NULL, "/", now + LINK_MS < until ? now + LINK_MS : until, &child);
    box.level[MW_ROLE_LOADER] = previous;
    if (!started) return -1;
    wait_for(&process);
    int result = -1;
    if (!process.error && WIFEXITED(process.status)) {
        int code = WEXITSTATUS(process.status);
        if (!code) result = 0;
        else if (code == 1 && process.out.size && process.out.size < size) {
            first_line(process.out.data, example, size);
            result = 1;
        }
    }
    mw_process_free(&process);
    return result;
}
/* Where manuals are links to files kept elsewhere, the resolver reads files
 * anywhere, as it does on macOS; the formatter still gets only stdin. */
static void follow_links(mw_server *s, const mw_source *page, const char *canary, double until) {
    char link[120];
    int leave = check_links(s->manpath ? s->manpath : box.manual, link, sizeof(link), until);
    if (!leave) return;
    choose(s, MW_ROLE_RESOLVER, MW_SANDBOX_WRITES, page, canary, until);
    if (box.level[MW_ROLE_RESOLVER] != MW_SANDBOX_WRITES) return; /* choose() has said why. */
    if (leave > 0) explain(box.reason[MW_ROLE_RESOLVER], "manuals such as ", link, "are links to files outside the manual directories, so finding them takes reading files anywhere");
    else explain(box.reason[MW_ROLE_RESOLVER], "", "", "the startup check for links outside the manual directories could not finish within its limits");
}
#endif
void mw_sandbox_select(mw_server *s, int mode) {
    const char *temporary = getenv("TMPDIR"), *missing = NULL;
    char canary[MW_PATH + 1];
    struct sigaction terminate, interrupt, child, plain;
    mw_source page;
    memset(&page, 0, sizeof(page));
    memset(&plain, 0, sizeof(plain)); plain.sa_handler = SIG_DFL; sigemptyset(&plain.sa_mask);
    watch(SIGTERM, &terminate); watch(SIGINT, &interrupt);
    /* A child can only be waited for while its end is not ignored. */
    sigaction(SIGCHLD, &plain, &child);
    free(box.manual);
    memset(&box, 0, sizeof(box));
    box.chosen = 1; box.mode = mode;
    if (mode == MW_SANDBOX_OFF) missing = "it was turned off with --sandbox off";
    else if (!(missing = mechanism()) && !(temporary && prepare(temporary, &page, canary))) {
        cleanup(); mw_source_free(&page);
        if (!prepare("/tmp", &page, canary)) missing = "no private temporary directory could be made for the self-test";
    }
    for (int role = 0; role < MW_ROLES; role++) explain(box.reason[role], "", "", missing ? missing : "");
    if (!missing) {
        double until = mw_now() + SELECTION_MS;
        /* With the root directory as a manual directory, reads limited to manual directories are not limited. */
        int best = beneath(s->manpath, "/") ? MW_SANDBOX_WRITES : MW_SANDBOX_FULL;
        for (int role = 0; role < MW_ROLES; role++)
            if (limited[role]) explain(box.reason[role], "", "", limited[role]);
            else if (best < MW_SANDBOX_FULL) explain(box.reason[role], "", "", "--manpath names the root directory, so reads cannot be limited to manual directories");
        choose(s, MW_ROLE_RESOLVER, best < strongest[MW_ROLE_RESOLVER] ? best : strongest[MW_ROLE_RESOLVER], &page, canary, until);
        if (!s->manpath && !box.manual && best == MW_SANDBOX_FULL) {
            char why[TEXT], said[TEXT];
            if (!manual_path(until, why, said)) { best = MW_SANDBOX_WRITES; explain(box.reason[MW_ROLE_LOADER], "", "", why); }
        }
#ifdef MW_LANDLOCK
        if (box.level[MW_ROLE_RESOLVER] == MW_SANDBOX_FULL) follow_links(s, &page, canary, until);
#endif
        choose(s, MW_ROLE_LOADER, best, &page, canary, until);
        choose(s, MW_ROLE_FORMATTER, MW_SANDBOX_FULL, &page, canary, until);
    } else if (!s->manpath && s->trust < MW_TRUST_SHARED) {
        char why[TEXT], said[TEXT];
        manual_path(mw_now() + MW_SANDBOX_ATTEMPT_MS, why, said);
    }
    mw_source_free(&page);
    cleanup();
    sigaction(SIGTERM, &terminate, NULL); sigaction(SIGINT, &interrupt, NULL); sigaction(SIGCHLD, &child, NULL);
    if (interrupted > 0 && !idle_callback) { raise(interrupted); mw_fatal("interrupted"); }
}
int mw_sandbox_interactive(mw_server *s, int (*idle)(void *, double *), void *state) {
    idle_callback = idle;
    idle_state = state;
    mw_sandbox_select(s, MW_SANDBOX_AUTO);
    idle_callback = NULL;
    idle_state = NULL;
    int cancelled = interrupted != 0;
    interrupted = 0;
    return !cancelled;
}
static const char *const role_names[MW_ROLES] = {[MW_ROLE_RESOLVER] = "resolver", [MW_ROLE_FORMATTER] = "formatter", [MW_ROLE_LOADER] = "loader"};
static const char *const role_does[MW_ROLES] = {[MW_ROLE_RESOLVER] = "found", [MW_ROLE_FORMATTER] = "formatted", [MW_ROLE_LOADER] = "loaded"};
/* What --sandbox require demands: every role at the strongest level this
 * program has for it on this system, and what that system needs for the
 * levels to hold (shortfall). NULL when all of that is so. */
static const char *unmet(void) {
    static char why[TEXT + 96];
    for (int role = MW_ROLES - 1; role >= 0; role--) {
        int needed = role == MW_ROLE_RESOLVER ? MW_SANDBOX_WRITES : MW_SANDBOX_FULL;
        if (box.level[role] < needed) {
            snprintf(why, sizeof(why), "manuals would be %s at level %s, not %s (%.*s)", role_does[role], level_name(box.level[role]),
                level_name(needed), TEXT - 1, box.reason[role]);
            return why;
        }
    }
    for (int role = MW_ROLES - 1; role >= 0; role--) {
        const char *weaker = shortfall(role);
        if (weaker) return weaker;
    }
    return NULL;
}
/* What --sandbox auto says at startup, so that no role is confined less than
 * it could be without a word: a role below the strongest level this program
 * has for it, or at that level where this host cannot make the level as
 * strong as its name says. Roles with the same thing to say share a line.
 * Returns how many lines there are. */
static size_t notices(const char *lines[MW_ROLES]) {
    static char text[MW_ROLES][3 * TEXT];
    char what[MW_ROLES][2 * TEXT + 64], who[16 * MW_ROLES];
    size_t count = 0;
    if (box.mode != MW_SANDBOX_AUTO) return 0;
    for (int role = 0; role < MW_ROLES; role++) {
        int level = box.level[role];
        const char *weaker = level == strongest[role] ? shortfall(role) : NULL;
        *what[role] = '\0';
        if (weaker) snprintf(what[role], sizeof(what[role]), "at level %s, but %s", level_name(level), weaker);
        else if (level != strongest[role])
            snprintf(what[role], sizeof(what[role]), "at level %s, not %s: %s", level_name(level), level_name(strongest[role]), box.reason[role]);
    }
    for (int role = MW_ROLES - 1; role >= 0; role--) {
        int said = !*what[role];
        for (int other = MW_ROLES - 1; other > role && !said; other--) said = !strcmp(what[other], what[role]);
        if (said) continue;
        *who = '\0';
        for (int other = role; other >= 0; other--)
            if (!strcmp(what[other], what[role])) {
                size_t used = strlen(who);
                snprintf(who + used, sizeof(who) - used, "%s%s", used ? " and " : "", role_does[other]);
            }
        snprintf(text[count], sizeof(text[count]), "manuals are %s %s", who, what[role]);
        lines[count] = text[count]; count++;
    }
    return count;
}
int mw_sandbox_limited(void) {
    const char *lines[MW_ROLES];
    return notices(lines) != 0;
}
int mw_sandbox_accept(void) {
    const char *why = unmet(), *lines[MW_ROLES];
    if (box.mode == MW_SANDBOX_REQUIRE && why) {
        fprintf(stderr, "manwise: not started, because --sandbox require is not met: %s. `manwise doctor` describes the sandbox on this host.\n", why);
        return 0;
    }
    for (size_t i = 0, count = notices(lines); i < count; i++) fprintf(stderr, "manwise: sandbox: %s\n", lines[i]);
    return 1;
}
cJSON *mw_sandbox_describe(void) {
    static const char *const modes[] = {"auto", "require", "off"};
    cJSON *r = cJSON_CreateObject(), *open = cJSON_CreateArray(), *said = cJSON_CreateArray();
    int used = 0;
    for (int role = 0; role < MW_ROLES; role++) used |= box.level[role] != MW_SANDBOX_NONE;
    const char *why = unmet(), *lines[MW_ROLES];
    mw_str(r, "mode", modes[box.mode]);
    mw_str(r, "mechanism", used ? MECHANISM : "none");
    if (box.abi) mw_num(r, "landlock_abi", box.abi);
    for (int role = MW_ROLES - 1; role >= 0; role--) {
        cJSON *o = cJSON_CreateObject();
        int level = box.level[role];
        mw_str(o, "level", level_name(level));
        if (*box.reason[role] && level != MW_SANDBOX_FULL) mw_str(o, "reason", box.reason[role]);
        if (*box.detail[role] && level != MW_SANDBOX_FULL) mw_str(o, "detail", box.detail[role]);
        if (box.further[role]) {
            cJSON *also = cJSON_CreateArray();
            for (const char *const *name = further_denials(role); name && *name; name++) mw_push(also, cJSON_CreateString(*name));
            mw_add(o, "also_denied", also);
        } else if (FURTHER && level != MW_SANDBOX_NONE) mw_str(o, "also_denied_failed", box.without[role]);
        mw_add(r, role_names[role], o);
    }
    if (used) gaps(open);
    if (cJSON_GetArraySize(open)) mw_add(r, "not_denied", open); else cJSON_Delete(open);
    for (size_t i = 0, count = notices(lines); i < count; i++) mw_push(said, cJSON_CreateString(lines[i]));
    if (cJSON_GetArraySize(said)) mw_add(r, "notices", said); else cJSON_Delete(said);
    mw_add(r, "require_met", cJSON_CreateBool(!why));
    if (why) mw_str(r, "require_unmet", why);
    return r;
}

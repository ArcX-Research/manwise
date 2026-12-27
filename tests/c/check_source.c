/* cases: shape trust walk outside includes packed limits loader */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* glibc declares memmem with GNU extensions on Debian 12. */
#endif
#undef NDEBUG /* These checks are assertions: they must never be compiled out. */
#include "sandbox.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Each case builds its manual directories in a scratch directory of its own
 * and loads manuals from them as the server's loader does, but in this
 * process: mw_source_load reads, mw_source_report checks what it reported. */
#define PAGE ".TH WISE 1\n.SH NAME\nwise \\- a page for source checks\n"
#define NOTES "PRIVATE-NOTES\n"

static char scratch[1024];
static int mine; /* The trust of what this user owns. */

/* An absolute path in the scratch directory; a few may be in use at once. */
static const char *in(const char *relative) {
    static char paths[8][MW_PATH + 1];
    static unsigned next;
    char *path = paths[next++ % 8];
    int n = snprintf(path, MW_PATH + 1, "%s/%s", scratch, relative);
    assert(n > 0 && n <= (int)MW_PATH);
    return path;
}
static void wipe(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) { assert(!unlink(path)); return; }
    assert(!chmod(path, 0700));
    DIR *d = opendir(path); assert(d);
    for (struct dirent *e; (e = readdir(d));) {
        char child[MW_PATH + 1];
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int n = snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        assert(n > 0 && (size_t)n < sizeof(child));
        wipe(child);
    }
    closedir(d);
    assert(!rmdir(path));
}
static void begin(void) {
    const char *base = getenv("TMPDIR");
    char made[1024], resolved[PATH_MAX + 1];
    int n = snprintf(made, sizeof(made), "%s/manwise-check.XXXXXX", base && *base == '/' ? base : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(made) && mkdtemp(made));
    /* Without links, so that a path is its own real path unless a case adds one. */
    assert(realpath(made, resolved) && strlen(resolved) < sizeof(scratch));
    snprintf(scratch, sizeof(scratch), "%s", resolved);
    mine = geteuid() ? MW_TRUST_USER : MW_TRUST_SYSTEM;
}
static void finish(void) { wipe(scratch); }
/* Makes every directory of a relative path. */
static void directory(const char *relative) {
    char path[MW_PATH + 1];
    snprintf(path, sizeof(path), "%s", in(relative));
    for (char *p = path + strlen(scratch) + 1;; p++) {
        if (*p && *p != '/') continue;
        char kept = *p; *p = '\0';
        assert(!mkdir(path, 0755) || errno == EEXIST);
        if (!kept) break;
        *p = kept;
    }
}
static void store(const char *relative, const void *data, size_t size) {
    char parent[MW_PATH + 1];
    snprintf(parent, sizeof(parent), "%s", relative);
    char *slash = strrchr(parent, '/');
    if (slash) { *slash = '\0'; directory(parent); }
    int fd = open(in(relative), O_WRONLY | O_CREAT | O_TRUNC, 0644); assert(fd >= 0);
    for (size_t sent = 0; sent < size;) {
        ssize_t n = write(fd, (const char *)data + sent, size - sent); assert(n > 0);
        sent += (size_t)n;
    }
    assert(!close(fd));
}
static void page(const char *relative, const char *text) { store(relative, text, strlen(text)); }
static void link_to(const char *target, const char *relative) { unlink(in(relative)); assert(!symlink(target, in(relative))); }
static void digest_of(const void *data, size_t size, char hex[65]) {
    mw_sha256 hash; mw_sha256_init(&hash); mw_sha256_update(&hash, data, size); mw_sha256_final(&hash, hex);
}

typedef struct {
    const char *code;   /* NULL when the manual was loaded. */
    char message[768];
    mw_source source;
    char *usable, *text; /* The usable candidates, and the text the formatter would be given. */
    size_t size;
} loaded;
static loaded load(const char *candidates, const char *subsection) {
    loaded l;
    memset(&l, 0, sizeof(l));
    FILE *file = tmpfile(); assert(file);
    mw_load request = {candidates, subsection, fileno(file), MW_TRUST_SHARED};
    char *report = mw_source_load(&request); assert(report);
    l.code = mw_source_report(report, strlen(report), candidates, &l.source, &l.usable, l.message, sizeof(l.message));
    free(report);
    off_t end = lseek(fileno(file), 0, SEEK_END); assert(end >= 0);
    l.size = (size_t)end; l.text = mw_alloc(l.size + 1);
    assert(!lseek(fileno(file), 0, SEEK_SET));
    for (size_t got = 0; got < l.size;) {
        ssize_t n = read(fileno(file), l.text + got, l.size - got); assert(n > 0);
        got += (size_t)n;
    }
    fclose(file);
    if (l.code) assert(*l.message && !l.usable && !l.source.path);
    else assert(l.source.path && l.source.real && l.source.root && strlen(l.source.sha256) == 64 && l.usable);
    return l;
}
static void release(loaded *l) { mw_source_free(&l->source); free(l->usable); free(l->text); memset(l, 0, sizeof(*l)); }
/* Loads one file and expects an error code, or NULL for success; returns the trust it was given. */
static int expect(const char *relative, const char *code) {
    loaded l = load(in(relative), NULL);
    if (code ? !l.code || strcmp(l.code, code) : l.code != NULL) {
        fprintf(stderr, "%s: expected %s, got %s (%s)\n", relative, code ? code : "a manual", l.code ? l.code : "a manual", l.message);
        abort();
    }
    if (code && (!strcmp(code, "unsafe_source") || !strcmp(code, "untrusted_source")))
        assert(strstr(l.message, "Tell the user; do not work around it."));
    int trust = l.source.trust;
    release(&l);
    return trust;
}
static void expect_text(const char *relative, const char *text) {
    loaded l = load(in(relative), NULL);
    if (l.code || l.size != strlen(text) || memcmp(l.text, text, l.size)) {
        fprintf(stderr, "%s: expected text\n%s\ngot %s\n%.*s\n", relative, text, l.code ? l.code : "", (int)l.size, l.text);
        abort();
    }
    release(&l);
}

static void shape(void) {
    const char *sections[] = {"1", "0", "0p", "3ssl", "9P", "n", "ntcl", "l", "p", "o", "tcl", NULL};
    const char *others[] = {"", "t", "tc", "tcl1", "po", "pp", "o1", "x", "-P", "1:2", "3.1", "12345678901234567", NULL};
    const char *held[] = {"man1", "man0", "man0p", "man3ssl", "mann", "manl", "manp", "mano", "mantcl", "man1234567890123456", NULL};
    const char *loose[] = {"man", "manners", "manx", "mann1", "manpp", "mantc", "mantcl2", "man1.x", "man-1", "Man1", "cat1", "man12345678901234567", NULL};
    for (size_t i = 0; sections[i]; i++) assert(mw_section(sections[i]));
    for (size_t i = 0; others[i]; i++) assert(!mw_section(others[i]));
    assert(!mw_section(NULL));
    for (size_t i = 0; held[i]; i++) assert(mw_section_directory(held[i], strlen(held[i])));
    for (size_t i = 0; loose[i]; i++) assert(!mw_section_directory(loose[i], strlen(loose[i])));
    assert(!mw_section_directory("man\0", 4) && !mw_section_directory("man1", 3));

    const char *path = "/usr/share/man/man1/ls.1"; assert(mw_source_root(path, strlen(path)) == 14);
    path = "/man1/x.1"; assert(mw_source_root(path, strlen(path)) == 1);
    path = "/a/mantcl/after.tcl"; assert(mw_source_root(path, strlen(path)) == 2);
    path = "/a/manners/todo"; assert(!mw_source_root(path, strlen(path)));
    path = "/a/man1/"; assert(!mw_source_root(path, strlen(path)));
    path = "/a/man1"; assert(!mw_source_root(path, strlen(path)));
    path = "man1/x.1"; assert(!mw_source_root(path, strlen(path)));
    assert(!mw_source_root("", 0));

    /* Punctuation is refused in the last two names only; "[" is test(1). */
    const char *plain[] = {"/usr/share/man/man1/ls.1", "/John's Mac/Tools (old)/R&D/com~apple~CloudDocs/C#/a[1]/man1/ls.1",
        "/a/man1/[.1", "/a/man1/[.1.gz", "/a/[b/man1/x.1", "/x", "/a b/man1/git-commit.1", "/a/man1/caf\xc3\xa9.1",
        "/a/man1/x+y=z,@%:.1", NULL};
    const char *marked[] = {"", "a/man1/x.1", "/a/man(1)/x.1", "/a/man1/x$(id).1", "/a/man1/x;y.1", "/a/man1/x`y`.1", "/a/man1/x'y.1",
        "/a/man1/x\"y.1", "/a/man1/x\\y.1", "/a/man1/[x.1", "/a/man1/x[.1", "/a/man1/x*.1", "/a/man1/~x.1", "/a/man1/#x.1",
        "/a\n/man1/x.1", "/a/b\x7f/man1/x.1", "/a/man1/x\t.1", "/a\xe2\x80\xae/b/man1/x.1", "/a/man1/x.1\xf3\xa0\x81\x89",
        "/a/man1/\xc3.1", "/a/man1/\xed\xa0\x80.1", "/a/\xc2\xa0/man1/x.1", NULL};
    for (size_t i = 0; plain[i]; i++) assert(mw_source_plain(plain[i], strlen(plain[i])));
    for (size_t i = 0; marked[i]; i++) assert(!mw_source_plain(marked[i], strlen(marked[i])));
    assert(!mw_source_plain("/a/man1/x\0y", 11));
    char *deep = mw_alloc(MW_PATH + 2);
    memset(deep, 'd', MW_PATH + 1); deep[0] = '/'; deep[MW_PATH - 6] = '/';
    assert(mw_source_plain(deep, MW_PATH) && !mw_source_plain(deep, MW_PATH + 1));
    free(deep);

    char section[17];
    struct { const char *path, *section; } named[] = {
        {"/m/man0p/stdio.h.0p", "0p"}, {"/m/man0/intro0.0", "0"}, {"/m/mantcl/after.tcl", "tcl"}, {"/m/manp/pee.p", "p"},
        {"/m/mano/oh.o", "o"}, {"/m/mann/format.ntcl.gz", "ntcl"}, {"/m/man1/config.o", "1"}, {"/m/manp/foo.pl", "p"},
        {"/m/manners/todo.n", "n"}, {"/m/pages/wise.1", "1"}, {"/m/cat1/ls.0", ""}, {"/m/pages/notes.o", ""},
        {"/m/pages/x.tcl", ""}, {"/m/manners/todo", ""}, {NULL, NULL}};
    for (size_t i = 0; named[i].path; i++) {
        int found = mw_source_section(named[i].path, strlen(named[i].path), section);
        assert(found == (*named[i].section != '\0') && !strcmp(section, named[i].section));
    }
    puts("section, directory and path shape checks passed");
}

static void trust(void) {
    const uid_t self = 501, other = 502;
    struct { mode_t mode; uid_t owner; gid_t group; uid_t as; int trust; } cases[] = {
        {S_IFDIR | 0755, 0, 0, self, MW_TRUST_SYSTEM}, {S_IFREG | 0644, 0, 0, self, MW_TRUST_SYSTEM},
        /* A group other than root's that may write: no longer only root. */
        {S_IFDIR | 0775, 0, 0, self, MW_TRUST_SYSTEM}, {S_IFDIR | 0775, 0, 80, self, MW_TRUST_USER},
        {S_IFREG | 0664, 0, 20, self, MW_TRUST_USER}, {S_IFREG | 0664, 0, 0, self, MW_TRUST_SYSTEM},
        /* Everyone may write. A sticky directory guards its entries; a sticky file guards nothing. */
        {S_IFDIR | 0777, 0, 0, self, MW_TRUST_SHARED}, {S_IFDIR | 01777, 0, 0, self, MW_TRUST_SYSTEM},
        {S_IFDIR | 01775, 0, 80, self, MW_TRUST_SYSTEM}, {S_IFREG | 0666, 0, 0, self, MW_TRUST_SHARED},
        {S_IFREG | 01666, 0, 0, self, MW_TRUST_SHARED}, {S_IFREG | 01664, 0, 20, self, MW_TRUST_USER},
        /* The user's own. */
        {S_IFDIR | 0755, self, 20, self, MW_TRUST_USER}, {S_IFDIR | 0700, self, 0, self, MW_TRUST_USER},
        {S_IFDIR | 0777, self, 20, self, MW_TRUST_SHARED}, {S_IFDIR | 01777, self, 20, self, MW_TRUST_USER},
        {S_IFREG | 0644, self, 20, self, MW_TRUST_USER}, {S_IFREG | 0646, self, 20, self, MW_TRUST_SHARED},
        /* Another user's, whatever its mode. */
        {S_IFDIR | 0755, other, 20, self, MW_TRUST_SHARED}, {S_IFREG | 0600, other, 0, self, MW_TRUST_SHARED},
        {S_IFDIR | 01777, other, 0, self, MW_TRUST_SHARED},
        /* A link's permission bits mean nothing; its owner made it. */
        {S_IFLNK | 0777, 0, 20, self, MW_TRUST_SYSTEM}, {S_IFLNK | 0777, self, 20, self, MW_TRUST_USER},
        {S_IFLNK | 0777, other, 20, self, MW_TRUST_SHARED},
        /* A server run by root trusts only root. */
        {S_IFDIR | 0755, 0, 0, 0, MW_TRUST_SYSTEM}, {S_IFDIR | 0755, self, 20, 0, MW_TRUST_SHARED},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        assert(mw_trust_of(cases[i].mode, cases[i].owner, cases[i].group, cases[i].as) == cases[i].trust);
    assert(!strcmp(mw_trust_name(MW_TRUST_SYSTEM), "system") && !strcmp(mw_trust_name(MW_TRUST_USER), "user") &&
        !strcmp(mw_trust_name(MW_TRUST_SHARED), "shared"));

    /* The same from real objects: every directory, link and file on the way counts, the worst one wins. */
    begin();
    page("r/man1/wise.1", PAGE);
    assert(expect("r/man1/wise.1", NULL) == mine);
    assert(!chmod(in("r/man1/wise.1"), 0666)); assert(expect("r/man1/wise.1", NULL) == MW_TRUST_SHARED);
    assert(!chmod(in("r/man1/wise.1"), 0644));
    assert(!chmod(in("r/man1"), 0777)); assert(expect("r/man1/wise.1", NULL) == MW_TRUST_SHARED);
    assert(!chmod(in("r/man1"), 01777)); assert(expect("r/man1/wise.1", NULL) == mine);
    assert(!chmod(in("r/man1"), 0755));
    assert(!chmod(in("r"), 0777)); assert(expect("r/man1/wise.1", NULL) == MW_TRUST_SHARED);
    assert(!chmod(in("r"), 0755));
    /* A link in a directory anyone can write could have been made by anyone, wherever it leads. */
    page("s/man1/wise.1", PAGE); directory("t/man1");
    link_to(in("s/man1/wise.1"), "t/man1/wise.1");
    assert(expect("t/man1/wise.1", NULL) == mine);
    assert(!chmod(in("t/man1"), 0777)); assert(expect("t/man1/wise.1", NULL) == MW_TRUST_SHARED);
    assert(!chmod(in("t/man1"), 0755));
    /* So could a file that a link leads to through such a directory. */
    assert(!chmod(in("s"), 0777)); assert(expect("t/man1/wise.1", NULL) == MW_TRUST_SHARED);
    assert(!chmod(in("s"), 0755));
    /* A group that may write makes a file the user's at best; it is never worse than that for it. */
    gid_t groups[64];
    int count = getgroups(64, groups);
    for (int i = 0; i < count; i++) {
        if (!groups[i] || chown(in("r/man1"), (uid_t)-1, groups[i])) continue;
        assert(!chmod(in("r/man1"), 0775)); assert(expect("r/man1/wise.1", NULL) == MW_TRUST_USER);
        break;
    }
    finish();
    puts("trust checks passed: owner, group and world permissions, sticky directories and links");
}

static void walk(void) {
    char path[MW_PATH + 1], name[256];
    begin();
    page("r/man1/wise.1", PAGE);
    loaded l = load(in("r/man1/wise.1"), NULL);
    char digest[65]; digest_of(PAGE, strlen(PAGE), digest);
    assert(!l.code && !strcmp(l.source.real, in("r/man1/wise.1")) && !strcmp(l.source.path, l.source.real));
    assert(!strcmp(l.source.root, in("r")) && !strcmp(l.source.sha256, digest) && l.source.bytes == strlen(PAGE));
    assert(l.source.modified > 0 && !l.source.include_count && !strcmp(l.usable, in("r/man1/wise.1")));
    assert(l.size == strlen(PAGE) && !memcmp(l.text, PAGE, l.size));
    release(&l);

    /* Links are followed here: relative ones from their directory, absolute ones from the root, in chains. */
    page("store/share/man/man1/wise.1", PAGE); directory("r/man3");
    link_to("../../store/share/man/man1/wise.1", "r/man3/relative.3");
    link_to(in("store/share/man/man1/wise.1"), "r/man3/absolute.3");
    link_to("relative.3", "r/man3/chain.3");
    link_to("../man3/./chain.3", "r/man3/longer.3");
    link_to(in("r"), "alias"); /* A directory reached through a link. */
    const char *through[] = {"r/man3/relative.3", "r/man3/absolute.3", "r/man3/chain.3", "r/man3/longer.3", "alias/man3/longer.3", NULL};
    for (size_t i = 0; through[i]; i++) {
        l = load(in(through[i]), NULL);
        assert(!l.code && !strcmp(l.source.path, in(through[i])) && !strcmp(l.source.real, in("store/share/man/man1/wise.1")));
        assert(l.source.trust == mine && !strcmp(l.source.sha256, digest));
        release(&l);
    }
    /* At most 32 links on the way; the system gives up at about the same number. */
    link_to("wise.1", "r/man1/hop0.1");
    for (int i = 1; i <= 32; i++) {
        char target[32], made[48];
        snprintf(target, sizeof(target), "hop%d.1", i - 1); snprintf(made, sizeof(made), "r/man1/hop%d.1", i);
        link_to(target, made);
    }
    assert(expect("r/man1/hop31.1", NULL) == mine);
    l = load(in("r/man1/hop32.1"), NULL); assert(l.code && strcmp(l.code, "not_found")); release(&l);
    link_to("loop2.1", "r/man1/loop1.1"); link_to("loop1.1", "r/man1/loop2.1");
    l = load(in("r/man1/loop1.1"), NULL); assert(l.code); release(&l);
    link_to("nowhere.1", "r/man1/dangling.1");
    l = load(in("r/man1/dangling.1"), NULL); assert(l.code); release(&l);

    /* ".." is the physical parent, as the system has it: of the directory a link led to, not of the link. */
    page("elsewhere/man1/wise.1", ".TH ELSEWHERE 1\n"); directory("elsewhere/deep");
    link_to(in("elsewhere/deep"), "r/hop");
    snprintf(path, sizeof(path), "%s/r/man1/../man1/./wise.1", scratch);
    l = load(path, NULL); assert(!l.code && !strcmp(l.source.real, in("r/man1/wise.1")) && !strcmp(l.source.path, path)); release(&l);
    snprintf(path, sizeof(path), "%s/r/hop/../man1/wise.1", scratch);
    l = load(path, NULL); assert(!l.code && !strcmp(l.source.real, in("elsewhere/man1/wise.1")) && !strncmp(l.text, ".TH ELSEWHERE", 13)); release(&l);
    snprintf(path, sizeof(path), "/../..%s//r///man1/wise.1", scratch);
    l = load(path, NULL); assert(!l.code && !strcmp(l.source.real, in("r/man1/wise.1"))); release(&l);

    /* A file is not a directory: nothing may follow it, a slash included, in a path or in a link. */
    page("r/man1/stub.1", ".so man7/slash.7\n"); page("r/man7/target.7", PAGE);
    link_to("target.7/", "r/man7/slash.7");
    l = load(in("r/man1/stub.1"), NULL); assert(l.code && !strcmp(l.code, "not_found") && strstr(l.message, "man7/slash.7")); release(&l);
    snprintf(path, sizeof(path), "%s/r/man1/wise.1/", scratch);
    l = load(path, NULL); assert(l.code); release(&l);
    l = load(in("r/man1"), NULL); assert(l.code); release(&l); /* A directory is not a manual. */

    /* What is not a regular file is not read, and does not hide a manual listed after it. */
    assert(!mkfifo(in("r/man3/pipe.3"), 0644));
    snprintf(path, sizeof(path), "%s\n%s\n", in("r/man3/pipe.3"), in("r/man1/wise.1"));
    l = load(path, NULL); assert(!l.code && !strcmp(l.source.path, in("r/man1/wise.1")) && !strcmp(l.usable, in("r/man1/wise.1"))); release(&l);
    l = load(in("r/man3/pipe.3"), NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);
    page("r/man1/pipes.1", ".so man3/pipe.3\n"); assert(expect("r/man1/pipes.1", "unsafe_source") == 0);
    page("r/man1/dirs.1", ".so man3/sub.3\n"); directory("r/man3/sub.3"); expect("r/man1/dirs.1", "unsafe_source");
    if (geteuid()) {
        page("r/man1/locked.1", PAGE); assert(!chmod(in("r/man1/locked.1"), 0));
        l = load(in("r/man1/locked.1"), NULL); assert(l.code && !strcmp(l.code, "backend_error") && strstr(l.message, "could not be read")); release(&l);
    }

    /* The first usable candidate is the manual; a subsection asks for an exact section. */
    page("r/man3/wise.3", ".TH WISE 3\n"); page("r/man3/wise.3ssl", ".TH WISE 3ssl\n");
    snprintf(path, sizeof(path), "%s\n%s\n%s", in("r/man3/missing.3"), in("r/man3/wise.3"), in("r/man3/wise.3ssl"));
    l = load(path, NULL); assert(!l.code && !strcmp(l.source.path, in("r/man3/wise.3")));
    snprintf(name, sizeof(name), "%s", in("r/man3/wise.3"));
    assert(!strncmp(l.usable, name, strlen(name)) && l.usable[strlen(name)] == '\n' && !strcmp(l.usable + strlen(name) + 1, in("r/man3/wise.3ssl")));
    release(&l);
    l = load(path, "3ssl"); assert(!l.code && !strcmp(l.source.path, in("r/man3/wise.3ssl"))); release(&l);
    l = load(path, "3tls"); assert(l.code && !strcmp(l.code, "not_found") && strstr(l.message, "subsection")); release(&l);
    l = load(in("r/man3/missing.3"), NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);
    l = load("", NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);
    l = load("relative/man1/wise.1", NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);

    /* Long names and long paths, up to what the system itself takes. */
    memset(name, 'n', 255); name[255] = '\0'; memcpy(name + 250, ".1", 3);
    snprintf(path, sizeof(path), "r/man1/%s", name);
    page(path, PAGE); assert(expect(path, NULL) == mine);
    char longer[900] = "long";
    for (int i = 0; i < 4; i++) { size_t used = strlen(longer); longer[used] = '/'; memset(longer + used + 1, 'd', 120); longer[used + 121] = '\0'; }
    snprintf(path, sizeof(path), "%s/man1/wise.1", longer);
    page(path, PAGE);
    l = load(in(path), NULL); assert(!l.code && !strcmp(l.source.real, in(path))); release(&l);
    char *huge = mw_alloc(MW_PATH + 64);
    memset(huge, 'h', MW_PATH + 32); huge[0] = '/';
    l = load(huge, NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);
    free(huge);

    /* A name with characters the reader would not see as written is refused, whoever lists it. */
    page("r/man1/odd\xe2\x80\xae.1", PAGE); expect("r/man1/odd\xe2\x80\xae.1", "unsafe_source");
    page("r/man1/odd$(id).1", PAGE); expect("r/man1/odd$(id).1", "unsafe_source");
    page("odd's (dir)/R&D/man1/wise.1", PAGE); assert(expect("odd's (dir)/R&D/man1/wise.1", NULL) == mine);
    page("r/man1/[.1", PAGE); assert(expect("r/man1/[.1", NULL) == mine);
    /* So is a real path that has them, behind a link with a plain name. */
    page("store/man1/real$(id).1", PAGE); link_to(in("store/man1/real$(id).1"), "r/man1/plain.1"); expect("r/man1/plain.1", "unsafe_source");
    finish();
    puts("path walk checks passed: links, parents, loops, trailing slashes, special files and long paths");
}

static void outside(void) {
    begin();
    /* A link may lead out of the manual directories to a manual: man(7) and mdoc(7) set a title. */
    const char *manuals[] = {PAGE, ".Dd May 1, 2026\n.Dt WISE 1\n", ".\\\" comment\n\n'TH WISE 1\n", ".  TH WISE 1\n", "text\n.TH\n", NULL};
    const char *others[] = {NOTES, "", "SECRET=1\n.THX\n", "x.TH WISE 1\n", " .TH WISE 1\n", ".Th WISE 1\n", ".so man1/wise.1\n", "TH WISE 1\n", NULL};
    directory("r/man1"); directory("r/manl"); directory("pages");
    link_to("../../pages/wise.1", "r/man1/wise.1");
    for (size_t i = 0; manuals[i]; i++) {
        page("pages/wise.1", manuals[i]);
        loaded l = load(in("r/man1/wise.1"), NULL);
        assert(!l.code && !strcmp(l.source.real, in("pages/wise.1")) && !strcmp(l.source.root, in("r")) && l.source.trust == mine);
        release(&l);
    }
    for (size_t i = 0; others[i]; i++) { page("pages/wise.1", others[i]); expect("r/man1/wise.1", "unsafe_source"); }
    /* Its name proves nothing: a private file named like a manual of that section is still not one. */
    page("project/.env.local", "TOKEN=" NOTES); link_to("../../project/.env.local", "r/manl/setup.l"); expect("r/manl/setup.l", "unsafe_source");
    page("project/history.1", NOTES); link_to("../../project/history.1", "r/man1/history.1"); expect("r/man1/history.1", "unsafe_source");
    /* And a manual named like anything is one. */
    page("pages/notes.txt", PAGE); link_to("../../pages/notes.txt", "r/man1/named.1"); assert(expect("r/man1/named.1", NULL) == mine);
    /* A link that anyone could have made must stay inside manual directories, manual or not. */
    page("pages/wise.1", PAGE);
    assert(!chmod(in("r/man1"), 0777)); expect("r/man1/wise.1", "unsafe_source"); assert(!chmod(in("r/man1"), 0755));
    assert(!chmod(in("pages"), 0777)); expect("r/man1/wise.1", "unsafe_source"); assert(!chmod(in("pages"), 0755));
    /* A viewer may name the file a link leads to (man-db does): the same rule holds without the link. */
    loaded l = load(in("pages/wise.1"), NULL);
    assert(!l.code && !*l.source.root && !strcmp(l.source.path, in("pages/wise.1")) && !strcmp(l.source.real, l.source.path));
    release(&l);
    expect("project/history.1", "unsafe_source");
    /* A directory that only looks like a section directory is outside too. */
    page("r/manners/todo", NOTES); link_to("../manners/todo", "r/man1/todo.1"); expect("r/man1/todo.1", "unsafe_source");
    expect("r/manners/todo", "unsafe_source");
    /* Files that are in a manual directory are not held to their text. */
    page("store/man1/plain.1", "no title here\n"); link_to(in("store/man1/plain.1"), "r/man1/plain.1"); assert(expect("r/man1/plain.1", NULL) == mine);
    finish();
    puts("link-out checks passed: a file outside manual directories must be a manual that only root or the user placed");
}

static void includes(void) {
    char digest[65], path[MW_PATH + 1];
    begin();
    page("r/man7/common.7", "COMMON\n"); page("r/man1/main.1", ".TH MAIN 1\n.so man7/common.7\nAFTER\n");
    loaded l = load(in("r/man1/main.1"), NULL);
    digest_of("COMMON\n", 7, digest);
    assert(!l.code && l.source.include_count == 1 && !strcmp(l.source.includes[0].path, in("r/man7/common.7")));
    assert(!strcmp(l.source.includes[0].sha256, digest) && l.source.trust == mine);
    assert(l.size == 24 && !memcmp(l.text, ".TH MAIN 1\nCOMMON\nAFTER\n", 24));
    digest_of(".TH MAIN 1\n.so man7/common.7\nAFTER\n", 35, digest); assert(!strcmp(l.source.sha256, digest)); /* Of the file as stored. */
    release(&l);

    /* How a request may be spelled, and what is not one. */
    page("r/man1/a.1", "'so man7/common.7\n"); expect_text("r/man1/a.1", "COMMON\n");
    page("r/man1/a.1", ".  so\t man7/common.7 \\\" why\nX\n"); expect_text("r/man1/a.1", "COMMON\nX\n");
    page("r/man1/a.1", ".so man7/common.7\r\nX\r\n"); expect_text("r/man1/a.1", "COMMON\nX\r\n");
    page("r/man1/a.1", "X\n.so man7/common.7"); expect_text("r/man1/a.1", "X\nCOMMON\n"); /* The last line, unfinished. */
    page("r/man1/a.1", ".so\n.so \t\n so man7/common.7\n.SO man7/common.7\n.if 1 .so man7/common.7\n.sp\n.s\n");
    expect_text("r/man1/a.1", ".so\n.so \t\n so man7/common.7\n.SO man7/common.7\n.if 1 .so man7/common.7\n.sp\n.s\n");
    page("r/man1/a.1", "'soman7/common.7\n. soman7/common.7\n"); expect_text("r/man1/a.1", "'soman7/common.7\n. soman7/common.7\n");
    page("r/man1/a.1", ".soman7/common.7\n");
#ifdef __APPLE__
    expect_text("r/man1/a.1", ".soman7/common.7\n"); /* mandoc: a request named soman7/common.7. */
#else
    expect_text("r/man1/a.1", "COMMON\n"); /* man-db: an include, so it is resolved and checked here. */
    page("r/man1/a.1", ".so/etc/hostname\n"); expect("r/man1/a.1", "unsafe_source");
#endif

    /* A bare name is a file beside the page; a compressed file stands in for a missing name. */
    page("r/man1/beside.1", "BESIDE\n"); page("r/man1/a.1", ".so beside.1\n"); expect_text("r/man1/a.1", "BESIDE\n");
    static const unsigned char packed[] = {0x1f,0x8b,0x08,0x00,0x00,0x00,0x00,0x00,0x02,0xff,0xd3,0x0b,0xf1,0x50,0x88,0x72,0x75,0x51,0x30,0xe4,
        0xd2,0x0b,0xf6,0x50,0xf0,0x73,0xf4,0x75,0xe5,0xaa,0x4a,0x4d,0x51,0x88,0xd1,0x55,0x48,0x54,0x48,0xce,0xcf,0x2d,0x28,0x4a,0x2d,0x2e,
        0x06,0xf2,0x0b,0x12,0xd3,0x53,0xb9,0x00,0x83,0x8d,0xa4,0x5a,0x2c,0x00,0x00,0x00};
    if (!access("/usr/bin/gzip", X_OK) || !access("/bin/gzip", X_OK)) {
        store("r/man7/zed.7.gz", packed, sizeof(packed)); page("r/man1/a.1", ".so man7/zed.7\n");
        l = load(in("r/man1/a.1"), NULL);
        assert(!l.code && !strcmp(l.source.includes[0].path, in("r/man7/zed.7.gz")) && !strncmp(l.text, ".TH ZED 1\n", 10));
        release(&l);
    }

    /* Before a first include, lines that print nothing are left out, so that the included page's first line leads. */
    page("r/man1/a.1", ".\\\" a comment\n'\\\" t\n\n.\n.so man7/common.7\n.\\\" kept\nX\n"); expect_text("r/man1/a.1", "COMMON\n.\\\" kept\nX\n");
    page("r/man1/a.1", ".\\\" a comment\nX\n.so man7/common.7\n"); expect_text("r/man1/a.1", ".\\\" a comment\nX\nCOMMON\n");
    page("r/man1/a.1", ".\\\" a comment\n\n"); expect_text("r/man1/a.1", ".\\\" a comment\n\n");
    /* An included page's text ends its line; the page that includes nothing is passed on as it is. */
    page("r/man7/open.7", "OPEN"); page("r/man1/a.1", "A\n.so man7/open.7\nB"); expect_text("r/man1/a.1", "A\nOPEN\nB");
    page("r/man7/empty.7", ""); page("r/man1/a.1", "A\n.so man7/empty.7\nB\n"); expect_text("r/man1/a.1", "A\nB\n");

    /* Includes nest, are listed once each, and may be included twice. */
    page("r/man7/outer.7", "OUTER\n.so man7/common.7\n"); page("r/man1/a.1", ".so man7/outer.7\n.so man7/common.7\n.so man7/common.7\n");
    l = load(in("r/man1/a.1"), NULL);
    assert(!l.code && l.source.include_count == 2 && !strcmp(l.source.includes[0].path, in("r/man7/outer.7")) &&
        !strcmp(l.source.includes[1].path, in("r/man7/common.7")));
    assert(l.size == 27 && !memcmp(l.text, "OUTER\nCOMMON\nCOMMON\nCOMMON\n", 27));
    release(&l);

    /* Names that are not a plain FILE or man<section>/FILE refuse the manual: groff would read an absolute one. */
    const char *refused[] = {"/etc/hostname", "../man7/common.7", "man7/../man7/common.7", "./common.7", "man7/./common.7", "man7//common.7",
        "man7/", "a/b/c", "pages/common.7", "manners/common.7", "\"man7/common.7\"", "man7/com$mon.7", "man7/c\\-n.7", "man7/c\x01n.7",
        "man7/c\xe2\x80\xaen.7", "..", ".", NULL};
    page("r/pages/common.7", "COMMON\n"); page("r/manners/common.7", "COMMON\n");
    for (size_t i = 0; refused[i]; i++) {
        snprintf(path, sizeof(path), ".so %s\n", refused[i]);
        page("r/man1/a.1", path); expect("r/man1/a.1", "unsafe_source");
    }
    char name[300];
    memset(name, 'n', sizeof(name)); memcpy(name, ".so man7/", 9); name[9 + 251] = '\n'; name[9 + 252] = '\0'; /* 256 bytes of name. */
    page("r/man1/a.1", name); expect("r/man1/a.1", "unsafe_source");
    store("r/man1/a.1", ".so man7/com\0mon.7\n", 19); expect("r/man1/a.1", "unsafe_source");

    /* A missing include is named. Another manual directory that has the name does not answer for it. */
    page("other/man7/only.7", "OTHER\n"); page("r/man1/a.1", ".so man7/only.7\n");
    l = load(in("r/man1/a.1"), NULL);
    assert(l.code && !strcmp(l.code, "not_found") && strstr(l.message, "man7/only.7") && !l.size);
    release(&l);
    snprintf(path, sizeof(path), "%s\n%s", in("other/man7/only.7"), in("r/man1/a.1"));
    l = load(path, "1"); assert(l.code && !strcmp(l.code, "not_found")); release(&l);

    /* What an include leads to is held to the same rules as the page: a link to a private file is refused. */
    page("vault/notes.txt", NOTES); link_to(in("vault/notes.txt"), "r/man1/k"); page("r/man1/a.1", ".TH A 1\n.so man1/k\n");
    l = load(in("r/man1/a.1"), NULL);
    assert(l.code && !strcmp(l.code, "unsafe_source") && strstr(l.message, "man1/k") && !memmem(l.text, l.size, "PRIVATE", 7));
    release(&l);
    link_to(in("vault"), "r/d"); page("r/man1/a.1", ".so d/notes.txt\n"); expect("r/man1/a.1", "unsafe_source");
    page("vault/real.7", PAGE); link_to(in("vault/real.7"), "r/man7/linked.7"); page("r/man1/a.1", ".so man7/linked.7\n"); expect_text("r/man1/a.1", PAGE);
    /* The least trusted file decides: an include that anyone could have replaced makes the manual shared. */
    page("r/man5/open.5", "OPEN\n"); page("r/man1/a.1", ".so man5/open.5\n");
    assert(expect("r/man1/a.1", NULL) == mine);
    assert(!chmod(in("r/man5"), 0777)); assert(expect("r/man1/a.1", NULL) == MW_TRUST_SHARED); assert(!chmod(in("r/man5"), 0755));

    /* A page outside the manual directories includes only from its own directory. */
    page("pages/wise.1", PAGE ".so helper.1\n"); page("pages/helper.1", ".TH HELPER 1\n"); expect_text("pages/wise.1", PAGE ".TH HELPER 1\n");
    page("pages/wise.1", PAGE ".so man7/common.7\n"); page("pages/man7/common.7", "COMMON\n"); expect("pages/wise.1", "unsafe_source");
    page("pages/wise.1", PAGE ".so plain.txt\n"); page("pages/plain.txt", NOTES); expect("pages/wise.1", "unsafe_source");
    finish();
    puts("include checks passed: spelling, names, placement, nesting, links and trust");
}

/* The same small page, compressed seven ways. */
#define ZED ".TH ZED 1\n.SH NAME\nzed \\- a compressed page\n"
static const struct { const char *name, *programs[3]; size_t size; unsigned char bytes[100]; } zed[] = {
    {"gzip", {"/usr/bin/gzip", "/bin/gzip", NULL}, 62, {0x1f,0x8b,0x08,0x00,0x00,0x00,0x00,0x00,0x02,0xff,0xd3,0x0b,0xf1,0x50,0x88,0x72,0x75,0x51,0x30,0xe4,
        0xd2,0x0b,0xf6,0x50,0xf0,0x73,0xf4,0x75,0xe5,0xaa,0x4a,0x4d,0x51,0x88,0xd1,0x55,0x48,0x54,0x48,0xce,0xcf,0x2d,0x28,0x4a,0x2d,0x2e,
        0x06,0xf2,0x0b,0x12,0xd3,0x53,0xb9,0x00,0x83,0x8d,0xa4,0x5a,0x2c,0x00,0x00,0x00}},
    {"compress", {"/usr/bin/gzip", "/bin/gzip", NULL}, 51, {0x1f,0x9d,0x90,0x2e,0xa8,0x20,0x01,0xa1,0xa5,0x08,0x11,0x10,0x31,0x14,0xb8,0x98,0x32,0xd0,0x49,0x90,
        0x26,0x45,0x14,0xe8,0x29,0x43,0x06,0x04,0x97,0x16,0x20,0xc2,0x80,0x18,0xf3,0xa6,0x0d,0x1c,0x39,0x65,0xe6,0xcc,0xa1,0x08,0x02,0x4e,
        0x98,0x33,0x65,0x14,0x00}},
#ifdef __APPLE__ /* Apple's gzip also reads bzip2, xz and lzip. */
#define ALSO "/usr/bin/gzip"
#else
#define ALSO NULL
#endif
    {"bzip2", {"/usr/bin/bzip2", "/bin/bzip2", ALSO}, 85, {0x42,0x5a,0x68,0x39,0x31,0x41,0x59,0x26,0x53,0x59,0xe2,0xbe,0x3d,0x81,0x00,0x00,0x06,0x5f,0x80,0x00,
        0x10,0x40,0x03,0x20,0x00,0x26,0x43,0x0c,0x14,0x2e,0x82,0xd8,0x10,0x20,0x00,0x31,0x40,0x00,0x01,0x93,0x20,0x8a,0x68,0x69,0xb1,0x23,
        0x47,0xe9,0x43,0x4d,0xea,0x9a,0xc2,0xab,0x24,0x28,0xcc,0x32,0x3d,0x9a,0xc3,0xa0,0x28,0x12,0x59,0x5e,0x41,0x3c,0x24,0xc1,0xc2,0x97,
        0xa3,0xf7,0xf8,0xbb,0x92,0x29,0xc2,0x84,0x87,0x15,0xf1,0xec,0x08}},
    {"xz", {"/usr/bin/xz", "/bin/xz", ALSO}, 100, {0xfd,0x37,0x7a,0x58,0x5a,0x00,0x00,0x04,0xe6,0xd6,0xb4,0x46,0x02,0x00,0x21,0x01,0x16,0x00,0x00,0x00,
        0x74,0x2f,0xe5,0xa3,0x01,0x00,0x2b,0x2e,0x54,0x48,0x20,0x5a,0x45,0x44,0x20,0x31,0x0a,0x2e,0x53,0x48,0x20,0x4e,0x41,0x4d,0x45,0x0a,
        0x7a,0x65,0x64,0x20,0x5c,0x2d,0x20,0x61,0x20,0x63,0x6f,0x6d,0x70,0x72,0x65,0x73,0x73,0x65,0x64,0x20,0x70,0x61,0x67,0x65,0x0a,0x00,
        0x41,0xe0,0x22,0x58,0x81,0xe3,0x4e,0xfb,0x00,0x01,0x44,0x2c,0xc9,0x53,0x4b,0x86,0x1f,0xb6,0xf3,0x7d,0x01,0x00,0x00,0x00,0x00,0x04,
        0x59,0x5a}},
    {"zstd", {"/usr/bin/zstd", "/bin/zstd", NULL}, 57, {0x28,0xb5,0x2f,0xfd,0x04,0x58,0x61,0x01,0x00,0x2e,0x54,0x48,0x20,0x5a,0x45,0x44,0x20,0x31,0x0a,0x2e,
        0x53,0x48,0x20,0x4e,0x41,0x4d,0x45,0x0a,0x7a,0x65,0x64,0x20,0x5c,0x2d,0x20,0x61,0x20,0x63,0x6f,0x6d,0x70,0x72,0x65,0x73,0x73,0x65,
        0x64,0x20,0x70,0x61,0x67,0x65,0x0a,0xc5,0xd8,0xf7,0xfc}},
    {"lzip", {"/usr/bin/lzip", "/bin/lzip", ALSO}, 81, {0x4c,0x5a,0x49,0x50,0x01,0x10,0x00,0x17,0x15,0x05,0x02,0x02,0x7b,0x5b,0x45,0x33,0x86,0x15,0x8e,0xba,
        0x51,0x54,0xed,0x97,0xf4,0x6d,0xc5,0x9f,0x93,0x58,0x12,0x33,0xa5,0x4d,0x20,0x7b,0xcd,0x96,0x5b,0x0f,0x64,0x1e,0x07,0x1c,0x21,0x7a,
        0x45,0x29,0xf7,0x6c,0xd9,0x49,0xf7,0x10,0xa0,0x8c,0xff,0xea,0xd6,0xb8,0x00,0x83,0x8d,0xa4,0x5a,0x2c,0x00,0x00,0x00,0x00,0x00,0x00,
        0x00,0x51,0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {"lzma", {"/usr/bin/xz", "/bin/xz", "/usr/bin/lzma"}, 68, {0x5d,0x00,0x00,0x80,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x17,0x15,0x05,0x02,0x02,0x7b,
        0x5b,0x45,0x33,0x86,0x15,0x8e,0xba,0x51,0x54,0xed,0x97,0xf4,0x6d,0xc5,0x9f,0x93,0x58,0x12,0x33,0xa5,0x4d,0x20,0x7b,0xcd,0x96,0x5b,
        0x0f,0x64,0x1e,0x07,0x1c,0x21,0x7a,0x45,0x29,0xf7,0x6c,0xd9,0x49,0xf7,0x10,0xa0,0x8c,0xff,0xea,0xd6,0xb8,0x00}},
};
/* The suffix an installed page of each format has, in the order above. */
static const char *const suffixes[] = {".gz", ".Z", ".bz2", ".xz", ".zst", ".lz", ".lzma"};
/* Runs a compressor from FROM to TO, both files, for making a large input. */
static int compress_file(const char *program, const char *from, const char *to) {
    pid_t pid = fork(); assert(pid >= 0);
    if (!pid) {
        int in_fd = open(from, O_RDONLY), out_fd = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        char *const argv[] = {(char *)program, "-c", NULL}, *const env[] = {NULL};
        if (in_fd < 0 || out_fd < 0 || dup2(in_fd, 0) < 0 || dup2(out_fd, 1) < 0) _exit(126);
        execve(program, argv, env);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && !WEXITSTATUS(status);
}
static void packed(void) {
    char digest[65], path[64], asking[64], request[128];
    size_t served = 0;
    begin();
    for (size_t i = 0; i < sizeof(zed) / sizeof(zed[0]); i++) {
        int installed = 0;
        for (size_t k = 0; k < 3 && zed[i].programs[k]; k++) if (!access(zed[i].programs[k], X_OK)) installed = 1;
        /* Known by how the file begins: the name says nothing, and may say something else. */
        snprintf(path, sizeof(path), "r/man1/zed%zu.1%s", i, i % 2 ? ".gz" : "");
        store(path, zed[i].bytes, zed[i].size);
        loaded l = load(in(path), NULL);
        if (installed) {
            digest_of(zed[i].bytes, zed[i].size, digest);
            assert(!l.code && l.size == strlen(ZED) && !memcmp(l.text, ZED, l.size));
            assert(!strcmp(l.source.sha256, digest) && l.source.bytes == zed[i].size); /* Of the bytes as stored. */
            served++;
        } else {
            assert(l.code && !strcmp(l.code, "backend_error") && strstr(l.message, zed[i].name) && strstr(l.message, "no program") && !l.size);
        }
        release(&l);
        /* An include by the plain name finds the compressed file, whichever suffix it has. */
        snprintf(path, sizeof(path), "r/man7/part%zu.7%s", i, suffixes[i]);
        store(path, zed[i].bytes, zed[i].size);
        snprintf(asking, sizeof(asking), "r/man1/asks%zu.1", i);
        snprintf(request, sizeof(request), PAGE ".so man7/part%zu.7\n", i);
        page(asking, request);
        l = load(in(asking), NULL);
        if (installed) {
            assert(!l.code && l.size == strlen(PAGE ZED) && !memcmp(l.text, PAGE ZED, l.size));
            assert(l.source.include_count == 1 && !strcmp(l.source.includes[0].path, in(path)));
        } else {
            assert(l.code && !strcmp(l.code, "backend_error") && strstr(l.message, "includes as man7/part") && strstr(l.message, zed[i].name));
        }
        release(&l);
    }
    const char *gzip = !access("/usr/bin/gzip", X_OK) ? "/usr/bin/gzip" : !access("/bin/gzip", X_OK) ? "/bin/gzip" : NULL;
    if (gzip) {
        /* A file that does not decompress is an error, not an empty or partial page. */
        store("r/man1/cut.1", zed[0].bytes, 40);
        loaded l = load(in("r/man1/cut.1"), NULL);
        assert(l.code && !strcmp(l.code, "backend_error") && strstr(l.message, "gzip") && strstr(l.message, "could not be decompressed") && !l.size);
        release(&l);
        store("r/man1/short.1", zed[0].bytes, 2);
        l = load(in("r/man1/short.1"), NULL); assert(l.code && !strcmp(l.code, "backend_error")); release(&l);
        /* What a small file expands to is bounded like any other text. */
        size_t size = MW_SOURCE_TEXT + 1;
        char *zeros = mw_alloc(size);
        memset(zeros, '\n', size);
        store("zeros", zeros, size); directory("r/man1");
        assert(compress_file(gzip, in("zeros"), in("r/man1/bomb.1.gz")));
        expect("r/man1/bomb.1.gz", "source_too_large");
        store("zeros", zeros, size - 1);
        assert(compress_file(gzip, in("zeros"), in("r/man1/full.1.gz")));
        l = load(in("r/man1/full.1.gz"), NULL); assert(!l.code && l.size == MW_SOURCE_TEXT); release(&l);
        free(zeros);
    }
    finish();
    printf("decompression checks passed: %zu of %zu formats have a program on this host\n", served, sizeof(zed) / sizeof(zed[0]));
}

static void limits(void) {
    char name[64], text[64];
    begin();
    /* One file: at most MW_SOURCE_FILE bytes, so that every file read has a digest. */
    char *large = mw_alloc(MW_SOURCE_FILE + 1);
    memset(large, 'x', MW_SOURCE_FILE + 1); memcpy(large, ".TH LARGE 1\n", 12);
    store("r/man1/exact.1", large, MW_SOURCE_FILE);
    loaded l = load(in("r/man1/exact.1"), NULL); assert(!l.code && l.source.bytes == MW_SOURCE_FILE && l.size == MW_SOURCE_FILE); release(&l);
    store("r/man1/over.1", large, MW_SOURCE_FILE + 1); expect("r/man1/over.1", "source_too_large");
    page("r/man1/a.1", ".so man1/over.1\n"); expect("r/man1/a.1", "source_too_large");
    /* All the files of one manual: at most MW_SOURCE_TEXT bytes. */
    page("r/man1/a.1", ".so man1/exact.1\n.so man1/exact.1\n.so man1/exact.1\n.so man1/exact.1\n");
    l = load(in("r/man1/a.1"), NULL); assert(l.code && !strcmp(l.code, "source_too_large")); release(&l);
    page("r/man1/a.1", ".so man1/exact.1\n.so man1/exact.1\n.so man1/exact.1\n");
    l = load(in("r/man1/a.1"), NULL); assert(!l.code && l.size == 3 * (size_t)MW_SOURCE_FILE + 3 && l.source.include_count == 1); release(&l);
    free(large);
    /* Depth: a chain of MW_INCLUDE_DEPTH includes below the manual, and no more; a loop is such a chain. */
    for (unsigned i = 0; i <= MW_INCLUDE_DEPTH + 1; i++) {
        snprintf(name, sizeof(name), "r/man7/level%u.7", i); snprintf(text, sizeof(text), "L%u\n.so man7/level%u.7\n", i, i + 1);
        page(name, i == MW_INCLUDE_DEPTH + 1 ? "END\n" : text);
    }
    page("r/man1/a.1", ".so man7/level2.7\n");
    l = load(in("r/man1/a.1"), NULL); assert(!l.code && l.source.include_count == MW_INCLUDE_DEPTH && strstr(l.text, "END")); release(&l);
    page("r/man1/a.1", ".so man7/level1.7\n"); expect("r/man1/a.1", "source_too_large");
    page("r/man7/self.7", ".so man7/self.7\n"); page("r/man1/a.1", ".so man7/self.7\n"); expect("r/man1/a.1", "source_too_large");
    /* Files: MW_INCLUDES of them, and no more. Every result lists their paths, which may come to MW_INCLUDE_PATHS bytes. */
    mw_buffer many = {.limit = 65536};
    size_t listed = 0;
    for (unsigned i = 0; i <= MW_INCLUDES; i++) {
        snprintf(name, sizeof(name), "r/man7/part%u.7", i); snprintf(text, sizeof(text), "P%u\n", i); page(name, text);
        if (i == MW_INCLUDES) {
            page("r/man1/a.1", many.data);
            l = load(in("r/man1/a.1"), NULL);
            /* Below a scratch directory with a very long name, the paths are too many bytes before the files are too many. */
            if (listed <= MW_INCLUDE_PATHS) assert(!l.code && l.source.include_count == MW_INCLUDES);
            else assert(l.code && !strcmp(l.code, "source_too_large"));
            release(&l);
        }
        listed += strlen(in(name));
        snprintf(text, sizeof(text), ".so man7/part%u.7\n", i); assert(mw_append(&many, text, strlen(text)));
    }
    page("r/man1/a.1", many.data); expect("r/man1/a.1", "source_too_large");
    mw_buffer_free(&many);
    /* The same bound, met by long paths before the count: 40 includes of more than 410 bytes each, then 8 of them. */
    char deep[512] = "deep/", line[64];
    memset(deep + 5, 'p', 200); memcpy(deep + 205, "/", 2); memset(deep + 206, 'q', 200); deep[406] = '\0';
    mw_buffer few = {.limit = 65536};
    for (unsigned i = 0; i < 40; i++) {
        char path[600];
        snprintf(path, sizeof(path), "%s/man7/part%u.7", deep, i); page(path, "P\n");
        if (i == 8) {
            snprintf(path, sizeof(path), "%s/man1/a.1", deep); page(path, few.data);
            l = load(in(path), NULL); assert(!l.code && l.source.include_count == 8); release(&l);
        }
        snprintf(line, sizeof(line), ".so man7/part%u.7\n", i); assert(mw_append(&few, line, strlen(line)));
    }
    char *whole = mw_alloc(strlen(deep) + 16);
    memcpy(whole, deep, strlen(deep)); memcpy(whole + strlen(deep), "/man1/a.1", 10);
    page(whole, few.data); expect(whole, "source_too_large");
    free(whole); mw_buffer_free(&few);
    finish();
    puts("limit checks passed: file size, total size, include depth and include count");
}

static const char *reported(const char *report, const char *candidates, char message[768]) {
    mw_source source; char *usable = NULL;
    const char *code = mw_source_report(report, strlen(report), candidates, &source, &usable, message, 768);
    assert(*message || !code);
    if (code) assert(!usable && !source.path);
    mw_source_free(&source); free(usable);
    return code;
}
static void report(void) {
    char message[768], text[2048];
    const char *two = "/m/man1/a.1\n/m/man3/a.3\n";
    #define SUM "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
    #define GOOD "\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[]"
    assert(!reported("{\"usable\":\"11\",\"chosen\":0," GOOD "}", two, message));
    assert(!reported("{\"usable\":\"01\",\"chosen\":1," GOOD "}", two, message));
    assert(!reported("{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":8388608,\"modified\":-5,\"trust\":2,"
        "\"includes\":[{\"source\":\"/m/man7/c.7\",\"sha256\":\"" SUM "\"}]}", two, message));
    assert(reported("{\"usable\":\"\",\"chosen\":0," GOOD "}", "", message));
    assert(reported("{\"usable\":\"1\",\"chosen\":0," GOOD "}", "/m/man1/a$.1", message));
    /* The loader read files this process does not trust: anything unexpected in its report is refused. */
    const char *bad[] = {"", "x", "[]", "{}", "{\"usable\":\"11\"}", "{\"usable\":\"1\",\"chosen\":0," GOOD "}",
        "{\"usable\":\"12\",\"chosen\":0," GOOD "}", "{\"usable\":11,\"chosen\":0," GOOD "}", "{\"usable\":\"01\",\"chosen\":0," GOOD "}",
        "{\"usable\":\"11\",\"chosen\":2," GOOD "}", "{\"usable\":\"11\",\"chosen\":-1," GOOD "}", "{\"usable\":\"11\",\"chosen\":0.0," GOOD "}",
        "{\"usable\":\"11\",\"chosen\":\"0\"," GOOD "}", "{\"usable\":\"11\",\"chosen\":0," GOOD ",\"extra\":1}",
        "{\"usable\":\"11\",\"chosen\":0," GOOD ",\"chosen\":0}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a$.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"E3B0\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":8388609,\"modified\":1,\"trust\":1,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1e3,\"trust\":1,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":3,\"includes\":[]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":{}}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[1]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,"
            "\"includes\":[{\"source\":\"/m/man7/c.7\"}]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,"
            "\"includes\":[{\"source\":\"/m/man7/c.7\",\"sha256\":\"" SUM "\",\"more\":1}]}",
        "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,"
            "\"includes\":[{\"source\":\"/m/man7/c\\u202e.7\",\"sha256\":\"" SUM "\"}]}",
        "{\"usable\":\"11\",\"failure\":99}", "{\"usable\":\"11\",\"failure\":-1}", "{\"usable\":\"11\",\"failure\":\"2\"}",
        "{\"usable\":\"11\",\"failure\":2,\"name\":\"/etc/hostname\"}", "{\"usable\":\"11\",\"failure\":2,\"name\":\"a\\nb\"}",
        "{\"usable\":\"11\",\"failure\":2,\"name\":7}", "{\"usable\":\"11\",\"failure\":9,\"format\":7}", "{\"usable\":\"1\",\"failure\":2}", NULL};
    for (size_t i = 0; bad[i]; i++) {
        const char *code = reported(bad[i], two, message);
        if (!code || strcmp(code, "backend_error") || !strstr(message, "gave no report")) { fprintf(stderr, "accepted: %s\n", bad[i]); abort(); }
    }
    mw_buffer many = {.limit = 65536};
    const char *opening = "{\"usable\":\"11\",\"chosen\":0,\"real\":\"/m/man1/a.1\",\"sha256\":\"" SUM "\",\"bytes\":0,\"modified\":1,\"trust\":1,\"includes\":[";
    assert(mw_append(&many, opening, strlen(opening)));
    for (unsigned i = 0; i <= MW_INCLUDES; i++) {
        if (i == MW_INCLUDES) {
            char *whole = mw_alloc(many.size + 3);
            memcpy(whole, many.data, many.size); memcpy(whole + many.size, "]}", 3);
            assert(!reported(whole, two, message));
            free(whole);
        }
        snprintf(text, sizeof(text), "%s{\"source\":\"/m/man7/c%u.7\",\"sha256\":\"" SUM "\"}", i ? "," : "", i);
        assert(mw_append(&many, text, strlen(text)));
    }
    assert(mw_append(&many, "]}", 2) && reported(many.data, two, message));
    mw_buffer_free(&many);
    /* Every reason has a code and words of the server's own; refusals end with what to do. */
    size_t reasons = 0;
    for (int i = 0; i < 64; i++) {
        snprintf(text, sizeof(text), "{\"usable\":\"11\",\"failure\":%d,\"name\":\"man7/common.7\",\"format\":3}", i);
        const char *code = reported(text, two, message);
        assert(code);
        if (strstr(message, "gave no report")) continue;
        reasons++;
        assert(strlen(message) > 20 && strlen(message) < 700 && message[strlen(message) - 1] == '.');
        if (!strcmp(code, "unsafe_source")) assert(strstr(message, "Tell the user; do not work around it."));
        /* A reason about one file names it; the others are whole sentences. */
        int whole = !strncmp(message, "No", 2) || !strncmp(message, "The manual for this topic", 25) || !strncmp(message, "Temporary", 9);
        assert(whole || !strncmp(message, "The file this manual includes as man7/common.7 is compressed with xz and ", 73));
    }
    assert(reasons >= 12);
    assert(!strcmp(reported("{\"usable\":\"11\",\"failure\":7}", two, message), "source_too_large"));
    assert(!strcmp(reported("{\"usable\":\"00\",\"failure\":0}", two, message), "backend_error") &&
        !strcmp(message, "None of the files that man -w named for this topic is a regular file."));
    assert(!strcmp(reported("{\"usable\":\"11\",\"failure\":2}", two, message), "not_found") && !strcmp(message, "The manual file for this topic was not there when it was read."));
    #undef GOOD
    #undef SUM
    puts("loader report checks passed: strict fields and fixed messages");
}

/* What a loader may hold when its work starts: the standard descriptors and the text. */
static int only_text(void *state) {
    const mw_load *request = state;
    for (int fd = 3; fd < 256; fd++) if (fd != request->text && fcntl(fd, F_GETFD) >= 0) return 3;
    if (getpgrp() != getpid()) return 4;
    return mw_source_work(state);
}
/* A loader that does not finish: it has started a program of its own, as it does to decompress, and both wait. */
static int stalled(void *state) {
    (void)state;
    if (fork() < 0) return 5;
    for (;;) pause();
}
static void finish_process(mw_process *p) {
    for (int i = 0; i < 2000 && !mw_process_poll(p); i++) usleep(5000);
    assert(!p->pid && !p->error && WIFEXITED(p->status));
}
static void child(void) {
    char message[768];
    begin();
    page("r/man7/common.7", "COMMON\n"); page("r/man1/main.1", PAGE ".so man7/common.7\n");
    /* As the server runs it: forked without a new program, in its own process group, holding nothing of its parent's. */
    int spare[2]; assert(!pipe(spare));
    FILE *other = tmpfile(), *text = tmpfile(); assert(other && text);
    mw_load request = {in("r/man1/main.1"), NULL, fileno(text), MW_TRUST_SHARED};
    static mw_server server;
    server.trust = MW_TRUST_SHARED;
    mw_sandbox_select(&server, MW_SANDBOX_OFF);
    mw_child loader = {MW_ROLE_LOADER, fileno(text), only_text, &request, NULL, NULL, NULL};
    mw_process p;
    assert(mw_spawn(&p, NULL, "/", mw_now() + 10000, &loader));
    p.out.limit = MW_INPUT;
    finish_process(&p);
    if (WEXITSTATUS(p.status)) { fprintf(stderr, "loader exited with %d: %s\n", WEXITSTATUS(p.status), p.err.data ? p.err.data : ""); abort(); }
    mw_source source; char *usable = NULL;
    assert(!mw_source_report(p.out.data, p.out.size, request.candidates, &source, &usable, message, sizeof(message)));
    assert(source.include_count == 1 && !strcmp(source.includes[0].path, in("r/man7/common.7")) && !strcmp(usable, in("r/man1/main.1")));
    mw_source_free(&source); free(usable); mw_process_free(&p);
    /* The formatter then reads that text, from its start, as standard input. */
    char *const argv[] = {"/bin/cat", NULL};
    mw_child formatter = {MW_ROLE_FORMATTER, fileno(text), NULL, NULL, NULL, NULL, NULL};
    assert(!lseek(fileno(text), 0, SEEK_SET));
    assert(mw_spawn(&p, argv, "/", mw_now() + 10000, &formatter));
    finish_process(&p);
    assert(!WEXITSTATUS(p.status) && p.out.size == strlen(PAGE "COMMON\n") && !strcmp(p.out.data, PAGE "COMMON\n"));
    mw_process_free(&p);
    /* A loader still at work at the deadline is stopped, and what it started with it. Both hold
     * one end of a pipe, so the other end reports the end of input only when neither is left. */
    int held[2]; assert(!pipe(held));
    mw_child slow = {MW_ROLE_LOADER, held[1], stalled, NULL, NULL, NULL, NULL};
    assert(mw_spawn(&p, NULL, "/", mw_now() + 100, &slow));
    close(held[1]);
    for (int i = 0; i < 2000 && !mw_process_poll(&p); i++) usleep(5000);
    assert(!p.pid && p.error && !strcmp(p.error, "timeout"));
    struct pollfd left = {held[0], POLLIN, 0};
    char byte;
    assert(poll(&left, 1, 5000) == 1 && read(held[0], &byte, 1) == 0);
    close(held[0]);
    mw_process_free(&p);
    fclose(other); fclose(text); close(spare[0]); close(spare[1]);
    finish();
    puts("child process checks passed: a loader keeps no inherited descriptor and is stopped at the deadline with what it started, a formatter reads the text as standard input");
}

/* What the loader tells the server, and how it runs as the server's child. */
static void loader(void) { report(); child(); }

int main(int argc, char **argv) {
    const struct { const char *name; void (*run)(void); } cases[] = {
        {"shape", shape}, {"trust", trust}, {"walk", walk}, {"outside", outside}, {"includes", includes},
        {"packed", packed}, {"limits", limits}, {"loader", loader}};
    size_t count = sizeof(cases) / sizeof(cases[0]), ran = 0;
    if (argc != 2) { fprintf(stderr, "usage: check-source CASE|all\n"); return 2; }
    for (size_t i = 0; i < count; i++)
        if (!strcmp(argv[1], "all") || !strcmp(argv[1], cases[i].name)) { cases[i].run(); ran++; }
    if (!ran) { fprintf(stderr, "unknown case: %s\n", argv[1]); return 2; }
    return 0;
}

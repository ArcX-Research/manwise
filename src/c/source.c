#include "manwise.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A manual file is formatted only after these checks. Viewers have treated
 * file names as shell text, and a manual directory can link to any file, so
 * the name the viewer gives must be plain and sit in a man<section>
 * directory, and what it leads to must still be a manual. */

/* The length of ROOT in ROOT/man<section>/<file>, or 0 for another shape. */
size_t mw_source_root(const char *path, size_t length) {
    size_t file = length;
    while (file && path[file - 1] != '/') file--;
    if (file < 2 || file == length) return 0;
    size_t end = file - 1, start = end;
    while (start && path[start - 1] != '/') start--;
    char section[17];
    if (!start || end - start < 4 || end - start > 19 || strncmp(path + start, "man", 3)) return 0;
    memcpy(section, path + start + 3, end - start - 3); section[end - start - 3] = '\0';
    if (!mw_section(section)) return 0;
    return start > 1 ? start - 1 : 1;
}
static int plain(const char *path, size_t length) {
    if (!length || length > MW_PATH || *path != '/') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)path[i];
        /* A file named "[" is the installed alias of test(1). */
        if (c == '[' && path[i - 1] == '/' && i + 1 < length && path[i + 1] == '.' && !memchr(path + i, '/', length - i)) continue;
        if (c < 32 || c == 127 || strchr("$`\"'\\;&|<>()*?[]{}!~#", c)) return 0;
        if (c < 128) continue;
        /* The path is shown to the reader, so it must not carry characters
         * the manual text filter would remove or rewrite. */
        size_t n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
        if (n > length - i || !mw_utf8(path + i, n) || mw_char_class(mw_codepoint(path + i, n)) != MW_CHAR_KEEP) return 0;
        i += n - 1;
    }
    return 1;
}
int mw_source_plain(const char *path, size_t length) {
    return plain(path, length) && mw_source_root(path, length) != 0;
}
/* Follows PATH one name at a time, as the system does when it opens the file,
 * and judges every directory, link and file on the way: whoever can replace
 * one of them decides what is read under this manual's name. Group
 * permissions are not judged, because what a group may do differs between
 * systems. A sticky directory protects the entries of other users, so being
 * writable does not count against it. Returns the trust level and the path
 * without links in REAL, or -1 when the path cannot be followed. */
static int follow(const char *path, char real[MW_PATH + 1]) {
    char rest[2 * MW_PATH + 2], target[MW_PATH + 1], joined[2 * MW_PATH + 2];
    size_t used = 1, length = strlen(path);
    int trust = MW_TRUST_SYSTEM, links = 0;
    uid_t self = geteuid();
    struct stat st;
    if (*path != '/' || length > MW_PATH) return -1;
    memcpy(rest, path, length + 1); memcpy(real, "/", 2);
    if (stat("/", &st)) return -1;
    for (char *at = rest;; ) {
        /* Judge what was just reached: the root directory first. */
        int file = !S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode);
        if (st.st_uid != 0 && st.st_uid != self) trust = MW_TRUST_SHARED;
        else if (st.st_uid != 0 && trust < MW_TRUST_USER) trust = MW_TRUST_USER;
        if (!S_ISLNK(st.st_mode) && (st.st_mode & S_IWOTH) && (file || !(st.st_mode & S_ISVTX))) trust = MW_TRUST_SHARED;
        while (*at == '/') at++;
        if (!*at) return trust;
        if (file) return -1; /* A name follows something that is not a directory. */
        size_t n = strcspn(at, "/"), before = used;
        if (n == 1 && *at == '.') { at += n; if (stat(real, &st)) return -1; continue; }
        if (n == 2 && at[0] == '.' && at[1] == '.') {
            /* The parent was judged on the way down, and is judged again. */
            while (used > 1 && real[used - 1] != '/') used--;
            if (used > 1) used--;
            real[used] = '\0'; at += n;
            if (stat(real, &st)) return -1;
            continue;
        }
        if (used + 1 + n > MW_PATH) return -1;
        if (used > 1) real[used++] = '/';
        memcpy(real + used, at, n); used += n; real[used] = '\0'; at += n;
        if (lstat(real, &st)) return -1;
        if (!S_ISLNK(st.st_mode)) continue;
        ssize_t size = readlink(real, target, sizeof(target) - 1);
        size_t left = strlen(at);
        if (size <= 0 || ++links > 32 || (size_t)size + 1 + left >= sizeof(joined)) return -1;
        memcpy(joined, target, (size_t)size); joined[size] = '/'; memcpy(joined + size + 1, at, left + 1);
        memcpy(rest, joined, (size_t)size + left + 2); at = rest;
        /* The link's owner was judged above; continue from where it points. */
        used = *target == '/' ? 1 : before; real[used] = '\0';
        struct stat link = st;
        if (stat(real, &st)) return -1;
        if (link.st_uid != 0 && link.st_uid != self) trust = MW_TRUST_SHARED;
        else if (link.st_uid != 0 && trust < MW_TRUST_USER) trust = MW_TRUST_USER;
    }
}
const char *mw_trust_name(int trust) {
    return trust == MW_TRUST_SYSTEM ? "system" : trust == MW_TRUST_USER ? "user" : "shared";
}
const char *mw_source_inspect(const char *path, mw_source *source) {
    size_t length = strlen(path), root = mw_source_root(path, length);
    char real[MW_PATH + 1], named[17], found[17];
    struct stat st;
    memset(source, 0, sizeof(*source));
    if (!mw_source_plain(path, length)) return "unsafe_source";
    int trust = follow(path, real);
    size_t size = trust < 0 ? 0 : strlen(real);
    if (trust < 0 || !plain(real, size)) return "unsafe_source";
    /* A link may lead out of the manual directories, as Homebrew's own page
     * does, when only root or this user could have made it and the file it
     * reaches is still named as a manual of the same section. A link that
     * anyone else could have made must stay inside manual directories. */
    if (!mw_source_root(real, size) && (trust == MW_TRUST_SHARED || !mw_source_section(path, length, named)
        || !mw_source_section(real, size, found) || *named != *found)) return "unsafe_source";
    /* O_NOFOLLOW: the name that was judged must still be the file itself. */
    int fd = open(real, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        return "unsafe_source";
    }
    source->bytes = (uint64_t)st.st_size; source->modified = (int64_t)st.st_mtime;
    if (source->bytes <= MW_SOURCE_FILE) {
        mw_sha256 hash; char chunk[65536]; uint64_t taken = 0; ssize_t n;
        mw_sha256_init(&hash);
        while (taken <= MW_SOURCE_FILE && (n = read(fd, chunk, sizeof(chunk))) > 0) { mw_sha256_update(&hash, chunk, (size_t)n); taken += (uint64_t)n; }
        if (!n && taken == source->bytes) mw_sha256_final(&hash, source->sha256);
    }
    close(fd);
    source->trust = trust;
    source->path = mw_copy(path); source->real = mw_copy(real);
    source->root = mw_alloc(root + 1); memcpy(source->root, path, root);
    return NULL;
}
void mw_source_free(mw_source *source) {
    free(source->path); free(source->root); free(source->real); memset(source, 0, sizeof(*source));
}

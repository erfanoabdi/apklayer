/* Rich clips (HTML, images, long text, copied files) between the app's ClipboardManager and the Wayland selection. The bodies travel as files, never inline:
 * a shell message holds 60 KB and the host JVM cannot receive SCM_RIGHTS. The directory is <XDG_RUNTIME_DIR or /tmp>/apklayer-clip-<uid>/ (0700, files 0600):
 * the writer leaves a file there, the reader takes it and unlinks it. The host JVM computes the same path from the same environment. Copied files travel as
 * a files-* subdirectory (the app's copy) or files-in-* (the desktop's copy, made here). In the per-app sandbox (APKLAYER_SANDBOX=1) the app's uid cannot
 * use a 0700 directory of the user's: the directory is then <XDG_RUNTIME_DIR>/apklayer-clip-shared, 0777 inside the user's private runtime directory, and
 * cli/sandbox.cpp binds it into the app's view; files there are 0666 and not owner-checked (the runtime directory is the protection). */
#include "shell.h"
#include <ctype.h>
#include <dirent.h>
#include <limits.h>

uint64_t clip_fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}

uint64_t clip_sig(const uint64_t h[4], const size_t n[4])
{
    uint64_t s = CLIP_FNV_INIT;
    for (int i = 0; i < 4; i++) { s = clip_fnv(s, &h[i], sizeof h[i]); s = clip_fnv(s, &n[i], sizeof n[i]); }
    return s ? s : 1;  /* 0 means "no rich clip" */
}

static int shared_dir(void)
{
    const char *s = getenv("APKLAYER_SANDBOX");
    return s && !strcmp(s, "1");
}

static const char *clip_dir(void)
{
    static char dir[PATH_MAX];
    if (dir[0]) return dir;
    const char *x = getenv("XDG_RUNTIME_DIR");
    if (shared_dir()) snprintf(dir, sizeof dir, "%s/apklayer-clip-shared", x && *x ? x : "/tmp");
    else snprintf(dir, sizeof dir, "%s/apklayer-clip-%u", x && *x ? x : "/tmp", (unsigned)getuid());
    struct stat st;
    if (shared_dir()) {
        if ((mkdir(dir, 0777) < 0 && errno != EEXIST) || lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) dir[0] = 0;
        else if (st.st_uid == getuid()) chmod(dir, 0777);  /* the umask must not narrow it */
    } else if ((mkdir(dir, 0700) < 0 && errno != EEXIST) || lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) ||
               st.st_uid != getuid() || (st.st_mode & 077)) dir[0] = 0;  /* someone else's or open to others: not used */
    return dir[0] ? dir : NULL;
}

/* a file or directory made by us in the clip directory (the shared directory's files may be the app's uid's) */
static int ours(const struct stat *st) { return shared_dir() || st->st_uid == getuid(); }

int clip_new_file(const char *ext, char *path, size_t size)
{
    static unsigned seq;
    const char *dir = clip_dir();
    if (!dir) return -1;
    snprintf(path, size, "%s/in-%u-%u%s", dir, (unsigned)getpid(), ++seq, ext);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, shared_dir() ? 0666 : 0600);
    if (fd >= 0 && shared_dir()) fchmod(fd, 0666);
    return fd;
}

/* `path` after realpath: a direct child of the clip directory (with `dir`: a directory named files-*); `real` gets it. 0: refused (so no '..', no
 * symlink out, nothing outside the clip directory) */
static int clip_child(const char *path, char *real, int dir)
{
    char root[PATH_MAX];
    const char *d = clip_dir();
    if (!*path || !d || !realpath(d, root) || !realpath(path, real)) return 0;
    size_t n = strlen(root);
    if (strncmp(real, root, n) || real[n] != '/' || strchr(real + n + 1, '/')) return 0;
    return !dir || !strncmp(real + n + 1, "files-", 6);
}

static void encode(char *out, const char *s)
{
    for (; *s; s++) {
        if (isalnum((unsigned char)*s) || strchr("/-_.~", *s)) *out++ = *s;
        else out += sprintf(out, "%%%02X", (unsigned char)*s);
    }
    *out = 0;
}

static void decode(char *out, const char *s, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            char h[3] = { s[i + 1], s[i + 2], 0 };
            out[o++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else out[o++] = s[i];
    }
    out[o] = 0;
}

void clip_rmdir(const char *dir)
{
    char real[PATH_MAX];
    if (!clip_child(dir, real, 1)) return;
    DIR *d = opendir(real);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char f[PATH_MAX];
        if (e->d_name[0] != '.' && snprintf(f, sizeof f, "%s/%s", real, e->d_name) < (int)sizeof f) unlink(f);
    }
    if (d) closedir(d);
    rmdir(real);
}

/* The app's copied files: its files-* directory (regular files, at most CLIP_FILES_N, each CLIP_FILE_MAX, together CLIP_FILES_MAX) as the text/uri-list
 * the desktop is offered, sorted by name. `real` gets the directory's real path. NULL: refused (outside the clip directory, no usable file). */
char *clip_files_uris(const char *dir, size_t *len, char *real, size_t size)
{
    char path[PATH_MAX];
    if (!clip_child(dir, path, 1)) return NULL;
    struct dirent **names;
    int count = scandir(path, &names, NULL, alphasort);
    char *out = malloc(CLIP_URIS_MAX + 1);
    size_t o = 0, total = 0;
    int kept = 0;
    for (int i = 0; i < count; i++) {
        char f[PATH_MAX];
        struct stat st;
        if (out && names[i]->d_name[0] != '.' && kept < CLIP_FILES_N && snprintf(f, sizeof f, "%s/%s", path, names[i]->d_name) < (int)sizeof f &&
            lstat(f, &st) == 0 && S_ISREG(st.st_mode) && ours(&st) && st.st_size > 0 && (size_t)st.st_size <= CLIP_FILE_MAX &&
            total + (size_t)st.st_size <= CLIP_FILES_MAX && o + 3 * strlen(f) + 16 < CLIP_URIS_MAX) {
            o += (size_t)sprintf(out + o, "file://");
            encode(out + o, f);
            o += strlen(out + o);
            o += (size_t)sprintf(out + o, "\r\n");
            kept++;
            total += (size_t)st.st_size;
        }
        free(names[i]);
    }
    if (count > 0) free(names);
    if (!kept) { free(out); return NULL; }
    out[o] = 0;
    *len = o;
    snprintf(real, size, "%s", path);
    return out;
}

/* The desktop's copied files (uri-list lines naming a file:// regular file, at most CLIP_FILES_N, each CLIP_FILE_MAX, together CLIP_FILES_MAX) copied
 * into a new files-in-* directory: how many; `dir` gets the path. shortcut: a synchronous copy while the selection is delivered (the caps bound it);
 * hand the files out on demand when 128 MB is too slow. */
int clip_copy_in(const char *uris, size_t len, char *dir, size_t size)
{
    static unsigned seq;
    const char *d = clip_dir();
    if (!d) return 0;
    snprintf(dir, size, "%s/files-in-%u-%u", d, (unsigned)getpid(), ++seq);
    if (mkdir(dir, shared_dir() ? 0777 : 0700) < 0) return 0;
    if (shared_dir()) chmod(dir, 0777);
    int kept = 0;
    size_t total = 0;
    for (const char *p = uris, *end = uris + len; p < end && kept < CLIP_FILES_N;) {
        const char *eol = memchr(p, '\n', (size_t)(end - p)), *line = p;
        size_t n = eol ? (size_t)(eol - p) : (size_t)(end - p);
        p = eol ? eol + 1 : end;
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) n--;
        if (n < 8 || strncmp(line, "file://", 7)) continue;
        line += 7; n -= 7;
        if (*line != '/') {  /* file://localhost/path */
            const char *slash = memchr(line, '/', n);
            if (!slash || slash - line != 9 || strncmp(line, "localhost", 9)) continue;
            n -= (size_t)(slash - line); line = slash;
        }
        char path[PATH_MAX], name[NAME_MAX + 1], out[PATH_MAX + NAME_MAX + 2];
        if (n >= sizeof path) continue;
        decode(path, line, n);
        const char *slash = strrchr(path, '/'), *base = slash && slash[1] ? slash + 1 : "file";
        struct stat st;
        int in = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (in < 0) continue;
        if (fstat(in, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > CLIP_FILE_MAX ||
            total + (size_t)st.st_size > CLIP_FILES_MAX) { close(in); continue; }
        int fd = -1;
        for (int k = 0; fd < 0 && k < 100; k++) {
            if (k) snprintf(name, sizeof name, "%d-%.200s", k, base); else snprintf(name, sizeof name, "%.250s", base);
            snprintf(out, sizeof out, "%s/%s", dir, name);
            fd = open(out, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, shared_dir() ? 0666 : 0600);
        }
        if (fd >= 0 && shared_dir()) fchmod(fd, 0666);
        char buf[65536];
        ssize_t r;
        size_t got = 0;
        while (fd >= 0 && (r = read(in, buf, sizeof buf)) > 0 && write(fd, buf, (size_t)r) == r) got += (size_t)r;
        close(in);
        if (fd >= 0) close(fd);
        if (fd >= 0 && got == (size_t)st.st_size) { kept++; total += got; } else if (fd >= 0) unlink(out);
    }
    if (!kept) rmdir(dir);
    return kept;
}

/* The file a message named, read whole and unlinked, or NULL: it must lie in the clip directory (after realpath, so no '..' and no symlink out),
 * be a regular file of ours, and at most `cap` bytes. shortcut: eager read of the whole file (the selection owner needs the bytes at once, and
 * every paste would otherwise ask the JVM again); the cap bounds memory; stream to the pipes if 16 MB is too small */
char *clip_take_file(const char *path, size_t cap, size_t *len)
{
    char real[PATH_MAX];
    if (!clip_child(path, real, 0)) return NULL;
    int fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    char *buf = NULL;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && ours(&st) && st.st_size > 0 && (size_t)st.st_size <= cap &&
        (buf = malloc((size_t)st.st_size))) {
        size_t got = 0;
        ssize_t r;
        while (got < (size_t)st.st_size && (r = read(fd, buf + got, (size_t)st.st_size - got)) > 0) got += (size_t)r;
        if (got == (size_t)st.st_size) *len = got; else { free(buf); buf = NULL; }
    }
    if (fd >= 0) close(fd);
    unlink(real);
    return buf;
}

/* MSG_CLIPBOARD_SET_RICH: {u32 text len} text, html path, image mime, image path, text path, files dir (each NUL terminated; the last two may be missing) */
void clipboard_set_rich(struct client *c, const uint8_t *p, size_t len)
{
    uint32_t tl;
    if (len < 4) return;
    memcpy(&tl, p, 4);
    if (tl > len - 4) return;
    const char *s = (const char *)p + 4 + tl, *end = (const char *)p + len;
    const char *str[5] = { "", "", "", "", "" };
    for (int i = 0; i < 5 && memchr(s, 0, (size_t)(end - s)); i++) {
        str[i] = s;
        s += strlen(s) + 1;
    }
    char *text = NULL, *html = NULL, *img = NULL, *uris = NULL, dir[PATH_MAX];
    size_t hl = 0, il = 0, ul = 0, tn = tl;
    if (*str[3]) text = clip_take_file(str[3], CLIP_HTML_MAX, &tn);  /* a text over the message size comes as a file; refused: no text */
    else if ((text = malloc(tl + 1))) memcpy(text, p + 4, tl);
    if (!text) tn = 0;
    else text[tn] = 0;
    if (*str[0]) html = clip_take_file(str[0], CLIP_HTML_MAX, &hl);
    if (*str[2] && !strncmp(str[1], "image/", 6) && strlen(str[1]) < 64) img = clip_take_file(str[2], CLIP_IMAGE_MAX, &il);
    if (*str[4] && !(uris = clip_files_uris(str[4], &ul, dir, sizeof dir))) clip_rmdir(str[4]);
    if (debug_input) fprintf(stderr, "[shell] clipboard rich from app: text %zu '%s', html '%s' %s, image '%s' %s, files '%s' %s\n", tn, str[3], str[0], html ? "read" : "refused",
                             str[2], img ? "read" : "refused", str[4], uris ? "read" : "refused");
    if (!tn && !html && !img && !uris) { free(text); return; }
    clipboard_publish(c, text, tn, html, hl, img, il, img ? str[1] : NULL, uris, ul, uris ? dir : NULL);
}

/* File backend on host folders (hle_file.h): the native build, and the wasm build when
 * it runs under Node with direct file access.
 *
 * MBR_GAME_DIR is the game's current directory and MBR_DRIVE_C is C:\. Files of the game
 * folder are read from MBR_OVERLAY first and always written there, so the game folder is
 * never modified. */
#define _DARWIN_C_SOURCE
#include "hle.h"
#include "hle_file.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Guest path -> host path. `rel` receives the path relative to the game folder when the
 * file belongs to it (relative path, or under MBR_GUEST_DIR); such files are read from
 * the overlay first and always written to the overlay, so the game folder is never modified. */
static int map_path(const char *gp, char *host, size_t n, char *rel, size_t reln)
{
    const HleConfig *cf = hle_config();
    char p[1024];
    size_t k = 0;
    for (size_t i = 0; gp[i] && k < sizeof p - 1; i++) p[k++] = gp[i] == '\\' ? '/' : gp[i];
    p[k] = 0;
    /* collapse "/./" and leading "./" */
    char q[1024];
    size_t j = 0;
    for (size_t i = 0; p[i];) {
        if ((i == 0 || p[i - 1] == '/') && p[i] == '.' && p[i + 1] == '/') { i += 2; continue; }
        if (p[i] == '/' && j && q[j - 1] == '/') { i++; continue; }
        q[j++] = p[i++];
    }
    q[j] = 0;
    rel[0] = 0;
    char gdir[300];
    k = 0;
    for (size_t i = 0; cf->guest_dir[i] && k < sizeof gdir - 1; i++) gdir[k++] = cf->guest_dir[i] == '\\' ? '/' : cf->guest_dir[i];
    gdir[k] = 0;
    size_t gl = strlen(gdir);
    if (strncasecmp(q, gdir, gl) == 0 && (q[gl] == '/' || q[gl] == 0)) {
        snprintf(rel, reln, "%s", q[gl] == '/' ? q + gl + 1 : "");
    } else if (q[0] && q[1] == ':') {
        if (q[0] != 'c' && q[0] != 'C') return -1;
        snprintf(host, n, "%s%s%s", cf->drive_c, q[2] == '/' ? "" : "/", q + 2);
        return 0;
    } else {
        snprintf(rel, reln, "%s", q);
    }
    char ov[1100];
    snprintf(ov, sizeof ov, "%s/%s", cf->overlay_dir, rel);
    struct stat st;
    if (stat(ov, &st) == 0) snprintf(host, n, "%s", ov);
    else snprintf(host, n, "%s/%s", cf->game_dir, rel);
    return 1;
}

static void overlay_path(const char *rel, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", hle_config()->overlay_dir, rel);
    char *sl = strrchr(out, '/');
    if (sl) {   /* make parent folders */
        *sl = 0;
        char tmp[1024];
        snprintf(tmp, sizeof tmp, "%s", out);
        for (char *p = tmp + 1; *p; p++)
            if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
        mkdir(tmp, 0755);
        *sl = '/';
    }
}

static int copy_file(const char *from, const char *to)
{
    int a = open(from, O_RDONLY);
    if (a < 0) return -1;
    int b = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (b < 0) { close(a); return -1; }
    char buf[65536];
    ssize_t r;
    while ((r = read(a, buf, sizeof buf)) > 0)
        if (write(b, buf, (size_t)r) != r) break;
    close(a);
    close(b);
    return 0;
}

static uint32_t errno_to_win(void)
{
    return errno == ENOENT ? 2 : errno == ENOTDIR ? 3 : errno == EACCES ? 5 : errno == EEXIST ? 80 : 31;
}

int hf_open(const char *gp, uint32_t access, uint32_t disp, uint32_t *err, char *where, size_t where_n)
{
    char host[1100], rel[1024];
    int m = map_path(gp, host, sizeof host, rel, sizeof rel);
    if (m < 0) { *err = 3; return -1; }
    int writing = (access & 0x40000000u) || disp == 1 || disp == 2 || disp == 5;
    int flags = writing ? ((access & 0x80000000u) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (writing) {
        if (m == 0) { *err = 5; return -1; }   /* never write outside the game folder */
        char ov[1100];
        overlay_path(rel, ov, sizeof ov);
        struct stat st;
        if (stat(ov, &st) != 0 && (disp == 3 || disp == 4 || disp == 5) && stat(host, &st) == 0) copy_file(host, ov);
        snprintf(host, sizeof host, "%s", ov);
        switch (disp) {
        case 1: flags |= O_CREAT | O_EXCL; break;
        case 2: flags |= O_CREAT | O_TRUNC; break;
        case 4: flags |= O_CREAT; break;
        case 5: flags |= O_TRUNC; break;
        default: break;
        }
    } else if (disp == 2 || disp == 4) {
        flags |= O_CREAT;
    }
    int fd = open(host, flags, 0644);
    if (fd < 0) { *err = errno_to_win(); return -1; }
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) { close(fd); *err = 5; return -1; }
    snprintf(where, where_n, "%s", host);
    return fd;
}

uint32_t hf_read(int fd, uint32_t buf, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        ssize_t r = read(fd, G2H(buf + done), n - done);
        if (r <= 0) break;
        done += (uint32_t)r;
    }
    return done;
}

int hf_write(int fd, uint32_t buf, uint32_t n, uint32_t *written)
{
    ssize_t r = write(fd, G2H(buf), n);
    *written = r > 0 ? (uint32_t)r : 0;
    return r >= 0 ? 0 : -1;
}

int hf_size(int fd, uint64_t *size)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    *size = (uint64_t)st.st_size;
    return 0;
}

int hf_seek(int fd, int64_t dist, int whence, uint64_t *pos)
{
    off_t r = lseek(fd, (off_t)dist, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) return -1;
    *pos = (uint64_t)r;
    return 0;
}

int hf_mtime(int fd, int64_t *t)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    *t = (int64_t)st.st_mtime;
    return 0;
}

void hf_close(int fd) { close(fd); }

int hf_attributes(const char *gp, uint32_t *attr)
{
    char host[1100], rel[1024];
    struct stat st;
    if (map_path(gp, host, sizeof host, rel, sizeof rel) < 0 || stat(host, &st) != 0) return -1;
    *attr = S_ISDIR(st.st_mode) ? 0x10u : 0x20u;
    return 0;
}

int hf_delete(const char *gp, uint32_t *err)
{
    char host[1100], rel[1024];
    int m = map_path(gp, host, sizeof host, rel, sizeof rel);
    if (m <= 0) { *err = 5; return -1; }
    char ov[1100];
    snprintf(ov, sizeof ov, "%s/%s", hle_config()->overlay_dir, rel);
    if (unlink(ov) != 0) { *err = 2; return -1; }
    return 0;
}

static int wild_match(const char *m, const char *s) /* DOS wildcards, case-insensitive */
{
    for (; *m; m++, s++) {
        if (*m == '*') {
            for (const char *t = s;; t++) {
                if (wild_match(m + 1, t)) return 1;
                if (!*t) return 0;
            }
        }
        if (!*s) return 0;
        if (*m != '?' && tolower((unsigned char)*m) != tolower((unsigned char)*s)) return 0;
    }
    return *s == 0;
}

static void find_scan(HfEnt **ents, int *count, const char *dir, const char *mask)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") || !wild_match(mask, de->d_name)) continue;
        int dup = 0;
        for (int i = 0; i < *count; i++)
            if (!strcasecmp((*ents)[i].name, de->d_name)) dup = 1;
        if (dup) continue;
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        *ents = realloc(*ents, sizeof(HfEnt) * (size_t)(*count + 1));
        HfEnt *e = &(*ents)[(*count)++];
        snprintf(e->name, sizeof e->name, "%s", de->d_name);
        e->attr = S_ISDIR(st.st_mode) ? 0x10u : 0x20u;
        e->size = (uint64_t)st.st_size;
        e->mtime = (int64_t)st.st_mtime;
    }
    closedir(d);
}

int hf_find(const char *gp, HfEnt **ents)
{
    char dirpart[1024], mask[260];
    const char *sl = strrchr(gp, '\\');
    if (!sl) sl = strrchr(gp, '/');
    if (sl) { snprintf(dirpart, sizeof dirpart, "%.*s", (int)(sl - gp), gp); snprintf(mask, sizeof mask, "%s", sl + 1); }
    else { snprintf(dirpart, sizeof dirpart, "."); snprintf(mask, sizeof mask, "%s", gp); }
    int count = 0;
    *ents = NULL;
    char host[1100], rel[1024];
    int m = map_path(dirpart, host, sizeof host, rel, sizeof rel);
    if (m == 1) {
        char ov[1100], gd[1100];
        snprintf(ov, sizeof ov, "%s/%s", hle_config()->overlay_dir, rel);
        snprintf(gd, sizeof gd, "%s/%s", hle_config()->game_dir, rel);
        find_scan(ents, &count, ov, mask);
        find_scan(ents, &count, gd, mask);
    } else if (m == 0) {
        find_scan(ents, &count, host, mask);
    }
    return count;
}

/* reads from the host's disk do not wait: no background fills (hle_file.h) */
int hf_fill_begin(int fd, uint32_t buf, uint32_t n) { (void)fd; (void)buf; (void)n; return 0; }
uint32_t hf_fill_got(int ticket, int *done) { (void)ticket; *done = 1; return 0; }
void hf_fill_wait(int ticket, uint32_t bytes) { (void)ticket; (void)bytes; }
void hf_fill_end(int ticket) { (void)ticket; }
uint32_t hf_read_only(int fd, uint32_t buf, uint32_t n) { return hf_read(fd, buf, n); }

/* HAKAI Vault — an LD_PRELOAD addin that keeps versioned backups of your MPC projects.
 *
 * MPC keeps the open project in a working copy: /data/TempProjects/Temp-Project.xpj on the MPC Sample
 * (the file beside it, original_project_data.txt, names the project and the folder it was saved in).
 * Every few seconds the vault worker looks for *.xpj project files in:
 *   - the folders you list in vault.conf ("folders=/path:...");
 *   - the standard MPC Documents folders (/sdcard/MPC Documents, /sdcard/Force Documents, and
 *     /media/.../MPC Documents and /media/.../Force Documents) — set scan_media=0 to skip;
 *   - the open project's working copy and the folder it was saved in (/data/TempProjects) —
 *     set temp=0 to skip.
 * When a project file changes (size or mtime) it copies it to <scan root>/HAKAI Vault/<name>/
 * (e.g. <MPC Documents folder>/HAKAI Vault/<name>/, even for a project in a subfolder), as
 * YYYYMMDD-HHMMSS.xpj (the file's save time), keeping the newest "keep" versions and removing
 * only our own timestamped files. A copy is skipped if the file changes while it is read, so a save
 * in progress is never half-copied; the next scan picks it up.
 *
 * The addin runs inside MPC (LD_PRELOAD), starts its worker thread in the library constructor, and
 * never hooks or blocks MPC: it only reads project files and creates our own backup folders. It does
 * nothing in processes other than MPC (launchers share LD_PRELOAD). It also never opens DRM.
 * Settings: vault.conf in the addin's folder (see etc/vault.conf.example), re-read every scan.
 * Log: vault.log in the addin's folder (rotated at 256 KB).
 *
 * Build: tools/build_armv7.sh and tools/build_aarch64.sh (a plain shared library, libc + pthreads);
 * tools/test_host.sh runs the offline tests. Installer: the shared addin installer from mpc-vst-plugins.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define VAULT_CONF "vault.conf"
#define VAULT_LOG  "vault.log"
#define VAULT_DIR  "HAKAI Vault"
#define CACHE_MAX 256
#define COPY_BUF 65536
#define MAX_KEEP 500

typedef struct {
    int enabled, interval, keep, scan_media, temp;
    char extra[1024];   /* "folders=" — extra project folders, ':' separated */
} vault_conf_t;

typedef struct {
    char path[512];
    long long size, mtime;
    int used;
} cache_entry_t;

static cache_entry_t g_cache[CACHE_MAX];
static int g_cache_next;

/* ---------- small string / path helpers ---------- */

static void trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static int ends_with_xpj(const char *s) {
    size_t n = strlen(s);
    return n > 4 && !strcasecmp(s + n - 4, ".xpj");
}

static int is_abs_safe(const char *p) {
    if (p[0] != '/') return 0;
    if (strstr(p, "/../") || (strlen(p) >= 3 && strcmp(p + strlen(p) - 3, "/..") == 0)) return 0;
    return 1;
}

static void base_of(const char *path, char *out, size_t n) {
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    snprintf(out, n, "%s", s);
}

static void dir_of(const char *path, char *out, size_t n) {
    const char *s = strrchr(path, '/');
    if (!s) { snprintf(out, n, "."); return; }
    if (s == path) { snprintf(out, n, "/"); return; }
    size_t len = (size_t)(s - path);
    if (len >= n) len = n - 1;
    memcpy(out, path, len);
    out[len] = 0;
}

static int mkdir_p(const char *path) {
    char tmp[1024];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof tmp) return -1;
    memcpy(tmp, path, len + 1);
    if (tmp[len - 1] == '/') tmp[len - 1] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* A project name that is safe as one folder name: no separators or shell-hostile characters. */
static void sanitize_name(const char *in, char *out, size_t n) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 32 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            c = '_';
        out[j++] = (char)c;
    }
    while (j && (out[j - 1] == ' ' || out[j - 1] == '.')) j--;
    out[j] = 0;
    if (!j || !strcmp(out, ".") || !strcmp(out, "..")) snprintf(out, n, "Project");
}

static void project_label(const char *src, char *out, size_t n) {
    char base[256];
    base_of(src, base, sizeof base);
    size_t len = strlen(base);
    if (len >= 4 && !strcasecmp(base + len - 4, ".xpj")) base[len - 4] = 0;
    sanitize_name(base, out, n);
}

/* ---------- configuration ---------- */

static void conf_defaults(vault_conf_t *c) {
    c->enabled = 1;
    c->interval = 15;
    c->keep = 30;
    c->scan_media = 1;
    c->temp = 1;
    c->extra[0] = 0;
}

static void conf_parse_line(char *line, vault_conf_t *c) {
    char *hash = strchr(line, '#');
    if (hash) *hash = 0;
    trim(line);
    if (!*line) return;
    char *eq = strchr(line, '=');
    if (!eq) return;
    *eq = 0;
    char *k = line, *v = eq + 1;
    trim(k);
    trim(v);
    if (!strcmp(k, "enabled")) c->enabled = atoi(v) != 0;
    else if (!strcmp(k, "interval")) {
        int v2 = atoi(v);
        c->interval = v2 < 5 ? 5 : v2 > 86400 ? 86400 : v2;
    } else if (!strcmp(k, "keep")) {
        int v2 = atoi(v);
        c->keep = v2 < 1 ? 1 : v2 > MAX_KEEP ? MAX_KEEP : v2;
    } else if (!strcmp(k, "scan_media")) c->scan_media = atoi(v) != 0;
    else if (!strcmp(k, "temp")) c->temp = atoi(v) != 0;
    else if (!strcmp(k, "folders")) snprintf(c->extra, sizeof c->extra, "%s", v);
}

static void load_conf(const char *path, vault_conf_t *c) {
    conf_defaults(c);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1400];
    while (fgets(line, sizeof line, f)) conf_parse_line(line, c);
    fclose(f);
}

/* ---------- log ---------- */

static void log_line(const char *path, const char *fmt, ...) {
    if (!path || !*path) return;
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 256 * 1024) {
        char old[1024];
        if (snprintf(old, sizeof old, "%s.1", path) < (int)sizeof old) rename(path, old);
    }
    FILE *f = fopen(path, "a");
    if (!f) return;
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) {
        char ts[32];
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
        fprintf(f, "%s ", ts);
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* ---------- copy and retention ---------- */

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { close(in); return -1; }
    unsigned char *buf = (unsigned char *)malloc(COPY_BUF);
    if (!buf) { close(in); close(out); unlink(dst); return -1; }
    int rc = 0;
    for (;;) {
        ssize_t n = read(in, buf, COPY_BUF);
        if (n < 0) { if (errno == EINTR) continue; rc = -1; break; }
        if (n == 0) break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0) { if (errno == EINTR) continue; rc = -1; break; }
            off += w;
        }
        if (rc) break;
    }
    free(buf);
    close(in);
    if (close(out) != 0) rc = -1;
    if (rc) unlink(dst);
    return rc;
}

/* Our own backup names only: YYYYMMDD-HHMMSS.xpj, or -N.xpj when two versions land in one second. */
static int backup_name_ok(const char *name) {
    size_t n = strlen(name);
    if (n < 19) return 0;
    for (int i = 0; i < 8; i++) if (!isdigit((unsigned char)name[i])) return 0;
    if (name[8] != '-') return 0;
    for (int i = 9; i < 15; i++) if (!isdigit((unsigned char)name[i])) return 0;
    if (name[15] == '.') return strcmp(name + 16, "xpj") == 0;
    if (name[15] == '-') {
        size_t i = 16;
        if (!isdigit((unsigned char)name[i])) return 0;
        while (i < n && isdigit((unsigned char)name[i])) i++;
        return strcmp(name + i, ".xpj") == 0;
    }
    return 0;
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void prune_backups(const char *dir, int keep, const char *log) {
    if (keep < 1) keep = 1;
    DIR *d = opendir(dir);
    if (!d) return;
    char *names[600];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!backup_name_ok(e->d_name) || n >= 600) continue;
        names[n] = strdup(e->d_name);
        if (names[n]) n++;
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], name_cmp);
    for (int i = 0; i < n - keep; i++) {
        char p[1024];
        if (snprintf(p, sizeof p, "%s/%s", dir, names[i]) < (int)sizeof p && unlink(p) == 0)
            log_line(log, "pruned %s", p);
    }
    for (int i = 0; i < n; i++) free(names[i]);
}

/* ---------- the change cache ---------- */

static int cache_find(const char *path) {
    for (int i = 0; i < CACHE_MAX; i++)
        if (g_cache[i].used && !strcmp(g_cache[i].path, path)) return i;
    return -1;
}

static void cache_put(const char *path, long long size, long long mtime) {
    int i = cache_find(path);
    if (i < 0) {
        for (i = 0; i < CACHE_MAX; i++) if (!g_cache[i].used) break;
        if (i == CACHE_MAX) { i = g_cache_next; g_cache_next = (g_cache_next + 1) % CACHE_MAX; }
        snprintf(g_cache[i].path, sizeof g_cache[i].path, "%s", path);
        g_cache[i].used = 1;
    }
    g_cache[i].size = size;
    g_cache[i].mtime = mtime;
}

static void cache_clear(void) {
    memset(g_cache, 0, sizeof g_cache);
    g_cache_next = 0;
}

#ifdef VAULT_TEST
static void vault_test_cache_clear(void) { cache_clear(); }
#endif

/* ---------- backing one project file up ---------- */

static int backup_one(const char *src, const char *dest_dir, int keep, const char *log) {
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    int ci = cache_find(src);
    if (ci >= 0 && g_cache[ci].size == (long long)st.st_size && g_cache[ci].mtime == (long long)st.st_mtime)
        return 0;
    if (mkdir_p(dest_dir) != 0) {
        log_line(log, "cannot create %s: %s", dest_dir, strerror(errno));
        return -1;
    }
    char stamp[32];
    time_t mt = st.st_mtime;
    struct tm tmv;
    if (!localtime_r(&mt, &tmv) || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv)) {
        log_line(log, "cannot stamp %s", src);
        return -1;
    }
    char dest[1024];
    int suffix = 0;
    for (;;) {
        int len;
        if (suffix == 0) len = snprintf(dest, sizeof dest, "%s/%s.xpj", dest_dir, stamp);
        else len = snprintf(dest, sizeof dest, "%s/%s-%d.xpj", dest_dir, stamp, suffix);
        if (len < 0 || len >= (int)sizeof dest) return -1;
        struct stat ds;
        if (stat(dest, &ds) == 0 && S_ISREG(ds.st_mode)) {
            if (ds.st_size == st.st_size) {   /* already kept this version */
                cache_put(src, (long long)st.st_size, (long long)st.st_mtime);
                return 0;
            }
            if (++suffix > 99) return -1;
            continue;
        }
        break;
    }
    char tmp[1056];
    if (snprintf(tmp, sizeof tmp, "%s.vault-tmp", dest) >= (int)sizeof tmp) return -1;
    if (copy_file(src, tmp) != 0) {
        log_line(log, "copy of %s failed: %s", src, strerror(errno));
        return -1;
    }
    struct stat st2;
    if (stat(src, &st2) != 0 || st2.st_size != st.st_size || st2.st_mtime != st.st_mtime) {
        unlink(tmp);
        log_line(log, "%s changed while copying; retrying later", src);
        return -1;
    }
    if (rename(tmp, dest) != 0) {
        log_line(log, "rename to %s failed: %s", dest, strerror(errno));
        unlink(tmp);
        return -1;
    }
    prune_backups(dest_dir, keep, log);
    cache_put(src, (long long)st.st_size, (long long)st.st_mtime);
    log_line(log, "backed up %s -> %s", src, dest);
    return 0;
}

/* ---------- scanning ---------- */

/* root is the folder being read; base is the scan root, under which this scan's backups go
 * (<base>/HAKAI Vault/<project name>/), so a project in a subfolder keeps one backup folder. */
static void scan_dir(const char *root, const char *base, int depth, const vault_conf_t *c, const char *log) {
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *nm = e->d_name;
        if (nm[0] == '.' || !strcmp(nm, VAULT_DIR)) continue;
        char p[1024];
        if (snprintf(p, sizeof p, "%s/%s", root, nm) >= (int)sizeof p) continue;
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 3) scan_dir(p, base, depth + 1, c, log);
            continue;
        }
        if (!S_ISREG(st.st_mode) || !ends_with_xpj(nm)) continue;
        char name[96], dest[1024];
        project_label(p, name, sizeof name);
        if (snprintf(dest, sizeof dest, "%s/%s/%s", base, VAULT_DIR, name) >= (int)sizeof dest) continue;
        backup_one(p, dest, c->keep, log);
    }
    closedir(d);
}

/* The MPC Sample keeps the open project in <tmp>/Temp-Project.xpj; original_project_data.txt beside it
 * names the project (line 1) and where it was saved (line 2). Put a backup beside the saved project's
 * HAKAI Vault folder when there is one, else <tmp>/HAKAI Vault/Working Project. */
static const char *temp_dir(void) {
    const char *e = getenv("MPC_VAULT_TEMP");
    return (e && *e) ? e : "/data/TempProjects";
}

static void scan_temp(const vault_conf_t *c, const char *log) {
    char src[1024], meta[1024], line1[256] = "", line2[1024] = "";
    const char *td = temp_dir();
    if (snprintf(src, sizeof src, "%s/Temp-Project.xpj", td) >= (int)sizeof src) return;
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) return;
    if (snprintf(meta, sizeof meta, "%s/original_project_data.txt", td) < (int)sizeof meta) {
        FILE *f = fopen(meta, "r");
        if (f) {
            if (!fgets(line1, sizeof line1, f)) line1[0] = 0;
            if (!fgets(line2, sizeof line2, f)) line2[0] = 0;
            fclose(f);
            trim(line1);
            trim(line2);
        }
    }
    char name[96];
    if (*line1) sanitize_name(line1, name, sizeof name);
    else snprintf(name, sizeof name, "Working Project");
    char dest[1024];
    int have_saved = 0;
    if (*line2) {
        char saved_dir[1024];
        struct stat ds;
        if (stat(line2, &ds) == 0 && S_ISDIR(ds.st_mode)) snprintf(saved_dir, sizeof saved_dir, "%s", line2);
        else dir_of(line2, saved_dir, sizeof saved_dir);
        if (stat(saved_dir, &ds) == 0 && S_ISDIR(ds.st_mode) && is_abs_safe(saved_dir)) {
            if (snprintf(dest, sizeof dest, "%s/%s/%s", saved_dir, VAULT_DIR, name) < (int)sizeof dest) have_saved = 1;
        }
    }
    if (!have_saved && snprintf(dest, sizeof dest, "%s/%s/%s", td, VAULT_DIR, name) >= (int)sizeof dest) return;
    backup_one(src, dest, c->keep, log);
}

static void scan_once(const vault_conf_t *c, const char *log) {
    if (!c->enabled) return;
    char extra[1024];
    snprintf(extra, sizeof extra, "%s", c->extra);
    char *save = NULL;
    for (char *p = strtok_r(extra, ":", &save); p; p = strtok_r(NULL, ":", &save)) {
        trim(p);
        if (is_abs_safe(p)) scan_dir(p, p, 0, c, log);
    }
    if (c->scan_media) {
        static const char *const fixed[] = {
            "/sdcard/MPC Documents", "/sdcard/Force Documents",
            "/media/az01-internal/MPC Documents", "/media/az01-internal/Force Documents",
            "/media/az01-internal-sd/MPC Documents", "/media/az01-internal-sd/Force Documents",
        };
        for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++) scan_dir(fixed[i], fixed[i], 0, c, log);
        glob_t g;
        if (glob("/media/*/MPC Documents", 0, NULL, &g) == 0) {
            for (size_t i = 0; i < g.gl_pathc; i++) scan_dir(g.gl_pathv[i], g.gl_pathv[i], 0, c, log);
            globfree(&g);
        }
        if (glob("/media/*/Force Documents", 0, NULL, &g) == 0) {
            for (size_t i = 0; i < g.gl_pathc; i++) scan_dir(g.gl_pathv[i], g.gl_pathv[i], 0, c, log);
            globfree(&g);
        }
    }
    if (c->temp) scan_temp(c, log);
}

/* ---------- the addin itself ---------- */

/* The addin's own folder, for vault.conf and vault.log: MPC_VAULT_DIR (tests), else the folder of the
 * mapped .so from /proc/self/maps (dladdr binds GLIBC_2.34, too new for MPC OS 2.x), else the default
 * install folder. */
static int self_dir(char *out, size_t n) {
    const char *e = getenv("MPC_VAULT_DIR");
    if (e && *e && strlen(e) < n) { snprintf(out, n, "%s", e); return 0; }
    FILE *f = fopen("/proc/self/maps", "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            char *p = strchr(line, '/');
            if (!p) continue;
            char *nl = strchr(p, '\n');
            if (nl) *nl = 0;
            if (!strstr(p, "mpc_vault_addin.so")) continue;
            snprintf(out, n, "%s", p);
            fclose(f);
            char *slash = strrchr(out, '/');
            if (!slash) return -1;
            if (slash == out) slash[1] = 0;
            else *slash = 0;
            return 0;
        }
        fclose(f);
    }
    if (strlen("/data/mpc-addins/vault") < n) { snprintf(out, n, "/data/mpc-addins/vault"); return 0; }
    return -1;
}

static void *worker(void *arg) {
    (void)arg;
    char dir[512], confp[600], logp[600];
    if (self_dir(dir, sizeof dir) != 0) return NULL;
    snprintf(confp, sizeof confp, "%s/%s", dir, VAULT_CONF);
    snprintf(logp, sizeof logp, "%s/%s", dir, VAULT_LOG);
    cache_clear();
    log_line(logp, "HAKAI Vault started (pid %d)", (int)getpid());
    for (;;) {
        vault_conf_t c;
        load_conf(confp, &c);
        if (c.enabled) scan_once(&c, logp);
        int iv = c.interval < 5 ? 5 : c.interval;
        struct timespec ts = { iv, 0 };
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
    }
    return NULL;
}

#ifndef VAULT_NO_CONSTRUCTOR
/* Runs in the MPC process only (launcher scripts that share LD_PRELOAD are left alone). The constructor
 * starts the worker and returns at once: no DRM, no I/O, nothing MPC waits on. */
__attribute__((constructor)) static void vault_init(void) {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return;
    exe[n] = 0;
    const char *base = strrchr(exe, '/');
    base = base ? base + 1 : exe;
    if (strcmp(base, "MPC") != 0 && strcmp(base, "MPC Sample") != 0) return;
    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL) == 0) pthread_detach(th);
}
#endif

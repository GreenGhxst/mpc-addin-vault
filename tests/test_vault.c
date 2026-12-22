#define _GNU_SOURCE
#define VAULT_NO_CONSTRUCTOR 1
#define VAULT_TEST 1
#include "../src/vault.c"
#include <utime.h>

static int fails;
#define CHECK(c, ...) do { printf("%s ", (c) ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); if (!(c)) fails++; } while (0)

static int write_text(const char *path, const char *s) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(s, f);
    return fclose(f) == 0 ? 0 : -1;
}

static int read_text(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t got = fread(out, 1, n - 1, f);
    out[got] = 0;
    fclose(f);
    return 0;
}

static int count_backups(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (backup_name_ok(e->d_name)) n++;
    closedir(d);
    return n;
}

static void set_mtime(const char *path, time_t t) {
    struct utimbuf ub;
    ub.actime = t;
    ub.modtime = t;
    utime(path, &ub);
}

int main(void) {
    char root[] = "/tmp/vaulttestXXXXXX";
    if (!mkdtemp(root)) { printf("FAIL mkdtemp: %s\n", strerror(errno)); return 1; }
    printf("test root: %s\n", root);

    /* ---- config parsing ---- */
    {
        char p[512];
        snprintf(p, sizeof p, "%s/test.conf", root);
        write_text(p, "# a comment\nenabled = 0\r\ninterval=1\nkeep=9999\nscan_media=0\ntemp=off\nfolders=/a:/b\n");
        vault_conf_t c;
        load_conf(p, &c);
        CHECK(!c.enabled, "enabled=0");
        CHECK(c.interval == 5, "interval is clamped to 5 (got %d)", c.interval);
        CHECK(c.keep == MAX_KEEP, "keep is clamped to %d (got %d)", MAX_KEEP, c.keep);
        CHECK(!c.scan_media && !c.temp, "scan_media=0, temp=off");
        CHECK(!strcmp(c.extra, "/a:/b"), "folders -> \"%s\"", c.extra);
        load_conf("/nonexistent/vault.conf", &c);
        CHECK(c.enabled && c.interval == 15 && c.keep == 30 && c.scan_media && c.temp, "defaults when missing");
    }

    /* ---- names and backup names ---- */
    {
        char name[96];
        project_label("/x/My Song.xpj", name, sizeof name);
        CHECK(!strcmp(name, "My Song"), "project label \"%s\"", name);
        project_label("/x/..hidden.xpj", name, sizeof name);
        CHECK(name[0] && strcmp(name, "..") != 0, "odd label stays a safe folder (\"%s\")", name);
        sanitize_name("a/b:c", name, sizeof name);
        CHECK(!strcmp(name, "a_b_c"), "sanitized \"%s\"", name);
        CHECK(backup_name_ok("20260101-120000.xpj"), "plain timestamp name");
        CHECK(backup_name_ok("20260101-120000-12.xpj"), "suffixed timestamp name");
        CHECK(!backup_name_ok("session.xpj"), "project file is not a backup name");
        CHECK(!backup_name_ok("20260101-120000.tmp"), "other extension is not a backup name");
        CHECK(!backup_name_ok("20260101-12000.xpj"), "short timestamp is not a backup name");
    }

    /* ---- a project file is backed up once per version, and old versions are trimmed ---- */
    {
        char docs[1024], vault[1024], project[1024], dest[1024], projdir[1024];
        snprintf(docs, sizeof docs, "%s/MPC Documents", root);
        snprintf(vault, sizeof vault, "%s/HAKAI Vault", docs);
        snprintf(dest, sizeof dest, "%s/My Song", vault);
        snprintf(projdir, sizeof projdir, "%s/Live Sets", docs);
        snprintf(project, sizeof project, "%s/My Song.xpj", projdir);
        mkdir_p(projdir);
        vault_test_cache_clear();
        vault_conf_t c;
        conf_defaults(&c);
        c.scan_media = 0;
        c.temp = 0;
        snprintf(c.extra, sizeof c.extra, "%s", docs);
        c.keep = 2;

        write_text(project, "v1");
        set_mtime(project, 1767225600);   /* 2026-01-01 00:00:00 UTC */
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 1, "first scan keeps one backup (%d)", count_backups(dest));
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 1, "an unchanged file is not copied again (%d)", count_backups(dest));

        write_text(project, "v2!");
        set_mtime(project, 1767225601);
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2, "a changed file adds a backup (%d)", count_backups(dest));
        write_text(project, "v3!!");
        set_mtime(project, 1767225602);
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2, "the third version trims to keep=2 (%d)", count_backups(dest));

        int latest = 0, older = 0;
        DIR *d = opendir(dest);
        if (d) {
            struct dirent *e;
            char p[1024], txt[16];
            while ((e = readdir(d)) != NULL) {
                if (!backup_name_ok(e->d_name)) continue;
                snprintf(p, sizeof p, "%s/%s", dest, e->d_name);
                read_text(p, txt, sizeof txt);
                if (!strcmp(txt, "v3!!")) latest = 1;
                if (!strcmp(txt, "v1")) older = 1;
            }
            closedir(d);
        }
        CHECK(latest && !older, "the newest version is kept and the oldest pruned");
        write_text(project, "v1-late");
        set_mtime(project, 1767225600);   /* same second as an old one: name gets a suffix */
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2, "a different size in the same second is kept (%d)", count_backups(dest));

        /* Other files and the HAKAI Vault folder itself are left alone. */
        char other[1024];
        snprintf(other, sizeof other, "%s/notes.txt", docs);
        write_text(other, "not a project");
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2 && count_backups(vault) == 0, "only .xpj files are backed up");
    }

    /* ---- the temp working project goes beside the folder it was saved in ---- */
    {
        char docs[1024], temp[1024], proj[1024], meta[1024], dest[1024];
        snprintf(docs, sizeof docs, "%s/MPC Documents", root);
        snprintf(temp, sizeof temp, "%s/TempProjects", root);
        snprintf(proj, sizeof proj, "%s/Temp-Project.xpj", temp);
        snprintf(meta, sizeof meta, "%s/original_project_data.txt", temp);
        snprintf(dest, sizeof dest, "%s/HAKAI Vault/Live Set", docs);
        mkdir_p(docs);
        mkdir_p(temp);
        vault_test_cache_clear();
        vault_conf_t c;
        conf_defaults(&c);
        c.scan_media = 0;
        c.temp = 1;
        c.keep = 2;
        setenv("MPC_VAULT_TEMP", temp, 1);
        char meta_txt[2048];
        snprintf(meta_txt, sizeof meta_txt, "Live Set\n%s/Live Set.xpj\n", docs);
        write_text(meta, meta_txt);
        write_text(proj, "working-copy-1");
        set_mtime(proj, 1767225600);
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 1, "working copy backed up beside its saved folder (%d)", count_backups(dest));

        write_text(proj, "working-copy-2");
        set_mtime(proj, 1767225603);
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2, "the changed working copy adds a backup (%d)", count_backups(dest));

        unsetenv("MPC_VAULT_TEMP");
        scan_once(&c, NULL);
        CHECK(count_backups(dest) == 2, "no temp folder under the test path: nothing added");
    }

    /* ---- a bad destination name does not escape the vault ---- */
    {
        char name[96];
        sanitize_name("../../etc/passwd", name, sizeof name);
        CHECK(!strchr(name, '/'), "a sanitized name has no slash (\"%s\")", name);
        project_label("/x/.xpj", name, sizeof name);
        CHECK(!strcmp(name, "Project") || name[0] != '.', "an empty project label becomes a safe name (\"%s\")", name);
    }

    printf("%s\n", fails ? "FAILED" : "PASSED");
    return fails ? 1 : 0;
}

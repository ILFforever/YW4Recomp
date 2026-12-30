/* Save data's all-or-nothing writes: backups until Commit, put back after a run that stopped mid-save
 * (savejournal.h). */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "host.h"
#include "savejournal.h"

#define BAK ".yw4bak"
#define NEW ".yw4new"
#define PART ".yw4bak.part"
#define DONE "commit.yw4done"  /* in the save's folder: the backups in it are of a save that was committed */

static HostLock lock = HOST_LOCK_INIT;
typedef enum { KEPT_NOTHING, KEPT_BACKUP, KEPT_MARK, KEPT_FOLDER } Kept;
static struct {
    char *path;
    Kept kept;  /* what sj_undo has to go by */
} *changed;     /* files changed since the last Commit */
static int nchanged, capchanged;
static char *recovered[8];  /* roots sj_recover already ran on */
static int nrecovered;

static int ends_with(const char *s, const char *end) {
    size_t n = strlen(s), m = strlen(end);
    return n >= m && !strcmp(s + n - m, end);
}

static int exists(const char *p, int *is_dir) {
    struct stat st;
    if (stat(p, &st)) return 0;
    if (is_dir) *is_dir = (st.st_mode & S_IFMT) == S_IFDIR;
    return 1;
}

/* src's bytes into dst, on the disk before dst gets its name (dst.part first, then renamed): a backup cut short
 * never stands in for the real file. */
static int copy_synced(const char *src, const char *dst) {
    char part[1100];
    snprintf(part, sizeof part, "%.1024s%s", dst, ".part");
    FILE *in = fopen(src, "rb"), *out = in ? fopen(part, "wb") : NULL;
    int bad = !in || !out;
    char buf[1 << 16];
    for (size_t n; !bad && (n = fread(buf, 1, sizeof buf, in)) > 0;)
        bad = fwrite(buf, 1, n, out) != n;
    bad = bad || ferror(in) || host_file_sync(out);
    if (in) fclose(in);
    if (out && fclose(out)) bad = 1;
    if (!bad && host_replace_file(part, dst)) bad = 1;
    if (bad) remove(part);
    return bad ? -1 : 0;
}

static int write_mark(const char *p) {
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    int bad = host_file_sync(f);
    return fclose(f) || bad ? -1 : 0;
}

/* A virus scanner or a cloud folder's sync can hold a file for a moment: tried again for a second. A file that isn't there
 * counts as removed. */
static int remove_held(const char *p) {
    for (int i = 0;; i++) {
        if (!remove(p) || !exists(p, NULL)) return 0;
        if (i == 20) return -1;
        host_sleep_ns(50 * 1000000LL);
    }
}
static int replace_held(const char *from, const char *to) {
    for (int i = 0;; i++) {
        if (!host_replace_file(from, to)) return 0;
        if (i == 20) return -1;
        host_sleep_ns(50 * 1000000LL);
    }
}

static int recover_dir(const char *dir, int depth, int done, int *failed);

static void done_path(char out[1100], const char *root) { snprintf(out, 1100, "%.1024s/%s", root, DONE); }

/* The committed save's backups and marks under root go, then the note that says they are nothing to go back to. One that is held
 * keeps the note there, unless `always`. */
static void sweep_committed(const char *root, int always) {
    char note[1100];
    int left = 0;
    done_path(note, root);
    if (!exists(note, NULL)) return;
    recover_dir(root, 0, 1, &left);
    if (!left || always) remove_held(note);
}

int sj_before_change(const char *path) {
    host_lock(&lock);
    for (int i = 0; i < nchanged; i++)
        if (!strcmp(changed[i].path, path)) { host_unlock(&lock); return 0; }
    if (!nchanged)  /* a new save: with the last one's note still there, its own backups would count for nothing */
        for (int i = 0; i < nrecovered; i++) sweep_committed(recovered[i], 1);
    if (nchanged == capchanged) {
        int ncap = capchanged ? 2 * capchanged : 8;
        void *grown = realloc(changed, (size_t)ncap * sizeof *changed);
        if (!grown) { host_unlock(&lock); return -1; }
        changed = grown, capchanged = ncap;
    }
    char *copy = strdup(path);  /* before the backup: one that isn't in the list would outlive its Commit */
    if (!copy) { host_unlock(&lock); return -1; }
    char side[1100];
    Kept kept;
    int is_dir = 0, r;
    if (exists(path, &is_dir)) {
        snprintf(side, sizeof side, "%.1024s%s", path, BAK);
        r = is_dir ? 0 : copy_synced(path, side);  /* folders aren't journaled: an empty one left over is harmless */
        kept = is_dir ? KEPT_FOLDER : r ? KEPT_NOTHING : KEPT_BACKUP;
    } else {
        snprintf(side, sizeof side, "%.1024s%s", path, NEW);
        r = write_mark(side);
        kept = KEPT_MARK;
    }
    if (r) fprintf(stderr, "yw4: save journal: couldn't keep %s's last save (%s); saving without it\n", path, side);
    changed[nchanged].path = copy, changed[nchanged++].kept = kept;
    host_unlock(&lock);
    return r;
}

void sj_commit(void (*each)(const char *path, void *arg), void *arg) {
    host_lock(&lock);
    if (each)
        for (int i = 0; i < nchanged; i++) each(changed[i].path, arg);
    /* The save counts from here, all its files at once: the backups go one by one, and a run that ends between two of them (or a
     * power cut that brings removed ones back) would put back half of the last save. */
    int noted[sizeof recovered / sizeof *recovered] = {0};
    for (int r = 0; r < nrecovered; r++) {
        size_t n = strlen(recovered[r]);
        for (int i = 0; i < nchanged && !noted[r]; i++) noted[r] = !strncmp(changed[i].path, recovered[r], n) && changed[i].path[n] == '/';
        if (!noted[r]) continue;
        char note[1100];
        done_path(note, recovered[r]);
        if (write_mark(note)) noted[r] = 0, remove(note);  /* as well as it goes without */
    }
    for (int i = 0; i < nchanged; i++) {
        char side[1100];
        for (int k = 0; k < 2; k++) {
            snprintf(side, sizeof side, "%.1024s%s", changed[i].path, k ? NEW : BAK);
            if (remove_held(side)) fprintf(stderr, "yw4: save journal: couldn't remove %s yet\n", side);
        }
        free(changed[i].path);
    }
    for (int r = 0; r < nrecovered; r++)
        if (noted[r]) sweep_committed(recovered[r], 0);
    nchanged = 0;
    host_unlock(&lock);
}

int sj_undo(void) {
    host_lock(&lock);
    int left = 0, lost = 0;
    for (int i = 0; i < nchanged; i++) {
        char bak[1100], mark[1100];
        snprintf(bak, sizeof bak, "%.1024s%s", changed[i].path, BAK);
        snprintf(mark, sizeof mark, "%.1024s%s", changed[i].path, NEW);
        int bad = 0;
        if (changed[i].kept == KEPT_BACKUP) bad = exists(bak, NULL) && replace_held(bak, changed[i].path);
        else if (changed[i].kept == KEPT_MARK) bad = remove_held(changed[i].path) || remove_held(mark);
        else if (changed[i].kept == KEPT_NOTHING) lost = 1;
        if (bad) changed[left++] = changed[i];  /* its backup stays, for the next start */
        else free(changed[i].path);
    }
    nchanged = left;
    host_unlock(&lock);
    return left ? -1 : lost ? -2 : 0;
}

/* done: they are a committed save's, so they only go */
static int recover_dir(const char *dir, int depth, int done, int *failed) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    /* the names first, then the changes: renaming inside a folder being read can skip or repeat entries */
    char **names = NULL;
    int n = 0, cap = 0, put_back = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) {
            char **grown = realloc(names, (size_t)(cap = cap ? 2 * cap : 16) * sizeof *names);
            if (!grown) break;
            names = grown;
        }
        if (!(names[n] = strdup(e->d_name))) break;
        n++;
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        char full[1100], orig[1100];
        snprintf(full, sizeof full, "%.1024s/%s", dir, names[i]);
        int is_dir = 0;
        if (!exists(full, &is_dir)) {
        } else if (is_dir) {
            if (depth < 4) put_back += recover_dir(full, depth + 1, done, failed);
        } else if (ends_with(names[i], PART)) {  /* a backup cut short: the real file was never touched */
            remove(full);
        } else if (done) {
            if ((ends_with(names[i], BAK) || ends_with(names[i], NEW)) && remove_held(full)) *failed = 1;
        } else if (ends_with(names[i], BAK)) {
            snprintf(orig, sizeof orig, "%.*s", (int)(strlen(full) - strlen(BAK)), full);
            if (replace_held(full, orig) == 0) {
                put_back++;
                fprintf(stderr, "yw4: save journal: the last save didn't finish: %s put back as it was\n", orig);
            } else {
                fprintf(stderr, "yw4: save journal: couldn't put %s back from %s\n", orig, full);
                *failed = 1;
            }
        } else if (ends_with(names[i], NEW)) {
            snprintf(orig, sizeof orig, "%.*s", (int)(strlen(full) - strlen(NEW)), full);
            if (exists(orig, NULL)) {
                if (remove_held(orig)) {
                    fprintf(stderr, "yw4: save journal: couldn't remove %s\n", orig);
                    *failed = 1;
                    free(names[i]);
                    continue;  /* the mark stays, for the next start */
                }
                put_back++;
                fprintf(stderr, "yw4: save journal: the last save didn't finish: %s (new in it) removed\n", orig);
            }
            remove(full);
        }
        free(names[i]);
    }
    free(names);
    return put_back;
}

int sj_recover(const char *root) {
    host_lock(&lock);
    for (int i = 0; i < nrecovered; i++)
        if (!strcmp(recovered[i], root)) { host_unlock(&lock); return 0; }
    char note[1100];
    done_path(note, root);
    int failed = 0, n = 0;
    if (exists(note, NULL)) sweep_committed(root, 0);
    else n = recover_dir(root, 0, 0, &failed);
    char *copy = failed || nrecovered == (int)(sizeof recovered / sizeof *recovered) ? NULL : strdup(root);
    if (copy) recovered[nrecovered++] = copy;
    host_unlock(&lock);
    return failed ? -1 : n;
}

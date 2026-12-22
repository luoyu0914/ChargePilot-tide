#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "history.h"
#include "common.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <zstd.h>

/* A sealed segment is one checksummed Zstd frame. The live tail is plain
 * CSV so a daemon crash never discards a whole compressor buffer. */
#ifndef CP_SEGMENT_BYTES
#define CP_SEGMENT_BYTES (128 * 1024)
#endif
#define ACTIVE "current.csv"
#define RESERVE (64ULL * 1024 * 1024)

static int archive_dir(const char *runtime, bool create) {
    int root = open(runtime, O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (root < 0) return -1;
    if (create && mkdirat(root, "samples", 0700) && errno != EEXIST) {
        close(root);
        return -1;
    }
    int dir = openat(root, "samples", O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    close(root);
    return dir;
}

static int regular(int dir, const char *name, int flags, struct stat *st) {
    int fd = openat(dir, name, flags|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (fstat(fd, st) || !S_ISREG(st->st_mode) || st->st_nlink != 1) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static int frame(int fd, const void *data, size_t n) {
    ZSTD_CCtx *ctx = ZSTD_createCCtx();
    size_t cap = ZSTD_compressBound(n);
    void *buf = malloc(cap);
    int rc = -1;
    if (buf && ctx && !ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_checksumFlag, 1)) &&
        !ZSTD_isError(ZSTD_CCtx_setParameter(ctx, ZSTD_c_compressionLevel, 1))) {
        size_t size = ZSTD_compress2(ctx, buf, cap, data, n);
        if (!ZSTD_isError(size) && write(fd, buf, size) == (ssize_t)size) rc = 0;
    }
    ZSTD_freeCCtx(ctx);
    free(buf);
    return rc;
}

static int segment_filter(const struct dirent *e) {
    const char *n = e->d_name;
    return strspn(n, "0123456789") == 10 &&
           (!strcmp(n + 10, ".csv") || !strcmp(n + 10, ".csv.zst"));
}

static void release_list(struct dirent **list, int n) {
    for (int i = 0; i < n; ++i) free(list[i]);
    free(list);
}

/* Both names have the same sequence number. A crash between publishing
 * the frame and removing its source cannot duplicate samples on export. */
static int seal(int dir) {
    struct dirent **list = NULL;
    int count = scandirat(dir, ".", &list, segment_filter, alphasort);
    if (count < 0) return -1;
    unsigned long next = count ? strtoul(list[count-1]->d_name, NULL, 10) + 1 : 1;
    release_list(list, count);
    if (next > 9999999999UL) return -1;
    char raw[32], name[40];
    snprintf(raw, sizeof(raw), "%010lu.csv", next);
    snprintf(name, sizeof(name), "%s.zst", raw);
    if (renameat(dir, ACTIVE, dir, raw)) return -1;
    struct stat st;
    int in = regular(dir, raw, O_RDONLY, &st);
    if (in < 0) return -1;
    int rc = -1;
    if (st.st_size > 0 && st.st_size <= 4*1024*1024) {
        void *data = malloc(st.st_size);
        if (data && read(in, data, st.st_size) == st.st_size) {
            unlinkat(dir, ".pack", 0);
            int out = openat(dir, ".pack", O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
            if (out >= 0) {
                int ok = !frame(out, data, st.st_size) && !fsync(out);
                if (!close(out) && ok && !renameat(dir, ".pack", dir, name) && !fsync(dir))
                    rc = unlinkat(dir, raw, 0);
            }
        }
        free(data);
    }
    close(in);
    return rc;
}

int history_append(const char *runtime, const char *row, size_t len) {
    int dir = archive_dir(runtime, true);
    if (dir < 0) return -1;
    struct statvfs fs;
    int rc = -1;
    if (!fstatvfs(dir, &fs) && fs.f_bavail * (uint64_t)fs.f_frsize > RESERVE) {
        struct stat st;
        int fd = regular(dir, ACTIVE, O_WRONLY|O_CREAT|O_APPEND, &st);
        if (fd >= 0) {
            ssize_t n = write(fd, row, len);
            if (n > 0 && n < (ssize_t)len && ftruncate(fd, st.st_size)) n = -1;
            if (!close(fd) && n == (ssize_t)len) {
                rc = 0;
                if (st.st_size + n >= CP_SEGMENT_BYTES) {
                    if (!flock(dir, LOCK_EX|LOCK_NB)) rc = seal(dir);
                    else if (errno != EWOULDBLOCK) rc = -1;
                }
            }
        }
    }
    close(dir);
    return rc;
}

/* A record is addressed by its first segment and byte offset. Sealing
 * current.csv preserves both, even if the clock repeats a timestamp. */
/* On-demand profile: the only persistent state is the reset boundary. */
#define BOUNDARY ".learn-from"
typedef struct {
    unsigned long samples, windows, stable, sum_ma;
    int low, high;
} bucket_t;

typedef struct {
    bucket_t buckets[6][28]; /* wired/wireless x idle/screen/game x 2 C */
    long last;
    int group, start, count, low, high, sum;
} learning_t;

static void learn(learning_t *p, char **c, long ts) {
    int source = !strcmp(c[8], "wired") ? 0 : !strcmp(c[8], "wireless") ? 3 : -1;
    int scene = c[15] && !strcmp(c[15], "idle") ? 0 : c[15] && !strcmp(c[15], "screen") ? 1 :
                c[15] && !strcmp(c[15], "game") ? 2 : -1;
    char *end;
    long ma = strtol(c[4], &end, 10);
    if (source < 0 || scene < 0 || !c[16] || strcmp(c[16], "ready") || *end || ma <= 0 || ma > 25000) {
        p->count = 0;
        return;
    }
    double temp = strtod(c[1], &end);
    if (!*c[1] || *end || !(temp >= 0 && temp <= 55) || ts <= 0 || ts > 253402300799L) {
        p->count = 0;
        return;
    }
    int deci = (int)(temp*10+0.5), group = source + scene;
    if (ts != p->last+1 || group != p->group || deci/20 != p->start/20) p->count = 0;
    p->last = ts;
    p->group = group;
    bucket_t *b = &p->buckets[group][deci/20];
    b->samples++;
    if (!p->count) {
        p->start = deci;
        p->low = p->high = ma;
        p->sum = 0;
    }
    if (ma < p->low) p->low = ma;
    if (ma > p->high) p->high = ma;
    p->sum += ma;
    if (++p->count < 61) return;
    p->count = 0;
    b->windows++;
    if (p->high-p->low > 200 || abs(deci-p->start) > 1) return;
    int average = p->sum/61;
    if (!b->stable || average < b->low) b->low = average;
    if (!b->stable || average > b->high) b->high = average;
    b->sum_ma += average;
    b->stable++;
}

static void print_profile(const learning_t *p) {
    const char *scenes[] = {"idle", "screen", "game"};
    puts("source,scene,from_c,samples,windows,stable,low_ma,high_ma,mean_ma");
    for (int i=0; i<6; ++i) for (int j=0; j<28; ++j) {
        const bucket_t *b = &p->buckets[i][j];
        if (!b->samples) continue;
        printf("%s,%s,%d,%lu,%lu,%lu,", i<3 ? "wired" : "wireless", scenes[i%3], j*2,
               b->samples, b->windows, b->stable);
        if (b->stable) printf("%d,%d,%lu\n", b->low, b->high, b->sum_ma/b->stable);
        else puts(",,");
    }
}

#define PAGE 30
#define CHUNK 256
typedef struct {
    unsigned long segment, offset, rows, valid;
    long start, end;
    int first, last, wireless;
    double peak, mw;
} session_t;

typedef struct {
    bool list, download, found, done, all;
    learning_t *profile;
    unsigned long skip, take, count, total, bytes, page_end;
    session_t current, recent[PAGE], key;
    char line[256], block[CHUNK * 256];
    size_t used, buffered;
} reader_t;

static void finish_session(reader_t *r) {
    if (!r->current.rows) return;
    if (r->list) {
        if (!r->page_end || r->total < r->page_end) r->recent[r->total % PAGE] = r->current;
        ++r->total;
    } else if (r->found) r->done = true;
    r->current = (session_t){0};
}

static int flush_rows(reader_t *r) {
    if (!r->buffered) return 0;
    int rc = r->download ? frame(1, r->block, r->buffered) :
        (fwrite(r->block, 1, r->buffered, stdout) == r->buffered ? 0 : -1);
    r->buffered = 0;
    return rc;
}

static int emit_row(reader_t *r) {
    size_t n = r->used;
    if (r->download) {
        /* Normalize older 10/13/14/21-column exports without altering archives. */
        int columns = 1;
        for (size_t i=0; i<n; ++i) if (r->line[i] == ',') columns++;
        if (columns < 10 || columns > CP_HISTORY_COLUMNS || n+CP_HISTORY_COLUMNS-columns > sizeof(r->line)) return -1;
        while (columns++ < CP_HISTORY_COLUMNS) { r->line[n-1] = ','; ++n; }
        r->line[n-1] = '\n';
    }
    if (r->buffered+n > sizeof(r->block) && flush_rows(r)) return -1;
    memcpy(r->block+r->buffered, r->line, n);
    r->buffered += n;
    return 0;
}

static int sample(reader_t *r, unsigned long segment, unsigned long offset) {
    if (r->all) return emit_row(r);
    char copy[256], *col[17];
    memcpy(copy, r->line, r->used);
    copy[r->used-1] = 0;
    char *rest = copy;
    for (int i = 0; i < 17; ++i) col[i] = rest ? strsep(&rest, ",") : NULL;
    if (!col[9]) return -1;
    long ts = strtol(col[0], NULL, 10);
    if (r->profile) { learn(r->profile, col, ts); return 0; }
    int wireless = !strcmp(col[8], "wireless");
    if (!wireless && strcmp(col[8], "wired")) {
        finish_session(r);
        return 0;
    }
    session_t *s = &r->current;
    if (ts <= 0 || ts > 253402300799L) return -1;
    if (s->rows && (s->wireless != wireless || ts < s->end || ts - s->end > 90)) finish_session(r);
    if (r->done) return 0;
    int soc = (int)strtol(col[6], NULL, 10);
    double temp = strtod(col[1], NULL);
    if (!s->rows) {
        *s = (session_t){.segment=segment,.offset=offset,.start=ts,.first=soc,.wireless=wireless,.peak=temp};
        if (!r->list) {
            if (segment != r->key.segment || offset != r->key.offset || ts != r->key.start) return -1;
            r->found = true;
        }
    }
    s->end = ts;
    s->last = soc;
    if (temp > s->peak) s->peak = temp;
    if (*col[9]) { s->mw += strtod(col[9], NULL); ++s->valid; }
    ++s->rows;
    if (!r->list && s->rows > r->skip) {
        if (emit_row(r)) return -1;
        if (++r->count == r->take) r->done = true;
    }
    return 0;
}

static int feed(reader_t *r, unsigned long segment, unsigned long offset, const char *data, size_t size) {
    for (size_t i = 0; i < size && !r->done; ++i) {
        if (!r->list && segment == r->key.segment && offset+i < r->key.offset) continue;
        if (r->used == sizeof(r->line) || !data[i]) return -1;
        r->line[r->used++] = data[i];
        if (data[i] == '\n') {
            if (sample(r, segment, offset+i+1-r->used)) return -1;
            r->used = 0;
        }
    }
    return 0;
}

static int copy_segment(int dir, const char *name, bool compressed, reader_t *r, unsigned long segment) {
    struct stat st;
    int fd = regular(dir, name, O_RDONLY, &st);
    if (fd < 0) return !strcmp(name, ACTIVE) && errno == ENOENT ? 0 : -1;
    int rc = -1;
    if (r) r->bytes += st.st_size;
    if (compressed) {
        /* Verify the frame checksum before reporting a complete snapshot. */
        if (st.st_size <= 0 || st.st_size > (off_t)ZSTD_compressBound(4*1024*1024)) goto done;
        void *data = malloc(st.st_size);
        if (data && read(fd, data, st.st_size) == st.st_size) {
            unsigned long long size = ZSTD_getFrameContentSize(data, st.st_size);
            void *check = size && size <= 4*1024*1024 ? malloc(size) : NULL;
            if (check && ZSTD_decompress(check, size, data, st.st_size) == size)
                rc = r ? feed(r, segment, 0, check, size) :
                    (write(STDOUT_FILENO, data, st.st_size) == st.st_size ? 0 : -1);
            free(check);
        }
        free(data);
    } else {
        /* Freeze the live length. Appending stays possible during export. */
        char buf[65536];
        for (off_t left = st.st_size; left > 0;) {
            size_t len = left > (off_t)sizeof(buf) ? sizeof(buf) : (size_t)left;
            if (read(fd, buf, len) != (ssize_t)len || (left == (off_t)len && buf[len-1] != '\n') ||
                (r ? feed(r, segment, st.st_size-left, buf, len) : frame(STDOUT_FILENO, buf, len))) goto done;
            if (r && r->done) break;
            left -= len;
        }
        rc = 0;
    }
done:
    close(fd);
    return rc;
}

/* A disposable checkpoint of the latest page just before current.csv.
 * Revalidate sealed file identities, not just the highest sequence number.
 * Detail, export and older pages always read the original samples. */
#define INDEX ".sessions-v1"
typedef struct {
    uint64_t checksum, identity;
    unsigned long sealed, total, bytes;
    session_t current, recent[PAGE];
} checkpoint_t;

static uint64_t fingerprint(uint64_t hash, const void *data, size_t len) {
    const unsigned char *p = data;
    while (len--) hash = (hash ^ *p++) * UINT64_C(1099511628211);
    return hash;
}

static uint64_t index_checksum(const checkpoint_t *c) {
    return fingerprint(0, &c->identity, sizeof(*c) - sizeof(c->checksum));
}

static void read_index(int dir, checkpoint_t *c) {
    struct stat st;
    int fd = regular(dir, INDEX, O_RDONLY, &st);
    if (fd < 0) return;
    if (st.st_size != sizeof(*c) || read(fd, c, sizeof(*c)) != sizeof(*c) ||
        c->checksum != index_checksum(c)) c->sealed = 0;
    close(fd);
}

static void save_index(int dir, const reader_t *r, unsigned long sealed, uint64_t identity) {
    struct statvfs fs;
    if (fstatvfs(dir, &fs) || fs.f_bavail * (uint64_t)fs.f_frsize <= RESERVE) return;
    checkpoint_t c = {.identity=identity, .sealed=sealed, .total=r->total,
                      .bytes=r->bytes, .current=r->current};
    memcpy(c.recent, r->recent, sizeof(c.recent));
    c.checksum = index_checksum(&c);
    /* Concurrent readers may publish equivalent snapshots. Never overwrite
     * a file another reader is using, even if the previous writer crashed. */
    char tmp[64];
    snprintf(tmp, sizeof(tmp), INDEX ".%ld", (long)getpid());
    int fd = openat(dir, tmp, O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC, 0600);
    if (fd < 0) return;
    int ok = write(fd, &c, sizeof(c)) == sizeof(c);
    if (close(fd) || !ok || renameat(dir, tmp, dir, INDEX)) unlinkat(dir, tmp, 0);
}

static int index_prefix(int dir, struct dirent **list, int count, reader_t *r, int *start,
                        unsigned long *expected, uint64_t *digest) {
    checkpoint_t c = {0};
    read_index(dir, &c);
    uint64_t identity = 0;
    unsigned long sealed = 0;
    for (int i = 0; i < count; ++i) {
        const char *name = list[i]->d_name;
        if (i + 1 < count && !strncmp(name, list[i+1]->d_name, 10)) continue;
        struct stat st;
        if (strtoul(name, NULL, 10) != ++sealed || fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(st.st_mode) || st.st_nlink != 1) return -1;
        uint64_t fields[] = {st.st_dev, st.st_ino, st.st_size, st.st_ctim.tv_sec, st.st_ctim.tv_nsec,
                             st.st_mtim.tv_sec, st.st_mtim.tv_nsec};
        identity = fingerprint(identity, name, strlen(name));
        identity = fingerprint(identity, fields, sizeof(fields));
        if (sealed == c.sealed && identity == c.identity) {
            r->current = c.current;
            memcpy(r->recent, c.recent, sizeof(c.recent));
            r->bytes = c.bytes;
            r->total = c.total;
            *start = i + 1;
            *expected = sealed + 1;
        }
    }
    *digest = identity;
    return 0;
}

static int scan(const char *moddir, reader_t *r) {
    char runtime[CP_MAX_PATH];
    if (snprintf(runtime, sizeof(runtime), "%s/runtime", moddir) >= (int)sizeof(runtime)) return 1;
    int dir = archive_dir(runtime, false);
    if (dir < 0) return (r->list || r->profile) && errno == ENOENT ? 0 : 1;
    struct dirent **list = NULL;
    int rc = 1, count = -1;
    unsigned long expected = 1;
    if (flock(dir, LOCK_SH) || (count = scandirat(dir, ".", &list, segment_filter, alphasort)) < 0) goto done;
    if (r->profile) {
        struct stat st;
        int fd = regular(dir, BOUNDARY, O_RDONLY, &st);
        if (fd >= 0) {
            char buf[64] = {0}, extra;
            ssize_t n = read(fd, buf, sizeof(buf)-1);
            close(fd);
            if (n <= 0 || n != st.st_size || sscanf(buf, "%lu:%lu%c", &r->key.segment,
                &r->key.offset, &extra) != 2 || !r->key.segment) goto done;
        } else if (errno != ENOENT) goto done;
    }
    if (r->download && frame(STDOUT_FILENO, CP_HISTORY_HEADER, strlen(CP_HISTORY_HEADER))) goto done;
    int start = 0;
    uint64_t identity = 0;
    bool indexed = r && r->list && !r->page_end;
    if (indexed && index_prefix(dir, list, count, r, &start, &expected, &identity)) goto done;
    for (int i = start; i < count; ++i) {
        const char *name = list[i]->d_name;
        if (i + 1 < count && !strncmp(name, list[i+1]->d_name, 10)) continue;
        if (strtoul(name, NULL, 10) != expected++) goto done;
        if (r && !r->list && expected-1 < r->key.segment) continue;
        if (copy_segment(dir, name, !strcmp(name+10, ".csv.zst"), r, expected-1)) goto done;
        if (r && r->used) goto done;
        if (r && r->done) break;
    }
    if (indexed && start < count) save_index(dir, r, expected-1, identity);
    if ((!r || !r->done) && copy_segment(dir, ACTIVE, false, r, expected)) goto done;
    if (r && (r->used || (!r->list && !r->all && !r->profile && r->count != r->take) || flush_rows(r))) goto done;
    rc = 0;
done:
    release_list(list, count);
    close(dir);
    return rc;
}

int history_export(const char *moddir) {
    reader_t r = {.all=true, .download=true};
    return scan(moddir, &r);
}

/* A byte position survives rotation and clock changes. Publish under the
 * same exclusion as history clearing, so no in-flight append is split. */
static int reset_profile(const char *moddir) {
    char path[CP_MAX_PATH];
    if (snprintf(path, sizeof(path), "%s/runtime", moddir) >= (int)sizeof(path)) return 1;
    int root = open(path, O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (root < 0) return 1;
    int rc = 1, dir = -1, count = -1;
    struct dirent **list = NULL;
    struct stat st;
    if (flock(root, LOCK_EX|LOCK_NB)) goto done;
    dir = archive_dir(path, true);
    if (dir < 0 || flock(dir, LOCK_EX|LOCK_NB)) goto done;
    count = scandirat(dir, ".", &list, segment_filter, alphasort);
    if (count < 0) goto done;
    unsigned long next = count ? strtoul(list[count-1]->d_name, NULL, 10)+1 : 1;
    unsigned long offset = 0;
    int tail = regular(dir, ACTIVE, O_RDONLY, &st);
    if (tail >= 0) { offset = st.st_size; close(tail); }
    else if (errno != ENOENT) goto done;
    unlinkat(dir, BOUNDARY ".tmp", 0);
    int fd = openat(dir, BOUNDARY ".tmp", O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC, 0600);
    if (fd < 0) goto done;
    int ok = dprintf(fd, "%lu:%lu", next, offset) > 0 && !fsync(fd);
    if (!close(fd) && ok && !renameat(dir, BOUNDARY ".tmp", dir, BOUNDARY)) rc = 0;
done:
    release_list(list, count);
    if (dir >= 0) close(dir);
    close(root);
    return rc;
}

static int clear_filter(const struct dirent *e) {
    if (!strcmp(e->d_name, BOUNDARY) || !strcmp(e->d_name, BOUNDARY ".tmp")) return 1;
    if (segment_filter(e) || !strcmp(e->d_name, INDEX)) return 1;
    /* A crash before rename may have left a private index temporary. */
    if (strncmp(e->d_name, INDEX ".", sizeof(INDEX))) return 0;
    const char *pid = e->d_name + sizeof(INDEX);
    return *pid && !pid[strspn(pid, "0123456789")];
}

/* Never delete controls, leases, logs or config. Readers pin the directory;
 * the runtime lock also covers the daemon's chart-cache update. */
static int clear_history(const char *moddir) {
    char path[CP_MAX_PATH];
    if (snprintf(path, sizeof(path), "%s/runtime", moddir) >= (int)sizeof(path)) return 1;
    int root = open(path, O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (root < 0) return 1;
    int rc = 1, dir = -1, count = -1;
    struct dirent **list = NULL;
    if (flock(root, LOCK_EX|LOCK_NB)) goto done;
    dir = archive_dir(path, false);
    if (dir < 0 || flock(dir, LOCK_EX|LOCK_NB)) goto done;
    count = scandirat(dir, ".", &list, clear_filter, alphasort);
    if (count < 0) goto done;
    for (int i = count-1; i >= 0; --i) if (unlinkat(dir, list[i]->d_name, 0)) goto done;
    if (unlinkat(dir, ACTIVE, 0) && errno != ENOENT) goto done;
    if (unlinkat(dir, ".pack", 0) && errno != ENOENT) goto done;
    if (unlinkat(root, "history.csv", 0) && errno != ENOENT) goto done;
    if (unlinkat(root, "history.csv.tmp", 0) && errno != ENOENT) goto done;
    rc = 0;
done:
    release_list(list, count);
    if (dir >= 0) close(dir);
    close(root);
    return rc;
}

int history_command(const char *moddir, const char *query) {
    if (!strcmp(query, "clear-confirmed")) return clear_history(moddir);
    if (!strcmp(query, "profile-reset-confirmed")) return reset_profile(moddir);
    reader_t r = {0};
    if (!strcmp(query, "profile")) {
        learning_t learning = {0};
        r.profile = &learning;
        if (scan(moddir, &r)) return 1;
        print_profile(&learning);
        return fflush(stdout) ? 1 : 0;
    }
    char extra;
    if (strlen(query) > 100 || strspn(query, "listrowexp:0123456789") != strlen(query)) return 2;
    if (sscanf(query, "list:%lu%c", &r.page_end, &extra) == 1) {
        r.list = true;
    } else {
        r.download = !strncmp(query, "export:", 7);
        if (!r.download && strncmp(query, "rows:", 5)) return 2;
        if (sscanf(query + (r.download ? 7 : 5), "%lu:%lu:%ld:%lu:%lu%c", &r.key.segment,
            &r.key.offset, &r.key.start, &r.skip, &r.take, &extra) != 5 || !r.key.segment ||
            !r.take || (!r.download && r.take > CHUNK)) return 2;
    }
    if (scan(moddir, &r)) return 1;
    if (!r.list) return fflush(stdout) ? 1 : 0;
    finish_session(&r);
    unsigned long end = r.page_end && r.page_end < r.total ? r.page_end : r.total;
    printf("%lu,%lu\n", r.bytes, r.total);
    for (unsigned long i = end; i && end-i < PAGE; --i) {
        session_t *s = &r.recent[(i-1)%PAGE];
        printf("%lu:%lu:%ld,%ld,%ld,%d,%d,%d,%.1f,", s->segment, s->offset, s->start,
               s->start, s->end, s->wireless, s->first, s->last, s->peak);
        if (s->valid) printf("%.0f", s->mw / s->valid);
        printf(",%lu\n", s->rows);
    }
    return fflush(stdout) ? 1 : 0;
}

/* Android system properties for the desktop (PLAN archive P7.1 step 0.4): a shared-memory store with bionic's API and semantics, so
 * libcutils, libbase (GetProperty/WaitForProperty), SurfaceFlinger and the framework natives read real values, and every
 * process of an instance sees the same ones. No property service: any process of the instance may set (security is the
 * host's), but ro.* properties are write-once as on Android. The file is per instance:
 * $APKLAYER_PROPERTIES, else $XDG_RUNTIME_DIR/apklayer/<$APKLAYER_INSTANCE or "default">/properties.
 * Layout: header + fixed-size records, appended and never removed or renamed; each process finds them through its own hash index of the
 * names (built as records appear; a linear scan cost ~1.1 us a lookup with a few hundred properties). A record's serial is
 * (value length << 24 | counter), the low bit set while a writer is updating (the same protocol as bionic's prop_info).
 * Exported under bionic's names; bionic_translation's stubs for the three it defines are removed by
 * patches/bionic_translation/0002-properties-from-apklayer.patch so these are what bionic libraries resolve. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* bionic's ro.* names have no 32-byte limit: MediaTek's Mali reads 74-byte ones (ro.vendor.arm.egl.configs.*) and aborts without them */
#define PROP_NAME_MAX 128
#define READ_NAME_MAX 64   /* what __system_property_read writes: its callers' buffers */
#define PROP_VALUE_MAX 92
#define AREA_SIZE (768 * 1024) /* a Halium device adds its own ro.* (cli/stack.cpp) */
#define MAGIC 0x504b4c41u /* "ALKP" */

struct prop_info { /* the pointer handed to callers */
    _Atomic uint32_t serial;
    char value[PROP_VALUE_MAX];
    char name[PROP_NAME_MAX];
};

struct prop_area {
    uint32_t magic, version;
    _Atomic uint32_t count;
    _Atomic uint32_t area_serial;
    _Atomic int lock;
    struct prop_info records[];
};

#define MAX_RECORDS ((AREA_SIZE - sizeof(struct prop_area)) / sizeof(struct prop_info))

static struct prop_area *area;
static int area_readonly; /* a sandboxed app (cli/sandbox.cpp) reads the instance's properties, as an Android app does; only the instance's own processes write */

static int mkdirs(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(path, 0700);
        *p = '/';
    }
    return 0;
}

static struct prop_area *open_area(void)
{
    if (area) return area;
    char path[PATH_MAX];
    const char *file = getenv("APKLAYER_PROPERTIES");
    if (file) {
        snprintf(path, sizeof path, "%s", file);
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR"), *inst = getenv("APKLAYER_INSTANCE");
        snprintf(path, sizeof path, "%s/apklayer/%s/properties", rt ? rt : "/tmp", inst ? inst : "default");
    }
    mkdirs(path);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    int readonly = fd < 0 && (errno == EACCES || errno == EROFS);
    if (readonly) fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (!readonly && fstat(fd, &st) == 0 && st.st_size < AREA_SIZE) {
        if (ftruncate(fd, AREA_SIZE) < 0) { close(fd); return NULL; }
    }
    void *p = mmap(NULL, AREA_SIZE, readonly ? PROT_READ : PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    struct prop_area *a = p;
    uint32_t zero = 0;
    /* the first process to see the zeroed file stamps it */
    if (!readonly && atomic_compare_exchange_strong((_Atomic uint32_t *)&a->magic, &zero, MAGIC)) a->version = 1;
    area_readonly = readonly;
    area = a;
    return a;
}

static void lock_area(struct prop_area *a) { while (atomic_exchange(&a->lock, 1)) sched_yield(); }
static void unlock_area(struct prop_area *a) { atomic_store(&a->lock, 0); }

static long futex(_Atomic uint32_t *addr, int op, uint32_t val, const struct timespec *ts)
{
    return syscall(SYS_futex, addr, op, val, ts, NULL, 0);
}

/* The process's index of the area's names: open addressing, slot = record index + 1 (0: empty). Records are only appended and a name never changes,
 * so an entry stays right for the mapping's lifetime; lookups read it without a lock, records the index has not seen yet are added under index_lock.
 * A new file (a new stack's store, __system_property_set_filename) is a new mapping: the index starts over. */
#define INDEX_SLOTS 8192 /* a power of two, over twice MAX_RECORDS */
_Static_assert(INDEX_SLOTS >= 2 * MAX_RECORDS, "property index too small");
static _Atomic uint16_t index_slot[INDEX_SLOTS];
static _Atomic uint32_t index_count;            /* records [0, index_count) are in the index */
static struct prop_area *_Atomic index_area;   /* the mapping the index describes */
static pthread_mutex_t index_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t name_hash(const char *name)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

static const struct prop_info *index_lookup(struct prop_area *a, const char *name, uint32_t h)
{
    for (uint32_t i = h & (INDEX_SLOTS - 1);; i = (i + 1) & (INDEX_SLOTS - 1)) {
        uint32_t v = atomic_load_explicit(&index_slot[i], memory_order_acquire);
        if (!v) return NULL;
        if (!strcmp(a->records[v - 1].name, name)) return &a->records[v - 1];
    }
}

/* adds the records appended since the last call (any process's) */
static void index_catch_up(struct prop_area *a, uint32_t n)
{
    pthread_mutex_lock(&index_lock);
    if (atomic_load(&index_area) != a) {
        for (uint32_t i = 0; i < INDEX_SLOTS; i++) atomic_store_explicit(&index_slot[i], 0, memory_order_relaxed);
        atomic_store(&index_count, 0);
        atomic_store(&index_area, a);
    }
    for (uint32_t k = atomic_load(&index_count); k < n && k < MAX_RECORDS; k++) {
        const char *name = a->records[k].name;
        uint32_t h = name_hash(name);
        if (!index_lookup(a, name, h)) { /* a duplicate (two processes appended the same name at once): the first record answers, as the scan did */
            uint32_t i = h & (INDEX_SLOTS - 1);
            while (atomic_load_explicit(&index_slot[i], memory_order_relaxed)) i = (i + 1) & (INDEX_SLOTS - 1);
            atomic_store_explicit(&index_slot[i], (uint16_t)(k + 1), memory_order_release);
        }
        atomic_store_explicit(&index_count, k + 1, memory_order_release);
    }
    pthread_mutex_unlock(&index_lock);
}

/* This process's own values over the store's (apklayer_property_override): a process that presents another device than the instance (Play services'
 * DroidGuard, runtime/host HostGmsIdentity). Records outside the shared area, only appended (a name's record keeps its address), read like the area's. */
#define OVERLAY_MAX 48
static struct prop_info overlay[OVERLAY_MAX];
static _Atomic uint32_t overlay_count;
static pthread_mutex_t overlay_lock = PTHREAD_MUTEX_INITIALIZER;

static const struct prop_info *overlay_find(const char *name)
{
    for (uint32_t i = 0, n = atomic_load_explicit(&overlay_count, memory_order_acquire); i < n; i++)
        if (!strcmp(overlay[i].name, name)) return &overlay[i];
    return NULL;
}

/* Sets name to value for this process only (other processes and the store keep theirs); 0, or -1 when it does not fit. */
int apklayer_property_override(const char *name, const char *value)
{
    size_t nlen = name ? strlen(name) : 0, vlen = value ? strlen(value) : 0;
    if (nlen == 0 || nlen >= PROP_NAME_MAX || vlen >= PROP_VALUE_MAX) return -1;
    pthread_mutex_lock(&overlay_lock);
    struct prop_info *pi = (struct prop_info *)overlay_find(name);
    int r = 0;
    if (pi) {
        uint32_t s = atomic_load(&pi->serial);
        atomic_store(&pi->serial, s | 1);
        memset(pi->value, 0, sizeof pi->value);
        memcpy(pi->value, value, vlen);
        atomic_store(&pi->serial, (((uint32_t)vlen << 24) | (((s & 0xffffff) + 2) & 0xffffff)) & ~1u);
    } else if (atomic_load(&overlay_count) >= OVERLAY_MAX) {
        r = -1;
    } else {
        pi = &overlay[atomic_load(&overlay_count)];
        memcpy(pi->name, name, nlen + 1);
        memcpy(pi->value, value, vlen + 1);
        atomic_store(&pi->serial, (uint32_t)vlen << 24);
        atomic_fetch_add_explicit(&overlay_count, 1, memory_order_release);
    }
    pthread_mutex_unlock(&overlay_lock);
    return r;
}

const struct prop_info *__system_property_find(const char *name)
{
    struct prop_area *a = open_area();
    if (!a || !name) return NULL;
    if (atomic_load_explicit(&overlay_count, memory_order_relaxed)) {
        const struct prop_info *own = overlay_find(name);
        if (own) return own;
    }
    uint32_t h = name_hash(name), n = atomic_load(&a->count);
    if (atomic_load_explicit(&index_area, memory_order_acquire) == a) {
        const struct prop_info *pi = index_lookup(a, name, h);
        if (pi || atomic_load_explicit(&index_count, memory_order_acquire) >= n) return pi;
    }
    index_catch_up(a, n);
    return index_lookup(a, name, h);
}

void __system_property_read_callback(const struct prop_info *pi, void (*cb)(void *, const char *, const char *, uint32_t), void *cookie)
{
    for (;;) {
        uint32_t s = atomic_load_explicit(&pi->serial, memory_order_acquire);
        if (s & 1) { sched_yield(); continue; } /* a writer is updating */
        char value[PROP_VALUE_MAX];
        memcpy(value, pi->value, sizeof value);
        value[PROP_VALUE_MAX - 1] = 0;
        if (atomic_load_explicit(&pi->serial, memory_order_acquire) != s) continue;
        cb(cookie, pi->name, value, s);
        return;
    }
}

struct read_args { char *name, *value; };
static void read_cb(void *cookie, const char *name, const char *value, uint32_t serial)
{
    (void)serial;
    struct read_args *a = cookie;
    if (a->name) snprintf(a->name, READ_NAME_MAX, "%s", name);
    snprintf(a->value, PROP_VALUE_MAX, "%s", value);
}

int __system_property_read(const struct prop_info *pi, char *name, char *value)
{
    struct read_args a = { name, value };
    char scratch[PROP_VALUE_MAX];
    if (!value) a.value = scratch;
    __system_property_read_callback(pi, read_cb, &a);
    return (int)strlen(a.value);
}

int __system_property_get(const char *name, char *value)
{
    const struct prop_info *pi = __system_property_find(name);
    if (!pi) { value[0] = 0; return 0; }
    return __system_property_read(pi, NULL, value);
}

uint32_t __system_property_serial(const struct prop_info *pi) { return atomic_load(&pi->serial); }
uint32_t __system_property_area_serial(void) { struct prop_area *a = open_area(); return a ? atomic_load(&a->area_serial) : 0; }
int __system_property_area_init(void) { return open_area() ? 0 : -1; }
int __system_property_set_filename(const char *f) { setenv("APKLAYER_PROPERTIES", f, 1); area = NULL; return 0; }

const struct prop_info *__system_property_find_nth(unsigned n)
{
    struct prop_area *a = open_area();
    if (!a || n >= atomic_load(&a->count)) return NULL;
    const struct prop_info *own = atomic_load(&overlay_count) ? overlay_find(a->records[n].name) : NULL;
    return own ? own : &a->records[n];
}

int __system_property_foreach(void (*fn)(const struct prop_info *, void *), void *cookie)
{
    struct prop_area *a = open_area();
    if (!a) return -1;
    for (uint32_t i = 0, n = atomic_load(&a->count); i < n; i++) {
        const struct prop_info *own = atomic_load(&overlay_count) ? overlay_find(a->records[i].name) : NULL;
        fn(own ? own : &a->records[i], cookie);
    }
    return 0;
}

int __system_property_set(const char *name, const char *value)
{
    struct prop_area *a = open_area();
    size_t nlen = name ? strlen(name) : 0, vlen = value ? strlen(value) : 0;
    if (!a || area_readonly || nlen == 0 || nlen >= PROP_NAME_MAX || vlen >= PROP_VALUE_MAX) return -1;
    lock_area(a);
    struct prop_info *pi = (struct prop_info *)__system_property_find(name);
    int r = 0;
    if (pi) {
        /* Android ro.* properties belong to the instance, not an app launch. */
        if (!strncmp(name, "ro.", 3)) { r = -1; }
        else {
            uint32_t s = atomic_load(&pi->serial);
            atomic_store(&pi->serial, s | 1); /* writer in progress */
            memset(pi->value, 0, sizeof pi->value);
            memcpy(pi->value, value, vlen);
            atomic_store(&pi->serial, (((uint32_t)vlen << 24) | (((s & 0xffffff) + 2) & 0xffffff)) & ~1u);
            futex(&pi->serial, FUTEX_WAKE, INT_MAX, NULL);
        }
    } else if (atomic_load(&a->count) >= MAX_RECORDS) {
        r = -1;
    } else {
        pi = &a->records[atomic_load(&a->count)];
        memcpy(pi->name, name, nlen + 1);
        memcpy(pi->value, value, vlen + 1);
        atomic_store(&pi->serial, (uint32_t)vlen << 24);
        atomic_fetch_add(&a->count, 1);
    }
    atomic_fetch_add(&a->area_serial, 1);
    futex(&a->area_serial, FUTEX_WAKE, INT_MAX, NULL);
    unlock_area(a);
    return r;
}

/* Blocks until the property (or, with pi NULL, any property) changes from old_serial. */
int __system_property_wait(const struct prop_info *pi, uint32_t old_serial, uint32_t *new_serial, const struct timespec *relative_timeout)
{
    struct prop_area *a = open_area();
    if (!a) return 0;
    _Atomic uint32_t *word = pi ? (_Atomic uint32_t *)&pi->serial : &a->area_serial;
    for (;;) {
        uint32_t now = atomic_load(word);
        if (now != old_serial && !(pi && (now & 1))) { if (new_serial) *new_serial = now; return 1; }
        if (futex(word, FUTEX_WAIT, old_serial, relative_timeout) < 0 && errno == ETIMEDOUT) return 0;
    }
}

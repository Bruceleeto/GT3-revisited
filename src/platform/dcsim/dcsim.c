/*
 * make dcsim: the Dreamcast build's program (src/platform/dc) as a Linux one, to see its memory. malloc (and C++'s new,
 * libstdc++ being linked in) is KOS's (newlib's dlmalloc, mallocr.inc) on an arena the size of the RAM the Dreamcast
 * leaves free: from the end of gt3r.elf's image to the top of its RAM. After Moon Engine's dcsim.
 *
 *   DCSIM_MEGS=<n>   RAM of the machine, 32 by default
 *
 * Out of memory and at the end: the peak, and the call sites holding the most.
 */
#define _GNU_SOURCE
#include <execinfo.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t k);
void *__real_memalign(size_t line, size_t n);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);

static unsigned char *arena; /* where DCSIM_HEAP_START is */
static uintptr_t mem_top, sbrk_at;
static void report(const char *why);

static void *dcsim_sbrk(ptrdiff_t n)
{
    uintptr_t base = sbrk_at, next;
    n = (n + 3) & ~3;
    next = base + n;
    if (next >= mem_top) {
        static int told;
        printf("Out of memory. Requested sbrk_base 0x%x, was 0x%x, diff %d\n", (unsigned)next, (unsigned)base, (int)n);
        if (!told++)
            report("out of memory");
        return (void *)-1;
    }
    sbrk_at = next;
    return arena + (base - DCSIM_HEAP_START);
}

#define malloc dl_malloc
#define calloc dl_calloc
#define realloc dl_realloc
#define memalign dl_memalign
#define free dl_free
#define cfree dl_cfree
#define valloc dl_valloc
#define pvalloc dl_pvalloc
#define mallinfo dl_mallinfo
#define mallopt dl_mallopt
#define malloc_stats dl_malloc_stats
#define malloc_trim dl_malloc_trim
#define malloc_usable_size dl_malloc_usable_size
#define HAVE_MMAP 0
#define MORECORE dcsim_sbrk
#define MORECORE_CLEARS 0
#define malloc_getpagesize (4096)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "mallocr.inc"
#pragma GCC diagnostic pop
#undef malloc
#undef calloc
#undef realloc
#undef memalign
#undef free
#undef mallinfo

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* every live block and the calls that made it */
enum { SLOTS = 1 << 20, FRAMES = 10 };
typedef struct {
    void *p; /* (void *)1: was one */
    unsigned size;
    void *by[FRAMES];
} block;
static block *blocks;
static unsigned most;
static volatile int busy; /* the report runs: its own allocations are libc's */

static unsigned slot_of(const void *p) { return (unsigned)(((uintptr_t)p >> 3) * 2654435761u) & (SLOTS - 1); }
static void remember(void *p, size_t n)
{
    void *by[FRAMES + 3] = {0};
    unsigned i = slot_of(p);
    if (!p)
        return;
    backtrace(by, FRAMES + 3);
    while (blocks[i].p > (void *)1)
        i = (i + 1) & (SLOTS - 1);
    blocks[i].p = p;
    blocks[i].size = (unsigned)n;
    memcpy(blocks[i].by, by + 3, sizeof blocks[i].by);
}
static void forget(const void *p)
{
    for (unsigned i = slot_of(p); p && blocks[i].p; i = (i + 1) & (SLOTS - 1))
        if (blocks[i].p == p) {
            blocks[i].p = (void *)1;
            return;
        }
}
static void start(void)
{
    if (arena)
        return;
    const char *megs = getenv("DCSIM_MEGS");
    mem_top = 0x8c000000u + (uintptr_t)(megs && *megs ? atoi(megs) : 32) * 1024 * 1024 - 64 * 1024;
    size_t size = mem_top - DCSIM_HEAP_START;
    unsigned char *at = mmap(NULL, size + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    blocks = mmap(NULL, SLOTS * sizeof *blocks, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED || blocks == MAP_FAILED)
        abort();
    arena = at + (DCSIM_HEAP_START & 4095);
    sbrk_at = DCSIM_HEAP_START;
    dl_malloc(105472); /* KOS's own before main */
}
static int ours(const void *p)
{
    return arena && (const unsigned char *)p >= arena && (const unsigned char *)p < arena + (mem_top - DCSIM_HEAP_START);
}
static void *made(void *p, size_t n)
{
    if (p) {
        remember(p, n);
        unsigned used = (unsigned)dl_mallinfo().uordblks;
        if (used > most)
            most = used;
    }
    return p;
}
void *__wrap_malloc(size_t n)
{
    if (busy)
        return __real_malloc(n);
    pthread_mutex_lock(&lock);
    start();
    void *p = made(dl_malloc(n), n);
    pthread_mutex_unlock(&lock);
    return p;
}
void *__wrap_calloc(size_t n, size_t k)
{
    if (busy)
        return __real_calloc(n, k);
    pthread_mutex_lock(&lock);
    start();
    void *p = k && n > SIZE_MAX / k ? NULL : made(dl_calloc(n, k), n * k);
    pthread_mutex_unlock(&lock);
    return p;
}
void *__wrap_memalign(size_t line, size_t n)
{
    if (busy)
        return __real_memalign(line, n);
    pthread_mutex_lock(&lock);
    start();
    void *p = made(dl_memalign(line, n), n);
    pthread_mutex_unlock(&lock);
    return p;
}
void *__wrap_aligned_alloc(size_t line, size_t n) { return __wrap_memalign(line, n); }
int __wrap_posix_memalign(void **out, size_t line, size_t n)
{
    *out = __wrap_memalign(line, n);
    return *out ? 0 : 12;
}
void *__wrap_realloc(void *old, size_t n)
{
    if ((old && !ours(old)) || (!old && busy))
        return __real_realloc(old, n);
    pthread_mutex_lock(&lock);
    start();
    void *p = dl_realloc(old, n);
    if (p || !n) {
        forget(old);
        made(p, n);
    }
    pthread_mutex_unlock(&lock);
    return p;
}
void __wrap_free(void *p)
{
    if (!ours(p)) { /* libc's own */
        __real_free(p);
        return;
    }
    pthread_mutex_lock(&lock);
    forget(p);
    dl_free(p);
    pthread_mutex_unlock(&lock);
}

/* ---- the report: who holds the memory ----------------------------------------------------------------------------- */

/* a call site: the first frame that is not the allocator's, libstdc++'s or a container's */
static const char *frame_name(void *pc, char *out, size_t n)
{
    char cmd[256];
    snprintf(cmd, sizeof cmd, "addr2line -C -f -s -e /proc/%d/exe %p", (int)getpid(), (void *)((char *)pc - 1));
    FILE *f = popen(cmd, "r");
    char fn[600] = "?", line[200] = "?";
    if (f) {
        if (!fgets(fn, sizeof fn, f) || !fgets(line, sizeof line, f))
            line[0] = 0;
        pclose(f);
    }
    fn[strcspn(fn, "\n")] = 0, line[strcspn(line, "\n")] = 0;
    snprintf(out, n, "%.110s  %s", fn, line);
    return out;
}
static int plumbing(const char *s)
{
    static const char *const skip[] = {"operator new", "std::", "__gnu_cxx::", "__wrap_", "made", "remember", "dl_",
                                       "gt3r::Bytes", "?"};
    for (size_t k = 0; k < sizeof skip / sizeof *skip; ++k)
        if (!strncmp(s, skip[k], strlen(skip[k])))
            return 1;
    return 0;
}
typedef struct {
    void *pc;
    unsigned bytes, count;
} site;
static int by_bytes(const void *a, const void *b)
{
    unsigned x = ((const site *)a)->bytes, y = ((const site *)b)->bytes;
    return x < y ? 1 : x > y ? -1 : 0;
}
static void report(const char *why)
{
    if (!blocks)
        return;
    busy = 1;
    enum { SITES = 1 << 14 };
    static site sites[SITES];
    static struct {
        void *pc;
        void *site;
    } names[1 << 14];
    int nsites = 0, nnames = 0;
    unsigned live = 0;
    char buf[800];
    for (unsigned i = 0; i < SLOTS; i++) {
        if (blocks[i].p <= (void *)1)
            continue;
        live += blocks[i].size;
        void *pc = blocks[i].by[0];
        for (int k = 0; k < FRAMES && blocks[i].by[k]; k++) { /* the first frame that is ours */
            void *at = blocks[i].by[k], *found = NULL;
            for (int j = 0; j < nnames; j++)
                if (names[j].pc == at) {
                    found = names[j].site;
                    break;
                }
            if (!found) {
                found = plumbing(frame_name(at, buf, sizeof buf)) ? NULL : at;
                if (nnames < (int)(sizeof names / sizeof *names))
                    names[nnames].pc = at, names[nnames].site = found ? found : (void *)1, nnames++;
            }
            if (found && found != (void *)1) {
                pc = found;
                break;
            }
        }
        int j = 0;
        while (j < nsites && sites[j].pc != pc)
            j++;
        if (j == nsites && nsites < SITES)
            sites[nsites++] = (site){pc, 0, 0};
        if (j < nsites)
            sites[j].bytes += blocks[i].size, sites[j].count++;
    }
    qsort(sites, (size_t)nsites, sizeof *sites, by_bytes);
    printf("DCSIM %s: %u KB held (%u KB at most) of %u KB free after the program's %u KB\n", why, live >> 10, most >> 10,
           (unsigned)(mem_top - DCSIM_HEAP_START) >> 10, (unsigned)(DCSIM_HEAP_START - 0x8c000000u) >> 10);
    for (int j = 0; j < nsites && j < 25; j++)
        printf("  %7u KB %6u x  %s\n", sites[j].bytes >> 10, sites[j].count, frame_name(sites[j].pc, buf, sizeof buf));
    fflush(stdout);
    busy = 0;
}
/* the program's own report (main_dc.cpp) */
void dcsim_report(const char *why)
{
    pthread_mutex_lock(&lock);
    report(why);
    pthread_mutex_unlock(&lock);
}

/* ---- the renderer (src/platform/dc/dc_render.h): none here, the race runs headless -------------------------------- */

typedef struct dc_course dc_course;
int dc_render_init(void) { return 1; }
dc_course *dc_course_load(const char *path) { (void)path; return NULL; }
dc_course *dc_car_load(const char *path) { (void)path; return NULL; }
void dc_course_free(dc_course *c) { (void)c; }
int dc_render_shot(const char *path) { (void)path; return 1; }
void dc_render_frame(const dc_course *c, const void *models, int n, const void *cam, const void *env, void *stats)
{
    (void)c, (void)models, (void)n, (void)cam, (void)env, (void)stats;
}
void dc_chase_cam(const float pos[3], const float rot[9], void *cam) { (void)pos, (void)rot, (void)cam; }

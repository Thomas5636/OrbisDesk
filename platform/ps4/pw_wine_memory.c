/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* W080: how much memory this title has, for ntdll's SystemBasicInformation and
 * SystemPerformanceInformation (GlobalMemoryStatusEx). Until W079 the performance query was
 * STATUS_NOT_SUPPORTED on the PS4, so GlobalMemoryStatusEx failed and Mesa's Zink refused
 * to start ("failed to get total physical memory").
 *
 * A title has two pools: direct memory (the GPU's, RADV's buffers and, since W175, Wine's
 * commits of 1 MiB or more) and flexible memory (mmap). The total is the direct memory size plus
 * the flexible memory still available. The kernel does not report the flexible pool's
 * configured size, so the total leaves out flexible memory already in use and is not Windows'
 * exact physical memory figure. Each call's numbers come from the kernel at the time of the call.
 *
 * Free direct memory: sceKernelAvailableDirectMemorySize answers with the largest free range
 * only. Since W175 Wine allocates and partly releases direct memory per commit, so the free
 * space splits into many ranges, and the largest one alone understates what is free. The
 * allocated ranges are walked instead (sceKernelDirectMemoryQuery, find-next) and free = size -
 * allocated. The largest range stays the figure when the walk fails or disagrees with it (free
 * in total below the largest free range). The first answer is logged, and so is every switch
 * between the two methods.
 *
 * The SDK's orbis/libkernel.h declares the two Available functions with their output
 * pointers as plain values, so they are declared here as the kernel takes them.
 *
 * The mini-app pool (Settings, "Extra 700 MB of RAM patch", /data/orbisdesk/minipool.on): Crema's GPU
 * buffers may borrow /dev/dmem0 (768 MB, tools/vk-h0/patch-crema-minipool.py), which the kernel keeps
 * apart from the title's direct memory, so without this the borrowed memory showed nowhere (MangoHud's
 * RAM figure is this one): the total stayed the same and "used" even went down, because a buffer in
 * dmem0 leaves game-pool memory free. While the switch file exists the pool's 768 MB are added to the
 * total and its free bytes to the available figure, so what is borrowed counts as used. The free bytes
 * are the sum of dmem0's free runs (the kernel's largest-free-run query, asked again on each side of the
 * run it returns); on a query failure the pool is left out. */
#include <dirent.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "pw_trace.h"  /* alpha 2 */

extern size_t sceKernelGetDirectMemorySize( void );
extern int32_t sceKernelAvailableFlexibleMemorySize( size_t *size );
extern int32_t sceKernelAvailableDirectMemorySize( off_t start, off_t end, size_t alignment, off_t *found,
                                                   size_t *size );
extern int32_t sceKernelDirectMemoryQuery( off_t offset, int32_t flags, void *info, size_t info_size );

int pw_wine_memory_info( unsigned long long *total, unsigned long long *available );

#define PW_MINIPOOL_SWITCH "/data/orbisdesk/minipool.on"
#define PW_MINIPOOL_BYTES (768ull << 20)

/* a raw FreeBSD system call: the result, or -errno (as Crema's ps4_mp_sys) */
static long pw_mp_sys( long n, long a1, long a2, long a3 )
{
    long ret;
    unsigned char cf;
    __asm__ volatile( "syscall\n\tsetc %1"
                      : "=a"(ret), "=q"(cf)
                      : "a"(n), "D"(a1), "S"(a2), "d"(a3)
                      : "rcx", "r11", "r8", "r9", "r10", "memory", "cc" );
    return cf ? -ret : ret;
}

/* free bytes of dmem0 in [start, end): the largest free run there plus, recursively, the free runs on
 * either side of it; -1 on a failed query or too many runs */
static long long pw_minipool_free_in( long fd, unsigned long long start, unsigned long long end, unsigned *queries )
{
    unsigned long long q[4] = { start, end, 0x4000, 0 };
    long long left, right;
    if (start >= end) return 0;
    if (++*queries > 4096) return -1;
    if (pw_mp_sys( 54, fd, (long)0xc0208016ul, (long)q ) < 0) return -1;  /* ioctl: largest free run */
    if (!q[3]) return 0;
    if (q[0] < start || q[0] + q[3] > end) return -1;
    left = pw_minipool_free_in( fd, start, q[0], queries );
    right = left < 0 ? -1 : pw_minipool_free_in( fd, q[0] + q[3], end, queries );
    return right < 0 ? -1 : left + right + (long long)q[3];
}

/* dmem0's free bytes while the switch is on, else -1 (the pool is then not counted) */
static long long pw_minipool_free( void )
{
    static long fd = -1;
    static int logged;
    unsigned queries = 0;
    long long free_bytes;
    struct stat st;
    if (stat( PW_MINIPOOL_SWITCH, &st )) return -1;
    if (fd < 0) fd = pw_mp_sys( 5, (long)"/dev/dmem0", 2 /* O_RDWR */, 0 );
    if (fd < 0) return -1;
    free_bytes = pw_minipool_free_in( fd, 0, PW_MINIPOOL_BYTES, &queries );
    if (logged++ < 4)
        fprintf( stderr, "PWMEM minipool counted: pool=%llu free=%lld queries=%u\n", PW_MINIPOOL_BYTES,
                 free_bytes, queries );
    return free_bytes >= 0 && (unsigned long long)free_bytes <= PW_MINIPOOL_BYTES ? free_bytes : -1;
}

/* SceKernelDirectMemoryQueryInfo */
struct pw_dmem_query { off_t start, end; int32_t type; };
enum { PW_DMQ_FIND_NEXT = 1, PW_DMQ_WALK_MAX = 65536 };
#define PW_KERNEL_EACCES ((int32_t)0x8002000d)  /* no allocated range at or after the offset */

/* What the walk saw last, for the boot line: run-0055 (12.50) stopped after 17 ranges with
 * rc 0 on a record the first version rejected, and its values were not logged. */
struct pw_dmem_walk { int32_t last_rc; unsigned ranges; int inclusive; const char *stop;
                      long long offset, start, end; int32_t type; };

/* bytes of direct memory this title has allocated below `direct`, or -1 when the walk did not
 * finish cleanly. Two readings of a record are accepted: `end` one past the range (shadPS4) or
 * the range's last byte, which shows as the same record coming back for a query at its end;
 * the walk then counts `end` inclusively. A range reaching past `direct` is counted up to it. */
static long long pw_direct_allocated( size_t direct, struct pw_dmem_walk *w )
{
    struct pw_dmem_query query;
    off_t offset = 0, last_start = -1, last_end = -1;
    long long allocated = 0;
    unsigned n;

    w->ranges = 0; w->inclusive = 0; w->stop = "limit";
    for (n = 0; n < PW_DMQ_WALK_MAX && (size_t)offset < direct; n++)
    {
        int32_t rc = sceKernelDirectMemoryQuery( offset, PW_DMQ_FIND_NEXT, &query, sizeof(query) );
        off_t from, to;

        w->last_rc = rc; w->offset = offset;
        if (rc == PW_KERNEL_EACCES) { w->stop = "end"; return allocated; }
        if (rc) { w->stop = "rc"; return -1; }
        w->start = query.start; w->end = query.end; w->type = query.type;
        if (query.start == last_start && query.end == last_end && !w->inclusive && query.end == offset)
        {
            /* the query at a record's end returned that record: ends are its last byte */
            w->inclusive = 1;
            allocated += w->ranges;  /* one byte more for each range counted so far */
            offset = query.end + 1;
            continue;
        }
        to = w->inclusive ? query.end + 1 : query.end;
        if (to <= query.start) { w->stop = "empty"; return -1; }
        if (to <= offset) { w->stop = "backwards"; return -1; }
        from = query.start > offset ? query.start : offset;
        if ((size_t)from >= direct) { w->stop = "past_size"; return allocated; }
        if ((size_t)to > direct) to = (off_t)direct;
        allocated += to - from;
        last_start = query.start; last_end = query.end;
        offset = to;
        w->ranges++;
    }
    if ((size_t)offset >= direct) { w->stop = "size"; return allocated; }
    return -1;
}

int pw_wine_memory_info( unsigned long long *total, unsigned long long *available )
{
    static int logged, last_method = -1;
    static unsigned switches;
    size_t flexible = 0, direct = sceKernelGetDirectMemorySize(), direct_free = 0, largest = 0;
    off_t found = 0;
    int32_t flexible_result = sceKernelAvailableFlexibleMemorySize( &flexible );
    int32_t direct_result = sceKernelAvailableDirectMemorySize( 0, (off_t)direct, 0, &found, &largest );
    struct pw_dmem_walk walk = { 0, 0, 0, "none", -1, -1, -1, -1 };
    long long allocated = -1;
    int method;

    if (direct_result) largest = 0;
    if (direct) allocated = pw_direct_allocated( direct, &walk );
    /* summed when the walk finished and agrees with the largest free range */
    method = allocated >= 0 && (size_t)allocated <= direct && direct - (size_t)allocated >= largest;
    direct_free = method ? direct - (size_t)allocated : largest;

    if (!logged++)
        fprintf( stderr, "PWBOOT memory_info direct=%zu direct_free=%zu (rc=%#x) flexible_free=%zu (rc=%#x)"
                 " direct_largest_free=%zu direct_allocated=%lld ranges=%u query_rc=%#x free_source=%s"
                 " walk_stop=%s inclusive=%d last_offset=%#llx last_start=%#llx last_end=%#llx last_type=%d\n",
                 direct, direct_free, (unsigned)direct_result, flexible, (unsigned)flexible_result,
                 largest, allocated, walk.ranges, (unsigned)walk.last_rc, method ? "summed" : "largest_range",
                 walk.stop, walk.inclusive, walk.offset, walk.start, walk.end, walk.type );
    else if (method != last_method && pw_trace_on() && switches++ < 16)
        fprintf( stderr, "PWMEM direct_free source=%s free=%zu largest=%zu allocated=%lld ranges=%u query_rc=%#x"
                 " walk_stop=%s inclusive=%d last_offset=%#llx last_start=%#llx last_end=%#llx\n",
                 method ? "summed" : "largest_range", direct_free, largest, allocated, walk.ranges,
                 (unsigned)walk.last_rc, walk.stop, walk.inclusive, walk.offset, walk.start, walk.end );
    last_method = method;
    if (flexible_result || !direct) return -1;
    *total = (unsigned long long)direct + flexible;
    *available = (unsigned long long)direct_free + flexible;
    {
        const long long mini_free = pw_minipool_free();
        if (mini_free >= 0)
        {
            *total += PW_MINIPOOL_BYTES;
            *available += (unsigned long long)mini_free;
        }
    }
    return 0;
}

/* Wine borrows from the mini-app pool too ("wine=on" in the switch file, off without it). Wine's commits are
 * direct memory of the game pool (W175, tools/build-audio-ps4.py); when the game pool has nothing left, a
 * commit of 64 KiB or more that is not executable is given a dmem0 range instead of failing. The game pool
 * is always tried first.
 *
 * These ranges are recorded here, apart from virtual.c's records, because the kernel's answers about a dmem0
 * mapping are unknown: if sceKernelVirtualQuery reports neither "committed" nor "direct" for it, Wine would
 * map fresh memory over the page and lose its contents. So virtual.c and pw_wine_platform.c ask
 * pw_wine_borrow_covers before they map anything. A decommit does not keep a borrowed range (unlike the game
 * pool's): it is released, and a later commit takes memory again.
 *
 * Each process writes its ranges to /data/orbisdesk/minipool/<pid>.wine.txt; the graphics driver's recovery
 * (tools/vk-h0/patch-crema-minipool.py) gives back what a process that ended left there. */
#define PW_BORROW_LEDGER_DIR "/data/orbisdesk/minipool"
#define PW_BORROW_MIN 0x10000u
enum { PW_BORROW_MAX = 4096 };
static struct { char *base; size_t size; unsigned long long phys; } pw_borrowed[PW_BORROW_MAX];
static unsigned pw_borrow_count;
static unsigned long long pw_borrow_bytes;
static pthread_mutex_t pw_borrow_lock = PTHREAD_MUTEX_INITIALIZER;

/* a raw FreeBSD system call with six arguments: the result, or -errno */
static long pw_mp_sys6( long n, long a1, long a2, long a3, long a4, long a5, long a6 )
{
    register long r10 __asm__("r10") = a4;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    long ret;
    unsigned char cf;
    __asm__ volatile( "syscall\n\tsetc %1"
                      : "=a"(ret), "=q"(cf), "+r"(r10), "+r"(r8), "+r"(r9)
                      : "a"(n), "D"(a1), "S"(a2), "d"(a3)
                      : "rcx", "r11", "memory", "cc" );
    return cf ? -ret : ret;
}

static long pw_borrow_fd(void)  /* pw_borrow_lock held */
{
    static long fd = -1;
    if (fd < 0) fd = pw_mp_sys( 5, (long)"/dev/dmem0", 2 /* O_RDWR */, 0 );
    return fd;
}

/* "wine=on" in the switch file, looked at again at most once a second (pw_borrow_lock held) */
static int pw_borrow_enabled(void)
{
    static int enabled;
    static long long checked;
    struct timespec now = { 0, 0 };
    char line[64];
    FILE *f;

    clock_gettime( CLOCK_MONOTONIC, &now );
    if (checked && now.tv_sec < checked) return enabled;
    checked = (long long)now.tv_sec + 1;
    enabled = 0;
    if ((f = fopen( PW_MINIPOOL_SWITCH, "r" )))
    {
        while (fgets( line, sizeof(line), f ))
            if (!strncmp( line, "wine=on", 7 )) enabled = 1;
        fclose( f );
    }
    return enabled;
}

static void pw_borrow_ledger(void)  /* pw_borrow_lock held */
{
    char name[96], tmp[112];
    unsigned i;
    FILE *f;

    snprintf( name, sizeof(name), PW_BORROW_LEDGER_DIR "/%d.wine.txt", (int)pw_mp_sys( 20 /* getpid */, 0, 0, 0 ) );
    if (!pw_borrow_count) { remove( name ); return; }
    mkdir( "/data/orbisdesk", 0777 );
    mkdir( PW_BORROW_LEDGER_DIR, 0777 );
    snprintf( tmp, sizeof(tmp), "%s.new", name );
    if (!(f = fopen( tmp, "w" ))) return;
    for (i = 0; i < pw_borrow_count; i++)
        fprintf( f, "%llx %llx\n", pw_borrowed[i].phys, (unsigned long long)pw_borrowed[i].size );
    fclose( f );
    rename( tmp, name );
}

static long pw_borrow_give_back( long fd, unsigned long long phys, unsigned long long size )
{
    unsigned long long q[2] = { phys, size };
    return pw_mp_sys( 54, fd, (long)0x80108002ul, (long)q );  /* ioctl: release */
}

/* maps dmem0 memory, read/write and zeroed, over [addr, addr + size); 0, or -1 when nothing was borrowed */
int pw_wine_borrow_map( char *addr, size_t size, int prot );
int pw_wine_borrow_map( char *addr, size_t size, int prot )
{
    static unsigned logged, refused;
    unsigned long long q[5] = { 0, PW_MINIPOOL_BYTES, size, 0x4000, 0 /* WB_ONION */ };
    long fd, r, at;

    if (size < PW_BORROW_MIN || (prot & 4 /* PROT_EXEC */)) return -1;
    pthread_mutex_lock( &pw_borrow_lock );
    if (!pw_borrow_enabled() || pw_borrow_count == PW_BORROW_MAX || (fd = pw_borrow_fd()) < 0) goto fail;
    r = pw_mp_sys( 54, fd, (long)0xc0288010ul, (long)q );  /* ioctl: allocate */
    if (r < 0)
    {
        if (refused++ < 8)
            fprintf( stderr, "PWVM borrow %p size=%#zx refused errno=%ld (%llu bytes borrowed)\n",
                     addr, size, -r, pw_borrow_bytes );
        goto fail;
    }
    at = pw_mp_sys6( 477 /* mmap */, (long)addr, (long)size, 3 /* read/write */, 0x11 /* shared, fixed */,
                     fd, (long)q[0] );
    if (at != (long)addr)
    {
        pw_borrow_give_back( fd, q[0], size );
        fprintf( stderr, "PWVM borrow %p size=%#zx map failed result=%#lx\n", addr, size, at );
        goto fail;
    }
    pw_borrowed[pw_borrow_count].base = addr;
    pw_borrowed[pw_borrow_count].size = size;
    pw_borrowed[pw_borrow_count].phys = q[0];
    pw_borrow_count++;
    pw_borrow_bytes += size;
    pw_borrow_ledger();
    if (logged++ < 64)
        fprintf( stderr, "PWVM borrow %p size=%#zx from dmem0 (%llu bytes borrowed by Wine now)\n",
                 addr, size, pw_borrow_bytes );
    pthread_mutex_unlock( &pw_borrow_lock );
    memset( addr, 0, size );
    return 0;
fail:
    pthread_mutex_unlock( &pw_borrow_lock );
    return -1;
}

/* gives back what is borrowed under [start, start + size). The part is mapped over with no access first, so
 * no address stays on memory that has gone back to the pool; the caller re-reserves or unmaps it after. */
void pw_wine_borrow_release( void *start, size_t size );
void pw_wine_borrow_release( void *start, size_t size )
{
    char *lo = start, *hi = lo + size;
    unsigned i = 0, changed = 0;

    pthread_mutex_lock( &pw_borrow_lock );
    while (i < pw_borrow_count)
    {
        char *a = pw_borrowed[i].base, *b = a + pw_borrowed[i].size;
        char *cut_lo = a > lo ? a : lo, *cut_hi = b < hi ? b : hi;
        unsigned long long phys = pw_borrowed[i].phys;
        long r;

        if (cut_lo >= cut_hi) { i++; continue; }
        pw_mp_sys6( 477, (long)cut_lo, cut_hi - cut_lo, 0, 0x1012 /* private, fixed, anonymous */, -1, 0 );
        r = pw_borrow_give_back( pw_borrow_fd(), phys + (cut_lo - a), cut_hi - cut_lo );
        if (r < 0) fprintf( stderr, "PWVM borrow release %p-%p failed errno=%ld\n", cut_lo, cut_hi, -r );
        pw_borrow_bytes -= cut_hi - cut_lo;
        changed = 1;
        if (cut_lo > a && cut_hi < b)  /* the middle went: the tail becomes a record of its own */
        {
            if (pw_borrow_count < PW_BORROW_MAX)
            {
                pw_borrowed[pw_borrow_count].base = cut_hi;
                pw_borrowed[pw_borrow_count].size = b - cut_hi;
                pw_borrowed[pw_borrow_count].phys = phys + (cut_hi - a);
                pw_borrow_count++;
            }
            pw_borrowed[i++].size = cut_lo - a;
        }
        else if (cut_lo > a) pw_borrowed[i++].size = cut_lo - a;
        else if (cut_hi < b)
        {
            pw_borrowed[i].phys = phys + (cut_hi - a);
            pw_borrowed[i].base = cut_hi;
            pw_borrowed[i++].size = b - cut_hi;
        }
        else pw_borrowed[i] = pw_borrowed[--pw_borrow_count];
    }
    if (changed) pw_borrow_ledger();
    pthread_mutex_unlock( &pw_borrow_lock );
}

/* the end of the borrowed range that holds addr, or NULL; then *next (when given) is lowered to the first
 * borrowed range that starts between addr and it */
char *pw_wine_borrow_covers( const void *addr, char **next );
char *pw_wine_borrow_covers( const void *addr, char **next )
{
    const char *p = addr;
    char *end = NULL;
    unsigned i;

    if (!__atomic_load_n( &pw_borrow_count, __ATOMIC_ACQUIRE )) return NULL;
    pthread_mutex_lock( &pw_borrow_lock );
    for (i = 0; i < pw_borrow_count; i++)
    {
        char *a = pw_borrowed[i].base, *b = a + pw_borrowed[i].size;
        if (a <= p && p < b) { end = b; break; }
        if (next && a > p && a < *next) *next = a;
    }
    pthread_mutex_unlock( &pw_borrow_lock );
    return end;
}

unsigned long long pw_wine_borrowed_bytes(void);
unsigned long long pw_wine_borrowed_bytes(void)
{
    pthread_mutex_lock( &pw_borrow_lock );
    const unsigned long long bytes = pw_borrow_bytes;
    pthread_mutex_unlock( &pw_borrow_lock );
    return bytes;
}

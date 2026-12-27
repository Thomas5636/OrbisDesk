#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Wine's borrowing from the mini-app pool (platform/ps4/pw_wine_memory.c, "wine=on"): off without the line,
never for executable or small ranges, and partial releases keep the records and the physical offsets right.
The code is taken from the source and run with the kernel's calls replaced by a first-fit model."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root/'platform/ps4/pw_wine_memory.c').read_text()
body = source[source.index('#define PW_BORROW_LEDGER_DIR'):]
raw = body[body.index('/* a raw FreeBSD system call with six'):body.index('static long pw_borrow_fd(')]
body = body.replace(raw, '').replace('PW_BORROW_LEDGER_DIR "/data/orbisdesk/minipool"', 'PW_BORROW_LEDGER_DIR "ledger"')
body = body.replace('"/data/orbisdesk"', '"."')
code = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#define PW_MINIPOOL_SWITCH "switch"
#define PW_MINIPOOL_BYTES (768ull << 20)
#define PAGES (PW_MINIPOOL_BYTES / 0x4000)
static unsigned char used[PAGES];
static size_t in_use(void) { size_t n = 0; for (size_t i = 0; i < PAGES; i++) n += used[i]; return n * 0x4000; }
static long pw_mp_sys(long n, long a1, long a2, long a3)
{
    unsigned long long *q = (unsigned long long *)a3;
    (void)a1;
    if (n == 20) return 42;
    if (n == 5) return 7;
    if ((unsigned)a2 == 0xc0288010u) {
        size_t len = q[2] / 0x4000, k;
        for (size_t p = 0; p + len <= PAGES; p++) {
            for (k = 0; k < len && !used[p + k]; k++);
            if (k == len) { memset(used + p, 1, len); q[0] = p * 0x4000; return 0; }
            p += k;
        }
        return -12;
    }
    assert((unsigned)a2 == 0x80108002u);
    for (size_t p = q[0] / 0x4000; p < (q[0] + q[1]) / 0x4000; p++) { assert(used[p]); used[p] = 0; }
    return 0;
}
static char memory[64 << 20];
static long pw_mp_sys6(long n, long a1, long a2, long a3, long a4, long a5, long a6)
{
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    assert(n == 477);
    return a1;
}
''' + body + r'''
static void sw(const char *text) { FILE *f = fopen(PW_MINIPOOL_SWITCH, "w"); fputs(text, f); fclose(f); }
static void later(void) { struct timespec t = { 2, 100000000 }; nanosleep(&t, 0); }
int main(void)
{
    const size_t mb = 1 << 20;
    char *a = memory, *next;

    sw("on\nreserve_mb=4096\n");
    assert(pw_wine_borrow_map(a, mb, 3) == -1 && !in_use());          /* no wine=on */
    later();
    sw("on\nreserve_mb=4096\nwine=on\r\n");
    assert(pw_wine_borrow_map(a, 0x4000, 3) == -1);                   /* too small */
    assert(pw_wine_borrow_map(a, mb, 7) == -1 && !in_use());          /* executable */
    assert(!pw_wine_borrow_map(a, 8 * mb, 3) && in_use() == 8 * mb && pw_wine_borrowed_bytes() == 8 * mb);
    assert(pw_wine_borrow_covers(a + mb, 0) == a + 8 * mb && !pw_wine_borrow_covers(a + 8 * mb, 0));
    /* the middle goes: two records, the tail at the matching physical offset */
    pw_wine_borrow_release(a + 2 * mb, mb);
    assert(pw_borrow_count == 2 && in_use() == 7 * mb && !used[2 * mb / 0x4000] && used[3 * mb / 0x4000]);
    next = a + 8 * mb;
    assert(!pw_wine_borrow_covers(a + 2 * mb, &next) && next == a + 3 * mb);
    pw_wine_borrow_release(a, mb);                                    /* a head */
    pw_wine_borrow_release(a + 7 * mb, 4 * mb);                       /* a tail, past the end */
    assert(in_use() == 5 * mb && pw_wine_borrowed_bytes() == 5 * mb);
    pw_wine_borrow_release(a, 64 * mb);
    assert(!pw_borrow_count && !in_use() && !pw_wine_borrowed_bytes());
    /* a full pool refuses */
    assert(!pw_wine_borrow_map(a, 16 * mb, 3));
    memset(used, 1, PAGES);
    assert(pw_wine_borrow_map(a + 16 * mb, mb, 3) == -1 && pw_borrow_count == 1);
    puts("PASS Wine borrow: off without wine=on, partial releases keep records and offsets");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    d = Path(directory)
    (d/'t.c').write_text(code)
    subprocess.run(['cc', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-D_DEFAULT_SOURCE', '-pthread',
                    str(d/'t.c'), '-o', str(d/'t')], check=True)
    subprocess.run([str(d/'t')], cwd=d, check=True)

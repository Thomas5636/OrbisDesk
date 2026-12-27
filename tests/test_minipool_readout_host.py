#!/usr/bin/env python3
"""Host check of platform/ps4/pw_wine_memory.c: the mini-app pool's free bytes, summed from the largest-free-run query."""
import pathlib
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
source = (ROOT / 'platform/ps4/pw_wine_memory.c').read_text()
start = source.index('/* free bytes of dmem0 in [start, end)')
helper = source[start:source.index("/* dmem0's free bytes while the switch is on")]
CODE = r"""
#include <assert.h>
#include <stdio.h>
#define MB (1ull<<20)
#define POOL (768*MB)
static struct {unsigned long long at,size;} runs[1024];
static int count,empty; /* empty: the answer for a range with nothing free: 0, -errno, or 1 (a run outside the range) */
static long pw_mp_sys(long n,long fd,long request,long arg)
{
    unsigned long long *q=(unsigned long long *)arg,best=0,at=0;
    assert(n==54&&fd==7&&request==(long)0xc0208016ul);
    for(int i=0;i<count;i++) {
        unsigned long long s=runs[i].at>q[0]?runs[i].at:q[0],e=runs[i].at+runs[i].size<q[1]?runs[i].at+runs[i].size:q[1];
        if(e>s&&e-s>best) {best=e-s;at=s;}
    }
    if(!best) {
        if(empty<0) return empty;
        if(empty) {q[0]=q[1];q[3]=MB;} else q[3]=0;
        return 0;
    }
    q[0]=at;q[3]=best;return 0;
}
""" + helper + r"""
static long long sum(void) {unsigned queries=0;long none=0;return pw_minipool_free_in(7,0,POOL,&queries,&none);}
int main(void)
{
    const int answers[]={0,-12,-35,-22,1};
    for(int i=0;i<5;i++) {
        empty=answers[i];
        count=1;runs[0].at=0;runs[0].size=POOL;assert(sum()==(long long)POOL);              /* all free */
        runs[0].at=194*MB;runs[0].size=574*MB;assert(sum()==(long long)(574*MB));           /* part in use */
        count=2;runs[1].at=100*MB;runs[1].size=MB;assert(sum()==(long long)(575*MB));       /* the console's case */
        count=384;for(int k=0;k<384;k++) {runs[k].at=2*k*MB;runs[k].size=MB;}
        assert(sum()==(long long)(384*MB));                                                 /* in pieces */
    }
    count=0;
    empty=0;assert(sum()==0);empty=-12;assert(sum()==0);empty=-35;assert(sum()==0);         /* full */
    empty=-9;assert(sum()==-1);empty=1;assert(sum()==-1);                                   /* the query itself fails */
    puts("PASS: mini-app pool free bytes");
    return 0;
}
"""
with tempfile.TemporaryDirectory() as temporary:
    out = pathlib.Path(temporary)
    (out / 't.c').write_text(CODE)
    subprocess.run([shutil.which('clang') or shutil.which('cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    str(out / 't.c'), '-o', str(out / 't')], check=True)
    subprocess.run([str(out / 't')], check=True)

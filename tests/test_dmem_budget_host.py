#!/usr/bin/env python3
"""Host check of native/hw_dmem_budget.h: the sysctl written, root only around it, and the consoles left alone."""
import pathlib
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
CODE = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "hw_dmem_budget.h"
static int user,euid,writes,fail_at,refuse_root,error_value;
static uint64_t written;
static int fake_sysctl(const int *name,unsigned int count,void *old,size_t *old_size,const void *new_,size_t new_size)
{
    assert(euid==0);
    if(count==2&&name[0]==0&&name[1]==3) {
        assert(new_size==strlen("kern.dmem.game_budget_limit")&&!memcmp(new_,"kern.dmem.game_budget_limit",new_size));
        if(fail_at==1) {error_value=ENOENT;return -1;}
        ((int*)old)[0]=1;((int*)old)[1]=45;((int*)old)[2]=366;*old_size=3*sizeof(int);return 0;
    }
    assert(count==3&&name[2]==366&&!old&&!old_size&&new_size==8);
    if(fail_at==2) {error_value=EPERM;return -1;}
    memcpy(&written,new_,8);writes++;return 0;
}
static int fake_geteuid(void) {return euid;}
static int fake_seteuid(int id) {if(!id&&refuse_root)return EPERM;euid=id;return 0;}
static int fake_error(void) {return error_value;}
static const struct hw_dmem_ops ops={fake_sysctl,fake_geteuid,fake_seteuid,fake_error};
static int run(int start,int model,uint64_t dmem,char *line)
{
    user=euid=start;writes=0;written=0;
    int ok=hw_dmem_budget_raise(&ops,model,dmem,line,128);
    assert(euid==user);
    return ok;
}
int main(void)
{
    char line[128];
    assert(run(1,0,4608ULL<<20,line)&&writes==1&&written==(5376ULL<<20)&&strstr(line,"raised limit_mb=5376"));
    assert(run(0,0,4608ULL<<20,line)&&writes==1);
    assert(!run(1,1,4608ULL<<20,line)&&!writes&&strstr(line,"skipped"));   /* PS4 Pro */
    assert(!run(1,0,5120ULL<<20,line)&&!writes&&strstr(line,"skipped"));   /* another size */
    refuse_root=1;assert(!run(1,0,4608ULL<<20,line)&&!writes&&strstr(line,"seteuid(0)"));refuse_root=0;
    fail_at=1;assert(!run(1,0,4608ULL<<20,line)&&!writes&&strstr(line,"step=name"));
    fail_at=2;assert(!run(1,0,4608ULL<<20,line)&&!writes&&strstr(line,"step=write"));
    puts("PASS: native/hw_dmem_budget.h");
    return 0;
}
'''
compiler = shutil.which('clang') or shutil.which('cc')
with tempfile.TemporaryDirectory() as temporary:
    out = pathlib.Path(temporary)
    (out / 't.c').write_text(CODE)
    subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-D_GNU_SOURCE', '-I', str(ROOT / 'native'),
                    str(out / 't.c'), '-o', str(out / 't')], check=True)
    subprocess.run([str(out / 't')], check=True)

hardware = (ROOT / 'native/wine_hardware.c').read_text()
assert 'pw_hw_dmem_budget("jailbreak");' in hardware and 'if(!jailbroken||stat("/data/orbisdesk/minipool.on",&st)) return;' in hardware
assert 'pw_hw_dmem_budget("switch");' in (ROOT / 'native/steam/steam_bigpicture_state.inc.cpp').read_text()
print('PASS: called at the jailbreak and from the switch')

# the hosted client is a separate object: a hook the bootstrap ELF lacks must be listed or its build stops
listed = (ROOT / 'tools/build-steam-hosted.py').read_text().split('NEW_IMPORTS={')[1].split('\nsha=')[0]
assert "'pw_hw_dmem_budget'" in listed
print('PASS: the hosted client may import the hook')

"""Compile the real profiler against deterministic host clock/GE stubs."""
from pathlib import Path
import subprocess
import tempfile
import resource

resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

root = Path(__file__).parent.resolve()
stubs = {
    "pspkernel.h": "#include <stdint.h>\nuint32_t sceKernelGetSystemTimeLow(void);\n",
    "pspgu.h": "#define GU_CALLBACK_SIGNAL 1\n#define GU_CALLBACK_FINISH 2\n#define GU_BEHAVIOR_CONTINUE 0\nvoid sceGuSetCallback(int,void(*)(int));\nvoid sceGuSignal(int,int);\n",
    "data_win.h": "typedef struct { const char* name; } Object;\nstruct DataWin { struct { unsigned count; Object* objects; } objt; };\n",
}
test = r'''
#include <assert.h>
#include "metro_profile.h"
#include "data_win.h"
static unsigned now;
uint32_t sceKernelGetSystemTimeLow(void) { return now; }
void sceGuSetCallback(int id,void(*cb)(int)) {(void)id;(void)cb;}
void sceGuSignal(int a,int b) {(void)a;(void)b;}
int main(void) {
    Object objects[]={{"enemy"},{"wall"}};
    struct DataWin data={.objt={.count=2,.objects=objects}};
    MetroProf_init(true,&data);
    MetroProf_startStep(1,0,0,0x200,true);
    assert(MetroProf_isStepSample());
    MetroProf_begin(METRO_PROF_STEP);
    now=5; MetroProf_beginVm(false,0,0,0); MetroProf_tagStepVm(7,3);
    now=10; MetroProf_beginAI(0);
    now=20; MetroProf_beginCollision(METRO_COL_PLACE_FREE,0);
    now=25; MetroMaskScope mask=MetroProf_enterMask(METRO_PROF_MASK_PAIR,0,1); mask.cells=3;
    now=45; MetroProf_leaveMask(&mask);
    now=50; MetroProf_end();
    now=70; MetroProf_end();
    now=75; MetroProf_end();
    now=80; MetroProf_begin(METRO_PROF_RESTART);
    now=180; MetroProf_end();
    now=200; MetroProf_end(); MetroProf_sampleCollision(1); MetroProf_finishStep(true);
    assert(!MetroProf_isStepSample());
    MetroProf_startStep(2,0,1,0,true); assert(!MetroProf_isStepSample());
    MetroProf_begin(METRO_PROF_STEP); now=240; MetroProf_end(); MetroProf_finishStep(true);
    MetroProf_startStep(3,0,2,0,true);
    MetroProf_begin(METRO_PROF_STEP); now=540; MetroProf_end(); MetroProf_finishStep(false);
    MetroProf_startStep(4,1,0,1,false);
    MetroProf_begin(METRO_PROF_STEP); now=550; MetroProf_begin(METRO_PROF_RESTART);
    now=600; MetroProf_end(); now=620; MetroProf_end(); MetroProf_finishStep(true);
    MetroProf_publish(stdout,1,2);
    MetroProf_startStep(5,2,1,0,true); assert(MetroProf_isStepSample());
    MetroProf_begin(METRO_PROF_STEP); now=640; MetroProf_end(); MetroProf_finishStep(true);
    MetroProf_publish(stdout,2,1);
    MetroProf_stop();
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="hm-b20-profile-") as temp:
    folder=Path(temp)
    for name, text in stubs.items(): (folder/name).write_text(text)
    (folder/'check.c').write_text(test)
    binary=folder/'check'
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-DMETRO_PROFILE',f'-I{folder}',f'-I{root}',str(folder/'check.c'),str(root/'metro_profile.c'),'-o',str(binary)],check=True)
    result=subprocess.run([str(binary)],capture_output=True,text=True,check=True)
    text=result.stdout
    def row(event, **expected):
        import re
        rows=[dict(re.findall(r'(\w+)=([^\s]+)', line)) for line in text.splitlines() if line.startswith('event='+event+' ')]
        assert any(all(r.get(k)==str(v) for k,v in expected.items()) for r in rows),(event,expected,text)
    row('step_window',ticks=4,sampled=1,total_us=620,restart_us=150,restarts=2,ai_incl_us=60,query_incl_us=30,mask_pair_us=20,mask_cells=3,step_max_us=300)
    row('step_peak',kind='all',tick=3,sampled=0,total_us=300,ai_incl_us=-1,query_incl_us=-1,alive_before=1,alive_after=0)
    row('step_peak',kind='sampled',tick=1,sampled=1,total_us=200,ai_incl_us=60,ai_self_us=30,query_incl_us=30,mask_pair_us=20,restart_us=100)
    row('step_mask_peak',object='enemy',other='wall',cells=3,us=20)
    row('step_vm_peak',object='enemy',code=7,event_type=3,us=70)
    row('step_window',ticks=1,sampled=1,total_us=20,restart_us=0,restarts=0,ai_incl_us=0,query_incl_us=0)
    original=(root/'metro_profile.c').read_text()
    mutants=[
        original.replace('return enabled && step_active && step_sample;', 'return enabled && step_active;'),
        original.replace('stack[depth - 1].subtype = (int32_t)scope->cells;', 'stack[depth - 1].subtype = 0;'),
    ]
    for index, changed in enumerate(mutants):
        assert changed!=original
        (folder/'mutant.c').write_text(changed)
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-DMETRO_PROFILE',f'-I{folder}',f'-I{root}',str(folder/'check.c'),str(folder/'mutant.c'),'-o',str(binary)],check=True)
        result=subprocess.run([str(binary)],capture_output=True,text=True)
        if index==0:
            assert result.returncode!=0, 'Sampling mutation escaped'
        else:
            assert 'cells=3 us=20' not in result.stdout, 'Mask counter mutation escaped'
print('PASS: sampled nested zones, exact-mask cells, VM owner, every-tick peaks, restarts, unknown fields and window reset')
print('PASS: sampling and exact-mask counter mutations are rejected')

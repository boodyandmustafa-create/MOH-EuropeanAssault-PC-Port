from pathlib import Path
import ast
import sys
import subprocess
import tempfile
# Run in an x64 VS developer shell with the Windows SDK installed.
here = Path(__file__).resolve().parent
src = (here.parents[1] / 'src/kernel/nv2a_gpu.c').read_text('utf8')
tmp = tempfile.TemporaryDirectory()
root = Path(tmp.name)
def block(name):
    lines=src.split('static const char '+name+'[] =',1)[1].strip().splitlines()
    text=''
    for line in lines:
        line=line.strip()
        if line.startswith('"'):
            end = line.rindex('"') + 1
            text += ast.literal_eval(line[:end])
            if line[end:].lstrip().startswith(';'):
                break
    return text
fxc=sorted(Path('C:/Program Files (x86)/Windows Kits/10/bin').glob('*/x64/fxc.exe'))[-1]
env = root/'wpn_env.hlsl'
ao = root/'local_contact.hlsl'
ao.write_text(block('k_ao_hlsl'))
for entry in ['pssun','pssky','vs']:
    subprocess.run([str(fxc), '/nologo', '/O3', '/T', 'vs_4_0' if entry=='vs' else 'ps_4_0',
                    '/E', entry, '/Fo', str(root/(entry+'.cso')),str(ao)],check=True)
subprocess.run([str(fxc), '/nologo', '/O3', '/T', 'ps_4_0', '/E', 'psraw',
                '/Fo', str(ao.with_suffix('.cso')), str(ao)], check=True)
env.write_text(block('k_blit_hlsl'))
subprocess.run([str(fxc), '/nologo', '/O3', '/T', 'vs_4_0', '/E', 'vs',
                '/Fo', str(root/'env_vs.cso'), str(env)], cwd=root, check=True)
subprocess.run([str(fxc), '/nologo', '/O3', '/T', 'ps_4_0', '/E', 'psenv',
                '/Fo', str(env.with_suffix('.cso')), str(env)], check=True)
for lean in (False,True):
    file=root/('wpn_lean.hlsl' if lean else 'wpn_full.hlsl')
    file.write_text(block('k_pss_head')+('#define WPN_LEAN 1\n' if lean else '')+block('k_wpn_hlsl')+"""
float4 psmain(VO i): SV_Target {
    float2 uv=i.t0.xy*tscale[0].xy;
    float4 t0=tx0.Sample(sm0,uv);
    return wpn_post(i.d0*t0,i.pos,uv+float2(2,-1),t0.rgb);
}""")
    subprocess.run([str(fxc),'/nologo','/O3','/T','ps_5_0','/E','psmain','/Fo',str(file.with_suffix('.cso')),'/Fc',str(file.with_suffix('.asm')),str(file)],check=True)
    print(file.stem,file.with_suffix('.asm').read_text().strip().splitlines()[-1])
subprocess.run(['cl', '/nologo', '/O2', '/EHsc', str(here / 'warp.cpp'),
                'd3d11.lib', 'd3dcompiler.lib'], cwd=root, check=True)
subprocess.run([str(root / 'warp.exe')], cwd=root, check=True)
subprocess.run(['cl', '/nologo', '/O2', '/std:c11', str(here / 'test.c')], cwd=root, check=True)
scene = here.parents[2]/'mygame/mods/maps/1_2.lights'
args = [str(scene)] if '--original-map' in sys.argv else []
if '--entrance' in sys.argv:
    args = [str(scene),str(scene.with_suffix('.spot'))]
subprocess.run([str(root / 'test.exe')] + args, cwd=root, check=True)
if '--entrance' in sys.argv:
    for level in ['1_1','1_4','1_5','1_8','1_9','1_11','1_15','1_21','1_22','1_24']:
        path = scene.with_name(level+'.lights')
        subprocess.run([str(root/'test.exe'),str(path),str(path.with_suffix('.spot'))],cwd=root,check=True)
tmp.cleanup()

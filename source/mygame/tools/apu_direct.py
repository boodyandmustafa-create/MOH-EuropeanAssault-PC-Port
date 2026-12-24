"""Generated code -> direct APU register calls (xbox_ApuRead32 / Read8 / Write32 in src/apu/apu_mmio_hook.c).
Re-apply to a freshly generated gen/: py -3 tools/apu_direct.py (from mygame). Refuses a file already converted."""
import re
FILES=['src/recomp/gen/recomp_0085.c','src/recomp/gen/recomp_0086.c']
LO,HI=0xFE800000,0xFE830000
def va(t):
    t=t.strip()
    v=int(t.rstrip('uU'),0)&0xFFFFFFFF
    return v if LO<=v<HI else None
W=re.compile(r'^(\s*)MEM32\((0x[0-9A-Fa-f]+u?|-\d+)\) = (.*?);(\s*(?:/\*.*\*/)?\s*)$')
WC=re.compile(r'^(\s*)MEM32\(([a-z0-9 *]+ \+ -\d+)\) = ([^;]*);(\s*)$')
R=re.compile(r'MEM(8|32)\((0x[0-9A-Fa-f]+u?|-\d+)\)')
RC=re.compile(r'MEM32\(([a-z0-9 *]+ \+ (-\d+))\)')
def apu_c(e):            # computed address whose displacement lies in the APU window
    return va(e.rsplit('+',1)[1]) is not None
nr=nw=0
def conv(p):
    global nr,nw
    nr=nw=0; out=[]
    s=open(p,'rb').read().decode('latin1')
    assert 'APU-DIRECT' not in s, p+' is converted already'
    for line in s.split('\n'):
        cr=line.endswith('\r'); l=line[:-1] if cr else line
        code,cm='',''
        m=W.match(l)
        if m and va(m.group(2)) is not None:
            l='%sxbox_ApuWrite32(%s, %s);%s'%(m.group(1),'0x%08Xu'%va(m.group(2)),m.group(3),m.group(4)); nw+=1
        else:
            m=WC.match(l)
            if m and apu_c(m.group(2)):
                l='%sxbox_ApuWrite32(%s, %s);%s'%(m.group(1),m.group(2),m.group(3),m.group(4)); nw+=1
        i=l.find('/*'); code,cm=(l,'') if i<0 else (l[:i],l[i:])
        def rr(m):
            global nr
            if va(m.group(2)) is None: return m.group(0)
            nr+=1; return 'xbox_ApuRead%s(0x%%08Xu)'%m.group(1)%va(m.group(2))
        def rc(m):
            global nr
            if va(m.group(2)) is None: return m.group(0)
            nr+=1; return 'xbox_ApuRead32(%s)'%m.group(1)
        code=RC.sub(rc,R.sub(rr,code))
        l=code+cm
        out.append(l+('\r' if cr else ''))
    s='\n'.join(out)
    a='#include "recomp_funcs.h"'
    assert s.count(a)==1
    nl='\r\n' if '\r\n' in s else '\n'
    s=s.replace(a,a+nl+'/* APU-DIRECT: DirectSound\'s register accesses call the APU model directly instead of faulting into it (apu_mmio_hook.c). */'+nl+'extern uint32_t xbox_ApuRead32(uint32_t va);'+nl+'extern uint8_t xbox_ApuRead8(uint32_t va);'+nl+'extern void xbox_ApuWrite32(uint32_t va, uint32_t v);')
    bad=[l for l in s.split('\n') if re.search(r'xbox_ApuRead32\([^)]*\)\s*=[^=]',l)]
    print(p,'reads',nr,'writes',nw); assert not bad
    open(p,'wb').write(s.encode('latin1'))
for f in FILES: conv(f)

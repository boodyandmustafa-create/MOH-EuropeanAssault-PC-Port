"""Second pass over the generated functions (after regconv): the guest stack pointer and the x87 top-of-stack index live in locals too.

regconv.py had put eax..edi and xmm0-7 in locals and left esp in the thread-local block, because in October a sound interrupt built its
frame at g_esp on the game thread. Interrupts and DPCs now run on a worker stack of their own at safe points, with every register saved
(kernel_hal.c irq_run_line, irq_regs_save), so a g_esp that lags inside a function is seen by nobody: it is written back before every
call (RC_SYNC_OUT) and before every hand-written hook called straight from a function (PUB below).
usage: regconv2.py <gen dir> <out dir>      idempotent: a file already converted is left alone"""
import re,glob,os,sys
PURE=set('''if while for switch return sizeof do else defined MEM8 MEM16 MEM32 SMEM8 SMEM16 SMEM32 SMEM64 MEMF MEMD PUSH32 POP32 RC_CALL RC_ICALL_AT RC_ICALL_AT_CC
RC_ICALL RC_ITAIL RC_SYNC_OUT RC_SYNC_IN RECOMP_BACK_EDGE XBOX_PTR memcpy memset fp_push fp_pop fp_top fp_st fp_st1'''.split())
HOOK=re.compile(r'\b((?:game_|ground_|blood_|rs_|kc_|hk_|xbox_|gib_|st_|coop_)\w*|sub_[0-9A-F]{8}_\w+|recomp_guest_longjmp|recomp_debug_service)\s*\(')
def conv(s,stat):
    out=[]; pos=0
    for m in re.finditer(r'^void (\w+)\(void\)\s*\n\{\n',s,re.M):
        if m.start()<pos: continue
        n=m[1]; a=s.rfind('/* regconv: %s '%n,pos,m.start()); e=s.index('\n}\n',m.start())+3
        if a<0: stat['no block']+=1; continue
        head,body=s[a:m.start()],s[m.start():e]; z=s.find('/**',e); z=len(s) if z<0 else z; tail=s[e:z]
        if '#define RC_SYNC_OUT()' not in head or 'L_esp' in head or 'L_fpt' in head: stat['skipped']+=1; continue
        code=re.sub(r'/\*.*?\*/',lambda q:' '*len(q[0]) if '\n' not in q[0] else q[0],body,flags=re.S)
        plain=re.sub(r'^\s*#.*?(?<!\\)$','',code,flags=re.M|re.S)
        esp=bool(re.search(r'\besp\b|\bg_esp\b',plain)); fp=bool(re.search(r'\bfp_(push|pop|top|st1?)\s*\(|\bg_fp_top\b',re.sub(r'#define fp_\w+.*?(?<!\\)\n','',code,flags=re.S)))
        if not esp and not fp: stat['neither']+=1; continue
        body2=body
        # hand edits that move esp between the write-back and the return
        body2,k=re.subn(r'RC_SYNC_OUT\(\);\s*(esp \+= \w+;)\s*return;',r'\1 RC_SYNC_OUT(); return;',body2); stat['return order']+=k
        out_=''; in_=''; decl=''
        if esp:
            body2,k=re.subn(r'\b_icall_esp = g_esp\b','_icall_esp = L_esp',body2); stat['icall']+=k
            assert not re.search(r'\bg_esp\b',re.sub(r'/\*.*?\*/','',body2,flags=re.S)),(n,'g_esp left')
            out_+=' g_esp = L_esp;'; in_+=' L_esp = g_esp;'; decl+='    uint32_t L_esp = g_esp;\n'
        if fp:
            body2=re.sub(r'\bg_fp_top\b','L_fpt',body2)
            out_+=' g_fp_top = L_fpt;'; in_+=' L_fpt = g_fp_top;'; decl+='    int L_fpt = g_fp_top;\n'; stat['fp']+=1
        pub='('+', '.join(x.strip(' ;') for x in out_.split(';') if x.strip())+', '
        def P(q):
            l=body2.rfind('\n',0,q.start())+1
            ln=body2[l:q.start()]
            if ln.lstrip().startswith(('extern','#','/*','*')) or re.search(r'\bextern\b[^;{}]*$',ln) or re.search(r'/\*[^*]*$',ln): return q[0]      # a prototype or a comment
            stat['hooks']+=1; return pub+q[1]+')('
        b0='    RC_REGS_PROLOGUE\n'; assert body2.count(b0)==1,(n,'prologue')
        q=re.search(r'^    (?:uint32_t L_|RecompXmm L_|uint32_t ebp = 0;)',body2,re.M)      # after a sub_X_enter() hook, where the other registers are read
        i=q.start() if q and q.start()<body2.index('\nloc_') else body2.index(b0)+len(b0)
        pre,body2=body2[:i],body2[i:]                    # in front of it the globals are still the only copy
        body2=pre+decl+HOOK.sub(P,body2)
        head2=head.replace('#define RC_SYNC_OUT() do {','#define RC_SYNC_OUT() do {'+out_,1); assert head2.count('#define RC_SYNC_IN() do {')==1,n
        head2=head2.replace('#define RC_SYNC_IN() do {','#define RC_SYNC_IN() do {'+in_,1)
        tail2=tail
        if esp:
            k=head2.index('#define RC_SYNC_OUT()'); head2=head2[:k]+'#undef esp\n#define esp L_esp\n'+head2[k:]
            assert tail.count('#undef RC_SYNC_IN\n')==1,(n,'tail'); tail2=tail.replace('#undef RC_SYNC_IN\n','#undef RC_SYNC_IN\n#undef esp\n#define esp g_esp\n',1); stat['esp']+=1
        out.append(s[pos:a]); out.append(head2+body2+tail2); pos=z
    out.append(s[pos:]); return ''.join(out)
if __name__=='__main__':
    import collections
    g,o=sys.argv[1:3]; stat=collections.Counter(); os.makedirs(o,exist_ok=True)
    for f in sorted(glob.glob(os.path.join(g,'recomp_[0-9][0-9][0-9][0-9].c'))):
        b=open(f,'rb').read(); crlf=b.count(b'\r\n')>b.count(b'\n')//2; s=b.decode('utf-8').replace('\r\n','\n')
        t=conv(s,stat)
        if t!=s or os.path.abspath(g)!=os.path.abspath(o): open(os.path.join(o,os.path.basename(f)),'wb').write((t.replace('\n','\r\n') if crlf else t).encode('utf-8'))
    print(dict(stat))

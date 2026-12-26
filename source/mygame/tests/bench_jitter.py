"""Loopback-only jitter benchmark. Exercise the production stream and relay."""
import heapq,os,select,socket,subprocess,tempfile,time
from pathlib import Path
root=Path(__file__).resolve().parents[1]
src=root/'src'
enet=root/'vendor/enet'
with tempfile.TemporaryDirectory() as tmp:
    tmp=Path(tmp)
    # Only the fourth client uses the network emulator. Separate test ports
    # keep the production dedicated server and its config untouched.
    server=tmp/'relay.exe'
    peer=tmp/'player.exe'
    common=['gcc','-O2','-std=c11','-DLAN_TEST_LOOPBACK','-DLAN_BENCH_JITTER','-DLAN_PORT=38960','-I',src,'-I',enet/'include','-I',root.parent/'xboxrecomp-0.16.0/src']
    libs=[src/'lan_enet.c',*sorted(enet.glob('*.c')),'-lwinmm','-lws2_32','-lbcrypt']
    subprocess.run([*common,src/'lan_server.c',*libs,'-o',server],check=True)
    subprocess.run([*common,src/'netplay.c',root/'tests/netplay_test.c',*libs,'-o',peer],check=True)
    addr=('127.0.0.1',38963)
    sock=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
    sock.bind(('127.0.0.1',38971))
    (tmp/"lan_server.ini").write_text("[Server]\nPlayers=4\n")
    relay=subprocess.Popen([server],cwd=tmp,stdin=subprocess.PIPE,stdout=subprocess.DEVNULL)
    procs=[]
    logs=[]
    try:
        time.sleep(.4)
        for i in range(4):
            env=dict(os.environ,TEST_PARTY='1',TEST_STREAM='1',MOHEA_NET='server:127.0.0.1',MOHEA_NAME='Jitter'+str(i))
            for k in ('MOHEA_LOCKSTEP','MOHEA_TCP_ONLY','TEST_STREAM_DROP','DELAYED','MOHEA_PASSWORD'):
                env.pop(k,None)
            # Match the menu-launched host, which uses TCP to localhost.
            if i==0:env['MOHEA_TCP_ONLY']='1'
            if i==3:env['DELAYED']='1'
            logs.append(open(tmp/f'{i}.log','wb'))
            procs.append(subprocess.Popen([peer],env=env,cwd=tmp,stdout=logs[-1],stderr=logs[-1]))
            time.sleep(.05)
        start=time.monotonic()
        queued=[]
        client=None
        counts=[0,0]
        volume=[0,0]
        losses=[0,0]
        while time.monotonic()-start<38 and any(p.poll() is None for p in procs):
            now=time.monotonic()
            while queued and queued[0][0]<=now:
                _,b,dest=heapq.heappop(queued)
                sock.sendto(b,dest)
            if not select.select([sock],[],[],.002)[0]:continue
            try:b,a=sock.recvfrom(65535)
            except ConnectionResetError:continue
            down=a==addr
            if not down:client=a
            t=now-start
            delay=.085
            if t>=8:delay+=[-.015,.055,.005,.015,-.01,.035][int(t*5)%6]
            volume[down]+=len(b)
            if len(b)>150:
                counts[down]+=1
                if t>=15 and counts[down]%43==10+17*down:
                    losses[down]+=1
                    continue
            heapq.heappush(queued,(now+delay,b,client if down else addr))
    finally:
        for p in procs+[relay]:
            if p.poll() is None:p.terminate()
            p.wait()
        for log in logs:log.close()
        sock.close()
    def stats(xs):
        xs=sorted(xs)
        return (xs[len(xs)//2],xs[int(.95*len(xs))],max(xs))
    print("Bytes up/down",volume,"drops",losses)
    print("Exit codes", [p.returncode for p in procs])
    for i,proc in enumerate(procs):
        if proc.returncode:
            print(i,(tmp/f'{i}.log').read_text(errors='replace').splitlines()[-8:])
    assert all(p.returncode==0 for p in procs), "Client failed or timed out"
    assert min(losses)>0, "The emulator did not drop traffic"
    for i in [0,1,3]:
        lines=(tmp/f'{i}.log').read_text(errors='replace').splitlines()
        rows=[list(map(int,l.split()[1:])) for l in lines if l.startswith('BENCH ')]
        if not rows or procs[i].returncode: print(lines[-6:],flush=True)
        assert len(rows)>150 and rows[-1][0]-rows[0][0]>=21500
        assert all(a[4]>0 for a in rows)
        if i==0:
            assert all(a[2]==0 and a[3]==0 for a in rows)
            assert max(a[1] for a in rows)>30  # actual wait differs from RTT
        if i==3: assert stats([a[2] for a in rows])[0]>=150
        for lo,hi in [(1000,6500),(8000,13500),(15000,21500)]:
            r=[a for a in rows if lo<=a[0]-rows[0][0]<hi]
            print(i,lo,'steps',sum(a[4] for a in r),'gaps',stats([b[0]-a[0] for a,b in zip(r,r[1:])]),'reply',stats([a[1] for a in r]),'rtt',stats([a[2] for a in r]),'display',stats([a[3] for a in r]),flush=True)

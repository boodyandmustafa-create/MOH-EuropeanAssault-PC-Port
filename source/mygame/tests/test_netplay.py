from pathlib import Path
import socket, os, subprocess, tempfile, time
root = Path(__file__).resolve().parents[1]
vendor=root/"vendor/enet"
transport=["-I",vendor/"include",root/"src/lan_enet.c",*sorted(vendor.glob("*.c")),"-lwinmm"]
def wait_lobby():
    # A departing client can leave a seat reserved for reconnection.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.settimeout(.2)
        end=time.monotonic()+12
        while time.monotonic()<end:
            probe.sendto(b"MOHEA19?test", ("127.0.0.1",37963))
            try:
                reply=probe.recv(64)
                if len(reply)==36 and reply[:12]==b"MOHEA19!test" and not reply[32]:
                    return
            except (socket.timeout, ConnectionResetError):
                pass
            time.sleep(.05)
        raise RuntimeError("Dedicated lobby did not reopen")

with tempfile.TemporaryDirectory() as tmp:
    motion=Path(tmp)/"motion.exe"
    subprocess.run(["gcc","-std=c11","-I",root/"src",root/"tests/motion_test.c","-o",motion],check=True)
    subprocess.run([motion],check=True)
    exe = Path(tmp) / "peer.exe"
    subprocess.run(["gcc", "-std=c11", "-DLAN_TEST_LOOPBACK", "-I",root/"src","-I", root.parent/"xboxrecomp-0.16.0/src",
                    root/"src/netplay.c", root/"tests/netplay_test.c", *transport,"-lws2_32","-lbcrypt", "-o", exe], check=True)
    def launch(mode, test):
        env=dict(os.environ, MOHEA_NET=mode, MOHEA_WINDOWED="0")
        for flag in ("TEST_DESYNC", "TEST_ASYNC", "TEST_LOBBY"):
            env.pop(flag, None)
        if test:
            env[test]="1"
        return subprocess.Popen([exe], env=env)
    for test, expected in [(None,0), ("TEST_DESYNC",2), ("TEST_ASYNC",0), ("TEST_LOBBY",0)]:
        host = launch("host",test)
        try:
            time.sleep(.5)
            client = launch("127.0.0.1",test)
            try:
                codes = client.wait(15), host.wait(15)
                if codes != (expected, expected):
                    raise RuntimeError(f"Unexpected peer exit codes {codes}")
            finally:
                client.kill()
                client.wait()
        finally:
            host.kill()
            host.wait()

    browser = Path(tmp) / "browser.exe"
    subprocess.run(["gcc", "-std=c11", "-DLAN_TEST_LOOPBACK","-I",root/"src", root/"src/net_menu.c", root/"tests/discovery_test.c",
                    *transport,"-lws2_32","-lbcrypt", "-o", browser], check=True)
    os.environ.update(MOHEA_PASSWORD="LAN test", MOHEA_SERVER_NAME="TestPlayer")
    subprocess.run([browser,"fragments"],cwd=tmp,timeout=5,check=True)
    subprocess.run([browser,"refused"],cwd=tmp,timeout=27,check=True)
    server = Path(tmp) / "lan_server.exe"
    subprocess.run(["gcc","-std=c11","-DLAN_TEST_LOOPBACK",root/"src/lan_server.c",
                    *transport,"-lws2_32","-lbcrypt","-o",server],check=True)
    # Hold a two-player seat open beyond the ordinary in-flight window.
    cfg=Path(tmp)/"rejoin.ini"
    cfg.write_text("[Server]\nName=TestPlayer\nPlayers=2\nPassword=LAN test\n")
    relay=subprocess.Popen([server,cfg],stdin=subprocess.PIPE)
    peers=[]
    try:
        time.sleep(.4)
        for i in range(2):
            env=dict(os.environ,TEST_PARTY="1",TEST_MENU_REJOIN="1",MOHEA_NET="server:127.0.0.1")
            env.pop("MOHEA_LOCKSTEP",None)
            peers.append(subprocess.Popen([exe],env=env))
            time.sleep(.12)
        codes=[p.wait(15) for p in peers]
        if any(codes): raise RuntimeError(f"Menu reconnect failed {codes}")
    finally:
        for p in peers+[relay]:
            p.kill()
            p.wait()
    for size in ("2","3","4"):
        peers=[subprocess.Popen([browser,"host",size],cwd=tmp)]
        try:
            time.sleep(.4)
            for _ in range(int(size)-1):
                peers.append(subprocess.Popen([browser,"join",size],cwd=tmp))
            codes=[p.wait(12) for p in peers]
            if any(codes):
                raise RuntimeError(f"LAN lobby {size} failed {codes}")
        finally:
            for p in peers:
                p.kill()
                p.wait()
        time.sleep(2)
    # Simulate an upgraded install carrying the old standalone two-seat default.
    (Path(tmp)/"lan_server.ini").write_text("[Server]\nName=TestPlayer\nPlayers=2\nPassword=LAN test\n")
    (Path(tmp)/"online.ini").write_text("[Dedicated]\nDirectory=localhost\n")
    for size in ("2","3","4"):
        peers=[subprocess.Popen([browser,"dedicated-host",size],cwd=tmp)]
        try:
            for _ in range(int(size)-1):
                time.sleep(.75)
                peers.append(subprocess.Popen([browser,"server",size],cwd=tmp))
            codes=[p.wait(12) for p in peers]
            if any(codes):
                raise RuntimeError(f"Dedicated menu lobby {size} failed {codes}")
        finally:
            for p in peers:
                p.kill()
                p.wait()
        time.sleep(2)
    config=Path(tmp)/"server.ini"
    config.write_text("[Server]\nName=TestPlayer\nPlayers=4\nPassword=LAN test\n")
    proc=subprocess.Popen([server,config],stdin=subprocess.PIPE)
    clients=[]
    try:
        time.sleep(.4)
        env=dict(os.environ,MOHEA_LOCKSTEP="1",TEST_PARTY="1",MOHEA_NET="server:127.0.0.1")
        denied=subprocess.run([exe],env=dict(env,MOHEA_PASSWORD="incorrect"),timeout=8)
        if denied.returncode!=2:
            raise RuntimeError("Incorrect password was not rejected")
        for i in range(4):
            clients.append(subprocess.Popen([exe],env=dict(env,TEST_RECONNECT="1",MOHEA_NAME=f"Seat {i}")))
        codes=[client.wait(15) for client in clients]
        if any(codes):
            raise RuntimeError(f"Four-player session failed {codes}")
        wait_lobby()
        for i in range(4):
            entry=dict(env,TEST_ENTRY="1")
            if i%2:
                entry["MOHEA_TCP_ONLY"]="1"
            clients.append(subprocess.Popen([exe],env=entry))
        codes=[client.wait(15) for client in clients[-4:]]
        if any(codes):
            raise RuntimeError(f"Delayed menu entry failed {codes}")
        wait_lobby()
        # Stream with a 600 ms peer stall, then interrupt an in-flight stream.
        for drop in (False,True):
            for i in range(4):
                streaming=dict(env,TEST_STREAM="1")
                streaming.pop("MOHEA_LOCKSTEP",None)
                if i%2:
                    streaming["MOHEA_TCP_ONLY"]="1"
                if drop:
                    streaming["TEST_STREAM_DROP"]="1"
                clients.append(subprocess.Popen([exe],env=streaming))
            codes=[client.wait(15) for client in clients[-4:]]
            if any(codes):
                raise RuntimeError(f"Streaming match failed {codes}")
            wait_lobby()
        # Disconnect the leader during gameplay. All remaining seats
        # must observe the next player's authoritative snapshot.
        for i in range(4):
            mixed=dict(env,TEST_MIGRATE="1")
            if i==2:
                mixed["MOHEA_TCP_ONLY"]="1"
            clients.append(subprocess.Popen([exe],env=mixed))
        codes=[client.wait(15) for client in clients[-4:]]
        if any(codes):
            raise RuntimeError(f"Leader handoff failed {codes}")
        subprocess.run(["gcc","-std=c11","-DLAN_TEST_LOOPBACK","-I",root/"src",
                        root/"src/net_menu.c",root/"tests/discovery_test.c",
                        *transport,"-lws2_32","-lbcrypt","-o",browser],check=True)
        (Path(tmp)/"online.ini").write_text("[Dedicated]\nDirectory=localhost\n")
        wait_lobby()
        subprocess.run([browser,"manual"],cwd=tmp,timeout=10,check=True)
        for _ in range(2):  # a partial edit must not replace the saved IPv4
            subprocess.run([browser,"restore"],cwd=tmp,timeout=5,check=True)
        (Path(tmp)/"online.ini").write_text("[Dedicated]\nDirectory=localhost\n")
        for i in range(4):
            clients.append(subprocess.Popen([browser,"server"],cwd=tmp))
        codes=[client.wait(15) for client in clients[-4:]]
        if any(codes):
            raise RuntimeError(f"Server discovery failed {codes}")
        proc.communicate(b"stop\n",timeout=5)
        worker_cfg=Path(tmp)/"worker.ini"
        worker_cfg.write_bytes(config.read_bytes()+b"Simulation=1\n")
        proc=subprocess.Popen([server,worker_cfg],stdin=subprocess.PIPE)
        time.sleep(.4)
        for i in range(5):
            role="simulation" if not i else "server:127.0.0.1"
            clients.append(subprocess.Popen([exe],env=dict(env,TEST_WORKER="1",MOHEA_NET=role,
                                                        MOHEA_PASSWORD="LAN test")))
        codes=[client.wait(15) for client in clients[-5:]]
        if any(codes):
            raise RuntimeError(f"Simulation authority failed {codes}")
        wait_lobby()
        # The worker has no player seat. Losing seat zero must not stop it.
        for i in range(5):
            role="simulation" if not i else "server:127.0.0.1"
            clients.append(subprocess.Popen([exe],env=dict(env,TEST_WORKER="1",TEST_MIGRATE="1",
                                                        MOHEA_NET=role,MOHEA_PASSWORD="LAN test")))
        codes=[client.wait(15) for client in clients[-5:]]
        if any(codes):
            raise RuntimeError(f"Worker lost after host disconnect {codes}")
        proc.communicate(b"stop\n",timeout=5)
        (Path(tmp)/"lan_server.ini").write_bytes(config.read_bytes())
        subprocess.run([browser,"launch"],cwd=tmp,timeout=12,check=True)
        # Windows locks the executable until the one-session server exits.
        for _ in range(50):
            try:
                server.unlink()
                break
            except PermissionError:
                time.sleep(.05)
        else:
            raise RuntimeError("Menu server did not exit after Back")
    finally:
        for child in clients+[proc]:
            if child.poll() is None: child.kill()
            child.wait()

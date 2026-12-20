from pathlib import Path
import os, subprocess, tempfile, time
root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "peer.exe"
    subprocess.run(["gcc", "-std=c11", "-I", root.parent/"xboxrecomp-0.16.0/src",
                    root/"src/netplay.c", root/"tests/netplay_test.c", "-lws2_32", "-o", exe], check=True)
    def launch(mode):
        return subprocess.Popen([exe], env=dict(os.environ, MOHEA_NET=mode, MOHEA_WINDOWED="0"))
    for expected in (0, 2):
        if expected:
            os.environ["TEST_DESYNC"] = "1"
        else:
            os.environ.pop("TEST_DESYNC", None)
        host = launch("host")
        try:
            time.sleep(.5)
            client = launch("127.0.0.1")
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

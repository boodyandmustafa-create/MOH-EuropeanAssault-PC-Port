"""Windows smoke test for a trusted player ZIP before publication."""
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import zipfile


def check(archive):
    with tempfile.TemporaryDirectory() as folder:
        exe = Path(folder) / "lan_server.exe"
        with zipfile.ZipFile(archive) as package:
            member, = [n for n in package.namelist() if n.endswith("/lan_server.exe")]
            exe.write_bytes(package.read(member))
            exe.with_suffix(".ini").write_bytes(package.read(member[:-3] + "ini"))
        server = subprocess.Popen([exe, "lan_server.ini"], cwd=folder, stdin=subprocess.PIPE,
                                  creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            expected = {("TCP", "0.0.0.0:27962"), ("UDP", "0.0.0.0:27963")}
            deadline = time.monotonic() + 5
            while True:
                if server.poll() is not None:
                    raise RuntimeError("Server exited before listening")
                rows = subprocess.check_output(["netstat", "-ano"]).decode(errors="replace")
                ports = {(cols[0], cols[1]) for line in rows.splitlines()
                         if len(cols := line.split()) >= 4 and cols[-1] == str(server.pid)}
                if ports >= expected:
                    break
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"Missing {expected - ports}, found {ports}")
                time.sleep(.15)
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
                probe.settimeout(2)
                probe.connect(("127.0.0.1", 27963))
                probe.send(b"MOHEA19?test")
                reply = probe.recv(64)
                if len(reply) != 36 or reply[:12] != b"MOHEA19!test":
                    raise RuntimeError("Incorrect discovery response")
            with socket.create_connection(("127.0.0.1", 27962), timeout=2):
                print("Packaged server passed IPv4 binding, UDP discovery and TCP connect")
        finally:
            try:
                server.communicate(b"stop\n", timeout=3)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()


if __name__ == "__main__":
    check(sys.argv[1])

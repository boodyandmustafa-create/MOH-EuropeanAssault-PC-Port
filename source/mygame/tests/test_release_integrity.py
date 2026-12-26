"""Exercise a clean, extracted online release in an isolated temporary copy."""
from pathlib import Path
import shutil, subprocess, sys, tempfile

def check(src):
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)/"runtime"
        shutil.copytree(src,root)
        def verify(code):
            r=subprocess.run([root/"Launcher.exe","--verify-install"],cwd=root,timeout=30)
            if r.returncode != code:
                raise RuntimeError(f"Expected {code}, got {r.returncode}")
        verify(0)
        for name in ("launcher/setup/_internal/python312.dll","launcher/setup/OnlineSetup.exe",
                     "lan_server.exe","MOHEuropeanAssault.exe","launcher/Updater.exe"):
            f=root/name
            if name.endswith("Updater.exe") and not f.exists():
                continue
            size=f.stat().st_size
            with f.open("ab") as stream:
                stream.write(b"integrity test")
            verify(2)
            with f.open("r+b") as stream:
                stream.truncate(size)
            print("Rejected modified",name)
        verify(0)

if __name__=="__main__":
    check(Path(sys.argv[1]))

"""Windows/Proton update worker. Run from a disposable copy of Updater.exe."""
from pathlib import Path, PurePosixPath
import ctypes
import hashlib
import json
import os
import re
import shutil
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile

REPO = "Nobbie248/MOH-EuropeanAssault-PC-Port-Online"
PREFIX = REPO.split("/")[1] + "-"
LIMIT = 512 * 1024 * 1024
CORE = {"Launcher.exe", "MOHEuropeanAssault.exe", "lan_server.exe",
        "launcher/version.txt", "launcher/options.txt", "launcher/setup/OnlineSetup.exe"}
PROGRAM = CORE | {"launcher/Updater.exe", "Join-Server.cmd", "Start-Server.cmd",
                  "NETPLAY.md", "README.md", "KNOWN_ISSUES.txt", "LICENSE.txt",
                  "SOURCE.txt", "NOTICE.txt"}


def fetch(url):
    import certifi
    req = urllib.request.Request(url, headers={"User-Agent": "MOHEA-Online-Updater"})
    response = urllib.request.urlopen(req, context=ssl.create_default_context(cafile=certifi.where()), timeout=35)
    if not response.url.startswith("https://"):
        response.close()
        raise ValueError("Insecure redirect")
    return response


def download(tag, path, progress):
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?", tag):
        raise ValueError("Invalid release tag")
    with fetch(f"https://api.github.com/repos/{REPO}/releases/tags/{tag}") as response:
        release = json.loads(response.read(2_000_000))
    if release["tag_name"] != tag or release["draft"]:
        raise ValueError("Invalid release")
    name = PREFIX + tag[1:] + ".zip"
    asset, = [a for a in release["assets"] if a["name"] == name and a["state"] == "uploaded"]
    size = asset["size"]
    if not 0 < size <= LIMIT or not re.fullmatch("sha256:[0-9a-f]{64}", asset.get("digest") or ""):
        raise ValueError("Missing GitHub checksum or invalid size")
    digest = hashlib.sha256()
    with fetch(f"https://github.com/{REPO}/releases/download/{tag}/{name}") as response, path.open("xb") as out:
        while chunk := response.read(256 * 1024):
            out.write(chunk)
            if out.tell() > size:
                raise ValueError("Oversized download")
            digest.update(chunk)
            progress(out.tell() * 100 // size)
        if out.tell() != size or "sha256:" + digest.hexdigest() != asset["digest"]:
            raise ValueError("Incomplete download or checksum mismatch")


def stage(archive, folder, version):
    names = set()
    seen = set()
    with zipfile.ZipFile(archive) as package:
        if sum(i.file_size for i in package.infolist()) > LIMIT:
            raise ValueError("Oversized package")
        for entry in package.infolist():
            if entry.is_dir():
                continue
            root, _, name = entry.filename.partition("/")
            parts = name.split("/")
            if (root != PREFIX + version or any(not part or part.endswith((" ", ".")) or
                    ":" in part or "\\" in part or PurePosixPath(part).is_absolute() for part in parts)
                    or name.casefold() in seen):
                raise ValueError("Unsafe or duplicate package path")
            seen.add(name.casefold())
            if name not in PROGRAM and not name.startswith(("launcher/setup/_internal/", "launcher/lang/", "LICENSES/", "source/")):
                continue
            dest = folder / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            with package.open(entry) as source, dest.open("xb") as out:
                shutil.copyfileobj(source, out)
            names.add(name)
    if not CORE <= names or (folder / "launcher/version.txt").read_text().strip() != version:
        raise ValueError("Release is incomplete or has the wrong version")
    return names


def install(root, work, names):
    # Keep backups on the same volume. Commit the version last.
    changed = []
    try:
        for name in sorted(names, key=lambda n: (n == "launcher/version.txt", n)):
            target = root / name
            if target.resolve() != target or (target.exists() and not target.is_file()):
                raise ValueError(f"Unexpected installation path {name}")
            target.parent.mkdir(parents=True, exist_ok=True)
            backup = None
            if target.exists():
                backup = work / "backup" / name
                backup.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(target, backup)
            os.replace(work / "new" / name, target)
            changed.append((target, backup))
    except Exception:
        errors = []
        for target, backup in reversed(changed):
            try:
                if backup:
                    os.replace(backup, target)
                else:
                    target.unlink()
            except OSError:
                errors.append(str(target))
        if errors:
            raise RuntimeError(f"Restore files manually from {work / 'backup'}: {errors}")
        raise


def update(root, tag, pid):
    status = root / "launcher" / f"update-{pid}.txt"
    work = Path(tempfile.mkdtemp(prefix=".online-update-", dir=root))
    keep = False
    try:
        archive = work / "release.zip"
        download(tag, archive, lambda value: status.write_text(str(value)))
        names = stage(archive, work / "new", tag[1:])
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenProcess.restype = ctypes.c_void_p
        process = kernel.OpenProcess(0x100000, False, pid)
        if not process:
            raise OSError("Launcher closed before handoff")
        try:
            status.write_text("ready")
            if kernel.WaitForSingleObject(ctypes.c_void_p(process), 30000) != 0:
                raise TimeoutError("Launcher did not close")
        finally:
            kernel.CloseHandle(ctypes.c_void_p(process))
        try:
            install(root, work, names)
        except RuntimeError:
            keep = True
            raise
        finally:
            if not keep:
                subprocess.Popen([root / "Launcher.exe", "--cleanup-update", str(pid)], cwd=root)
    finally:
        status.unlink(missing_ok=True)
        if not keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    try:
        update(Path.cwd().resolve(), sys.argv[1], int(sys.argv[2]))
    except Exception as error:
        ctypes.windll.user32.MessageBoxW(None, str(error) + "\nClose any running game or server before retrying.",
                                         "Online update failed", 0x10)
        sys.exit(1)

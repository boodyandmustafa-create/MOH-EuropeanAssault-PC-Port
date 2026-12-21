"""Offline regression checks for the launcher and its Windows update worker."""
from pathlib import Path
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import online_update as updater


class UpdateTests(unittest.TestCase):
    def test_version(self):
        cpp = (ROOT / "launcher/launcher.cpp").read_text()
        code = """
#include <string>
#include <vector>
#include <cassert>
#include <cstdlib>
using ws = std::wstring;
using std::min;
#ifndef _WIN32
static int _wtoi(const wchar_t *s) { return std::wcstol(s,nullptr,10); }
#endif
"""
        for decl in ["static std::vector<ws> SplitBy", "static bool VerNewer"]:
            start = cpp.index(decl)
            code += cpp[start:cpp.index("\n}", start)+2] + "\n"
        code += """
int main() {
    assert(VerNewer(L"v0.9.3-alpha.10",L"0.9.3-alpha.9"));
    assert(!VerNewer(L"v0.9.3-alpha.9",L"0.9.3-alpha.10"));
    assert(!VerNewer(L"v0.9.3-alpha.10",L"0.9.3-alpha.10"));
    assert(VerNewer(L"v0.9.3",L"0.9.3-alpha.10"));
    assert(!VerNewer(L"v0.9.3-alpha.10",L"0.9.3"));
    assert(VerNewer(L"v0.10.0-alpha.1",L"0.9.9"));
}
"""
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "test.exe"
            subprocess.run(["g++", "-std=c++17", "-x", "c++", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_bad_hash(self):
        tag = "v0.9.3-alpha.10"
        data = {"tag_name":tag, "draft":False, "assets":[dict(
            name=updater.PREFIX+tag[1:]+".zip", state="uploaded", size=3, digest="sha256:"+"0"*64)]}
        with tempfile.TemporaryDirectory() as d, patch.object(updater, "fetch",
                side_effect=[io.BytesIO(json.dumps(data).encode()), io.BytesIO(b"bad")]):
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                updater.download(tag, Path(d)/"test.zip", lambda _:None)

    def test_install_and_rollback(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            work = root / "work"
            work.mkdir()
            archive = work / "release.zip"
            version = "0.9.3-alpha.10"
            prefix = updater.PREFIX + version + "/"
            protected = ["game/DEFAULT.XBE","xboxdata/UDATA/save","mods/ai/tuning.txt",
                         "recomp_settings.ini","lan_server.ini","online.ini","draw_saved.txt"]
            with zipfile.ZipFile(archive,"w") as z:
                for name in list(updater.CORE) + protected:
                    z.writestr(prefix+name, version if name=="launcher/version.txt" else "new")
                    f = root / name
                    f.parent.mkdir(parents=True, exist_ok=True)
                    f.write_text("old")
            names = updater.stage(archive, work/"new", version)
            replace = os.replace
            def locked(src,dst):
                if Path(dst).name=="version.txt":
                    raise PermissionError("locked")
                replace(src,dst)
            with patch.object(os,"replace",locked), self.assertRaises(PermissionError):
                updater.install(root, work, names)
            for name in list(updater.CORE) + protected:
                self.assertEqual((root/name).read_text(),"old")
            work = root / "retry"
            updater.install(root,work,updater.stage(archive,work/"new",version))
            self.assertEqual((root/"Launcher.exe").read_text(),"new")
            self.assertEqual((root/"launcher/version.txt").read_text(),version)
            for name in protected:
                self.assertEqual((root/name).read_text(),"old")
            with zipfile.ZipFile(archive,"a") as z:
                z.writestr(prefix+"launcher/lang/../../../other","bad")
            with self.assertRaises(ValueError):
                updater.stage(archive,work/"new",version)


if __name__ == "__main__":
    unittest.main()

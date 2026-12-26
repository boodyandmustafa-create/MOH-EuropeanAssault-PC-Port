"""Build and verify the online runtime package from this checkout (Windows x64)."""
from pathlib import Path
from importlib.metadata import distribution
import argparse, hashlib, os, re, shutil, subprocess, sys, tempfile, zipfile
import json

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
SDK = ROOT.parent / "xboxrecomp-0.16.0"
FORK = (TOOLS / "online_update.py").exists()
SUMS = "SHA256SUMS.txt"
GAME = "MOHEuropeanAssault.exe"
PREFIX = "MOH-EuropeanAssault-PC-Port-Online-"
GEN = ["-G", "Visual Studio 17 2022", "-A", "x64"]
FLAGS = ["-DRECOMP_REGS_CACHE=OFF", "-DRECOMP_DEV_BUILD=OFF",
         "-DRECOMP_CALL_PROFILE=OFF", "-DRECOMP_DIAG=OFF",
         "-DCMAKE_C_FLAGS=/MP6", "-DCMAKE_C_FLAGS_RELEASE=/Od /Ob0 /DNDEBUG"]
XEMU = ("apu/apu.h apu/apu_core.c apu/apu_dsp.c apu/apu_vp.c apu/apu_regs.h "
        "apu/apu_state.h apu/apu_debug.h apu/fpconv.h nv2a/nv2a_regs.h "
        "nv2a/nv2a_core.c nv2a/nv2a_state.h").split()

def run(*args, **kw):
    subprocess.run(args, check=True, **kw)

def sha(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def helper(stage, work, name, script, single=False):
    run(sys.executable, "-I", "-m", "PyInstaller", "--clean", "--noconfirm",
        "--noupx", "--onefile" if single else "--onedir", "--noconsole",
        "--name", name, "--distpath", work/"dist", "--workpath", work/"obj",
        "--specpath", work, "--paths", TOOLS, TOOLS/script, cwd=work,
        env=dict(os.environ, PYTHONHASHSEED="0", SOURCE_DATE_EPOCH="1704067200"))
    if single:
        shutil.copyfile(work/"dist"/(name+".exe"), stage/"launcher"/(name+".exe"))
    else:
        shutil.copytree(work/"dist"/name, stage/"launcher/setup")

def publishers(paths):
    # No command text comes from the filesystem.
    script = r"""
    $ErrorActionPreference='Stop'
    foreach($file in ($env:MOH_SIGN_FILES | ConvertFrom-Json)){
        $s=Get-AuthenticodeSignature -LiteralPath $file
        $expected=if([IO.Path]::GetFileName($file) -match '^(python.*\.exe|python312\.dll|lib(crypto|ssl)-3\.dll|.*\.pyd)$'){
            '^CN=Python Software Foundation,'
        } elseif([IO.Path]::GetFileName($file) -eq 'MSBuild.exe'){
            '^CN=\.NET, O=Microsoft Corporation,'
        } else {'^CN=Microsoft (Corporation|3rd Party Application Component|Windows Software Compatibility Publisher|Windows),'}
        if($s.Status -ne 'Valid' -or $s.SignerCertificate.Subject -notmatch $expected){
            throw "Untrusted publisher or invalid signature on $file"
        }
    }
    """
    shell = Path(os.environ["SystemRoot"])/"System32/WindowsPowerShell/v1.0/powershell.exe"
    run(shell, "-NoProfile", "-NonInteractive", "-Command", script,
        env=dict(os.environ, PSModulePath=str(shell.parent/"Modules"), MOH_SIGN_FILES=json.dumps(list(map(str,paths)))))

def files(stage):
    return {f.relative_to(stage).as_posix(): f for f in stage.rglob("*") if f.is_file()}

def verify(archive, prefix, expected):
    with zipfile.ZipFile(archive) as z:
        names = [prefix+"/"+name for name in [*expected, SUMS]]
        if sorted(names) != sorted(z.namelist()):
            raise ValueError("Unexpected, duplicate or missing ZIP member")
        if z.read(prefix+"/"+SUMS) != manifest(expected):
            raise ValueError("Wrong embedded manifest")
        for name, digest in expected.items():
            with z.open(prefix+"/"+name) as f:
                if hashlib.file_digest(f, "sha256").hexdigest() != digest:
                    raise ValueError("Digest mismatch: "+name)

def manifest(hashes):
    return "".join(f"{h}  {n}\n" for n,h in sorted(hashes.items())).encode()

def package(stage, build, work, out, version):
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?", version):
        raise ValueError("Invalid version")
    prefix = PREFIX+version
    # Only accept the exact output set of the locked Python 3.12 setup build.
    runtime = {"launcher/setup/_internal/"+n for n in
               (TOOLS/"setup-runtime.txt").read_text().splitlines()}
    allowed = runtime | {"launcher/setup/OnlineSetup.exe"}
    if FORK:
        allowed.add("launcher/Updater.exe")
    if set(files(stage)) != allowed:
        raise ValueError(f"Unexpected setup output: {set(files(stage)) ^ allowed}")
    publishers([p for p in files(stage).values() if p.suffix.lower() in (".dll",".pyd")])
    docs=ROOT/"package_docs"
    sources = {
        GAME:build/"Release/your_game_recomp.exe",
        "lan_server.exe":build/"Release/lan_server.exe",
        "Start-Server.cmd":ROOT/"Start-Server.cmd",
        "Join-Server.cmd":ROOT/"Join-Server.cmd",
        "NETPLAY.md":ROOT/"NETPLAY.md",
        "game/README.txt":docs/"game_README.txt",
        "LICENSES/ENet.txt":ROOT/"vendor/enet/LICENSE",
        "LICENSES/LGPL-2.1.txt":SDK/"LICENSES/LGPL-2.1.txt",
        "LICENSES/xboxrecomp-MIT.txt":SDK/"LICENSE",
        "LICENSES/Python.txt":Path(sys.base_prefix)/"LICENSE.txt",
        "LICENSES/PyInstaller.txt":next(p.locate() for p in distribution("pyinstaller").files
                                       if str(p).endswith("/licenses/COPYING.txt")),
    }
    for n in ("README.md","NOTICE.txt","SOURCE.txt","KNOWN_ISSUES.txt","LICENSE.txt"):
        sources[n]=docs/n
    for n in ("launcher/options.txt","launcher/lang/en.txt","launcher/lang/ar.txt"):
        sources[n]=ROOT/n
    for n in XEMU:
        sources["source/xemu-derived/src/"+n]=SDK/"src"/n
    for n,p in sources.items():
        target=stage/n
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p,target)
    (stage/"lan_server.ini").write_bytes(b"[Server]\r\nName=LAN Server\r\nPlayers=2\r\nPassword=\r\n")
    (stage/"launcher/version.txt").write_bytes((version+"\r\n").encode())
    expected={n:sha(p) for n,p in files(stage).items()}
    pins=allowed | {GAME,"lan_server.exe"}
    (work/"runtime_pins.inc").write_text("".join(
        '{L"%s", "%s"},\n'%(n,expected[n]) for n in sorted(pins)))
    launcher=work/"launcher-build"
    run(CMAKE,"-S",ROOT/"launcher","-B",launcher,*GEN,"-DMOHEA_PINS_DIR="+str(work))
    run(CMAKE,"--build",launcher,"--config","Release","--target","Launcher")
    exe=stage/"Launcher.exe"
    shutil.copyfile(launcher/"Release/Launcher.exe",exe)
    expected[exe.name]=sha(exe)
    run(exe,"--verify-install",cwd=stage,timeout=30)
    if set(files(stage))!=set(expected):
        raise ValueError("Unexpected runtime file")
    out.mkdir(parents=True,exist_ok=True)
    dest=out/(prefix+".zip")
    temp=work/(prefix+".zip")
    with zipfile.ZipFile(temp,"w") as z:
        for n in sorted([*expected,SUMS]):
            info=zipfile.ZipInfo(prefix+"/"+n, (2024,1,1,0,0,0))
            z.writestr(info,manifest(expected) if n==SUMS else (stage/n).read_bytes(),
                       compress_type=zipfile.ZIP_DEFLATED,compresslevel=9)
    verify(temp,prefix,expected)
    if FORK:
        from online_update import stage as stage_update
        stage_update(temp,work/"update-test",version)
    os.replace(temp,dest)
    dest.with_suffix(".zip.sha256").write_bytes(manifest({dest.name:sha(dest)}))
    print("Verified",dest,len(expected),"files")


def toolchain(vs, receipt, enroll):
    # Record local, publisher-checked references outside the distribution.
    global CMAKE
    CMAKE = vs/"Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
    version = (vs/"VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt").read_text().strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+",version):
        raise ValueError("Invalid MSVC toolset")
    tools = vs/"VC/Tools/MSVC"/version/"bin/Hostx64/x64"
    paths = [CMAKE,tools/"cl.exe",tools/"link.exe",vs/"MSBuild/Current/Bin/amd64/MSBuild.exe",
             Path(sys.executable),Path(sys.base_prefix)/"python312.dll"]
    publishers(paths)
    current={p.name:sha(p) for p in paths}
    if enroll:
        receipt.parent.mkdir(parents=True,exist_ok=True)
        with receipt.open("x") as f:
            json.dump(current,f,indent=2)
    if json.loads(receipt.read_text())!=current:
        raise ValueError("Build tool digest mismatch. Verify the installation and tool versions.")
    GEN.extend(["-DCMAKE_GENERATOR_INSTANCE="+str(vs), "-T","host=x64,version="+version])

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version")
    parser.add_argument("output",type=Path)
    parser.add_argument("--vs",type=Path,default=Path(os.environ["ProgramFiles(x86)"])/"Microsoft Visual Studio/2022/BuildTools")
    parser.add_argument("--enroll",action="store_true",help="Record trusted build tool hashes and exit")
    a=parser.parse_args()
    if sys.version_info[:2] != (3,12) or sys.maxsize < 2**32:
        parser.error("Use x64 Python 3.12")
    if not (ROOT/"src/recomp/gen/recomp_funcs.h").is_file():
        parser.error("Generate and patch the USA sources locally before building")
    out=a.output.resolve()
    out.mkdir(parents=True,exist_ok=True)
    receipt=Path(os.environ["LOCALAPPDATA"])/"MOHEA-Build/tools.json"
    toolchain(a.vs.resolve(),receipt,a.enroll)
    if a.enroll:
        print("Recorded",receipt)
        return
    for line in (TOOLS/"release-requirements.txt").read_text().splitlines():
        name,version=line.split()[0].split("==")
        if distribution(name).version != version:
            parser.error("Install locked release requirements first")
    with tempfile.TemporaryDirectory(dir=out,prefix="build-") as temp:
        work=Path(temp)
        build=work/"game-build"
        run(CMAKE,"-S",ROOT,"-B",build,*GEN,*FLAGS)
        run(CMAKE,"--build",build,"--config","Release","--target","lan_server",
            "your_game_recomp","--parallel","6")
        stage=work/"stage"
        (stage/"launcher").mkdir(parents=True)
        helper(stage,work,"OnlineSetup","setup_online.py")
        if FORK:
            helper(stage,work,"Updater","online_update.py",True)
        package(stage,build,work,out,a.version)

if __name__=="__main__":
    main()

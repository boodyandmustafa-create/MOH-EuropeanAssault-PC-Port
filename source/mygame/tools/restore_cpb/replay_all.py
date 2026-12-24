"""Replay, in time order, every change the two co-op-body sessions made to nv2a_pb_exec.c (Edit calls and Bash python/sed scripts) onto a scratch copy.
usage: replay_all.py <scratch kernel dir> [list]"""
import json, sys, os, subprocess, shutil, re
SCR = sys.argv[1]
LISTONLY = len(sys.argv) > 2
base = r"C:\Users\you\.claude\projects\project"
REAL = r"C:\moh-port\xboxrecomp-0.16.0\src\kernel"
items = []
seen = set()
for f in ("9d009ac6-81f4-4906-b678-b7be0b12823f", "b84cb54b-1f33-4556-9e31-2aa06d33df6c"):
    for ln, line in enumerate(open(base + "\\" + f + ".jsonl", encoding="utf-8")):
        try:
            o = json.loads(line)
        except Exception:
            continue
        m = (o.get("message") or {}).get("content")
        if not isinstance(m, list):
            continue
        for b in m:
            if not (isinstance(b, dict) and b.get("type") == "tool_use"):
                continue
            i = b["input"]
            if b["name"] == "Edit" and i.get("file_path", "").endswith(("nv2a_pb_exec.c", "nv2a_gpu.c", "nv2a_gpu.h")):
                key = (o.get("timestamp"), i["old_string"][:80])
                if key in seen:
                    continue
                seen.add(key)
                items.append((o.get("timestamp"), "edit", f[:8], ln, i))
            elif b["name"] == "Bash" and re.search(r"nv2a_pb_exec|nv2a_gpu", i.get("command", "")):
                cmd = i["command"]
                key = (o.get("timestamp"), cmd[:80])
                if key in seen:
                    continue
                seen.add(key)
                items.append((o.get("timestamp"), "bash", f[:8], ln, i))
items.sort(key=lambda e: e[0])
if LISTONLY:
    for ts, k, f, ln, i in items:
        if k == "edit":
            print(ts, k, f, ln, os.path.basename(i["file_path"]))
        else:
            c = i["command"]
            print(ts, k, f, ln, repr(c[:150]))
    sys.exit(0)
CR = chr(13) + chr(10)
LF = chr(10)
os.makedirs(SCR, exist_ok=True)
for fn in ("nv2a_pb_exec.c", "nv2a_gpu.c", "nv2a_gpu.h"):
    t = open(REAL + "\\" + fn, encoding="utf-8", newline="").read().replace(CR, LF)
    open(SCR + "\\" + fn, "w", encoding="utf-8", newline="").write(t)
scr_fwd = SCR.replace("\\", "/")
env = dict(os.environ)
env["TEMP"] = os.path.join(SCR, "tmp")
os.makedirs(env["TEMP"] + "\\mpb", exist_ok=True)
ok = bad = 0
for ts, kind, f, ln, i in items:
    if kind == "edit":
        fn = os.path.basename(i["file_path"])
        p = SCR + "\\" + fn
        text = open(p, encoding="utf-8", newline="").read()
        old, new = i["old_string"], i["new_string"]
        c = text.count(old)
        if c == 0 or (c > 1 and not i.get("replace_all")):
            print("EDIT FAIL (%d)" % c, ts, f, ln, repr(old[:90]))
            bad += 1
            continue
        text = text.replace(old, new)
        open(p, "w", encoding="utf-8", newline="").write(text)
        ok += 1
        continue
    cmd = i["command"]
    cmd = cmd.replace("C:/moh-port/xboxrecomp-0.16.0/src/kernel", scr_fwd)
    cmd = re.sub(r"sed -i '\d+s/", "sed -i 's/", cmd)
    sh = SCR + "\\run.sh"
    open(sh, "w", encoding="utf-8", newline="").write(cmd + LF)
    r = subprocess.run(["bash", sh.replace("\\", "/")], capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    mut = bool(re.search(r"sed -i|python|open\(", cmd))
    print("BASH", ts, f, ln, "rc", r.returncode, "MUTATING" if mut else "read-only", ("| " + (r.stdout + r.stderr)[-300:].replace(LF, " / ")) if mut else "")
print("edits ok", ok, "failed", bad)

import json, sys, os
src = sys.argv[1]
out = []
for ln, line in enumerate(open(src, encoding="utf-8")):
    try:
        o = json.loads(line)
    except Exception:
        continue
    msg = o.get("message") or {}
    c = msg.get("content")
    if not isinstance(c, list):
        continue
    for b in c:
        if isinstance(b, dict) and b.get("type") == "tool_use" and b.get("name") in ("Edit", "Write", "MultiEdit"):
            inp = b.get("input", {})
            fp = inp.get("file_path", "")
            out.append((ln, o.get("timestamp", ""), b["name"], fp, inp))
want = sys.argv[2] if len(sys.argv) > 2 else ""
n = 0
for ln, ts, nm, fp, inp in out:
    if want in fp.lower():
        n += 1
        print(ln, ts, nm, os.path.basename(fp), len(json.dumps(inp)))
print("total", n)

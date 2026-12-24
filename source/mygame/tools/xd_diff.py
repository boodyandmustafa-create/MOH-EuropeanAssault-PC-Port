"""Compare the last two render-queue dumps ([XD] lines) in play_log.txt.

dump A = the older one (things visible), dump B = the newer one (things gone).
Prints every item that drew (bytes > 0) in A but is missing in B, or is in B with 0 bytes.
Usage: python xd_diff.py [play_log.txt]
"""
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else "play_log.txt"
dumps = []
cur = None
rx = re.compile(r"\[XD\] f (\d+) #(\d+) cb (\w+) owner (\w+) model (\w+) sub (\d+) d40 (\S+) d44 (\S+) fade (\S+) bytes (-?\d+)(.*)")
with open(path, "r", errors="replace") as fh:
    for line in fh:
        if "[XD] ===== dump start" in line:
            cur = {"head": line.strip(), "items": {}, "sums": []}
            dumps.append(cur)
        elif cur is not None and line.startswith("[XD] cb "):
            cur["sums"].append(line.strip())
        elif cur is not None and line.startswith("[XD] f "):
            m = rx.match(line.strip())
            if not m:
                continue
            f, n, cb, owner, model, sub, d40, d44, fade, nb, rest = m.groups()
            key = (cb, owner, model, sub)
            old = cur["items"].get(key)
            nb = int(nb)
            if old is None or nb > old[0]:
                cur["items"][key] = (nb, d40, d44, fade, rest.strip())

if len(dumps) < 2:
    print("need two dumps, found", len(dumps))
    sys.exit(1)
a, b = dumps[-2], dumps[-1]
print("A:", a["head"])
print("B:", b["head"])
for tag, d in (("A", a), ("B", b)):
    print("--- per callback", tag)
    for s in d["sums"]:
        print("  ", s)
print("--- drew in A, gone or empty in B")
rows = []
for key, (nb, d40, d44, fade, rest) in a["items"].items():
    if nb <= 0:
        continue
    nb2 = b["items"].get(key)
    if nb2 is None:
        why = "NOT QUEUED"
    elif nb2[0] == 0:
        why = "QUEUED, 0 BYTES"
    else:
        continue
    rows.append((key[0], why, key, nb, d40, d44, fade, rest))
rows.sort()
for cb, why, key, nb, d40, d44, fade, rest in rows:
    print("%s  cb %s owner %s model %s sub %s  A bytes %d d40 %s d44 %s fade %s %s" % (why, key[0], key[1], key[2], key[3], nb, d40, d44, fade, rest))
print("total", len(rows))

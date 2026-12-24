import json, sys, difflib
base = r"C:\Users\you\.claude\projects\project"
want = sys.argv[1]   # "9d009ac6-81f4-4906-b678-b7be0b12823f:836"
f, ln = want.split(":")
ln = int(ln)
for i, line in enumerate(open(base + "\\" + f + ".jsonl", encoding="utf-8")):
    if i == ln:
        o = json.loads(line)
        for b in o["message"]["content"]:
            if b.get("type") == "tool_use":
                inp = b["input"]
                print("OLD:\n" + inp["old_string"])
                print("NEW:\n" + inp["new_string"])

"""Local server for radio_preview.html: every change of the hand is written to saved_values.json (nothing to copy, nothing to forget)."""
import http.server, json, os, time

HERE = os.path.dirname(os.path.abspath(__file__))
GAME_FILE = os.path.normpath(os.path.join(HERE, "..", "..", "mods", "recomp", "radio", "radio_hand.txt"))
TEXTURE = os.path.join(os.path.dirname(GAME_FILE), "sc536.png")


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=HERE, **k)

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        if self.path == "/":
            self.path = "/radio_preview.html"
        if self.path.split("?")[0] == "/texture.png":     # the game's own texture file (an edited one shows at once)
            try:
                with open(TEXTURE, "rb") as f:
                    body = f.read()
            except OSError:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        super().do_GET()

    def do_POST(self):
        # only this page may write (another web page in a browser must not)
        if self.path != "/save" or self.headers.get("Origin") not in ("http://localhost:8765", "http://127.0.0.1:8765"):
            self.send_error(403)
            return
        n = int(self.headers.get("Content-Length") or 0)
        if not 0 < n < 200000:
            self.send_error(413)
            return
        data = json.loads(self.rfile.read(n))
        with open(os.path.join(HERE, "saved_values.json"), "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=1)
        # history: a Reset by mistake loses nothing
        with open(os.path.join(HERE, "saved_history.jsonl"), "a", encoding="utf-8") as f:
            f.write(json.dumps({"t": int(time.time()), "values": data.get("values")}, ensure_ascii=False) + "\n")
        # the game reads this file at every radio call: no copying, no rebuild
        os.makedirs(os.path.dirname(GAME_FILE), exist_ok=True)
        with open(GAME_FILE, "w", encoding="utf-8") as f:
            f.write(data["pose"])
        self.send_response(204)
        self.end_headers()


http.server.ThreadingHTTPServer(("127.0.0.1", 8765), Handler).serve_forever()

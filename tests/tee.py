#!/usr/bin/env python3
"""One source for two viewers: asks Party Line's reader once and tells both the same.

tee.py READER_PORT VIEWERS  -- prints its own ports, one a viewer, on the first line.
"""
import http.client, json, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port, viewers = int(sys.argv[1]), int(sys.argv[2])
lock = threading.Condition()
state = dict(snapshot=None, describe=None, begun=False)
queues = [[] for _ in range(viewers)]
start_rows = []


def ask(method, params):
    c = http.client.HTTPConnection("127.0.0.1", port)
    c.request("POST", "/rpc", json.dumps(dict(jsonrpc="2.0", id=1, params=params, method=method)), {"Content-Type": "application/json"})
    result = json.loads(c.getresponse().read())["result"]
    c.close()
    return result


def feed():
    while True:
        with lock:
            state["snapshot"], state["describe"] = ask("buddy-world.snapshot", {}), ask("session.describe", {})
            lock.notify_all()
        for _ in range(8):
            with lock:
                if state["begun"]:
                    rows = ask("buddy-world.packets", dict(start=False))["rows"]
                    for q in queues: q.extend(rows)
            time.sleep(0.02)


class Serve(BaseHTTPRequestHandler):
    def log_message(self, *_): pass

    def do_POST(self):
        me = self.server.me
        asked = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        with lock:
            while state["snapshot"] is None: lock.wait()
            if asked["method"] == "session.describe": result = state["describe"]
            elif asked["method"] == "buddy-world.snapshot": result = state["snapshot"]
            elif asked["params"]["start"]:
                if not state["begun"]:
                    more, first = True, True
                    while more:
                        got = ask("buddy-world.packets", dict(start=first))
                        start_rows.extend(got["rows"])
                        more, first = got["more"], False
                    state["begun"] = True
                    for q in queues: q[:0] = [r for r in start_rows if r["atMs"]]
                result = dict(nowMs=time.monotonic_ns() // 1_000_000, more=False, rows=[r for r in start_rows if not r["atMs"]])
            else:
                rows, queues[me][:] = list(queues[me]), []
                result = dict(nowMs=time.monotonic_ns() // 1_000_000, more=False, rows=rows)
        body = json.dumps(dict(jsonrpc="2.0", id=1, result=result), separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


servers = []
for i in range(viewers):
    s = ThreadingHTTPServer(("127.0.0.1", 0), Serve)
    s.me = i
    servers.append(s)
    threading.Thread(target=s.serve_forever, daemon=True).start()
print(*[s.server_port for s in servers], flush=True)
feed()

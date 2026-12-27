#!/usr/bin/env python3
"""Changing the character in one client: a made-up client, made-up sources, no game and no recording.

switch_test.py VIEWER
"""
import base64, hashlib, json, os, re, select, socket, struct, subprocess, sys, tempfile, threading, time, zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from client import Rc4, exactly, login, sha

VIEWER = Path(sys.argv[1]).resolve()
NOTIFY, LOGOUT, ENUM, VERIFY, TIME = 0x1CB, 0x4D, 0x3B, 0x236, 0x390
PENDING, WORLD, BUTTONS, STATES, FAILED = 0x3F, 0x3E, 0x129, 0x2C2, 0x41


class Source:
    """One character's reader. Its packets are notices "GUID:COUNT", so the client can tell whose they are."""

    def __init__(self, guid, name, **ways):
        self.guid, self.name, self.count, self.asked = guid, name, 0, []
        self.ways = dict(guid=guid, session=f"made-up-{guid}", packets=True, race=1, present=True, dies_at=None, size=0, hangs=False) | ways
        source = self

        class Serve(BaseHTTPRequestHandler):
            def log_message(self, *_): pass

            def do_POST(self):
                asked = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                what = asked["method"].split(".")[1] + ("-start" if asked["params"].get("start") else "")
                source.asked.append(what)
                while source.ways["hangs"]: time.sleep(.01)
                if source.ways["dies_at"] in (what, "now"):
                    source.ways["dies_at"] = "now"
                    return self.connection.shutdown(socket.SHUT_RDWR)
                body = json.dumps(dict(jsonrpc="2.0", id=1, result=getattr(source, what.split("-")[0])(what))).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Serve)
        self.server.handle_error = lambda *_: None  # The viewer hangs up on a source it no longer needs.
        self.port = self.server.server_port
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def describe(self, _):
        return dict(characterGuid=str(self.ways["guid"]), sessionId=self.ways["session"], observationOnly=True, packets=self.ways["packets"])

    def snapshot(self, _):
        return dict(self=dict(guid=str(self.guid), characterName=self.name, raceId=self.ways["race"], classId=1, level=10, mapId=0,
                              x=1, y=2, z=3, orientation=0, present=self.ways["present"], mapKnown=True, positionKnown=True))

    def packets(self, what):
        now = time.monotonic_ns() // 1_000_000
        if what == "packets-start": return dict(nowMs=now, more=True, rows=[])
        self.count += 1
        text = f"{self.guid}:{self.count}".encode() + b" " * self.ways["size"] + b"\0"
        return dict(nowMs=now, more=False, rows=[dict(n=self.count, atMs=now, opcode=NOTIFY, payload=base64.b64encode(text).decode())])

    def order(self, **other):
        return dict(next=dict(port=self.port, characterGuid=str(self.guid), sessionId=self.ways["session"], name=self.name) | other)


class Run:
    def __init__(self, first, ip="127.0.0.1", more=()):
        self.dir = tempfile.TemporaryDirectory()
        self.log = Path(self.dir.name, "log")
        self.viewer = subprocess.Popen(
            [VIEWER, "--trace", "--observation-only", "--listen-ip", ip, "--auth-port", "0", "--world-port", "0", "--buddy-rpc-port", str(first.port),
             "--buddy-session", first.ways["session"], "--buddy-guid", str(first.guid), "--buddy-name", first.name, *more],
            stdin=subprocess.PIPE, stdout=open(self.log, "ab"), stderr=subprocess.STDOUT, env=dict(os.environ, WB_VIEW_NOTES=self.dir.name + "/notes"))
        self.got, self.reading = [], threading.Event()
        self.reading.set()
        self.wait("one-run password")
        port, password = re.search(r"login \S+:(\d+),", self.text())[1], re.search("password ([0-9A-F]{16})", self.text())[1]
        key, realms = login(ip, int(port), password)
        host, port = realms[9:].partition(b"\0")[2].partition(b"\0")[0].decode().split(":")
        self.sock = socket.create_connection((host, int(port)))
        self.enc = self.dec = None
        _, body = self.read()
        mine = os.urandom(4)
        self.send(0x1ED, struct.pack("<II", 12340, 0) + b"OBSERVER\0" + bytes(4) + mine + bytes(20)
                  + sha(b"OBSERVER", bytes(4), mine, body[4:8], key) + bytes(4))
        self.enc, self.dec = Rc4("c2b3723cc6aed9b5343c53ee2f4367ce", key), Rc4("cc98ae04e897eaca12ddc09342915357", key)
        self.waits = False  # At its list it chooses nobody.
        threading.Thread(target=self.play, daemon=True).start()

    def text(self): return self.log.read_text()

    def wait(self, what, count=1):
        end = time.monotonic() + 20  # Only so that a failed test ends.
        while len(re.findall(what, self.text())) < count:
            assert time.monotonic() < end, f"no {what!r} in\n{self.text()[-3000:]}"
            time.sleep(.005)

    def send(self, op, body=b""):
        head = struct.pack(">H", len(body) + 4) + struct.pack("<I", op)
        self.sock.sendall((self.enc(head) if self.enc else head) + body)

    def read(self):
        first = exactly(self.sock, 1)
        if self.dec: first = self.dec(first)
        rest = exactly(self.sock, 4 if first[0] & 0x80 else 3)
        head = first + (self.dec(rest) if self.dec else rest)
        size = int.from_bytes(head[:-2], "big") & 0x7FFFFF
        return struct.unpack("<H", head[-2:])[0], exactly(self.sock, size - 2)

    def play(self):
        try:
            while True:
                self.reading.wait()
                op, body = self.read()
                self.got.append((op, body))
                if op in (0xFD, LOGOUT): self.send(0x37)
                if op == ENUM and not self.waits: self.send(0x3D, body[1:9])
                if op == FAILED: self.send(0x37)
                if op == WORLD: self.send(0xDC)
                if op == TIME: self.send(0x391, body + bytes(4))
        except OSError: pass
        except EOFError: pass

    def order(self, line):
        self.viewer.stdin.write((line if isinstance(line, str) else json.dumps(line)).encode() + b"\n")
        self.viewer.stdin.flush()

    def lines(self): return [l[20:] for l in self.text().splitlines()]

    def close(self):
        self.viewer.kill()
        self.viewer.wait()
        self.sock.close()


def whose(got): return [body.split(b":")[0].decode() for op, body in got if op == NOTIFY]


def refusals():
    a = Source(1, "Anna")
    r = Run(a)
    r.wait("attached live to Anna in")
    b = Source(2, "Berta")
    port = socket.socket()
    port.bind(("127.0.0.1", 0))
    cases = [("not json", "the order is not complete"), ({"other": 1}, "the order is not complete"),
             (b.order(port=0), "the order is not complete"), (b.order(name="Be\nLeft Anna"), "the order is not complete"),
             (b.order(way="on foot"), "the order is not complete"),
             (b.order(port=port.getsockname()[1]), "describe: "),
             (b.order(characterGuid="3"), "another character"), (b.order(sessionId="other"), "another session"),
             (Source(2, "Berta", packets=False).order(), "no packets"), (Source(2, "Berta", race=0).order(), "no race or class"),
             (Source(2, "Berta", present=False).order(), "no current map position"),
             (Source(2, "Berta", dies_at="describe").order(), "describe: "), (Source(2, "Berta", dies_at="snapshot").order(), "snapshot: ")]
    for i, (order, why) in enumerate(cases, 1):
        r.order(order)
        r.wait("Next character .* refused: ", i)
        line = re.findall("Next character (.*) refused: (.*)", r.text())[-1]
        assert why in line[1], (order, line)
        n = len(r.got)
        while not whose(r.got[n:]): time.sleep(.005)  # The old one plays on.
    hangs = Source(2, "Berta", hangs=True)
    r.order(hangs.order())
    while not hangs.asked: time.sleep(.005)
    r.order(b.order())  # The last word counts.
    r.wait("refused: another order came")
    r.wait("attached live to Berta in")
    hangs.ways["hangs"] = False
    while "2" not in whose(r.got): time.sleep(.005)
    assert set(whose(r.got)) == {"1", "2"} and r.viewer.poll() is None
    assert "accepted" not in r.text().split("another order came")[0] and r.text().count("Left ") == 1
    r.close()


def order_of_lines():
    a, b = Source(1, "Anna"), Source(2, "Berta")
    r = Run(a)
    r.order(b.order())  # Nobody is on screen yet, or it is: both are right, but there is an answer.
    r.wait("Next character Berta (refused: nobody|accepted)")
    r.wait("attached live to Anna in")
    r.wait("Observation verified", 2)
    turns = 6
    for turn in range(turns):
        old, new = (a, b) if turn % 2 == 0 else (b, a)
        if "Berta accepted" in r.text() and turn == 0: continue
        n, m = len(r.lines()), len(r.got)
        r.order(new.order())
        r.wait(f"attached live to {new.name} in", (turn + 2) // 2 + (new is a))
        attached = r.text().count("Observation verified")
        r.wait("Observation verified", attached + 2)
        part = r.lines()[n:]
        at = lambda text, start=0: next(i for i in range(start, len(part)) if text in part[i])
        steps = [at(f"Next character {new.name} accepted"), at(f"Left {old.name}")]
        for text in ("SMSG_LOGOUT_COMPLETE", "SMSG_CHAR_ENUM", "CMSG_PLAYER_LOGIN", f"Viewer attached live to {new.name} in ", "CMSG_TIME_SYNC_RESP"):
            steps.append(at(text, steps[-1]))
        assert steps == sorted(steps), part
        # Not verified again before the new one is on screen, no second login, and nothing of the old one after it left.
        assert not any("Observation verified" in l for l in part[steps[0]:steps[5]]) and not any("AUTH" in l for l in part)
        got = r.got[m:]
        cut = next(i for i, (op, _) in enumerate(got) if op == LOGOUT)
        assert set(whose(got[:cut])) <= {str(old.guid)} and set(whose(got[cut:])) == {str(new.guid)}, (whose(got), cut)
        assert struct.unpack_from("<Q", next(body for op, body in got if op == ENUM), 1)[0] == new.guid
    r.close()


def transfers():
    # Without a logout, and with one in between: each way leaves the next one free.
    a, b = Source(1, "Anna"), Source(2, "Berta")
    r = Run(a)
    r.wait("attached live to Anna in")
    seen = {a: 1, b: 0}
    for turn, way in enumerate(("transfer", "transfer", "logout", "transfer", "logout", "logout", "transfer")):
        old, new = (a, b) if turn % 2 == 0 else (b, a)
        while whose(r.got)[-1:] != [str(old.guid)]: time.sleep(.005)
        n, m = len(r.lines()), len(r.got)
        r.order(new.order(way=way))
        seen[new] += 1
        r.wait(f"attached live to {new.name} in", seen[new])
        while whose(r.got)[-1] != str(new.guid): time.sleep(.005)
        ops, part = [op for op, _ in r.got[m:]], r.lines()[n:]
        moved = way == "transfer"
        assert [op in ops for op in (PENDING, WORLD, LOGOUT, ENUM, VERIFY)] == [moved, moved, not moved, not moved, not moved], ops
        cut = ops.index(WORLD if moved else LOGOUT)
        assert set(whose(r.got[m:][:cut])) <= {str(old.guid)} and set(whose(r.got[m:][cut:])) == {str(new.guid)}
        assert [l for l in part if "accepted" in l or "Left" in l] == [f"Next character {new.name} accepted", f"Left {old.name}"]
        if moved: assert STATES in ops[cut:] and bytes([2]) in [body for op, body in r.got[m:] if op == BUTTONS]
    # The client tells whom it shows. Its other whispers are nobody's business.
    r.send(0x95, struct.pack("<II", 7, 0xFFFFFFFF) + b"Berta\0hello\0")
    r.send(0x95, struct.pack("<II", 7, 0xFFFFFFFF) + b"Berta\0wb-shows\tBerta\0")
    r.wait("Client shows Berta\n")
    assert "hello" not in r.text()
    r.close()
    # The new source dies while the client is on its way.
    a, b = Source(1, "Anna"), Source(2, "Berta", dies_at="packets-start")
    r = Run(a)
    r.wait("attached live to Anna in")
    r.order(b.order(way="transfer"))
    assert r.viewer.wait(20) == 1 and "Next character Berta lost: live buddy feed stopped" in r.text()
    r.close()


def deaths():
    # Where the new source dies: asked for the list, for the character, for its picture.
    for where, dies in (("the list", "describe"), ("the picture", "packets-start"), ("the rest of the picture", "packets")):
        a, b = Source(1, "Anna"), Source(2, "Berta")
        r = Run(a)
        r.wait("attached live to Anna in")
        r.wait("Observation verified")
        if dies == "describe":
            real = b.snapshot
            def once(what, b=b, real=real):
                b.ways["dies_at"] = "describe"  # After it was accepted.
                return real(what)
            b.snapshot = once
        else: b.ways["dies_at"] = dies
        r.order(b.order())
        assert r.viewer.wait(20) == 1, where
        text = r.text()
        assert re.search(r"Next character Berta accepted\n(.*\n)*.*Left Anna\n(.*\n)*.*Next character Berta lost: live buddy feed stopped: .*\n.*live buddy feed stopped", text), (where, text[-2000:])
        assert "attached live to Berta" not in text
        r.close()


def old_dies():
    # The old source ends while the new one is still answering: no reason to lose the client.
    a, b = Source(1, "Anna"), Source(2, "Berta", hangs=True)
    r = Run(a)
    r.wait("attached live to Anna in")
    r.order(b.order())
    while not b.asked: time.sleep(.005)
    a.ways["dies_at"] = "now"
    time.sleep(1)
    assert r.viewer.poll() is None
    b.ways["hangs"] = False
    r.wait("attached live to Berta in")
    r.close()
    # And if the new one is refused then, it is the end.
    a, b = Source(1, "Anna"), Source(2, "Berta", hangs=True, packets=False)
    r = Run(a)
    r.wait("attached live to Anna in")
    r.order(b.order())
    while not b.asked: time.sleep(.005)
    a.ways["dies_at"] = "now"
    time.sleep(1)
    b.ways["hangs"] = False
    assert r.viewer.wait(20) == 1 and "refused: the source has no packets" in r.text()
    r.close()


def holds():
    """With --hold the client outlives its source, and the next order goes on from wherever it is."""
    a = Source(1, "Anna")
    r = Run(a, more=["--hold"])
    r.wait("attached live to Anna in")
    r.wait("Observation verified")
    held = 0

    def hold(why):
        nonlocal held
        held += 1
        r.wait("Holding: ", held)
        assert re.findall("Holding: (.*)", r.text())[-1].startswith(why), r.text()[-2000:]
        n = r.text().count("Observation verified")
        r.send(0x1DC, struct.pack("<II", held, 0))  # A ping is answered.
        while (0x1DD, struct.pack("<I", held)) not in r.got: time.sleep(.005)
        time.sleep(.6)  # More than two samples.
        assert r.text().count("Observation verified") == n and "feed stopped" not in r.text().split("Next")[0] and r.viewer.poll() is None

    a.ways["dies_at"] = "now"
    hold("")
    # Refused while it holds: it says again that it does.
    r.order(Source(2, "Berta", packets=False).order())
    hold("")
    assert re.search("Berta refused: the source has no packets\n.*Holding: ", r.text())
    # The same character on another reader with another session, both ways; then a changed session, a changed map.
    seen = 1
    for way, end in (("logout", "session"), ("transfer", "map"), ("transfer", "session"), ("logout", "dies")):
        again = Source(1, "Anna", session=f"later-{seen}")
        m = len(r.got)
        r.order(again.order(way=way))
        seen += 1
        r.wait("attached live to Anna in", seen)
        assert (LOGOUT in [op for op, _ in r.got[m:]]) == (way == "logout")
        while not whose(r.got[m:]): time.sleep(.005)
        n = r.text().count("Observation verified")
        r.wait("Observation verified", n + 1)
        if end == "session": again.ways["session"] = "other"
        elif end == "map":
            real = again.snapshot
            again.snapshot = lambda what: (lambda seen: seen["self"].update(mapId=1) or seen)(real(what))
        else: again.ways["dies_at"] = "now"
        hold({"session": "buddy session changed", "map": "the watched character changed maps", "dies": ""}[end])
    # The new one dies on the way there: before the list, at the list, before the picture, in it, and after a transfer.
    n = 0
    for dies in ("describe", "list", "packets-start", "packets", "transfer"):
        b = Source(2, "Berta")
        if dies == "describe":
            real = b.snapshot
            def once(what, b=b, real=real):
                b.ways["dies_at"] = "describe"
                return real(what)
            b.snapshot = once
        elif dies == "list": r.waits = True
        else: b.ways["dies_at"] = "packets-start" if dies == "transfer" else dies
        r.order(b.order(way="transfer" if dies == "transfer" else "logout"))
        if dies == "list":
            m = r.text().count("SMSG_CHAR_ENUM")
            while r.text().count("SMSG_CHAR_ENUM") == m: time.sleep(.005)
            # Nothing is asked of a source while the client chooses. It chooses one that has gone meanwhile.
            b.ways["dies_at"] = "now"
            r.waits = False
            r.send(0x3D, struct.pack("<Q", 2))
        n += 1
        r.wait("Next character Berta lost: ", n)
        hold("")
        if dies != "transfer":
            r.order(Source(3, "Carla").order(way="transfer"))
            r.wait("Carla refused: the client is not in the world", n)
            hold("")
        back = Source(1, "Anna", session=f"back-{n}")
        m = len(r.got)
        r.order(back.order())
        seen += 1
        r.wait("attached live to Anna in", seen)
        while not whose(r.got[m:]): time.sleep(.005)
        assert set(whose(r.got[m:])) == {"1"}
        back.ways["dies_at"] = "now"
        hold("")
    # The client itself goes: that is the end, as ever.
    r.sock.shutdown(socket.SHUT_RDWR)
    assert r.viewer.wait(20) == 1 and "live buddy feed stopped: the client has gone" in r.text()
    r.close()
    # Nobody can order any more: then so is the loss of the source.
    a = Source(1, "Anna")
    r = Run(a, more=["--hold"])
    r.wait("attached live to Anna in")
    a.ways["dies_at"] = "now"
    r.wait("Holding: ")
    r.viewer.stdin.close()
    assert r.viewer.wait(20) == 1
    r.close()


def flights():
    """Joined in the air: the rest of the path goes out as it came, and no hop follows it."""
    def path(guid, op=0xDD):  # Three points ahead on a curve, a minute left.
        seat = b"\1\x37\0" if op == 0x2AE else b""
        return bytes([1, guid]) + seat + struct.pack("<B3fIBIII9f", 0, 8, 2, 60, 7, 0, 0x42000, 60000, 3, 100, 2, 60, 200, 2, 60, 300, 2, 60)

    class Flyer(Source):
        def snapshot(self, what):
            self.x = getattr(self, "x", 0) + 8  # Yards between two samples at a flight's 32 a second.
            seen = super().snapshot(what)
            seen["self"] |= dict(x=self.x, z=60)
            return seen

        def packets(self, what):
            if what == "packets-start" and self.ways["early"]: rows = [self.move(0)]
            elif what != "packets-start" and not self.ways["early"] and not self.count: rows = [self.move(time.monotonic_ns() // 1_000_000)]
            else: rows = []
            return dict(nowMs=time.monotonic_ns() // 1_000_000, more=what == "packets-start", rows=rows)

        def move(self, at):
            self.count += 1
            return dict(n=self.count, atMs=at, opcode=self.ways["op"], payload=base64.b64encode(path(self.ways["mover"], self.ways["op"])).decode())

    for early, mover, op in ((True, 1, 0xDD), (False, 1, 0xDD), (False, 1, 0x2AE), (False, 2, 0xDD)):
        a = Flyer(1, "Anna", early=early, mover=mover, op=op)
        r = Run(a)
        r.asked = a.asked.count("snapshot")
        end = time.monotonic() + 20  # Only so that a failed test ends.
        want = (op, path(mover, op))
        while want not in r.got or a.asked.count("snapshot") < r.asked + 6:
            if want not in r.got: r.asked = a.asked.count("snapshot")
            assert time.monotonic() < end, (early, mover, op, [hex(o) for o, _ in r.got])
            time.sleep(.005)
        assert r.got.count(want) == 1
        hops = [o for o, _ in r.got[r.got.index(want) + 1:] if o in (0xDD, 0xC7)]
        # One sample may have been on its way when the path went out.
        assert len(hops) > 2 if mover == 2 else len(hops) < 2, (early, mover, op, len(hops))
        r.close()


def taxi():
    """Joined in the air, and the source does not tell the path: each sample carries on the last, and the landing ends it."""
    class Flyer(Source):
        x = 0
        def snapshot(self, what):
            if self.ways["flies"]: self.x += 8
            seen = super().snapshot(what)
            seen["self"] |= dict(x=self.x, z=60)
            return seen

        def packets(self, what):
            now = time.monotonic_ns() // 1_000_000
            if what != "packets-start" or self.count: return dict(nowMs=now, more=what == "packets-start", rows=[])
            # Its unit flags, the field 0x3b: on a taxi.
            update = struct.pack("<I", 1) + bytes([0, 1, 1, 2]) + struct.pack("<3I", 0, 1 << 0x1B, 0x100000)
            self.count = 1
            return dict(nowMs=now, more=True, rows=[dict(n=1, atMs=0, opcode=0xA9, payload=base64.b64encode(update).decode())])

    a = Flyer(1, "Anna", flies=True)
    r = Run(a)
    moves = lambda kind: [struct.unpack_from("<3f", b, 3) + struct.unpack("<III3f", b[-24:]) for op, b in list(r.got) if op == 0xDD and b[19] == kind]
    end = time.monotonic() + 20  # Only so that a failed test ends.
    while len(moves(0)) < 6:
        assert time.monotonic() < end, [hex(o) for o, _ in r.got]
        time.sleep(.005)
    for one, then in zip(moves(0), moves(0)[1:]):
        # Each begins where the last one has it by then, and leads twice as far on.
        assert one[3:6] == (0x2000, 500, 1) and 12 < one[6] - one[0] < 20 and then[0] - one[0] == 8, (one, then)
    a.ways["flies"] = False
    while not moves(4):
        assert time.monotonic() < end
        time.sleep(.005)
    n = len(r.got)
    time.sleep(1)
    assert moves(4)[-1][6] == a.x and not [o for o, _ in r.got[n:] if o in (0xDD, 0xC7)], (moves(4), a.x)
    r.close()


def score():
    """Joined in the middle of a match, from a source that did not hear the score opened: the viewer opens it."""
    class Match(Source):
        states = {"1776": 3, "1777": 5}
        def snapshot(self, what):
            seen = super().snapshot(what)
            seen["self"]["worldStates"] = self.states
            return seen

    a, b = Match(1, "Anna"), Match(2, "Bert")
    b.states = {"1776": 4}
    r = Run(a)
    told = lambda: [(op, body) for op, body in list(r.got) if op in (0x2C2, 0x2C3)]
    end = time.monotonic() + 20  # Only so that a failed test ends.
    def until(n):
        while len(told()) < n: assert time.monotonic() < end, told(); time.sleep(.005)
    until(1)
    op, body = told()[0]
    assert op == 0x2C2 and struct.unpack("<3IH4I", body) == (0, 0, 0, 2, 1776, 3, 1777, 5), body.hex()
    a.states = {"1776": 4, "1777": 5}
    until(2)
    assert told()[1:] == [(0x2C3, struct.pack("<2I", 1776, 4))], told()
    r.order(b.order(way="transfer"))
    until(4)  # The last score cleared, then the other one's opened.
    assert [body[:4] for _, body in told()[2:]] == [b"\xff" * 4, bytes(4)] and told()[3][1][12:] == struct.pack("<H2I", 1, 1776, 4), told()
    r.close()


def invitation():
    """Asked to join a group: the question closes with the group, however that is told, and with the next character."""
    ask = lambda yes: bytes([yes]) + b"Bert\0" + bytes(9)
    LIST, INVITE, CANCEL = 0x7D, 0x6F, 0x71
    class Asked(Source):
        rows = []
        def packets(self, what):
            now, rows = time.monotonic_ns() // 1_000_000, []
            if what != "packets-start":
                for op, body in self.rows:
                    self.count += 1
                    rows.append(dict(n=self.count, atMs=now, opcode=op, payload=base64.b64encode(body).decode()))
                self.rows = []
            return dict(nowMs=now, more=what == "packets-start", rows=rows)

    a, b = Asked(1, "Anna"), Asked(2, "Cora")
    r = Run(a)
    told = lambda: [(op, body) for op, body in list(r.got) if op in (LIST, INVITE, CANCEL)]
    end = time.monotonic() + 20  # Only so that a failed test ends.
    def until(n):
        while len(told()) < n: assert time.monotonic() < end, told(); time.sleep(.005)
    group = bytes(28)
    start = len(told())
    a.rows = [(LIST, group), (INVITE, ask(0)), (LIST, group), (INVITE, ask(1)), (LIST, group), (LIST, group), (INVITE, ask(1))]
    until(start + 8)
    assert [op for op, _ in told()[start:]] == [LIST, INVITE, LIST, INVITE, LIST, CANCEL, LIST, INVITE], told()
    assert told()[start + 5][1] == b"Bert\0"
    r.order(b.order(way="transfer"))
    until(start + 9)
    assert told()[start + 8] == (CANCEL, b"Bert\0"), told()
    r.close()


def summons():
    """Asked to come: the question closes with the journey, and with the next character."""
    ASK, CANCEL, TELEPORT = 0x2AB, 0x424, 0xC7
    class Asked(Source):
        rows = []
        def packets(self, what):
            now, rows = time.monotonic_ns() // 1_000_000, []
            if what != "packets-start":
                for op, body in self.rows:
                    self.count += 1
                    rows.append(dict(n=self.count, atMs=now, opcode=op, payload=base64.b64encode(body).decode()))
                self.rows = []
            return dict(nowMs=now, more=what == "packets-start", rows=rows)

    a, b = Asked(1, "Anna"), Asked(2, "Cora")
    r = Run(a)
    r.wait("attached live to Anna in")
    told = lambda: [op for op, _ in list(r.got) if op in (ASK, CANCEL)]
    end = time.monotonic() + 20  # Only so that a failed test ends.
    def until(n):
        while len(told()) < n: assert time.monotonic() < end, told(); time.sleep(.005)
    ask = struct.pack("<QII", 9, 1519, 120000)
    here = b"\x01\x01" + struct.pack("<IIHI4fI", 0, 0, 0, 5, 1.0, 2.0, 3.0, 0.0, 0)
    a.rows = [(TELEPORT, here), (ASK, ask), (TELEPORT, here), (TELEPORT, here), (ASK, ask)]
    until(3)
    time.sleep(.5)
    assert told() == [ASK, CANCEL, ASK], told()
    r.order(b.order(way="transfer"))
    until(4)
    assert told()[3] == CANCEL, told()
    r.close()


def tongues():
    """Speech garbles in the client that logged in with another side. What the new one knows it hears as everybody's."""
    CHAT = 0x96
    say = lambda tongue: bytes([1]) + struct.pack("<I", tongue) + b"Lok"
    class Speaking(Source):
        rows = []
        def snapshot(self, what):
            seen = super().snapshot(what)
            seen["self"].update(knownSpells=[669, 17737])
            return seen
        def packets(self, what):
            now, rows = time.monotonic_ns() // 1_000_000, []
            if what != "packets-start":
                for op, body in self.rows:
                    self.count += 1
                    rows.append(dict(n=self.count, atMs=now, opcode=op, payload=base64.b64encode(body).decode()))
                self.rows = []
            return dict(nowMs=now, more=what == "packets-start", rows=rows)

    a, b = Speaking(1, "Anna"), Speaking(2, "Cora")
    r = Run(a)
    r.wait("attached live to Anna in")
    told = lambda: [struct.unpack_from("<I", body, 1)[0] for op, body in list(r.got) if op == CHAT]
    end = time.monotonic() + 20  # Only so that a failed test ends.
    def until(n):
        while len(told()) < n: assert time.monotonic() < end, told(); time.sleep(.005)
    a.rows = [(CHAT, say(1))]
    until(1)
    r.order(b.order(way="transfer"))
    r.wait("attached live to Cora in")
    b.rows = [(CHAT, say(n)) for n in (1, 7, 33, 0, 0xFFFFFFFF)]
    until(6)
    assert told() == [1, 0, 7, 0, 0, 0xFFFFFFFF], told()
    r.close()


def slow_client():
    # It does not read. The old one has left only when all that was sent has gone out.
    a, b = Source(1, "Anna", size=4 << 20), Source(2, "Berta")
    r = Run(a)
    r.wait("attached live to Anna in")
    while not whose(r.got): time.sleep(.005)
    r.reading.clear()
    time.sleep(2)
    r.order(b.order())
    r.wait("Berta accepted")
    time.sleep(1)
    assert "Left Anna" not in r.text()
    r.reading.set()
    r.wait("Left Anna")
    r.wait("attached live to Berta in")
    r.close()


for test in (refusals, order_of_lines, transfers, deaths, old_dies, holds, slow_client, flights, taxi, score, invitation, summons, tongues):
    test()
    print(test.__name__, "good", flush=True)

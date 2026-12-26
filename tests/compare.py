#!/usr/bin/env python3
"""The same recording through two viewer programs, and every packet their clients get beside each other.

compare.py RECORDING.spc OUT --old PROGRAM --new PROGRAM --party-line CHECKOUT [--start S] [--seconds N]
Each program gets its own player and reader (Party Line's spc_player.py and spc1_input.py), its own loopback address and
its own client. Only recordings are read. Needs names.json beside the recording.
"""
import argparse, collections, difflib, json, os, re, secrets, select, shutil, statistics, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
NAMES = {int(v, 16): n for n, v in re.findall(r"X\((\w+), (0x[0-9a-f]+)\)", (HERE.parent / "src/opcodes.h").read_text())}


def spawn(out, name, command, **more):
    return subprocess.Popen([str(c) for c in command], stdout=open(out / (name + ".log"), "w"), stderr=subprocess.STDOUT, **more)


def until(ready, what, procs):
    while not ready():
        for p in procs:
            if p.poll() is not None: sys.exit(f"{p.args[:6]} ended while waiting for {what}")
        time.sleep(0.05)


def judge(out):
    """The packets of both clients side by side: what only one of them got, and how far apart the same ones came."""
    both = {}
    for label in ("old", "new"):
        rows = [json.loads(line) for line in open(out / label / "packets.jsonl")]
        both[label] = [(r["ms"], r["op"], r["body"]) for r in rows if r["way"] == "in"]
        print(label, "packets", len(both[label]), "bytes", sum(len(r[2]) // 2 for r in both[label]))
    old, new = both["old"], both["new"]
    name = lambda op: NAMES.get(op, hex(op))
    match = difflib.SequenceMatcher(None, [r[1:] for r in old], [r[1:] for r in new], autojunk=False)
    only = dict(old=[], new=[])
    same, apart = 0, []
    for what, a, b, c, d in match.get_opcodes():
        if what == "equal":
            same += b - a
            apart += [new[c + i][0] - old[a + i][0] for i in range(b - a)]
        else:
            only["old"] += [(i, *old[i]) for i in range(a, b)]
            only["new"] += [(i, *new[i]) for i in range(c, d)]
    print("the same, in the same order:", same)
    # What is left: the same packet at another place in the order, or a different one.
    left = {k: collections.Counter(r[2:] for r in v) for k, v in only.items()}
    moved = left["old"] & left["new"]
    print("the same, in another place:", sum(moved.values()), dict(collections.Counter(name(op) for op, _ in moved.elements())))
    for label in only:
        rest = left[label] - moved
        print("only", label + ":", sum(rest.values()), dict(collections.Counter(name(op) for op, _ in rest.elements()).most_common()))
    # Answers and group bars fall where the client asked and the sample came. The rest has one right order.
    free = {-1} | {op for op, n in NAMES.items() if n.endswith("QUERY_RESPONSE") or n.endswith("QUERY_SINGLE_RESPONSE") or n in (
        "SMSG_PARTY_MEMBER_STATS", "SMSG_GROUP_LIST", "SMSG_AUTH_CHALLENGE", "SMSG_ACCOUNT_DATA_TIMES",
        "SMSG_CHAR_ENUM", "SMSG_REALM_SPLIT", "SMSG_PONG")}
    lines = [[r[1:] for r in rows if r[1] not in free] for rows in (old, new)]
    if lines[0] == lines[1]:
        print("without answers and group bars: all", len(lines[0]), "the same in the same order")
    else:
        for i, (x, y) in enumerate(zip(*lines)):
            if x != y:
                print("without answers and group bars: the same up to", i, "of", *map(len, lines), "then", name(x[0]), x[1][:80], "|", name(y[0]), y[1][:80])
                for k in range(max(0, i - 3), i + 6): print("   ", *(name(l[k][0]) + " " + l[k][1][:60] for l in lines if k < len(l)), sep=" | ")
                break
        else: print("without answers and group bars: one ends earlier,", *map(len, lines))
    middle = statistics.median(apart)
    late = sorted(abs(x - middle) for x in apart)
    print("spacing of the same ones, ms from the middle: half within %.1f, 99%% within %.1f, all within %.1f"
          % (late[len(late) // 2], late[len(late) * 99 // 100], late[-1]))
    with open(out / "differences.txt", "w") as f:
        for label, rows in only.items():
            for i, ms, op, body in rows: print(label, i, ms, name(op), body[:400], file=f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("recording", type=Path); ap.add_argument("out", type=Path)
    ap.add_argument("--old", required=True); ap.add_argument("--new", required=True)
    ap.add_argument("--party-line", type=Path, required=True)
    ap.add_argument("--start", type=float, default=0); ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--stall", type=float, default=0, help="let both clients read nothing for so long")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    player, names = a.party_line / "dev/replay/spc_player.py", a.recording.with_name("names.json")
    info = json.loads(subprocess.run([sys.executable, "-B", player, a.recording, "/x", "--names", names, "--info",
                                      "--start", str(a.start)], stdout=subprocess.PIPE, text=True, check=True).stdout)
    print("map", info["map"], "from", info["start"], "s")
    runtime, tag = Path(os.environ["XDG_RUNTIME_DIR"]), secrets.token_hex(4)
    base, watch = runtime / f"wbview-{tag}", runtime / f"wbview-watch-{tag}"
    base.mkdir(mode=0o700)
    procs, runs = [], []
    try:
        procs.append(spawn(a.out, "player", [sys.executable, "-B", "-u", player, a.recording, base / "c.sock", "--names", names, "--start", a.start]))
        until((base / "c.sock").exists, "the player", procs)
        procs.append(spawn(a.out, "reader", [sys.executable, "-B", "-s", "-u", "-m", "spectator.spc1_input", base / "c.sock", info["guid"],
                                             info["map"], watch, "--names", names, "--packets"], cwd=a.party_line / "dev"))
        until((watch / "PVP.json").exists, "the reader", procs)
        # Up to the start the recording is played as fast as it can be read. That is no picture.
        until(lambda: "real pace" in (a.out / "player.log").read_text(), "real pace", procs)
        bound = json.loads((watch / "PVP.json").read_text())
        procs.append(spawn(a.out, "tee", [sys.executable, "-B", HERE / "tee.py", bound["port"], 2]))
        until(lambda: "\n" in (a.out / "tee.log").read_text(), "the tee", procs)
        ports = (a.out / "tee.log").read_text().split()
        for label, program, address, port in (("old", a.old, "127.0.7.11", ports[0]), ("new", a.new, "127.0.7.12", ports[1])):
            out, epoll = a.out / label, select.epoll()
            out.mkdir(exist_ok=True)
            os.set_inheritable(epoll.fileno(), True)
            viewer = spawn(out, "viewer", [program, "-trace", "--keep-open", "--listen-ip", address, "--buddy-name", "PvP",
                                           "--buddy-guid", info["guid"], "--observation-only", "--buddy-session", bound["sessionId"],
                                           "--buddy-rpc-port", port, "--buddy-gender", "male", "--viewer-watch-fd", epoll.fileno()],
                           pass_fds=[epoll.fileno()], env=dict(os.environ, WB_VIEW_NOTES=str(out / "notes.log")))
            procs.append(viewer)
            runs.append(dict(label=label, out=out, viewer=viewer, epoll=epoll, address=address))
        for r in runs:
            log = r["out"] / "viewer.log"
            until(lambda: "one-run password" in log.read_text(), "the viewer", procs)
            r["password"] = re.search(r"password ([0-9A-F]{16})", log.read_text())[1]
        for r in runs:
            r["client"] = subprocess.Popen([sys.executable, "-B", HERE / "client.py", r["address"], r["password"], str(info["guid"]),
                                            r["out"] / "packets.jsonl", "--seconds", str(a.seconds), "--stall", str(a.stall)])
        time.sleep(5)
        for r in runs: print(r["label"], "while the client is there: watch", [(tag, hex(what)) for tag, what in r["epoll"].poll(0)])
        for r in runs: r["client"].wait()
        time.sleep(0.5)
        for r in runs: print(r["label"], "after it left: watch", [(tag, hex(what)) for tag, what in r["epoll"].poll(0)], "exit", r["viewer"].poll())
    finally:
        for p in [r["client"] for r in runs if "client" in r] + procs[::-1]:
            if p.poll() is None: p.terminate()
            p.wait()
        for d in (base, watch): shutil.rmtree(d, ignore_errors=True)
    judge(a.out)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "judge": judge(Path(sys.argv[2]))
    else: main()

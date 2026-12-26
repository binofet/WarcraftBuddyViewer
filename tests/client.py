#!/usr/bin/env python3
"""A WoW client that only listens: it logs in as the recorder's client does, asks for the names of whatever it is
shown, and writes down every packet it gets, one JSON line each: ms since the login, opcode, body in hex.

client.py ADDRESS PASSWORD GUID OUT --seconds N [--auth-port 3724] [--stall S]
"""
import argparse, hashlib, hmac, json, os, secrets, socket, struct, threading, time, zlib

N = int("894B645E89E1535BBDAD5B8B290650530801B18EBFBF5E8FAB3C82872A3E9BB7", 16)
sha = lambda *parts: hashlib.sha1(b"".join(parts)).digest()
little = lambda n: n.to_bytes(32, "little")
number = lambda b: int.from_bytes(b, "little")


class Rc4:
    def __init__(self, seed, key):
        k = hmac.new(bytes.fromhex(seed), key, hashlib.sha1).digest()
        s, j = list(range(256)), 0
        for i in range(256):
            j = (j + s[i] + k[i % 20]) & 255
            s[i], s[j] = s[j], s[i]
        self.s, self.i, self.j = s, 0, 0
        self(bytes(1024))

    def __call__(self, data):
        s, i, j, out = self.s, self.i, self.j, bytearray()
        for b in data:
            i = (i + 1) & 255
            j = (j + s[i]) & 255
            s[i], s[j] = s[j], s[i]
            out.append(b ^ s[(s[i] + s[j]) & 255])
        self.i, self.j = i, j
        return bytes(out)


def exactly(sock, n):
    data = b""
    while len(data) < n:
        part = sock.recv(n - len(data))
        if not part:
            raise EOFError
        data += part
    return data


def login(address, port, password):
    """The session key and the realm list, as sent."""
    s = socket.create_connection((address, port))
    name = b"OBSERVER"
    body = b"WoW\0\3\3\5" + struct.pack("<H", 12340) + b"68x\0niW\0SUne" + bytes(8) + bytes([len(name)]) + name
    s.sendall(struct.pack("<BBH", 0, 8, len(body)) + body)
    head = exactly(s, 119)
    assert head[:3] == bytes(3), head[:3]
    B, salt = head[3:35], head[70:102]
    assert head[35:38] == b"\1\7\x20" and number(head[38:70]) == N
    a = secrets.randbits(152)
    A = little(pow(7, a, N))
    x = number(sha(salt, sha(name + b":" + password.encode())))
    u = number(sha(A, B))
    S = little(pow(number(B) - 3 * pow(7, x, N), a + u * x, N))
    start = next(i for i, b in enumerate(S) if b)
    S = S[start + start % 2:]
    key = b"".join(bytes(p) for p in zip(sha(S[::2]), sha(S[1::2])))
    group = bytes(p ^ q for p, q in zip(sha(little(N)), sha(b"\7")))
    proof = sha(group, sha(name), salt, A, B, key)
    s.sendall(b"\1" + A + proof + bytes(22))
    reply = exactly(s, 32)
    assert reply[:2] == b"\1\0" and reply[2:22] == sha(A, proof, key), "the server does not know the password"
    s.sendall(b"\x10" + bytes(4))
    size = struct.unpack("<xH", exactly(s, 3))[0]
    return key, exactly(s, size)


def packed(data, at):
    mask, guid, at = data[at], 0, at + 1
    for i in range(8):
        if mask >> i & 1:
            guid |= data[at] << 8 * i
            at += 1
    return guid, at


def movement(d, at):
    flags, extra = struct.unpack_from("<IH", d, at)
    at += 26
    if flags & 0x200:
        at = packed(d, at)[1] + 21 + (4 if extra & 0x400 else 0)
    if flags & 0x02200000 or extra & 0x20: at += 4
    at += 4
    if flags & 0x1000: at += 16
    if flags & 0x04000000: at += 4
    return flags, at


def created(d):
    """(guid, type, fields) of each object an update brings."""
    count, at, out = struct.unpack_from("<I", d)[0], 4, []
    for _ in range(count):
        kind, at = d[at], at + 1
        if kind in (4, 5):
            n, at = struct.unpack_from("<I", d, at)[0], at + 4
            for _ in range(n): at = packed(d, at)[1]
            continue
        guid, at = packed(d, at)
        typ = None
        if kind in (2, 3): typ, at = d[at], at + 1
        if kind:
            f, at = struct.unpack_from("<H", d, at)[0], at + 2
            if f & 0x20:
                flags, at = movement(d, at)
                at += 36
                if flags & 0x08000000:
                    s, at = struct.unpack_from("<I", d, at)[0], at + 4
                    at += 4 if s & 0x20000 else 8 if s & 0x10000 else 12 if s & 0x8000 else 0
                    at += 28
                    at += 4 + 12 * struct.unpack_from("<I", d, at)[0] + 13
            elif f & 0x100: at = packed(d, at)[1] + 32
            elif f & 0x40: at += 16
            at += 4 * bool(f & 8) + 4 * bool(f & 16)
            if f & 4: at = packed(d, at)[1]
            at += 4 * bool(f & 2) + 8 * bool(f & 0x80) + 8 * bool(f & 0x200)
        fields = {}
        if kind != 1:
            n, at = d[at], at + 1
            mask, at = int.from_bytes(d[at:at + 4 * n], "little"), at + 4 * n
            for i in range(32 * n):
                if mask >> i & 1:
                    fields[i], at = struct.unpack_from("<I", d, at)[0], at + 4
        if typ is not None or fields: out.append((guid, typ, fields))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("address"); ap.add_argument("password"); ap.add_argument("guid", type=int); ap.add_argument("out")
    ap.add_argument("--seconds", type=float, required=True); ap.add_argument("--auth-port", type=int, default=3724)
    ap.add_argument("--stall", type=float, default=0, help="read nothing for so long, twenty seconds into the take")
    a = ap.parse_args()
    key, realms = login(a.address, a.auth_port, a.password)
    out = open(a.out, "w")
    began = time.monotonic()
    row = lambda op, body, way="in": out.write(json.dumps(
        dict(ms=round((time.monotonic() - began) * 1000, 1), op=op, way=way, body=body.hex())) + "\n")
    row(-1, realms)
    name, _, rest = realms[9:].partition(b"\0")
    host, port = rest.partition(b"\0")[0].decode().split(":")
    s = socket.create_connection((host, int(port)))
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    enc = dec = None

    def send(op, body=b""):
        head = struct.pack(">H", len(body) + 4) + struct.pack("<I", op)
        s.sendall((enc(head) if enc else head) + body)
        row(op, body, "out")

    def read():
        first = exactly(s, 1)
        if dec: first = dec(first)
        rest = exactly(s, 4 if first[0] & 0x80 else 3)
        if dec: rest = dec(rest)
        head = first + rest
        size = (head[0] & 0x7f) << 16 | head[1] << 8 | head[2] if len(head) == 5 else head[0] << 8 | head[1]
        op, body = struct.unpack("<H", head[-2:])[0], exactly(s, size - 2)
        row(op, body)
        return op, body

    op, body = read()
    assert op == 0x1EC
    seed, mine = body[4:8], os.urandom(4)
    addons = struct.pack("<I", 2) + b"".join(n + b"\0\1" + struct.pack("<II", 0x4C1C776D, 0) for n in (b"Blizzard_A", b"Own")) + bytes(4)
    s_body = (struct.pack("<II", 12340, 0) + b"OBSERVER\0" + bytes(4) + mine + bytes(20)
              + sha(b"OBSERVER", bytes(4), mine, seed, key) + struct.pack("<I", len(addons)) + zlib.compress(addons))
    send(0x1ED, s_body)
    enc = Rc4("c2b3723cc6aed9b5343c53ee2f4367ce", key)
    dec = Rc4("cc98ae04e897eaca12ddc09342915357", key)
    asked = set()

    def ask(op, what, body):
        if (op, what) not in asked:
            asked.add((op, what))
            send(op, body)

    end = None
    try:
        while end is None or time.monotonic() < end:
            if a.stall and end and time.monotonic() > end - a.seconds + 20:
                time.sleep(a.stall)
                a.stall = 0
            op, body = read()
            if op == 0x0FD and end is None:  # Tutorial flags: the door is open.
                send(0x4FF); send(0x37); send(0x38C, struct.pack("<I", 0xFFFFFFFF)); send(0x1DC, struct.pack("<II", 1, 50))
            elif op == 0x3B:
                send(0x3D, struct.pack("<Q", a.guid))
                end = time.monotonic() + a.seconds
            elif op == 0x390:
                send(0x391, body + struct.pack("<I", 0))
            elif op in (0xA9, 0x1F6):
                for guid, typ, fields in created(zlib.decompress(body[4:]) if op == 0x1F6 else body):
                    if typ == 4: ask(0x50, guid, struct.pack("<Q", guid))
                    if typ == 3 and fields.get(3):
                        if guid >> 52 == 0xF14: ask(0x52, guid, struct.pack("<IQ", guid & 0xFFFFFFFF, guid))
                        else: ask(0x60, fields[3], struct.pack("<IQ", fields[3], guid))
                    if typ == 5 and fields.get(3): ask(0x5E, fields[3], struct.pack("<IQ", fields[3], guid))
                    if typ in (1, 2) and fields.get(3): ask(0x56, fields[3], struct.pack("<I", fields[3]))
                    if guid >> 48 == 0:
                        for i in range(0x11B, 0x141, 2):
                            if fields.get(i): ask(0x56, fields[i], struct.pack("<I", fields[i]))
    except (EOFError, ConnectionError) as error:
        print("the server hung up", type(error).__name__, flush=True)
    out.close()


if __name__ == "__main__":
    main()

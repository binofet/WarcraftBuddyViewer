#!/usr/bin/env python3
"""make_tables.py OUT [--world DIR] [--client DIR] [--keep DIR] -- the tables of src/templates.h, from files of your own.

--world: AzerothCore's published world tables, data/sql/base/db_world. Every item and every kind of creature and object
becomes the server's answer to the client's question about it (SMSG_ITEM_QUERY_SINGLE_RESPONSE, SMSG_CREATURE_QUERY_RESPONSE,
SMSG_GAMEOBJECT_QUERY_RESPONSE, 3.3.5a).
Two things need the client's own files and are left as the table has them: a spell's cooldown where the item names none,
and class, picture and place where Item.dbc says otherwise.
--client: a folder with the client's Map.dbc and AreaTable.dbc, for the names of maps and the zone of each.
--keep: a folder with earlier tables. Answers already in them stay as they are, and the differences are counted.
"""
import argparse, ast, collections, gzip, re, struct
from pathlib import Path


def rows(sql):
    """The rows of a table as dictionaries, names in small letters."""
    text = sql.read_text(encoding="utf8")
    names = [n.lower() for n in re.findall(r"^  `(\w+)` ", text, re.M)]
    for line in text.splitlines():
        if not line.startswith("("): continue
        values = ast.literal_eval(re.sub(r"\bNULL\b", "None", line.rstrip(",;")))
        if len(values) != len(names): raise SystemExit(f"{sql.name}: {len(values)} values for {len(names)} columns: {line[:60]}")
        yield dict(zip(names, values))


def item(r):
    def words(names): return b"".join(struct.pack("<I", int(r[n] or 0) & 0xFFFFFFFF) for n in names.split())
    def real(name): return struct.pack("<f", r[name] or 0)
    def text(name): return (r[name] or "").encode() + b"\0"
    out = words("entry class subclass soundoverridesubclass") + text("name") + bytes(3)
    out += words("displayid quality flags flagsextra buyprice sellprice inventorytype allowableclass allowablerace itemlevel "
                 "requiredlevel requiredskill requiredskillrank requiredspell requiredhonorrank requiredcityrank "
                 "requiredreputationfaction requiredreputationrank maxcount stackable containerslots")
    stats = [k for k in range(1, 11) if r[f"stat_value{k}"]]
    out += struct.pack("<I", len(stats)) + b"".join(words(f"stat_type{k} stat_value{k}") for k in stats)
    out += words("scalingstatdistribution scalingstatvalue")
    for k in (1, 2): out += real(f"dmg_min{k}") + real(f"dmg_max{k}") + words(f"dmg_type{k}")
    out += words("armor holy_res fire_res nature_res frost_res shadow_res arcane_res delay ammo_type") + real("rangedmodrange")
    for k in range(1, 6):
        if r[f"spellid_{k}"]:
            out += words(" ".join(f"{n}_{k}" for n in ("spellid", "spelltrigger", "spellcharges", "spellcooldown",
                                                       "spellcategory", "spellcategorycooldown")))
        else: out += struct.pack("<IIIiIi", 0, 0, 0, -1, 0, -1)
    out += words("bonding") + text("description")
    out += words("pagetext languageid pagematerial startquest lockid material sheath randomproperty randomsuffix block itemset "
                 "maxdurability area map bagfamily totemcategory socketcolor_1 socketcontent_1 socketcolor_2 socketcontent_2 "
                 "socketcolor_3 socketcontent_3 socketbonus gemproperties requireddisenchantskill")
    return out + real("armordamagemodifier") + words("duration itemlimitcategory holidayid")


def creatures(world):
    """Pictures close up where the table leaves a number out, as with the server. Quest items keep their places."""
    pictures, wanted = collections.defaultdict(dict), collections.defaultdict(dict)
    for r in rows(world / "creature_template_model.sql"): pictures[r["creatureid"]][r["idx"]] = r["creaturedisplayid"]
    for r in rows(world / "creature_questitem.sql"): wanted[r["creatureentry"]][r["idx"]] = r["itemid"]
    for r in rows(world / "creature_template.sql"):
        e = r["entry"]
        text = lambda n: (r[n] or "").encode() + b"\0"
        yield e, (struct.pack("<I", e) + text("name") + bytes(3) + text("subname") + text("iconname")
                  + struct.pack("<4I", r["type_flags"], r["type"], r["family"] & 0xFFFFFFFF, r["rank"])
                  + struct.pack("<2I", r["killcredit1"], r["killcredit2"])
                  + struct.pack("<4I", *([pictures[e][k] for k in sorted(pictures[e])] + [0] * 4)[:4])
                  + struct.pack("<2fB", r["healthmodifier"], r["manamodifier"], r["racialleader"])
                  + struct.pack("<6I", *(wanted[e].get(k, 0) for k in range(6))) + struct.pack("<I", r["movementid"]))


def objects(world):
    """Chests, doors, ships. A ship's route is in its answer: without it the client shows no ship, and nobody aboard."""
    wanted = collections.defaultdict(dict)
    for r in rows(world / "gameobject_questitem.sql"): wanted[r["gameobjectentry"]][r["idx"]] = r["itemid"]
    for r in rows(world / "gameobject_template.sql"):
        e = r["entry"]
        text = lambda n: (r[n] or "").encode() + b"\0"
        yield e, (struct.pack("<3I", e, r["type"], r["displayid"]) + text("name") + bytes(3)
                  + text("iconname") + text("castbarcaption") + text("unk1")
                  + b"".join(struct.pack("<I", r[f"data{k}"] & 0xFFFFFFFF) for k in range(24)) + struct.pack("<f", r["size"])
                  + struct.pack("<6I", *(wanted[e].get(k, 0) for k in range(6))))


def records(dbc):
    """The records of a table of the client, and where its words begin."""
    data = dbc.read_bytes()
    magic, count, _, size, _ = struct.unpack_from("<4s4I", data)
    if magic != b"WDBC": raise SystemExit(f"{dbc} is not a table of the client")
    return data, range(20, 20 + count * size, size), 20 + count * size


def maps(client):
    """Number, English name and zone of every map: columns 1 and 6 of Map.dbc, and the zone that AreaTable.dbc
    (columns 1 to 3: number, map, the area it is part of) has for it. A map of several zones has none here: 0."""
    zones = collections.defaultdict(list)
    data, all_of_them, _ = records(client / "AreaTable.dbc")
    for at in all_of_them:
        area, where, part_of = struct.unpack_from("<3I", data, at)
        if not part_of: zones[where].append(area)
    data, all_of_them, words = records(client / "Map.dbc")
    for at in all_of_them:
        number, name = struct.unpack_from("<I", data, at)[0], words + struct.unpack_from("<I", data, at + 20)[0]
        yield number, data[name:data.index(b"\0", name)].decode(), zones[number][0] if len(zones[number]) == 1 else 0


def read(path):
    data, at, found = gzip.decompress(path.read_bytes()), 0, {}
    while at < len(data):
        size = struct.unpack_from("<I", data, at)[0]
        body = data[at + 4:at + 4 + size]
        found[struct.unpack_from("<I", body)[0]] = body
        at += 4 + size
    return found


def write(name, made, a):
    """One table, with the kept answers in place of the made ones."""
    old = a.keep / name if a.keep else None
    kept = read(old) if old and old.exists() else {}
    both = made.keys() & kept.keys()
    if kept: print(f"{name}: {len(made)} made, {len(kept)} kept; {sum(made[e] == kept[e] for e in both)} are the same to the byte,",
                   f"{len(kept.keys() - made.keys())} are not in the world tables")
    data = b"".join(struct.pack("<I", len(b)) + b for _, b in sorted({**made, **kept}.items()))
    (a.out / name).write_bytes(gzip.compress(data, mtime=0))
    print(f"{name}: {len(made.keys() | kept.keys())} answers, {(a.out / name).stat().st_size} bytes")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    for name in ("--world", "--client", "--keep"): ap.add_argument(name, type=Path)
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    if a.world:
        write("items.gz", {r["entry"]: item(r) for r in rows(a.world / "item_template.sql")}, a)
        write("creatures.gz", dict(creatures(a.world)), a)
        write("objects.gz", dict(objects(a.world)), a)
    if a.client:
        lines = [f"{n}\t{name}\t{zone}\n" for n, name, zone in maps(a.client)]
        (a.out / "maps.txt").write_text("".join(lines))
        print(f"maps.txt: {len(lines)} maps")


if __name__ == "__main__": main()

#!/usr/bin/env python3
"""make_items.py item_template.sql OUT/items.gz [--keep items.gz] -- the table of items, from AzerothCore's published world tables.

Every item becomes the server's answer to the client's question about it (SMSG_ITEM_QUERY_SINGLE_RESPONSE, 3.3.5a).
Two things need the client's own files and are left as the table has them: a spell's cooldown where the item names none,
and class, picture and place where Item.dbc says otherwise. --keep: answers already made stay as they are.
"""
import argparse, ast, gzip, re, struct
from pathlib import Path


def rows(sql):
    """The rows of the table as dictionaries, names in small letters."""
    text = sql.read_text(encoding="utf8")
    names = [n.lower() for n in re.findall(r"^  `(\w+)` ", text, re.M)]
    for line in text.split("INSERT INTO `item_template` VALUES\n", 1)[1].splitlines():
        if not line.startswith("("): continue
        values = ast.literal_eval(re.sub(r"\bNULL\b", "None", line.rstrip(",;")))
        if len(values) != len(names): raise SystemExit(f"{len(values)} values for {len(names)} columns: {line[:60]}")
        yield dict(zip(names, values))


def answer(r):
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


def read(path):
    data, at, found = gzip.decompress(path.read_bytes()), 0, {}
    while at < len(data):
        size = struct.unpack_from("<I", data, at)[0]
        body = data[at + 4:at + 4 + size]
        found[struct.unpack_from("<I", body)[0]] = body
        at += 4 + size
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sql", type=Path); ap.add_argument("out", type=Path); ap.add_argument("--keep", type=Path)
    a = ap.parse_args()
    made, kept = {r["entry"]: answer(r) for r in rows(a.sql)}, read(a.keep) if a.keep else {}
    name = lambda b: b[16:b.index(b"\0", 16)]
    both = made.keys() & kept.keys()
    print(len(made), "made;", len(kept), "kept, of which", sum(made[e] == kept[e] for e in both), "are the same to the byte,",
          sum(name(made[e]) != name(kept[e]) for e in both), "have another name,", len(kept.keys() - made.keys()), "are not in the table")
    data = b"".join(struct.pack("<I", len(b)) + b for _, b in sorted({**made, **kept}.items()))
    a.out.write_bytes(gzip.compress(data, mtime=0))
    print(len(made.keys() | kept.keys()), "items,", a.out.stat().st_size, "bytes")


if __name__ == "__main__": main()

#!/usr/bin/env python3
"""kit.py KIT VIEWER [DATA] -- put VIEWER, and its tables, into a copy of the recorder kit, and name it in that copy's manifest."""
import hashlib, json, shutil, sys
from pathlib import Path
kit, viewer = Path(sys.argv[1]), Path(sys.argv[2])
to = kit / "observer-replay"
to.unlink(missing_ok=True)
shutil.copy2(viewer, to)
m = json.loads((kit / "manifest.json").read_text())
m["builds"]["observer"]["sha256"] = hashlib.sha256(to.read_bytes()).hexdigest()
(kit / "manifest.json").write_text(json.dumps(m, indent=2) + "\n")
if len(sys.argv) > 3: shutil.copytree(sys.argv[3], kit / "wb-view-data", dirs_exist_ok=True)

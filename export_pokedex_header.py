from pathlib import Path
import csv

import sys
root = Path(__file__).parent
N = 493
names = [f"#{i:03d}" for i in range(1, N + 1)]
types = [["0", "0"] for _ in range(N)]
with open(root / "csv/pokemon_species_names.csv", encoding="utf-8-sig", newline="") as f:
    for row in csv.DictReader(f):
        if row.get("local_language_id") == "7" and 1 <= int(row["pokemon_species_id"]) <= N:
            names[int(row["pokemon_species_id"]) - 1] = row["name"].replace("'", "")
with open(root / "csv/pokemon_types.csv", encoding="utf-8-sig", newline="") as f:
    for row in csv.DictReader(f):
        i = int(row["pokemon_id"])
        if 1 <= i <= N:
            types[i - 1][int(row["slot"]) - 1] = row["type_id"]
out = ["#pragma once", "#include <pgmspace.h>"]
out.append(f"static const char* const POKE_NAMES[{N}] PROGMEM = {{")
out.append(",".join('"' + n.replace('"', '') + '"' for n in names) + "};")
out.append(f"static const uint8_t POKE_TYPE1[{N}] PROGMEM = {{" + ",".join(t[0] for t in types) + "};")
out.append(f"static const uint8_t POKE_TYPE2[{N}] PROGMEM = {{" + ",".join(t[1] for t in types) + "};")
(Path(sys.argv[1]) if len(sys.argv) > 1 else root / "firmware/esp32_bridge/pokedex_data.h").write_text("\n".join(out) + "\n", encoding="utf-8")
print("wrote pokedex header")

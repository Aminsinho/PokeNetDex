from pathlib import Path
import csv

root = Path(__file__).parent
names = [f"#{i:03d}" for i in range(1, 152)]
types = [["0", "0"] for _ in range(151)]
with open(root / "csv/pokemon_species_names.csv", encoding="utf-8-sig", newline="") as f:
    for row in csv.DictReader(f):
        if row.get("local_language_id") == "7" and 1 <= int(row["pokemon_species_id"]) <= 151:
            names[int(row["pokemon_species_id"]) - 1] = row["name"].replace("'", "")
with open(root / "csv/pokemon_types.csv", encoding="utf-8-sig", newline="") as f:
    for row in csv.DictReader(f):
        i = int(row["pokemon_id"])
        if 1 <= i <= 151:
            types[i - 1][int(row["slot"]) - 1] = row["type_id"]
out = ["#pragma once", "#include <pgmspace.h>"]
out.append("static const char* const POKE_NAMES[151] PROGMEM = {")
out.append(",".join('"' + n.replace('"', '') + '"' for n in names) + "};")
out.append("static const uint8_t POKE_TYPE1[151] PROGMEM = {" + ",".join(t[0] for t in types) + "};")
out.append("static const uint8_t POKE_TYPE2[151] PROGMEM = {" + ",".join(t[1] for t in types) + "};")
(root / "firmware/esp32_bridge/pokedex_data.h").write_text("\n".join(out) + "\n", encoding="utf-8")
print("wrote pokedex header")

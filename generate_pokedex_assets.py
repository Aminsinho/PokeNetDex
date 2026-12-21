"""Build compact offline Pokédex data and 48x48 sprite assets for the ESP32.

The generated header is self-contained: the ESP32 does not need a web server,
SD card or filesystem to show the captured Pokémon's basic record.
"""
from __future__ import annotations

import csv
import io
import unicodedata
import urllib.request
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent
CSV = ROOT / "csv"
import sys
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "firmware" / "esp32_bridge" / "pokedex_ui_data.h"
N = 493  # hasta Diamante/Perla (4.a generacion)


def native_vg(sid: int) -> str:
    """Grupo de versiones del primer juego en que aparece cada especie (Rojo/Azul, Oro/Plata, Rubi/Zafiro, Diamante/Perla)."""
    return "1" if sid <= 151 else "3" if sid <= 251 else "5" if sid <= 386 else "8"



def rows(name: str):
    with (CSV / name).open(encoding="utf-8-sig", newline="") as handle:
        yield from csv.DictReader(handle)


def ascii_text(value: str, limit: int = 72) -> str:
    value = " ".join((value or "").replace("\n", " ").replace("\r", " ").split())
    value = unicodedata.normalize("NFKD", value).encode("ascii", "ignore").decode()
    return value[:limit]


def cstr(value: str) -> str:
    return '"' + ascii_text(value).replace("\\", "\\\\").replace('"', '\\"') + '"'


def load_names(filename: str) -> dict[int, str]:
    result = {}
    for row in rows(filename):
        if row.get("local_language_id") == "7":
            key = int(row.get("pokemon_species_id", row.get("move_id", "0")))
            result[key] = ascii_text(row["name"], 24)
    return result


names = load_names("pokemon_species_names.csv")
move_names = load_names("move_names.csv")
species = {int(r["id"]): r for r in rows("pokemon_species.csv") if int(r["id"]) <= N}
flavor, flavor_en = {}, {}
for row in rows("pokemon_species_flavor_text.csv"):
    sid = int(row["species_id"])
    if sid > N:
        continue
    if row["language_id"] == "7" and sid not in flavor:
        flavor[sid] = ascii_text(row["flavor_text"], 116)
    elif row["language_id"] == "9" and sid not in flavor_en:
        flavor_en[sid] = ascii_text(row["flavor_text"], 116)
for sid, text in flavor_en.items():
    flavor.setdefault(sid, text)  # respaldo en ingles si faltara el espanol

move_by_species: dict[int, list[tuple[int, str]]] = {i: [] for i in range(1, N + 1)}
for row in rows("pokemon_moves.csv"):
    sid = int(row["pokemon_id"])
    if sid > N or row["version_group_id"] != native_vg(sid) or row["pokemon_move_method_id"] != "1":
        continue
    move_id = int(row["move_id"])
    move_by_species[sid].append((int(row["level"] or 1), move_names.get(move_id, f"Move {move_id}")))
for sid in move_by_species:
    move_by_species[sid] = sorted(move_by_species[sid], key=lambda item: (item[0], item[1]))[:8]

evolutions = {i: (0, 0) for i in range(1, N + 1)}
# "id" in pokemon_evolution.csv is the evolution row id, not the species. The
# pre-evolution comes from pokemon_species.evolves_from_species_id.
evolves_from = {int(r["id"]): int(r["evolves_from_species_id"]) for r in rows("pokemon_species.csv") if r["evolves_from_species_id"]}
for row in rows("pokemon_evolution.csv"):
    target = int(row["evolved_species_id"])
    source = evolves_from.get(target, 0)
    if 1 <= source <= N and target <= N and not evolutions[source][0]:
        evolutions[source] = (target, int(row["minimum_level"] or 0))

sprite_rows: list[str] = []
sprite_alpha_rows: list[str] = []
def fetch_png(sid: int) -> bytes:
    url = f"https://raw.githubusercontent.com/PokeAPI/sprites/master/sprites/pokemon/{sid}.png"
    for attempt in range(5):
        try:
            with urllib.request.urlopen(url, timeout=30) as response:
                return response.read()
        except Exception:
            import time
            time.sleep(1 + attempt)
    raise RuntimeError(f"No se pudo descargar el sprite {sid}")


for sid in range(1, N + 1):
    if sid % 50 == 0:
        print("sprites", sid, "/", N, flush=True)
    if True:
        image = Image.open(io.BytesIO(fetch_png(sid))).convert("RGBA").resize((48, 48), Image.Resampling.LANCZOS)
    pixels = []
    alpha = []
    for r, g, b, a in image.getdata():
        pixels.append(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
        alpha.append(255 if a >= 80 else 0)
    sprite_rows.append("{" + ",".join(f"0x{p:04X}" for p in pixels) + "}")
    sprite_alpha_rows.append("{" + ",".join(str(a) for a in alpha) + "}")


def emit_string_array(name: str, values: list[str]) -> str:
    return f"static const char* const {name}[{N}] PROGMEM = {{\n  " + ", ".join(cstr(v) for v in values) + "\n};"


names_out = [names.get(i, f"Pokemon {i}") for i in range(1, N + 1)]
desc_out = [flavor.get(i, "Sin descripcion disponible.") for i in range(1, N + 1)]
move_out = []
level_out = []
for sid in range(1, N + 1):
    moves = move_by_species[sid]
    move_out.append([name for _, name in moves] + [""] * (8 - len(moves)))
    level_out.append([level for level, _ in moves] + [0] * (8 - len(moves)))

lines = [
    "// Generated by generate_pokedex_assets.py; do not edit by hand.",
    "#pragma once",
    "#include <Arduino.h>",
    emit_string_array("POKE_UI_NAMES", names_out),
    emit_string_array("POKE_UI_DESC", desc_out),
    f"static const char* const POKE_UI_MOVES[{N}][8] PROGMEM = {{",
    "  " + ",\n  ".join("{" + ", ".join(cstr(v) for v in row) + "}" for row in move_out),
    "};",
    f"static const uint8_t POKE_UI_MOVE_LEVELS[{N}][8] PROGMEM = {{",
    "  " + ",\n  ".join("{" + ", ".join(str(v) for v in row) + "}" for row in level_out),
    "};",
    f"static const uint16_t POKE_UI_EVOLVES_TO[{N}] PROGMEM = {{" + ",".join(str(evolutions[i][0]) for i in range(1, N + 1)) + "};",
    f"static const uint8_t POKE_UI_EVOLVE_LEVEL[{N}] PROGMEM = {{" + ",".join(str(evolutions[i][1]) for i in range(1, N + 1)) + "};",
    "static const uint16_t POKE_SPRITE_W = 48, POKE_SPRITE_H = 48;",
    f"static const uint16_t POKE_SPRITES[{N}][48 * 48] PROGMEM = {{",
    "  " + ",\n  ".join(sprite_rows),
    "};",
    f"static const uint8_t POKE_SPRITE_ALPHA[{N}][48 * 48] PROGMEM = {{",
    "  " + ",\n  ".join(sprite_alpha_rows),
    "};",
]
OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
print(f"Generated {OUT} ({OUT.stat().st_size} bytes)")

#!/usr/bin/env python3
"""Adds CineStill 800T to the generated film tables, after the last film (saved looks keep their indices).

CineStill 800T is Kodak Vision3 500T with its anti-halation backing removed, so it has no curves of its own: the entry
points at the 500T arrays (Andrea Volpato's profile, CC BY-SA 4.0) and at the 500T print filtration. Only its halation
strength is new: the red / green / blue totals of the ring halo in include/spektrafilm/HalationRing.h (LlEeOo-Z's
model, FilmWeave / Spektra-DavinciOFX-Win, GPL-3.0-or-later). Run from the repository root; does nothing if it is there.
"""
import re
from pathlib import Path

GENERATED = Path("native/spektrafilm/generated")
CURVES, COUNTS = GENERATED / "SpektraGeneratedProfileCurves.cpp", GENERATED / "SpektraGeneratedProfileCounts.h"
BASE, NAME, LABEL = "kodak_vision3_500t", "cinestill_800t", "CineStill 800T"


def main() -> None:
    text, counts = CURVES.read_text(), COUNTS.read_text()
    if f'"{NAME}"' in text:
        return
    films = int(re.search(r"kSpektraFilmCount = (\d+)u", counts).group(1))
    papers = int(re.search(r"kSpektraPaperCount = (\d+)u", counts).group(1))
    start = text.index("constexpr ProfileCurveSet film_profiles[] = {")
    end = text.index("\n};", start)
    rows = [line for line in text[start:end].split("\n") if line.startswith('  {"')]
    base = next(i for i, line in enumerate(rows) if f'"{BASE}"' in line)
    assert len(rows) == films
    prefix = f"film_{films}_{NAME}"
    entry = rows[base].replace(f'"{BASE}", "Kodak Vision3 500T"', f'"{NAME}", "{LABEL}"')
    entry = entry.replace(f"film_{base}_{BASE}_halation_strength", f"{prefix}_halation_strength")
    assert LABEL in entry and prefix in entry
    strength = f"alignas(16) constexpr float {prefix}_halation_strength[] = {{\n  0.3f, 0.03f, 0.003f,\n}};\n\n"
    text = text[:start] + strength + text[start:end].rstrip(",\n") + ",\n" + entry.rstrip(",") + ",\n" + text[end:]
    # One more film in each paper's row of the per-pair tables: the base film's own numbers.
    for table, lead in (("neutral_print_filters", 0), ("academy_printer_density_neutral_offsets", 0),
                        ("academy_printer_density_data", 81 * 3)):
        begin = text.index(f"constexpr float {table}[] = {{") + len(f"constexpr float {table}[] = {{")
        stop = text.index("};", begin)
        values = re.findall(r"[-+\d.e]+f", text[begin:stop])
        assert len(values) == lead + papers * films * 3, table
        out = values[:lead]
        for paper in range(papers):
            row = values[lead + paper * films * 3: lead + (paper + 1) * films * 3]
            out += row + row[base * 3: base * 3 + 3]
        lines = ["  " + ", ".join(out[i:i + 6]) + "," for i in range(0, len(out), 6)]
        text = text[:begin] + "\n" + "\n".join(lines) + "\n" + text[stop:]
    CURVES.write_text(text)
    COUNTS.write_text(counts.replace(f"kSpektraFilmCount = {films}u", f"kSpektraFilmCount = {films + 1}u"))


if __name__ == "__main__":
    main()

"""Fail when lftest's report is worse than the numbers below. Lower them when the engine gets better.

python tests/check_words.py <report.txt>      (lftest run with -nodict -ctx on all the word lists)
"""
import re
import sys

# rows: the language that was meant, columns: the layout it was typed in (English, Russian, Hebrew)
LIMITS = [(0, 3, 4), (2, 0, 7), (19, 16, 1)]

text = open(sys.argv[1], encoding="utf-8-sig").read()
rows = re.findall(r"^  (\d):((?:\s+\d+/\d+)+)\s*$", text, re.M)
bad = []
if len(rows) != len(LIMITS):
    bad.append(f"expected {len(LIMITS)} layouts, the report has {len(rows)}")
for (row, cells), limits in zip(rows, LIMITS):
    for col, (cell, limit) in enumerate(zip(cells.split(), limits)):
        wrong, total = map(int, cell.split("/"))
        if not total or wrong > limit:
            bad.append(f"layout {row} typed in {col}: {wrong} of {total} wrong, {limit} allowed")
if not re.search(r"never-switch words: 0/[1-9]", text):
    bad.append("a word that must never switch was switched, or none were tested")
print("\n".join(bad) or "no worse than before")
sys.exit(bool(bad))

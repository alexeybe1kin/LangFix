"""Used in CI: fail when the two test reports are worse than they were.

python tests/check_reports.py <lftest report> <e2e report>

The lftest report comes from a run with -nodict -ctx on all the word lists. Lower LIMITS when the engine gets better.
"""
import re
import sys

# rows: the language that was meant, columns: the layout it was typed in (English, Russian, Hebrew)
LIMITS = [(0, 3, 4), (2, 0, 7), (19, 16, 1)]

# GitHub's Windows has no Hebrew spellchecker. Without it this case reads "ghbdtn" as a Hebrew word.
# On a PC that has it, e2e.exe must pass every case.
NEEDS_HEBREW_SPELLCHECKER = "Russian switched off: stays"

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

typing = open(sys.argv[2], encoding="utf-8-sig").read()
done = re.search(r"^(\d+)/34 passed", typing, re.M)
failed = re.findall(r"^FAIL\s+(.+?)\s+got ", typing, re.M)
if not done or int(done[1]) + len(failed) != 34:
    bad.append("the typing test did not run all its 34 cases")
for case in failed:
    if case == NEEDS_HEBREW_SPELLCHECKER:
        print(f"not counted, needs the Hebrew spellchecker: {case}")
    else:
        bad.append(f"typing: {case}")
print("\n".join(bad) or "no worse than before")
sys.exit(bool(bad))

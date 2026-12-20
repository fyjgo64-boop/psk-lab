"""Bundle the exact TeX inputs, including vector charts, for offline study."""
from pathlib import Path
import re
import sys
from zipfile import ZIP_DEFLATED, ZipFile

work = Path(sys.argv[1])
source = Path(__file__).resolve().parent
archive = work / "PSK_Lab_全工程原理与答辩_XeLaTeX.zip"
parts = sorted(source.glob("*.tex"))
chapters = "\n".join(p.read_text(encoding="utf-8") for p in parts)
figures = sorted(set(re.findall(r"\{([a-z0-9-]+\.(?:png|pdf))\}", chapters)))
assert len(figures) >= 20
with ZipFile(archive, "w", compression=ZIP_DEFLATED) as package:
    for part in parts:
        package.write(part, part.name)
    for fig in figures + ["profiles.tex"]:
        package.write(work / "plots" / fig, "plots/" + fig)
    package.write(source / "loss-window.csv", "loss-window.csv")
    package.write(source / "README.md", "README.md")
with ZipFile(archive) as package:
    assert package.testzip() is None
    print(f"{len(parts)} TeX files, {len(figures)} illustrations. {archive}")

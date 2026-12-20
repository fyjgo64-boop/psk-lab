"""Check topic pagination, embedded links, important evidence, and every rendered page."""
from pathlib import Path
import sys
from urllib.parse import unquote

import pymupdf as pdf

root = Path(__file__).resolve().parents[2]
target = Path(sys.argv[1])
prefix = "https://github.com/fyjgo64-boop/psk-lab/blob/2a6fe56ce4ca3c43c79a1319ab25d0d1e3f3d896/"
with pdf.open(target) as doc:
    toc = doc.get_toc()
    assert [row[2] for row in toc if row[0] == 2] == list(range(2, len(doc)+1)), "One topic per page"
    assert len([row for row in toc if row[0] == 1]) == 8
    assert len(doc) == 54
    full = ""
    internal = external = 0
    for number, page in enumerate(doc, 1):
        text = page.get_text()
        full += "".join(text.split())
        assert len(text) >= 200 and "\ufffd" not in text and "??" not in text, number
        for r in page.get_text("blocks"):
            assert r[0] >= 26 and r[2] <= page.rect.width - 26, (number, r[:4])
            assert r[1] >= 12 and r[3] < page.rect.height - 12, (number, r[:4])
        for link in page.get_links():
            if "uri" in link:
                uri = link["uri"]
                assert uri.startswith(prefix), uri
                assert (root / unquote(uri[len(prefix):])).is_file(), (number, uri)
                external += 1
            else:
                assert 0 <= link["page"] < len(doc), link
                internal += 1
        raster = page.get_pixmap(matrix=pdf.Matrix(1.25, 1.25), alpha=False)
        assert not raster.is_unicolor, number
    for fact in ["3199", "0.674647", "854705", "9295", "409645", "4.653732", "120.007",
                 "相干判决", "自动", "码间串扰", "卷积", "码率", "导频", "重锁", "过零抖动"]:
        assert fact in full, fact
    assert internal >= 150 and external >= 50
    print(f"{len(doc)} rendered pages, {len(toc)} bookmarks, {internal} internal links,"
          f" {external} repository links, {len(full)} non-space characters")

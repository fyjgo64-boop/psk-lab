"""Build the illustrated PSK Lab user manual from the adjacent Markdown and measured CSVs."""
import csv
import itertools
import os
from functools import lru_cache
from pathlib import Path
import re

from PIL import Image
from reportlab.lib.colors import HexColor
from reportlab.lib.pagesizes import A4
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen.canvas import Canvas

HERE = Path(__file__).resolve().parent
OUT = HERE.parents[1] / "output/pdf/PSK_Lab_使用说明书.pdf"
FONTS = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts"
for face, file in (("R", "msyh.ttc"), ("B", "msyhbd.ttc"), ("S", "segoeui.ttf")):
    pdfmetrics.registerFont(TTFont(face, str(FONTS / file), subfontIndex=0))

W, H = A4
M = 42
L = W - 2 * M
DARK = "#0C2033"
INK = "#152D42"
TEXT = "#243D52"
MUTED = "#466074"
SUBTLE = "#D4E2E8"
WASH = "#F0F5F8"
TEAL = "#006E68"
MINT = "#42E1C6"
BLUE = "#205FAD"
AMBER = "#AC530F"
WHITE = "#FFFFFF"


def manuscript():
    raw = (HERE / "README.md").read_text(encoding="utf-8").split("\n---\n")[0]
    pages = {}
    for chapter in raw.split("\n## ")[1:]:
        section, *entries = chapter.strip().split("\n### ")
        for entry in entries:
            title, intro, *body, tip = entry.strip().split("\n\n")
            assert tip.startswith("> "), title
            pages[len(pages) + 3] = (section.strip(), title, intro, body, tip[2:])
    assert len(pages) == 28
    return pages


PAGES = manuscript()
with (HERE / "sample-3199.csv").open(encoding="utf-8") as samples:
    WAVE = [[float(x) for x in r] for r in list(csv.reader(samples))[1:]]
assert len(WAVE) == 640
SPECTRA = {}
with (HERE / "spectrum-3199.csv").open(encoding="utf-8") as spectra:
    for model, freq, value in list(csv.reader(spectra))[1:]:
        SPECTRA.setdefault(model, []).append((float(freq), float(value)))


@lru_cache(None)
def width(s, face, size):
    return pdfmetrics.stringWidth(s, face, size)


def fills(x, y, w, h, color):
    pdf.setFillColor(HexColor(color))
    pdf.rect(x, H - y - h, w, h, stroke=0, fill=1)


def line(x, y, x2, y2, color=SUBTLE, thick=.65):
    pdf.setStrokeColor(HexColor(color))
    pdf.setLineWidth(thick)
    pdf.line(x, H - y, x2, H - y2)


def curve(points, color, thick=1):
    path = pdf.beginPath()
    for i, (x, y) in enumerate(points):
        (path.moveTo if i == 0 else path.lineTo)(x, H - y)
    pdf.setStrokeColor(HexColor(color))
    pdf.setLineWidth(thick)
    pdf.drawPath(path, stroke=1, fill=0)


def dot(x, y, radius, color):
    pdf.setFillColor(HexColor(color))
    pdf.circle(x, H - y, radius, fill=1, stroke=0)


def label(x, y, s, size=10, face="R", color=TEXT, align="left"):
    # Top-relative em box. Use Segoe UI for the two scientific script digits missing in YaHei.
    runs = [(f, "".join(run)) for f, run in itertools.groupby(
        s, key=lambda ch: "S" if ch in "⁹₀" else face)]
    length = sum(width(a, f, size) for f, a in runs)
    x -= length * {"right": 1, "center": .5, "left": 0}[align]
    assert x >= -0.1 and x + length <= W + .1, (s, x, length)
    pdf.setFillColor(HexColor(color))
    for f, a in runs:
        glyphs = pdfmetrics.getFont(f).face.charToGlyph
        assert all(glyphs.get(ord(k)) for k in a), (a, [k for k in a if not glyphs.get(ord(k))])
        pdf.setFont(f, size)
        pdf.drawString(x, H - y - .87 * size, a)
        x += width(a, f, size)


def link(x, y, w, h, target):
    pdf.linkRect("", "p%d" % target, (x, H - y - h, x + w, H - y), thickness=0)


def wrap(s, within, size, face):
    """Keep interface abbreviations and numbers intact, and respect Chinese punctuation."""
    tokens = []
    for index, part in enumerate(s.split("**")):
        font = "B" if index % 2 else face
        for item in re.findall(r"https?://[\w./-]+|[−+]?[0-9A-Za-z⁹₀]+(?:[.+/_×-][A-Za-z0-9₀]+)*%?|.", part):
            tokens.append((font, item, sum(width(v, "S" if v in "⁹₀" else font, size) for v in item)))
    rows = []
    pending = []
    for token in tokens:
        if token[1] == " " and not pending:
            continue
        pending.append(token)
        if sum(t[2] for t in pending) > within:
            stop = len(pending) - 1
            while stop > 1 and (pending[stop][1] in "，、。；：！？」）】％°）”》…/" or
                                pending[stop-1][1] in "「（【《“"):
                stop -= 1
            assert stop > 0, (s, within, token)
            rows.append(pending[:stop])
            pending = pending[stop:]
            while pending and pending[0][1] == " ":
                pending.pop(0)
    if pending:
        rows.append(pending)
    return rows


def para(x, y, s, within, size, leading, draw, face="R", color=TEXT):
    for row in wrap(s, within, size, face):
        if draw:
            xx = x
            for f, run in itertools.groupby(row, key=lambda t: t[0]):
                chars = list(run)
                value = "".join(c[1] for c in chars)
                label(xx, y, value, size, f, TEAL if face == "R" and f == "B" else color)
                xx += sum(c[2] for c in chars)
            assert xx <= x + within + .05, (s, xx - x - within)
        y += leading
    return y


def logo(x, y, light=False):
    color = MINT if light else TEAL
    curve([(x, y+8), (x+4, y+8), (x+7, y+1), (x+12, y+15),
           (x+15, y+8), (x+19, y+8)], color, 1.7)


def cover():
    pdf.bookmarkPage("p1")
    fills(0, 0, W, H, DARK)
    logo(M, 43, True)
    label(M+30, 44, "数字通信系统仿真平台", 13, "B", WHITE)
    label(W-M, 46, "WINDOWS     /     1.3.1", 10, "B", MINT, "right")
    line(M, 82, W-M, 82, "#315164")
    label(M-3, 130, "PSK Lab", 62, "B", WHITE)
    label(M-1, 210, "使用说明书", 37, "B", WHITE)
    label(M, 282, "从发送 3199 到复查一次音视频收发", 16, "R", MINT)
    label(M, 394, "BPSK     /     1 kHz     /     200 Baud", 10.5, "B", "#CBDBE4")
    label(W-M, 394, "640 个采样点     ·     80 ms", 10.5, "R", "#CBDBE4", "right")
    for i in range(17):
        x = M + i * L/16
        line(x, 423, x, 628, "#456072" if i%4 == 0 else "#213F53")
        if i % 4 == 0:
            label(x, 639, str(5*i), 9, "R", "#A4BAC8", "center")
        if i < 16:
            label(x+L/32, 435, str(int(WAVE[40*i][1]>0)), 11, "B", MINT, "center")
    for j in range(5):
        line(M, 463+40*j, W-M, 463+40*j, "#375466" if j==2 else "#213F53")
    curve([(M+n*L/640, 543-63*c) for n, s, c, d, g in WAVE], MINT, 1.15)
    label(M, 675, "发送端   c   /   实测调制波形", 10, "R", "#B7CCD8")
    label(W-M, 675, "时间   /   ms", 10, "R", "#B7CCD8", "right")
    line(M, 753, W-M, 753, "#315164")
    label(M, 769, "操作步骤     /     仪器读数     /     复现与排障", 11, "B", WHITE)
    label(W-M, 769, "2026 年 12 月", 11, "R", "#B7CCD8", "right")
    link(0, 0, W, H, 2)
    pdf.showPage()


def footer(num):
    line(M, H-54, W-M, H-54)
    label(M, H-40, "PSK Lab   1.3.1    /    Windows 桌面版", 9, "R", MUTED)
    if num > 2:
        label(W-M-52, H-40, "返回目录", 9.2, "B", TEAL, "right")
        link(W-M-110, H-52, 63, 31, 2)
    label(W-M, H-41, f"{num:02}  /  {max(PAGES)}", 9.4, "B", INK, "right")


def contents():
    pdf.bookmarkPage("p2")
    pdf.addOutlineEntry("使用说明书 · 目录", "p2")
    logo(M, 29)
    label(M+27, 31, "PSK Lab     /     使用说明书", 10.5, "B", INK)
    label(W-M, 31, "程序版本 1.3.1    ·    344bd6a", 9.5, "R", MUTED, "right")
    line(M, 58, W-M, 58)
    label(M, 76, "目录", 26, "B", DARK)
    label(M, 120, "单击标题跳转，正文右下角可返回本页。第一次操作建议从第 4 页开始。", 11, "R", MUTED)
    for col, group in enumerate((range(3, 17), range(17, 31))):
        dx = (L-30)/2
        x, y = M + (dx+30)*col, 163
        last = ""
        for num in group:
            section, title = PAGES[num][:2]
            if last != section:
                code, name = section.split()
                label(x, y, code, 13.2, "B", TEAL)
                label(x+26, y, name, 13.2, "B", DARK)
                y += 26
                line(x, y, x+dx, y, TEAL, 1.05)
                y += 8
                last = section
            assert width(title, "R", 10.7) < dx-20, title
            label(x, y, title, 10.7)
            label(x+dx, y, "%02d" % num, 10.3, "B", TEAL, "right")
            link(x-2, y-4, dx+4, 24, num)
            y += 25
            if num < max(group) and PAGES[num+1][0] != section:
                y += 16
    fills(M, 677, L, 78, "#E7F5F2")
    label(M+14, 691, "快速查找", 11.4, "B", TEAL)
    for idx, (text, num) in enumerate((("发送文件", 11), ("接入直播", 15), ("锁相环", 19), ("查卡顿", 28))):
        x = M+14 + idx*123
        label(x, 720, f"{text}    →    {num}", 10.3, "B", INK)
        link(x-4, 712, 102, 27, num)
    footer(2)
    pdf.showPage()

def charts(kind, y, h):
    fills(M, y, L, h, "#F3F7FA")
    if kind in ("samples", "spectra"):
        samples = kind == "samples"
        xmax = 80 if samples else 1300
        xmin = 0 if samples else 700
        steps = 8 if samples else 6
        height = (h-39) / (4 if samples else 3)
        l, r = M+92, W-M-18
        def xpos(f):
            return l+(f-xmin)*(r-l)/(xmax-xmin)
        label(M+12, y+7, "节点  /  幅度" if samples else "模型  /  纵轴上限", 8.4, "B", MUTED)
        label(r, y+7, "时间  /  ms" if samples else "频率  /  Hz", 8.4, "B", MUTED, "right")
        for j in range(steps+1):
            tick = int(xmin + j*(xmax-xmin)/steps)
            line(xpos(tick), y+21, xpos(tick), y+h-19)
            label(xpos(tick), y+h-14, str(tick), 8.2, "R", MUTED, "center")
        if samples:
            for j, (text, limit, color) in enumerate([
                ("s   数字基带", 1.2, TEAL), ("c   PSK 调制", 1.2, BLUE),
                ("d   信道输出", 3.1, AMBER), ("g   低通 I 路", 1.5, TEAL)]):
                cy = y + 21 + height*(j+.5)
                label(M+12, cy-12, text, 9, "B", color)
                label(M+12, cy+1, "±%.1f" % limit, 8.4, "R", MUTED)
                line(l, cy, r, cy, "#A3B9C7")
                pts = [(xpos(row[0]/8), cy-row[j+1]*height*.43/limit) for row in WAVE]
                curve(pts, color, .7 if j==2 else 1)
        else:
            for j, (name, model, limit, unit, color) in enumerate([
                ("单帧 FFT", "finite_frame_fft", .3, "0.30", BLUE),
                ("周期延拓", "periodic_extension", .3, "0.30", AMBER),
                ("随机码 PSD", "equiprobable_bpsk", .0013, "0.0013 / Hz", TEAL)]):
                bot = y+19+height*(j+1)
                label(M+12, bot-height*.64, name, 9, "B", color)
                label(M+12, bot-height*.64+13, unit, 8.3, "R", MUTED)
                line(l, bot, r, bot, "#91ABB9")
                pts = [(xpos(f), bot-value/limit*(height-10)) for f, value in SPECTRA[model]]
                if j == 2:
                    curve(pts, color, 1.25)
                else:
                    for x, t in pts:
                        if j == 1:
                            line(x, bot, x, t, AMBER, .75)
                        dot(x, t, 1.15 if j==0 else 1.35, color)
    elif kind == "allocation":
        label(M+12, y+9, "自适应 OFDM   /   已扣移动余量的子载波 SNR", 9.5, "B", INK)
        step = (L-24)/6
        for j, (text, bound, bits) in enumerate(zip(
                ["BPSK", "QPSK", "8PSK", "16QAM", "64QAM", "256QAM"],
                ["< 13", "13 至 < 18", "18 至 < 23", "23 至 < 30", "30 至 < 37", "≥ 37"],
                [1, 2, 3, 4, 6, 8])):
            x = M+12+step*j
            fills(x, y+29, step-1, 24, ["#294B66", "#285779", "#205F82", "#12667A", TEAL, "#00534E"][j])
            label(x+step/2, y+35, text, 10, "B", WHITE, "center")
            label(x+step/2, y+60, bound+" dB", 8.6, "R", TEXT, "center")
            label(x+step/2, y+75, f"{bits} 位", 9, "B", TEAL, "center")
    elif kind == "segments":
        label(M+12, y+8, "按原片时间定位   /   分段示意", 9.3, "B", INK)
        x = M+83
        for j, name in enumerate(("原片", "接收片")):
            label(M+12, y+33+29*j, name, 9.3, "B", MUTED)
        right = L-98
        for pos, frac, offset, caption, bg, fg in [
                (0, 1, 0, "0 至 30 秒，完整源片", BLUE, WHITE),
                (0, .4, 1, "片段 A   0 至 12 秒", TEAL, WHITE),
                (.4, .2, 1, "无接收片", "#FCE7CE", AMBER),
                (.6, .4, 1, "片段 B   18 至 30 秒", TEAL, WHITE)]:
            fills(x+pos*right, y+27+29*offset, frac*right-1, 23, bg)
            label(x+(pos+frac/2)*right, y+33+29*offset, caption, 9.3, "B", fg, "center")
    else:
        backlog = kind == "backlog"
        caption = "示例   /   平均速率差 1367 kbit/s" if backlog else "射频 2400 MHz   /   最大多普勒频移"
        label(M+12, y+8, caption, 9.5, "B", INK)
        data = ([("视频目标", 1, "8000 kbit/s"), ("已交付净速率", 6633/8000, "6633 kbit/s")] if backlog
                else [("3 km/h", 1/12, "6.67 Hz"), ("36 km/h", 1, "80.06 Hz")])
        for j, (text, frac, value) in enumerate(data):
            cy = y+30+23*j
            label(M+12, cy+1, text, 9, "B", TEXT)
            fills(M+98, cy, L-206, 13, "#DCE8EF")
            fills(M+98, cy, (L-206)*frac, 13, AMBER if backlog and j==0 else TEAL)
            label(W-M-12, cy+1, value, 9, "B", INK, "right")


# Coordinates refer to original screen pixels. Clip only at display time to keep source PNGs intact.
CROP = {
    5: (0, 0, 1430, 70), 7: (294, 220, 1420, 848),
    9: (294, 78, 1420, 592), 11: (294, 78, 1420, 455), 12: (294, 78, 1420, 475),
    17: (294, 220, 1420, 848), 18: (17, 193, 1024, 765),
    19: (18, 199, 1024, 759), 20: (223, 210, 816, 762),
    21: (16, 148, 1025, 728), 22: (16, 148, 1025, 728),
    23: (304, 344, 1411, 426), 24: (10, 78, 1420, 508),
}
MAX_HEIGHT = {4: 339, 18: 295, 19: 285, 20: 329, 21: 312, 22: 312, 26: 330, 28: 221}
PLOT_HEIGHT = {"samples": 208, "spectra": 218, "allocation": 94, "backlog": 78,
               "segments": 90, "doppler": 78}
COLUMNS = {
    3: [30,70], 5: [27,52,21], 6: [23,29,48], 8: [23,31,46], 10: [26,39,35],
    12: [30,37,33], 13: [26,38,36], 14: [31,30,39], 15: [28,25,47],
    16: [33,67], 19: [30,70], 25: [19,48,33], 27: [20,37,43], 29: [28,57,15],
    30: [40,36,24],
}


@lru_cache(None)
def image_size(file):
    with Image.open(file) as img:
        return img.size


def screenshot(num, y, block, scale, draw):
    caption, path = re.fullmatch(r"!\[(.+)\]\((.+)\)", block).groups()
    filename = (HERE / path).resolve()
    iw, ih = image_size(filename)
    left, top, right, bottom = CROP.get(num, (0, 0, iw, ih))
    assert 0 <= left < right <= iw and 0 <= top < bottom <= ih
    factor = min(L/(right-left), MAX_HEIGHT.get(num, 290)*scale/(bottom-top))
    w, h = (right-left)*factor, (bottom-top)*factor
    if draw:
        pdf.saveState()
        clip = pdf.beginPath()
        clip.rect((W-w)/2, H-y-h, w, h)
        pdf.clipPath(clip, stroke=0)
        pdf.drawImage(str(filename), (W-w)/2 - left*factor, H-y-(ih-top)*factor, iw*factor, ih*factor)
        pdf.restoreState()
        line(M, y+h+13, M+15, y+h+13, TEAL, 1.6)
    return para(M+23, y+h+7, caption, L-23, 9.2, 14, draw, color=MUTED)


def table(num, y, s, font, spacing, draw):
    cols = [L * val/100 for val in COLUMNS[num]]
    rows = [[value.strip() for value in row.strip("|").split("|")] for row in s.splitlines()]
    rows.pop(1)
    for idx, row in enumerate(rows):
        assert len(row) == len(cols), row
        pad = 7.4 * spacing
        fs = font - (.7 if idx == 0 else .55)
        leading = fs * (1.36+.14*spacing)
        cells = [(v, "B" if not idx else "R", w) for v,w in zip(row,cols)]
        lines = max(len(wrap(v, w-16, fs, f)) for v,f,w in cells)
        h = lines*leading + 2*pad - .32*fs
        if draw:
            fills(M, y, L, h, INK if not idx else (WASH if idx%2 else WHITE))
            x = M
            for (value, face, w) in cells:
                color = WHITE if not idx else (TEAL if x == M else TEXT)
                para(x+8, y+pad, value, w-16, fs, leading, True, face, color)
                if x > M:
                    line(x, y+4, x, y+h-4, "#587484" if not idx else SUBTLE, .45)
                x += w
            if idx and num in (5,29):
                link(M, y, L, h, int(re.search(r"\d+", row[-1])[0]))
        y += h
    if draw:
        line(M, y, W-M, y, "#98B0BA")
    return y

def layout(num, fit, draw=False):
    section, title, intro, blocks, tip = PAGES[num]
    size = 10.3 + 1.6 * min(1, fit)
    spacing = .68 + .45 * fit
    gap = 13 * spacing
    leading = size * (1.44 + .16 * spacing)
    if draw:
        pdf.bookmarkPage(f"p{num}")
        if num==3 or PAGES[num-1][0] != section:
            pdf.addOutlineEntry(section, f"p{num}")
        pdf.addOutlineEntry(title, f"p{num}", level=1)
        logo(M, 28)
        label(M+27, 31, "PSK Lab", 10.3, "B", INK)
        label(W-M, 31, section, 10.5, "B", TEAL, "right")
        line(M, 58, W-M, 58)
        label(M, 73, title, 22, "B", DARK)
        footer(num)
    y = para(M, 111, intro, L, size+.25, leading, draw, color=MUTED)+gap*.75
    for block in blocks:
        if block.startswith("!["):
            y = screenshot(num, y, block, .78 + .22*min(1, fit), draw)
        elif block.startswith("<!-- plot"):
            kind = block.split()[2]
            h = PLOT_HEIGHT[kind]
            if kind in ("samples", "spectra"):
                h *= .81 + .21*fit
            if draw:
                charts(kind, y, h)
            y += h
        elif block.startswith("|"):
            y = table(num, y, block, size, spacing, draw)
        elif block.startswith("#### "):
            y += 2 * spacing
            if draw:
                label(M, y, block[5:], size+2.3, "B", TEAL)
            y += size+2.3 - 3*spacing
        elif re.match(r"^(- |\d+\. )", block):
            for i, row in enumerate(block.splitlines()):
                marker, msg = row.split(" ", 1)
                if i:
                    y += 7 * spacing
                if draw:
                    if marker == "-":
                        dot(M+5, y+size*.53, 2.2, TEAL)
                    else:
                        label(M, y, marker[:-1].zfill(2), size-.2, "B", TEAL)
                x = M+(17 if marker=="-" else 26)
                y = para(x, y, msg, W-M-x, size, leading, draw)
        else:
            y = para(M, y, block, L, size, leading, draw)
        y += gap
    note_size = min(10.6, size-.1)
    note_lead = note_size*1.54
    tip_height = len(wrap(tip, L-30, note_size, "R"))*note_lead+18
    tip_y = H-72-tip_height
    if draw:
        fills(M, tip_y, L, tip_height, "#E7F5F2")
        fills(M, tip_y, 2.7, tip_height, TEAL)
        para(M+15, tip_y+11, tip, L-30, note_size, note_lead, True, color="#184D49")
        pdf.showPage()
    return tip_y-y


def produce():
    global pdf
    OUT.parent.mkdir(parents=True, exist_ok=True)
    pdf = Canvas(str(OUT), pagesize=A4, pageCompression=1, invariant=1, initialFontName="R")
    pdf.setTitle("PSK Lab 数字通信系统仿真平台使用说明书")
    pdf.setAuthor("PSK Lab")
    pdf.setSubject("Windows 桌面版 1.3.1 · 操作步骤、仪器读数、复现与排障")
    pdf.setCreator("PSK Lab · docs/user-guide/build.py")
    cover()
    contents()
    for num in PAGES:
        # Shrink the complete page as a unit. An unreadable page should fail the build.
        choice = next((fit/20 for fit in range(30, -1, -1) if layout(num, fit/20) >= 0), None)
        if choice is None:
            raise ValueError(f"Page {num} exceeds its text area by {-layout(num, 0):.1f} pt")
        gap = layout(num, choice, True)
        print(f"{num:02d}   fit {choice:.2f}   free {gap:5.1f} pt   {PAGES[num][1]}")
    pdf.save()
    print(OUT)


if __name__ == "__main__":
    produce()

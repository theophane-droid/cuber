#!/usr/bin/env python3
"""Render the operator demo GIFs from the captured transcripts.

Reads /tmp/gifdemo/v2.json (written by capture_transcripts.py - real runs)
and animates each scenario in a stylized terminal: slow operator typing,
streamed output, blank prompt blinking at the end. Output: demos/demo-*.gif
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO = Path("/home/theo/project/mbc")
TXN = json.loads(Path("/tmp/gifdemo/v2.json").read_text())
OUTDIR = REPO / "demos"

W = 960
PAD = 34
HEADER = 56
FS = 16
LH = 26
FONT = ImageFont.truetype("/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", FS)
FONT_T = ImageFont.truetype("/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", 14)

BG = (13, 17, 23)
BAR = (22, 27, 34)
TXT = (201, 217, 233)
DIM = (139, 148, 158)
WHITE = (230, 237, 243)
GREEN = (126, 231, 135)
RED = (255, 123, 114)
PURPLE = (210, 168, 255)
VIEWPORT = 14


def wrap(text, width=92):
    out = []
    while len(text) > width:
        out.append(text[:width])
        text = text[width:]
    out.append(text)
    return out


def line_color(t):
    s = t.strip()
    if s.startswith("[job") or s.startswith("[-> agent]") or s.startswith("[c2]") \
            or s.startswith("[agent]") or s.startswith("[ok]"):
        return DIM
    if s.startswith("#"):
        return (106, 115, 125)
    if "DENIED" in s or "failed" in s or "NXDOMAIN" in s or "missing" in s:
        return RED
    if "encrypted" in s or "ciphertext" in s.lower() or "scanner" in s.lower():
        return PURPLE
    if s.startswith("hook") or "restored" in s or s.startswith("job:"):
        return GREEN
    return TXT


class Term:
    def __init__(self, title):
        self.title = title
        self.lines = []      # (segments [(text,color)],)
        self.prompt = None
        self.cmdtext = ""
        self.cmd_len = 0
        self.cursor = True

    def height(self):
        return HEADER + 2 * PAD + VIEWPORT * LH

    def render(self):
        img = Image.new("RGB", (W, self.height()), BG)
        d = ImageDraw.Draw(img)
        d.rectangle([0, 0, W, HEADER], fill=BAR)
        for i, c in enumerate([(255, 95, 86), (255, 189, 46), (39, 201, 63)]):
            x = 24 + i * 30
            d.ellipse([x, HEADER // 2 - 7, x + 14, HEADER // 2 + 7], fill=c)
        tw = d.textlength(self.title, font=FONT_T)
        d.text(((W - tw) // 2, HEADER // 2 - 9), self.title, font=FONT_T, fill=DIM)

        shown = self.lines[-(VIEWPORT - 1):] if len(self.lines) >= VIEWPORT else self.lines
        y = HEADER + PAD - 12
        for segs in shown:
            x = PAD
            for text, color in segs:
                d.text((x, y), text, font=FONT, fill=color)
                x += d.textlength(text, font=FONT)
            y += LH
        if self.prompt is not None:
            x = PAD
            d.text((x, y), self.prompt, font=FONT, fill=GREEN)
            x += d.textlength(self.prompt, font=FONT)
            typed = self.cmdtext[: self.cmd_len]
            d.text((x, y), typed, font=FONT, fill=WHITE)
            x += d.textlength(typed, font=FONT)
            if self.cursor and self.cmd_len >= len(self.cmdtext):
                cw = d.textlength("n", font=FONT)
                d.rectangle([x, y + 2, x + cw, y + FS + 2], fill=GREEN)
        return img


def pseudo(code, cond):
    # not used: kept tiny on purpose
    raise NotImplementedError


def build_frames(sc):
    first_prompt = sc["events"][0].get("prompt", "$ ")
    title = ("mbc - taramis operator console"
             if "taramis" in first_prompt else "bash - mbc bytecode vm")
    term = Term(title)
    frames = []

    def snap(ms, cursor):
        term.cursor = cursor
        frames.append((term.render(), ms))

    term.prompt = first_prompt
    term.cmdtext = ""
    term.cmd_len = 0
    snap(900, True)          # opening: operator settles in

    for ev in sc["events"]:
        if ev["e"] == "cmd":
            # calm before the keystroke
            snap(650, False)
            term.prompt = ev.get("prompt", "$ ")
            term.cmdtext = ev["t"]
            term.cmd_len = 0
            while term.cmd_len < len(term.cmdtext):
                term.cursor = True
                term.cmd_len = min(len(term.cmdtext), term.cmd_len + 2)
                frames.append((term.render(), 60))   # measured typing
            term.cmd_len = len(term.cmdtext)
            snap(350, True)                          # review the line...
            term.lines.append([(term.prompt, GREEN)])
            for chunk in wrap(term.cmdtext):
                term.lines.append([(chunk, WHITE)])
            term.prompt = None
            snap(260, False)                         # enter
        else:
            t = ev["t"]
            for chunk in wrap(t):
                term.lines.append([(chunk, line_color(t))])
            frames.append((term.render(), 170))      # streamed output

    term.prompt = first_prompt
    term.cmdtext = ""
    term.cmd_len = 0
    for i in range(9):
        snap(480, i % 2 == 0)                        # 4.3 s of rest, blinking
    return frames


def encode(name, frames):
    out = OUTDIR / f"demo-{name}.gif"
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        entries = []
        for i, (img, ms) in enumerate(frames):
            p = td / f"f{i:04d}.png"
            img.save(p)
            entries.append(f"file '{p}'\nduration {ms/1000.0:.3f}")
        entries.append(f"file '{td}/f{len(frames)-1:04d}.png'")
        (td / "list.txt").write_text("\n".join(entries))
        r = subprocess.run(
            ["env", "-u", "LD_LIBRARY_PATH", "ffmpeg", "-y", "-loglevel", "error",
             "-f", "concat", "-safe", "0", "-i", str(td / "list.txt"),
             "-vf", ("split[s0][s1];[s0]palettegen=max_colors=160:stats_mode=diff[p];"
                     "[s1][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle"),
             "-loop", "0", str(out)],
            capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stderr[:1500])
            sys.exit(1)
    print(f"  demo-{name}.gif  frames={len(frames)} size={out.stat().st_size//1024} kB")


def main():
    only = sys.argv[1:] or list(TXN)
    for name in only:
        print(f"[render] {name}: {TXN[name]['title']}")
        encode(name, build_frames(TXN[name]))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Render terminal-style demo GIFs from captured transcripts
(/tmp/gifdemo/transcripts.json). Output: demos/candidates/demo-*.gif
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

REPO = Path("/home/theo/project/mbc")
TXN = json.loads(Path("/tmp/gifdemo/transcripts.json").read_text())
OUTDIR = REPO / "demos" / "candidates"
OUTDIR.mkdir(parents=True, exist_ok=True)

W = 960
PAD = 34
HEADER = 56
FONT_PATH = "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf"
FONT_BOLD = "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf"
FS = 17
LH = 27
FONT = ImageFont.truetype(FONT_PATH, FS)
FONT_T = ImageFont.truetype(FONT_PATH, 14)
FONT_B = ImageFont.truetype(FONT_BOLD, FS)

# palette (github dark-ish)
BG = (13, 17, 23)          # #0d1117
BAR = (22, 27, 34)         # #161b22
TXT = (201, 217, 233)      # #c9d1d9
DIM = (139, 148, 158)      # #8b949e
WHITE = (230, 237, 243)    # #e6edf3
GREEN = (126, 231, 135)    # #7ee787
RED = (255, 123, 114)      # #ff7b72
PURPLE = (210, 168, 255)   # #d2a8ff
BLUE = (88, 166, 255)      # #58a6ff

VIEWPORT = 13  # text lines visible


def wrap(text, width=86):
    out = []
    while len(text) > width:
        out.append(text[:width])
        text = text[width:]
    out.append(text)
    return out


def line_color(t):
    s = t.strip()
    if s.startswith("[job") or s.startswith("[-> agent]") or s.startswith("[c2]"):
        return DIM
    if "DENIED" in s or "bad " in s:
        return RED
    if "ciphertext" in s or "scanner view" in s or "encrypted" in s.lower():
        return PURPLE
    if "restored" in s or "plaintext" in s.lower() or s.startswith("hook:"):
        return GREEN
    return TXT


class Term:
    def __init__(self, title):
        self.title = title
        self.lines = []          # (segments: [(text, color)], is_cmd)
        self.cmd_line = None     # index of line currently being typed
        self.cmd_len = 0
        self.prompt = ""
        self.cmdtext = ""
        self.cursor_visible = True

    def height(self):
        return HEADER + 2 * PAD + VIEWPORT * LH

    def _header(self, d):
        d.rectangle([0, 0, W, HEADER], fill=BAR)
        for i, c in enumerate([(255, 95, 86), (255, 189, 46), (39, 201, 63)]):
            x = 24 + i * 30
            d.ellipse([x, HEADER // 2 - 7, x + 14, HEADER // 2 + 7], fill=c)
        t = self.title
        tw = d.textlength(t, font=FONT_T)
        d.text(((W - tw) // 2, HEADER // 2 - 9), t, font=FONT_T, fill=DIM)

    def render(self):
        img = Image.new("RGB", (W, self.height()), BG)
        d = ImageDraw.Draw(img)
        self._header(d)
        shown = self.lines[-(VIEWPORT - 1):] if len(self.lines) >= VIEWPORT else self.lines
        # one spare slot for the pending prompt/cursor line
        y = HEADER + PAD - 12
        for segs, is_cmd in shown:
            x = PAD
            for text, color in segs:
                d.text((x, y), text, font=FONT_B if False else FONT, fill=color)
                x += d.textlength(text, font=FONT)
            y += LH
        # current input line (prompt + typed text + cursor)
        if self.prompt is not None:
            x = PAD
            d.text((x, y), self.prompt, font=FONT, fill=GREEN)
            x += d.textlength(self.prompt, font=FONT)
            typed = self.cmdtext[: self.cmd_len]
            d.text((x, y), typed, font=FONT, fill=WHITE)
            x += d.textlength(typed, font=FONT)
            if self.cursor_visible and (self.cmd_len >= len(self.cmdtext) or True):
                if self.cmd_len < len(self.cmdtext):
                    pass
                else:
                    cw = d.textlength("n", font=FONT)
                    if self.cursor_visible:
                        d.rectangle([x, y + 2, x + cw, y + FS + 2], fill=GREEN)
        return img


def build_frames(scenario):
    title_map = {
        "taramis": "mbc — taramis operator console",
        "bash": "bash — mbc bytecode VM",
    }
    prompt0 = scenario["events"][0].get("prompt", "$ ")
    title = title_map["taramis"] if "taramis" in prompt0 else title_map["bash"]
    term = Term(title)
    frames = []  # (pil_image, duration_ms)

    def snap(ms, cursor=None):
        if cursor is not None:
            term.cursor_visible = cursor
        else:
            term.cursor_visible = (len(frames) // 3) % 2 == 0
        frames.append((term.render(), ms))

    # initial idle moment
    term.prompt = prompt0
    term.cmdtext = ""
    snap(700, True)

    for ev in scenario["events"]:
        if ev["e"] == "cmd":
            term.prompt = ev.get("prompt", "$ ")
            term.cmdtext = ev["t"]
            term.cmd_len = 0
            n = len(ev["t"])
            step = max(1, n // 34)
            while term.cmd_len < n:
                # cursor on while typing
                term.cursor_visible = True
                term.cmd_len = min(n, term.cmd_len + 2)
                frames.append((term.render(), 45))
            term.cmd_len = n
            snap(220, True)
            # enter: commit the command line
            term.lines.append(([(term.prompt, GREEN)], True))
            for chunk in wrap(term.cmdtext):
                term.lines.append(([(chunk, WHITE)], True))
            term.prompt = None
            term.cmdtext = ""
            term.cmd_len = 0
            snap(160, False)
        else:
            t = ev["t"]
            for chunk in wrap(t):
                term.lines.append(([(chunk, line_color(t))], False))
            frames.append((term.render(), 110))

    term.prompt = prompt_style(scenario)
    term.cmdtext = ""
    term.cmd_len = 0
    for i in range(6):
        snap(420, i % 2 == 0)
    return frames


def prompt_style(scenario):
    evs = scenario["events"]
    return evs[-1].get("prompt", "$ ")


def encode(name, frames):
    out = OUTDIR / f"demo-{name}.gif"
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        concat = td / "list.txt"
        entries = []
        for i, (img, ms) in enumerate(frames):
            p = td / f"f{i:04d}.png"
            img.save(p)
            entries.append(f"file '{p}'\nduration {ms/1000.0:.3f}")
        concat.write_text("\n".join(entries) + f"\nfile '{td}/f{len(frames)-1:04d}.png'\n")
        r = subprocess.run(
            ["env", "-u", "LD_LIBRARY_PATH", "ffmpeg", "-y", "-loglevel", "error",
             "-f", "concat", "-safe", "0", "-i", str(concat),
             "-vf", ("split[s0][s1];[s0]palettegen=max_colors=160:stats_mode=diff[p];"
                     "[s1][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle"),
             "-loop", "0", str(out)],
            capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stderr[:2000])
            sys.exit(1)
    sz = out.stat().st_size / 1024
    print(f"  {out.name:28s} frames={len(frames):4d} size={sz:8.0f} kB")


def main():
    only = sys.argv[1:] or list(TXN)
    for name in only:
        sc = TXN[name]
        print(f"[render] {name}: {sc['title']}")
        frames = build_frames(sc)
        encode(name, frames)


if __name__ == "__main__":
    main()

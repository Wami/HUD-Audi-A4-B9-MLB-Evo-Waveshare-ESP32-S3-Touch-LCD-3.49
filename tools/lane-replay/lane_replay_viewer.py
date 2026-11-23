#!/usr/bin/env python3
"""Lane replay viewer: watch a recorded lane run the way the HUD saw it.

Left  — the lane panel rebuilt from the groups inside the recorded BLE frame,
        using the same masks and the same direction table as the firmware.
Right — the Navigator's own screen frame for the same moment.
Below — a timeline with the sample state, plus a labelling mode that writes
        expected.json and a compare mode that diffs actual against it.

Python 3 + Tkinter only; no third-party packages.

    python3 lane_replay_viewer.py artifacts/lane-run/20261122-180000
"""

import bisect
import json
import os
import re
import sys

try:
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    TK_AVAILABLE = True
except ImportError:      # headless hosts still run --self-check
    tk = None
    filedialog = messagebox = ttk = None
    TK_AVAILABLE = False

# Direction bits as the firmware decodes them (nav_proto_generated.h).
DIR_BITS = (
    (0x01, "↑"),
    (0x02, "↗"),   # right 45 kept separate below; bit 1 is unused by the table
    (0x04, "←"),
    (0x10, "⤵"),
    (0x20, "↗"),
    (0x40, "→"),
)

KIND_LABEL = {0: "", 1: "А", 2: "Т", 3: "Тб", 4: "Такси"}

GROUP_G0_SESSION = 0x01
GROUP_G1_MANEUVER = 0x02
GROUP_G2_LANES = 0x03
GROUP_G12_LANES_V2 = 0x0D
GROUP_G15_LANES_NEXT = 0x10

STALE_MS = 3000
CLEAR_MS = 15000


def mask_text(mask, kind):
    """Same symbols the HUD draws for one cell; kind becomes a badge."""
    parts = []
    for bit, glyph in DIR_BITS:
        if mask & bit:
            parts.append(glyph)
    if not parts and kind:
        parts.append("↑")          # kind without a direction draws as straight
    badge = KIND_LABEL.get(kind, "")
    if badge:
        parts.append(badge)
    return "".join(parts) or "·"


def parse_frame(hex_text):
    """Pulls the groups out of one recorded frame: lanes, next lanes, maneuver."""
    out = {"groups": [], "lanes": None, "next": None, "maneuver": None, "session": None}
    try:
        raw = bytes.fromhex(hex_text)
    except ValueError:
        return out
    if len(raw) < 13:
        return out
    i, end = 8, len(raw) - 2
    while i + 2 <= end:
        group, glen = raw[i], raw[i + 1]
        if i + 2 + glen > end:
            break
        value = raw[i + 2:i + 2 + glen]
        out["groups"].append(group)
        if group == GROUP_G12_LANES_V2:
            out["lanes"] = parse_lanes_v2(value)
        elif group == GROUP_G15_LANES_NEXT:
            out["next"] = parse_lanes_v2(value)
        elif group == GROUP_G1_MANEUVER and glen >= 2:
            out["maneuver"] = (value[0], int.from_bytes(value[1:2], "little"))
        elif group == GROUP_G2_LANES and glen >= 2:
            out["lanes"] = parse_lanes_v1(value)
        elif group == GROUP_G0_SESSION and glen >= 1:
            out["session"] = value[0]
        i += 2 + glen
    return out


def parse_lanes_v2(value):
    if not value:
        return None
    count = value[0]
    if count < 1 or len(value) != 1 + 3 * count:
        return None
    cells = []
    for n in range(count):
        b = value[1 + 3 * n:4 + 3 * n]
        mask = int.from_bytes(b[0:2], "little")
        cells.append({"mask": mask, "kind": b[2] & 0x0F, "recommended": bool(b[2] & 0x80)})
    return {"count": count, "cells": cells}


def parse_lanes_v1(value):
    """G2: one direction byte per cell, converted the way the decoder does."""
    if not value:
        return None
    count = value[0]
    if count < 1 or len(value) != 1 + count:
        return None
    table = {0x00: 0x01, 0x01: 0x04, 0x02: 0x40, 0x03: 0x20, 0x04: 0x10}
    cells = [{"mask": table.get(value[1 + n], 0), "kind": 0, "recommended": False}
             for n in range(count)]
    return {"count": count, "cells": cells}


class Sample:
    __slots__ = ("t", "wall", "seq", "parsed", "state", "skip", "has_lanes", "frame_len")

    def __init__(self, row):
        self.t = int(row.get("t", 0))
        self.wall = int(row.get("wall", 0))
        self.seq = int(row.get("seq", 0))
        self.frame_len = int(row.get("frameLen", 0))
        self.parsed = parse_frame(row.get("frame", ""))
        self.state = row.get("state") or {}
        self.skip = row.get("lanesSkip")
        self.has_lanes = bool(row.get("hasLanesGroup"))


class Run:
    def __init__(self, directory):
        self.directory = directory
        self.jsonl = os.path.join(directory, "lane-run.jsonl")
        self.samples = []
        self.meta = {}
        self.sdk_polls = []
        self.frames = []
        self._load()

    def _load(self):
        meta_path = os.path.join(self.directory, "meta.json")
        if os.path.exists(meta_path):
            with open(meta_path, "r", encoding="utf-8") as handle:
                try:
                    self.meta = json.load(handle)
                except json.JSONDecodeError:
                    self.meta = {}
        if not os.path.exists(self.jsonl):
            raise SystemExit("lane-run.jsonl not found in " + self.directory)
        with open(self.jsonl, "r", encoding="utf-8") as handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                try:
                    self.samples.append(Sample(json.loads(line)))
                except (json.JSONDecodeError, TypeError, ValueError):
                    continue
        self.samples.sort(key=lambda s: s.t)
        self._load_frames()
        self._load_logcat()

    def _load_frames(self):
        for name in ("frames", "shots"):
            path = os.path.join(self.directory, name)
            if not os.path.isdir(path):
                continue
            entries = sorted(f for f in os.listdir(path) if f.lower().endswith((".jpg", ".png")))
            self.frames = [os.path.join(path, f) for f in entries]
            break
        if not self.frames:
            single = os.path.join(self.directory, "screen.mp4")
            if os.path.exists(single):
                self.frames = []   # video kept, frames not extracted

    def _load_logcat(self):
        path = os.path.join(self.directory, "logcat.txt")
        if not os.path.exists(path):
            return
        pattern = re.compile(r"sdk poll n=(\d+)")
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                found = pattern.search(line)
                if found:
                    self.sdk_polls.append(int(found.group(1)))

    def times(self):
        return [s.t for s in self.samples]

    def at(self, t):
        times = self.times()
        if not times:
            return None
        index = bisect.bisect_left(times, t)
        if index >= len(times):
            index = len(times) - 1
        return self.samples[index]

    def frame_for(self, t):
        """Screen frames arrive at 2 Hz from the recording start."""
        if not self.frames:
            return None
        if not self.samples:
            return self.frames[0]
        start = self.samples[0].t
        index = int(round((t - start) / 500.0))
        return self.frames[max(0, min(len(self.frames) - 1, index))]


class Viewer:
    def __init__(self, root, run):
        self.root = root
        self.run = run
        self.index = 0
        self.playing = False
        self.speed = 4.0
        self.marks = []
        self.expected = {"segments": []}

        root.title("Lane replay — " + os.path.basename(run.directory.rstrip("/")))
        root.geometry("1180x760")

        self._build_ui()
        self.render()

    # ---------- UI ----------
    def _build_ui(self):
        top = ttk.Frame(self.root, padding=6)
        top.pack(fill="x")

        self.time_label = ttk.Label(top, text="—", font=("TkDefaultFont", 10, "bold"))
        self.time_label.pack(side="left")

        controls = ttk.Frame(self.root, padding=(6, 0))
        controls.pack(fill="x")
        ttk.Button(controls, text="⏮", width=3, command=lambda: self.step(-10)).pack(side="left")
        ttk.Button(controls, text="◀", width=3, command=lambda: self.step(-1)).pack(side="left")
        self.play_button = ttk.Button(controls, text="▶", width=3, command=self.toggle_play)
        self.play_button.pack(side="left")
        ttk.Button(controls, text="▶", width=3, command=lambda: self.step(1)).pack(side="left")
        ttk.Button(controls, text="⏭", width=3, command=lambda: self.step(10)).pack(side="left")

        ttk.Label(controls, text="  скорость").pack(side="left")
        self.speed_var = tk.DoubleVar(value=4.0)
        ttk.Spinbox(controls, from_=0.25, to=20.0, increment=0.25, width=6,
                    textvariable=self.speed_var, command=self._speed_changed).pack(side="left")

        ttk.Separator(controls, orient="vertical").pack(side="left", fill="y", padx=8)
        ttk.Button(controls, text="▶ воспроизвести как было", command=self.replay_loop).pack(side="left")

        panes = ttk.Frame(self.root)
        panes.pack(fill="both", expand=True, padx=6, pady=6)

        left = ttk.LabelFrame(panes, text="HUD (по кадру) ", padding=4)
        left.pack(side="left", fill="both", expand=False)
        self.hud_canvas = tk.Canvas(left, width=360, height=300, bg="#101418", highlightthickness=0)
        self.hud_canvas.pack(fill="both", expand=True)
        self.hud_note = ttk.Label(left, text="", justify="left", wraplength=350)
        self.hud_note.pack(fill="x", pady=(4, 0))

        right = ttk.LabelFrame(panes, text="Навигатор (кадр экрана) ", padding=4)
        right.pack(side="left", fill="both", expand=True, padx=(8, 0))
        self.screen = ttk.Label(right, text="кадров нет", anchor="center")
        self.screen.pack(fill="both", expand=True)
        self._photo = None

        status = ttk.Frame(self.root, padding=(6, 0))
        status.pack(fill="x")
        self.status = ttk.Label(status, text="", justify="left", anchor="w")
        self.status.pack(fill="x")

        timeline = ttk.Frame(self.root, padding=6)
        timeline.pack(fill="x")
        self.scale = ttk.Scale(timeline, from_=0, to=1, orient="horizontal", command=self._scrubbed)
        self.scale.pack(fill="x")

        marks = ttk.Frame(self.root, padding=(6, 0, 6, 6))
        marks.pack(fill="x")
        ttk.Button(marks, text="здесь ожидается набор", command=lambda: self.add_mark("set")).pack(side="left")
        ttk.Button(marks, text="здесь ожидается пусто", command=lambda: self.add_mark("empty")).pack(side="left")
        ttk.Button(marks, text="сохранить expected.json", command=self.save_expected).pack(side="left", padx=6)
        ttk.Button(marks, text="сравнить с эталоном", command=self.compare).pack(side="left")
        ttk.Button(marks, text="очистить разметку", command=self.clear_marks).pack(side="left", padx=6)
        self.mark_label = ttk.Label(marks, text="")
        self.mark_label.pack(side="left", padx=8)

    def _speed_changed(self):
        try:
            self.speed = max(0.25, min(20.0, float(self.speed_var.get())))
        except tk.TclError:
            pass

    # ---------- navigation ----------
    def step(self, delta):
        if not self.run.samples:
            return
        self.index = max(0, min(len(self.run.samples) - 1, self.index + delta))
        self.render()

    def _scrubbed(self, value):
        if not self.run.samples:
            return
        try:
            self.index = max(0, min(len(self.run.samples) - 1, int(float(value))))
        except ValueError:
            return
        self.render()

    def toggle_play(self):
        self.playing = not self.playing
        self.play_button.configure(text="⏸" if self.playing else "▶")
        if self.playing:
            self._tick()

    def _tick(self):
        if not self.playing:
            return
        self._speed_changed()
        self.index += 1
        if self.index >= len(self.run.samples):
            self.playing = False
            self.play_button.configure(text="▶")
            self.index = len(self.run.samples) - 1
        self.render()
        if self.playing:
            self.root.after(int(250 / max(self.speed, 0.25)), self._tick)

    def replay_loop(self):
        """Steps through the run at the recording's own pace (250 ms per sample)."""
        if not self.run.samples:
            return
        self.index = 0
        self.render()
        self._replay_step()

    def _replay_step(self):
        if self.index + 1 < len(self.run.samples):
            self.index += 1
            self.render()
            self.root.after(250, self._replay_step)

    # ---------- render ----------
    def render(self):
        if not self.run.samples:
            self.hud_note.configure(text="в записи нет ни одной строки")
            return
        sample = self.run.samples[self.index]
        self.scale.configure(to=max(1, len(self.run.samples) - 1))
        self.scale.set(self.index)

        state = sample.state
        lanes = sample.parsed["lanes"]
        shown = sample.has_lanes and lanes is not None
        self._draw_panel(lanes if shown else None, sample.parsed["next"], sample)

        age = None
        stamp = state.get("LanesObservedAtUnixMilliseconds") or 0
        if stamp:
            age = sample.wall - stamp
        reason = sample.skip or ("shown" if shown else "hidden")
        self.hud_note.configure(text="\n".join([
            "полосы: " + ("рисуются" if shown else "скрыты (" + str(reason) + ")"),
            "групп в кадре: " + (", ".join(str(g) for g in sample.parsed["groups"]) or "нет"),
            "штамп полос: " + (f"{age} мс назад" if age is not None else "нет"),
            "Lanes (мод): " + str(state.get("Lanes")),
            "NextLanes (мод): " + str(state.get("NextLanes")),
        ]))

        self._draw_screen(sample)

        self.time_label.configure(text=f"t={sample.t} мс  (#{sample.seq})")
        sdk = self.run.sdk_polls[-1] if self.run.sdk_polls else None
        expected = self.expected_for(sample.t)
        self.status.configure(text=" | ".join(filter(None, [
            f"манёвр: {state.get('Maneuver')}",
            f"через {state.get('NextTurnDistanceMeters', 0):.0f} м",
            f"дальше: {state.get('NextManeuver')}",
            f"дорога: {state.get('Road') or '—'}",
            f"источник: {state.get('Source')} ({state.get('Mode')})",
            f"sdk poll n={sdk}" if sdk is not None else "sdk poll n=—",
            f"эталон: {expected}" if expected else "эталон: нет",
        ])))

    def _draw_panel(self, lanes, next_lanes, sample):
        canvas = self.hud_canvas
        canvas.delete("all")
        width = int(canvas.winfo_width() or 360)
        height = int(canvas.winfo_height() or 300)
        if lanes is None:
            canvas.create_text(width / 2, height / 2, text="полос не было в кадре",
                               fill="#5b6770", font=("TkDefaultFont", 11))
        else:
            cells = lanes["cells"]
            count = len(cells)
            cell_w = min(64, max(30, int(width / max(count, 1)) - 8))
            total = count * cell_w + (count - 1) * 8
            x0 = (width - total) / 2
            top = 60
            for n, cell in enumerate(cells):
                x = x0 + n * (cell_w + 8)
                fill = "#1f6f43" if cell["recommended"] else "#232c33"
                outline = "#3ddc84" if cell["recommended"] else "#3a4750"
                canvas.create_rectangle(x, top, x + cell_w, top + 120, fill=fill,
                                        outline=outline, width=2)
                canvas.create_text(x + cell_w / 2, top + 60,
                                   text=mask_text(cell["mask"], cell["kind"]),
                                   fill="#e8f0f2", font=("TkDefaultFont", 20))
            canvas.create_text(width / 2, 24, text="ближайший набор", fill="#8b9aa3",
                               font=("TkDefaultFont", 9))

        if next_lanes is not None:
            cells = next_lanes["cells"]
            count = len(cells)
            cell_w = 26
            total = count * cell_w + (count - 1) * 6
            x0 = (width - total) / 2
            top = height - 56
            canvas.create_text(width / 2, top - 18, text="следующий набор", fill="#8b9aa3",
                               font=("TkDefaultFont", 9))
            for n, cell in enumerate(cells):
                x = x0 + n * (cell_w + 6)
                canvas.create_rectangle(x, top, x + cell_w, top + 34, fill="#1a2228",
                                        outline="#3a4750")
                canvas.create_text(x + cell_w / 2, top + 17,
                                   text=mask_text(cell["mask"], cell["kind"]),
                                   fill="#c8d4da", font=("TkDefaultFont", 12))

    def _draw_screen(self, sample):
        path = self.run.frame_for(sample.t)
        if not path:
            self.screen.configure(text="кадров экрана нет (нужен screen.mp4 + ffmpeg)",
                                  image="")
            self._photo = None
            return
        try:
            from tkinter import PhotoImage
            photo = PhotoImage(file=path)
            factor = max(1, int(photo.height() / 420))
            if factor > 1:
                photo = photo.subsample(factor, factor)
            self._photo = photo
            self.screen.configure(image=photo, text="")
        except Exception:
            self.screen.configure(text="не удалось открыть " + os.path.basename(path), image="")
            self._photo = None

    # ---------- labelling ----------
    def current_time(self):
        if not self.run.samples:
            return 0
        return self.run.samples[self.index].t

    def add_mark(self, kind):
        start = self.current_time()
        if self.marks and self.marks[-1].get("end") is None:
            self.marks[-1]["end"] = start
        self.marks.append({"start": start, "end": None, "expect": kind})
        self._refresh_marks()
        self.render()

    def _refresh_marks(self):
        if not self.marks:
            self.mark_label.configure(text="разметки нет")
            return
        parts = []
        for mark in self.marks:
            end = mark["end"] if mark["end"] is not None else "…"
            parts.append(f"{mark['start']}–{end} {mark['expect']}")
        self.mark_label.configure(text="  ".join(parts[-4:]))

    def clear_marks(self):
        self.marks = []
        self.expected = {"segments": []}
        self._refresh_marks()
        self.render()

    def save_expected(self):
        segments = []
        for mark in self.marks:
            end = mark["end"] if mark["end"] is not None else self.current_time()
            if end <= mark["start"]:
                continue
            segments.append({"start": mark["start"], "end": end, "expect": mark["expect"]})
        self.expected = {"segments": segments}
        path = os.path.join(self.run.directory, "expected.json")
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(self.expected, handle, ensure_ascii=False, indent=2)
        messagebox.showinfo("Эталон", f"сохранено {len(segments)} интервал(ов):\n{path}")

    def load_expected(self):
        path = os.path.join(self.run.directory, "expected.json")
        if not os.path.exists(path):
            return False
        with open(path, "r", encoding="utf-8") as handle:
            try:
                self.expected = json.load(handle)
            except json.JSONDecodeError:
                return False
        return True

    def expected_for(self, t):
        for segment in self.expected.get("segments", []):
            if segment["start"] <= t <= segment["end"]:
                return segment["expect"]
        return None

    # ---------- compare ----------
    def compare(self):
        if not self.load_expected():
            messagebox.showwarning("Сравнение", "expected.json не найден — сначала разметьте прогон")
            return
        findings = []
        for segment in self.expected.get("segments", []):
            start, end, want = segment["start"], segment["end"], segment["expect"]
            inside = [s for s in self.run.samples if start <= s.t <= end]
            if not inside:
                continue
            actual_present = [s for s in inside if s.has_lanes]
            if want == "set" and not actual_present:
                findings.append((start, end, "не появился набор"))
                continue
            if want == "empty" and actual_present:
                first = actual_present[0].t
                findings.append((first, end, f"лишний набор с {first} мс"))
                continue
            if want == "set":
                expected_first = inside[0].t
                delay = actual_present[0].t - expected_first
                if delay > 1000:
                    findings.append((expected_first, actual_present[0].t,
                                     f"набор появился на {delay} мс позже"))
                last_present = actual_present[-1].t
                if end - last_present > 1000:
                    findings.append((last_present, end,
                                     f"набор пропал за {end - last_present} мс до конца участка"))
        if not findings:
            messagebox.showinfo("Сравнение", "расхождений с эталоном нет")
            return
        window = tk.Toplevel(self.root)
        window.title("Расхождения с эталоном")
        text = tk.Text(window, width=70, height=min(24, len(findings) + 4))
        text.pack(fill="both", expand=True)
        text.insert("end", f"найдено {len(findings)} расхождени(й)\n\n")
        for start, end, note in findings:
            text.insert("end", f"{start:>8} – {end:>8} мс   {note}\n")
        text.configure(state="disabled")


def self_check():
    """Headless sanity checks: mask rendering and frame parsing without a GUI."""
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)

    check(mask_text(0x01, 0) == "↑", "straight mask draws an arrow")
    check(mask_text(0x04 | 0x01, 0) == "↑←", "compound mask draws both directions")
    check(mask_text(0x00, 1) == "↑А", "kind without a direction draws as straight")

    # One lane, mask 0x41 (straight + right 90), kind 1, recommended.
    frame = bytes([1, 1, 0x6E, 0, 0, 0, 0, 0,
                   0x0D, 4, 1, 0x41, 0x00, 0x81,
                   0, 0])
    parsed = parse_frame(frame.hex())
    lanes = parsed["lanes"]
    check(lanes is not None and lanes["count"] == 1, "G12 with one cell parses")
    if lanes:
        cell = lanes["cells"][0]
        check(cell["mask"] == 0x41, "mask keeps both direction bits")
        check(cell["kind"] == 1, "kind is read from the low nibble")
        check(cell["recommended"], "recommended flag comes from bit 7")

    # A malformed G12 (wrong length) must be reported as absent.
    bad = bytes([1, 1, 0x6E, 0, 0, 0, 0, 0, 0x0D, 3, 1, 0x41, 0x00, 0, 0])
    check(parse_frame(bad.hex())["lanes"] is None, "malformed G12 is absent")

    # G2 converts one direction byte per cell.
    g2 = bytes([1, 1, 0x6E, 0, 0, 0, 0, 0, 0x03, 3, 2, 0x00, 0x02, 0, 0])
    lanes = parse_frame(g2.hex())["lanes"]
    check(lanes is not None and lanes["count"] == 2, "G2 with two cells parses")
    if lanes:
        check(lanes["cells"][0]["mask"] == 0x01, "G2 straight becomes bit 0")
        check(lanes["cells"][1]["mask"] == 0x40, "G2 right becomes bit 6")

    if failures:
        for message in failures:
            print("FAIL: " + message)
        return 1
    print("PASS: lane replay viewer checks")
    return 0


def main(argv):
    if len(argv) >= 2 and argv[1] == "--self-check":
        return self_check()
    if len(argv) < 2:
        print("usage: lane_replay_viewer.py <run-directory>")
        return 2
    if not TK_AVAILABLE:
        print("tkinter is not installed; the parser still works:\n"
              "  sudo apt install python3-tk        # Debian/Ubuntu\n"
              "  sudo dnf install python3-tkinter   # Fedora\n"
              "  or run:  python3 lane_replay_viewer.py --self-check")
        return 3
    root = tk.Tk()
    directory = argv[1]
    if not os.path.isdir(directory):
        chosen = filedialog.askdirectory(title="Каталог прогона")
        if not chosen:
            return 2
        directory = chosen
    run = Run(directory)
    Viewer(root, run)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

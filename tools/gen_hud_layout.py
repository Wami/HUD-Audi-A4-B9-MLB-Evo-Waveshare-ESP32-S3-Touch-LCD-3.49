#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
gen_hud_layout.py — интерактивная раскладка HUD в docs/hud_layout.html.

Координаты статических элементов читаются из waveshare_hud_mockup/hud_mockup.c
(вызовы lv_obj_set_pos / lv_obj_set_size и #define), размеры картинок — из
hud_images.c / hud_nav_images.c / hud_lane_images.c, высота строки шрифтов — из hud_font_*.c.
Скрипт не хранит копию координат: при изменении кода HTML пересобирается.

Запуск (из корня репозитория прошивки):
    python3 tools/gen_hud_layout.py           # пересобрать docs/hud_layout.html
    python3 tools/gen_hud_layout.py --check   # exit 1, если HTML устарел
    python3 tools/gen_hud_layout.py --open    # пересобрать и открыть в браузере

В HTML: клик по элементу копирует его id (имя переменной из прошивки),
Alt+клик — строку с координатами; в таблице есть кнопки копирования.
"""

from __future__ import annotations

import argparse
import base64
import io
import json
import re
import sys
import webbrowser
from collections import defaultdict
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
HUD = ROOT / "waveshare_hud_mockup"
OUT = ROOT / "docs" / "hud_layout.html"

SCREEN_W = 640
SCREEN_H = 172


# ---------------------------------------------------------------------------
# #define / #if: минимальный препроцессор
# ---------------------------------------------------------------------------

class Symbols:
    def __init__(self) -> None:
        self.raw: dict[str, str] = {}
        self._cache: dict[str, int] = {}
        self._busy: set[str] = set()

    def defined(self, name: str) -> bool:
        return name in self.raw

    def set(self, name: str, raw: str) -> None:
        self.raw[name] = raw.strip()
        self._cache.clear()

    def unset(self, name: str) -> None:
        self.raw.pop(name, None)
        self._cache.clear()

    def num(self, expr, default=0):
        """Вычислить целое C-выражение. При ошибке — default."""
        if isinstance(expr, int):
            return expr
        if isinstance(expr, float):
            return int(expr)
        s = str(expr).strip()
        if not s:
            return default
        if s in self._cache:
            return self._cache[s]
        # Одиночный идентификатор: сначала подставляем его значение, иначе
        # защита от рекурсии примет сам символ за цикл.
        if re.fullmatch(r"[A-Za-z_]\w*", s) and s in self.raw:
            if s in self._busy:
                return default
            self._busy.add(s)
            value = self.num(self.raw[s], default)
            self._busy.discard(s)
            self._cache[s] = value
            return value
        key = s
        if key in self._busy:
            return default
        self._busy.add(key)

        # Приводим C-выражение к Python.
        s = re.sub(r"\(\s*(?:u?int(?:8|16|32|64)_t|int|unsigned|long|float|double)\s*\)", "", s)
        s = re.sub(r"\bdefined\s*\(\s*(\w+)\s*\)",
                   lambda m: "1" if self.defined(m.group(1)) else "0", s)
        s = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)(?:[uUlL]+)\b", r"\1", s)
        s = re.sub(r"\b(\d+\.\d*|\d*\.\d+)[fF]\b", r"\1", s)
        s = s.replace("&&", " and ").replace("||", " or ")
        s = re.sub(r"(?<![=!<>])!(?!=)", " not ", s)
        s = s.replace("/", "//")

        def repl(m: re.Match) -> str:
            word = m.group(0)
            if word in ("and", "or", "not", "True", "False", "None"):
                return word
            if word in self.raw:
                return str(self.num(word, 0))
            return "0"

        s = re.sub(r"\b[A-Za-z_]\w*\b", repl, s)
        ok = True
        try:
            value = int(eval(s, {"__builtins__": {}}, {}))  # noqa: S307 — только целочисленная арифметика
        except Exception:
            value = default
            ok = False
        self._busy.discard(key)
        if ok:
            self._cache[key] = value
        return value


def strip_comments(text: str) -> str:
    # Сохраняем переводы строк, чтобы номера строк совпадали с исходником.
    text = re.sub(r"/\*.*?\*/",
                  lambda m: "\n" * m.group(0).count("\n"),
                  text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def parse_defines(path: Path, sym: Symbols) -> None:
    """Прочитать #define с учётом простых #if/#ifdef/#else/#endif."""
    text = strip_comments(path.read_text(encoding="utf-8"))
    stack: list[dict] = []

    def active() -> bool:
        return not stack or stack[-1]["active"]

    for line in text.splitlines():
        s = line.strip()
        if not s.startswith("#"):
            continue
        m = re.match(r"#\s*(\w+)\s*(.*)", s)
        if not m:
            continue
        directive, rest = m.group(1), m.group(2).strip()

        if directive in ("if", "ifdef", "ifndef"):
            parent = active()
            if directive == "ifdef":
                cond = bool(rest) and sym.defined(rest.split()[0])
            elif directive == "ifndef":
                cond = not (bool(rest) and sym.defined(rest.split()[0]))
            else:
                cond = sym.num(rest, 0) != 0
            stack.append({"parent": parent, "taken": parent and cond,
                          "active": parent and cond})
        elif directive == "elif":
            if not stack:
                continue
            frame = stack[-1]
            cond = frame["parent"] and not frame["taken"] and sym.num(rest, 0) != 0
            frame["active"] = cond
            frame["taken"] = frame["taken"] or cond
        elif directive == "else":
            if not stack:
                continue
            frame = stack[-1]
            frame["active"] = frame["parent"] and not frame["taken"]
            frame["taken"] = True
        elif directive == "endif":
            if stack:
                stack.pop()
        elif directive == "define" and active():
            dm = re.match(r"([A-Za-z_]\w*)(?:\([^)]*\))?\s*(.*)", rest)
            if dm:
                name, value = dm.group(1), dm.group(2).strip()
                sym.set(name, value or "1")
        elif directive == "undef" and active():
            if rest:
                sym.unset(rest.split()[0])


# ---------------------------------------------------------------------------
# Разбор вызовов
# ---------------------------------------------------------------------------

def find_calls(text: str, func: str):
    """Yield (start, [args]) для func(...) с учётом вложенных скобок."""
    pattern = re.compile(r"\b" + re.escape(func) + r"\s*\(")
    for m in pattern.finditer(text):
        i = m.end()
        depth = 1
        args: list[str] = []
        cur: list[str] = []
        while i < len(text) and depth > 0:
            ch = text[i]
            if ch == "(":
                depth += 1
                cur.append(ch)
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    break
                cur.append(ch)
            elif ch == "," and depth == 1:
                args.append("".join(cur).strip())
                cur = []
            else:
                cur.append(ch)
            i += 1
        if depth == 0:
            if cur:
                args.append("".join(cur).strip())
            yield m.start(), args


def line_of(text: str, pos: int) -> int:
    return text.count("\n", 0, pos) + 1


def parse_images(path: Path) -> dict[str, tuple[int, int]]:
    text = strip_comments(path.read_text(encoding="utf-8"))
    out: dict[str, tuple[int, int]] = {}
    for m in re.finditer(r"const\s+lv_img_dsc_t\s+(\w+)\s*=\s*\{", text):
        end = text.find("};", m.end())
        if end < 0:
            continue
        body = text[m.end():end]
        w = re.search(r"\.header\.w\s*=\s*(\d+)", body)
        h = re.search(r"\.header\.h\s*=\s*(\d+)", body)
        if w and h:
            out[m.group(1)] = (int(w.group(1)), int(h.group(1)))
    return out


def parse_fonts() -> dict[str, int]:
    out: dict[str, int] = {}
    for path in HUD.glob("hud_font_*.c"):
        text = strip_comments(path.read_text(encoding="utf-8"))
        for m in re.finditer(r"const\s+lv_font_t\s+(\w+)\s*=\s*\{", text):
            end = text.find("};", m.end())
            if end < 0:
                continue
            body = text[m.end():end]
            lh = re.search(r"\.line_height\s*=\s*(\d+)", body)
            if lh:
                out[m.group(1)] = int(lh.group(1))
    return out


class IconStore:
    """PNG data URI из реальных ALPHA-масок hud_images.c / hud_nav_images.c."""

    def __init__(self) -> None:
        self.maps: dict[str, bytes] = {}
        self.desc: dict[str, dict] = {}
        for path in (HUD / "hud_images.c", HUD / "hud_nav_images.c", HUD / "hud_lane_images.c"):
            text = strip_comments(path.read_text(encoding="utf-8"))
            for m in re.finditer(r"static\s+const\s+uint8_t\s+(\w+)\s*\[\]\s*=\s*\{(.*?)\};",
                                 text, flags=re.S):
                data = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(2)))
                self.maps[m.group(1)] = data
            for m in re.finditer(r"const\s+lv_img_dsc_t\s+(\w+)\s*=\s*\{(.*?)\};",
                                 text, flags=re.S):
                body = m.group(2)
                cf = re.search(r"\.header\.cf\s*=\s*(\w+)", body)
                w = re.search(r"\.header\.w\s*=\s*(\d+)", body)
                h = re.search(r"\.header\.h\s*=\s*(\d+)", body)
                data = re.search(r"\.data\s*=\s*(\w+)", body)
                if cf and w and h and data:
                    self.desc[m.group(1)] = {
                        "cf": cf.group(1),
                        "w": int(w.group(1)),
                        "h": int(h.group(1)),
                        "map": data.group(1),
                    }
        self._cache: dict[tuple[str, str], str] = {}

    def uri(self, name: str, color: str) -> str:
        key = (name, color)
        if key in self._cache:
            return self._cache[key]
        d = self.desc.get(name)
        if not d:
            raise KeyError(f"нет картинки {name}")
        data = self.maps.get(d["map"])
        if data is None:
            raise KeyError(f"нет массива {d['map']}")
        w, h, cf = d["w"], d["h"], d["cf"]
        col = color.lstrip("#")
        r, g, b = int(col[0:2], 16), int(col[2:4], 16), int(col[4:6], 16)
        img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        px = img.load()
        if cf == "LV_IMG_CF_ALPHA_8BIT":
            stride = w
            for y in range(h):
                for x in range(w):
                    a = data[y * stride + x]
                    if a:
                        px[x, y] = (r, g, b, a)
        elif cf == "LV_IMG_CF_ALPHA_4BIT":
            stride = (w + 1) // 2
            for y in range(h):
                for x in range(w):
                    byte = data[y * stride + (x >> 1)]
                    nib = (byte >> (4 if (x & 1) == 0 else 0)) & 0x0F
                    if nib:
                        px[x, y] = (r, g, b, nib * 17)
        elif cf == "LV_IMG_CF_TRUE_COLOR_ALPHA":
            # RGB565 (LV_COLOR_16_SWAP = 1: старший байт первым) + альфа
            for y in range(h):
                for x in range(w):
                    i = (y * w + x) * 3
                    a = data[i + 2]
                    if a:
                        c = (data[i] << 8) | data[i + 1]
                        px[x, y] = (((c >> 11) & 0x1F) * 255 // 31,
                                    ((c >> 5) & 0x3F) * 255 // 63,
                                    (c & 0x1F) * 255 // 31, a)
        else:
            raise ValueError(f"{name}: неподдерживаемый формат {cf}")
        buf = io.BytesIO()
        img.save(buf, "PNG", optimize=True)
        uri = "data:image/png;base64," + base64.b64encode(buf.getvalue()).decode("ascii")
        self._cache[key] = uri
        return uri


# Картинка и цвет для элементов (цвет — как img_recolor в прошивке).
ICON_MAP = {
    "sign_car_l": ("img_sign_car", "#cc0000"),
    "sign_car_r": ("img_sign_car", "#ffffff"),
    "cm_eye": ("img_cam_icon", "#ffcc00"),
    "as_line_l": ("img_assist_line_l", "#4ad94a"),
    "as_line_r": ("img_assist_line_r", "#4ad94a"),
    "as_arcs": ("img_assist_arcs", "#4ad94a"),
    "as_front": ("img_assist_front_0", "#4ad94a"),
    "as_own": ("img_assist_own", "#9a9a9a"),
    "acc_dot": ("img_acc_set", "#4ad94a"),
    "lim_icon": ("img_limiter", "#ffffff"),
    "jam_icon": ("img_traffic_jam", "#4ad94a"),
    "tank_icon": ("img_fuel_icon", "#8c8c8c"),
    "arrow_road": ("img_road_nav_turn_12", "#ffffff"),
    "arrow_img": ("img_nav_turn_12", "#30b0f0"),
    "next_img": ("img_nav_s_turn_12", "#a8a8a8"),
    "car_body": ("img_car_body", "#e6e6e6"),
    "car_lights": ("img_car_lights", "#c81414"),
    "car_fl": ("img_car_fl", "#eb1c1c"),
    "car_fr": ("img_car_fr", "#eb1c1c"),
    "car_rl": ("img_car_rl", "#eb1c1c"),
    "car_rr": ("img_car_rr", "#eb1c1c"),
    "car_hood": ("img_car_hood", "#eb1c1c"),
    "car_trunk": ("img_car_trunk", "#eb1c1c"),
    "ps_tri": ("img_presense_tri", "#e01414"),
    "ps_txt": ("img_presense_txt", "#ffffff"),
    # Кадр arrows.bin не распаковывается без lz4 — берём реальную статичную
    # стрелку из hud_nav_images.c и вписываем её в область анимации.
    "anim_img": ("img_nav_turn_12", "#30b0f0"),
}



# ---------------------------------------------------------------------------
# Модель раскладки
# ---------------------------------------------------------------------------

class Layout:
    def __init__(self) -> None:
        self.sym = Symbols()
        for name in ("user_config.h", "hud_config.h", "hud_images.h",
                     "hud_nav_images.h", "hud_lane_images.h", "hud_mockup.c"):
            parse_defines(HUD / name, self.sym)
        # локальные переменные build_hud_mockup()
        self.sym.set("LX", "0")
        self.sym.set("RX", "64")

        self.images = parse_images(HUD / "hud_images.c")
        self.images.update(parse_images(HUD / "hud_nav_images.c"))
        self.fonts = parse_fonts()

        raw = (HUD / "hud_mockup.c").read_text(encoding="utf-8")
        self.text = strip_comments(raw)
        self.nav_sets = self._parse_nav_sets()

        self.creations: dict[str, dict] = {}
        self.pos_calls: dict[str, list] = defaultdict(list)
        self.size_calls: dict[str, list] = defaultdict(list)
        self.width_calls: dict[str, list] = defaultdict(list)
        self.height_calls: dict[str, list] = defaultdict(list)
        self.font_calls: dict[str, str] = {}
        self.align_calls: dict[str, str] = {}
        self._abs_cache: dict[str, tuple[int, int]] = {}

        self._parse()

    # -- разбор ------------------------------------------------------------
    def _parse(self) -> None:
        for func in ("lv_obj_create", "lv_label_create", "lv_img_create",
                     "lv_line_create", "car_img", "make_glow"):
            for start, args in find_calls(self.text, func):
                before = self.text[max(0, start - 80):start]
                m = re.search(r"(\w+)\s*=\s*$", before)
                if not m or not args:
                    continue
                name = m.group(1)
                self.creations[name] = {
                    "func": func,
                    "parent": args[0].strip(),
                    "line": line_of(self.text, start),
                }
                if func == "car_img" and len(args) >= 5:
                    img = args[1].lstrip("&").strip()
                    self._set_pos(name, args[2], args[3], line_of(self.text, start))
                    if img in self.images:
                        w, h = self.images[img]
                        self.size_calls[name].append((str(w), str(h), line_of(self.text, start)))
                elif func == "make_glow" and len(args) >= 3:
                    self._set_pos(name, args[1], "0", line_of(self.text, start))
                    self.size_calls[name].append((args[2], "172", line_of(self.text, start)))

        for start, args in find_calls(self.text, "lv_obj_set_pos"):
            if len(args) >= 3:
                self._set_pos(args[0], args[1], args[2], line_of(self.text, start))
        for start, args in find_calls(self.text, "lv_obj_set_size"):
            if len(args) >= 3:
                self.size_calls[args[0]].append((args[1], args[2], line_of(self.text, start)))
        for start, args in find_calls(self.text, "lv_obj_set_width"):
            if len(args) >= 2:
                self.width_calls[args[0]].append((args[1], line_of(self.text, start)))
        for start, args in find_calls(self.text, "lv_obj_set_height"):
            if len(args) >= 2:
                self.height_calls[args[0]].append((args[1], line_of(self.text, start)))
        for _start, args in find_calls(self.text, "lv_obj_set_style_text_font"):
            if len(args) >= 2:
                fm = re.search(r"(\w+)", args[1])
                if fm:
                    self.font_calls[args[0]] = fm.group(1)
        for _start, args in find_calls(self.text, "lv_obj_set_style_text_align"):
            if len(args) >= 2:
                am = re.search(r"LV_TEXT_ALIGN_(LEFT|CENTER|RIGHT)", args[1])
                if am:
                    self.align_calls[args[0]] = am.group(1).lower()

    def _parse_nav_sets(self) -> dict[str, list[dict]]:
        """NavImg-массивы из hud_nav_images.c: имя кадра, смещение, слой дороги."""
        out: dict[str, list[dict]] = {}
        text = strip_comments((HUD / "hud_nav_images.c").read_text(encoding="utf-8"))
        for m in re.finditer(r"static\s+const\s+NavImg\s+(\w+)\s*\[\s*\d*\s*\]\s*=\s*\{(.*?)\};",
                             text, flags=re.S):
            items: list[dict] = []
            for im in re.finditer(
                    r"\{\s*&?\s*(\w+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(&?\s*\w+|NULL)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\}",
                    m.group(2)):
                road = im.group(4).replace("&", "").strip()
                items.append({
                    "img": im.group(1),
                    "x": int(im.group(2)), "y": int(im.group(3)),
                    "road": None if road == "NULL" else road,
                    "rx": int(im.group(5)), "ry": int(im.group(6)),
                })
            out[m.group(1)] = items
        return out

    def nav_item(self, name: str, index: int):
        items = self.nav_sets.get(name) or []
        return items[index] if 0 <= index < len(items) else None

    def _set_pos(self, name: str, x: str, y: str, line: int) -> None:
        self.pos_calls[name].append((x, y, line))

    # -- доступ ------------------------------------------------------------
    def num(self, expr, default=0):
        return self.sym.num(expr, default)

    def first_pos(self, name: str):
        for x, y, _line in self.pos_calls.get(name, []):
            ax = self.num(x, None)
            ay = self.num(y, None)
            if ax is not None and ay is not None:
                return int(ax), int(ay)
        return None

    def font_h(self, name: str, default: int = 14) -> int:
        return self.fonts.get(self.font_calls.get(name, ""), default)

    def first_size(self, name: str):
        for w, h, _line in self.size_calls.get(name, []):
            sw = self.num(w, None)
            sh = self.num(h, None)
            if sw is not None and sh is not None:
                return int(sw), int(sh)
        w = None
        h = None
        for expr, _line in self.width_calls.get(name, []):
            w = self.num(expr, None)
            break
        for expr, _line in self.height_calls.get(name, []):
            h = self.num(expr, None)
            break
        if h is None:
            h = self.font_h(name)
        if w is None:
            w = 0
        return int(w), int(h)

    def absolute(self, name: str, seen=None) -> tuple[int, int]:
        if name in self._abs_cache:
            return self._abs_cache[name]
        if seen is None:
            seen = set()
        if name in seen:
            return 0, 0
        seen.add(name)
        pos = self.first_pos(name) or (0, 0)
        parent = self.creations.get(name, {}).get("parent")
        if parent and parent not in ("scr", "NULL", "None") and parent in self.creations:
            px, py = self.absolute(parent, seen)
            pos = (pos[0] + px, pos[1] + py)
        self._abs_cache[name] = pos
        return pos

    def align_of(self, name: str):
        return self.align_calls.get(name)

    def source(self, name: str) -> str:
        if name in self.creations:
            for store in (self.pos_calls, self.size_calls):
                calls = store.get(name)
                if calls:
                    return f"hud_mockup.c:{calls[0][-1]}"
            return f"hud_mockup.c:{self.creations[name]['line']}"
        return "—"

    def rect(self, name: str, **kw):
        x, y = self.absolute(name)
        w, h = self.first_size(name)
        d = {"id": name, "x": x, "y": y, "w": w, "h": h,
             "source": self.source(name)}
        align = self.align_of(name)
        if align:
            d["align"] = align
        d.update(kw)
        return d


# ---------------------------------------------------------------------------
# Описание элементов
# ---------------------------------------------------------------------------

# Панель полос (G12/G2): 8 знаков — максимум, который присылает протокол.
LANES_MAX_CELLS = 8
LANES_MIN_ARROW = 22      # минимальная читаемая сторона знака
LANES_RIGHT_LIMIT = 438   # левый край route_lbl / route_time_lbl

SYNTHETIC = {
    "spd_outline", "acc_sq", "car_body", "car_lights", "ps_txt",
    "sign_lbl", "cm_lim", "arrow_road", "arrow_img",
    "car_fl", "car_fr", "car_rl", "car_rr", "car_hood", "car_trunk",
    "nav_arrow",
    "zone_acc", "zone_speed", "zone_nav",
} | {f"lane_{part}_{i}" for i in range(LANES_MAX_CELLS)
     for part in ("arrow", "kind")}

LAYERS = [
    ("main", "Основной экран", True),
    ("zones", "Зоны", True),
    ("sign", "Обычный знак", False),
    ("sign_details", "Детали знака", False),
    ("camera", "Знак камеры", True),
    ("lanes", "Панель полос", True),
    ("acc", "ACC / LKA", True),
    ("limiter", "Лимитер", False),
    ("nav", "Навигация", True),
    ("roundabout", "Круговое движение", False),
    ("overspeed", "Превышение", False),
    ("accel", "Бар ускорения", False),
    ("fuel", "Расход топлива", False),
    ("signals", "Поворотники", False),
    ("swa", "Side Assist", False),
    ("car", "Открытые двери", False),
    ("presense", "Pre-Sense", False),
    ("anim", "Анимированная стрелка", False),
    ("link", "Нет связи (BT)", False),
    ("menu", "Меню", False),
    ("ota", "OTA", False),
]


def build_elements(L: Layout) -> list[dict]:
    el: list[dict] = []

    def add(d: dict) -> None:
        el.append(d)

    def R(name: str, **kw):
        return L.rect(name, **kw)

    def synth(name: str, ru: str, kind: str, x: int, y: int, w: int, h: int,
              layer: str, z: int, **kw):
        d = {"id": name, "ru": ru, "kind": kind, "x": x, "y": y, "w": w, "h": h,
             "layer": layer, "z": z, "source": "—"}
        d.update(kw)
        return d

    # ---- зоны ------------------------------------------------------------
    add(synth("zone_acc", "Зона ACC / LKA, знак и камера", "zone", 0, 0, 148, 172,
              "zones", 0, color="#15304a"))
    add(synth("zone_speed", "Зона скорости", "zone", 148, 0, 300, 172,
              "zones", 0, color="#173a24"))
    add(synth("zone_nav", "Зона навигации", "zone", 448, 0, 192, 172,
              "zones", 0, color="#3a2a16"))

    # ---- знак ограничения ------------------------------------------------
    add(R("sign_obj", ru="Знак ограничения", kind="sign", layer="sign", z=30))
    sx, sy = L.absolute("sign_obj")
    sw, sh = L.first_size("sign_obj")
    add(synth("sign_lbl", "Цифры на знаке", "text", sx, sy, sw, sh,
              "sign", 31, sample="100", font=28, align="center", valign="center",
              pos_mode="center_parent", color="#ffffff", source=L.source("sign_obj")))
    add(synth("sign_end_line", "Диагональ «конец ограничения»", "line", sx + 15, sy + 15,
              34, 34, "sign_details", 32, angle=-45, color="#ffffff",
              source=L.source("sign_obj")))
    add(synth("sign_car_l", "«Обгон запрещён»: левая машина", "car_small",
              sx + 16, sy + 24, 18, 15, "sign_details", 32, color="#cc0000",
              source=L.source("sign_car_l")))
    add(synth("sign_car_r", "«Обгон запрещён»: правая машина", "car_small",
              sx + 30, sy + 24, 18, 15, "sign_details", 32, color="#ffffff",
              source=L.source("sign_car_r")))

    # ---- камера ----------------------------------------------------------
    add(R("cm_sq", ru="Знак камеры (жёлтый квадрат)", kind="camera_sq",
          layer="camera", z=32))
    add(R("cm_disc", ru="Круг ограничения камеры", kind="camera_disc",
          layer="camera", z=33))
    cx, cy = L.absolute("cm_disc")
    cw, ch = L.first_size("cm_disc")
    add(synth("cm_lim", "Лимит камеры", "text", cx, cy, cw, ch,
              "camera", 34, sample="100", font=28, align="center", valign="center",
              pos_mode="center_parent", color="#ffffff", source=L.source("cm_disc")))
    add(R("cm_eye", ru="Значок камеры", kind="icon_cam", layer="camera", z=34))
    add(R("cm_dist", ru="Дистанция до камеры", kind="text", layer="camera", z=34,
          sample="130 м", font=22, align="left", color="#ffcc00"))

    # ---- ACC / LKA -------------------------------------------------------
    add(R("assist_box", ru="Контейнер ACC / LKA", kind="box", layer="acc", z=20))
    add(R("as_line_l", ru="Левая линия полосы", kind="lane", layer="acc", z=21))
    add(R("as_line_r", ru="Правая линия полосы", kind="lane", layer="acc", z=21))
    add(R("as_arcs", ru="Дуги радара ACC", kind="arcs", layer="acc", z=22))
    add(R("as_front", ru="Машина впереди (ACC)", kind="car_front", layer="acc", z=23,
          dynamic="движется вверх до 39 px и плавно уменьшается (zoom); в ближнем положении низ машины в 1 px от дуг"))
    add(R("as_own", ru="Своя машина в ACC", kind="car_own", layer="acc", z=24))

    add(R("acc_dot", ru="Значок заданной скорости ACC", kind="icon_acc_set",
          layer="acc", z=25))
    add(R("acc_speed_lbl", ru="Заданная скорость ACC", kind="text", layer="acc", z=26,
          sample="120", font=26, color="#aaaaaa", w=67))
    add(R("lim_icon", ru="Значок лимитера", kind="icon_lim", layer="limiter", z=25))
    # jam_icon скрыт в прошивке (не показываем в карте)

    # ---- центр: передача, бак, связь, скорость ---------------------------
    add(R("gear_lbl", ru="Режим КП", kind="text", layer="main", z=10,
          sample="D6", font=17, align="right", color="#8c8c8c"))
    add(R("tank_icon", ru="Иконка «сколько заправить»", kind="icon_fuel",
          layer="main", z=10))
    add(R("tank_lbl", ru="Сколько заправить", kind="text", layer="main", z=10,
          sample="9 л", font=22, color="#8c8c8c", w=44))

    sx, sy = L.absolute("speed_lbl")
    sw, sh = L.first_size("speed_lbl")
    add(synth("link_lbl", "Индикатор отсутствия связи", "text", 300, 4, 40, 14,
              "link", 40, sample="BT ...", font=14, align="center", color="#666666",
              dynamic="x — середина свободного места между баком и передачей",
              source=L.source("link_lbl")))

    add(R("speed_lbl", ru="Скорость", kind="text", layer="main", z=10,
          sample="84", font=84, align="right", color="#ffffff"))
    add(synth("spd_outline", "Красная обводка скорости", "outline_text",
              sx, sy, sw, sh, "overspeed", 9, sample="84", font=84,
              align="right", color="#ff1a1a",
              dynamic="8 копий текста со сдвигом HUD_OVERSPEED_WIDTH_PX"))

    cells = []
    cx = L.num("SPEED_X") + L.num("SPEED_W") // 2
    gap = L.num("ACC_GAP_MID")
    pitch = L.num("ACC_PITCH")
    sq = L.num("ACC_SQ")
    for side in (0, 1):
        for i in range(L.num("ACC_SEG")):
            if side:
                x = cx + gap // 2 + 1 + i * pitch
            else:
                x = cx - gap // 2 - 1 - sq - i * pitch
            cells.append({"x": x, "y": L.num("ACC_Y"), "w": sq, "h": sq})
    add(synth("acc_sq", "Бар ускорения", "squares", cx - 90, L.num("ACC_Y"), 180, sq,
              "accel", 8, cells=cells, color="#e01414",
              source="hud_mockup.c:2291 (цикл acc_sq)"))

    add(R("fuel_bar", ru="Полоска расхода топлива", kind="bar", layer="fuel", z=26,
          y=103, h=69, dynamic="высота от расхода, растёт снизу вверх"))
    add(R("route_lbl", ru="Маршрут: длина", kind="text", layer="main", z=30,
          sample="113 км", font=22, color="#8c8c8c"))
    add(R("route_time_lbl", ru="Маршрут: остаток времени", kind="text", layer="main", z=30,
          sample="11:59", font=22, color="#8c8c8c"))

    # ---- панель полос навигации (G12/G2) ---------------------------------
    # Панель — один объект LVGL: знаки и пиктограммы рисуются в её обработчике
    # DRAW_POST, отдельных объектов нет (иначе пул LVGL кончается и прошивка
    # падает). Знаки стоят плотной группой по центру и растут от нижнего края
    # экрана; в макете — худший случай, 8 полос: ширина (LANES_W - просветы)/8.
    # Знаки начинаются в центре низа, поэтому составная полоса — две маски поверх
    # друг друга (одна стрелка с веткой), отдельного слота ей не нужно.
    add(R("lanes_panel", ru="Панель полос навигации (G12/G2)", kind="lanes_panel",
          layer="lanes", z=35,
          dynamic="видна только при свежих полосах с телефона; count 1..8; знаки по центру"))
    lpx, lpy = L.absolute("lanes_panel")
    lp_w = L.num("LANES_W")
    gap = L.num("LANES_GAP")
    arrow_h = L.num("LANE_ARROW_IMG_H")
    arrow_y = L.num("LANES_ARROW_Y")
    kind_w = L.num("LANE_KIND_IMG_W")
    kind_h = L.num("LANE_KIND_IMG_H")
    kind_y = L.num("LANES_KIND_Y")
    slot_w = (lp_w - gap * (LANES_MAX_CELLS - 1)) // LANES_MAX_CELLS
    arrow_w = slot_w
    total = LANES_MAX_CELLS * arrow_w + (LANES_MAX_CELLS - 1) * gap
    arrow_x0 = lpx + (lp_w - total) // 2
    arrow_top = lpy + arrow_y
    for i in range(LANES_MAX_CELLS):
        cx = arrow_x0 + i * (arrow_w + gap)
        add(synth(f"lane_arrow_{i}", f"Знак полосы {i + 1} (рисуется в панели)", "lane_arrow",
                  cx, arrow_top, arrow_w, arrow_h, "lanes", 37, color="#ffffff",
                  img=f"img_lane{arrow_w}_straight", img_color="#ffffff",
                  dynamic="13 знаков — высокие маски tools/gen_lane_images.py (25/30/35/40 × 48); "
                          "mask=0 — знака нет; составная — две маски поверх друг друга (стрелка с веткой); "
                          "при count<8 знак шире, группа по центру"))
        add(synth(f"lane_kind_{i}", f"Тип полосы {i + 1} (рисуется в панели)", "lane_kind",
                  cx + (arrow_w - kind_w) // 2, lpy + kind_y, kind_w, kind_h,
                  "lanes", 38, color="#8a8a8a",
                  img="img_lanekind_bus", img_color="#8a8a8a",
                  dynamic="только kind 1..4 (автобус/трамвай/вело/такси); kind>4 — без пиктограммы; "
                          "лежит поверх стрелки на затемнённой подложке"))

    # ---- навигация -------------------------------------------------------
    add(R("arrow_ph", ru="Контейнер навигации", kind="box", layer="nav", z=20))
    # Размеры и смещения берём из nav_big / nav_small, а не из одного
    # фиксированного кадра: у разных секторов разная ширина и высота
    # (например, img_nav_turn_12 — 71x86, а img_nav_turn_00 — 40x110).
    turn = L.nav_item("nav_turn", 12) or {
        "img": "img_nav_turn_12", "x": 86, "y": 30,
        "road": "img_road_nav_turn_12", "rx": 83, "ry": 1,
    }
    small = L.nav_item("nav_s_turn", 12) or {"img": "img_nav_s_turn_12", "x": 15, "y": 4}
    phx, phy = L.absolute("arrow_ph")
    nav_dy = L.num("NAV_DY")
    road_name = turn.get("road") or "img_road_nav_turn_12"
    rw, rh = L.images.get(road_name, (106, 115))
    aw, ah = L.images.get(turn["img"], (71, 86))
    add(synth("arrow_road", "Слой дороги под стрелкой", "road",
              phx + turn["rx"], phy + turn["ry"] + nav_dy, rw, rh, "nav", 21,
              img=road_name, img_color="#ffffff",
              source="nav_big.turn[12].road + NAV_DY"))
    add(synth("arrow_img", "Стрелка навигации", "arrow",
              phx + turn["x"], phy + turn["y"] + nav_dy, aw, ah, "nav", 22,
              img=turn["img"], img_color="#30b0f0",
              source="nav_big.turn[12] + NAV_DY"))
    add(R("nav_dist_lbl", ru="Дистанция до манёвра", kind="text", layer="nav", z=23,
          sample="800 м", font=26, align="center", color="#ffffff"))
    nw, nh = L.images.get(small["img"], (18, 19))
    add(synth("next_img", "Следующий манёвр", "next_arrow",
              phx + L.num("NAV_AREA_W") - L.num("NAV_SMALL_W") - 10 + small["x"],
              phy + L.num("NAV_TOP_Y") + small["y"], nw, nh,
              "nav", 23, img=small["img"], img_color="#a8a8a8",
              source="hud_mockup.c:1383"))
    add(synth("exit_lbl", "Номер съезда", "text", 520, 66, 48, 17,
              "roundabout", 24, sample="3", font=17, align="center", color="#ffffff",
              source=L.source("exit_lbl")))
    add(R("top_bar", ru="Шкала прогресса до манёвра", kind="bar_bg", layer="main", z=27))
    add(synth("top_fill", "Заполнение шкалы прогресса", "bar_fill",
              640 - L.num("TOP_BAR_W"), L.num("TOP_BAR_H") - 84, L.num("TOP_BAR_W"), 84,
              "main", 28,
              dynamic="высота от 0 до TOP_BAR_H-1, растёт снизу вверх",
              source=L.source("top_bar")))
    add(synth("anim_img", "Анимированная стрелка", "anim",
              phx + L.num("ANIM_DX"), phy + L.num("ANIM_DY"), 192, 130,
              "anim", 22, fit="contain", img=turn["img"], img_color="#30b0f0",
              source="hud_mockup.c:2225"))

    # ---- машина с открытыми дверями -------------------------------------
    add(R("car_box", ru="Машина с открытыми дверями", kind="box", layer="car", z=25))
    add(synth("car_body", "Кузов машины", "car_body", 498, 5, 91, 140,
              "car", 26, source="hud_mockup.c:2416"))
    add(synth("car_fl", "Передняя левая дверь", "icon", 469, 33, 37, 38,
              "car", 28, source="hud_mockup.c:2281"))
    add(synth("car_fr", "Передняя правая дверь", "icon", 579, 33, 37, 38,
              "car", 28, source="hud_mockup.c:2281"))
    add(synth("car_rl", "Задняя левая дверь", "icon", 472, 63, 35, 36,
              "car", 28, source="hud_mockup.c:2281"))
    add(synth("car_rr", "Задняя правая дверь", "icon", 578, 63, 35, 36,
              "car", 28, source="hud_mockup.c:2281"))
    add(synth("car_hood", "Капот", "icon", 498, 5, 91, 33,
              "car", 28, source="hud_mockup.c:2281"))
    add(synth("car_trunk", "Багажник", "icon", 498, 116, 89, 31,
              "car", 28, source="hud_mockup.c:2281"))

    # ---- pre sense -------------------------------------------------------
    add(R("ps_box", ru="Контейнер Pre-Sense", kind="box", layer="presense", z=30))
    add(R("ps_tri", ru="Треугольник Pre-Sense", kind="triangle", layer="presense", z=31))
    add(synth("ps_txt", "Надпись Pre-Sense", "text", 491, 103, 105, 16,
              "presense", 32, sample="PRE SENSE", font=14, align="center",
              color="#ffffff", source="hud_mockup.c:2326"))

    # ---- свечение краёв --------------------------------------------------
    add(R("glow_left", ru="Свечение левого поворотника", kind="glow",
          layer="signals", z=5, color="#00cc00", side="left"))
    add(R("glow_right", ru="Свечение правого поворотника", kind="glow",
          layer="signals", z=5, color="#00cc00", side="right"))
    add(R("glow_left_small", ru="Side Assist: подсказка слева", kind="glow",
          layer="swa", z=6, color="#e00000", side="left", small=True))
    add(R("glow_right_small", ru="Side Assist: подсказка справа", kind="glow",
          layer="swa", z=6, color="#e00000", side="right", small=True))

    # ---- полноэкранные слои ---------------------------------------------
    add(R("menu_box", ru="Меню настроек", kind="overlay", layer="menu", z=100,
          sample="Меню", align="center"))
    add(R("ota_box", ru="Экран обновления (OTA)", kind="overlay", layer="ota", z=110,
          sample="HUD-Update", align="center"))

    # Реальные маски из прошивки + какие элементы рисуют иконку, а какие только границы.
    # Блок навигационной стрелки: в прошивке это два объекта (слой дороги +
    # слой стрелки), визуально — один элемент.
    by_id = {e["id"]: e for e in el}
    members = ["arrow_road", "arrow_img"]
    rs = [by_id[m] for m in members if m in by_id]
    if rs:
        x = min(r["x"] for r in rs)
        y = min(r["y"] for r in rs)
        x2 = max(r["x"] + r["w"] for r in rs)
        y2 = max(r["y"] + r["h"] for r in rs)
        el.append({
            "id": "nav_arrow", "ru": "Стрелка навигации (блок: arrow_road + arrow_img)",
            "kind": "group", "x": x, "y": y, "w": x2 - x, "h": y2 - y,
            "layer": "nav", "z": 25, "visual": False, "members": members,
            "copy": "arrow_road + arrow_img",
            "source": "arrow_road + arrow_img",
        })

    containers = {"spd_outline", "arrow_ph", "assist_box", "car_box", "ps_box"}
    for e in el:
        if e["id"] in ICON_MAP and not e.get("img"):
            e["img"], e["img_color"] = ICON_MAP[e["id"]]
        e["visual"] = e["id"] not in containers
    return el


# ---------------------------------------------------------------------------
# HTML
# ---------------------------------------------------------------------------

HTML_TEMPLATE = r"""<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Раскладка HUD 640×172</title>
<style>
  :root {
    --bg: #0b0d10;
    --panel: #14181d;
    --panel2: #1b2027;
    --line: #2a313a;
    --text: #d7dde5;
    --muted: #8b949f;
    --accent: #4a90d9;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0; padding: 18px 22px 40px;
    background: var(--bg); color: var(--text);
    font: 14px/1.45 -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Arial, sans-serif;
  }
  h1 { font-size: 18px; margin: 0 0 4px; font-weight: 600; }
  .sub { color: var(--muted); font-size: 12px; margin-bottom: 14px; }
  .toolbar {
    display: flex; flex-wrap: wrap; gap: 10px 16px; align-items: center;
    background: var(--panel); border: 1px solid var(--line); border-radius: 10px;
    padding: 10px 12px; margin-bottom: 14px;
  }
  .toolbar label { display: inline-flex; gap: 6px; align-items: center; color: var(--muted); font-size: 12px; }
  .toolbar input[type="text"] {
    background: var(--panel2); color: var(--text); border: 1px solid var(--line);
    border-radius: 6px; padding: 5px 8px; min-width: 180px; outline: none;
  }
  .toolbar input[type="text"]:focus { border-color: var(--accent); }
  .toolbar select {
    background: var(--panel2); color: var(--text); border: 1px solid var(--line);
    border-radius: 6px; padding: 5px 6px;
  }
  button {
    background: var(--panel2); color: var(--text); border: 1px solid var(--line);
    border-radius: 6px; padding: 5px 9px; cursor: pointer; font-size: 12px;
  }
  button:hover { border-color: var(--accent); color: #fff; }
  button:active { transform: translateY(1px); }

  #stageWrap { position: relative; overflow: hidden; margin: 0 0 16px; }
  #stage {
    position: relative; width: 640px; height: 172px; background: #000;
    transform-origin: top left; overflow: hidden;
    box-shadow: 0 0 0 1px #333, 0 10px 40px rgba(0,0,0,.5);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Arial, sans-serif;
  }
  #stage.mirrored { }
  #stage.show-grid {
    background-image:
      linear-gradient(to right, rgba(255,255,255,.08) 1px, transparent 1px),
      linear-gradient(to bottom, rgba(255,255,255,.08) 1px, transparent 1px);
    background-size: 32px 32px;
  }
  #iconLayer, #borderLayer { position: absolute; inset: 0; }
  #iconLayer { z-index: 1; }
  #borderLayer { z-index: 9000; pointer-events: none; }
  .el { position: absolute; overflow: visible; }
  .el[data-id] { cursor: copy; }
  .el.text {
    display: flex; align-items: flex-start; white-space: pre; line-height: 1;
    text-shadow: 0 0 2px rgba(0,0,0,.35);
  }
  .el.text.align-right { justify-content: flex-end; }
  .el.text.align-center { justify-content: center; }
  .el.text.align-left { justify-content: flex-start; }
  .el.zone { pointer-events: none; }
  .el.box { pointer-events: none; }
  .el.sign { border-radius: 50%; background: #000; border: 2px solid #8c8c8c; }
  .el.camera_sq { background: #ffcc00; border-radius: 6px; }
  .el.camera_disc { border-radius: 50%; background: #000; border: 2px solid #8c8c8c; }
  .el.lane { background: rgba(74,217,74,.45); border-radius: 2px; }
  .el.lanes_panel { background: rgba(13,17,23,.88); border: none; border-radius: 10px; }
  .el.arcs, .el.car_own, .el.car_front, .el.icon_cam, .el.icon_acc_set,
  .el.icon_lim, .el.icon_jam, .el.icon_fuel, .el.road, .el.arrow,
  .el.next_arrow, .el.anim, .el.car_body, .el.car_lights, .el.triangle,
  .el.car_small, .el.line, .el.icon { pointer-events: auto; }
  .el.bar, .el.bar_bg, .el.bar_fill { border-radius: 4px; }
  .el.bar_bg { background: #333; }
  .el.bar { background: #505050; }
  .el.bar_fill { background: #4a90d9; }
  .el.overlay {
    background: rgba(10,12,15,.94); border: 1px solid #3a4654; border-radius: 10px;
    display: flex; align-items: center; justify-content: center;
    color: #cfd8e3; font-size: 26px; letter-spacing: .06em;
  }
  .el.glow { pointer-events: none; }
  .el img.icon-img {
    width: 100%; height: 100%; display: block;
    object-fit: fill; pointer-events: none;
  }
  .border {
    position: absolute; pointer-events: auto; cursor: copy;
    border: 1px solid var(--bc, #59d0ff); box-sizing: border-box;
    background: transparent; box-shadow: 0 0 0 1px rgba(0,0,0,.55);
  }
  .border.structural { border-style: dashed; }
  .border.dynamic { border-style: dashed; border-width: 1px; }
  .border.group { border-style: dashed; border-width: 2px; }
  .border .tag {
    display: none; position: absolute; left: 0; top: 0;
    font: 10px/1 ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    color: #dff2ff; background: rgba(0,0,0,.82); border: 1px solid var(--bc, #59d0ff);
    border-radius: 3px; padding: 1px 3px; white-space: nowrap; pointer-events: none;
    transform: translateY(-100%);
  }
  #stage.show-labels .border .tag { display: block; }
  #stage.show-labels .border.tag-inside .tag { transform: none; }
  .border[data-id]:hover { box-shadow: 0 0 0 1px var(--bc, #59d0ff), 0 0 8px rgba(89,208,255,.35); }
  .border.selected {
    border-color: #fff;
    box-shadow: 0 0 0 2px #fff, 0 0 12px rgba(89,208,255,.9);
    z-index: 9500;
  }
  .el.selected { outline: 2px solid #fff; outline-offset: 1px; }

  #tip {
    position: fixed; z-index: 10000; pointer-events: none; display: none;
    background: rgba(12,16,20,.97); border: 1px solid #3a4654; border-radius: 8px;
    padding: 8px 10px; max-width: 360px; box-shadow: 0 8px 30px rgba(0,0,0,.5);
    font-size: 12px;
  }
  #tip .id { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    color: #9ad0ff; font-size: 13px; }
  #tip .ru { color: #fff; margin: 2px 0 4px; }
  #tip .meta { color: var(--muted); }
  #tip .hint { color: #6f7b88; margin-top: 5px; font-size: 11px; }

  #toast {
    position: fixed; left: 50%; bottom: 22px; transform: translateX(-50%) translateY(20px);
    background: #1f6f3f; color: #fff; padding: 8px 14px; border-radius: 8px;
    opacity: 0; pointer-events: none; transition: .18s; font-size: 13px;
    box-shadow: 0 8px 30px rgba(0,0,0,.4); z-index: 10001;
  }
  #toast.show { opacity: 1; transform: translateX(-50%) translateY(0); }

  .legend { display: flex; flex-wrap: wrap; gap: 8px 14px; margin: 0 0 16px; font-size: 12px; color: var(--muted); }
  .legend .sw { display: inline-block; width: 10px; height: 10px; border-radius: 2px; margin-right: 5px; vertical-align: -1px; }

  .panel { background: var(--panel); border: 1px solid var(--line); border-radius: 10px; padding: 12px; }
  .panel h2 { font-size: 14px; margin: 0 0 8px; font-weight: 600; }
  table { width: 100%; border-collapse: collapse; font-size: 12px; }
  th, td { text-align: left; padding: 5px 7px; border-bottom: 1px solid var(--line); vertical-align: top; }
  th { color: var(--muted); font-weight: 500; position: sticky; top: 0; background: var(--panel); }
  tr { cursor: pointer; }
  tr:hover td { background: rgba(74,144,217,.07); }
  tr.selected td { background: rgba(89,208,255,.16); }
  tr.selected td:first-child { box-shadow: inset 3px 0 0 #59d0ff; }
  td.mono, .mono { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; }
  td.num { text-align: right; white-space: nowrap; }
  .copy { padding: 2px 6px; font-size: 11px; }
  .row-id { display: flex; gap: 6px; align-items: center; }
  .row-id code { color: #9ad0ff; }
  .table-wrap { max-height: 420px; overflow: auto; border: 1px solid var(--line); border-radius: 8px; }
  .note { color: var(--muted); font-size: 12px; margin-top: 10px; }
  .note code { color: #b9c6d4; }
  .pill { display: inline-block; padding: 1px 6px; border-radius: 99px; background: #222a33; color: #9fb0c2; font-size: 11px; }
  .pill.dyn { background: #3a2f1a; color: #e0b96a; }
</style>
</head>
<body>
  <h1>Раскладка HUD — 640×172</h1>
  <div class="sub">
    Сгенерировано из <code>waveshare_hud_mockup/hud_mockup.c</code>.
    Иконки — реальные ALPHA-маски из <code>hud_images.c</code> / <code>hud_nav_images.c</code> /
    <code>hud_lane_images.c</code>.
    Вложенные объекты (знак камеры, стрелка, ACC) рисуются одной иконкой,
    но рамка показывается у каждого объекта. Клик копирует id верхнего объекта
    и подсвечивает строку в таблице; клик по строке подсвечивает объект.
    Alt+клик — нижний объект, Shift+клик — строка с координатами.
  </div>

  <div class="toolbar">
    <label>Масштаб
      <select id="scale">
        <option value="1" selected>1×</option>
        <option value="2">2×</option>
        <option value="3">3×</option>
      </select>
    </label>
    <label><input type="checkbox" id="mirror"> зеркало</label>
    <label><input type="checkbox" id="grid"> сетка 32 px</label>
    <label><input type="checkbox" id="borders" checked> границы объектов</label>
    <label><input type="checkbox" id="groups" checked> блоки</label>
    <label><input type="checkbox" id="labels"> подписи id</label>
    <label>Поиск <input type="text" id="filter" placeholder="speed, знак, nav…"></label>
    <button id="copy-all">Скопировать всё (Markdown)</button>
    <button id="copy-ids">Скопировать имена</button>
    <button id="uncheck-all">Сбросить слои</button>
  </div>

  <div id="stageWrap"><div id="stage"></div></div>

  <div class="legend">
    <span><span class="sw" style="background:#15304a"></span>левая зона</span>
    <span><span class="sw" style="background:#173a24"></span>скорость</span>
    <span><span class="sw" style="background:#3a2a16"></span>навигация</span>
    <span><span class="sw" style="background:#ffcc00"></span>камера</span>
    <span><span class="sw" style="background:#4a90d9"></span>маршрут / прогресс</span>
    <span><span class="sw" style="background:transparent;border:1px solid #59d0ff"></span>границы объектов</span>
  </div>

  <div class="panel">
    <h2>Слои</h2>
    <div id="layers" class="legend"></div>
  </div>

  <div class="panel" style="margin-top:14px">
    <h2>Элементы</h2>
    <div class="table-wrap">
      <table>
        <thead>
          <tr><th>id</th><th>Элемент</th><th>x</th><th>y</th><th>w</th><th>h</th><th>Выравнивание</th><th>Слой</th><th>Источник</th></tr>
        </thead>
        <tbody id="rows"></tbody>
      </table>
    </div>
    <div class="note">
      Клик по строке подсвечивает объект на раскладке; клик по объекту
      подсвечивает строку. Кнопка ⧉ копирует имя.
      <span class="pill">dynamic</span> — координата
      вычисляется в рантайме, в макете показано базовое положение.
      <br><b>Выравнивание:</b> в столбце указано <b>горизонтальное / вертикальное</b>.
      x,y — левый верхний угол LVGL-объекта; у текстовых меток фиксированная
      ширина, текст выравнивается внутри неё
      (<code>LV_TEXT_ALIGN_RIGHT</code> у скорости, передачи и маршрута;
      <code>LV_TEXT_ALIGN_CENTER</code> у дистанции до манёвра и номера съезда;
      <code>LV_TEXT_ALIGN_LEFT</code> у бака, скорости ACC и дистанции камеры;
      по вертикали — сверху). Цифры знака и камеры центрируются в родителе
      через <code>lv_obj_center</code> (по горизонтали и вертикали). Иконки
      вставляются в x,y в натуральную величину и текстового выравнивания не
      имеют. Блок <code>nav_arrow</code> — это <code>arrow_road</code> +
      <code>arrow_img</code>; рамка блока включается галочкой «блоки».
      Кадр анимированной стрелки из <code>arrows.bin</code> требует LZ4; в этом слое
      показана реальная статичная маска из <code>hud_nav_images.c</code>.
      Знаки полос — маски <code>hud_lane_images.c</code> в худшем случае (8 полос).
      Команда обновления: <code>python3 tools/gen_hud_layout.py</code>,
      проверка: <code>python3 tools/gen_hud_layout.py --check</code>.
    </div>
  </div>

  <div id="tip"></div>
  <div id="toast"></div>

<script>
const LAYOUT = __LAYOUT__;
const LAYERS = __LAYERS__;
const ICONS = __ICONS__;

const stage = document.getElementById('stage');
const wrap = document.getElementById('stageWrap');
const tip = document.getElementById('tip');
const toast = document.getElementById('toast');

const byId = Object.fromEntries(LAYOUT.map(e => [e.id, e]));
let selectedId = null;

function esc(s) {
  return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

function svg(w, h, body) {
  return `<svg width="${w}" height="${h}" viewBox="0 0 ${w} ${h}" xmlns="http://www.w3.org/2000/svg">${body}</svg>`;
}

function art(e) {
  const w = e.w, h = e.h;
  if (e.img) {
    const src = ICONS[e.img + '|' + (e.img_color || '#ffffff')];
    if (src) return `<img class="icon-img" style="object-fit:${e.fit || 'fill'}" src="${src}" width="${w}" height="${h}" alt="">`;
  }
  switch (e.kind) {
    case 'sign':
      return '';
    case 'camera_sq':
      return '';
    case 'camera_disc':
      return '';
    case 'icon_cam':
      return svg(38, 29, `
        <rect x="6" y="7" width="22" height="15" rx="3" fill="${e.color || '#ffcc00'}"/>
        <circle cx="17" cy="14.5" r="5" fill="#000"/>
        <circle cx="17" cy="14.5" r="2.4" fill="${e.color || '#ffcc00'}"/>
        <path d="M28 3 l3 -3 M31 6 l4 -1 M27 0 l1 -3" stroke="#fff" stroke-width="1.4"/>`);
    case 'lane':
      return `<div style="width:100%;height:100%;background:rgba(74,217,74,.35);border-radius:2px"></div>`;
    case 'lanes_panel':
      return '';
    case 'lane_arrow':
      return svg(w, h, `<path d="M${w / 2} ${h - 1} L${w / 2} 3
        M${w / 2} 3 L${w / 2 - w * 0.2} ${h * 0.4} M${w / 2} 3 L${w / 2 + w * 0.2} ${h * 0.4}"
        fill="none" stroke="${e.color || '#ffffff'}" stroke-width="${Math.max(2, Math.round(w / 7))}"
        stroke-linecap="round" stroke-linejoin="round"/>`);
    case 'lane_kind':
      return svg(w, h, `<rect x="0.5" y="1" width="${w - 1}" height="${h - 2}" rx="1"
        fill="none" stroke="${e.color || '#8a8a8a'}" stroke-width="1"/>`);
    case 'arcs':
      return svg(w, h, `
        <path d="M4 ${h-2} Q ${w/2} ${-h*0.4} ${w-4} ${h-2}" fill="none" stroke="#4ad94a" stroke-width="1.6"/>
        <path d="M8 ${h-2} Q ${w/2} ${-h*0.1} ${w-8} ${h-2}" fill="none" stroke="#4ad94a" stroke-width="1.6"/>
        <path d="M12 ${h-2} Q ${w/2} ${h*0.2} ${w-12} ${h-2}" fill="none" stroke="#4ad94a" stroke-width="1.6"/>`);
    case 'car_own':
      return svg(w, h, `
        <path d="M18 3 L${w-18} 3 L${w-10} 10 L${w-10} ${h-3} L10 ${h-3} L10 10 Z"
              fill="none" stroke="#4ad94a" stroke-width="2"/>`);
    case 'car_front':
      return svg(w, h, `
        <path d="M6 4 L${w-6} 4 L${w-2} 9 L${w-2} ${h-2} L2 ${h-2} L2 9 Z"
              fill="none" stroke="#4ad94a" stroke-width="2"/>`);
    case 'car_small':
      return svg(w, h, `<rect x="1" y="3" width="${w-2}" height="${h-6}" rx="2" fill="${e.color}"/>`);
    case 'icon_acc_set':
      return svg(29, 26, `
        <path d="M6 22 L6 10 Q6 6 10 6 L19 6 Q23 6 23 10 L23 22" fill="none" stroke="#4ad94a" stroke-width="2"/>
        <path d="M9 22 L20 22" stroke="#4ad94a" stroke-width="2"/>
        <circle cx="14.5" cy="11" r="2.4" fill="none" stroke="#4ad94a" stroke-width="2"/>`);
    case 'icon_lim':
      return `<div style="width:100%;height:100%;border:2px solid #fff;border-radius:50%;color:#fff;font:9px/11px sans-serif;text-align:center;padding-top:1px">LIM</div>`;
    case 'icon_jam':
      return svg(40, 22, `
        <path d="M4 16 L10 7 L30 7 L36 16" fill="none" stroke="#4ad94a" stroke-width="2"/>
        <rect x="7" y="12" width="26" height="7" rx="2" fill="none" stroke="#4ad94a" stroke-width="2"/>
        <circle cx="12" cy="21" r="2" fill="#4ad94a"/><circle cx="28" cy="21" r="2" fill="#4ad94a"/>`);
    case 'icon_fuel':
      return svg(15, 16, `<rect x="2" y="5" width="8" height="10" rx="1" fill="none" stroke="#8c8c8c" stroke-width="1.5"/><path d="M10 7 h2 v6" fill="none" stroke="#8c8c8c" stroke-width="1.5"/>`);
    case 'text':
      return esc(e.sample || '');
    case 'outline_text':
      return esc(e.sample || '');
    case 'bar':
      return '';
    case 'bar_bg':
      return '';
    case 'bar_fill':
      return '';
    case 'road':
      return svg(w, h, `<path d="M10 ${h-2} L18 0 L${w-4} 0 L${w-4} ${h-2} Z" fill="#3a3f44" stroke="#e8e8e8" stroke-width="1.4"/>`);
    case 'arrow':
      return svg(w, h, `
        <path d="M20 ${h-4} L20 28 L7 28 L20 7 L33 28 L20 28"
              fill="#30b0f0" stroke="#1b6f9e" stroke-width="1.2"/>`);
    case 'next_arrow':
      return svg(w, h, `<path d="M6 ${h-2} L6 9 L18 9 L18 3 L32 12 L18 21 L18 15 L12 15 L12 ${h-2} Z" fill="#a8a8a8"/>`);
    case 'anim':
      return svg(w, h, `
        <rect x="0" y="0" width="${w}" height="${h}" fill="#101418"/>
        <path d="M96 ${h-6} L96 44 L64 44 L96 12 L128 44 L96 44" fill="#30b0f0" opacity=".85"/>`);
    case 'car_body':
      return svg(w, h, `
        <rect x="1" y="1" width="${w-2}" height="${h-2}" rx="14" fill="none" stroke="#e6e6e6" stroke-width="2"/>
        <rect x="8" y="26" width="${w-16}" height="${h-58}" rx="6" fill="none" stroke="#e6e6e6" stroke-width="1"/>`);
    case 'car_lights':
      return svg(w, h, `<rect x="0" y="2" width="${w}" height="5" rx="2" fill="#c81414"/>`);
    case 'triangle':
      return svg(w, h, `<path d="M${w/2} 3 L${w-3} ${h-3} L3 ${h-3} Z" fill="none" stroke="#e01414" stroke-width="5"/>`);
    case 'line':
      return `<div style="width:100%;height:100%;border-top:2px solid #888;transform:rotate(${e.angle}deg);transform-origin:center"></div>`;
    case 'overlay':
      return esc(e.sample || '');
    default:
      return '';
  }
}

function layerOn(name) {
  const cb = document.querySelector(`#layers input[data-layer="${name}"]`);
  return cb ? cb.checked : true;
}

const BORDER_COLORS = {
  main: '#4fc3ff', sign: '#ff6b6b', sign_details: '#ff9f43', camera: '#ff8c00',
  lanes: '#38bdf8',
  acc: '#5ee65e', limiter: '#c8ff5e', nav: '#ffa640', roundabout: '#ffd24a',
  overspeed: '#ff4d4d', accel: '#ff8c42', fuel: '#9aa7b4', signals: '#3ddc84',
  swa: '#ff4d4d', car: '#e6e6e6', presense: '#ff4d4d', anim: '#4fc3ff',
  link: '#9aa7b4', menu: '#b48cff', ota: '#b48cff', group: '#c77dff'
};

function visible(e) {
  // Взаимоисключающие состояния: показываем один визуальный объект, но
  // границы всех объектов, попавших в точку, остаются доступны.
  if (e.layer === 'sign' && layerOn('camera')) return false;
  if (e.layer === 'sign_details' && layerOn('camera')) return false;
  if ((e.id === 'acc_dot' || e.id === 'acc_speed_lbl') && layerOn('limiter')) return false;
  if ((e.id === 'arrow_road' || e.id === 'arrow_img') &&
      (layerOn('anim') || layerOn('presense') || layerOn('car'))) return false;
  if ((e.id === 'nav_dist_lbl' || e.id === 'next_img') &&
      (layerOn('presense') || layerOn('car'))) return false;
  return layerOn(e.layer);
}

function render() {
  stage.innerHTML = '<div id="iconLayer"></div><div id="borderLayer"></div>';
  const iconLayer = document.getElementById('iconLayer');
  const borderLayer = document.getElementById('borderLayer');
  const showBorders = document.getElementById('borders').checked;
  const showGroups = document.getElementById('groups').checked;
  const list = LAYOUT.slice().sort((a, b) => (a.z || 0) - (b.z || 0));

  for (const e of list) {
    if (!visible(e)) continue;

    // Группа — это блок из нескольких LVGL-объектов (например, дорога +
    // стрелка). Иконку не рисует, только общую рамку.
    if (e.kind === 'group') {
      if (showBorders && showGroups) {
        const g = document.createElement('div');
        g.className = 'border group';
        g.dataset.id = e.id;
        g.style.left = e.x + 'px';
        g.style.top = e.y + 'px';
        g.style.width = Math.max(0, e.w) + 'px';
        g.style.height = Math.max(0, e.h) + 'px';
        g.style.setProperty('--bc', BORDER_COLORS.group);
        g.innerHTML = `<span class="tag">${esc(e.id)}</span>`;
        borderLayer.appendChild(g);
      }
      continue;
    }

    // Иконка рисуется один раз: spd_outline и контейнеры только границы.
    if (e.visual !== false) {
      const d = document.createElement('div');
      d.className = 'el ' + e.kind + (e.kind === 'text' || e.kind === 'outline_text' ? ' text' : '');
      d.dataset.id = e.id;
      d.style.left = e.x + 'px';
      d.style.top = e.y + 'px';
      d.style.width = Math.max(0, e.w) + 'px';
      d.style.height = Math.max(0, e.h) + 'px';
      d.style.zIndex = e.z || 1;

      if (e.kind === 'zone') {
        d.style.background = e.color || 'transparent';
        d.style.opacity = '0.55';
        d.style.pointerEvents = 'none';
      } else if (e.kind === 'glow') {
        const col = e.color || '#00cc00';
        d.style.background = e.side === 'left'
          ? `linear-gradient(to right, ${col}, transparent)`
          : `linear-gradient(to left, ${col}, transparent)`;
        d.style.opacity = e.small ? '0.55' : '0.4';
        d.style.pointerEvents = 'none';
      } else if (e.kind === 'bar') {
        const hh = e.id === 'fuel_bar' ? Math.min(e.h || 69, 172) : e.h;
        d.style.height = hh + 'px';
        d.style.top = (e.id === 'fuel_bar' ? 172 - hh : e.y) + 'px';
        d.style.background = '#505050';
      } else if (e.kind === 'bar_bg') {
        d.style.background = '#333';
      } else if (e.kind === 'bar_fill') {
        d.style.background = '#4a90d9';
      } else if (e.kind === 'text') {
        d.style.fontSize = (e.font || 14) + 'px';
        d.style.color = e.color || '#fff';
        d.style.justifyContent = e.align === 'right' ? 'flex-end' : (e.align === 'center' ? 'center' : 'flex-start');
        d.style.alignItems = e.valign === 'center' ? 'center' : 'flex-start';
        // Превышение: одна иконка скорости, но с красной обводкой (spd_outline
        // рисует только границу, чтобы не дублировать текст).
        if (e.id === 'speed_lbl' && layerOn('overspeed')) {
          const ov = byId['spd_outline'];
          d.style.webkitTextStroke = '3px ' + ((ov && ov.color) || '#ff1a1a');
        }
        d.innerHTML = art(e);
      } else if (e.kind === 'squares') {
        d.style.pointerEvents = 'none';
        for (const c of (e.cells || [])) {
          const q = document.createElement('div');
          q.style.cssText = `position:absolute;left:${c.x - e.x}px;top:${c.y - e.y}px;width:${c.w}px;height:${c.h}px;background:${e.color || '#e01414'};border-radius:1px`;
          d.appendChild(q);
        }
      } else {
        d.innerHTML = art(e);
      }
      iconLayer.appendChild(d);
    }

    if (showBorders && e.kind !== 'zone') {
      const b = document.createElement('div');
      b.className = 'border' + (e.kind === 'box' ? ' structural' : '') + (e.dynamic ? ' dynamic' : '');
      b.dataset.id = e.id;
      b.style.left = e.x + 'px';
      b.style.top = e.y + 'px';
      b.style.width = Math.max(0, e.w) + 'px';
      b.style.height = Math.max(0, e.h) + 'px';
      b.style.setProperty('--bc', BORDER_COLORS[e.layer] || '#59d0ff');
      if (e.y < 14) b.classList.add('tag-inside');
      b.innerHTML = `<span class="tag">${esc(e.id)}</span>`;
      borderLayer.appendChild(b);
    }
  }
  applySelection(false);
  applyTransform();
}

function applyTransform() {
  const s = parseFloat(document.getElementById('scale').value) || 1;
  const m = document.getElementById('mirror').checked;
  stage.style.transform = `scale(${s})` + (m ? ' scaleX(-1)' : '');
  wrap.style.width = (640 * s) + 'px';
  wrap.style.height = (172 * s) + 'px';
  stage.classList.toggle('show-grid', document.getElementById('grid').checked);
  stage.classList.toggle('show-labels', document.getElementById('labels').checked);
}

function buildLayers() {
  const box = document.getElementById('layers');
  box.innerHTML = '';
  for (const [id, title, def] of LAYERS) {
    const lab = document.createElement('label');
    lab.innerHTML = `<input type="checkbox" data-layer="${id}" ${def ? 'checked' : ''}> ${esc(title)}`;
    box.appendChild(lab);
  }
  box.addEventListener('change', render);
}

function buildTable() {
  const rows = document.getElementById('rows');
  rows.innerHTML = '';
  const sorted = LAYOUT.slice().sort((a, b) =>
    (a.layer.localeCompare(b.layer)) || (a.y - b.y) || (a.x - b.x));
  for (const e of sorted) {
    const tr = document.createElement('tr');
    tr.dataset.id = e.id;
    tr.dataset.search = (e.id + ' ' + e.ru + ' ' + e.layer).toLowerCase();
    tr.innerHTML = `
      <td class="mono"><span class="row-id"><code>${esc(e.id)}</code>
        <button class="copy" data-copy="${esc(e.copy || e.id)}" title="${e.copy ? 'Копировать состав блока' : 'Копировать имя'}">⧉</button></span></td>
      <td>${esc(e.ru)} ${e.dynamic ? '<span class="pill dyn">dynamic</span>' : ''}</td>
      <td class="num mono">${e.x}</td><td class="num mono">${e.y}</td>
      <td class="num mono">${e.w || '—'}</td><td class="num mono">${e.h || '—'}</td>
      <td>${alignCell(e)}</td>
      <td class="mono">${esc(e.layer)}</td>
      <td class="mono" style="color:#8b949f">${esc(e.source || '—')}</td>`;
    rows.appendChild(tr);
  }
  rows.addEventListener('click', ev => {
    const tr = ev.target.closest('tr[data-id]');
    if (!tr) return;
    selectElement(tr.dataset.id, 'table');
    const b = ev.target.closest('button[data-copy]');
    if (b) copyText(b.dataset.copy);
  });
}

const ALIGN_RU = { left: 'влево', center: 'по центру', right: 'вправо' };
const ALIGN_CODE = { left: 'LV_TEXT_ALIGN_LEFT', center: 'LV_TEXT_ALIGN_CENTER', right: 'LV_TEXT_ALIGN_RIGHT' };

function alignLabel(e) {
  if (e.kind === 'group') return { h: 'блок', v: '—', code: (e.members || []).join(' + ') };
  if (e.kind === 'overlay') return { h: 'центр', v: 'центр', code: 'flex' };
  if (e.kind === 'zone') return { h: 'весь экран', v: '—', code: 'зона' };
  if (e.kind === 'text' && e.img) return { h: 'x,y', v: 'фикс.', code: 'иконка' };
  if (e.kind === 'box') return { h: 'x,y', v: 'фикс.', code: 'контейнер' };
  if (e.kind !== 'text' && e.kind !== 'outline_text') return { h: 'x,y', v: 'фикс.', code: e.img ? 'иконка' : 'натуральный размер' };
  if (e.id === 'sign_lbl' || e.id === 'cm_lim') return { h: 'центр', v: 'центр', code: 'lv_obj_center' };
  const a = e.align || 'left';
  const v = e.valign === 'center' ? 'центр' : 'сверху';
  return { h: ALIGN_RU[a] || a, v, code: e.align ? (ALIGN_CODE[a] || a) : 'по умолчанию' };
}

function alignCell(e) {
  const a = alignLabel(e);
  return `<span><b>${esc(a.h)}</b> / ${esc(a.v)}</span><br><span style="color:#8b949f;font-size:11px" class="mono">${esc(a.code)}</span>`;
}

function scrollRowIntoView(row) {
  const wrap = row.closest('.table-wrap');
  if (!wrap) return;
  const wr = wrap.getBoundingClientRect();
  const rr = row.getBoundingClientRect();
  let delta = 0;
  if (rr.top < wr.top) delta = rr.top - wr.top - 4;
  else if (rr.bottom > wr.bottom) delta = rr.bottom - wr.bottom + 4;
  if (delta) wrap.scrollTo({ top: wrap.scrollTop + delta, behavior: 'auto' });
}

function applySelection(scroll) {
  document.querySelectorAll('.selected').forEach(n => n.classList.remove('selected'));
  if (!selectedId) return false;
  const id = selectedId;
  document.querySelectorAll(`#iconLayer [data-id="${id}"], #borderLayer [data-id="${id}"]`)
    .forEach(n => n.classList.add('selected'));
  const row = document.querySelector(`#rows tr[data-id="${id}"]`);
  if (row) {
    row.classList.add('selected');
    if (scroll) scrollRowIntoView(row);
  }
  return !!row;
}

function selectElement(id, source) {
  if (!byId[id]) return;
  selectedId = id;
  applySelection(source === 'stage' || source === 'hash');
  if (source === 'table') {
    const nodes = document.querySelectorAll(`#iconLayer [data-id="${id}"], #borderLayer [data-id="${id}"]`);
    if (!nodes.length) {
      const e = byId[id];
      if (e.kind === 'group' && !document.getElementById('groups').checked)
        showToast('Включите «блоки», чтобы увидеть рамку блока');
      else
        showToast(`Элемент скрыт слоем «${e.layer}»`);
    }
  }
}

function clearSelection() {
  selectedId = null;
  document.querySelectorAll('.selected').forEach(n => n.classList.remove('selected'));
}

function lineFor(id) {
  const e = byId[id];
  if (!e) return id;
  return `${e.id} (${e.ru}): x=${e.x} y=${e.y} w=${e.w} h=${e.h} — ${e.source || '—'}`;
}

async function copyText(text) {
  let ok = false;
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      ok = true;
    }
  } catch (err) { ok = false; }
  if (!ok) {
    const ta = document.createElement('textarea');
    ta.value = text;
    ta.style.position = 'fixed';
    ta.style.left = '-2000px';
    document.body.appendChild(ta);
    ta.focus(); ta.select();
    try { ok = document.execCommand('copy'); } catch (err) { ok = false; }
    ta.remove();
  }
  showToast(ok ? 'Скопировано: ' + text.split('\n')[0].slice(0, 80) : 'Не удалось скопировать');
}

let toastTimer = null;
function showToast(msg) {
  toast.textContent = msg;
  toast.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => toast.classList.remove('show'), 1600);
}

function markdownAll() {
  let out = '| id | Элемент | x | y | w | h | Выравнивание | Слой | Источник |\n';
  out += '|---|---|---:|---:|---:|---:|---|---|---|\n';
  for (const e of LAYOUT.slice().sort((a, b) => (a.layer.localeCompare(b.layer)) || (a.y - b.y) || (a.x - b.x))) {
    const a = alignLabel(e);
    out += `| \`${e.id}\` | ${e.ru} | ${e.x} | ${e.y} | ${e.w || '—'} | ${e.h || '—'} | ${a.h} / ${a.v} (${a.code}) | ${e.layer} | ${e.source || '—'} |\n`;
  }
  return out;
}

document.getElementById('scale').addEventListener('change', applyTransform);
document.getElementById('mirror').addEventListener('change', applyTransform);
document.getElementById('grid').addEventListener('change', applyTransform);
document.getElementById('borders').addEventListener('change', render);
document.getElementById('groups').addEventListener('change', render);
document.getElementById('labels').addEventListener('change', applyTransform);
document.getElementById('filter').addEventListener('input', ev => {
  const q = ev.target.value.trim().toLowerCase();
  for (const tr of document.querySelectorAll('#rows tr')) {
    tr.style.display = !q || tr.dataset.search.includes(q) ? '' : 'none';
  }
});
document.getElementById('copy-all').addEventListener('click', () => copyText(markdownAll()));
document.getElementById('copy-ids').addEventListener('click', () => copyText(LAYOUT.map(e => e.copy || e.id).join('\n')));
document.getElementById('uncheck-all').addEventListener('click', () => {
  for (const cb of document.querySelectorAll('#layers input')) cb.checked = cb.dataset.layer === 'main';
  render();
});

stage.addEventListener('click', ev => {
  // В точке могут лежать несколько объектов: верхний — клик, нижний — Alt+клик.
  const ids = [...new Set(document.elementsFromPoint(ev.clientX, ev.clientY)
    .filter(n => n.dataset && n.dataset.id)
    .map(n => n.dataset.id))];
  if (!ids.length) { clearSelection(); return; }
  const id = ev.altKey ? ids[ids.length - 1] : ids[0];
  const e = byId[id];
  selectElement(id, 'stage');
  copyText(ev.shiftKey ? lineFor(id) : (e && e.copy ? e.copy : id));
});

document.addEventListener('keydown', ev => {
  if (ev.key === 'Escape') clearSelection();
});

stage.addEventListener('mousemove', ev => {
  const d = ev.target.closest('[data-id]');
  if (!d) { tip.style.display = 'none'; return; }
  const e = byId[d.dataset.id];
  if (!e) return;
  tip.innerHTML = `<div class="id">${esc(e.id)}</div>
    <div class="ru">${esc(e.ru)}</div>
    <div class="meta">x=${e.x}, y=${e.y}, w=${e.w || '—'}, h=${e.h || '—'} · слой ${esc(e.layer)}</div>
    <div class="meta">выравнивание: ${esc(alignLabel(e).h)} / ${esc(alignLabel(e).v)} (${esc(alignLabel(e).code)})</div>
    ${e.members ? `<div class="meta">блок: ${esc(e.members.join(' + '))}</div>` : ''}
    <div class="meta">${esc(e.source || '—')}</div>
    ${e.dynamic ? `<div class="meta">⚠ ${esc(e.dynamic)}</div>` : ''}
    <div class="hint">клик — id верхнего · Shift+клик — строка · Alt+клик — нижний объект</div>`;
  tip.style.display = 'block';
  const pad = 14;
  let x = ev.clientX + pad, y = ev.clientY + pad;
  const r = tip.getBoundingClientRect();
  if (x + r.width > window.innerWidth - 8) x = ev.clientX - r.width - pad;
  if (y + r.height > window.innerHeight - 8) y = ev.clientY - r.height - pad;
  tip.style.left = x + 'px';
  tip.style.top = y + 'px';
});
stage.addEventListener('mouseleave', () => { tip.style.display = 'none'; });

buildLayers();
buildTable();
render();

const hash = location.hash.slice(1);
if (hash && byId[hash]) {
  const e = byId[hash];
  selectElement(hash, 'hash');
  showToast(`${e.id}: x=${e.x} y=${e.y}`);
}
</script>
</body>
</html>
"""


def render_html(elements: list[dict]) -> str:
    icons = IconStore()
    icon_uris: dict[str, str] = {}
    for e in elements:
        img = e.get("img")
        if not img:
            continue
        color = e.get("img_color", "#ffffff")
        key = f"{img}|{color}"
        if key not in icon_uris:
            icon_uris[key] = icons.uri(img, color)

    data = json.dumps(elements, ensure_ascii=False, separators=(",", ":"))
    data = data.replace("</", "<\\/")
    layers = json.dumps([[a, b, c] for a, b, c in LAYERS], ensure_ascii=False)
    uris = json.dumps(icon_uris, ensure_ascii=False, separators=(",", ":"))
    return (HTML_TEMPLATE
            .replace("__LAYOUT__", data)
            .replace("__LAYERS__", layers)
            .replace("__ICONS__", uris))


# ---------------------------------------------------------------------------
# Проверки
# ---------------------------------------------------------------------------

def validate(elements: list[dict], layout: Layout) -> list[str]:
    errors: list[str] = []
    ids = [e["id"] for e in elements]
    dupes = sorted({i for i in ids if ids.count(i) > 1})
    if dupes:
        errors.append("повторяются id: " + ", ".join(dupes))
    for e in elements:
        if e["id"] not in SYNTHETIC and e["id"] not in layout.creations:
            errors.append(f"{e['id']}: нет такого объекта в hud_mockup.c")
        if e["id"] not in SYNTHETIC and layout.first_pos(e["id"]) is None:
            errors.append(f"{e['id']}: не найдены координаты (lv_obj_set_pos)")
        if e["x"] < -1 or e["y"] < -1 or e["x"] + e["w"] > SCREEN_W + 1 or e["y"] + e["h"] > SCREEN_H + 1:
            # динамические/выходящие за край — предупреждение, не ошибка
            print(f"  ! {e['id']}: {e['x']},{e['y']} {e['w']}×{e['h']} выходит за 640×172",
                  file=sys.stderr)
    return errors


def check_lanes(elements: list[dict]) -> list[str]:
    """Геометрия панели полос: знаки внутри панели и ни на что не заезжают.

    Проверяется худший случай — 8 полос (столько присылает протокол максимум):
    знаки стоят плотной группой по центру, не налезают друг на друга и остаются
    читаемыми (>= LANES_MIN_ARROW px). cm_dist намеренно не проверяется: он
    скрыт, пока панель видима.
    """
    errors: list[str] = []
    by = {e["id"]: e for e in elements}

    def rect(name: str):
        e = by.get(name)
        return (e["x"], e["y"], e["w"], e["h"]) if e else None

    def inside(a, b) -> bool:
        return (a[0] >= b[0] and a[1] >= b[1] and
                a[0] + a[2] <= b[0] + b[2] and a[1] + a[3] <= b[1] + b[3])

    def overlap(a, b) -> bool:
        return (a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and
                a[1] < b[1] + b[3] and b[1] < a[1] + a[3])

    panel = rect("lanes_panel")
    if panel is None:
        return ["lanes_panel: нет элемента панели полос"]

    if panel[0] + panel[2] > LANES_RIGHT_LIMIT:
        errors.append(f"lanes_panel: правый край {panel[0] + panel[2]} заходит за "
                      f"x={LANES_RIGHT_LIMIT} (route_lbl / route_time_lbl)")

    arrows = [rect(f"lane_arrow_{i}") for i in range(LANES_MAX_CELLS)]
    if all(a is not None for a in arrows):
        if arrows[0][2] < LANES_MIN_ARROW:
            errors.append(f"lanes_panel: знак {arrows[0][2]} px < {LANES_MIN_ARROW} px "
                          f"при {LANES_MAX_CELLS} полосах")
        for i, a in enumerate(arrows):
            if not inside(a, panel):
                errors.append(f"lane_arrow_{i}: {a} выходит за панель {panel}")
        for i in range(1, LANES_MAX_CELLS):
            if arrows[i][0] < arrows[i - 1][0] + arrows[i - 1][2]:
                errors.append(f"lane_arrow_{i}: нахлёст с lane_arrow_{i - 1}")
        # Группа знаков должна быть по центру панели (допуск 1 px на нечётную ширину).
        left = arrows[0][0] - panel[0]
        right = panel[0] + panel[2] - (arrows[-1][0] + arrows[-1][2])
        if abs(left - right) > 1:
            errors.append(f"lanes_panel: группа знаков не по центру (слева {left} px, "
                          f"справа {right} px)")
    else:
        errors.append("lanes_panel: нет элементов lane_arrow_0..7")

    for i in range(LANES_MAX_CELLS):
        name = f"lane_kind_{i}"
        r = rect(name)
        if r is None:
            errors.append(f"{name}: нет элемента")
        elif not inside(r, panel):
            errors.append(f"{name}: {r} выходит за панель {panel}")

    # acc_speed_lbl намеренно заходит на 5 px под панель полос (x=148, правый край 215):
    # сдвинут вправо, чтобы отойти от acc_dot, — нахлёст не ошибка.
    for other in ("route_lbl", "route_time_lbl", "cm_eye", "cm_sq"):
        o = rect(other)
        if o and overlap(panel, o):
            errors.append(f"lanes_panel: перекрывает {other} {o}")

    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description="Интерактивная раскладка HUD → docs/hud_layout.html")
    ap.add_argument("--check", action="store_true", help="не писать файл, проверить актуальность")
    ap.add_argument("--open", action="store_true", help="открыть результат в браузере")
    args = ap.parse_args()

    layout = Layout()
    elements = build_elements(layout)
    errors = validate(elements, layout)
    errors += check_lanes(elements)
    if errors:
        for err in errors:
            print("ошибка: " + err, file=sys.stderr)
        return 1

    html = render_html(elements)
    if args.check:
        if not OUT.exists():
            print(f"{OUT.relative_to(ROOT)} отсутствует: запустите python3 tools/gen_hud_layout.py",
                  file=sys.stderr)
            return 1
        if OUT.read_text(encoding="utf-8") != html:
            print(f"{OUT.relative_to(ROOT)} устарел: запустите python3 tools/gen_hud_layout.py",
                  file=sys.stderr)
            return 1
        print(f"ok: {OUT.relative_to(ROOT)} актуален ({len(elements)} элементов)")
        return 0

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(html, encoding="utf-8")
    print(f"записано: {OUT.relative_to(ROOT)} ({len(elements)} элементов, {len(html)} байт)")
    if args.open:
        webbrowser.open(OUT.as_uri())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

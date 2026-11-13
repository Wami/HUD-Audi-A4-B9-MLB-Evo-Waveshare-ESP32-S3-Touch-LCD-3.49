#!/usr/bin/env python3
"""
gen_lane_images.py — знаки полос перед манёвром и пиктограммы типа полосы для HUD
-----------------------------------------------------------------------------------
Рисует 13 знаков полос (G12/G2, spec §6.7) и 4 пиктограммы типа полосы
(автобус / трамвай / вело / такси) как альфа-маски LV_IMG_CF_ALPHA_4BIT.
Цвет в прошивке задаётся перекраской (lv_draw_img_dsc_t.recolor): рекомендованная
полоса — акцент навигации, остальные — серый.

Стиль — как у знаков полос Яндекс.Навигатора (примеры: /tmp/opencode/ya_lines/
clusters): высокий знак от нижнего края, хвост с круглыми торцами растёт от
центра полосы, изгиб плавный, головка — небольшая скруглённая треугольная.
Поэтому все знаки начинаются в центре низа (x=10, y=38 схемы 20x40): два знака
составной полосы рисуются поверх друг друга и дают одну стрелку с веткой.

Знаки генерируются в четырёх ширинах (40, 35, 30, 25 px) при постоянной высоте
48 px: прошивка берёт самый широкий набор, при котором группа влезает в панель
при текущем числе полос. Масштабировать маску зумом нельзя — LVGL читает
ALPHA_4BIT построчно 1:1, поэтому каждая ширина — отдельная маска (данных
немного: 4 бита на пиксель).

Пропорции повторяют и схему protocol/tools/lane_glyphs.py: у поворота «из
противоположного ряда» хвост начинается со смещением в другую сторону, поэтому
leftfromright / rightfromleft не равны left90 / right90.

Выход: waveshare_hud_mockup/hud_lane_images.c / hud_lane_images.h
        + tools/preview_lanes.png
Запуск из корня репозитория: python3 tools/gen_lane_images.py   (нужен Pillow)
"""
import math
import os

from PIL import Image, ImageDraw, ImageFont

TOOLS = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(TOOLS, "..", "waveshare_hud_mockup")      # папка скетча

ARROW_WIDTHS = [40, 35, 30, 25]  # убывание: прошивка берёт первый, влезающий в панель
ARROW_H = 48                     # высота знака: от нижнего края экрана до верха панели
KW, KH = 18, 14                  # пиктограмма типа полосы
KGW, KGH = 14.0, 10.0            # схема пиктограммы (рисуем в ней, растягиваем до KW×KH)
S = 8                            # суперсэмплинг

GW, GH = 20.0, 40.0              # схема знака: ширина x, высота y (y вниз)
STROKE = 0.075                   # толщина хвоста, доля высоты
HEAD_W = 0.21                    # ширина головки, доля высоты (clamp — доля ширины)
HEAD_L = 0.16                    # длина головки, доля высоты
CORNER = 5.0                     # радиус скругления изгиба, клетки схемы 20x40

# Индекс = бит mask. Путь — ломаная в схеме 20x40 от центра низа, головка на конце.
GLYPHS = [
    ("straight",       [(10, 38), (10, 3)]),
    ("left45",         [(10, 38), (10, 18), (4.4, 5.5)]),
    ("left90",         [(10, 38), (10, 9), (1.6, 9)]),
    ("left135",        [(10, 38), (10, 6), (2.4, 19)]),
    ("left180",        [(10, 38), (10, 6), (3.4, 6), (3.4, 26)]),
    ("right45",        [(10, 38), (10, 18), (15.6, 5.5)]),
    ("right90",        [(10, 38), (10, 9), (18.4, 9)]),
    ("right135",       [(10, 38), (10, 6), (17.6, 19)]),
    ("right180",       [(10, 38), (10, 6), (16.6, 6), (16.6, 26)]),
    ("leftshift",      [(10, 38), (10, 28), (5.6, 12), (5.6, 5)]),
    ("rightshift",     [(10, 38), (10, 28), (14.4, 12), (14.4, 5)]),
    ("leftfromright",  [(14, 38), (14, 24), (10, 9), (1.6, 9)]),
    ("rightfromleft",  [(6, 38), (6, 24), (10, 9), (18.4, 9)]),
]

KINDS = ["bus", "tram", "bike", "taxi"]     # kind 1..4

# Расшифровка для превью — чтобы на знак можно было ссылаться в переписке.
HINTS = {
    "straight": "прямо",
    "left45": "плавно влево",
    "left90": "налево",
    "left135": "резко влево",
    "left180": "разворот влево",
    "right45": "плавно вправо",
    "right90": "направо",
    "right135": "резко вправо",
    "right180": "разворот вправо",
    "leftshift": "перестроение влево",
    "rightshift": "перестроение вправо",
    "leftfromright": "налево из правого ряда",
    "rightfromleft": "направо из левого ряда",
}

KIND_HINTS = {"bus": "автобус", "tram": "трамвай", "bike": "вело", "taxi": "такси"}


def _font(px, bold=False):
    """Шрифт для подписей превью; без системного TTF — встроенный."""
    names = ("DejaVuSans-Bold.ttf", "LiberationSans-Bold.ttf") if bold else \
            ("DejaVuSans.ttf", "LiberationSans-Regular.ttf")
    for d in ("/usr/share/fonts/truetype/dejavu", "/usr/share/fonts/truetype/liberation"):
        for n in names:
            path = os.path.join(d, n)
            if os.path.exists(path):
                return ImageFont.truetype(path, px)
    return ImageFont.load_default()


def canvas(w, h):
    return Image.new("L", (w * S, h * S), 0)


def down(im, w, h):
    return im.resize((w, h), Image.LANCZOS)


def round_path(pts, radius, steps=12):
    """Скруглённые изгибы: каждый внутренний узел заменяется дугой радиуса radius."""
    if len(pts) < 3:
        return [(float(x), float(y)) for x, y in pts]
    out = [(float(pts[0][0]), float(pts[0][1]))]
    for i in range(1, len(pts) - 1):
        p0, p1, p2 = pts[i - 1], pts[i], pts[i + 1]
        v1 = (p0[0] - p1[0], p0[1] - p1[1])
        v2 = (p2[0] - p1[0], p2[1] - p1[1])
        l1, l2 = math.hypot(*v1), math.hypot(*v2)
        if not l1 or not l2:
            out.append((float(p1[0]), float(p1[1])))
            continue
        d = min(radius, l1 / 2, l2 / 2)
        a = (p1[0] + v1[0] / l1 * d, p1[1] + v1[1] / l1 * d)
        b = (p1[0] + v2[0] / l2 * d, p1[1] + v2[1] / l2 * d)
        for k in range(steps + 1):
            t = k / steps
            u = 1 - t
            out.append((u * u * a[0] + 2 * u * t * p1[0] + t * t * b[0],
                        u * u * a[1] + 2 * u * t * p1[1] + t * t * b[1]))
    out.append((float(pts[-1][0]), float(pts[-1][1])))
    return out


def lane_glyph(pts, w, h=ARROW_H):
    """Знак полосы: скруглённая ломаная с круглыми торцами + головка на конце.

    Толщина линии и головка заданы в пикселях маски, поэтому при разной ширине
    штрих остаётся одинаковым (схема 20x40 растягивается только по координатам).
    """
    im = canvas(w, h)
    d = ImageDraw.Draw(im)
    sx, sy = w / GW, h / GH
    p = [(x * sx * S, y * sy * S) for x, y in round_path(pts, CORNER)]
    sw = max(2, int(round(h * STROKE))) * S
    d.line(p, fill=255, width=sw, joint="curve")
    r = sw / 2
    d.ellipse([p[0][0] - r, p[0][1] - r, p[0][0] + r, p[0][1] + r], fill=255)

    tx, ty = p[-1]
    px, py = p[-2]
    ang = math.atan2(ty - py, tx - px)
    vx, vy = math.cos(ang), math.sin(ang)
    nx, ny = -vy, vx
    hl = h * HEAD_L * S
    hw = min(h * HEAD_W, w * 0.44) / 2 * S
    tri = [(tx, ty),
           (tx - vx * hl + nx * hw, ty - vy * hl + ny * hw),
           (tx - vx * hl - nx * hw, ty - vy * hl - ny * hw)]
    d.polygon(tri, fill=255)
    # обводка тем же цветом скругляет углы головки — как в Яндекс.Навигаторе
    d.line(tri + [tri[0]], fill=255, width=max(1, int(round(0.06 * h * S))), joint="curve")

    return down(im, w, h)


class Scaled:
    """ImageDraw в схеме пиктограммы KGW×KGH → в пиксели KW×KH с суперсэмплингом."""

    def __init__(self, dr):
        self._d = dr
        self.sx = KW / KGW
        self.sy = KH / KGH

    def _pts(self, xy):
        return [(x * self.sx * S, y * self.sy * S) for x, y in xy]

    def _w(self, kw):
        return max(1, int(round(kw.get("width", 1) * min(self.sx, self.sy) * S)))

    def line(self, xy, **kw):
        self._d.line(self._pts(xy), width=self._w(kw), fill=kw.get("fill", 255), joint="curve")

    def ellipse(self, xy, **kw):
        x0, y0, x1, y1 = xy
        self._d.ellipse([x0 * self.sx * S, y0 * self.sy * S,
                         x1 * self.sx * S, y1 * self.sy * S],
                        fill=kw.get("fill", 255), outline=kw.get("outline", 255),
                        width=self._w(kw))

    def rounded_rectangle(self, xy, radius=0, **kw):
        x0, y0, x1, y1 = xy
        self._d.rounded_rectangle([x0 * self.sx * S, y0 * self.sy * S,
                                   x1 * self.sx * S, y1 * self.sy * S],
                                  radius=radius * min(self.sx, self.sy) * S,
                                  fill=kw.get("fill", 255), outline=kw.get("outline", 255),
                                  width=self._w(kw))

    def erode(self, xy, radius=0):
        """Вырез (чёрное) внутри заливки — окна, фары, шашечки."""
        x0, y0, x1, y1 = xy
        self._d.rounded_rectangle([x0 * self.sx * S, y0 * self.sy * S,
                                   x1 * self.sx * S, y1 * self.sy * S],
                                  radius=radius * min(self.sx, self.sy) * S, fill=0)


def kind_bus(d):
    """Автобус: заливной кузов, два окна, колёса."""
    d.rounded_rectangle([1, 0.5, 13, 7], radius=1.2)
    d.erode([2.6, 2, 6.2, 4.4], 0.5)
    d.erode([7.8, 2, 11.4, 4.4], 0.5)
    for cx in (3.6, 10.4):
        d.ellipse([cx - 1.3, 7, cx + 1.3, 9.6])


def kind_tram(d):
    """Трамвай: лоб вагона с двумя окнами и фарой (как в Яндекс.Навигаторе)."""
    d.rounded_rectangle([2, 0.5, 12, 9.5], radius=2)
    d.erode([3.6, 2.2, 6.4, 5.2], 0.6)
    d.erode([7.6, 2.2, 10.4, 5.2], 0.6)
    d.erode([6.3, 7, 7.7, 8.4], 0.4)


def kind_bike(d):
    """Велосипед: два колеса, рама и руль."""
    d.ellipse([0.8, 5, 5, 9.2], fill=255)
    d.ellipse([9, 5, 13.2, 9.2], fill=255)
    d.erode([2.2, 6.4, 3.6, 7.8], 0.5)
    d.erode([10.4, 6.4, 11.8, 7.8], 0.5)
    d.line([(2.9, 7.1), (7, 3), (11.1, 7.1)], width=1.2)
    d.line([(7, 3), (10.2, 3)], width=1.2)


def kind_taxi(d):
    """Такси: заливной кузов с крышей, шашечки и колёса."""
    d.rounded_rectangle([0.8, 3.4, 13.2, 8.4], radius=1.4)
    d.rounded_rectangle([4.2, 1, 9.8, 3.6], radius=0.8)
    d.erode([2.6, 5, 5, 6.4], 0.3)
    d.erode([5.4, 5, 7.8, 6.4], 0.3)
    d.erode([8.2, 5, 10.6, 6.4], 0.3)
    for cx in (3.6, 10.4):
        d.ellipse([cx - 1.2, 8, cx + 1.2, 10.4])
        d.erode([cx - 0.4, 8.8, cx + 0.4, 9.6], 0.3)


KIND_DRAW = {"bus": kind_bus, "tram": kind_tram, "bike": kind_bike, "taxi": kind_taxi}


def kind_img(name):
    im = canvas(KW, KH)
    KIND_DRAW[name](Scaled(ImageDraw.Draw(im)))
    return down(im, KW, KH)


def pack4(im):
    w, h = im.size
    px = im.tobytes()
    out = bytearray()
    for y in range(h):
        row = px[y * w:(y + 1) * w]
        for x in range(0, w, 2):
            a = (row[x] + 8) // 17
            b = (row[x + 1] + 8) // 17 if x + 1 < w else 0
            out.append((min(a, 15) << 4) | min(b, 15))
    return bytes(out)


def emit(f, name, im, total):
    data = pack4(im)
    rows = [", ".join(f"0x{b:02x}" for b in data[i:i + 24]) for i in range(0, len(data), 24)]
    f.write(f"static const uint8_t {name}_map[] = {{\n    " + ",\n    ".join(rows) + "\n};\n")
    f.write(f"static const lv_img_dsc_t img_{name} = {{\n    .header.cf = LV_IMG_CF_ALPHA_4BIT, "
            f".header.always_zero = 0, .header.reserved = 0,\n    .header.w = {im.width}, "
            f".header.h = {im.height}, .data_size = {len(data)}, .data = {name}_map,\n}};\n\n")
    return total + len(data)


def main():
    arrows = {(w, n): lane_glyph(p, w) for w in ARROW_WIDTHS for n, p in GLYPHS}
    kinds = [(n, kind_img(n)) for n in KINDS]

    total = 0
    with open(os.path.join(OUT, "hud_lane_images.c"), "w") as f:
        f.write("/* Сгенерировано tools/gen_lane_images.py — не править вручную */\n")
        f.write('#define LV_LVGL_H_INCLUDE_SIMPLE\n#include "lvgl.h"\n#include "hud_lane_images.h"\n\n')
        for w in ARROW_WIDTHS:
            for n, _ in GLYPHS:
                total = emit(f, f"lane{w}_{n}", arrows[(w, n)], total)
        for n, im in kinds:
            total = emit(f, f"lanekind_{n}", im, total)
        for w in ARROW_WIDTHS:
            f.write(f"static const lv_img_dsc_t *const lane_arrows_{w}[13] = {{\n")
            for n, _ in GLYPHS:
                f.write(f"    &img_lane{w}_{n},\n")
            f.write("};\n\n")
        f.write(f"const LaneArrowSet lane_arrow_sets[{len(ARROW_WIDTHS)}] = {{\n")
        for w in ARROW_WIDTHS:
            f.write(f"    {{ lane_arrows_{w}, {w}, {ARROW_H} }},\n")
        f.write("};\n\n")
        f.write("const lv_img_dsc_t *const lane_kind_imgs[4] = {\n")
        for n, _ in kinds:
            f.write(f"    &img_lanekind_{n},\n")
        f.write("};\n")

    with open(os.path.join(OUT, "hud_lane_images.h"), "w") as f:
        f.write("/* Сгенерировано tools/gen_lane_images.py — не править вручную */\n"
                "#ifndef HUD_LANE_IMAGES_H\n#define HUD_LANE_IMAGES_H\n#include \"lvgl.h\"\n\n"
                f"#define LANE_ARROW_IMG_H {ARROW_H}\n"
                f"#define LANE_KIND_IMG_W {KW}\n#define LANE_KIND_IMG_H {KH}\n\n"
                f"#define LANE_ARROW_SET_COUNT {len(ARROW_WIDTHS)}\n\n"
                "/* Набор знаков одной ширины: индекс = бит mask (spec §6.7).\n"
                "   Все знаки растут от центра низа, поэтому два знака составной полосы\n"
                "   рисуются поверх друг друга и дают одну стрелку с веткой. */\n"
                "typedef struct { const lv_img_dsc_t *const *imgs; uint8_t w, h; } LaneArrowSet;\n\n"
                "/* Наборы по убыванию ширины: прошивка берёт первый, влезающий в панель */\n"
                "extern const LaneArrowSet lane_arrow_sets[LANE_ARROW_SET_COUNT];\n\n"
                "/* 4 пиктограммы типа полосы: 1 автобус, 2 трамвай, 3 вело, 4 такси */\n"
                "extern const lv_img_dsc_t *const lane_kind_imgs[4];\n\n"
                "#endif\n")

    # превью с подписями: индекс бита mask + имя знака + русская расшифровка
    z, zk, pad, cols = 3, 8, 10, 5
    w = ARROW_WIDTHS[0]
    f_name = _font(13, bold=True)
    f_hint = _font(12)
    f_head = _font(15, bold=True)
    lab_h = 34
    cell_w = w * z
    cell_h = ARROW_H * z + lab_h
    rows = (len(GLYPHS) + cols - 1) // cols
    kcell_w = KW * zk
    kcell_h = KH * zk + lab_h

    sheet_w = max(cols * (cell_w + pad) + pad, 4 * (kcell_w + pad) + pad)
    sheet_h = 30 + rows * (cell_h + pad) + pad + kcell_h + pad
    sheet = Image.new("RGB", (sheet_w, sheet_h), (32, 36, 44))
    d = ImageDraw.Draw(sheet)
    d.text((pad, 8), "генератор знаков полос — ширина 40 px (индекс = бит mask в G12)",
           font=f_head, fill=(224, 232, 240))

    def label(cx, y, name, hint):
        d.text((cx, y), name, font=f_name, fill=(212, 222, 232), anchor="mt")
        d.text((cx, y + 16), hint, font=f_hint, fill=(140, 154, 168), anchor="mt")

    y0 = 30
    for i, (n, _) in enumerate(GLYPHS):
        im = arrows[(w, n)]
        big = im.resize((cell_w, ARROW_H * z), Image.LANCZOS)
        tile = Image.new("RGB", big.size, (0, 0, 0))
        tile.paste(Image.new("RGB", big.size, (255, 255, 255)), (0, 0), big)
        x = pad + (i % cols) * (cell_w + pad)
        y = y0 + (i // cols) * (cell_h + pad)
        sheet.paste(tile, (x, y))
        label(x + cell_w // 2, y + ARROW_H * z + 3, f"{i} {n}", HINTS[n])

    yk = y0 + rows * (cell_h + pad) + pad
    for i, (n, im) in enumerate(kinds):
        big = im.resize((kcell_w, KH * zk), Image.LANCZOS)
        tile = Image.new("RGB", big.size, (0, 0, 0))
        tile.paste(Image.new("RGB", big.size, (200, 208, 216)), (0, 0), big)
        x = pad + i * (kcell_w + pad)
        sheet.paste(tile, (x, yk))
        label(x + kcell_w // 2, yk + KH * zk + 3, f"kind {i + 1} {n}", KIND_HINTS[n])

    sheet.save(os.path.join(TOOLS, "preview_lanes.png"))
    print(f"знаков {len(GLYPHS)} × {len(ARROW_WIDTHS)} ширин, пиктограмм {len(kinds)}, "
          f"данных {total} байт")


if __name__ == "__main__":
    main()

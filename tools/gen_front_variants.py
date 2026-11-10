#!/usr/bin/env python3
"""gen_front_variants.py — варианты «машины впереди» (вид сзади в перспективе).

Только для выбора дизайна: прошивку и hud_images.c не трогает. Рисует два набора
силуэтов в реальном окружении блока ACC/LKA (полосы, дуги, капот приглушены):
  * набор 1 — базовые 16 (tools/preview_front_variants*.png);
  * набор 2 — 20 вариантов «одно стекло, средние уши, без спорта/диффузоров»
    (tools/preview_front_variants2*.png).

Запуск из корня репозитория: python3 tools/gen_front_variants.py
"""
import math, os
from PIL import Image, ImageDraw, ImageFont
import gen_hud_images as g

TOOLS = os.path.dirname(os.path.abspath(__file__))
CW, CH = 60, 35          # ближний размер машины (img_assist_front_0)
S = 8
GREEN = (0x4a, 0xd9, 0x4a)

# ------------------------------------------------------------------ примитивы
def canvas(w=CW, h=CH):
    return Image.new("L", (w * S, h * S), 0)

def P(seq):
    return [(x * S, y * S) for x, y in seq]

def line(d, seq, lw=1.5, v=255):
    d.line(P(seq), fill=v, width=max(1, int(round(lw * S))), joint="curve")

def closed(d, seq, lw=1.3, v=255):
    line(d, list(seq) + [seq[0]], lw, v)

def rect(d, box, r=0.0, lw=1.3, v=255):
    x0, y0, x1, y1 = box
    w = max(1, int(round(lw * S)))
    if r > 0:
        d.rounded_rectangle([x0 * S, y0 * S, x1 * S, y1 * S], radius=r * S, outline=v, width=w)
    else:
        d.rectangle([x0 * S, y0 * S, x1 * S, y1 * S], outline=v, width=w)

def fill_rect(d, box, r=0.0, v=255):
    x0, y0, x1, y1 = box
    if r > 0:
        d.rounded_rectangle([x0 * S, y0 * S, x1 * S, y1 * S], radius=r * S, fill=v)
    else:
        d.rectangle([x0 * S, y0 * S, x1 * S, y1 * S], fill=v)

def disc(d, cx, cy, r, v=255):
    d.ellipse([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S], fill=v)

def ring(d, cx, cy, r, lw=1.2, v=255):
    d.ellipse([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S],
              outline=v, width=max(1, int(round(lw * S))))

def quad(p0, p1, p2, n=14):
    out = []
    for i in range(n + 1):
        t = i / n
        out.append(((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
                    (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1]))
    return out

def arc_pts(cx, cy, r, a0, a1, n=8):
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
             cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]

# ------------------------------------------------------------------ машина
def draw_car(p):
    """Один вариант: контур сзади. Все координаты — логические 60x35."""
    p = {**BASE, **p}
    im = canvas()
    d = ImageDraw.Draw(im)
    cx = CW / 2
    lw  = p.get("lw", 1.5)
    bw  = p.get("bw", 1.9)
    by  = p.get("by", 32.5)
    sy  = p.get("sy", 13.5)
    bht = p.get("bht", 25.0)
    tuck = p.get("tuck", 23.0)
    fnd  = p.get("fender", 3.2)
    ry  = p.get("ry", 3.0)
    rh  = p.get("rh", 12.0)
    cb  = p.get("cb", 17.0)
    rr  = p.get("rr", 1.6)
    mir = p.get("mir", 2.5)

    # --- борта кузова: сужение к низу + выпуклость крыла (fender) ---
    for s in (-1, 1):
        path = quad((cx + s * tuck, by), (cx + s * (bht + fnd), (sy + by) * 0.56),
                    (cx + s * bht, sy))
        line(d, path, bw)
        disc(d, cx + s * tuck, by, 1.0)          # скруглить нижний торец

    # --- пояс с зеркалами ---
    if p.get("shoulder", True):
        line(d, [(cx - bht - mir, sy), (cx + bht + mir, sy)], lw)
        if mir:
            line(d, [(cx - bht, sy - 0.7), (cx - bht - mir, sy - 0.7)], lw * 0.9)
            line(d, [(cx + bht, sy - 0.7), (cx + bht + mir, sy - 0.7)], lw * 0.9)

    # --- кабина с крышей ---
    if rr > 0:
        line(d, [(cx - cb, sy), (cx - rh, ry + rr)], lw)
        line(d, [(cx + cb, sy), (cx + rh, ry + rr)], lw)
        line(d, arc_pts(cx - rh + rr, ry + rr, rr, 180, 270), lw)
        line(d, arc_pts(cx + rh - rr, ry + rr, rr, 270, 360), lw)
        line(d, [(cx - rh + rr, ry), (cx + rh - rr, ry)], lw)
    else:
        line(d, [(cx - cb, sy), (cx - rh, ry), (cx + rh, ry), (cx + cb, sy)], lw)

    # --- заднее стекло (всегда одно) ---
    win = p.get("window", "trap")
    if win:
        wb = p.get("win_b", 1.6)
        wt = p.get("win_t", 1.6)
        sh = p.get("win_shrink", 1.6)
        y0, y1 = sy - wb, ry + wt
        def hw(y):
            return rh + (cb - rh) * (y - ry) / (sy - ry)
        if win == "round":
            hb = hw(y0) - sh
            rect(d, (cx - hb, y1, cx + hb, y0), r=2.6, lw=lw * 0.85)
        elif win == "hex":
            cut, dpt = 3.0, 2.2
            hb = hw(y0) - sh
            ht = hw(y1) - sh
            hl = hw(y1 + dpt) - sh
            closed(d, [(cx - hb, y0), (cx - hl, y1 + dpt), (cx - ht + cut, y1),
                       (cx + ht - cut, y1), (cx + hl, y1 + dpt), (cx + hb, y0)], lw * 0.85)
        else:
            closed(d, [(cx - hw(y0) + sh, y0), (cx - hw(y1) + sh, y1),
                       (cx + hw(y1) - sh, y1), (cx + hw(y0) - sh, y0)], lw * 0.85)
            if p.get("split"):
                line(d, [(cx, y1), (cx, y0)], lw * 0.8)

    # --- фонари ---
    ly = p.get("ly", sy + 4.2)
    lh = p.get("lh", 1.8)
    style = p.get("lights", "blocks")
    if style == "blocks":
        for s in (-1, 1):
            x0, x1 = sorted((cx + s * bht * 0.74, cx + s * bht * 0.30))
            line(d, [(x0, ly), (x1, ly)], lh)
    elif style == "block2":
        for s in (-1, 1):
            x0, x1 = sorted((cx + s * bht * 0.76, cx + s * bht * 0.44))
            line(d, [(x0, ly), (x1, ly)], lh)
            x2, x3 = sorted((cx + s * bht * 0.40, cx + s * bht * 0.26))
            line(d, [(x2, ly), (x3, ly)], lh * 0.7)
    elif style == "bar":
        gap = p.get("bar_gap", 3.0)
        line(d, [(cx - bht * 0.78, ly), (cx - gap, ly)], lh)
        line(d, [(cx + gap, ly), (cx + bht * 0.78, ly)], lh)
    elif style == "wide":
        line(d, [(cx - bht * 0.82, ly), (cx + bht * 0.82, ly)], lh)
    elif style == "l":
        for s in (-1, 1):
            xo, xi = cx + s * bht * 0.76, cx + s * bht * 0.42
            line(d, [(min(xo, xi), ly), (max(xo, xi), ly)], lh)
            line(d, [(xo, ly), (xo, ly + 2.2)], lh)
    elif style == "round":
        for s in (-1, 1):
            disc(d, cx + s * bht * 0.56, ly, 1.7)
    elif style == "ring":
        for s in (-1, 1):
            ring(d, cx + s * bht * 0.56, ly, 2.0, lw)
    elif style == "vbars":
        for s in (-1, 1):
            for k in (0.44, 0.60):
                x = cx + s * bht * k
                line(d, [(x, ly - 1.6), (x, ly + 1.6)], lh)
    elif style == "dots":
        for s in (-1, 1):
            for k in (0.30, 0.48, 0.66):
                disc(d, cx + s * bht * k, ly, 0.85)
    elif style == "thin":
        for s in (-1, 1):
            x0, x1 = sorted((cx + s * bht * 0.80, cx + s * bht * 0.34))
            line(d, [(x0, ly), (x1, ly)], lh * 0.7)

    # --- бампер ---
    byy = p.get("bump_y", 28.6)
    bstyle = p.get("bumper", "line")
    if bstyle == "line":
        line(d, [(cx - bht * 0.55, byy), (cx + bht * 0.55, byy)], lw)
    elif bstyle == "slim":
        line(d, [(cx - bht * 0.50, byy), (cx + bht * 0.50, byy)], lw * 0.7)
    elif bstyle == "lip":
        line(d, [(cx - bht * 0.30, byy), (cx + bht * 0.30, byy)], lw)
    elif bstyle == "step":
        line(d, [(cx - bht * 0.66, byy - 1.2), (cx - bht * 0.22, byy - 1.2)], lw)
        line(d, [(cx + bht * 0.22, byy - 1.2), (cx + bht * 0.66, byy - 1.2)], lw)
        line(d, [(cx - bht * 0.44, byy + 1.2), (cx + bht * 0.44, byy + 1.2)], lw)
    elif bstyle == "double":
        line(d, [(cx - bht * 0.58, byy), (cx + bht * 0.58, byy)], lw * 0.8)
        line(d, [(cx - bht * 0.40, byy + 2.0), (cx + bht * 0.40, byy + 2.0)], lw * 0.8)
    elif bstyle == "diffuser":
        line(d, [(cx - bht * 0.62, byy), (cx + bht * 0.62, byy)], lw)
        for k in range(-3, 4):
            x = cx + k * bht * 0.16
            line(d, [(x, byy), (x, byy + 1.7)], lw * 0.8)
    elif bstyle == "none":
        pass

    # --- номерной знак ---
    plate = p.get("plate", True)
    if plate:
        if plate == "wide":
            pw, ph = 6.6, 2.2
        elif plate == "square":
            pw, ph = 2.6, 2.6
        else:
            pw, ph = p.get("plate_w", 5.2), p.get("plate_h", 2.4)
        rect(d, (cx - pw, byy - ph - 1.4, cx + pw, byy - 1.4), r=0.5, lw=lw * 0.8)

    # --- колёса / рейлинги ---
    if p.get("wheels", False):
        for s in (-1, 1):
            fill_rect(d, (cx + s * (tuck + 0.4) - 1.6, by - 3.0,
                          cx + s * (tuck + 0.4) + 1.6, by + 0.8), r=0.6)
    if p.get("rails", False):
        for s in (-1, 1):
            line(d, [(cx + s * rh * 0.62, ry), (cx + s * rh * 0.62, ry - 1.3)], lw * 0.8)
    if p.get("spoiler", False):
        line(d, [(cx - rh - 0.8, ry - 1.4), (cx + rh + 0.8, ry - 1.4)], lw * 0.8)

    return im.resize((CW, CH), Image.LANCZOS)

# ------------------------------------------------------------------ пресеты
BASE = dict(rr=2.0, mir=2.5, tuck=23.0, fender=3.2, wheels=False)

# Набор 1 — исходные 16 (для истории).
STYLES = [
    ("Классика",      dict()),
    ("Седан",         dict(ry=2.6, rh=13.5, cb=18.0, bumper="step", plate=True)),
    ("Купе",          dict(ry=4.6, rh=13.0, cb=18.5, lights="l", plate=False, spoiler=True)),
    ("Хэтчбек",       dict(ry=2.0, rh=14.5, cb=18.0, rr=2.4, lights="bar", plate=True)),
    ("Кроссовер",     dict(ry=1.6, rh=14.0, cb=18.5, sy=13.0, bht=26.0, fender=4.0,
                           rails=True, lights="bar", lh=2.0, wheels=True)),
    ("Универсал",     dict(ry=1.8, rh=15.5, cb=18.5, split=True, lights="blocks")),
    ("Круглый",       dict(fender=4.2, rr=3.6, window="round", lights="round", bumper="line")),
    ("Угловатый",     dict(rr=0.35, lights="thin", plate=False, bumper="step")),
    ("Широкие уши",   dict(bht=23.0, tuck=21.0, mir=5.5, rh=12.0, lights="blocks")),
    ("LED-бар",       dict(lights="bar", lh=1.2, bar_gap=2.0, plate=False)),
    ("Два стекла",    dict(split=True, lights="round", ry=2.8)),
    ("Диффузор",      dict(bumper="diffuser", lights="blocks", plate=False, wheels=True)),
    ("Спойлер",       dict(spoiler=True, lights="thin", ry=4.0, rh=13.5, plate=False)),
    ("Компакт",       dict(bht=22.0, tuck=20.5, rh=10.5, cb=15.0, ry=3.5)),
    ("Фургон",        dict(ry=1.2, rh=15.0, cb=19.0, sy=12.5, rr=0.8,
                           window="round", split=True, lights="bar")),
    ("Спорт",         dict(bht=27.0, tuck=24.5, ry=5.0, rh=13.5, cb=19.5,
                           lights="l", bumper="diffuser", plate=False,
                           wheels=True, spoiler=True)),
]

# Набор 2 — силуэт как в прошивке (car_outline с taper), одно стекло, средние уши.
BASEC = dict(w=48.5, h=31.0, top=1.5, t=1.85,
             cab=0.40, body=0.82, roof=0.23, cab_bot=0.33, mir=0.545,
             body_h=0.47, taper=0.12, body_r=0.09, roof_r=0.0,
             window="trap", win_b=2.0, win_t=1.2, win_shrink=2.0,
             lights="blocks", lyf=0.58, lh=1.7, light_out=0.40, light_in=0.20,
             bumper="short", bumpf=0.71, bump_h=0.14,
             plate="none", wheels=True, wheel_out=0.45, wheel_in=0.27)


def draw_current(p):
    """Силуэт как в прошивке (car_outline с taper), с вариациями деталей."""
    p = {**BASEC, **p}
    im = Image.new("L", (96 * S, 65 * S), 0)
    d = ImageDraw.Draw(im)
    cx = 48.0
    w, h, top, t = p["w"], p["h"], p["top"], p["t"]
    cab_b = top + h * p["cab"]
    body_b = top + h * p["body"]
    roof_y = top + t / 2
    roof_h = w * p["roof"]
    cab_h = w * p["cab_bot"]
    mir_h = w * p["mir"]
    body_h = w * p["body_h"]

    # кабина
    if p.get("roof_r", 0) > 0:
        rr = p["roof_r"]
        line(d, [(cx - cab_h, cab_b), (cx - roof_h, roof_y + rr)], t)
        line(d, [(cx + cab_h, cab_b), (cx + roof_h, roof_y + rr)], t)
        line(d, arc_pts(cx - roof_h + rr, roof_y + rr, rr, 180, 270), t)
        line(d, arc_pts(cx + roof_h - rr, roof_y + rr, rr, 270, 360), t)
        line(d, [(cx - roof_h + rr, roof_y), (cx + roof_h - rr, roof_y)], t)
    else:
        line(d, [(cx - cab_h, cab_b), (cx - roof_h, roof_y),
                 (cx + roof_h, roof_y), (cx + cab_h, cab_b)], t)

    # пояс с зеркалами
    line(d, [(cx - mir_h, cab_b - t * 0.2), (cx + mir_h, cab_b - t * 0.2)], t)

    # кузов
    if p["taper"] > 0:
        bb = body_h
        bt = body_h - w * p["taper"]
        line(d, [(cx - bb, body_b), (cx - bt, cab_b), (cx + bt, cab_b), (cx + bb, body_b)], t)
        line(d, [(cx - bb, body_b), (cx + bb, body_b)], t)
    else:
        rect(d, (cx - body_h, cab_b, cx + body_h, body_b), r=h * p["body_r"], lw=t)

    # стекло (одно)
    win = p.get("window")
    if win:
        y0 = cab_b - p["win_b"]
        y1 = roof_y + p["win_t"]
        sh = p["win_shrink"]
        def hw(y):
            return roof_h + (cab_h - roof_h) * (y - roof_y) / (cab_b - roof_y)
        if win == "round":
            hb = hw(y0) - sh
            rect(d, (cx - hb, y1, cx + hb, y0), r=2.6, lw=p["lh"])
        elif win == "hex":
            cut, dpt = 3.0, 2.2
            hb = hw(y0) - sh
            ht = hw(y1) - sh
            hl = hw(y1 + dpt) - sh
            closed(d, [(cx - hb, y0), (cx - hl, y1 + dpt), (cx - ht + cut, y1),
                       (cx + ht - cut, y1), (cx + hl, y1 + dpt), (cx + hb, y0)], p["lh"] * 0.8)
        else:
            closed(d, [(cx - hw(y0) + sh, y0), (cx - hw(y1) + sh, y1),
                       (cx + hw(y1) - sh, y1), (cx + hw(y0) - sh, y0)], p["lh"] * 0.8)

    # фонари
    ly = top + h * p["lyf"]
    lo = w * p["light_out"]
    li = w * p["light_in"]
    st = p["lights"]
    if st == "blocks":
        for s in (-1, 1):
            a, b = sorted((cx + s * lo, cx + s * li))
            line(d, [(a, ly), (b, ly)], p["lh"])
    elif st == "wide":
        line(d, [(cx - lo * 1.05, ly), (cx + lo * 1.05, ly)], p["lh"])
    elif st == "l":
        for s in (-1, 1):
            xo = cx + s * lo
            line(d, [(min(xo, cx + s * li), ly), (max(xo, cx + s * li), ly)], p["lh"])
            line(d, [(xo, ly), (xo, ly + 2.2)], p["lh"])
    elif st == "dots":
        for s in (-1, 1):
            for k in (p["light_in"] + 0.03, (p["light_in"] + p["light_out"]) / 2,
                      p["light_out"] - 0.03):
                disc(d, cx + s * w * k, ly, 0.85)
    elif st == "thin":
        for s in (-1, 1):
            a, b = sorted((cx + s * lo, cx + s * li))
            line(d, [(a, ly), (b, ly)], p["lh"] * 0.6)

    # бампер
    byy = top + h * p["bumpf"]
    bh = w * p["bump_h"]
    bst = p["bumper"]
    if bst == "short":
        line(d, [(cx - bh, byy), (cx + bh, byy)], t)
    elif bst == "wide":
        line(d, [(cx - w * 0.30, byy), (cx + w * 0.30, byy)], t)
    elif bst == "double":
        line(d, [(cx - bh * 1.6, byy), (cx + bh * 1.6, byy)], t * 0.8)
        line(d, [(cx - bh, byy + 2.0), (cx + bh, byy + 2.0)], t * 0.8)
    elif bst == "none":
        pass

    # номер
    pl = p["plate"]
    if pl != "none":
        if pl == "wide":
            pw, ph = 6.6, 2.2
        elif pl == "square":
            pw, ph = 2.6, 2.6
        else:
            pw, ph = 5.2, 2.4
        rect(d, (cx - pw, byy - ph - 1.4, cx + pw, byy - 1.4), r=0.5, lw=t * 0.8)

    # колёса
    if p["wheels"]:
        for s in (-1, 1):
            x0, x1 = sorted((cx + s * w * p["wheel_out"], cx + s * w * p["wheel_in"]))
            fill_rect(d, (x0, body_b - t / 2, x1, top + h), r=0.8)

    return g.crop(im.resize((96, 65), Image.LANCZOS))[0]


_RAW2 = [
    ("Как сейчас",        dict(window=None)),
    ("Одно стекло",       dict()),
    ("Стекло + номер",    dict(plate="wide")),
    ("Широкая крыша",     dict(roof=0.26, cab_bot=0.34)),
    ("Узкая крыша",       dict(roof=0.20, cab_bot=0.30)),
    ("Высокая кабина",    dict(cab=0.46, roof=0.22)),
    ("Низкая кабина",     dict(cab=0.34, roof=0.24)),
    ("Широкий кузов",     dict(body_h=0.50, taper=0.10)),
    ("Узкий кузов",       dict(body_h=0.44, taper=0.14)),
    ("Скруглённый кузов", dict(taper=0.0, body_r=0.10)),
    ("Широкие фонари",    dict(light_out=0.44, light_in=0.16)),
    ("Тонкие фонари",     dict(lh=1.0, light_out=0.42)),
    ("L-фонари",          dict(lights="l")),
    ("Точки",             dict(lights="dots")),
    ("Сплошная полоса",   dict(lights="wide", lh=1.2)),
    ("Бампер шире",       dict(bumper="wide")),
    ("Двойной бампер",    dict(bumper="double")),
    ("Без бампера",       dict(bumper="none")),
    ("Крупные колёса",    dict(wheel_out=0.48, wheel_in=0.24)),
    ("Короче уши",        dict(mir=0.51)),
]
STYLES2 = [(n, dict(dict(mir=0.545, window="trap"), **o)) for n, o in _RAW2]

# ------------------------------------------------------------------ контекст
def context_block(car_mask):
    """Собрать блок ACC/LKA: полосы/дуги/капот приглушены, машина — яркая."""
    blk = Image.new("RGB", (g.AW, g.BLOCK_H), (0, 0, 0))

    def paste(mask, pos, dim):
        col = tuple(int(c * dim) for c in GREEN)
        blk.paste(Image.new("RGB", mask.size, col), pos, mask)

    ll, lx, ly = g.crop(g.lane_line())
    rr_im = ll.transpose(Image.FLIP_LEFT_RIGHT)
    paste(ll, (lx, ly), 0.5)
    paste(rr_im, (g.AW - lx - ll.width, ly), 0.5)

    ar, ax, ay = g.crop(g.arcs_mask())
    paste(ar, (ax, ay + g.TRAVEL), 0.45)

    hd, hx, hy = g.crop(g.hood_mask())
    paste(hd, (hx, hy + g.TRAVEL), 0.45)

    mw, mh = car_mask.size
    paste(car_mask, ((g.AW - mw) // 2, g.TRAVEL - g.LEAD_LIFT + CH - mh), 1.0)
    return blk

# ------------------------------------------------------------------ листы
def context_sheet(styles, render, title, out_name, font, small):
    zoom, cols, pad, label_h, top = 2, 4, 16, 22, 64
    tw, th = g.AW * zoom, g.BLOCK_H * zoom
    rows = (len(styles) + cols - 1) // cols
    sheet = Image.new("RGB", (pad + cols * (tw + pad), top + rows * (th + label_h + pad)), (18, 18, 18))
    sd = ImageDraw.Draw(sheet)
    sd.text((pad, 16), title, font=font, fill=(235, 235, 235))
    sd.text((pad, 38), "Контекст (полосы, дуги, капот) приглушён. Прошивку не меняет.",
            font=small, fill=(140, 140, 140))
    for i, (name, p) in enumerate(styles):
        r, c = divmod(i, cols)
        x = pad + c * (tw + pad)
        y = top + r * (th + label_h + pad)
        blk = context_block(render(p))
        sheet.paste(blk.resize((tw, th), Image.LANCZOS), (x, y))
        sd.rectangle([x - 1, y - 1, x + tw, y + th], outline=(48, 48, 48))
        sd.text((x + 2, y + th + 3), f"{i + 1:02d}  {name}", font=small, fill=(200, 200, 200))
    sheet.save(os.path.join(TOOLS, out_name))
    print(f"{len(styles)} вариантов: {out_name} ({sheet.width}x{sheet.height})")


def cars_sheet(styles, render, title, out_name, font, small):
    zoom, cols, pad, label_h, top = 4, 4, 14, 22, 64
    tw, th = CW * zoom, CH * zoom
    rows = (len(styles) + cols - 1) // cols
    sheet = Image.new("RGB", (pad + cols * (tw + pad), top + rows * (th + label_h + pad)), (18, 18, 18))
    sd = ImageDraw.Draw(sheet)
    sd.text((pad, 16), title, font=font, fill=(235, 235, 235))
    sd.text((pad, 38), "Та же маска, что и в блоке; выбор дизайна.", font=small, fill=(140, 140, 140))
    for i, (name, p) in enumerate(styles):
        r, c = divmod(i, cols)
        x = pad + c * (tw + pad)
        y = top + r * (th + label_h + pad)
        m = render(p)
        mw, mh = m.size
        tile = Image.new("RGB", (CW, CH), (0, 0, 0))
        tile.paste(Image.new("RGB", (mw, mh), GREEN), ((CW - mw) // 2, CH - mh), m)
        sheet.paste(tile.resize((tw, th), Image.LANCZOS), (x, y))
        sd.rectangle([x - 1, y - 1, x + tw, y + th], outline=(48, 48, 48))
        sd.text((x + 2, y + th + 3), f"{i + 1:02d}  {name}", font=small, fill=(200, 200, 200))
    sheet.save(os.path.join(TOOLS, out_name))
    print(f"{len(styles)} вариантов: {out_name} ({sheet.width}x{sheet.height})")


def main():
    font = ImageFont.truetype(os.path.join(TOOLS, "fonts", "Montserrat-Bold.ttf"), 15)
    small = ImageFont.truetype(os.path.join(TOOLS, "fonts", "Montserrat-Bold.ttf"), 12)
    context_sheet(STYLES, draw_car, "Варианты машины впереди (вид сзади в перспективе)",
                  "preview_front_variants.png", font, small)
    cars_sheet(STYLES, draw_car, "Варианты машины впереди — крупно (4x)",
               "preview_front_variants_cars.png", font, small)
    context_sheet(STYLES2, draw_current, "Варианты ближе к текущему виду (одно стекло, средние уши)",
                  "preview_front_variants2.png", font, small)
    cars_sheet(STYLES2, draw_current, "Варианты ближе к текущему виду — крупно (4x)",
               "preview_front_variants2_cars.png", font, small)

if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""
gen_arrow_anim.py — пакует анимированные стрелки навигации (кадры PNG) в arrows.bin для FATFS.

    pip install pillow numpy lz4
    python tools/gen_arrow_anim.py <папка_с_кадрами> [arrows.bin] [--preview[=файл]]
    python tools/gen_arrow_anim.py <arrows.bin|папка_с_ним> [arrows.bin] [--preview[=файл]]

Без исходных кадров можно передать готовый arrows.bin (или папку с ним): кадры декодируются
из него, дорога перекрашивается (ROAD_FILL / ROAD_BORDER_A), файл собирается заново.
--preview — необязательный контактный лист: средний кадр каждой анимации с подписью
(по умолчанию рядом с bin: <имя>_preview.png).

Папка с кадрами: <папка>/large_sport/<имя>.p<N>.png (+ blank.png — пустой фон и frames.idx со строками
«имя<TAB>число_кадров»). Кадр 328x180 (вид с перспективой и сеткой пола).
Кадр 328x180: содержимое (дорога, стрелка, кольцо) занимает только прямоугольник CROP (192x141, общий для всех кадров),
он вырезается и по высоте сжимается до H (192x130): сверху остаётся место под бар прогресса, снизу — под строку
дистанции. Кадров "approach" (движение прямо) всего 13 — недостающие досчитываются смешиванием соседних (до 36).

Пол с сеткой одинаков во всех кадрах (blank.png) и в файл НЕ кладётся: в кадрах остаётся только то, что от него
отличается (дорога, стрелка, кольцо...), пиксели, совпадающие с полом, прозрачны — анимация рисуется на чёрном.
Дорога перекрашивается при упаковке: заливка — ROAD_FILL, кайма — ROAD_BORDER_A (значения как в gen_nav_images.py),
стрелка (насыщенный цвет) остаётся как в исходных кадрах.
Кадры — общая палитра 16 цветов (индекс 0 = прозрачный), 4 бита на пиксель, каждый кадр сжат отдельно блоком
LZ4: любой кадр распаковывается независимо от остальных (произвольный доступ, прыжки по манёвру).

Формат файла (little-endian):
  0   "ANM1"
  4   u16 W, u16 H
  8   u16 число анимаций, u16 0
  12  u32 размер файла
  16  u32 0 (зарезервировано; раньше — смещение фона)
  20  палитра кадров 16 x 4 байта (B, G, R, A) — формат lv_color32_t для LV_IMG_CF_INDEXED_4BIT
  84  таблица анимаций: N x 32 байта: имя[24] (0-дополнено), u16 кадров, u16 0, u32 номер первого кадра
  ... таблица смещений кадров: M x u32 (от начала файла)
  ... кадры: u16 длина сжатого блока + блок LZ4 (распакованный размер = ((W+1)//2)*H)
"""
import os, struct, sys
import numpy as np
import lz4.block
from PIL import Image, ImageDraw

W, H = 192, 130
CROP = (68, 39, 260, 180)             # общая рамка содержимого во всех кадрах 328x180 (по всем кадрам)
SMOOTH = {"approach": 36}             # анимации с малым числом кадров: досчитать до N смешиванием соседних (по кругу)
SKIP = {"merge_l", "merge_r", "turn_r000"}   # в прошивке не используются; «прямо» рисует approach (без скруглённого тупика)
RAW = ((W + 1) // 2) * H
DIFF = 2                               # пиксель отличается от фона больше, чем на это — рисуется

# Дорога в исходных кадрах запечена серой; при упаковке она перекрашивается.
# Значения — как в gen_nav_images.py (ROAD_FILL / ROAD_BORDER_A).
ROAD_FILL = 55                         # яркость заливки дороги 0..255 = её прозрачность на чёрном фоне
ROAD_BORDER_A = 65                     # яркость каймы дороги 0..255
ROAD_SAT = 100                         # насыщенность (max-min каналов): выше — стрелка, ниже — дорога

def fit(im):
    """328x180 -> вырезка CROP и масштаб до W x H (по высоте сжатие)."""
    return np.array(im.crop(CROP).resize((W, H), Image.LANCZOS)).astype(np.int32)


def load_bin(path):
    """Прочитать готовый arrows.bin для пересборки без исходных PNG: (names, raw, bg).
    Прозрачный индекс 0 отдаётся чёрным — как фон в исходных кадрах."""
    b = open(path, "rb").read()
    if b[:4] != b"ANM1":
        sys.exit(f"{path}: не arrows.bin (нет заголовка ANM1)")
    w, h, n, _, _, _ = struct.unpack("<HHHHII", b[4:20])
    if (w, h) != (W, H):
        sys.exit(f"{path}: кадры {w}x{h}, ожидается {W}x{H}")
    pal = [tuple(b[20 + i * 4:20 + i * 4 + 4]) for i in range(16)]      # B, G, R, A
    rgb_pal = np.array([(p[2], p[1], p[0]) for p in pal], np.int32)
    rgb_pal[0] = 0
    names, first = [], {}
    off = 84
    for _ in range(n):
        name = b[off:off + 24].rstrip(b"\0").decode()
        k, _, fr = struct.unpack("<HHI", b[off + 24:off + 32])
        names.append((name, k))
        first[name] = fr
        off += 32
    offs_at = 84 + n * 32
    total = first[names[-1][0]] + names[-1][1] if names else 0
    frames = []
    for i in range(total):
        fo = struct.unpack("<I", b[offs_at + i * 4:offs_at + i * 4 + 4])[0]
        ln = struct.unpack("<H", b[fo:fo + 2])[0]
        buf = lz4.block.decompress(b[fo + 2:fo + 2 + ln], uncompressed_size=RAW)
        a = np.frombuffer(buf, np.uint8).reshape(H, (W + 1) // 2)
        idx = np.empty((H, W), np.uint8)
        idx[:, 0::2] = a >> 4
        idx[:, 1::2] = a & 15
        frames.append(rgb_pal[idx])
    cache = {}

    def raw(n, i):
        if (n, i) not in cache:
            cache[(n, i)] = frames[first[n] + i]
        return cache[(n, i)]

    return names, raw, np.zeros((H, W, 3), np.int32)


def save_preview(path, items, cols=6):
    """Контактный лист: средний кадр каждой анимации с подписью."""
    cell_w, cell_h = W, H + 12
    rows = (len(items) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * cell_w, max(rows, 1) * cell_h), (0, 0, 0))
    dr = ImageDraw.Draw(sheet)
    for j, (name, im) in enumerate(items):
        x, y = (j % cols) * cell_w, (j // cols) * cell_h
        sheet.paste(im, (x, y))
        dr.text((x + 2, y + H), name, fill=(150, 150, 150))
    sheet.save(path)


def main():
    preview = None
    rest = []
    for a in sys.argv[1:]:
        if a == "--preview":
            preview = True
        elif a.startswith("--preview="):
            preview = a.split("=", 1)[1]
        else:
            rest.append(a)
    if not rest:
        sys.exit("нужен аргумент: папка кадров или arrows.bin (--preview — контактный лист)")
    src = rest[0]
    bin_in = None
    if os.path.isfile(src):
        bin_in = src
    elif os.path.isdir(src) and not os.path.isdir(os.path.join(src, "large_sport")):
        cand = os.path.join(src, "arrows.bin")
        if os.path.isfile(cand):
            bin_in = cand

    if bin_in:
        out = rest[1] if len(rest) > 1 else bin_in
        names, raw, bg = load_bin(bin_in)

        def load(n, i):
            return raw(n, i)
    else:
        out = rest[1] if len(rest) > 1 else os.path.join(src, "arrows.bin")
        d = os.path.join(src, "large_sport")
        if not os.path.isfile(os.path.join(d, "blank.png")):
            sys.exit(f"{src}: нет ни {d}/blank.png, ни arrows.bin — нечего собирать")
        blank_im = Image.open(os.path.join(d, "blank.png")).convert("RGB")
        bg = fit(blank_im)
        names = []
        for line in open(os.path.join(d, "frames.idx"), encoding="utf-8"):
            p = line.split()
            if len(p) == 2 and p[0] not in SKIP:
                names.append((p[0], int(p[1])))

        cache = {}

        def raw(n, i):
            if (n, i) in cache:
                return cache[(n, i)]
            c = fit(Image.open(f"{d}/{n}.p{i}.png").convert("RGB"))
            if n in SMOOTH:
                cache[(n, i)] = c
            return c

        def load(n, i):
            k0 = dict(names)[n]
            k = SMOOTH.get(n, k0)
            if k == k0:
                return raw(n, i)
            t = i * k0 / k                       # позиция в исходных кадрах, цикл
            a = int(t) % k0
            f = t - int(t)
            return np.rint(raw(n, a) * (1 - f) + raw(n, (a + 1) % k0) * f).astype(np.int32)

    def mask_of(c):
        return (np.abs(c - bg).max(2) > DIFF)

    def arrow_of(c):
        """Пиксели стрелки: насыщенный цвет (дорога и её кайма почти серые)."""
        return (c.max(2) - c.min(2)) > ROAD_SAT

    # яркость заливки (f0) и каймы (b0) дороги в исходных кадрах — по выборке
    rv = []
    for n, k in names:
        for i in {0, k // 2, k - 1}:
            c = raw(n, i)
            rv.append(c.max(2)[mask_of(c) & ~arrow_of(c)])
    rv = np.concatenate(rv) if rv else np.zeros(0, np.int32)
    if rv.size:
        vals, cnts = np.unique(rv, return_counts=True)
        f0 = float(vals[cnts.argmax()])              # самая частая яркость — заливка дороги
        b0 = float(np.percentile(rv, 99))            # верхний хвост — кайма
    else:
        f0 = b0 = 0.0

    def road_tone(c):
        """Перекрасить дорогу: заливка -> ROAD_FILL, кайма -> ROAD_BORDER_A.
        Стрелка не трогается, тени на дороге сохраняют пропорции (яркость масштабируется)."""
        if f0 <= 0:
            return c
        v = c.max(2).astype(np.float64)
        if b0 > f0 * 1.05:
            t = np.interp(v, [0, f0, b0, 255], [0, ROAD_FILL, ROAD_BORDER_A, ROAD_BORDER_A])
        else:
            t = np.interp(v, [0, f0, 255], [0, ROAD_FILL, ROAD_FILL])
        k = np.where(v > 0, t / np.maximum(v, 1), 0.0)
        out = np.rint(c * k[:, :, None]).astype(np.int32)
        arrow = arrow_of(c)
        out[arrow] = c[arrow]
        return out

    # палитра кадров по выборке
    pix = []
    for n, k in names:
        for i in {0, k // 2, k - 1}:
            c = raw(n, i)
            pix.append(road_tone(c)[mask_of(c)][::2])
    pix = np.concatenate(pix).astype(np.uint8)
    side = int(len(pix) ** 0.5)
    pim = Image.fromarray(pix[: side * side].reshape(side, side, 3))
    pal15 = np.array(pim.quantize(15, method=Image.Quantize.MEDIANCUT).getpalette(), np.int32).reshape(-1, 3)[:15]
    if len(pal15) < 15:                      # в кадрах может оказаться меньше 15 цветов
        pal15 = np.vstack([pal15, np.repeat(pal15[-1:], 15 - len(pal15), axis=0)])
    pal = np.vstack([[0, 0, 0], pal15]).astype(np.int32)

    def pack(idx):
        f = idx.reshape(-1)
        return ((f[0::2] << 4) | f[1::2]).astype(np.uint8).tobytes()           # старший ниббл — левый пиксель

    def lz(b):
        blk = lz4.block.compress(b, mode="high_compression", compression=12, store_size=False)
        assert len(blk) < 65536
        return struct.pack("<H", len(blk)) + blk

    frames, anim, previews = [], [], []
    for n, k in names:
        k = SMOOTH.get(n, k)
        anim.append((n, k, len(frames)))
        for i in range(k):
            c = load(n, i)
            m = mask_of(c)                          # маска — по исходному кадру, до перекраски дороги
            c = road_tone(c)
            dist = ((c[:, :, None, :] - pal[None, None, :, :]) ** 2).sum(3)
            idx = dist.argmin(2).astype(np.uint8)
            idx[~m] = 0
            if i == k // 2:                         # превью — средний кадр анимации, как он ляжет в файл
                previews.append((n, Image.fromarray(pal[idx].astype(np.uint8))))
            frames.append(lz(pack(idx)))

    head = 20 + 64
    offs_at = head + len(anim) * 32
    o = offs_at + len(frames) * 4
    offs = []
    for f in frames:
        offs.append(o)
        o += len(f)
    size = o
    b = bytearray()
    b += b"ANM1" + struct.pack("<HHHHII", W, H, len(anim), 0, size, 0)
    for r, g, bl in pal:
        b += bytes((int(bl), int(g), int(r), 0 if i0(r, g, bl) else 255))
    for n, k, first in anim:
        b += n.encode().ljust(24, b"\0") + struct.pack("<HHI", k, 0, first)
    for x in offs:
        b += struct.pack("<I", x)
    for f in frames:
        b += f
    assert len(b) == size
    tmp = out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(b)
    os.replace(tmp, out)                    # пересборка на месте не портит исходный файл при сбое
    print(f"{out}: {len(anim)} анимаций, {len(frames)} кадров, {size / 1024:.0f} КБ")
    if preview:
        path = preview if isinstance(preview, str) else os.path.splitext(out)[0] + "_preview.png"
        save_preview(path, previews)
        print(f"{path}: превью, средний кадр {len(previews)} анимаций")


def i0(r, g, b):
    return r == 0 and g == 0 and b == 0


if __name__ == "__main__":
    main()

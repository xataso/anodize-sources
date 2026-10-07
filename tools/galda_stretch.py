"""galda_stretch.py — растяг в Стандоффе внутри эмулятора, ползунком.

Никакой памяти игры тут не трогается, это системное разрешение Android: логический
экран становится уже, композитор растягивает его назад на всю панель, модельки
становятся шире. Тот же приём, что 4:3 stretched в CS. Рут не нужен — adb shell
умеет wm сам.

    python tools/galda_stretch.py                 # окно с ползунком
    python tools/galda_stretch.py --show          # что стоит сейчас, текстом
    python tools/galda_stretch.py --set 4:3       # без окна
    python tools/galda_stretch.py --restore       # вернуть родное
    python tools/galda_stretch.py --check         # самопроверка без эмулятора

После смены разрешения игру надо перезапустить: Unity читает размер экрана на старте.
"""
import argparse
import os
import re
import sys

from galda_pc import adb, find_adb, pick_device, utf8_console

# Отношение длинной стороны к короткой. 16:9 — вернуть родное на большинстве панелей.
PRESETS = {"4:3": 4 / 3, "5:4": 5 / 4, "16:10": 1.6, "16:9": 16 / 9}


def read_size(exe):
    """(физический, переопределённый или None) в портретной ориентации."""
    out = adb(exe, "shell", "wm", "size")
    phys = re.search(r"Physical size:\s*(\d+)x(\d+)", out)
    over = re.search(r"Override size:\s*(\d+)x(\d+)", out)
    if not phys:
        sys.exit("не разобрал вывод wm size:\n" + out)
    pair = lambda m: (int(m.group(1)), int(m.group(2)))
    return pair(phys), (pair(over) if over else None)


def read_density(exe):
    out = adb(exe, "shell", "wm", "density")
    m = re.search(r"Override density:\s*(\d+)", out) or re.search(r"Physical density:\s*(\d+)", out)
    return int(m.group(1)) if m else None


def orient(pair, phys):
    """wm size задаётся в естественной ориентации панели: у телефона портрет, у эмулятора альбом."""
    lo, hi = min(pair), max(pair)
    return (hi, lo) if phys[0] > phys[1] else (lo, hi)


def target(phys, ratio):
    """Короткую сторону не трогаем — тогда плотность и размер кнопок остаются как были."""
    short = min(phys)
    long_ = int(round(short * ratio))
    long_ -= long_ % 2  # нечётная сторона местами ломает композитор
    if long_ < short:
        sys.exit("отношение меньше 1 — длинная сторона не может быть короче короткой")
    return orient((short, long_), phys)


def parse_set(value, phys):
    m = re.fullmatch(r"(\d+)x(\d+)", value)
    if m:
        return orient((int(m.group(1)), int(m.group(2))), phys)
    if value not in PRESETS:
        sys.exit("не знаю '%s'. Есть: %s или WxH" % (value, ", ".join(PRESETS)))
    return target(phys, PRESETS[value])



def describe(phys, over, dens):
    land = lambda s: "%dx%d" % (max(s), min(s))
    aspect = lambda s: max(s) / min(s)
    print("панель:    %s (%.2f:1)" % (land(phys), aspect(phys)))
    if over:
        print("сейчас:    %s (%.2f:1) — растяг включён" % (land(over), aspect(over)))
    else:
        print("сейчас:    родное разрешение, растяга нет")
    if dens:
        print("плотность: %d" % dens)


def check():
    PHONE, EMU = (1080, 2400), (1600, 900)   # портретная панель и альбомная у BlueStacks
    # Короткую сторону держим, длинную режем под нужное отношение.
    assert target(PHONE, PRESETS["4:3"]) == (1080, 1440)
    assert target(PHONE, PRESETS["5:4"]) == (1080, 1350 - 1350 % 2)
    assert target(PHONE, PRESETS["16:10"]) == (1080, 1728)
    # Порядок в phys значим: он и задаёт ориентацию ответа.
    assert target((2400, 1080), PRESETS["4:3"]) == (1440, 1080)
    # Альбомная панель — и порядок в wm size тоже альбомный, иначе экран ляжет набок.
    assert target(EMU, PRESETS["4:3"]) == (1200, 900)
    assert target(EMU, PRESETS["5:4"]) == (1124, 900), target(EMU, PRESETS["5:4"])
    # Длинная сторона всегда чётная.
    assert all(max(target(p, r)) % 2 == 0 for p in (PHONE, EMU) for r in PRESETS.values())
    # Явные цифры принимаются в любом порядке и разворачиваются под ориентацию панели.
    assert parse_set("1440x1080", PHONE) == (1080, 1440)
    assert parse_set("1080x1440", PHONE) == (1080, 1440)
    assert parse_set("1200x900", EMU) == (1200, 900)
    assert parse_set("900x1200", EMU) == (1200, 900)
    assert parse_set("4:3", EMU) == (1200, 900)

    global adb
    real = adb
    try:
        adb = lambda e, *a, **k: "Physical size: 1080x2400\nOverride size: 1080x1440"
        assert read_size("adb") == ((1080, 2400), (1080, 1440))
        adb = lambda e, *a, **k: "Physical size: 1080x2400"
        assert read_size("adb") == ((1080, 2400), None)
        # Override плотности важнее физической.
        adb = lambda e, *a, **k: "Physical density: 440\nOverride density: 320"
        assert read_density("adb") == 320
        adb = lambda e, *a, **k: "Physical density: 440"
        assert read_density("adb") == 440
    finally:
        adb = real

    # Подписи ползунка: попадание в пресет и честная дробь мимо него.
    assert nearest_preset(1200 / 900) == "4:3"
    assert nearest_preset(1124 / 900) == "5:4"
    assert nearest_preset(1600 / 900) == "16:9"
    assert nearest_preset(1.45) == "1.45:1"

    # Ползунок собирается и держит чётный шаг — окно при этом не показываем.
    import tkinter as tk
    r = tk.Tk()
    r.withdraw()
    try:
        s = tk.Scale(r, from_=990, to=1600, resolution=2, orient="horizontal")
        s.set(1201)
        assert int(s.get()) % 2 == 0, s.get()
    finally:
        r.destroy()
    print("stretch ok")


def nearest_preset(ratio):
    for name, value in PRESETS.items():
        if abs(ratio - value) < 0.012:
            return name
    return "%.2f:1" % ratio


def gui(exe):
    """Ползунок: тянешь длинную сторону, короткая и плотность не меняются."""
    import tkinter as tk

    phys, over = read_size(exe)
    short, native = min(phys), max(phys)
    lo = int(round(short * 1.1)) + int(round(short * 1.1)) % 2
    start = max(over) if over else native

    root = tk.Tk()
    root.title("растяг Стандоффа")
    root.resizable(False, False)
    readout, status = tk.StringVar(), tk.StringVar()

    def label(long_):
        long_ = int(long_) - int(long_) % 2
        readout.set("%dx%d      %s      растяг %.2f×"
                    % (long_, short, nearest_preset(long_ / short), native / long_))

    def apply(_=None):
        long_ = int(scale.get())
        long_ -= long_ % 2
        w, h = orient((short, long_), phys)
        adb(exe, "shell", "wm", "size", "%dx%d" % (w, h))
        status.set("поставила %dx%d — перезапусти игру" % (long_, short))

    def restore():
        adb(exe, "shell", "wm", "size", "reset")
        adb(exe, "shell", "wm", "density", "reset")
        scale.set(native)
        status.set("вернула родное %dx%d" % (native, short))

    tk.Label(root, text="панель эмулятора %dx%d" % (native, short)).pack(pady=(10, 0))
    tk.Label(root, textvariable=readout, font=("Consolas", 12)).pack(pady=4)
    scale = tk.Scale(root, from_=lo, to=native, resolution=2, orient="horizontal",
                     length=380, showvalue=False, command=label)
    scale.pack(padx=14)
    # Тянуть можно свободно, а в adb уходит только отпускание — иначе шквал wm size.
    scale.bind("<ButtonRelease-1>", apply)
    scale.bind("<KeyRelease>", apply)
    row = tk.Frame(root)
    row.pack(pady=8)
    tk.Button(row, text="применить", width=14, command=apply).pack(side="left", padx=4)
    tk.Button(row, text="вернуть родное", width=14, command=restore).pack(side="left", padx=4)
    tk.Label(root, textvariable=status, fg="#666").pack(pady=(0, 10))

    scale.set(start)
    status.set("растяг включён" if over else "сейчас родное разрешение")
    root.mainloop()
    return 0


def main():
    utf8_console()
    ap = argparse.ArgumentParser()
    ap.add_argument("--set", dest="set_", metavar="4:3|WxH",
                    help="без окна: пресет (%s) или точные цифры" % ", ".join(PRESETS))
    ap.add_argument("--density", type=int, help="сменить и плотность (обычно не надо)")
    ap.add_argument("--restore", action="store_true", help="вернуть родное разрешение")
    ap.add_argument("--show", action="store_true", help="просто показать, что стоит сейчас")
    ap.add_argument("--device", help="серийник из adb devices, если их несколько")
    ap.add_argument("--check", action="store_true", help="самопроверка без устройства")
    o = ap.parse_args()

    if o.check:
        return check()

    exe = find_adb()
    adb(exe, "start-server", check=False)
    os.environ["ANDROID_SERIAL"] = pick_device(exe, o.device)
    if not adb(exe, "shell", "id", check=False):
        sys.exit("эмулятор не видно: запусти его и включи ADB в настройках")

    if o.restore:
        adb(exe, "shell", "wm", "size", "reset")
        adb(exe, "shell", "wm", "density", "reset")
        print("вернула родное разрешение")
        return 0

    phys, over = read_size(exe)
    if o.show:
        return describe(phys, over, read_density(exe)) or 0
    if not o.set_ and o.density is None:
        return gui(exe)

    if o.set_:
        w, h = parse_set(o.set_, phys)
        # Печатаю откат ДО применения: если экран станет нечитаемым, команда уже на виду.
        print("откат:  python tools/galda_stretch.py --restore")
        adb(exe, "shell", "wm", "size", "%dx%d" % (w, h))
        print("ставлю: %dx%d в игре (%.2f:1)" % (max(w, h), min(w, h), max(w, h) / min(w, h)))
    if o.density is not None:
        adb(exe, "shell", "wm", "density", str(o.density))
        print("плотность: %d" % o.density)
    print("перезапусти игру — размер экрана она читает на старте")
    return 0



if __name__ == "__main__":
    sys.exit(main() or 0)


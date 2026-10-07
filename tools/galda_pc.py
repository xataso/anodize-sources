"""galda_pc.py — СЧ на ноуте: тот же движок, только внутри эмулятора.

Standoff 2 существует только для Android, значит «порт на ПК» это эмулятор
(LDPlayer / BlueStacks / MEmu / Nox). Внутри эмулятора крутится обычный Android
с обычным /proc/<pid>/mem, поэтому движок переписывать не надо — он туда
заливается как есть и работает тем же одноразовым способом, что и на телефоне.

    python tools/galda_pc.py --find 44002 --write 97500 --follow 1
    python tools/galda_pc.py --check        # только проверка сборки аргументов

Требуется root в гостевой системе (в LDPlayer и MEmu он включается в настройках,
в BlueStacks — галка Root в Advanced).
"""
import argparse
import glob
import os
import shlex
import subprocess
import sys

PKG = "com.axlebolt.standoff2"
GUEST_DIR = "/data/local/tmp"
GUEST_BIN = GUEST_DIR + "/libengine.so"
GUEST_STOP = GUEST_DIR + "/galda.stop"

# Пустой — если adb shell уже uid=0; иначе ["su", "-c"]. Ставится в elevate().
SU = []


# Эмуляторы почти никогда не кладут свой adb в PATH.
ADB_CANDIDATES = [
    r"C:\LDPlayer\LDPlayer9\adb.exe",
    r"C:\LDPlayer\LDPlayer4.0\adb.exe",
    r"C:\Program Files\BlueStacks_nxt\HD-Adb.exe",
    r"C:\Program Files\Microvirt\MEmu\adb.exe",
    r"C:\Program Files (x86)\Nox\bin\nox_adb.exe",
]


def find_adb():
    from shutil import which
    hit = which("adb")
    if hit:
        return hit
    for p in ADB_CANDIDATES:
        if os.path.isfile(p):
            return p
    sys.exit("adb не найден: добавь его в PATH или впиши путь в ADB_CANDIDATES")


def adb(exe, *args, check=True):
    r = subprocess.run([exe, *args], capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    if check and r.returncode != 0:
        sys.exit("adb %s: %s" % (" ".join(args), (r.stderr or r.stdout).strip()))
    return (r.stdout or "").strip()


def pick_device(exe, want=None):
    """BlueStacks светится в adb дважды — 127.0.0.1:5555 и emulator-5554, один и тот же
    гость. Без -s adb отказывается работать вообще. А рядом может быть воткнут твой
    телефон, и туда x86_64 движок лить нельзя — поэтому эмулятор выбираем явно."""
    rows = adb(exe, "devices", check=False).splitlines()[1:]
    devs = [r.split()[0] for r in rows if r.split()[1:2] == ["device"]]
    if want:
        if want not in devs:
            sys.exit("устройства %s нет среди готовых: %s" % (want, ", ".join(devs) or "пусто"))
        return want
    if not devs:
        sys.exit("adb не видит устройств: запусти эмулятор и включи в нём ADB")
    emu = ([d for d in devs if d.startswith("127.0.0.1:")]
           or [d for d in devs if d.startswith("emulator-")])
    if not emu:
        sys.exit("вижу только не-эмулятор (%s). Движок собран под гостя, на телефон его так "
                 "не заливают.\n  если всё же надо — укажи явно: --device <серийник>"
                 % ", ".join(devs))
    return emu[0]


def guest_abi(exe):
    abi = adb(exe, "shell", "getprop", "ro.product.cpu.abi")
    if abi not in ("arm64-v8a", "x86_64"):
        sys.exit("гостевой ABI '%s' — движок собран только под arm64-v8a и x86_64" % abi)
    return abi


def pick_engine(abi, fatal=True):
    """Свежий бинарь нужного ABI из того, что уже собрал CMake."""
    hits = glob.glob("app/build/**/obj/%s/libengine.so" % abi, recursive=True)
    hits += glob.glob("app/build/**/lib/%s/libengine.so" % abi, recursive=True)
    if not hits:
        if not fatal:
            return None
        sys.exit("нет движка под %s — собери его:\n"
                 "  gradlew assembleRelease -Pandroid.injected.build.abi=%s" % (abi, abi))
    # -O0 сканирует сотни мегабайт заметно медленнее, поэтому Debug — в последнюю очередь.
    return max(hits, key=lambda p: ("debug" not in p.lower(), os.path.getmtime(p)))



def engine_args(find, write, region, type_, offset, follow, loose, package=PKG):
    """Ровно то, что собирает RootEngine.run() на телефоне."""
    a = [package, str(find), str(write), GUEST_STOP]
    a += ["--loose"] if loose else ["--follow", str(follow)]
    a += ["--region", region, "--type", type_, "--offset", str(offset), "--once"]
    return a


def guest_cmd(args):
    # adb старых эмуляторов не пробрасывает код выхода, а коды движка (3 — нет рута,
    # 6 — все совпадения в файловых маппингах) это половина диагностики.
    return (" ".join([GUEST_BIN] + [shlex.quote(x) for x in args])
            + " 2>&1; echo GALDA_EXIT=$?")


def elevate(exe, fatal=True):
    """Часть эмуляторов даёт рут сразу в adb shell, без su. Тогда su может и не быть."""
    global SU
    if "uid=0" in adb(exe, "shell", "id", check=False):
        SU = []
        return "есть, adbd уже рутовый (su не нужен)"
    if "uid=0" in adb(exe, "shell", "su", "-c", "id", check=False):
        SU = ["su", "-c"]
        return "есть, через su"
    msg = ("НЕТ — /proc/<pid>/mem чужого приложения так не открыть.\n"
           "  LDPlayer   — Настройки → Другие настройки → Root\n"
           "  MEmu       — шестерёнка → Root\n"
           "  BlueStacks — Settings → Advanced → Enable root access (есть не во всех сборках)")
    if fatal:
        sys.exit("рут: " + msg)
    return msg



def run(exe, args):
    # Осиротевший root-процесс переживает и закрытие, и переустановку приложения.
    adb(exe, "shell", *SU, "pkill -f 'libengine[.]so'", check=False)
    p = subprocess.Popen([exe, "shell", *SU, guest_cmd(args)],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, encoding="utf-8", errors="replace", bufsize=1)
    code = None
    for line in p.stdout:
        line = line.rstrip()
        if line.startswith("GALDA_EXIT="):
            code = int(line.partition("=")[2] or 0)
        else:
            print(line)
    p.wait()
    return code if code is not None else p.returncode




def check():
    a = engine_args(44002, 97500, "rw", "dword", 0, 1, False)
    assert a[:4] == [PKG, "44002", "97500", GUEST_STOP], a
    assert "--follow" in a and a[a.index("--follow") + 1] == "1", a
    assert "--loose" not in a and a[-1] == "--once", a
    b = engine_args(1, 2, "anon", "float", 8, 3, True)
    assert "--loose" in b and "--follow" not in b, b
    assert b[b.index("--region") + 1] == "anon", b
    cmd = guest_cmd(a)
    assert "'" not in cmd and cmd.endswith("; echo GALDA_EXIT=$?"), cmd
    assert cmd.startswith(GUEST_BIN + " " + PKG + " 44002 97500 "), cmd
    # кавычки для гостевого шелла, а не для cmd.exe
    assert shlex.quote("a b") == "'a b'"

    global adb, SU
    real = adb
    try:
        # BlueStacks дублирует себя в adb devices — обе записи это один гость, берём TCP.
        adb = lambda e, *a, **k: ("List of devices attached\n"
                                  "emulator-5554\tdevice\n127.0.0.1:5555\tdevice")
        assert pick_device("adb") == "127.0.0.1:5555"
        assert pick_device("adb", "emulator-5554") == "emulator-5554"
        # offline и unauthorized не считаются готовыми
        adb = lambda e, *a, **k: ("List of devices attached\n"
                                  "emulator-5554\toffline\n127.0.0.1:5555\tdevice")
        assert pick_device("adb") == "127.0.0.1:5555"
        # только emulator-*, без TCP-записи
        adb = lambda e, *a, **k: "List of devices attached\nemulator-5554\tdevice"
        assert pick_device("adb") == "emulator-5554"
        # рядом воткнут телефон: молча лить туда x86_64 движок нельзя
        adb = lambda e, *a, **k: "List of devices attached\nA1B2C3D4\tdevice"
        try:
            pick_device("adb")
            raise AssertionError("должен был выйти на телефоне")
        except SystemExit:
            pass
        # и явно запрошенного серийника в списке нет
        try:
            pick_device("adb", "127.0.0.1:5555")
            raise AssertionError("должен был выйти на чужом серийнике")
        except SystemExit:
            pass

        # рутовый adbd: su не трогаем вообще
        adb = lambda e, *a, **k: "uid=0(root)" if a == ("shell", "id") else ""
        elevate("adb")
        assert SU == [], SU
        # обычный adbd: рут только через su
        adb = lambda e, *a, **k: "uid=0(root)" if a[:2] == ("shell", "su") else "uid=2000(shell)"
        elevate("adb")
        assert SU == ["su", "-c"], SU
        # нет рута нигде — выходим, а не пишем в чужую память вслепую
        adb = lambda e, *a, **k: "uid=2000(shell)"
        try:
            elevate("adb")
            raise AssertionError("должен был выйти")
        except SystemExit:
            pass
    finally:
        adb = real
        SU = []
    print("args ok")


def utf8_console():
    """Строки движка русские, а консоль на Windows по умолчанию cp1251 — иначе падает."""
    for s in (sys.stdout, sys.stderr):
        s.reconfigure(encoding="utf-8", errors="replace")


def main():
    utf8_console()
    ap = argparse.ArgumentParser()
    ap.add_argument("--find", type=int, help="id скина, который у тебя есть")
    ap.add_argument("--write", type=int, help="id скина, который хочешь")
    ap.add_argument("--region", default="rw")
    ap.add_argument("--type", dest="type_", default="dword")
    ap.add_argument("--offset", type=int, default=0)
    ap.add_argument("--follow", type=int, default=1)
    ap.add_argument("--loose", action="store_true")
    ap.add_argument("--package", default=PKG)
    ap.add_argument("--device", help="серийник из adb devices, если их несколько")
    ap.add_argument("--probe", action="store_true",
                    help="показать adb, рут, ABI и запущена ли игра — ничего не писать")
    ap.add_argument("--check", action="store_true", help="самопроверка без эмулятора")
    o = ap.parse_args()

    if o.check:
        return check()

    exe = find_adb()
    adb(exe, "start-server", check=False)
    # ANDROID_SERIAL ленивее, чем -s в каждом вызове: его подхватит и adb(), и Popen в run().
    os.environ["ANDROID_SERIAL"] = dev = pick_device(exe, o.device)
    if not adb(exe, "shell", "id", check=False):
        sys.exit("эмулятор не виден: запусти его и включи ADB в настройках")
    print("adb:    %s  →  %s" % (exe, dev))
    print("рут:    " + elevate(exe, fatal=not o.probe))

    if o.probe:
        abi = adb(exe, "shell", "getprop", "ro.product.cpu.abi", check=False)
        print("ABI:    " + (abi or "?"))
        # Тот же выбор, что и в бою — иначе probe покажет один бинарь, а зальётся другой.
        print("движок: " + ((abi and pick_engine(abi, fatal=False)) or "под этот ABI не собран"))
        pid = adb(exe, "shell", "pidof", o.package, check=False)
        print("игра:   " + ("pid " + pid if pid else "не запущена"))
        return 0

    if o.find is None or o.write is None:
        ap.error("нужны --find и --write")

    src = pick_engine(guest_abi(exe))
    print("движок: " + src)

    adb(exe, "push", src, GUEST_BIN)
    adb(exe, "shell", *SU, "chmod 755 " + GUEST_BIN)
    adb(exe, "shell", *SU, "rm -f " + GUEST_STOP, check=False)


    code = run(exe, engine_args(o.find, o.write, o.region, o.type_,
                                o.offset, o.follow, o.loose, o.package))
    if code == 3:
        print("движок не увидел рут внутри гостя")
    elif code == 6:
        print("все совпадения в файловых маппингах — этого скина нет в живой памяти")
    return code


if __name__ == "__main__":
    sys.exit(main() or 0)



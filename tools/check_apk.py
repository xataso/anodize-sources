#!/usr/bin/env python3
"""Greps a built APK for the strings a probe is supposed to carry.

An APK that compiles is not an APK that shipped the change: the whole point of a probe
is the shell script inside it, and this build has five dex files, so a search that only
opens classes.dex reports zero for text that is really there. `strings` does not exist
in this Git-Bash, so the search happens here.

    python tools/check_apk.py Anodize-v28.apk anodize_boot.bin 262144 -x anodize_s13.bin
"""
import argparse
import zipfile


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("apk")
    ap.add_argument("want", nargs="*", help="strings that must be present")
    ap.add_argument("-x", "--gone", action="append", default=[],
                    help="strings that must NOT be present any more")
    args = ap.parse_args()

    z = zipfile.ZipFile(args.apk)
    dex = b"".join(z.read(n) for n in z.namelist() if n.endswith(".dex"))
    arsc = z.read("resources.arsc")
    bad = False
    for s in args.want:
        n = dex.count(s.encode()) + arsc.count(s.encode("utf-8"))
        bad |= n == 0
        print("%s %4d  %s" % ("ok  " if n else "MISS", n, s))
    for s in args.gone:
        n = dex.count(s.encode()) + arsc.count(s.encode("utf-8"))
        bad |= n > 0
        print("%s %4d  %s" % ("STALE" if n else "ok  ", n, s))
    raise SystemExit(1 if bad else 0)


if __name__ == "__main__":
    main()

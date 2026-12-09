#!/usr/bin/env python3
"""Summarize a MetroidPrimeTrilogy.exe --profile sample file.

Each line of the sample file is: guest_frame module+rva [module+rva ...] (leaf first).
Addresses are resolved with `nm` against the modules found in --bin-dir (the exe and
the mpt_*.dll game modules). Prints the hottest functions by self time and by inclusive
time (any frame of the sampled stack).

usage: profile_report.py samples.txt --bin-dir DIR [--bin-dir DIR2] [--from N] [--to N] [--top 40]
"""
import argparse
import bisect
import collections
import os
import re
import subprocess


def load_symbols(path):
    base = 0
    try:
        hdr = subprocess.run(["objdump", "-p", path], capture_output=True, text=True).stdout
        m = re.search(r"ImageBase\s+([0-9a-fA-F]+)", hdr)
        if m:
            base = int(m.group(1), 16)
    except OSError:
        return [], []
    out = subprocess.run(["nm", "-n", "--defined-only", "-C", path], capture_output=True, text=True).stdout
    addrs, names = [], []
    for line in out.splitlines():
        parts = line.split(" ", 2)
        if len(parts) < 3 or parts[1] not in "tTwW":
            continue
        addrs.append(int(parts[0], 16) - base)
        names.append(parts[2])
    return addrs, names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("samples")
    ap.add_argument("--bin-dir", action="append", default=[])
    ap.add_argument("--from", dest="first", type=int, default=0)
    ap.add_argument("--to", dest="last", type=int, default=1 << 62)
    ap.add_argument("--top", type=int, default=40)
    args = ap.parse_args()

    modules = {}
    for d in args.bin_dir:
        for f in os.listdir(d):
            if f.lower().endswith((".exe", ".dll")) and f.lower() not in modules:
                modules[f.lower()] = os.path.join(d, f)
    symtab = {}

    def resolve(tok):
        mod, _, rva = tok.rpartition("+")
        key = mod.lower()
        if key not in modules:
            return mod or tok
        if key not in symtab:
            symtab[key] = load_symbols(modules[key])
        addrs, names = symtab[key]
        i = bisect.bisect_right(addrs, int(rva, 16)) - 1
        return f"{mod}!{names[i]}" if i >= 0 else f"{mod}+{rva}"

    self_c, incl_c, mod_c = collections.Counter(), collections.Counter(), collections.Counter()
    total = 0
    cache = {}
    with open(args.samples) as fh:
        for line in fh:
            parts = line.split()
            if not parts:
                continue
            frame = int(parts[0])
            if frame < args.first or frame > args.last or len(parts) < 2:
                continue
            total += 1
            funcs = []
            for tok in parts[1:]:
                if tok not in cache:
                    cache[tok] = resolve(tok)
                funcs.append(cache[tok])
            self_c[funcs[0]] += 1
            mod_c[funcs[0].split("!")[0]] += 1
            for fn in set(funcs):
                incl_c[fn] += 1
    if total == 0:
        print("no samples in range")
        return
    print(f"{total} samples")
    print("\n== self time by module ==")
    for name, n in mod_c.most_common():
        print(f"{100.0 * n / total:6.2f}%  {name}")
    print("\n== self time ==")
    for name, n in self_c.most_common(args.top):
        print(f"{100.0 * n / total:6.2f}%  {name}")
    print("\n== inclusive (on stack, depth-limited) ==")
    for name, n in incl_c.most_common(args.top):
        print(f"{100.0 * n / total:6.2f}%  {name}")


if __name__ == "__main__":
    main()

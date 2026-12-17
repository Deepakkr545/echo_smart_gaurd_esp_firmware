#!/usr/bin/env python3
"""Fail a build that uses too much memory, and compare it with the previous build.

python tools/check_size.py <firmware.elf> <size program> [<saved sizes.json> <build settings>]
"""
import json, os, subprocess, sys

# name: (sections, limit, why)
LIMITS = {
    "IRAM": ((".iram.vectors", ".text", ".iram.text", ".text1", ".iram0.text"), 32768, "interrupt code; 32 KB in the 3232 layout"),
    "RAM": ((".data", ".rodata", ".bss", ".noinit"), 50000, "leaves at least 30 KB for secure connections"),
    "Code": ((".irom0.text",), None, "the figure Arduino calls 'Code in flash'"),
    "Image": ((".irom0.text", ".text", ".iram.text", ".text1", ".data", ".rodata"), 1000000, "Code + IRAM + constants; a signed update must fit beside it"),
}


def main():
    elf, tool = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "xtensa-lx106-elf-size"
    saved, settings = (sys.argv[3], sys.argv[4]) if len(sys.argv) > 4 else (None, "")
    sizes = {}
    for line in subprocess.run([tool, "-A", elf], capture_output=True, text=True, check=True).stdout.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].startswith(".") and fields[1].isdigit():
            sizes[fields[0]] = int(fields[1])
    before = {}
    if saved and os.path.exists(saved):
        with open(saved, encoding="utf-8") as f:
            before = json.load(f)
        if before.get("settings") != settings:
            print("The previous build used other settings, so it is not compared.")
            before = {}
    ok, now = True, {"settings": settings}
    for name, (sections, limit, why) in LIMITS.items():
        used = now[name] = sum(sizes.get(s, 0) for s in sections)
        fits = limit is None or used <= limit
        ok = ok and fits
        change = f"{used - before[name]:+7d} since last build" if name in before else ""
        print(f"{name:5} {used:>8} of {limit or '-':>8}  {'ok' if fits else 'TOO LARGE'} {change}  ({why})")
    if saved and ok:
        with open(saved, "w", encoding="utf-8") as f:
            json.dump(now, f)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Fail a build that uses too much memory.  python tools/check_size.py <firmware.elf> <size program>"""
import subprocess, sys

# name: (sections, limit, why)
LIMITS = {
    "IRAM": ((".iram.vectors", ".text", ".iram.text", ".text1", ".iram0.text"), 32768, "interrupt code; 32 KB in the 3232 layout"),
    "RAM": ((".data", ".rodata", ".bss", ".noinit"), 50000, "leaves at least 30 KB for secure connections"),
    "Flash": ((".irom0.text", ".text", ".iram.text", ".text1", ".data", ".rodata"), 1000000, "a signed update must fit beside it"),
}


def main():
    elf, tool = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "xtensa-lx106-elf-size"
    sizes = {}
    for line in subprocess.run([tool, "-A", elf], capture_output=True, text=True, check=True).stdout.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].startswith(".") and fields[1].isdigit():
            sizes[fields[0]] = int(fields[1])
    ok = True
    for name, (sections, limit, why) in LIMITS.items():
        used = sum(sizes.get(s, 0) for s in sections)
        state = "ok" if used <= limit else "TOO LARGE"
        ok = ok and used <= limit
        print(f"{name:5} {used:>8} of {limit:>8}  {state}  ({why})")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()

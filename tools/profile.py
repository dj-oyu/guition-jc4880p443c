"""Reads the log of a -SignageBench build and says where each page spent its time.

    python tools/profile.py LOG ELF [--top 12] [--pages 3,6] [--first] [--all]

The firmware prints "PROF page <n> ..." after the frames of a page and "PROF first <n> ..." after its
first frame (p4_profile.c). Each is a list of places in the program with the number of times a timer
found a core there. This adds them up by function, with the symbols of the ELF file. --all adds all
pages into one table. The tools of ESP-IDF must be on the PATH, or NM must name riscv32-esp-elf-nm.
"""
import argparse, bisect, collections, os, re, subprocess, sys

parser = argparse.ArgumentParser()
parser.add_argument("log")
parser.add_argument("elf")
parser.add_argument("--top", type=int, default=12)
parser.add_argument("--pages", help="only these, with commas")
parser.add_argument("--first", action="store_true", help="the first frame of each page instead of the others")
parser.add_argument("--all", action="store_true", help="one table for all the pages")
args = parser.parse_args()

symbols = []
out = subprocess.run([os.environ.get("NM", "riscv32-esp-elf-nm"), "-n", "-S", "--defined-only", args.elf],
                     capture_output=True, text=True, check=True).stdout
for line in out.splitlines():
    part = line.split()
    if len(part) == 4 and part[2] in "tTwW":
        symbols.append((int(part[0], 16), int(part[1], 16), part[3]))
    elif len(part) == 3 and part[1] in "tT" and not part[2].startswith((".", "$")):
        symbols.append((int(part[0], 16), 0, part[2]))  # a label in assembly: up to the next symbol
starts = [s[0] for s in symbols]


def name_of(pc):
    """The function that holds most of the 16 bytes at pc: the middle of them decides."""
    i = bisect.bisect_right(starts, pc + 8) - 1
    if i >= 0 and (not symbols[i][1] or pc + 8 < symbols[i][0] + max(symbols[i][1], 16)):
        return symbols[i][2]
    return "ROM" if 0x4fc00000 <= pc < 0x4fc20000 else hex(pc)


wanted = {int(p) for p in args.pages.split(",")} if args.pages else None
total = collections.Counter()
grand = [0, 0]
text = open(args.log, "rb").read().decode("utf-8", "replace")
for match in re.finditer(r"PROF (\w+) (\d+) samples (\d+) (\d+) elsewhere (\d+) (\d+):((?: [0-9a-f]+=\d+)*)", text):
    kind, page = match.group(1), int(match.group(2))
    if (kind == "first") != args.first or (wanted and page not in wanted):
        continue
    samples = int(match.group(3)) + int(match.group(4))
    by_name = collections.Counter()
    for item in match.group(7).split():
        pc, count = item.split("=")
        by_name[name_of(int(pc, 16))] += int(count)
    idle = sum(n for f, n in by_name.items() if f in ("esp_cpu_wait_for_intr", "prvIdleTask", "esp_vApplicationIdleHook"))
    if args.all:
        total.update(by_name)
        grand[0] += samples
        grand[1] += idle
        continue
    print(f"{kind} {page}: {samples} samples, {100 * idle // max(samples, 1)}% idle")
    for name, n in by_name.most_common(args.top + 1):
        if name != "esp_cpu_wait_for_intr":
            print(f"  {100 * n / max(samples - idle, 1):5.1f}%  {name}")
if args.all:
    print(f"all: {grand[0]} samples, {100 * grand[1] // max(grand[0], 1)}% idle")
    for name, n in total.most_common(args.top + 1):
        if name != "esp_cpu_wait_for_intr":
            print(f"  {100 * n / max(grand[0] - grand[1], 1):5.1f}%  {name}")

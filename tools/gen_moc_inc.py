#!/usr/bin/env python3
"""Generate stripped Qt moc metadata snippet for inclusion inside C++20 modules."""
import pathlib
import subprocess
import sys


def main() -> int:
    if len(sys.argv) < 4:
        print("usage: gen_moc_inc.py <moc> <input.cppm> <output.inc> [flags...]", file=sys.stderr)
        return 2

    moc_bin, src_path, out_path, *raw_flags = sys.argv[1:]
    moc_flags: list[str] = []
    i = 0
    while i < len(raw_flags):
        flag = raw_flags[i]
        if flag.startswith(("-I", "-D")):
            moc_flags.append(flag)
        elif flag == "-isystem" and i + 1 < len(raw_flags):
            moc_flags.append(f"-I{raw_flags[i + 1]}")
            i += 1
        elif flag.startswith("-isystem"):
            moc_flags.append(f"-I{flag[len('-isystem'):]}")
        i += 1

    res = subprocess.run(
        [moc_bin, "-i", *moc_flags, src_path],
        check=True,
        capture_output=True,
        text=True,
    )
    lines = [
        line for line in res.stdout.splitlines(keepends=True)
        if not line.lstrip().startswith("#include ")
    ]
    out_file = pathlib.Path(out_path)
    out_file.parent.mkdir(parents=True, exist_ok=True)
    out_file.write_text("".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

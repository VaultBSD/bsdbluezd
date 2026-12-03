#!/usr/bin/env python3
"""Compile a C++20 module interface (.cppm) into a Clang PCM or object and emit compile_commands metadata."""
import json
import pathlib
import shlex
import subprocess
import sys


def main() -> int:
    if "--" not in sys.argv:
        print(
            "usage: compile_cppm.py --mode <pcm|obj> --depfile <d> --meta <json> --in <file> --out <file> -- <cmd...>",
            file=sys.stderr,
        )
        return 2

    sep = sys.argv.index("--")
    opts = sys.argv[1:sep]
    cmd = list(sys.argv[sep + 1:])

    parsed: dict[str, str] = {}
    i = 0
    while i < len(opts):
        if opts[i].startswith("--") and i + 1 < len(opts):
            parsed[opts[i][2:]] = opts[i + 1]
            i += 2
        else:
            print(f"unknown option: {opts[i]}", file=sys.stderr)
            return 2

    mode = parsed["mode"]
    in_file = str(pathlib.Path(parsed["in"]).resolve())
    out_file = str(pathlib.Path(parsed["out"]).resolve())
    depfile = parsed.get("depfile")
    meta_file = parsed.get("meta")

    pathlib.Path(out_file).parent.mkdir(parents=True, exist_ok=True)

    full_cmd = list(cmd)
    if mode == "pcm":
        full_cmd.extend(["-x", "c++-module", "--precompile"])
        if depfile:
            full_cmd.extend(["-MD", "-MF", depfile, "-MT", parsed["out"]])
        full_cmd.extend([in_file, "-o", out_file])
    elif mode == "obj":
        obj_cmd: list[str] = []
        skip_next = False
        for tok in full_cmd:
            if skip_next:
                skip_next = False
                continue
            if tok in ("-isystem", "-I", "-D"):
                skip_next = True
                continue
            if tok.startswith(("-isystem", "-I", "-D")):
                continue
            obj_cmd.append(tok)
        full_cmd = obj_cmd
        full_cmd.extend(["-c", in_file, "-o", out_file])
    else:
        print(f"invalid mode: {mode}", file=sys.stderr)
        return 2

    subprocess.run(full_cmd, check=True)

    if meta_file and mode == "pcm":
        mods_dir = str(pathlib.Path(out_file).parent)
        mod_flag = f"-fprebuilt-module-path={mods_dir}"
        tidy_cmd = [tok for tok in cmd]
        if mod_flag not in tidy_cmd:
            tidy_cmd.append(mod_flag)
        tidy_cmd.extend(["-x", "c++-module", "-c", in_file, "-o", out_file + ".o"])
        entry = {
            "directory": str(pathlib.Path.cwd()),
            "command": " ".join(shlex.quote(tok) for tok in tidy_cmd),
            "file": in_file,
            "output": out_file + ".o",
        }
        meta_path = pathlib.Path(meta_file)
        meta_path.parent.mkdir(parents=True, exist_ok=True)
        meta_path.write_text(json.dumps(entry, indent=2) + "\n", encoding="utf-8")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

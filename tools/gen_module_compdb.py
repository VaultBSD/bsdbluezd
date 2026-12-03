#!/usr/bin/env python3
"""Merge module compile metadata fragments (.mod.json) into a build dir's compile_commands.json."""
import json
import pathlib
import sys


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: gen_module_compdb.py <build_dir> <out_dir>", file=sys.stderr)
        return 2

    build_dir = pathlib.Path(sys.argv[1]).resolve()
    out_dir = pathlib.Path(sys.argv[2]).resolve()
    src_db_path = build_dir / "compile_commands.json"
    if not src_db_path.is_file():
        print(f"missing {src_db_path}", file=sys.stderr)
        return 1

    entries = json.loads(src_db_path.read_text(encoding="utf-8"))
    by_file = {e["file"]: e for e in entries}

    for meta in sorted(build_dir.rglob("*.mod.json")):
        item = json.loads(meta.read_text(encoding="utf-8"))
        by_file[item["file"]] = item

    applet_mods_dir = build_dir / "applet"
    if applet_mods_dir.is_dir():
        mod_flag = f"-fprebuilt-module-path={applet_mods_dir}"
        for item in by_file.values():
            f = item.get("file", "")
            if ("/applet/" in f or "/fuzz/" in f) and mod_flag not in item["command"]:
                item["command"] = item["command"] + f" {mod_flag}"

    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "compile_commands.json").write_text(
        json.dumps(list(by_file.values()), indent=2) + "\n",
        encoding="utf-8",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

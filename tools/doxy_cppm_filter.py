#!/usr/bin/env python3
"""Filter C++20 module syntax into standard declarations for Doxygen parsing."""
import pathlib
import re
import sys

MODULE_DECL_RE = re.compile(r"^\s*(?:export\s+)?module(?:\s+[A-Za-z0-9_.:]+)?\s*;\s*$")
IMPORT_DECL_RE = re.compile(r"^\s*(?:export\s+)?import\s+[^;]+;\s*$")
EXPORT_OPEN_RE = re.compile(r"^\s*export\s*\{\s*$")
EXPORT_PREFIX_RE = re.compile(r"^(\s*)export\s+")


def main() -> int:
    if len(sys.argv) != 2:
        return 1
    text = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
    out_lines: list[str] = []
    export_brace_depth: int | None = None
    brace_depth = 0
    for line in text.splitlines():
        if MODULE_DECL_RE.match(line) or IMPORT_DECL_RE.match(line):
            out_lines.append("")
            continue
        if line.strip() == '#include "moc_qt_applet.inc"':
            out_lines.append("")
            continue
        if EXPORT_OPEN_RE.match(line) and export_brace_depth is None:
            export_brace_depth = brace_depth
            brace_depth += line.count("{") - line.count("}")
            out_lines.append("")
            continue
        if export_brace_depth is not None and line.strip() == "}" and brace_depth - 1 == export_brace_depth:
            brace_depth -= 1
            export_brace_depth = None
            out_lines.append("")
            continue
        brace_depth += line.count("{") - line.count("}")
        out_lines.append(EXPORT_PREFIX_RE.sub(r"\1", line))
    sys.stdout.write("\n".join(out_lines) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

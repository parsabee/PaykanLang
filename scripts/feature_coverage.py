#!/usr/bin/env python3
"""Line, branch and function coverage per feature of a feature map.

    scripts/feature_coverage.py --lcov build-cov/coverage/coverage.lcov \\
        --features features.json [--root DIR] [--json OUT] [--markdown OUT]
        [--worst N] [--lines 98] [--branches 95]

Reads the lcov file scripts/coverage.py writes (llvm-cov export
-format=lcov) and a feature map: a JSON object whose "features" list holds,
per feature, an "id", a "name" and "functions", each {file, function,
start, end, main}, the file relative to the repository and the lines those
of the source the coverage tree built.  main=true marks the function's
main owner, one feature per function.

A function's lines are the instrumented lines (lcov DA) in its range, its
branches the branch outcomes (BRDA) on those lines, and it is covered when
its outermost function record (FN, the one starting first in the range) ran;
with no record in the range, when one of its lines ran.  A function with no
instrumented line has no data and counts nowhere.  A feature's totals are
over the union of its functions' lines and branches, so a lambda listed
next to the function around it counts once; they are computed twice: over
the functions the feature owns, and over every function it lists.

Prints a table, one row per feature, with --lines and --branches as the
targets each row is compared with; --json writes everything, per function
too, and --markdown the table and each feature's --worst least covered
functions.
"""

import argparse
import bisect
import json
import os
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class FileData:
    def __init__(self) -> None:
        self.lines: dict[int, int] = {}  # line -> count
        self.branches: dict[tuple, int] = {}  # (line, block, branch) -> taken
        self.fn_line: dict[str, int] = {}  # mangled name -> first line
        self.fn_count: dict[str, int] = {}
        self.records: list[tuple[int, int]] = []  # (first line, count), sorted
        self.line_keys: list[int] = []
        self.branch_keys: list[tuple] = []


def read_lcov(path: str, root: str) -> dict[str, FileData]:
    """The lcov records per file, keyed by the path relative to root."""
    files: dict[str, FileData] = {}
    cur = None
    with open(path, encoding="utf-8", errors="replace") as fh:
        for raw in fh:
            line = raw.rstrip("\n")
            tag, _, rest = line.partition(":")
            if tag == "SF":
                name = os.path.relpath(rest, root) if os.path.isabs(rest) else rest
                cur = files.setdefault(name, FileData())
            elif cur is None:
                continue
            elif tag == "DA":
                num, count = rest.split(",")[:2]
                cur.lines[int(num)] = max(cur.lines.get(int(num), 0), int(count))
            elif tag == "BRDA":
                num, block, branch, taken = rest.split(",")
                key = (int(num), block, branch)
                taken = 0 if taken == "-" else int(taken)
                cur.branches[key] = max(cur.branches.get(key, 0), taken)
            elif tag == "FN":
                num, _, name = rest.partition(",")
                cur.fn_line[name] = int(num)
            elif tag == "FNDA":
                count, _, name = rest.partition(",")
                cur.fn_count[name] = max(cur.fn_count.get(name, 0), int(count))
            elif line == "end_of_record":
                cur = None
    for data in files.values():
        data.records = sorted(
            (num, data.fn_count.get(name, 0)) for name, num in data.fn_line.items()
        )
        data.line_keys = sorted(data.lines)
        data.branch_keys = sorted(data.branches)
    return files


def in_range(keys: list, start: int, end: int) -> list:
    """The sorted keys (ints, or tuples led by a line) within [start, end]."""
    if keys and isinstance(keys[0], tuple):
        lo = bisect.bisect_left(keys, (start,))
        hi = bisect.bisect_left(keys, (end + 1,))
    else:
        lo = bisect.bisect_left(keys, start)
        hi = bisect.bisect_right(keys, end)
    return keys[lo:hi]


def measure(fn: dict, files: dict[str, FileData]) -> dict:
    """One map function's coverage: its lines, branches and whether it ran."""
    data = files.get(fn["file"])
    out = dict(file=fn["file"], function=fn["function"], start=fn["start"],
               end=fn["end"], main=bool(fn.get("main")), data=False,
               lines=set(), covered_lines=set(), branches=set(),
               covered_branches=set(), ran=False)
    if data is None:
        return out
    for num in in_range(data.line_keys, fn["start"], fn["end"]):
        out["lines"].add((fn["file"], num))
        if data.lines[num] > 0:
            out["covered_lines"].add((fn["file"], num))
    for key in in_range(data.branch_keys, fn["start"], fn["end"]):
        out["branches"].add((fn["file"], *key))
        if data.branches[key] > 0:
            out["covered_branches"].add((fn["file"], *key))
    if not out["lines"]:
        return out
    out["data"] = True
    records = in_range(data.records, fn["start"], fn["end"])
    if records:
        first = records[0][0]
        out["ran"] = any(count > 0 for num, count in records if num == first)
    else:
        out["ran"] = bool(out["covered_lines"])
    return out


def pct(hit: int, total: int):
    return 100.0 * hit / total if total else None


def totals(measured: list[dict]) -> dict:
    lines, hit, branches, taken = set(), set(), set(), set()
    with_data = [m for m in measured if m["data"]]
    for m in with_data:
        lines |= m["lines"]
        hit |= m["covered_lines"]
        branches |= m["branches"]
        taken |= m["covered_branches"]
    ran = sum(1 for m in with_data if m["ran"])
    return dict(
        functions=len(measured), functions_with_data=len(with_data),
        functions_ran=ran, function_pct=pct(ran, len(with_data)),
        lines=len(lines), lines_hit=len(hit), line_pct=pct(len(hit), len(lines)),
        branches=len(branches), branches_hit=len(taken),
        branch_pct=pct(len(taken), len(branches)),
    )


def function_row(m: dict) -> dict:
    return dict(
        file=m["file"], function=m["function"], start=m["start"], end=m["end"],
        main=m["main"], data=m["data"], ran=m["ran"],
        lines=len(m["lines"]), lines_hit=len(m["covered_lines"]),
        line_pct=pct(len(m["covered_lines"]), len(m["lines"])),
        branches=len(m["branches"]), branches_hit=len(m["covered_branches"]),
        branch_pct=pct(len(m["covered_branches"]), len(m["branches"])),
        uncovered_lines=sorted(num for _, num in m["lines"] - m["covered_lines"]),
    )


def least_covered(rows: list[dict], count: int) -> list[dict]:
    """The owned functions with data and something uncovered, least covered
    first: by line percentage, then by the number of lines missed."""
    rows = [r for r in rows if r["data"] and r["main"]
            and (r["lines_hit"] < r["lines"] or r["branches_hit"] < r["branches"])]
    rows.sort(key=lambda r: (r["line_pct"], -(r["lines"] - r["lines_hit"]),
                             r["branch_pct"] if r["branch_pct"] is not None else 100.0))
    return rows[:count]


def fmt(value) -> str:
    return "-" if value is None else f"{value:.1f}"


def markdown(result: dict, worst: int) -> str:
    out = ["| feature | own fns | lines % | branches % | functions % | "
           "all fns | lines % | branches % | functions % |",
           "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for f in result["features"]:
        o, a = f["own"], f["all"]
        out.append(
            f"| {f['id']} | {o['functions_with_data']} | {fmt(o['line_pct'])} "
            f"({o['lines_hit']}/{o['lines']}) | {fmt(o['branch_pct'])} | "
            f"{fmt(o['function_pct'])} | {a['functions_with_data']} | "
            f"{fmt(a['line_pct'])} | {fmt(a['branch_pct'])} | {fmt(a['function_pct'])} |"
        )
    out.append("")
    for f in result["features"]:
        rows = f["least_covered"][:worst]
        if not rows:
            continue
        out += [f"#### {f['id']}: {f['name']}", "",
                "| function | file:lines | lines | branches | ran |",
                "|---|---|---:|---:|---|"]
        for r in rows:
            out.append(
                f"| `{r['function']}` | {r['file']}:{r['start']}-{r['end']} | "
                f"{r['lines_hit']}/{r['lines']} | {r['branches_hit']}/{r['branches']} | "
                f"{'yes' if r['ran'] else 'no'} |"
            )
        out.append("")
    return "\n".join(out) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lcov", required=True, help="llvm-cov export -format=lcov")
    parser.add_argument("--features", required=True, help="the feature map (JSON)")
    parser.add_argument("--root", default=REPO_ROOT,
                        help="the tree the lcov paths are under (default: this one)")
    parser.add_argument("--json", help="write everything here")
    parser.add_argument("--markdown", help="write the tables here")
    parser.add_argument("--worst", type=int, default=5,
                        help="least covered functions per feature (default 5)")
    parser.add_argument("--lines", type=float, default=98.0, help="line target")
    parser.add_argument("--branches", type=float, default=95.0, help="branch target")
    args = parser.parse_args()

    files = read_lcov(args.lcov, os.path.abspath(args.root))
    if not files:
        sys.exit(f"error: {args.lcov}: no source file records")
    with open(args.features, encoding="utf-8") as fh:
        features = json.load(fh)["features"]

    cache: dict[tuple, dict] = {}
    missing = set()
    result = {"features": []}
    every = {}
    for feature in features:
        measured = []
        for fn in feature["functions"]:
            key = (fn["file"], fn["start"], fn["end"], fn["function"])
            if key not in cache:
                cache[key] = measure(fn, files)
                if fn["file"] not in files:
                    missing.add(fn["file"])
            m = dict(cache[key], main=bool(fn.get("main")))
            measured.append(m)
            if m["main"]:
                every[key] = m
        rows = [function_row(m) for m in measured]
        result["features"].append(dict(
            id=feature["id"], name=feature["name"], area=feature.get("area", ""),
            own=totals([m for m in measured if m["main"]]), all=totals(measured),
            least_covered=least_covered(rows, args.worst), functions=rows,
        ))

    # Every instrumented line, and how many no map function holds.
    mapped = set()
    for m in every.values():
        mapped |= m["lines"]
    instrumented = sum(len(d.lines) for d in files.values())
    hit = sum(1 for d in files.values() for c in d.lines.values() if c > 0)
    brf = sum(len(d.branches) for d in files.values())
    brh = sum(1 for d in files.values() for c in d.branches.values() if c > 0)
    result["map"] = totals(list(every.values()))
    result["lcov"] = dict(lines=instrumented, lines_hit=hit,
                          line_pct=pct(hit, instrumented), branches=brf,
                          branches_hit=brh, branch_pct=pct(brh, brf),
                          lines_outside_map=instrumented - len(mapped))
    result["files_not_in_lcov"] = sorted(missing)

    if args.json:
        with open(args.json, "w", encoding="utf-8") as fh:
            json.dump(result, fh, indent=1)
    if args.markdown:
        with open(args.markdown, "w", encoding="utf-8") as fh:
            fh.write(markdown(result, args.worst))

    width = max(len(f["id"]) for f in result["features"])
    for f in result["features"]:
        o = f["own"]
        flag = ""
        if o["line_pct"] is not None and o["line_pct"] < args.lines:
            flag += " L"
        if o["branch_pct"] is not None and o["branch_pct"] < args.branches:
            flag += " B"
        print(f"{f['id']:<{width}}  lines {fmt(o['line_pct']):>5}  "
              f"branches {fmt(o['branch_pct']):>5}  functions "
              f"{fmt(o['function_pct']):>5}{flag}")
    m, lc = result["map"], result["lcov"]
    print(f"map:  lines {fmt(m['line_pct'])}%  branches {fmt(m['branch_pct'])}%  "
          f"functions {fmt(m['function_pct'])}%")
    print(f"lcov: lines {fmt(lc['line_pct'])}%  branches {fmt(lc['branch_pct'])}%  "
          f"({lc['lines_outside_map']} of {lc['lines']} lines in no map function)")
    if missing:
        print(f"warning: no coverage records for {len(missing)} mapped file(s): "
              f"{', '.join(sorted(missing))}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())

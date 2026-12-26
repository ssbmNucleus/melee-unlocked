#!/usr/bin/env python3
"""Report jscpd clones and Lizard function lengths, and check the area size ratchet."""

import argparse
from collections import Counter
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from dead_code_common import CACHE, REPORTS, ROOT, first_party_files, save_json

FUNCTION_LIMIT = 200
BASELINE = Path(__file__).with_name("size_baseline.json")


def functions(path):
    import lizard

    for function in lizard.analyze_file(str(ROOT / path)).function_list:
        yield dict(file=path, function=function.name, signature=function.long_name,
                   start=function.start_line, end=function.end_line, nloc=function.nloc)


def clones(paths):
    node = shutil.which("node")
    runner = CACHE / "node/node_modules/jscpd/run-jscpd.js"
    if not node or not runner.is_file():
        raise SystemExit(f"Node and jscpd under {CACHE / 'node'} are required")
    # A manifest-sized Windows command line is too long. Stage only the selected tracked inputs.
    with TemporaryDirectory(prefix="jscpd-", dir=REPORTS) as temp:
        stage = Path(temp)
        for name in paths:
            target = stage / "src" / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, target)
        subprocess.run(
            [node, str(runner), "src", "--min-lines", "10", "--min-tokens", "70",
             "--mode", "weak", "--format", "c,cpp,python", "--formats-exts", "cpp:h,hpp,inl,mm",
             "--reporters", "json", "--output", "out", "--no-colors", "--silent", "--fail-on-empty"],
            cwd=stage, check=True,
        )
        report = json.loads((stage / "out/jscpd-report.json").read_text(encoding="utf-8"))
    for row in report["duplicates"]:
        for side in ("firstFile", "secondFile"):
            row[side]["name"] = Path(row[side]["name"]).as_posix()
        row.pop("fragment", None)
    report["duplicates"].sort(key=lambda row: (-row["lines"], row["firstFile"]["name"], row["firstFile"]["start"]))
    return report


def area(path):
    parts = Path(path).parts
    if parts[0] in {"port", "sourceport"} and len(parts) > 2:
        return "/".join(parts[:2])
    return parts[0]


def lines_by_area(paths):
    counts = Counter()
    for path in paths:
        counts[area(path)] += len((ROOT / path).read_bytes().splitlines())
    return dict(sorted(counts.items()))


def check_ratchet(baseline_path):
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    actual = lines_by_area(first_party_files())
    grown = [(name, actual.get(name, 0), baseline.get(name, 0))
             for name in sorted(baseline.keys() | actual.keys())
             if actual.get(name, 0) > baseline.get(name, 0)]
    shrank = [(name, actual.get(name, 0), baseline.get(name, 0))
              for name in sorted(baseline.keys() | actual.keys())
              if actual.get(name, 0) < baseline.get(name, 0)]
    rel = baseline_path.relative_to(ROOT).as_posix()
    if grown:
        print(f"Size ratchet failed: tracked first-party lines grew above {rel}:")
        for name, count, limit in grown:
            print(f"  {name}: +{count - limit} lines ({count} > {limit})")
        print(f"Fix: remove lines, or raise that area's number in {rel} in the same change so a reviewer sees it.")
        return 1
    if shrank:
        saved = sum(limit - count for _, count, limit in shrank)
        label = "1 area" if len(shrank) == 1 else f"{len(shrank)} areas"
        print(f"Size ratchet passed ({label} below baseline by {saved} lines); "
              "lower with: python tools/dead_code_size.py --lower")
    return 0


def lower_baseline(baseline_path):
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    actual = lines_by_area(first_party_files())
    updated, lowered = {}, []
    for name in sorted(baseline):
        limit, count = baseline[name], actual.get(name, 0)
        if count < limit:
            lowered.append((name, limit, count))
            if count > 0:
                updated[name] = count
        else:
            updated[name] = limit
    if not lowered:
        print("No area is below baseline.")
        return 0
    save_json(baseline_path, updated)
    for name, old, new in lowered:
        print(f"  {name}: {old} -> {new} (-{old - new})")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="fail if any area exceeds tools/size_baseline.json")
    mode.add_argument("--lower", action="store_true", help="lower baseline entries for areas that shrank")
    args = parser.parse_args(argv)
    if args.check:
        return check_ratchet(BASELINE)
    if args.lower:
        return lower_baseline(BASELINE)
    paths = first_party_files()
    REPORTS.mkdir(parents=True, exist_ok=True)
    line_counts = lines_by_area(paths)
    lengths = sorted((row for path in paths for row in functions(path)),
                     key=lambda row: (-row["nloc"], row["file"], row["start"]))
    save_json(REPORTS / "size.json",
              dict(files_scanned=len(paths), physical_lines_by_area=line_counts,
                   physical_lines=sum(line_counts.values()), function_limit_nloc=FUNCTION_LIMIT,
                   functions_over_limit=sum(row["nloc"] > FUNCTION_LIMIT for row in lengths), functions=lengths))
    save_json(REPORTS / "duplicates.json", clones(paths))
    return 0


if __name__ == "__main__":
    sys.exit(main())

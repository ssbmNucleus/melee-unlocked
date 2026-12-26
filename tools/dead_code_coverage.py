#!/usr/bin/env python3
"""Run the quick and game tests with a separately built gcov game library."""

import argparse
from collections import defaultdict
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from build_jobs import compiler_pool
from dead_code_common import GAME, HOST, REPORTS, ROOT, build_targets, cache_value, configure, first_party_files, save_json
from dead_code_size import functions as source_functions
from game_opt_in import require_game_batch
from melee_iso import find_iso
from run_tests import build_programs, tool

GAME_BUILD = ROOT / "build-gcc-audit-coverage"
HOST_BUILD = ROOT / "build-host-audit-coverage"
HOST_PDB_BUILD = ROOT / "build-host-audit-native-coverage"
TEST_FLAGS = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0


def test_tier(tier, iso):
    env = dict(os.environ, MELEE_AGENT_COPY="1")
    env.pop("GCOV_PREFIX", None)
    env.pop("GCOV_PREFIX_STRIP", None)
    if tier == "quick":
        cmd = [tool("ctest"), "--test-dir", str(GAME_BUILD), "-L", "^quick$",
               "-j", "2", "--output-on-failure"]
    else:
        cmd = [sys.executable, "-B", str(ROOT / "tools/run_tests.py"), "game", "--build",
               "--host", str(HOST_BUILD), "--game", str(GAME_BUILD)]
        env["MELEE_GAME_DLL"] = str(GAME_BUILD / "melee_game.dll")
        env["MELEE_TEST_ISO"] = str(iso)
    log = REPORTS / f"coverage-{tier}.log"
    print(f"Running instrumented {tier} tier; log: {log}", flush=True)
    with log.open("w", encoding="utf-8") as output:
        return subprocess.run(cmd, cwd=ROOT, env=env, creationflags=TEST_FLAGS,
                              stdout=output, stderr=subprocess.STDOUT).returncode


def gcov_records(notes, build=GAME_BUILD):
    from itertools import batched
    gcov = Path(cache_value(build, "MELEE_MINGW_ROOT")) / "bin/gcov.exe"
    for batch in batched(notes, 24):
        output = subprocess.run(
            [str(gcov), "--json-format", "--stdout", *(str(path) for path in batch)],
            cwd=build, capture_output=True, encoding="utf-8", errors="replace", check=True,
        )
        for line in output.stdout.splitlines():
            yield json.loads(line)


def collect(notes, scope, build=GAME_BUILD):
    lines, functions = defaultdict(dict), {}
    for data in gcov_records(notes, build):
        base = Path(data["current_working_directory"])
        for record in data["files"]:
            name = Path(record["file"])
            file = scope.get((base / name).resolve()) or scope.get((ROOT / name).resolve())
            if file is None:
                continue
            for row in record["lines"]:
                number = row["line_number"]
                lines[file][number] = lines[file].get(number, False) or row["count"] > 0
            for row in record["functions"]:
                key = (file, row["start_line"], row["end_line"], row["demangled_name"])
                functions[key] = functions.get(key, False) or row["execution_count"] > 0
    return lines, functions


def coverage_report(tiers):
    lines, functions = defaultdict(dict), {}
    for tier_lines, tier_functions in tiers:
        for file, hit_map in tier_lines.items():
            for number, hit in hit_map.items():
                lines[file][number] = lines[file].get(number, False) or hit
        for key, hit in tier_functions.items():
            functions[key] = functions.get(key, False) or hit

    files = [dict(file=file, executable=len(rows), unrun=len(rows) - sum(rows.values()))
             for file, rows in sorted(lines.items())]
    definitions = [
        dict(file=file, start=start, end=end, function=name, ran=hit,
             executable=sum(number in lines[file] for number in range(start, end + 1)),
             unrun=sum(lines[file].get(number) is False for number in range(start, end + 1)))
        for (file, start, end, name), hit in functions.items()
    ]
    return dict(
        executable_lines=sum(row["executable"] for row in files),
        unrun_executable_lines=sum(row["unrun"] for row in files),
        files=sorted(files, key=lambda row: (-row["unrun"], row["file"])),
        files_unrun=sorted((row for row in files if row["unrun"] == row["executable"]),
                           key=lambda row: (-row["executable"], row["file"])),
        functions_unrun=sorted((row for row in definitions if not row["ran"]),
                               key=lambda row: (-row["executable"], row["file"], row["start"])),
        functions_run=sorted((row for row in definitions if row["ran"]),
                             key=lambda row: (row["file"], row["start"])),
    )


def lcov_lines(path, scope):
    lines = defaultdict(dict)
    file = None
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("SF:"):
            file = scope.get(Path(line[3:]).resolve())
        elif line.startswith("DA:") and file is not None:
            number, hits, *_ = line[3:].split(",")
            number = int(number)
            lines[file][number] = lines[file].get(number, False) or int(hits) > 0
    return lines


def host_quick(dynamorio):
    """Collect line coverage from the MSVC quick test processes using portable DynamoRIO."""
    drrun = dynamorio / "bin64/drrun.exe"
    convert = dynamorio / "tools/bin64/drcov2lcov.exe"
    if not drrun.is_file() or not convert.is_file():
        raise SystemExit(f"Expected a Windows DynamoRIO release folder: {dynamorio}")
    scope = {ROOT / name: name for name in first_party_files("port", "native")
             if not name.startswith("port/tests/")}
    with TemporaryDirectory(prefix="drcov-", dir=REPORTS) as temp, (
        REPORTS / "coverage-host-quick.log"
    ).open("w", encoding="utf-8") as log:
        # Instrument native CTest targets directly. Injecting into CTest itself can fail
        # when DynamoRIO tries to take over the test scheduler's threads on Windows.
        launcher = ";".join((drrun.as_posix(), "-msgbox_mask", "0", "-no_follow_children", "-t", "drcov",
                             "-logdir", Path(temp).as_posix(), "--"))
        configure(HOST_PDB_BUILD, HOST, "-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded",
                  "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=/DEBUG:FULL /OPT:REF /OPT:ICF",
                  f"-DCMAKE_TEST_LAUNCHER={launcher}")
        if build_programs("host", HOST_PDB_BUILD, "quick", "Release"):
            return 1
        result = subprocess.run(
            [tool("ctest"), "--test-dir", str(HOST_PDB_BUILD), "-C", "Release", "-L", "^quick$", "-j", "2",
             "--output-on-failure"], cwd=ROOT, env=dict(os.environ, MELEE_AGENT_COPY="1"),
            creationflags=TEST_FLAGS, stdout=log, stderr=subprocess.STDOUT,
        )
        trace = REPORTS / "coverage-host-quick.info"
        subprocess.run(
            [str(convert), "-dir", temp, "-src_filter", str(ROOT), "-output", str(trace)],
            cwd=REPORTS, check=True, stdout=log, stderr=subprocess.STDOUT,
        )
        lines = lcov_lines(trace, scope)
        programs = sorted({path.name.rsplit(".", 4)[0].removeprefix("drcov.")
                           for path in Path(temp).glob("drcov.*.proc.log") if path.stat().st_size})
    if not lines:
        raise SystemExit("No first-party MSVC line records in the DynamoRIO trace")
    functions = {}
    for file, hits in lines.items():
        for row in source_functions(file):
            mapped = [hits[number] for number in range(row["start"], row["end"] + 1) if number in hits]
            if mapped:
                functions[file, row["start"], row["end"], row["function"]] = any(mapped)
    save_json(REPORTS / "coverage-host-quick.json",
              dict(test_exit=result.returncode, profiled_programs=programs,
                   **coverage_report([(lines, functions)])))
    return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tier", choices=("quick", "game", "both"), default="both")
    parser.add_argument("--iso", type=Path, help="retail NTSC 1.02 test disc for the game tier")
    parser.add_argument("--host-quick", metavar="DYNAMORIO_DIR", type=Path,
                        help="collect MSVC quick-tier coverage using an unpacked DynamoRIO release")
    args = parser.parse_args()
    if not args.host_quick and args.tier != "quick":
        require_game_batch()
    REPORTS.mkdir(parents=True, exist_ok=True)
    if args.host_quick:
        with compiler_pool(REPORTS / "host-coverage.lock"):
            return host_quick(args.host_quick.resolve())
    scope = {ROOT / name: name for name in first_party_files("sourceport/game")
             if not name.startswith("sourceport/game/tests/")}
    tiers = ("quick", "game") if args.tier == "both" else (args.tier,)
    iso = find_iso(args.iso)
    if "game" in tiers and iso is None:
        parser.error("the game tier needs the test disc (--iso or MELEE_TEST_ISO)")
    with compiler_pool(REPORTS / "coverage.lock"):
        configure(GAME_BUILD, GAME, "-DMU_GAME_COVERAGE=ON")
        if "quick" in tiers:
            build_targets(GAME_BUILD, "mu_game_tests", log=GAME_BUILD / "build.log")
        if "game" in tiers:
            configure(HOST_BUILD, HOST, "-DMU_HOST_GAME_COVERAGE=ON")
        data, exit_codes = [], {}
        for tier in tiers:
            # gcov normally merges counters across runs. These counters belong to our dedicated build.
            for counter in GAME_BUILD.rglob("*.gcda"):
                counter.unlink()
            exit_codes[tier] = test_tier(tier, iso.resolve() if iso else None)
            notes = sorted(GAME_BUILD.rglob("*.gcno"))
            if not any(path.with_suffix(".gcda").is_file() for path in notes
                       if tier == "quick" or "melee_game.dir" in path.parts):
                raise SystemExit(f"No gcov counters from {tier}; see {REPORTS / f'coverage-{tier}.log'}")
            tier_data = collect(notes, scope)
            data.append(tier_data)
            save_json(REPORTS / f"coverage-{tier}.json",
                      dict(test_exit=exit_codes[tier], **coverage_report([tier_data])))
        if len(data) == 2:
            save_json(REPORTS / "coverage.json", dict(test_exits=exit_codes, **coverage_report(data)))
    return max(exit_codes.values())


if __name__ == "__main__":
    sys.exit(main())

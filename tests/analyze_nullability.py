"""Runs clang's nullability analyzer over the speedrun plugins' sources, using the build's compilation database.

Reports every dereference of a pointer GWCA marks GWCA_NULLABLE without a check first; exits 1 if there is one.

usage: analyze_nullability.py <compile_commands.json> <plugins source dir>
"""
import concurrent.futures
import json
import os
import pathlib
import re
import subprocess
import sys

# ipa=none: each call is checked against its declared contract, not against the header's inlined body.
ANALYZE = f"--analyze -Xclang -analyzer-checker=nullability -Xclang -analyzer-config -Xclang ipa=none -o {os.devnull}"


def analyze(entry):
    command = re.sub(r"\s-o\s+\S+", " ", entry["command"]).replace(" -c ", f" {ANALYZE} ")
    result = subprocess.run(command, cwd=entry["directory"], shell=os.name != "nt", capture_output=True, text=True)
    return [line for line in result.stderr.splitlines() if "[nullability." in line]


def main():
    database, source_dir = sys.argv[1:3]
    root = os.path.normcase(str(pathlib.Path(source_dir).resolve()))
    entries = [entry for entry in json.load(open(database))
               if os.path.normcase(str(pathlib.Path(entry["file"]).resolve())).startswith(root)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        reports = sorted({line for lines in pool.map(analyze, entries) for line in lines})
    for report in reports:
        print(report)
    print(f"{len(entries)} translation units, {len(reports)} unchecked nullable dereferences")
    return 1 if reports else 0


if __name__ == "__main__":
    sys.exit(main())

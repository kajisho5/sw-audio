#!/usr/bin/env python3
"""Writes releases/latest.json for the licence server (server/license: parseRelease): the version, the date and every installer with its size and SHA-256.

  python3 tools/release_manifest.py 1.2.0 2026-12-22 <folder with the installers> > latest.json
"""
import hashlib, json, pathlib, re, sys

PLATFORMS = {".dmg": "macos", ".pkg": "macos", ".exe": "windows", ".zip": "windows", ".tar.gz": "linux"}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    version, date, folder = sys.argv[1:]
    if not re.fullmatch(r"\d{1,5}\.\d{1,5}\.\d{1,5}", version):
        sys.exit(f"version must be like 1.2.0: {version}")
    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", date):
        sys.exit(f"date must be like 2026-12-22: {date}")
    files = []
    for p in sorted(x for x in pathlib.Path(folder).iterdir() if x.is_file()):
        platform = next((v for k, v in PLATFORMS.items() if p.name.endswith(k)), None)
        if platform is None or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,99}", p.name):
            sys.exit(f"not an installer name: {p.name}")
        if p.stat().st_size == 0:
            sys.exit(f"empty file: {p.name}")
        h = hashlib.sha256()
        with p.open("rb") as f:
            while block := f.read(1 << 20):
                h.update(block)
        files.append({"name": p.name, "platform": platform, "size": p.stat().st_size, "sha256": h.hexdigest()})
    if not files:
        sys.exit(f"no installers in {folder}")
    print(json.dumps({"version": version, "date": date, "files": files}, indent=1))


if __name__ == "__main__":
    main()

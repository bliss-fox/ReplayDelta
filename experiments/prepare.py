"""Prepare the three pinned C++ source sets. Python standard library only."""
import argparse
import hashlib
import json
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent

def main():
    cli = argparse.ArgumentParser(description=__doc__)
    src = cli.add_mutually_exclusive_group(required=True)
    src.add_argument("--download", action="store_true", help="Fetch listed public files from raw.githubusercontent.com")
    src.add_argument("--local", type=Path, help="Use a prepared folder containing s0, s6 and s17")
    args = cli.parse_args()
    items = json.loads((ROOT / "dependencies.json").read_text(encoding="utf8"))
    for item in items:
        target = (ROOT / item["file"]).resolve()
        if not target.is_relative_to(ROOT) or target.relative_to(ROOT).parts[0] not in {"s0", "s6", "s17"}:
            raise ValueError("Unexpected dependency path")
        if target.exists():
            data = target.read_bytes()
        elif args.local:
            data = (args.local / item["file"]).read_bytes()
        else:
            if not item["url"].startswith("https://raw.githubusercontent.com/"):
                raise ValueError("Unexpected dependency host")
            with urllib.request.urlopen(item["url"], timeout=30) as response:
                data = response.read().removeprefix(b"\xef\xbb\xbf")
        if hashlib.sha256(data).hexdigest() != item["sha256"]:
            raise ValueError(f"Unexpected SHA-256 for {target.name}. Stopped without replacing it.")
        if not target.exists():
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    print(f"Verified {len(items)} upstream source and license files. No code executed.")

if __name__ == "__main__":
    main()

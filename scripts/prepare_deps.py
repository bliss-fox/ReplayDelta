"""Prepare and SHA-256 verify locked C++ dependencies. Python standard library only."""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import sys
import time
import urllib.request
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUT_DIR = REPO_ROOT / "third_party" / "deps"
DEFAULT_LOCK_FILE = REPO_ROOT / "third_party" / "lock.json"

ALLOWED_PACKAGES = {"s0", "s6", "nlohmann_json", "catch2", "sqlite3"}
ALLOWED_URL_PREFIXES = (
    "https://raw.githubusercontent.com/",
    "https://github.com/catchorg/Catch2/releases/download/",
    "https://www.sqlite.org/",
)


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _resolve_target(out_dir: Path, rel_file: str, declared_pkg: str) -> Path:
    if not rel_file or Path(rel_file).is_absolute():
        raise ValueError(f"Dependency path must be relative: {rel_file!r}")
    target = (out_dir / rel_file).resolve()
    if not target.is_relative_to(out_dir):
        raise ValueError(f"Dependency path escapes out_dir: {rel_file!r}")
    rel_parts = target.relative_to(out_dir).parts
    if not rel_parts or rel_parts[0] not in ALLOWED_PACKAGES:
        raise ValueError(f"Unexpected dependency top-level directory: {rel_file!r}")
    if declared_pkg not in ALLOWED_PACKAGES or rel_parts[0] != declared_pkg:
        raise ValueError(f"Package mismatch for {rel_file!r}: {declared_pkg!r}")
    return target


def _read_from_local(mirror_dir: Path, rel_file: str, pkg: str) -> bytes:
    primary = (mirror_dir / rel_file).resolve()
    if primary.is_relative_to(mirror_dir) and primary.is_file():
        return primary.read_bytes()

    filename = Path(rel_file).name
    pkg_fallback = (mirror_dir / pkg / filename).resolve()
    if pkg_fallback.is_relative_to(mirror_dir) and pkg_fallback.is_file():
        return pkg_fallback.read_bytes()

    flat_fallback = (mirror_dir / filename).resolve()
    if flat_fallback.is_relative_to(mirror_dir) and flat_fallback.is_file():
        return flat_fallback.read_bytes()

    raise FileNotFoundError(
        f"Missing local mirror file for {rel_file!r} under {mirror_dir}"
    )


def _download_raw_bytes(url: str) -> bytes:
    if not url.startswith(ALLOWED_URL_PREFIXES):
        raise ValueError(f"Unexpected dependency URL host/prefix: {url!r}")
    last_err: Exception | None = None
    for attempt in range(4):
        try:
            req = urllib.request.Request(
                url, headers={"User-Agent": "ReplayDelta-PrepareDeps/1.0"}
            )
            with urllib.request.urlopen(req, timeout=60) as response:
                return response.read()
        except Exception as exc:
            last_err = exc
            if attempt < 3:
                time.sleep(1.0)
    raise RuntimeError(f"Failed to download {url!r} after retries: {last_err}")


def _download_bytes(url: str) -> bytes:
    return _download_raw_bytes(url).removeprefix(b"\xef\xbb\xbf")


def _extract_archive_member(
    item: dict,
    mirror_dir: Path | None,
    archive_cache: dict[str, bytes],
) -> bytes:
    archive_url = item["archive_url"]
    expected_archive_sha = item["archive_sha256"]
    member = item["archive_member"]

    if archive_url in archive_cache:
        archive_bytes = archive_cache[archive_url]
    else:
        if mirror_dir is not None:
            archive_name = Path(archive_url.split("?")[0]).name
            candidates = [
                (mirror_dir / archive_name).resolve(),
                (mirror_dir / item["package"] / archive_name).resolve(),
            ]
            archive_bytes = None
            for cand in candidates:
                if cand.is_relative_to(mirror_dir) and cand.is_file():
                    archive_bytes = cand.read_bytes()
                    break
            if archive_bytes is None:
                raise FileNotFoundError(
                    f"Missing local archive {archive_name!r} for {item['file']!r} under {mirror_dir}"
                )
        else:
            archive_bytes = _download_raw_bytes(archive_url)

        if _sha256_hex(archive_bytes) != expected_archive_sha:
            raise ValueError(
                f"Archive SHA-256 mismatch for {archive_url!r}. Stopped without extracting."
            )
        archive_cache[archive_url] = archive_bytes

    with zipfile.ZipFile(io.BytesIO(archive_bytes)) as zf:
        return zf.read(member)


def main() -> int:
    cli = argparse.ArgumentParser(description=__doc__)
    src = cli.add_mutually_exclusive_group(required=True)
    src.add_argument(
        "--download",
        action="store_true",
        help="Download locked files from allowed HTTPS endpoints",
    )
    src.add_argument(
        "--local",
        type=Path,
        metavar="MIRROR_DIR",
        help="Use a prepared offline directory containing locked dependencies",
    )
    cli.add_argument(
        "--out-dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help=f"Output directory (default: {DEFAULT_OUT_DIR})",
    )
    cli.add_argument(
        "--lock-file",
        type=Path,
        default=DEFAULT_LOCK_FILE,
        help=f"Path to lock.json (default: {DEFAULT_LOCK_FILE})",
    )
    args = cli.parse_args()

    out_dir = args.out_dir.resolve()
    lock_file = args.lock_file.resolve()
    mirror_dir = args.local.resolve() if args.local is not None else None

    lock_data = json.loads(lock_file.read_text(encoding="utf-8"))
    if lock_data.get("schema_version") != "rd.deps.lock.v1":
        raise ValueError(
            f"Unsupported lock schema_version: {lock_data.get('schema_version')!r}"
        )

    items = lock_data.get("files")
    if not isinstance(items, list) or not items:
        raise ValueError("Lock file contains no dependency entries.")

    archive_cache: dict[str, bytes] = {}
    for item in items:
        rel_file = item["file"]
        pkg = item["package"]
        expected_sha = item["sha256"]
        target = _resolve_target(out_dir, rel_file, pkg)

        if target.exists():
            if not target.is_file():
                raise ValueError(f"Expected file but found non-file at {target}")
            existing_bytes = target.read_bytes()
            if _sha256_hex(existing_bytes) != expected_sha:
                raise ValueError(
                    f"Unexpected SHA-256 for existing {target}. Stopped without overwriting it."
                )
            continue

        if mirror_dir is not None:
            try:
                data = _read_from_local(mirror_dir, rel_file, pkg)
            except FileNotFoundError:
                if "archive_url" in item:
                    data = _extract_archive_member(item, mirror_dir, archive_cache)
                else:
                    raise
        elif "archive_url" in item:
            data = _extract_archive_member(item, None, archive_cache)
        else:
            data = _download_bytes(item["url"])

        if _sha256_hex(data) != expected_sha:
            raise ValueError(
                f"SHA-256 mismatch for {rel_file}. Stopped without writing to disk."
            )

        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)

    print(f"Verified {len(items)} locked files in {out_dir}.")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

"""Build an importable rdflow zipapp with the Python standard library."""
import argparse
from pathlib import Path
from tempfile import NamedTemporaryFile
from zipfile import ZipFile, ZipInfo


def add(archive, name, data):
    # Fixed timestamp, host and mode, independent of filesystem metadata.
    entry = ZipInfo(name)
    entry.create_system = 3
    entry.external_attr = 0o100644 << 16
    archive.writestr(entry, data)


def pack(output: Path):
    source = Path(__file__).resolve().parent / "rdflow"
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp = NamedTemporaryFile(dir=output.parent, delete=False)
    staging = Path(tmp.name)
    try:
        with tmp, ZipFile(tmp, "w") as archive:
            add(archive, "__main__.py", b"from rdflow.__main__ import main\nraise SystemExit(main())\n")
            for path in sorted(source.rglob("*.py"), key=lambda p: p.as_posix()):
                relative = path.relative_to(source.parent)
                if "tests" in relative.parts or "__pycache__" in relative.parts or path.name.startswith("test_"):
                    continue
                add(archive, relative.as_posix(), path.read_bytes())
        staging.replace(output)
    finally:
        staging.unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Destination path for rdflow.pyz")
    args = parser.parse_args()
    if args.output.suffix != ".pyz":
        parser.error("Expected a .pyz output path")
    pack(args.output)

"""Verify an embedded Python tree or compare a final archive with the verified tree."""
import argparse
import base64
import csv
import hashlib
import importlib.metadata
import json
from pathlib import Path
import re
import sys
import zipfile


def check_environment():
    import capstone
    import lz4.block
    import numpy
    import PIL
    import PIL.Image
    import zstandard
    import nxrecomp  # noqa: F401

    if sys.version_info[:3] != (3, 13, 17) or sys.maxsize <= 2**32:
        raise ValueError("expected 64-bit Python 3.13.17")
    site = Path(sys.executable).parent / "Lib/site-packages"
    lock = json.loads(Path(__file__).with_name("python-lock.json").read_text())
    for name, module in (
        ("capstone", capstone),
        ("lz4", lz4),
        ("zstandard", zstandard),
        ("pillow", PIL),
        ("numpy", numpy),
    ):
        version = lock[name]["version"]
        runtime = lock[name].get("runtime", version)
        records = list(site.glob(name + "-*.dist-info"))
        if records != [site / f"{name}-{version}.dist-info"] or module.__version__ != runtime:
            raise ValueError(f"{name}: expected one distribution at {version} and runtime version {runtime}, got {records} / {module.__version__}")
        if importlib.metadata.version(name) != version:
            raise ValueError(f"{name}: wrong metadata version")
        with (records[0] / "RECORD").open(encoding="utf-8", newline="") as f:
            checked = set()
            for rel, digest, size in csv.reader(f):
                path = site / rel
                if path == records[0] / "RECORD" and not digest:
                    continue
                data = path.read_bytes()
                actual = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).decode().rstrip("=")
                if digest != "sha256=" + actual or int(size) != len(data):
                    raise ValueError("RECORD mismatch: " + rel)
                checked.add(path)
            if Path(module.__file__) not in checked:
                raise ValueError(f"{name}: incomplete RECORD")
    sample = b"package smoke test"
    for codec in (lz4.block, zstandard):
        if codec.decompress(codec.compress(sample)) != sample:
            raise ValueError(f"{codec.__name__}: round trip failed")
    arr = numpy.zeros((4, 4, 4), dtype=numpy.uint8)
    if PIL.Image.fromarray(arr).size != (4, 4):
        raise ValueError("pillow/numpy smoke test failed")


def check_tree(root, version):
    for rel in ("tools/report.py", "tools/pbr/workbench_server.py", "engine/xc2_setup.py", "xc2-launcher.exe", "runtime/xc2_rt.dll"):
        if not (root / rel).is_file():
            raise ValueError("missing: " + rel)
    actual = (root / "PAYLOAD-VERSION").read_text().strip()
    if actual != version:
        raise ValueError(f"PAYLOAD-VERSION {actual}, expected {version}")
    for name in ("RELEASE-NOTES.md", "WHATSNEW.txt", "README.txt"):
        text = (root / name).read_text(encoding="utf-8-sig")
        header = text.splitlines()[0] if name != "README.txt" else next(
            (line for line in text.splitlines() if line.startswith("Release ")), "")
        if not re.search(r"(?<![\w.])v?" + re.escape(version) + r"(?=\s|$)", header):
            raise ValueError(f"{name}: expected {version}")
    for pattern in ("XC2-package-dist-{}.zip", "xc2-launcher-{}-src.zip"):
        if pattern.format(version) not in text:
            raise ValueError("README.txt: missing " + pattern.format(version))
    for path in root.rglob("*"):
        parts = path.relative_to(root).as_posix().lower().split("/")
        if (parts[0] in {"app", "work", "save", "nup_dump", "shader_cache", "game", "exefs", "romfs"}
                or parts[:2] in (["docs", "internal"], ["xc2", "game"])
                or path.suffix.lower() in {".pyc", ".nso", ".spv", ".xci", ".nsp"}):
            raise ValueError("unexpected payload entry: " + str(path))


def check_archive(root, archive):
    pending = {p.relative_to(root).as_posix(): p for p in root.rglob("*") if p.is_file()}
    with zipfile.ZipFile(archive) as z:
        for entry in z.infolist():
            if entry.is_dir():
                if ".." in entry.filename.split("/") or entry.filename.startswith("/") or not (root / entry.filename).is_dir():
                    raise ValueError("unexpected ZIP directory: " + entry.filename)
                continue
            path = pending.pop(entry.filename, None)
            if path is None:
                raise ValueError("unexpected or duplicate ZIP entry: " + entry.filename)
            with path.open("rb") as src, z.open(entry) as packed:
                if hashlib.file_digest(src, "sha256").digest() != hashlib.file_digest(packed, "sha256").digest():
                    raise ValueError("ZIP mismatch: " + entry.filename)
    if pending:
        raise ValueError("missing ZIP entry: " + next(iter(pending)))
    with archive.open("rb") as f:
        print("SHA256", hashlib.file_digest(f, "sha256").hexdigest(), archive.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path)
    parser.add_argument("--version")
    parser.add_argument("--archive", type=Path)
    args = parser.parse_args()
    check_environment()
    if args.root:
        check_tree(args.root, args.version)
        if args.archive:
            check_archive(args.root, args.archive)

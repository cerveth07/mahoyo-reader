"""Exercise the optional StudyBook font builder against a local data00100.hfa."""
import argparse
import gzip
import hashlib
import struct
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def sheet_names():
    with gzip.open(ROOT / "companion/game-type.recipe.gz") as recipe:
        assert recipe.read(8) == b"MHFT0001"
        recipe.read(32)
        recipe.read(int.from_bytes(recipe.read(4), "little"))
        count = int.from_bytes(recipe.read(2), "little")
        return {recipe.read(recipe.read(1)[0]) for _ in range(count)}


def check(archive, book, scratch):
    data = bytearray(archive.read_bytes())
    count = struct.unpack_from("<I", data, 12)[0]
    start = 16 + 128 * count
    names = sheet_names()
    entries = {bytes(data[p:p+96]).split(b"\0", 1)[0]: p for p in range(16, start, 128)}
    assert names <= entries.keys()
    required = entries[min(names)]
    extra = entries[min(entries.keys() - names)]
    pos = start + struct.unpack_from("<I", data, required + 96)[0]
    fixture = scratch / "data00100.hfa"
    font = scratch / "test.ttf"

    def run(source, accept):
        result = subprocess.run([book, "--make-font", source, font], timeout=90,
                                capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
        assert (result.returncode == 0) == accept, result.stderr
        assert font.stat().st_size > 0
        return hashlib.sha256(font.read_bytes()).digest()

    digest = run(archive, True)
    # Changing the name of an unrelated page should preserve the resulting font.
    data[extra] ^= 1
    fixture.write_bytes(data)
    assert run(fixture, True) == digest
    data[extra] ^= 1
    # Bad sheets must fail before touching an existing output file.
    for offset, replacement in ((pos + 32, bytes([data[pos + 32] ^ 1])),
                                (required + 96, b"\xff" * 4),
                                (required, b"\0"),
                                (extra, data[required:required+96])):
        old = data[offset:offset+len(replacement)]
        data[offset:offset+len(replacement)] = replacement
        fixture.write_bytes(data)
        assert run(fixture, False) == digest
        data[offset:offset+len(replacement)] = old
    print(f"Font checks passed for {len(names)} sheets, output SHA-256 {digest.hex()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--book", type=Path, default=ROOT / "package/mahoyo-learning/local/StudyBook.exe")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mahoyo-font-") as folder:
        check(args.archive, args.book, Path(folder))

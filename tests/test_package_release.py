"""Pack release archives from made-up libraries: contents, repeatability and mix-ups."""

import hashlib
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import time
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import package_release as release

WHEN = 1798500000


def fake_library(target, marker=None, machine=None):
    machine = target.machine if machine is None else machine
    if target.library.endswith(".so"):
        header = b"\x7fELF\x02".ljust(18, b"\0") + struct.pack("<H", machine)
    else:
        header = b"MZ".ljust(60, b"\0") + struct.pack("<I", 64) + b"PE\0\0" \
            + struct.pack("<H", machine)
    return header.ljust(200, b"\0") + (target.marker if marker is None else marker) + b"\0"


class PackageRelease(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        for target in release.TARGETS:
            self.write(target, fake_library(target))

    def write(self, target, data):
        path = self.dir / "in" / target.library
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def pack(self, out="out"):
        source = self.dir / "in"
        return release.package("v9.9.9", source, source, self.dir / out, WHEN)

    def test_contents(self):
        self.assertEqual(len(self.pack()), 7)
        out = self.dir / "out"
        for target in release.TARGETS:
            path = out / f"UrGLDrv-v9.9.9-{target.archive}"
            if target.archive.endswith(".zip"):
                with zipfile.ZipFile(path) as archive:
                    self.assertIsNone(archive.testzip())
                    files = {name: archive.read(name) for name in archive.namelist()}
            else:
                with tarfile.open(path) as archive:
                    self.assertEqual(archive.getmember("System/UrGLDrv.so").mode, 0o755)
                    files = {member.name: archive.extractfile(member).read()
                             for member in archive.getmembers()}
            library = "System/" + Path(target.library).name
            self.assertEqual(set(files), {"INSTALL.txt", "LICENSE", "README.md",
                                          "System/UrGLDrv.int", library})
            self.assertEqual(files[library], fake_library(target))
            ut99 = target.archive.startswith("ut99")
            self.assertEqual(b"Unreal Tournament to use" in files["System/UrGLDrv.int"], ut99)
            install = files["INSTALL.txt"].decode("ascii")
            self.assertTrue(install.startswith(f"UrGLDrv v9.9.9 for {target.game}"))
            self.assertIn(" " + ("Game" if ut99 else "") + "RenderDevice=UrGLDrv.", install)
            self.assertEqual("WindowedRenderDevice=" in install, ut99)
            self.assertEqual("\r\n" in install, target.archive.endswith(".zip"))
            self.assertLessEqual(max(map(len, install.splitlines())), 92)

    def test_checksums(self):
        names = [path.name for path in self.pack()]
        lines = (self.dir / "out/SHA256SUMS.txt").read_text().splitlines()
        self.assertEqual([line.split("  ")[1] for line in lines], names)
        for line in lines:
            digest, name = line.split("  ")
            data = (self.dir / "out" / name).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), digest)

    def test_same_input_gives_same_bytes(self):
        for first, second in zip(self.pack("one"), self.pack("two")):
            data = first.read_bytes()
            self.assertEqual(data, second.read_bytes(), first.name)
            if first.name.endswith(".zip"):  # both were packed in the same second
                with zipfile.ZipFile(first) as archive:
                    dates = {info.date_time for info in archive.infolist()}
                self.assertEqual(dates, {time.gmtime(WHEN)[:6]})
            else:
                self.assertEqual(struct.unpack_from("<I", data, 4)[0], WHEN)

    def test_refuses_mixed_up_libraries(self):
        by_name = {target.archive: target for target in release.TARGETS}
        right = by_name["ut99-win64-v469f.zip"]
        other = by_name["ut99-win32-v469f.zip"]
        for data, message in (
                (fake_library(other), "processor"),
                (fake_library(right, machine=release.X86), "processor"),
                (fake_library(right, marker=b"UT2004 v3374 (64-bit)"), "does not say"),
                (b"", "processor"),
                (b"MZ".ljust(60, b"\0") + b"\xff\xff\xff\xff", "processor")):
            self.write(right, data)
            with self.assertRaisesRegex(ValueError, f"build_ut99_win64.*{message}"):
                self.pack()
            self.assertFalse((self.dir / "out").exists())

    def test_keeps_an_existing_release(self):
        self.pack()
        with self.assertRaisesRegex(ValueError, "not empty"):
            self.pack()

    def test_every_other_download_exists(self):
        names = " ".join(target.archive for target in release.TARGETS)
        for target in release.TARGETS:
            for word in target.other.split():
                if "-win" in word:
                    self.assertIn(word + ".zip", names)


if __name__ == "__main__":
    unittest.main()

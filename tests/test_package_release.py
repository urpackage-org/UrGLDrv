"""Pack release archives from made-up libraries: contents, repeatability and mix-ups."""

import hashlib
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import time
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import package_release as release

WHEN = 1798500000


def fake_library(target, text=None, is_library=True):
    """Headers, one section with the text and nothing else."""
    text = (target.marker if text is None else text) + b"\0"
    if target.library.endswith(".so"):
        header = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01", 3 if is_library else 1,
                             target.machine, 1, 0, 0, 64 + len(text), 0, 64, 0, 0, 64, 2, 0)
        return header + text + bytes(2 * 64)
    header = b"MZ".ljust(60, b"\0") + struct.pack("<I", 64)
    header += struct.pack("<4sHHIIIHH", b"PE\0\0", target.machine, 1, 0, 0, 0, 0,
                          0x2000 if is_library else 0)
    header += struct.pack("<8sIIIIIIHHI", b".rdata", 0, 0, len(text), 128, 0, 0, 0, 0, 0)
    return header + text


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
            moved = ut99 or target.archive.endswith(".tar.gz")  # options that left UrGLDrv.ini
            self.assertEqual("UPDATING FROM v0.3.6 OR OLDER" in install, moved)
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
        one = self.pack("one")
        two = self.pack("two")
        for name in ("LICENSE", "README.md", "System/UrGLDrv.int", "System/ut99/UrGLDrv.int"):
            path = self.dir / "crlf" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes((ROOT / name).read_bytes().replace(b"\n", b"\r\n"))
        with mock.patch.object(release, "ROOT", self.dir / "crlf"):  # a checkout on Windows
            three = self.pack("three")
        for first, second, third in zip(one, two, three):
            data = first.read_bytes()
            self.assertEqual(data, second.read_bytes(), first.name)
            self.assertEqual(data, third.read_bytes(), first.name)
            if first.name.endswith(".zip"):  # both were packed in the same second
                with zipfile.ZipFile(first) as archive:
                    dates = {info.date_time for info in archive.infolist()}
                self.assertEqual(dates, {time.gmtime(WHEN)[:6]})
            else:
                self.assertEqual(struct.unpack_from("<I", data, 4)[0], WHEN)

    def test_refuses_wrong_libraries(self):
        by_name = {target.archive.partition(".")[0]: target for target in release.TARGETS}
        win64, win32 = by_name["ut99-win64-v469f"], by_name["ut99-win32-v469f"]
        linux = by_name["ut99-linux-x64-v469f"]
        for target, data, message in (
                (win64, fake_library(win32), "not a complete library"),
                (win64, fake_library(by_name["ut2004-win64-v3374"]), "does not say"),
                (win32, fake_library(by_name["ut99-win32-v436"]), "does not say"),
                (linux, fake_library(by_name["ut2004-linux-x64-v3374"]), "does not say"),
                (win64, fake_library(win64)[:-1], "not a complete library"),
                (linux, fake_library(linux)[:-1], "not a complete library"),
                (win64, fake_library(win64, is_library=False), "not a complete library"),
                (linux, fake_library(linux, is_library=False), "not a complete library"),
                (linux, fake_library(linux, linux.marker + b"\0libasan.so.8"), "test build"),
                (linux, fake_library(linux, linux.marker + b"\0libubsan.so.1"), "test build"),
                (win64, b"", "not a complete library"),
                (win64, b"MZ".ljust(60, b"\0") + b"\xff\xff\xff\xff", "not a complete library")):
            self.write(target, data)
            with self.assertRaisesRegex(ValueError, f"{target.library}.*{message}"):
                self.pack()
            self.assertFalse((self.dir / "out").exists())
            self.write(target, fake_library(target))
        with mock.patch.object(release, "ROOT", self.dir), self.assertRaises(FileNotFoundError):
            self.pack()  # no LICENSE there
        self.assertFalse((self.dir / "out").exists())

    def test_keeps_an_existing_release(self):
        self.pack()
        with self.assertRaisesRegex(ValueError, "not empty"):
            self.pack()

    def test_every_other_download_exists(self):
        names = " ".join(target.archive for target in release.TARGETS)
        for target in release.TARGETS:
            for word in target.other.replace(",", "").split():
                if "-win" in word:
                    self.assertIn(word + ".zip", names)


if __name__ == "__main__":
    unittest.main()

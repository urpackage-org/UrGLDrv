import contextlib
import io
import json
import os
import runpy
import shutil
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

REQUIRED = os.environ.get("URGL_REQUIRE_SCRIPT_TESTS") == "1"
try:
    import numpy as np
    from PIL import Image
except ImportError:
    if REQUIRED:
        raise
    print("Skipping texture pack tests (Pillow and NumPy are required)")
    sys.exit(77)
MAGICK = REQUIRED or shutil.which("magick")

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import pack_upbr
import urgl_pbr_forge as forge


def package(names, imports, name_count=None):
    """An Unreal package with nothing but a name table and an import table."""
    def length(n):
        return bytes([n]) if n < 64 else bytes([0x40 | n & 0x3F, n >> 6])

    table = b"".join(length(len(n) + 1) + n + b"\0" + bytes(4) for n in names)
    entries = b"".join(bytes([cpkg, cname]) + struct.pack("<i", outer) + bytes([obj])
                       for cpkg, cname, outer, obj in imports)
    header = struct.pack("<IHHIIIIIII", 0x9E2A83C1, 128, 29, 0,
                         len(names) if name_count is None else name_count, 36,
                         0, 0, len(imports), 36 + len(table))
    return header + table + entries


# What the forge measures on a texture without a fault.
RECORD = {"family": "Concrete", "diffuse": True, "emissive": False,
          "delta_e": 1.0, "ssim": 0.99, "unit_normal_err": 0.0, "min_nz": 0.5,
          "seam_err_normal": 0.0, "has_nan": False, "wet_plastic_violation": False}


class TextureTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=Path.cwd())
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / "TexturesPBR"
        self.source.mkdir()

    def pack(self):
        output = self.root / "test.upbr"
        argv = ["pack_upbr", str(self.source), "-o", str(output)]
        with patch.object(sys, "argv", argv), patch.object(tempfile, "tempdir", self.root):
            pack_upbr.main()
        with zipfile.ZipFile(output) as archive:
            return {name: archive.read(name) for name in archive.namelist()}

    @unittest.skipUnless(MAGICK, "ImageMagick is required for DXT encoding")
    def test_orm_and_split_height(self):
        Image.new("RGB", (8, 8), (255, 128, 0)).save(self.source / "Floor_ORM.tga")
        height = Image.new("RGB", (8, 8), (32, 255, 255))
        height.paste((224, 0, 0), (4, 0, 8, 8))
        height.save(self.source / "Floor_H.tga")
        packed = self.pack()

        self.assertEqual(list(packed), ["Floor_ORMH.dds"])
        with Image.open(io.BytesIO(packed["Floor_ORMH.dds"])) as image:
            self.assertAlmostEqual(image.getpixel((0, 0))[3], 32, delta=2)
            self.assertAlmostEqual(image.getpixel((7, 0))[3], 224, delta=2)

    @unittest.skipUnless(MAGICK, "ImageMagick is required for DXT encoding")
    def test_mixed_case_orm_and_split_height(self):
        Image.new("RGB", (8, 8), (245, 60, 40)).save(self.source / "Floor_ORM.tga")
        Image.new("L", (8, 8), 32).save(self.source / "floor_H.tga")
        packed = self.pack()

        self.assertEqual(list(packed), ["Floor_ORMH.dds"])
        with Image.open(io.BytesIO(packed["Floor_ORMH.dds"])) as image:
            self.assertEqual(image.mode, "RGBA")
            for actual, expected in zip(image.getpixel((0, 0)), (245, 60, 40, 32)):
                self.assertAlmostEqual(actual, expected, delta=5)

    @unittest.skipUnless(MAGICK, "ImageMagick is required for DXT encoding")
    def test_orm_alpha_requires_explicit_use(self):
        atlas = Image.new("RGBA", (8, 8), (255, 128, 0, 32))
        atlas.paste((255, 128, 0, 224), (4, 0, 8, 8))
        atlas.save(self.source / "Body_ORM.tga")
        atlas.save(self.source / "Relief_ORMH.tga")
        package = self.source / "Players"
        package.mkdir()
        atlas.save(package / "Masked_ORM.tga")
        Image.new("L", (8, 8), 96).save(package / "Masked_H.tga")
        (self.source / "UrGLDrv_Materials.ini").write_text(
            "[Masked]\nskinmaskinormalpha=0\n[ Players.Masked ]\n"
            "SkinMaskInOrmAlpha=On ; atlas mask\n", encoding="utf-8-sig"
        )
        packed = self.pack()

        self.assertIn("Body_ORM.dds", list(packed))
        self.assertNotIn("Body_ORMH.dds", packed)
        self.assertEqual(packed["Body_ORM.dds"][84:88], b"DXT1")
        for name in ("Relief_ORMH.dds", "Players/Masked_ORM.dds"):
            with self.subTest(name=name):
                self.assertEqual(packed[name][84:88], b"DXT5")
                with Image.open(io.BytesIO(packed[name])) as image:
                    self.assertAlmostEqual(image.getpixel((0, 0))[3], 32, delta=2)
                    self.assertAlmostEqual(image.getpixel((7, 0))[3], 224, delta=2)

    @unittest.skipUnless(MAGICK, "ImageMagick is required for DXT encoding")
    def test_shared_orm_skin_masks(self):
        atlas = Image.new("RGBA", (8, 8), (255, 128, 0, 64))
        for pkg in ("Other", "Players"):
            (self.source / pkg).mkdir()
        for name in ("Body", "Base", "Shared", "Unused", "Relief", "Other/Armor", "Other/Shared",
                     "Players/Plate", "Players/Base"):
            atlas.save(self.source / f"{name}_ORM.tga")
        Image.new("L", (8, 8), 96).save(self.source / "Relief_H.tga")
        (self.source / "UrGLDrv_Materials.ini").write_text(
            "[Players.Body]\nSkinMaskInOrmAlpha=True\n"
            "[Players.Team]\nOrmFrom=Other.Group.BASE\nSkinMaskInOrmAlpha=Yes\n"
            "[Variant]\nOrmFrom=Shared\n[Players.Variant]\nSkinMaskInOrmAlpha=1\n"
            "[UnusedVariant]\nOrmFrom=Unused\nSkinMaskInOrmAlpha=off\n"
            "[Players.Guard]\nOrmFrom=Other.Armor\nSkinMaskInOrmAlpha=1\n"
            "[Elite]\nOrmFrom=Plate\n[Players.Elite]\nSkinMaskInOrmAlpha=1\n"
            "[Players.Relief]\nSkinMaskInOrmAlpha=On\n", encoding="utf-8"
        )
        packed = self.pack()
        for name in ("Body", "Base", "Shared", "Other/Armor", "Players/Plate"):
            with self.subTest(name=name):
                data = packed[f"{name}_ORM.dds"]
                self.assertEqual(data[84:88], b"DXT5")
                with Image.open(io.BytesIO(data)) as image:
                    self.assertAlmostEqual(image.getpixel((0, 0))[3], 64, delta=2)
        for name in ("Unused", "Other/Shared", "Players/Base"):
            self.assertEqual(packed[f"{name}_ORM.dds"][84:88], b"DXT1", name)
        with Image.open(io.BytesIO(packed["Relief_ORMH.dds"])) as image:
            self.assertAlmostEqual(image.getpixel((0, 0))[3], 96, delta=2)

    def test_failed_pack_keeps_the_old_archive(self):
        Image.new("RGB", (4, 4), 64).save(self.source / "Wall_D.png")
        output = self.root / "test.upbr"
        output.write_bytes(b"old archive")
        with patch.object(pack_upbr.shutil, "which", return_value="magick"), \
             patch.object(pack_upbr, "encode_dxt_dds", side_effect=RuntimeError("no space")), \
             self.assertRaises(RuntimeError):
            self.pack()
        self.assertEqual(output.read_bytes(), b"old archive")
        self.assertEqual(sorted(p.name for p in self.root.iterdir()), ["TexturesPBR", "test.upbr"])

    def test_a_folder_without_textures_keeps_the_old_archive(self):
        (self.source / "readme.txt").write_text("no pictures", encoding="utf-8")
        output = self.root / "test.upbr"
        output.write_bytes(b"old archive")
        with patch.object(pack_upbr.shutil, "which", return_value="magick"):
            with self.assertRaisesRegex(SystemExit, "no textures"):
                self.pack()
            self.assertEqual(output.read_bytes(), b"old archive")
            self.assertEqual(sorted(p.name for p in self.root.iterdir()),
                             ["TexturesPBR", "test.upbr"])
            # Settings for the game's own pictures are a pack, too.
            (self.source / "UrGLDrv_Materials.ini").write_text("[Wall]\n", encoding="utf-8")
            self.assertEqual(self.pack(), {"UrGLDrv_Materials.ini": b"[Wall]\n"})

    def test_two_packers_do_not_share_a_file(self):
        Image.new("RGB", (4, 4), 64).save(self.source / "Wall_D.png")
        other = self.root / "test.upbr.tmp"
        other.write_bytes(b"not ours")
        calls = []

        def encode(*args):
            calls.append(args)
            if len(calls) > 1:
                return b"second"
            # A whole second run, while the first one is still at work.
            self.assertEqual(self.pack(), {"Wall_D.dds": b"second"})
            return b"first"

        with patch.object(pack_upbr.shutil, "which", return_value="magick"), \
             patch.object(pack_upbr, "encode_dxt_dds", side_effect=encode):
            self.assertEqual(self.pack(), {"Wall_D.dds": b"first"})
        self.assertEqual(other.read_bytes(), b"not ours")
        self.assertEqual(sorted(p.name for p in self.root.iterdir()),
                         ["TexturesPBR", "test.upbr", "test.upbr.tmp"])

    def test_two_material_files_are_an_error(self):
        for name in ("UrGLDrv_Materials.ini", "urgldrv_materials.INI"):
            (self.source / name).write_text("[Wall]\n", encoding="utf-8")
        if len(list(self.source.iterdir())) < 2:
            self.skipTest("the file system ignores case")
        with patch.object(pack_upbr.shutil, "which", return_value="magick"), \
             self.assertRaisesRegex(SystemExit, "UrGLDrv_Materials.ini"):
            self.pack()
        self.assertFalse((self.root / "test.upbr").exists())

    def test_material_booleans(self):
        ini = self.source / "UrGLDrv_Materials.ini"
        values = ("1", "TrUe", "YeS", "oN", "0", "FaLsE", "nO", "OfF")
        ini.write_text("".join(f"[Tex{i}]\nSkinMaskInOrmAlpha={value}\n"
                               "SkinMaskInOrmAlpha=invalid\n"
                               for i, value in enumerate(values)), encoding="utf-16")
        self.assertEqual(pack_upbr.read_skin_masks(ini),
                         {f"tex{i}": i < 4 for i in range(len(values))})

    def test_high_depth_scalar_modes(self):
        for mode in ("I;16", "I;16B", "I", "F"):
            with self.subTest(mode=mode):
                byteorder = "big" if mode == "I;16B" else "little"
                values = (0, 16384, 32768, 65535)
                if mode.startswith("I;16"):
                    image = Image.frombytes(mode, (4, 1), b"".join(
                        value.to_bytes(2, byteorder) for value in values
                    ))
                else:
                    image = Image.new(mode, (4, 1))
                    image.putdata(values)
                with patch.object(Image, "open", return_value=image):
                    orm, _ = pack_upbr.pack_orm_image({"r": Path("Wall_R.png")}, 0)
                self.assertEqual(np.asarray(orm)[0, :, 1].tolist(), [0, 64, 128, 255])

    def test_16_bit_png_map_kinds(self):
        for name in ("Split_A", "Split_S", "Split_M", "Split_H", "Packed_ORM", "Packed_H",
                     "Explicit_ORMH", "Color_D", "Glow_E", "Normal_N"):
            Image.new("I;16", (4, 4), 16384).save(self.source / f"{name}.png")
        captured = {}

        def capture(image, comp, tmp_dir, tag):
            captured[tag] = image.getpixel((0, 0))
            return tag.encode()

        with patch.object(pack_upbr.shutil, "which", return_value="magick"), \
             patch.object(pack_upbr, "encode_dxt_dds", side_effect=capture):
            packed = self.pack()
        for name, expected in {
            "Split_ORMH.dds": (64, 191, 64, 64),
            "Packed_ORMH.dds": (64, 64, 64, 64),
            "Explicit_ORMH.dds": (64, 64, 64, 255),
            "Color_D.dds": (64, 64, 64),
            "Glow_E.dds": (64, 64, 64, 64),
        }.items():
            with self.subTest(name=name):
                self.assertEqual(captured[packed[name].decode()], expected)
        normal = packed["Normal_N.dds"]
        self.assertEqual((normal[148], normal[156]), (64, 64))

    def test_bc5_normal_mips_on_repack(self):
        source = Image.new("RGB", (16, 16), (204, 170, 221))
        original = pack_upbr.encode_normal_bc5_dds(source, 0)
        for name, dds in {
            "DX10": original,
            "ATI2": original[:84] + b"ATI2" + original[88:128] + original[148:],
        }.items():
            with self.subTest(format=name), Image.open(io.BytesIO(dds)) as image:
                repacked = pack_upbr.encode_normal_bc5_dds(image, 0)
                offset = 148 + 4 * 4 * 16  # First block of mip 1, after the 16x16 base.
                for channel_offset in (0, 8):
                    index = offset + channel_offset
                    self.assertAlmostEqual(repacked[index], original[index], delta=1)

    def test_forge_material_words(self):
        for name, family in {
            "ArmorPlate01": "BareMetal",
            "DoorHandle": "PaintedMetal",
            "Bulkhead": "Concrete",
            "SurfaceMetal": "PaintedMetal",
            "PharmacySign": "GlassTech",
            "HeadquartersWall": "Concrete",
            "WarmConcrete": "Concrete",
            "02_CYBORG_Head4": "SkinHair",
            "PlayerFace": "SkinHair",
            "Trim_Floor_S05": "StoneBrick",
            # Names from the games.
            "woodenfloor01": "Wood",
            "metalb1": "PaintedMetal",
            "agrate2a": "BareMetal",
            "TubeVent_t": "BareMetal",
            "Cliffbrk4a": "StoneBrick",
            "blastdoorskin": "PaintedMetal",
            "Logo-DE2": "Concrete",
            "BigRocketTop": "Concrete",
        }.items():
            with self.subTest(name=name):
                self.assertEqual(forge.classify_material("World", name), family)
        self.assertEqual(forge.classify_material("SoldierSkins", "SDLRa4"), "SkinHair")
        self.assertEqual(forge.classify_material("mercskins", "Body04"), "SkinHair")

    def test_forge_skip_words(self):
        world_names = {
            "WoodFlooring01", "metalstairtreadflooring", "StartPad", "BrickClipped",
            "CopperRing", "SpringMetal", "MetalEarthBrown", "stonewaveedge",
            "HudsonBrick", "MaskedGrate", "sg_splatefloor1", "cf_oceanicfloor", "AW-Crossbeam1",
        }
        excluded = {"HudIcon", "02_HUD_Icon", "SkyCloud01", "Glass_Clear", "Earth02", "RingFX",
                    "AW-Waterfade2", "cf_fireeffect1", "utflare8", "facewatermask"}
        imported = {("World", name) for name in world_names | excluded}
        with patch.object(forge, "parse_package_imports", return_value=(imported, set())), \
             patch.object(forge, "find_file_ci", return_value=self.root / "World.utx"), \
             patch.object(forge.subprocess, "run") as command:
            command.return_value = forge.subprocess.CompletedProcess(
                [], 0, "Texture ExtraWoodFlooring02\nTexture HudCursor\n")
            pairs = forge.collect_map_textures(self.root, [self.root / "Test.ut2"], False, ["World"])
        self.assertEqual({name for _, name in pairs}, world_names | {"ExtraWoodFlooring02"})

    def test_forge_invalidates_cached_stages(self):
        textures = self.root / "Textures"
        textures.mkdir()
        package = textures / "World.utx"
        package.write_bytes(b"original")
        work = self.root / "work"
        out = self.root / "out"
        calls = []

        def export(command, **kwargs):
            calls.append("export")
            self.assertEqual(Path(command[4]), package)
            Image.new("RGB", (32, 32)).save(command[3])
            return forge.subprocess.CompletedProcess(command, 0)

        def upscale(raw, target, is_char, max_edge):
            calls.append(("upscale", max_edge))
            Image.new("RGBA", (32, 32), (max_edge // 8, 0, 0, 255)).save(target)

        def moge(up, target, is_char):
            with Image.open(up) as image:
                calls.append(("moge", image.getpixel((0, 0))[0]))
                image.save(target)

        def run(max_edge):
            argv = ["forge", "--game-dir", str(self.root), "--maps", "Test.ut2",
                    "--work-dir", str(work), "--out-root", str(out), "--max-edge", str(max_edge)]
            with patch.object(sys, "argv", argv):
                forge.main()

        with patch.object(forge.urllib.request, "urlopen"), \
             patch.object(forge, "collect_map_textures", return_value=[("World", "Brick")]), \
             patch.object(forge.subprocess, "run", side_effect=export), \
             patch.object(forge, "comfy_toroidal_upscale", side_effect=upscale), \
             patch.object(forge, "comfy_toroidal_moge_normal", side_effect=moge), \
             patch.object(forge, "forge_texture", return_value=None):
            run(1024)
            self.assertEqual(calls, ["export", ("upscale", 1024), ("moge", 128)])
            calls.clear()
            run(1024)
            self.assertEqual(calls, [])
            run(512)
            self.assertEqual(calls, [("upscale", 512), ("moge", 64)])
            calls.clear()
            package.write_bytes(b"updated package")
            run(512)
            self.assertEqual(calls, ["export", ("upscale", 512), ("moge", 64)])

    def test_forge_fails_when_a_gate_fails(self):
        (self.root / "Textures").mkdir()
        (self.root / "Textures/World.utx").touch()
        argv = ["forge", "--game-dir", str(self.root), "--maps", "Test.ut2",
                "--work-dir", str(self.root / "work"), "--out-root", str(self.root / "out")]
        for change, status in (
                ({}, 0), ({"delta_e": 3.6}, 1), ({"wet_plastic_violation": True}, 1),
                ({"ssim": 0.88, "seam_err_normal": 0.0156}, 0),
                ({"ssim": 0.8799}, 1), ({"seam_err_normal": 0.0158}, 1),
                # Without a diffuse map the game keeps its own picture.
                ({"diffuse": False, "delta_e": 9.0, "ssim": 0.2}, 0),
                ({"diffuse": False, "seam_err_normal": 0.0158}, 1)):
            with self.subTest(change=change), \
                 patch.object(sys, "argv", argv), \
                 patch.object(forge.urllib.request, "urlopen"), \
                 patch.object(forge, "collect_map_textures", return_value=[("World", "Brick")]), \
                 patch.object(forge, "refresh_cached_image", return_value=True), \
                 patch.object(forge, "forge_texture", return_value={**RECORD, **change}):
                self.assertEqual(forge.main(), status)

    def test_forge_fails_without_a_texture(self):
        path = self.root / "Test.ut2"
        argv = ["forge", "--game-dir", str(self.root), "--maps", str(path),
                "--work-dir", str(self.root / "work"), "--out-root", str(self.root / "out")]
        for case, data, problems in (("no textures", package([b"Core"], []), 0),
                                     ("damaged", package([], [], name_count=9), 1)):
            with self.subTest(case=case):
                path.write_bytes(data)
                with patch.object(sys, "argv", argv), patch("urllib.request.urlopen"), \
                     self.assertRaises(SystemExit) as stop:
                    runpy.run_path(forge.__file__, run_name="__main__")
                self.assertEqual(stop.exception.code, 1)
                report = json.loads((self.root / "out/qa_report.json").read_text(encoding="utf-8"))
                self.assertEqual(len(report["problems"]), problems)

    def test_forge_fails_when_something_is_left_out(self):
        (self.root / "Textures").mkdir()
        for name in ("World", "Extra"):
            (self.root / f"Textures/{name}.utx").touch()
        names = [b"Core", b"Package", b"Engine", b"Texture", b"World", b"Brick", b"Door",
                 b"Script", b"Wall"]
        map_file = self.root / "Test.ut2"
        map_file.write_bytes(package(names, [
            (0, 1, 0, 4), (2, 3, -1, 5), (2, 3, -1, 6), (0, 1, 0, 7), (2, 3, -4, 8)]))
        damaged = self.root / "Damaged.ut2"
        damaged.write_bytes(map_file.read_bytes()[:50])
        made = {"Brick", "Door", "Floor"}
        for case, options, fails, left_out in (
                ("nothing", ["--extra-utx", "Extra"], (), None),
                ("a texture", [], ("Door",), "World.Door"),
                ("a map", ["--maps", str(map_file), str(damaged)], (), "Damaged.ut2"),
                ("a list", ["--extra-utx", "Extra"], ("list",), "Extra.utx"),
                ("a package", ["--extra-utx", "Extar"], (), "Extar")):
            def unrealizer(command, **kwargs):
                if command[1] == "list":
                    return forge.subprocess.CompletedProcess(
                        command, int("list" in fails), "" if "list" in fails else "Texture Floor\n")
                if command[-1] in fails:
                    return forge.subprocess.CompletedProcess(command, 1)
                Image.new("RGB", (32, 32)).save(command[3])
                return forge.subprocess.CompletedProcess(command, 0)

            out = self.root / case
            argv = ["forge", "--game-dir", str(self.root), "--maps", str(map_file),
                    "--work-dir", str(out / "work"), "--out-root", str(out), *options]
            with self.subTest(left_out=case), \
                 patch.object(sys, "argv", argv), \
                 patch.object(forge.urllib.request, "urlopen"), \
                 patch.object(forge.subprocess, "run", side_effect=unrealizer), \
                 patch.object(forge, "comfy_toroidal_upscale"), \
                 patch.object(forge, "comfy_toroidal_moge_normal"), \
                 patch.object(forge, "forge_texture", return_value=RECORD) as texture, \
                 contextlib.redirect_stdout(io.StringIO()) as output:
                status = forge.main()
                report = json.loads((out / "qa_report.json").read_text(encoding="utf-8"))
                self.assertEqual(status, 0 if left_out is None else 1)
                self.assertEqual(report["gates_passed"], left_out is None)
                self.assertEqual(len(report["problems"]), 0 if left_out is None else 1)
                if left_out:
                    self.assertIn(left_out, report["problems"][0])
                    self.assertIn(left_out, output.getvalue())
                # The rest is made all the same.
                want = made - set(fails) - (set() if case == "nothing" else {"Floor"})
                self.assertEqual({call.args[1] for call in texture.call_args_list}, want)
                # A texture inside a script package is no fault, but it is named.
                self.assertRegex(output.getvalue(), r"No \.utx file.*Script")

    def test_forge_skips_damaged_packages(self):
        names = [b"Core", b"Package", b"Engine", b"Texture", b"World", b"Brick"]
        good = package(names, [(0, 1, 0, 4), (2, 3, -1, 5)])
        path = self.root / "Test.ut2"
        path.write_bytes(good)
        self.assertEqual(forge.parse_package_imports(path), ({("World", "Brick")}, set()))
        # A name turns into a file name.
        imports = [(0, 1, 0, 4), (2, 3, -1, 5), (2, 3, -1, 6)]
        for bad in (b"Bri\0ck", b"Bri\nck", b"../Brick", b"..\\Brick", b"C:Brick",
                    b"..", b"", b"x" * 65):
            with self.subTest(bad=bad):
                path.write_bytes(package(names + [bad], imports))
                self.assertEqual(forge.parse_package_imports(path), ({("World", "Brick")}, set()))
        for case, data in {
            "empty": b"",
            "no package": b"PK" + good[2:],
            "cut in the names": good[:50],
            "cut in the imports": good[:-3],
            "too many names": package(names, [], name_count=5000),
            "missing outer": package(names, [(0, 1, 0, 4), (2, 3, -9, 5)]),
        }.items():
            with self.subTest(case=case), \
                 contextlib.redirect_stdout(io.StringIO()) as output:
                path.write_bytes(data)
                self.assertEqual(forge.parse_package_imports(path), (set(), set()))
                self.assertIn("Test.ut2", output.getvalue())

    def test_forge_measures_the_picture_it_writes(self):
        def stripes(path, size, width, dark, light):
            row = np.where(np.arange(size) // width % 2, light, dark).astype(np.uint8)
            Image.fromarray(np.tile(row, (size, 1))).convert("RGBA").save(path)

        raw, up = self.root / "raw.png", self.root / "up.png"
        stripes(raw, 32, 2, 208, 240)
        stripes(up, 64, 4, 214, 234)
        record = forge.forge_texture("World", "Brick", raw, up, self.root / "moge.png",
                                     self.root / "pbr-only", self.root / "full")
        with Image.open(self.root / "full/World/Brick_D.tga") as image:
            small = np.asarray(image.resize((32, 32), Image.Resampling.LANCZOS)) / 255.0
        with Image.open(raw) as image:
            stock = np.asarray(image.convert("RGB")) / 255.0
        luma = (0.2126, 0.7152, 0.0722)
        ssim = forge.compute_ssim_gray(stock @ luma, small @ luma)
        self.assertLess(ssim, 0.88)
        self.assertTrue(record["diffuse"])
        self.assertAlmostEqual(record["ssim"], ssim, places=3)
        lab = forge.rgb_to_lab(small) - forge.rgb_to_lab(stock)
        self.assertAlmostEqual(record["delta_e"], np.sqrt((lab ** 2).sum(axis=-1)).mean(), places=2)

    def test_forge_removes_obsolete_optional_maps(self):
        raw = self.root / "raw.png"
        Image.new("RGBA", (32, 32), (96, 96, 96, 128)).save(raw)
        pbr_only = self.root / "pbr-only"
        full = self.root / "full"
        for output in (pbr_only, full):
            (output / "World").mkdir(parents=True)
            (output / "World/Brick_E.tga").touch()
        (full / "World/Brick_D.tga").touch()

        record = forge.forge_texture("World", "Brick", raw, raw, self.root / "moge.png",
                                     pbr_only, full)
        self.assertFalse(record["diffuse"])
        for output in (pbr_only, full):
            self.assertEqual(sorted(p.name for p in (output / "World").iterdir()),
                             ["Brick_N.tga", "Brick_ORM.tga"])

        keep = [pbr_only / "World/Lamp_D.tga"]
        for output in (pbr_only, full):
            keep.extend(output / "World" / name for name in
                        ("Lamp_H.tga", "Lamp_N.dds", "Lamp2_ORM.tga"))
        for path in keep:
            path.write_bytes(b"artist")
        for size, alpha in (((16, 32), 255), ((32, 32), 0)):
            with self.subTest(size=size, alpha=alpha):
                lamp = Image.new("RGBA", (32, 32), (64, 64, 64, 255))
                lamp.paste((255, 255, 255, 255), (8, 8, 16, 16))
                lamp.save(raw)
                args = ("World", "Lamp", raw, raw, self.root / "moge.png", pbr_only, full)
                self.assertIsNotNone(forge.forge_texture(*args))
                generated = [output / "World" / f"Lamp_{suffix}.tga"
                             for output in (pbr_only, full) for suffix in ("N", "ORM", "E")]
                generated.append(full / "World/Lamp_D.tga")
                for path in generated:
                    self.assertTrue(path.is_file(), path)

                Image.new("RGBA", size, (64, 64, 64, alpha)).save(raw)
                self.assertIsNone(forge.forge_texture(*args))
                for path in generated:
                    self.assertFalse(path.exists(), path)
                for path in keep:
                    self.assertEqual(path.read_bytes(), b"artist")

        # The forge writes only 24-bit RGB. An artist's RGBA replacement is not its output.
        custom = full / "World/Lamp_ORM.tga"
        Image.new("RGBA", (32, 32), (127, 64, 0, 32)).save(custom)
        original = custom.read_bytes()
        self.assertIsNone(forge.forge_texture(*args))
        self.assertTrue(custom.exists())
        self.assertEqual(custom.read_bytes(), original)

    def test_readme_skin_mask_precedence(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        entry = next(line for line in readme.splitlines() if line.startswith("- `SkinMaskInOrmAlpha`"))
        self.assertIn("takes priority over a separate `_H` map", entry)

    def test_packer_documents_its_codecs(self):
        description = pack_upbr.__doc__.split("Requires:", 1)[0]
        self.assertNotIn("BC7", description)
        for codec in ("BC5", "DXT1", "DXT5"):
            self.assertIn(codec, description)


if __name__ == "__main__":
    unittest.main()

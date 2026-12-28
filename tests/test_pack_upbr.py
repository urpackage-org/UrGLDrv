import io
import shutil
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

try:
    import numpy as np
    from PIL import Image
except ImportError:
    print("Skipping texture pack tests (Pillow and NumPy are required)")
    sys.exit(77)

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import pack_upbr
import urgl_pbr_forge as forge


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

    @unittest.skipUnless(shutil.which("magick"), "ImageMagick is required for DXT encoding")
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

    @unittest.skipUnless(shutil.which("magick"), "ImageMagick is required for DXT encoding")
    def test_mixed_case_orm_and_split_height(self):
        Image.new("RGB", (8, 8), (245, 60, 40)).save(self.source / "Floor_ORM.tga")
        Image.new("L", (8, 8), 32).save(self.source / "floor_H.tga")
        packed = self.pack()

        self.assertEqual(list(packed), ["Floor_ORMH.dds"])
        with Image.open(io.BytesIO(packed["Floor_ORMH.dds"])) as image:
            self.assertEqual(image.mode, "RGBA")
            for actual, expected in zip(image.getpixel((0, 0)), (245, 60, 40, 32)):
                self.assertAlmostEqual(actual, expected, delta=5)

    @unittest.skipUnless(shutil.which("magick"), "ImageMagick is required for DXT encoding")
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

    @unittest.skipUnless(shutil.which("magick"), "ImageMagick is required for DXT encoding")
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
            command.return_value.stdout = "Texture ExtraWoodFlooring02\nTexture HudCursor\n"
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
        self.assertIsNotNone(record)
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

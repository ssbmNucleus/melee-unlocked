"""Check the exact GX keys prepared from a shared vertex program."""
# SPDX-License-Identifier: GPL-2.0-or-later
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from build_vulkan_seed import HEADER, RECIPE, pack, shader_identity

SYS = Path(__file__).resolve().parents[1] / "slippi_sys"


class VulkanSeedTest(unittest.TestCase):
    def test_shipped_seeds_belong_to_this_shader_generator(self):
        # The game ignores a seed recorded for other shader sources (gx_shader.cpp, gx_shader.h): a
        # fresh install then prepares nothing and compiles each pipeline at its first draw.
        for name in ("vulkan-dxc.seed", "vulkan-glslang.seed"):
            _, count, identity, _ = HEADER.unpack_from((SYS / name).read_bytes())
            self.assertGreater(count, 0, name)
            self.assertEqual(identity, shader_identity(), f"{name}: record or restamp it for the current shader sources")

    def test_vertex_and_cull_variants_keep_the_recorded_shader_pair(self):
        recorded = [
            (1, 10, 51, 61, 3, 0),  # Two GX UIDs generate the same vertex program.
            (2, 20, 51, 62, 7, 0),
            (3, 30, 52, 63, 5, 0),  # This different vertex program stays separate.
            (3, 10, 52, 61, 0x8003, 0),
            (3, 10, 52, 61, 0x8004, 0),  # Different blend bits prevent a cull substitution.
        ]
        expected = {*recorded, (1, 20, 51, 62, 7, 0), (2, 10, 51, 61, 3, 0),
                    (1, 10, 51, 61, 0x8003, 0), (2, 10, 51, 61, 0x8003, 0), (3, 10, 52, 61, 3, 0)}
        module = bytes.fromhex("03022307") + bytes(16)
        modules = dict.fromkeys((51, 52, 61, 62, 63), module)
        with TemporaryDirectory(prefix="vulkan-seed-pack-") as directory:
            outputs = []
            for i, order in enumerate((recorded, reversed(recorded))):
                pipeline = {(r[0], r[1], r[4]): RECIPE.pack(*r) for r in order}
                path = Path(directory) / f"seed-{i}.bin"
                pack(pipeline, modules, path, shader=bytes, raw=True)
                outputs.append(path.read_bytes())
        self.assertEqual(outputs[0], outputs[1])
        _, count, _, _ = HEADER.unpack_from(outputs[0])
        self.assertEqual(count, len(expected))
        payload = outputs[0][HEADER.size:HEADER.size + count * RECIPE.size]
        self.assertEqual(set(RECIPE.iter_unpack(payload)), expected)


if __name__ == "__main__":
    unittest.main()

"""Pack Vulkan recipes and SPIR-V collected by isolated scripted game runs."""
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
from collections import defaultdict
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

from build_recipes import checksum

ROOT = Path(__file__).resolve().parents[1]
RECIPE = struct.Struct("<QQQQII")
HEADER = struct.Struct("<IIQQ")
MAX_RECIPES = 16384
MAX_BYTES = 4 * 1024 * 1024
MAX_DECODED_BYTES = 24 * 1024 * 1024
CULL_MASK = 3 << 15  # VulkanBackend::pipeline_state


def shader_identity():
    files = (ROOT / "port/runtime/gx" / name for name in ("gx_shader.cpp", "gx_shader.h"))
    digests = "".join(hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest() for path in files)
    return checksum(hashlib.sha256(digests.encode()).hexdigest().encode())


def recipes(cache):
    data = (cache / "vk_recipes.bin").read_bytes()
    magic, count = struct.unpack_from("<II", data)
    if magic == 0x564B5231:
        payload = data[8:]
    elif magic == 0x564B5232:
        _, _, _, digest = HEADER.unpack_from(data)
        payload = data[HEADER.size:]
        if checksum(payload) != digest:
            raise ValueError(f"invalid recipe checksum: {cache}")
    else:
        raise ValueError(f"unknown recipe format: {cache}")
    if not 0 < count <= MAX_RECIPES or len(payload) != count * RECIPE.size:
        raise ValueError(f"invalid recipe array: {cache}")
    return RECIPE.iter_unpack(payload)


def collect(caches):
    pipelines = {}
    shaders = {}
    for cache in sorted(caches):
        for vs, ps, vs_spv, ps_spv, state, _ in recipes(cache):
            state &= (1 << 18) - 1   # Keep blend/depth/cull/topology. The renderer supplies MSAA.
            entry = RECIPE.pack(vs, ps, vs_spv, ps_spv, state, 0)
            if pipelines.setdefault((vs, ps, state), entry) != entry:
                raise ValueError("the inputs disagree about the shader source for the same GX key")
            for stage, key in (("vs", vs_spv), ("ps", ps_spv)):
                if key in shaders:
                    continue
                path = cache / f"{stage}-{key:016x}.spvc"
                shaders[key] = path
    return pipelines, shaders


def read_shader(path):
    data = path.read_bytes()
    size, digest = struct.unpack_from("<QQ", data)
    words = data[16:]
    if size != len(words) or checksum(words) != digest:
        raise ValueError(f"bad shader cache entry: {path}")
    return words


def expand_keys(pipelines):
    # GX vertex UIDs can differ in inactive channel registers while generating the
    # same program. Cross the recorded UIDs for that program with its recorded
    # fragment and fixed states so MoltenVK can prepare each exact key separately.
    variants = defaultdict(set)
    cull_states = defaultdict(set)
    for entry in pipelines.values():
        vs, ps, vs_spv, _, state, _ = RECIPE.unpack(entry)
        variants[vs_spv].add(vs)
        # Cull is independent of the vertex shader. For a given pixel UID, carry
        # over observed cull modes only where the other fixed state agrees.
        cull_states[ps, state & ~CULL_MASK].add(state)
    expanded = dict(pipelines)
    for entry in pipelines.values():
        _, ps, vs_spv, ps_spv, state, _ = RECIPE.unpack(entry)
        for vs in variants[vs_spv]:
            for fixed in cull_states[ps, state & ~CULL_MASK]:
                key = (vs, ps, fixed)
                recipe = RECIPE.pack(vs, ps, vs_spv, ps_spv, fixed, 0)
                if expanded.setdefault(key, recipe) != recipe:
                    raise ValueError("a generated variant conflicts with a recorded GX key")
                if len(expanded) > MAX_RECIPES:
                    raise ValueError("Vulkan variants exceed the recipe budget")
    return expanded


def compress(payload):
    try:
        from compression import zstd
    except ImportError:
        return subprocess.run(["zstd", "-q", "-10", "--stdout", f"--stream-size={len(payload)}"],
                              input=payload, stdout=subprocess.PIPE, check=True).stdout
    return zstd.compress(payload, level=10)


def pack(pipelines, shaders, output, shader=read_shader, *, raw=False):
    observed = len(pipelines)
    pipelines = expand_keys(pipelines)
    entries = []
    for key, path in sorted(shaders.items()):
        words = shader(path)
        if len(words) < 20 or len(words) % 4 or words[:4] != b"\x03\x02\x23\x07":
            raise ValueError(f"bad SPIR-V module: {path}")
        entries.extend((struct.pack("<QQ", key, len(words)), words))
    payload = b"".join(pipelines[key] for key in sorted(pipelines)) + b"".join(entries)
    if not 0 < len(pipelines) <= MAX_RECIPES or len(payload) > MAX_DECODED_BYTES:
        raise ValueError("Vulkan seed exceeds its decoded size or recipe budget")
    encoded = payload if raw else compress(payload)
    if len(encoded) > MAX_BYTES:
        raise ValueError("Vulkan seed exceeds its shipped size budget")
    output.parent.mkdir(parents=True, exist_ok=True)
    magic = 0x564B5331 if raw else 0x564B5332
    output.write_bytes(HEADER.pack(magic, len(pipelines), shader_identity(), checksum(encoded)) + encoded)
    print(f"{output}: {len(pipelines)} pipelines ({observed} observed), {len(shaders)} shaders, {output.stat().st_size} bytes "
          f"({len(payload)} bytes decoded)", flush=True)


def compile_glslang(exe, sources, shader):
    # The game compiles ordinary GX stages with these flags in gx_vulkan.cpp.
    stage = "vert" if shader.name.startswith("vs-") else "frag"
    with tempfile.TemporaryDirectory(prefix="vulkan-seed-") as work:
        output = Path(work) / "module.spv"
        source = sources / shader.with_suffix(".hlsl").name
        subprocess.run([str(exe), "-D", "-V", "-e", "main", "-S", stage, "--target-env", "vulkan1.3",
                        "--auto-map-locations", "--shift-UBO-binding", "0", "--shift-texture-binding", "2",
                        "--shift-sampler-binding", "3", "-o", str(output), str(source)],
                       stdout=subprocess.DEVNULL, check=True)
        return output.read_bytes()


def build(caches, output):
    pack(*collect(caches), output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("cache", nargs="+", type=Path, help="per-compiler cache directories named vulkan-v1")
    parser.add_argument("--raw", action="store_true", help="build an uncompressed seed for older executables")
    parser.add_argument("--glslang", type=Path, help="glslangValidator to compile the recorded HLSL")
    parser.add_argument("--sources", type=Path, help="recorded shader-source directory for --glslang")
    args = parser.parse_args()
    if bool(args.glslang) != bool(args.sources):
        parser.error("--glslang and --sources must be supplied together")
    compiler = read_shader if not args.glslang else lambda shader: compile_glslang(args.glslang, args.sources, shader)
    pack(*collect(args.cache), args.output, compiler, raw=args.raw)

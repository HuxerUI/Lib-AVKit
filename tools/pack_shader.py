#!/usr/bin/env python3
"""Compile AVKit effect shader stages into one portable asset."""

import argparse
import json
import pathlib
import subprocess
import tempfile


PROFILES = {
    "metal-macos": ("osx", "metal"),
    "metal-ios": ("ios", "metal"),
    "gles-android": ("android", "300_es"),
    "webgl": ("asm.js", "300_es"),
    "d3d11": ("windows", "s_5_0"),
    "vulkan": ("linux", "spirv"),
    "opengl": ("linux", "430"),
}


def build(args):
    shared = pathlib.Path(__file__).resolve().parents[1] / "src/render/bgfx/shaders"
    manifest = {
        "abi": 1,
        "encoding": "hex",
        "inputs": args.inputs,
        "parameters": args.parameters,
        "binaries": [],
    }
    with tempfile.TemporaryDirectory() as directory:
        target = pathlib.Path(directory) / "stage.bin"
        for profile in args.target:
            platform, model = PROFILES[profile]
            binary = {"profile": profile}
            for stage, source in (("vertex", args.vertex), ("fragment", args.fragment)):
                if source is None:
                    continue
                subprocess.run(
                    [
                        args.shaderc, "-f", source, "-o", str(target),
                        "--platform", platform, "--type", stage, "-p", model,
                        "--varyingdef", str(shared / "varying.def.sc"),
                        "-i", str(shared), "-i", str(args.bgfx / "src"),
                    ],
                    check=True,
                )
                stage_bytes = target.read_bytes()
                if len(stage_bytes) > 1024 * 1024:
                    raise ValueError("Compiled shader stage exceeds the AVKit size limit")
                binary[stage] = stage_bytes.hex()
            manifest["binaries"].append(binary)
    args.output.write_text(json.dumps(manifest, separators=(",", ":")) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--shaderc", required=True, help="Path to shaderc from the AVKit bgfx build")
    parser.add_argument("--bgfx", required=True, type=pathlib.Path, help="Matching bgfx checkout")
    parser.add_argument("--target", required=True, choices=PROFILES, action="append")
    parser.add_argument("--fragment", required=True)
    parser.add_argument("--vertex")
    parser.add_argument("--inputs", nargs="+", required=True, help="Texture slot names in sampler order")
    parser.add_argument("--parameters", nargs="*", default=[], help="Scalar names in uniform order")
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()
    for names, maximum in ((args.inputs, 4), (args.parameters, 16), (args.target, len(PROFILES))):
        if len(names) > maximum or len(set(names)) != len(names) or any(not name or len(name) > 80 for name in names):
            parser.error("Names must be unique and within the AVKit shader ABI limits")
    build(args)


if __name__ == "__main__":
    main()

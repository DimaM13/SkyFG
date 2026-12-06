#!/usr/bin/env python3
"""Compiles all 18 SkyFG Vulkan 1.2 GLSL 450 compute shaders into core/generated/skyfg_shaders_spv.h."""

import os
import shutil
import struct
import subprocess
import sys
import tempfile

SHADERS = [
    "sf_feat_raw_rgba",
    "sf_feat_down",
    "sf_feat_norm",
    "sf_global_motion",
    "sf_flow_search",
    "sf_flow_filter",
    "sf_analyze_pair",
    "sf_scene_cut",
    "sf_occ_inpaint",
    "sf_splat_clear",
    "sf_splat_project",
    "sf_splat_resolve",
    "sf_macro_down",
    "sf_tflow_fill",
    "sf_tflow_clean",
    "sf_tflow_polish",
    "sf_tflow_refine",
    "sf_synth_rgba",
]


def find_tool(names):
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    vulkan_sdk = os.environ.get("VULKAN_SDK", "")
    if vulkan_sdk:
        for sub in ("Bin", "bin"):
            for n in names:
                for ext in (".exe", ""):
                    cand = os.path.join(vulkan_sdk, sub, n + ext)
                    if os.path.isfile(cand):
                        return cand
    ndk_candidates = [
        r"D:\AndroidSDK\ndk\30.0.16248370\shader-tools\windows-x86_64",
        r"D:\AndroidSDK\ndk\27.1.12297006\shader-tools\windows-x86_64",
    ]
    for d in ndk_candidates:
        for n in names:
            cand = os.path.join(d, n + ".exe")
            if os.path.isfile(cand):
                return cand
    return None


def main():
    root = os.path.dirname(os.path.abspath(__file__))
    shader_dir = os.path.join(root, "shaders")
    out_dir = os.path.join(root, "generated")
    os.makedirs(out_dir, exist_ok=True)
    out_header = os.path.join(out_dir, "skyfg_shaders_spv.h")

    glslc = find_tool(["glslc"])
    glslang = find_tool(["glslangValidator"])
    spirv_val = find_tool(["spirv-val"])

    if not glslc and not glslang:
        sys.exit("ERROR: Neither glslc nor glslangValidator found.")

    lines = [
        "#pragma once",
        "#include <cstdint>",
        "#include <cstddef>",
        "",
        "namespace skyfg_spv {",
        "",
    ]

    with tempfile.TemporaryDirectory() as td:
        for name in SHADERS:
            src = os.path.join(shader_dir, f"{name}.comp")
            spv = os.path.join(td, f"{name}.spv")
            if glslc:
                cmd = [glslc, "--target-env=vulkan1.2", "-O", src, "-o", spv]
            else:
                cmd = [glslang, "-V", "--target-env", "vulkan1.2", src, "-o", spv]
            subprocess.check_call(cmd)
            if spirv_val:
                subprocess.check_call([spirv_val, "--target-env", "vulkan1.2", spv])

            with open(spv, "rb") as f:
                data = f.read()
            if len(data) % 4 != 0:
                sys.exit(f"ERROR: Invalid SPIR-V size for {name}: {len(data)}")
            words = struct.unpack(f"<{len(data) // 4}I", data)
            lines.append(f"static constexpr uint32_t {name}[] = {{")
            for i in range(0, len(words), 8):
                chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
                lines.append(f"    {chunk},")
            lines.append("};")
            lines.append(f"static constexpr size_t {name}_size = sizeof({name});")
            lines.append("")
            print(f"OK: {name}.comp -> {len(data)} bytes ({len(words)} words)")

    lines.append("} // namespace skyfg_spv")
    lines.append("")

    with open(out_header, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"Wrote {out_header} ({len(SHADERS)} shaders)")

    # Also compile RGBA8 variant of sf_synth_rgba -> skyfg_synth_rgba8_spv.h
    out_rgba8 = os.path.join(out_dir, "skyfg_synth_rgba8_spv.h")
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(shader_dir, "sf_synth_rgba.comp")
        spv = os.path.join(td, "sf_synth_rgba8.spv")
        if glslc:
            cmd = [glslc, "--target-env=vulkan1.2", "-O", "-DOUT_RGBA8", src, "-o", spv]
        else:
            cmd = [glslang, "-V", "--target-env", "vulkan1.2", "-DOUT_RGBA8", src, "-o", spv]
        subprocess.check_call(cmd)
        if spirv_val:
            subprocess.check_call([spirv_val, "--target-env", "vulkan1.2", spv])
        with open(spv, "rb") as f:
            data = f.read()
        words = struct.unpack(f"<{len(data) // 4}I", data)
        rlines = [
            "#pragma once",
            "#include <cstddef>",
            "#include <cstdint>",
            "namespace skyfg_spv {",
            "inline constexpr uint32_t sf_synth_rgba8[] = {",
        ]
        for i in range(0, len(words), 8):
            chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
            rlines.append(f"    {chunk},")
        rlines.append("};")
        rlines.append("inline constexpr size_t sf_synth_rgba8_size = sizeof(sf_synth_rgba8);")
        rlines.append("} // namespace skyfg_spv")
        rlines.append("")
        with open(out_rgba8, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(rlines))
        print(f"OK: sf_synth_rgba.comp (-DOUT_RGBA8) -> {len(data)} bytes ({len(words)} words)")


if __name__ == "__main__":
    main()

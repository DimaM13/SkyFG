#!/usr/bin/env python3
"""Repack official MAKO-Renderer-v5.5.0-linux.tar.xz with SkyFrame Fluid Cinema host
and custom SkyFG in-game overlay branding & palette.

Preserves all prebuilt MAKO v5.5.0 Vulkan layer logic, CLI, VRR lease, and
GPL-3.0-or-later license/attribution documents, replacing lib/mako-fg/mako-fg-host
with our native SkyFrame host binary, branding the performance overlay in
lib/libmako-render.so & lib32/libmako-render.so to SkyFG / SkyFrame with our
deep-sky blue & #38bdf8 electric-cyan palette, regenerating
MAKO-Renderer-install-manifest.txt, and writing SkyFG-Renderer-v2.0.2-linux.tar.xz.
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import shutil
import struct
import tarfile
from pathlib import Path

ROOT = Path(r"D:\SkyFG")
UPSTREAM_TAR = ROOT / "mako-exp" / "upstream" / "MAKO-Renderer-v5.5.0-linux.tar.xz"
HOST_BIN = ROOT / "mako-exp" / "build-linux" / "skyframe-fg-host"
STAGE_DIR = ROOT / "mako-exp" / "stage" / "renderer-repack"
OUT_TAR = ROOT / "mako-exp" / "stage" / "SkyFG-Renderer-v2.0.2-linux.tar.xz"
OUT_META = ROOT / "mako-exp" / "stage" / "renderer-metadata.json"

VERSION_STRING = "5.5.0-skyframe-2.0.2"

# SkyFG in-game overlay palette (deep midnight-sky navy + electric sky-cyan #38bdf8)
SKYFG_COLORS = {
    0x0F1720: 0x091629,  # panelBackground
    0x465666: 0x266399,  # panelBorder / header divider
    0x0C131B: 0x061020,  # graphBackground
    0x263443: 0x17375C,  # graphGuide
    0x14507F: 0x165DA3,  # realBar
    0x1A9FFF: 0x38BDF8,  # Tone::Accent (SkyFG header title)
    0x4DB4FF: 0x60A5FA,  # Tone::Real (real FPS / real frame time)
    0x9EE6B8: 0x38F2C8,  # Tone::Output (generated FPS / output frame time)
    0x74DEDC: 0x38BDF8,  # Tone::Gpu
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def patch_at(buf: bytearray, offset: int, expected: bytes, replacement: bytes, label: str) -> None:
    assert len(expected) == len(replacement), f"{label}: length mismatch"
    actual = bytes(buf[offset : offset + len(expected)])
    if actual != expected:
        raise RuntimeError(
            f"{label} at {hex(offset)}: expected {expected.hex()}, got {actual.hex()}"
        )
    buf[offset : offset + len(replacement)] = replacement


def patch_u32_at(buf: bytearray, offset: int, old_val: int, new_val: int, label: str) -> None:
    patch_at(
        buf,
        offset,
        struct.pack("<I", old_val),
        struct.pack("<I", new_val),
        label,
    )


def patch_overlay_64(path: Path) -> None:
    buf = bytearray(path.read_bytes())

    # 1. Header title "MAKO" -> "SkyFG" (exact 22 bytes; %rax == 0x68(%rsp) from leaq 0x68(%rsp),%rax at 0x9efb8)
    patch_at(
        buf,
        0x9EFC2,
        bytes.fromhex(
            "c7 44 24 68 4d 41 4b 4f"        # movl $0x4f4b414d ("MAKO"), 0x68(%rsp)
            "48 c7 44 24 60 04 00 00 00"     # movq $4, 0x60(%rsp)
            "c6 44 24 6c 00"                 # movb $0, 0x6c(%rsp)
        ),
        bytes.fromhex(
            "c7 00 53 6b 79 46"              # movl $"SkyF", (%rax)
            "66 c7 40 04 47 00"              # movw $"G\0", 4(%rax)
            "48 c7 40 f8 05 00 00 00"        # movq $5, -8(%rax)  (0x60(%rsp))
            "90 90"                          # nop; nop
        ),
        "64-bit overlay Header 'SkyFG'",
    )

    # 2. Model row "MAKO FG · " (11B) -> "SkyFrame · " (12B, SSO fits up to 15B)
    patch_at(
        buf,
        0xA1E68,
        bytes.fromhex(
            "48 b8 4d 41 4b 4f 20 46 47 20"  # movabsq $"MAKO FG ", %rax
            "48 89 44 24 30"                 # movq %rax, 0x30(%rsp)
            "c7 44 24 37 20 c2 b7 20"        # movl $" · ", 0x37(%rsp)
            "48 c7 44 24 28 0b 00 00 00"     # movq $11, 0x28(%rsp)
            "c6 44 24 3b 00"                 # movb $0, 0x3b(%rsp)
        ),
        bytes.fromhex(
            "48 b8 53 6b 79 46 72 61 6d 65"  # movabsq $"SkyFrame", %rax
            "48 89 44 24 30"                 # movq %rax, 0x30(%rsp)
            "c7 44 24 38 20 c2 b7 20"        # movl $" · ", 0x38(%rsp)
            "48 c7 44 24 28 0c 00 00 00"     # movq $12, 0x28(%rsp)
            "c6 44 24 3c 00"                 # movb $0, 0x3c(%rsp)
        ),
        "64-bit overlay Model 'SkyFrame · '",
    )

    # 3. .rodata overlay labels (bar mode & fallback strings)
    patch_at(buf, 0x1E0EF7, b"MAKO FG\x00", b"SkyFG\x00\x00\x00", "64-bit rodata modelLabel")
    patch_at(buf, 0x1E0AC7, b"MAKO FG \xc2\xb7 \x00", b"SkyFG \xc2\xb7 \x00\x00\x00", "64-bit rodata modelPrefix")
    patch_at(buf, 0x1E0FD9, b"MAKO Scaler\x00", b"SkyFG Scale\x00", "64-bit rodata scalingLabel")

    # 4. Overlay SIMD fill vectors in .rodata (0x1e0500..0x1e054f) + scalar immediate fills
    simd_blocks = [
        (0x1E0500, 0x0F1720, "panelBackground"),
        (0x1E0510, 0x465666, "panelBorder"),
        (0x1E0520, 0x0C131B, "graphBackground"),
        (0x1E0530, 0x263443, "graphGuide"),
        (0x1E0540, 0x14507F, "realBar"),
    ]
    for base, old_c, name in simd_blocks:
        new_c = SKYFG_COLORS[old_c]
        for lane in range(4):
            patch_u32_at(buf, base + lane * 4, old_c, new_c, f"64-bit SIMD {name}[{lane}]")

    scalar_sites = [
        (0xB5DC2, 0x0F1720, "scalar panelBackground"),
        (0xB68C2, 0x465666, "scalar panelBorder #1"),
        (0xB70B2, 0x465666, "scalar panelBorder #2"),
        (0xB72E2, 0x0C131B, "scalar graphBackground"),
        (0xB7842, 0x263443, "scalar graphGuide"),
        (0xB7E32, 0x14507F, "scalar realBar"),
        (0xB6131, 0x1A9FFF, "scalar Accent"),
        (0xB7C31, 0x4DB4FF, "scalar Real"),
    ]
    for off, old_c, name in scalar_sites:
        patch_u32_at(buf, off, old_c, SKYFG_COLORS[old_c], f"64-bit {name}")

    # 5. Tone lookup table at 0x1e0930 (11 entries)
    tone_updates = [
        (3, 0x1A9FFF, "Tone::Accent"),
        (6, 0x4DB4FF, "Tone::Real"),
        (7, 0x9EE6B8, "Tone::Output"),
        (8, 0x74DEDC, "Tone::Gpu"),
    ]
    for idx, old_c, name in tone_updates:
        patch_u32_at(buf, 0x1E0930 + idx * 4, old_c, SKYFG_COLORS[old_c], f"64-bit {name}")

    path.write_bytes(buf)


def patch_overlay_32(path: Path) -> None:
    buf = bytearray(path.read_bytes())

    # 1. Header title "MAKO" -> "SkyFG" (exact 21 bytes; %eax == 0x6c(%esp) from leal 0x6c(%esp),%eax)
    patch_at(
        buf,
        0x96440,
        bytes.fromhex(
            "c7 44 24 6c 4d 41 4b 4f"        # movl $"MAKO", 0x6c(%esp)
            "c7 44 24 68 04 00 00 00"        # movl $4, 0x68(%esp)
            "c6 44 24 70 00"                 # movb $0, 0x70(%esp)
        ),
        bytes.fromhex(
            "c7 00 53 6b 79 46"              # movl $"SkyF", (%eax)
            "66 c7 40 04 47 00"              # movw $"G\0", 4(%eax)
            "c7 40 fc 05 00 00 00"           # movl $5, -4(%eax)  (0x68(%esp))
            "90 90"                          # nop; nop
        ),
        "32-bit overlay Header 'SkyFG'",
    )

    # 2. Model row "MAKO FG · " (11B) -> "SkyFrame · " (12B)
    patch_at(
        buf,
        0x9D742,
        bytes.fromhex(
            "c7 44 24 4f 20 c2 b7 20"        # movl $" · ", 0x4f(%esp)
            "c7 44 24 4c 20 46 47 20"        # movl $" FG ", 0x4c(%esp)
            "c7 44 24 48 4d 41 4b 4f"        # movl $"MAKO", 0x48(%esp)
            "c7 44 24 44 0b 00 00 00"        # movl $11, 0x44(%esp)
            "c6 44 24 53 00"                 # movb $0, 0x53(%esp)
        ),
        bytes.fromhex(
            "c7 44 24 50 20 c2 b7 20"        # movl $" · ", 0x50(%esp)
            "c7 44 24 4c 72 61 6d 65"        # movl $"rame", 0x4c(%esp)
            "c7 44 24 48 53 6b 79 46"        # movl $"SkyF", 0x48(%esp)
            "c7 44 24 44 0c 00 00 00"        # movl $12, 0x44(%esp)
            "c6 44 24 54 00"                 # movb $0, 0x54(%esp)
        ),
        "32-bit overlay Model 'SkyFrame · '",
    )

    # 3. .rodata overlay labels
    patch_at(buf, 0x1F6CA3, b"MAKO FG\x00", b"SkyFG\x00\x00\x00", "32-bit rodata modelLabel")
    patch_at(buf, 0x1F6873, b"MAKO FG \xc2\xb7 \x00", b"SkyFG \xc2\xb7 \x00\x00\x00", "32-bit rodata modelPrefix")
    patch_at(buf, 0x1F6D85, b"MAKO Scaler\x00", b"SkyFG Scale\x00", "32-bit rodata scalingLabel")

    # 4. Overlay SIMD fill vectors in .rodata (0x1f62c0..0x1f630f) + scalar immediate fills
    simd_blocks = [
        (0x1F62C0, 0x0F1720, "panelBackground"),
        (0x1F62D0, 0x465666, "panelBorder"),
        (0x1F62E0, 0x0C131B, "graphBackground"),
        (0x1F62F0, 0x263443, "graphGuide"),
        (0x1F6300, 0x14507F, "realBar"),
    ]
    for base, old_c, name in simd_blocks:
        new_c = SKYFG_COLORS[old_c]
        for lane in range(4):
            patch_u32_at(buf, base + lane * 4, old_c, new_c, f"32-bit SIMD {name}[{lane}]")

    scalar_sites = [
        (0xAD5C2, 0x0F1720, "scalar panelBackground"),
        (0xAE262, 0x465666, "scalar panelBorder #1"),
        (0xAEAE2, 0x465666, "scalar panelBorder #2"),
        (0xAED02, 0x0C131B, "scalar graphBackground"),
        (0xAF242, 0x263443, "scalar graphGuide"),
        (0xAF822, 0x14507F, "scalar realBar"),
        (0xADA5B, 0x1A9FFF, "scalar Accent"),
        (0xAF641, 0x4DB4FF, "scalar Real"),
    ]
    for off, old_c, name in scalar_sites:
        patch_u32_at(buf, off, old_c, SKYFG_COLORS[old_c], f"32-bit {name}")

    # 5. Tone lookup table at 0x1f66ec (11 entries)
    tone_updates = [
        (3, 0x1A9FFF, "Tone::Accent"),
        (6, 0x4DB4FF, "Tone::Real"),
        (7, 0x9EE6B8, "Tone::Output"),
        (8, 0x74DEDC, "Tone::Gpu"),
    ]
    for idx, old_c, name in tone_updates:
        patch_u32_at(buf, 0x1F66EC + idx * 4, old_c, SKYFG_COLORS[old_c], f"32-bit {name}")

    path.write_bytes(buf)


def main() -> None:
    if not UPSTREAM_TAR.is_file():
        raise FileNotFoundError(f"Missing upstream archive: {UPSTREAM_TAR}")
    if not HOST_BIN.is_file():
        raise FileNotFoundError(f"Missing compiled host binary: {HOST_BIN}")

    if STAGE_DIR.exists():
        shutil.rmtree(STAGE_DIR)
    STAGE_DIR.mkdir(parents=True, exist_ok=True)

    orig_modes: dict[str, int] = {}
    with tarfile.open(UPSTREAM_TAR, "r:xz") as tf:
        for m in tf.getmembers():
            rel = m.name.removeprefix("./")
            if rel and rel != ".":
                orig_modes[rel] = m.mode & 0o777
        tf.extractall(STAGE_DIR, filter="data")

    orig_manifest = (STAGE_DIR / "MAKO-Renderer-install-manifest.txt").read_text(encoding="utf-8")
    manifest_members: list[str] = []
    for line in orig_manifest.splitlines():
        digest, sep, rel = line.partition("  ")
        if sep and len(digest) == 64:
            manifest_members.append(rel.removeprefix("./"))

    # 1. Brand the in-game performance overlay in 64-bit & 32-bit libmako-render.so
    patch_overlay_64(STAGE_DIR / "lib" / "libmako-render.so")
    patch_overlay_32(STAGE_DIR / "lib32" / "libmako-render.so")

    # 2. Replace mako-fg-host with our native SkyFrame Fluid Cinema host
    host_dst = STAGE_DIR / "lib" / "mako-fg" / "mako-fg-host"
    shutil.copyfile(HOST_BIN, host_dst)
    orig_modes["lib/mako-fg/mako-fg-host"] = 0o755

    # 3. Replace lib/mako-fg/version.json with SkyFrame metadata
    version_json = {
        "version": "2.0.2-skyframe",
        "display": "SkyFrame Fluid Cinema v2.0.2",
        "folder": "SkyFrame-v2.0.2",
        "format": 2,
        "created_at_utc": "2026-12-06T12:46:00+00:00",
        "notes": (
            "SkyFrame Fluid Cinema v2.0.2 native Vulkan 1.2 frame generation host "
            "(Visibility Z-Buffer Splat + Universal Anti-Ghosting HUD/Crosshair/Weapon Protection + "
            "Edge-Aware Bilinear Warp + RDNA 2 barrier batching) "
            "running on MAKO Renderer v5.5.0 base (GPL-3.0-or-later)."
        ),
        "model": "SkyFrame-v2.0.2/model",
        "model_files": [
            "weights.bin",
            "ops.spv",
            "transport.spv",
            "mixture.spv",
        ],
        "runtime": "SkyFrame-v2.0.2/runtime",
        "license": "SkyFrame-v2.0.2/LICENSE",
        "card": "SkyFrame-v2.0.2/MODEL_CARD.md",
        "manifest": "SkyFrame-v2.0.2/MANIFEST.json",
    }
    (STAGE_DIR / "lib" / "mako-fg" / "version.json").write_bytes(
        (json.dumps(version_json, indent=2) + "\n").encode("utf-8")
    )

    # 4. Replace MAKO neural model files with tiny SkyFrame marker files
    for fname in ("weights.bin", "ops.spv", "transport.spv", "mixture.spv"):
        marker = f"SkyFrame Fluid Cinema v2.0.2 embedded SPIR-V marker ({fname})\n".encode("utf-8")
        (STAGE_DIR / "lib" / "mako-fg" / "model" / fname).write_bytes(marker)

    # 5. Update MODEL_CARD.md and MAKO-Renderer-version.txt
    model_card = (
        "# SkyFrame Fluid Cinema v2.0.2 (on MAKO Renderer v5.5.0 Base)\n\n"
        "This package replaces MAKO FG's neural host with the native Vulkan 1.2\n"
        "**SkyFrame Fluid Cinema v2.0.2** frame generation engine (`skyframe-fg-host`),\n"
        "running on top of **MAKO Renderer v5.5.0** (by Eugenio Segala & contributors,\n"
        "licensed under GPL-3.0-or-later), installed completely isolated under\n"
        "`~/.local/share/skyfg-render/` and `~/.config/skyfg-render/`.\n"
    ).encode("utf-8")
    (STAGE_DIR / "share" / "doc" / "mako-render" / "mako-fg" / "MODEL_CARD.md").write_bytes(model_card)
    (STAGE_DIR / "MAKO-Renderer-version.txt").write_bytes((VERSION_STRING + "\n").encode("utf-8"))

    # 6. Regenerate MAKO-Renderer-install-manifest.txt with exact SHA-256 of every tracked file
    manifest_lines = []
    for rel in sorted(manifest_members):
        file_path = STAGE_DIR / Path(*rel.split("/"))
        if not file_path.is_file():
            raise FileNotFoundError(f"Expected manifest file missing: {rel}")
        manifest_lines.append(f"{sha256_file(file_path)}  {rel}")
    manifest_bytes = ("\n".join(manifest_lines) + "\n").encode("utf-8")
    (STAGE_DIR / "MAKO-Renderer-install-manifest.txt").write_bytes(manifest_bytes)
    payload_sha256 = sha256_bytes(manifest_bytes)

    # 7. Pack SkyFG-Renderer-v2.0.2-linux.tar.xz with exact Unix modes
    OUT_TAR.parent.mkdir(parents=True, exist_ok=True)
    if OUT_TAR.exists():
        OUT_TAR.unlink()

    all_entries: list[tuple[str, Path, bool]] = []
    for dp, dns, fns in os.walk(STAGE_DIR):
        dns.sort()
        fns.sort()
        rel_dir = Path(dp).relative_to(STAGE_DIR).as_posix()
        if rel_dir != ".":
            all_entries.append((rel_dir, Path(dp), True))
        for fn in fns:
            p = Path(dp) / fn
            rel_file = p.relative_to(STAGE_DIR).as_posix()
            all_entries.append((rel_file, p, False))

    with tarfile.open(OUT_TAR, "w:xz", preset=6) as tf:
        root_info = tarfile.TarInfo(".")
        root_info.type = tarfile.DIRTYPE
        root_info.mode = 0o755
        root_info.uid = 0
        root_info.gid = 0
        root_info.uname = "root"
        root_info.gname = "root"
        root_info.mtime = 1765018500
        tf.addfile(root_info)

        for rel, path, is_dir in all_entries:
            ti = tarfile.TarInfo(f"./{rel}")
            ti.uid = 0
            ti.gid = 0
            ti.uname = "root"
            ti.gname = "root"
            ti.mtime = 1765018500
            if is_dir:
                ti.type = tarfile.DIRTYPE
                ti.mode = orig_modes.get(rel, 0o755)
                tf.addfile(ti)
            else:
                data = path.read_bytes()
                ti.type = tarfile.REGTYPE
                ti.size = len(data)
                default_mode = 0o755 if rel.startswith("bin/") or rel == "Install MAKO Renderer" else 0o644
                ti.mode = orig_modes.get(rel, default_mode)
                tf.addfile(ti, io.BytesIO(data))

    archive_sha256 = sha256_file(OUT_TAR)
    meta = {
        "name": OUT_TAR.name,
        "version": VERSION_STRING,
        "sha256hash": archive_sha256,
        "payload_sha256hash": payload_sha256,
        "size_bytes": OUT_TAR.stat().st_size,
        "architectures": ["64", "32"],
        "host_architectures": ["x86_64"],
    }
    OUT_META.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(meta, indent=2))


if __name__ == "__main__":
    main()

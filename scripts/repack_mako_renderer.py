#!/usr/bin/env python3
"""Repack official MAKO-Renderer-v5.5.0-linux.tar.xz with SkyFrame Fluid Cinema host.

Preserves all prebuilt MAKO v5.5.0 Vulkan layers, CLI, VRR lease, vkBasalt,
Remote Play helpers, and GPL-3.0-or-later license/attribution documents verbatim,
replacing only lib/mako-fg/mako-fg-host with our native SkyFrame host binary and
lightweight marker files for lib/mako-fg/model/*, then regenerating
MAKO-Renderer-install-manifest.txt and writing SkyFG-Renderer-v2.0.0-mako-exp-linux.tar.xz.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import tarfile
from pathlib import Path

ROOT = Path(r"D:\SkyFG")
UPSTREAM_TAR = ROOT / "mako-exp" / "upstream" / "MAKO-Renderer-v5.5.0-linux.tar.xz"
HOST_BIN = ROOT / "mako-exp" / "build-linux" / "skyframe-fg-host"
STAGE_DIR = ROOT / "mako-exp" / "stage" / "renderer-repack"
OUT_TAR = ROOT / "mako-exp" / "stage" / "SkyFG-Renderer-v2.0.0-mako-exp-linux.tar.xz"
OUT_META = ROOT / "mako-exp" / "stage" / "renderer-metadata.json"

VERSION_STRING = "5.5.0-skyframe"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> None:
    if not UPSTREAM_TAR.is_file():
        raise FileNotFoundError(f"Missing upstream archive: {UPSTREAM_TAR}")
    if not HOST_BIN.is_file():
        raise FileNotFoundError(f"Missing compiled host binary: {HOST_BIN}")

    if STAGE_DIR.exists():
        shutil.rmtree(STAGE_DIR)
    STAGE_DIR.mkdir(parents=True, exist_ok=True)

    # Record original modes & manifest member list from upstream archive
    orig_modes: dict[str, int] = {}
    with tarfile.open(UPSTREAM_TAR, "r:xz") as tf:
        for m in tf.getmembers():
            rel = m.name.removeprefix("./")
            if rel and rel != ".":
                orig_modes[rel] = m.mode & 0o777
        tf.extractall(STAGE_DIR, filter="data")

    # Read original manifest member list so we keep exact same set of hashed files
    orig_manifest = (STAGE_DIR / "MAKO-Renderer-install-manifest.txt").read_text(encoding="utf-8")
    manifest_members: list[str] = []
    for line in orig_manifest.splitlines():
        digest, sep, rel = line.partition("  ")
        if sep and len(digest) == 64:
            manifest_members.append(rel.removeprefix("./"))

    # 1. Replace mako-fg-host with our native SkyFrame Fluid Cinema host
    host_dst = STAGE_DIR / "lib" / "mako-fg" / "mako-fg-host"
    shutil.copyfile(HOST_BIN, host_dst)
    orig_modes["lib/mako-fg/mako-fg-host"] = 0o755

    # 2. Replace lib/mako-fg/version.json with SkyFrame metadata
    version_json = {
        "version": "2.0.0-skyframe",
        "display": "SkyFrame Fluid Cinema v2.0",
        "folder": "SkyFrame-v2.0",
        "format": 2,
        "created_at_utc": "2026-12-05T22:00:00+00:00",
        "notes": (
            "SkyFrame Fluid Cinema native Vulkan 1.2 frame generation host "
            "(optical flow + SoftSplat + MacroFlow + Catmull-Rom + Gaming HUD Protection) "
            "running on MAKO Renderer v5.5.0 base (GPL-3.0-or-later)."
        ),
        "model": "SkyFrame-v2.0/model",
        "model_files": [
            "weights.bin",
            "ops.spv",
            "transport.spv",
            "mixture.spv",
        ],
        "runtime": "SkyFrame-v2.0/runtime",
        "license": "SkyFrame-v2.0/LICENSE",
        "card": "SkyFrame-v2.0/MODEL_CARD.md",
        "manifest": "SkyFrame-v2.0/MANIFEST.json",
    }
    (STAGE_DIR / "lib" / "mako-fg" / "version.json").write_bytes(
        (json.dumps(version_json, indent=2) + "\n").encode("utf-8")
    )

    # 3. Replace MAKO neural model files with tiny SkyFrame marker files
    #    (our 18 SPIR-V compute shaders are embedded inside skyframe-fg-host;
    #     these marker files satisfy MAKO's MAKO_FG_FILES manifest & identity hash)
    for fname in ("weights.bin", "ops.spv", "transport.spv", "mixture.spv"):
        marker = f"SkyFrame Fluid Cinema v2.0 embedded SPIR-V marker ({fname})\n".encode("utf-8")
        (STAGE_DIR / "lib" / "mako-fg" / "model" / fname).write_bytes(marker)

    # 4. Update MODEL_CARD.md and MAKO-Renderer-version.txt
    model_card = (
        "# SkyFrame Fluid Cinema v2.0 (on MAKO Renderer v5.5.0 Base)\n\n"
        "This package replaces MAKO FG's neural host with the native Vulkan 1.2\n"
        "**SkyFrame Fluid Cinema** frame generation engine (`skyframe-fg-host`),\n"
        "running on top of **MAKO Renderer v5.5.0** (by Eugenio Segala & contributors,\n"
        "licensed under GPL-3.0-or-later).\n\n"
        "- Engine: SkyFrame Fluid Cinema (5-level optical flow pyramid, SoftSplat,\n"
        "  MacroFlow hole-fill, Catmull-Rom sharp warp, Gaming HUD/Crosshair Protection)\n"
        "- Precision: Zero-copy RGBA8 SDR + RGBA16F HDR10/scRGB over Vulkan OPAQUE_FD\n"
        "- Logs: `~/.cache/skyfg/skyframe-host.log`\n"
        "- Upstream Renderer Base: https://github.com/eugeniosegala/MAKO (v5.5.0, GPL-3.0-or-later)\n"
    ).encode("utf-8")
    (STAGE_DIR / "share" / "doc" / "mako-render" / "mako-fg" / "MODEL_CARD.md").write_bytes(model_card)
    (STAGE_DIR / "MAKO-Renderer-version.txt").write_bytes((VERSION_STRING + "\n").encode("utf-8"))

    # 5. Regenerate MAKO-Renderer-install-manifest.txt with exact SHA-256 of every tracked file
    manifest_lines = []
    for rel in sorted(manifest_members):
        file_path = STAGE_DIR / Path(*rel.split("/"))
        if not file_path.is_file():
            raise FileNotFoundError(f"Expected manifest file missing: {rel}")
        manifest_lines.append(f"{sha256_file(file_path)}  {rel}")
    manifest_bytes = ("\n".join(manifest_lines) + "\n").encode("utf-8")
    (STAGE_DIR / "MAKO-Renderer-install-manifest.txt").write_bytes(manifest_bytes)
    payload_sha256 = sha256_bytes(manifest_bytes)

    # 6. Pack SkyFG-Renderer-v2.0.0-mako-exp-linux.tar.xz with exact Unix modes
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
        root_info.mtime = 1764972000
        tf.addfile(root_info)

        for rel, path, is_dir in all_entries:
            ti = tarfile.TarInfo(f"./{rel}")
            ti.uid = 0
            ti.gid = 0
            ti.uname = "root"
            ti.gname = "root"
            ti.mtime = 1764972000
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
                import io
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

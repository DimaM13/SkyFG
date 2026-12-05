#!/usr/bin/env python3
"""Packages a ready-to-install Steam Deck Decky Loader ZIP (SkyFG-Decky-v<VERSION>.zip)."""

import os
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DECKY_DIR = ROOT / "decky-plugin"
VERSION = (ROOT / "VERSION").read_text(encoding="utf-8").strip()


def add_file(zf: zipfile.ZipFile, src: Path, arcname: str, mode: int = 0o644, force_lf: bool = False):
    data = src.read_bytes()
    if force_lf:
        data = data.replace(b"\r\n", b"\n")
    zi = zipfile.ZipInfo(arcname)
    zi.create_system = 3  # Unix permissions preserved when Decky extracts on SteamOS!
    zi.external_attr = (mode & 0xFFFF) << 16
    zi.compress_type = zipfile.ZIP_DEFLATED
    zf.writestr(zi, data)


def main():
    so_path = Path(sys.argv[1]) if len(sys.argv) > 1 else (ROOT / "build-linux" / "libVkLayer_skyfg.so")
    dist_js = DECKY_DIR / "dist" / "index.js"
    out_zip = Path(sys.argv[2]) if len(sys.argv) > 2 else (ROOT / "release" / f"SkyFG-Decky-v{VERSION}.zip")

    if not so_path.is_file():
        sys.exit(f"ERROR: Missing Linux x86_64 ELF library: {so_path}")
    # Verify ELF magic (\x7fELF) + 64-bit little-endian x86_64 header
    hdr = so_path.read_bytes()[:20]
    if hdr[:4] != b"\x7fELF" or hdr[4] != 2 or hdr[18:20] != b"\x3e\x00":
        sys.exit(f"ERROR: {so_path} is not a valid Linux x86_64 ELF shared library!")

    if not dist_js.is_file():
        sys.exit(f"ERROR: Missing built Decky frontend bundle: {dist_js} (run npm run build in decky-plugin/)")

    out_zip.parent.mkdir(parents=True, exist_ok=True)
    if out_zip.exists():
        out_zip.unlink()

    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        add_file(zf, DECKY_DIR / "plugin.json", "SkyFG/plugin.json", 0o644, force_lf=True)
        add_file(zf, DECKY_DIR / "package.json", "SkyFG/package.json", 0o644, force_lf=True)
        add_file(zf, DECKY_DIR / "main.py", "SkyFG/main.py", 0o644, force_lf=True)
        add_file(zf, dist_js, "SkyFG/dist/index.js", 0o644, force_lf=True)
        add_file(zf, ROOT / "VERSION", "SkyFG/VERSION", 0o644, force_lf=True)
        add_file(zf, ROOT / "README.md", "SkyFG/README.md", 0o644, force_lf=True)
        # Bundled native Linux x86_64 Vulkan layer + launcher + manifest template
        add_file(zf, so_path, "SkyFG/bin/libVkLayer_skyfg.so", 0o755, force_lf=False)
        add_file(zf, ROOT / "layer" / "VkLayer_skyfg.json.in", "SkyFG/bin/VkLayer_skyfg.json.in", 0o644, force_lf=True)
        add_file(zf, ROOT / "launcher" / "skyfg-run", "SkyFG/bin/skyfg-run", 0o755, force_lf=True)

    size_kb = out_zip.stat().st_size / 1024.0
    print(f"OK: Packaged {out_zip} ({size_kb:.1f} KB)")
    with zipfile.ZipFile(out_zip, "r") as zf:
        for info in zf.infolist():
            perm = oct((info.external_attr >> 16) & 0o777)
            print(f"  {perm}  {info.file_size:>8} B  {info.filename}")


if __name__ == "__main__":
    main()
